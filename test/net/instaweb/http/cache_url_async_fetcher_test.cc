/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 * 
 *   http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include "net/instaweb/http/public/cache_url_async_fetcher.h"

#include <cstddef>
#include <memory>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "pagespeed/kernel/base/abstract_mutex.h"  // for ScopedMutex
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/named_lock_manager.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/statistics_template.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/thread/queued_worker_pool.h"
#include "pagespeed/kernel/thread/sequence.h"
#include "pagespeed/kernel/thread/thread_synchronizer.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/util/threadsafe_lock_manager.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/http/mapped_backend_cache.h"
#include "test/net/instaweb/http/mock_url_fetcher.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_hasher.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"

namespace net_instaweb {

namespace {

const char kStartFetchPrefix[] = "start_fetch";
const char kFetchTriggeredPrefix[] = "fetch_triggered";
const char kDelayedFetchFinishPrefix[] = "delayed_fetch_finish";

class MockFetch : public AsyncFetch {
 public:
  MockFetch(const RequestContextPtr& ctx, GoogleString* content, bool* done,
            bool* success, bool* is_origin_cacheable)
      : AsyncFetch(ctx),
        content_(content),
        done_(done),
        success_(success),
        is_origin_cacheable_(is_origin_cacheable),
        cache_result_valid_(true) {}

  ~MockFetch() override {}

  void HandleHeadersComplete() override {
    // Make sure that we've called
    // response_headers()->ComputeCaching() before this and that this
    // call succeeds.  We don't care about the return value in this
    // context, we are just trying to ensure that the caching is not
    // dirty when this is called.
    response_headers()->IsProxyCacheable();
  }

  bool HandleWrite(const StringPiece& content,
                   MessageHandler* handler) override {
    content.AppendToString(content_);
    return true;
  }
  bool HandleFlush(MessageHandler* handler) override { return true; }

  // Fetch complete.
  void HandleDone(bool success) override {
    {
      ScopedMutex lock(log_record()->mutex());
      *is_origin_cacheable_ =
          log_record()->logging_info()->is_original_resource_cacheable();
      *success_ = success;
      *done_ = true;
    }
    delete this;
  }

  bool IsCachedResultValid(const ResponseHeaders& headers) override {
    // We simply override AsyncFetch and stub this.
    return cache_result_valid_;
  }

  void set_cache_result_valid(bool cache_result_valid) {
    cache_result_valid_ = cache_result_valid;
  }

 private:
  GoogleString* content_;
  bool* done_;
  bool* success_;
  bool* is_origin_cacheable_;
  bool cache_result_valid_;

  MockFetch(const MockFetch&) = delete;
  MockFetch& operator=(const MockFetch&) = delete;
};

// Backend fetcher that delivers its body over the shared-storage write path,
// used to verify that the cache-put wrapper still records the bytes.
class WriteSharedUrlFetcher : public UrlAsyncFetcher {
 public:
  WriteSharedUrlFetcher(MockTimer* timer, const GoogleString& body,
                        int64 ttl_ms)
      : timer_(timer), body_(body), ttl_ms_(ttl_ms), fetch_count_(0) {}

  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* fetch) override {
    ++fetch_count_;
    ResponseHeaders* headers = fetch->response_headers();
    headers->set_major_version(1);
    headers->set_minor_version(1);
    headers->SetStatusAndReason(HttpStatus::kOK);
    headers->Replace(HttpAttributes::kContentType, kContentTypeCss.mime_type());
    headers->SetDateAndCaching(timer_->NowMs(), ttl_ms_);
    headers->ComputeCaching();
    fetch->HeadersComplete();
    SharedString storage(body_);
    fetch->WriteShared(storage.Value(), storage, message_handler);
    fetch->Done(true);
  }

  int fetch_count() const { return fetch_count_; }

 private:
  MockTimer* timer_;
  GoogleString body_;
  int64 ttl_ms_;
  int fetch_count_;

  WriteSharedUrlFetcher(const WriteSharedUrlFetcher&) = delete;
  WriteSharedUrlFetcher& operator=(const WriteSharedUrlFetcher&) = delete;
};

// A Sequence that captures queued functions instead of running them, so a
// test can drain them deterministically after the enqueuing call has fully
// returned (and its transient objects have been destroyed).  Used to model
// CacheUrlAsyncFetcher's deferred response_sequence_ delivery without threads.
class CapturingSequence : public Sequence {
 public:
  CapturingSequence() {}
  ~CapturingSequence() override {
    for (Function* f : queue_) {
      f->CallCancel();
    }
  }
  void Add(Function* function) override { queue_.push_back(function); }
  void RunAll() {
    std::vector<Function*> to_run;
    to_run.swap(queue_);
    for (Function* f : to_run) {
      f->CallRun();
    }
  }

 private:
  std::vector<Function*> queue_;

  CapturingSequence(const CapturingSequence&) = delete;
  CapturingSequence& operator=(const CapturingSequence&) = delete;
};

class MockCacheUrlAsyncFetcherAsyncOpHooks
    : public CacheUrlAsyncFetcher::AsyncOpHooks {
 public:
  MockCacheUrlAsyncFetcherAsyncOpHooks() : count_(0) {}
  ~MockCacheUrlAsyncFetcherAsyncOpHooks() override {
    // Check both StartAsyncOp() and FinishAsyncOp() should be called same
    // number of times.
    EXPECT_EQ(0, count_);
  }

  void StartAsyncOp() override { ++count_; }

  void FinishAsyncOp() override {
    --count_;
    ASSERT_GE(count_, 0);
  }

 private:
  int count_;
  MockCacheUrlAsyncFetcherAsyncOpHooks(
      const MockCacheUrlAsyncFetcherAsyncOpHooks&) = delete;
  MockCacheUrlAsyncFetcherAsyncOpHooks& operator=(
      const MockCacheUrlAsyncFetcherAsyncOpHooks&) = delete;
};

// A lock manager whose locks are only granted when the test calls
// GrantAll(), modelling a lock whose callback fires after the requester has
// moved on.
class DeferredGrantLockManager : public NamedLockManager {
 public:
  ~DeferredGrantLockManager() override { CHECK(pending_.empty()); }

  NamedLock* CreateNamedLock(const StringPiece& name) override {
    return new DeferredLock(this, name);
  }

  // Grants every pending lock request; returns how many were granted.
  int GrantAll() {
    std::vector<Function*> pending;
    pending.swap(pending_);
    for (Function* callback : pending) {
      callback->CallRun();
    }
    return static_cast<int>(pending.size());
  }

 private:
  class DeferredLock : public NamedLock {
   public:
    DeferredLock(DeferredGrantLockManager* manager, StringPiece name)
        : manager_(manager), name_(name.data(), name.size()) {}

    void LockTimedWait(int64 wait_ms, Function* callback) override {
      manager_->pending_.push_back(callback);
    }
    void LockTimedWaitStealOld(int64 wait_ms, int64 steal_ms,
                               Function* callback) override {
      manager_->pending_.push_back(callback);
    }
    void Unlock() override {}
    bool Held() override { return false; }
    GoogleString name() const override { return name_; }

   private:
    DeferredGrantLockManager* manager_;
    GoogleString name_;
  };

  std::vector<Function*> pending_;
};

class DelayedMockUrlFetcher : public MockUrlFetcher {
 public:
  explicit DelayedMockUrlFetcher(ThreadSynchronizer* sync)
      : MockUrlFetcher(), sync_(sync) {}
  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* fetch) override {
    sync_->Signal(kFetchTriggeredPrefix);
    sync_->Wait(kStartFetchPrefix);
    MockUrlFetcher::Fetch(url, message_handler, fetch);
  }

 private:
  ThreadSynchronizer* sync_;
  DelayedMockUrlFetcher(const DelayedMockUrlFetcher&) = delete;
  DelayedMockUrlFetcher& operator=(const DelayedMockUrlFetcher&) = delete;
};

class CacheUrlAsyncFetcherTest : public ::testing::Test {
 public:
  void TriggerDelayedFetchAndValidate() {
    FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                     cache_body_, kBackendFetch, true);
    thread_synchronizer_->Signal(kDelayedFetchFinishPrefix);
  }

 protected:
  // Helper class for calling Get and Query methods on cache implementations
  // that are blocking in nature (e.g. in-memory LRU or blocking file-system).
  class Callback : public HTTPCache::Callback {
   public:
    explicit Callback(const RequestContextPtr& ctx) : HTTPCache::Callback(ctx) {
      Reset();
    }
    Callback* Reset() {
      called_ = false;
      result_ = HTTPCache::FindResult();
      cache_valid_ = true;
      fresh_ = true;
      return this;
    }
    void Done(HTTPCache::FindResult result) override {
      called_ = true;
      result_ = result;
    }
    bool IsCacheValid(const GoogleString& key,
                      const ResponseHeaders& headers) override {
      // For unit testing, we are simply stubbing IsCacheValid.
      return cache_valid_;
    }
    bool IsFresh(const ResponseHeaders& headers) override {
      // For unit testing, we are simply stubbing IsFresh.
      return fresh_;
    }

    // The detailed Vary testing is handled in response_headers_test.cc and
    // is not needed here.
    ResponseHeaders::VaryOption RespectVaryOnResources() const override {
      return ResponseHeaders::kRespectVaryOnResources;
    }

    bool called_;
    HTTPCache::FindResult result_;
    bool cache_valid_;
    bool fresh_;
  };

  CacheUrlAsyncFetcherTest()
      : lru_cache_(1000),
        thread_system_(Platform::CreateThreadSystem()),
        statistics_(thread_system_.get()),
        timer_(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms),
        http_options_(kDefaultHttpOptionsForTests),
        cache_url_("http://www.example.com/cacheable.html"),
        cache_css_url_("http://www.example.com/cacheable.css"),
        cache_https_html_url_("https://www.example.com/cacheable.html"),
        cache_https_css_url_("https://www.example.com/cacheable.css"),
        nocache_url_("http://www.example.com/non-cacheable.jpg"),
        bad_url_("http://www.example.com/bad.url"),
        etag_url_("http://www.example.com/etag.jpg"),
        last_modified_url_("http://www.example.com/not_modified.jpg"),
        etag_and_last_modified_url_("http://www.example.com/double.jpg"),
        conditional_last_modified_url_(
            "http://www.example.com/cond_not_modified.jpg"),
        conditional_etag_url_("http://www.example.com/cond_etag.jpg"),
        implicit_cache_url_("http://www.example.com/implicit_cache.jpg"),
        vary_url_("http://www.example.com/vary"),
        fragment_("www.example.com"),
        cache_body_("good"),
        nocache_body_("bad"),
        bad_body_("ugly"),
        vary_body_("vary"),
        etag_("123456790ABCDEF"),
        ttl_ms_(Timer::kHourMs),
        implicit_cache_ttl_ms_(500 * Timer::kSecondMs),
        cache_result_valid_(true),
        thread_synchronizer_(new ThreadSynchronizer(thread_system_.get())),
        mock_fetcher_(thread_synchronizer_.get()),
        counting_fetcher_(&mock_fetcher_),
        scheduler_(thread_system_.get(), &timer_),
        file_system_(thread_system_.get(), &timer_),
        lock_manager_(&scheduler_) {
    HTTPCache::InitStats(&statistics_);
    http_cache_ = std::make_unique<HTTPCache>(&lru_cache_, &timer_,
                                              &mock_hasher_, &statistics_);
    cache_fetcher_ = std::make_unique<CacheUrlAsyncFetcher>(

        &mock_hasher_, &lock_manager_, http_cache_.get(), fragment_,
        &mock_async_op_hooks_, &counting_fetcher_);
    // Enable serving of stale content if the fetch fails.
    cache_fetcher_->set_serve_stale_if_fetch_error(true);

    Variable* fallback_responses_served =
        statistics_.AddVariable("fallback_responses_served");
    cache_fetcher_->set_fallback_responses_served(fallback_responses_served);

    Variable* num_conditional_refreshes =
        statistics_.AddVariable("num_conditional_refreshes");
    cache_fetcher_->set_num_conditional_refreshes(num_conditional_refreshes);

    Variable* fallback_responses_served_while_revalidate_ =
        statistics_.AddVariable("fallback_responses_served_while_revalidate");
    cache_fetcher_->set_fallback_responses_served_while_revalidate(
        fallback_responses_served_while_revalidate_);

    int64 now_ms = timer_.NowMs();

    // Set fetcher result and headers.
    ResponseHeaders cache_headers;
    SetDefaultHeaders(kContentTypeHtml, &cache_headers);
    cache_headers.SetDateAndCaching(now_ms, ttl_ms_);
    mock_fetcher_.SetResponse(cache_url_, cache_headers, cache_body_);
    mock_fetcher_.SetResponse(cache_https_html_url_, cache_headers,
                              cache_body_);
    cache_headers.Replace(HttpAttributes::kContentType,
                          kContentTypeCss.mime_type());
    mock_fetcher_.SetResponse(cache_css_url_, cache_headers, cache_body_);
    mock_fetcher_.SetResponse(cache_https_css_url_, cache_headers, cache_body_);

    ResponseHeaders nocache_headers;
    SetDefaultHeaders(kContentTypeJpeg, &nocache_headers);
    nocache_headers.SetDate(now_ms);
    nocache_headers.Replace(HttpAttributes::kCacheControl, "no-cache");
    mock_fetcher_.SetResponse(nocache_url_, nocache_headers, nocache_body_);

    ResponseHeaders bad_headers;
    bad_headers.set_first_line(1, 1, 404, "Not Found");
    bad_headers.SetDate(now_ms);
    mock_fetcher_.SetResponse(bad_url_, bad_headers, bad_body_);

    ResponseHeaders etag_headers;
    etag_headers.CopyFrom(cache_headers);
    etag_headers.Add(HttpAttributes::kEtag, etag_);
    mock_fetcher_.SetResponse(etag_url_, etag_headers, cache_body_);

    ResponseHeaders last_modified_headers;
    last_modified_headers.CopyFrom(cache_headers);
    last_modified_headers.SetLastModified(MockTimer::kApr_5_2010_ms -
                                          2 * Timer::kDayMs);
    mock_fetcher_.SetResponse(last_modified_url_, last_modified_headers,
                              cache_body_);

    ResponseHeaders etag_and_last_modified_headers;
    etag_and_last_modified_headers.CopyFrom(last_modified_headers);
    etag_and_last_modified_headers.Add(HttpAttributes::kEtag, etag_);
    mock_fetcher_.SetResponse(etag_and_last_modified_url_,
                              etag_and_last_modified_headers, cache_body_);

    mock_fetcher_.SetConditionalResponse(
        conditional_last_modified_url_,
        MockTimer::kApr_5_2010_ms - 2 * Timer::kDayMs, "",
        last_modified_headers, cache_body_);

    mock_fetcher_.SetConditionalResponse(conditional_etag_url_, -1, etag_,
                                         etag_headers, cache_body_);

    ResponseHeaders implicit_cache_headers;
    SetDefaultHeaders(kContentTypeJpeg, &implicit_cache_headers);
    implicit_cache_headers.SetDate(now_ms);
    implicit_cache_headers.Add(HttpAttributes::kEtag, etag_);
    mock_fetcher_.SetConditionalResponse(implicit_cache_url_, -1, etag_,
                                         implicit_cache_headers, cache_body_);

    mutable_vary_headers_.SetDateAndCaching(now_ms, ttl_ms_);
    mutable_vary_headers_.SetStatusAndReason(HttpStatus::kOK);
    mutable_vary_headers_.Add(HttpAttributes::kContentType,
                              kContentTypePng.mime_type());
    mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  }

  HTTPCache::FindResult FindWithCallback(const GoogleString& key,
                                         HTTPValue* value,
                                         ResponseHeaders* headers,
                                         MessageHandler* handler,
                                         Callback* callback) {
    http_cache_->Find(key, fragment_, handler, callback);
    EXPECT_TRUE(callback->called_);
    if (callback->result_.status == HTTPCache::kFound) {
      value->Link(callback->http_value());
    }
    headers->CopyFrom(*callback->response_headers());
    return callback->result_;
  }

  HTTPCache::FindResult Find(const GoogleString& key, HTTPValue* value,
                             ResponseHeaders* headers,
                             MessageHandler* handler) {
    Callback callback(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    return FindWithCallback(key, value, headers, handler, &callback);
  }

  HTTPCache::FindResult Find(const GoogleString& key, HTTPValue* value,
                             ResponseHeaders* headers, MessageHandler* handler,
                             bool cache_valid) {
    Callback callback(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    callback.cache_valid_ = cache_valid;
    return FindWithCallback(key, value, headers, handler, &callback);
  }

  enum FetchType {
    kBackendFetch = 0,
    kFallbackFetch = 1,
    kServeStaleContentWhileRevalidate = 2,
  };

  void SetDefaultHeaders(const ContentType& content_type,
                         ResponseHeaders* header) const {
    header->set_major_version(1);
    header->set_minor_version(1);
    header->SetStatusAndReason(HttpStatus::kOK);

    header->Replace(HttpAttributes::kContentType, content_type.mime_type());
  }

  // cache_result_valid_ == false implies that MockFetch will return false for
  // IsCachedResultValid and thus the cache is invalidated.
  void FetchAndValidate(const StringPiece& url,
                        const RequestHeaders& request_headers, bool success,
                        HttpStatus::Code code,
                        const StringPiece& expected_response,
                        FetchType fetch_type,
                        bool is_original_resource_cacheable) {
    GoogleString fetch_content;
    bool fetch_done = false;
    bool fetch_success = false;
    bool is_cacheable = false;
    ResponseHeaders fetch_response_headers;
    fetch_response_headers.set_implicit_cache_ttl_ms(implicit_cache_ttl_ms_);
    MockFetch* fetch = new MockFetch(
        RequestContextPtr(new RequestContext(
            http_options_, thread_system_->NewMutex(), nullptr)),
        &fetch_content, &fetch_done, &fetch_success, &is_cacheable);
    fetch->set_cache_result_valid(cache_result_valid_);
    fetch->request_headers()->CopyFrom(request_headers);
    fetch->set_response_headers(&fetch_response_headers);
    // TODO(sligocki): Make Fetch take a StringPiece.
    cache_fetcher_->Fetch(url.as_string(), &handler_, fetch);
    // Implementation with LRUCache and MockFetcher should
    // call callbacks synchronously.
    EXPECT_TRUE(fetch_done);
    EXPECT_EQ(success, fetch_success);
    if (success) {
      EXPECT_TRUE(fetch_response_headers.has_status_code());
      EXPECT_EQ(code, fetch_response_headers.status_code());
      EXPECT_EQ(implicit_cache_ttl_ms_,
                fetch_response_headers.implicit_cache_ttl_ms());
    }
    EXPECT_EQ(is_original_resource_cacheable, is_cacheable) << url;
    if (fetch_type == kFallbackFetch) {
      EXPECT_STREQ(FallbackSharedAsyncFetch::kStaleWarningHeaderValue,
                   fetch_response_headers.Lookup1(HttpAttributes::kWarning));
    }
    if (fetch_type == kServeStaleContentWhileRevalidate) {
      EXPECT_TRUE(fetch_response_headers.HasValue(HttpAttributes::kCacheControl,
                                                  "private"));
      EXPECT_TRUE(fetch_response_headers.HasValue(HttpAttributes::kCacheControl,
                                                  "max-age=0"));
      EXPECT_FALSE(fetch_response_headers.Has(HttpAttributes::kExpires));
    }
    // TODO(sligocki): Move this out of this function and just check at caller.
    EXPECT_STREQ(expected_response, fetch_content);
  }

  void ClearStats() {
    statistics_.Clear();
    counting_fetcher_.Clear();
  }

  void ExpectNoCacheWithOriginalCacheable(const StringPiece& url,
                                          const StringPiece& expected_body) {
    RequestHeaders request_headers;
    ExpectNoCacheWithRequestHeadersAndIsOriginalCacheable(
        url, expected_body, request_headers, true, true);
  }

  void ExpectNoCache(const StringPiece& url, const StringPiece& expected_body) {
    RequestHeaders request_headers;
    ExpectNoCacheWithRequestHeadersAndIsOriginalCacheable(
        url, expected_body, request_headers, false, true);
  }

  void ExpectNoCacheWithRequestHeaders(const StringPiece& url,
                                       const StringPiece& expected_body,
                                       const RequestHeaders& request_headers) {
    ExpectNoCacheWithRequestHeadersAndIsOriginalCacheable(
        url, expected_body, request_headers, false, true);
  }

  void ExpectNoCacheWithRequestHeadersAndIsOriginalCacheable(
      const StringPiece& url, const StringPiece& expected_body,
      const RequestHeaders& request_headers, bool is_original_cacheable,
      bool is_servable_from_cache) {
    ClearStats();
    FetchAndValidate(url, request_headers, true, HttpStatus::kOK, expected_body,
                     kBackendFetch, is_original_cacheable);
    // First fetch misses initial cache lookup ...
    EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
    EXPECT_EQ(0, http_cache_->cache_hits()->Get());
    EXPECT_EQ(is_servable_from_cache ? 1 : 0,
              http_cache_->cache_misses()->Get());
    // ... succeeds at fetch ...
    EXPECT_EQ(1, counting_fetcher_.fetch_count());
    // ... but isn't inserted into the cache, because it's not cacheable.
    EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

    ClearStats();
    FetchAndValidate(url, request_headers, true, HttpStatus::kOK, expected_body,
                     kBackendFetch, is_original_cacheable);
    // We don't cache it because it has no Cache-Control header set, so the
    // same thing should happen as first fetch.
    EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
    EXPECT_EQ(0, http_cache_->cache_hits()->Get());
    EXPECT_EQ(is_servable_from_cache ? 1 : 0,
              http_cache_->cache_misses()->Get());
    EXPECT_EQ(1, counting_fetcher_.fetch_count());
    EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  }

  void ExpectNoCacheWithMethodAndIsServable(const StringPiece& url,
                                            const StringPiece& expected_body,
                                            RequestHeaders::Method method,
                                            bool servable_from_cache) {
    RequestHeaders request_header;
    request_header.set_method(method);
    ExpectNoCacheWithRequestHeadersAndIsOriginalCacheable(
        url, expected_body, request_header, false, servable_from_cache);
  }

  void ExpectNoCacheWithMethod(const StringPiece& url,
                               const StringPiece& expected_body,
                               RequestHeaders::Method method) {
    ExpectNoCacheWithMethodAndIsServable(url, expected_body, method, false);
  }

  void ExpectCache(const StringPiece& url, const StringPiece& expected_body) {
    RequestHeaders request_headers;
    ExpectCacheWithRequestHeaders(url, expected_body, request_headers);
  }

  void ExpectCacheWithRequestHeaders(const StringPiece& url,
                                     const StringPiece& expected_body,
                                     const RequestHeaders& request_headers) {
    ClearStats();
    FetchAndValidate(url, request_headers, true, HttpStatus::kOK, expected_body,
                     kBackendFetch, true);
    // First fetch misses initial cache lookup ...
    EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
    EXPECT_EQ(0, http_cache_->cache_hits()->Get());
    EXPECT_EQ(1, http_cache_->cache_misses()->Get());
    // ... succeeds at fetch ...
    EXPECT_EQ(1, counting_fetcher_.fetch_count());
    // ... and inserts result into cache.
    EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

    ClearStats();
    FetchAndValidate(url, request_headers, true, HttpStatus::kOK, expected_body,
                     kBackendFetch, true);
    // So second fetch hits initial cache lookup ...
    EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
    EXPECT_EQ(1, http_cache_->cache_hits()->Get());
    EXPECT_EQ(0, http_cache_->cache_misses()->Get());
    // ... and no extra fetches or inserts
    EXPECT_EQ(0, counting_fetcher_.fetch_count());
    EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  }

  void ExpectServedFromCache(const StringPiece& url,
                             const StringPiece& expected_body) {
    RequestHeaders request_headers;
    ExpectServedFromCacheWithRequestHeaders(url, expected_body,
                                            request_headers);
  }

  void ExpectServedFromCacheWithRequestHeaders(
      const StringPiece& url, const StringPiece& expected_body,
      const RequestHeaders& request_headers) {
    ClearStats();
    FetchAndValidate(url, request_headers, true, HttpStatus::kOK, expected_body,
                     kBackendFetch, true);
    // First fetch hits the cache.
    EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
    EXPECT_EQ(1, http_cache_->cache_hits()->Get());
    EXPECT_EQ(0, http_cache_->cache_misses()->Get());
    // ... and no extra fetches or inserts
    EXPECT_EQ(0, counting_fetcher_.fetch_count());
    EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  }

  void DefaultResponseHeaders(const ContentType& content_type, int64 ttl_sec,
                              ResponseHeaders* headers) {
    headers->set_major_version(1);
    headers->set_minor_version(1);
    headers->SetStatusAndReason(HttpStatus::kOK);

    headers->Add(HttpAttributes::kContentType, content_type.mime_type());

    const int64 now_ms = timer_.NowMs();
    headers->SetDateAndCaching(now_ms, ttl_sec * Timer::kSecondMs);
    headers->SetLastModified(now_ms);

    headers->ComputeCaching();
  }

  LRUCache lru_cache_;
  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats statistics_;
  MockTimer timer_;
  MockHasher mock_hasher_;
  std::unique_ptr<HTTPCache> http_cache_;
  HttpOptions http_options_;

  std::unique_ptr<CacheUrlAsyncFetcher> cache_fetcher_;

  NullMessageHandler handler_;
  RequestHeaders empty_request_headers_;

  const GoogleString cache_url_;
  const GoogleString cache_css_url_;
  const GoogleString cache_https_html_url_;
  const GoogleString cache_https_css_url_;
  const GoogleString nocache_url_;
  const GoogleString bad_url_;
  const GoogleString etag_url_;
  const GoogleString last_modified_url_;
  const GoogleString etag_and_last_modified_url_;
  const GoogleString conditional_last_modified_url_;
  const GoogleString conditional_etag_url_;
  const GoogleString implicit_cache_url_;
  const GoogleString vary_url_;

  const GoogleString fragment_;

  ResponseHeaders mutable_vary_headers_;

  const GoogleString cache_body_;
  const GoogleString nocache_body_;
  const GoogleString bad_body_;
  const GoogleString vary_body_;

  const GoogleString etag_;

  const int ttl_ms_;
  int64 implicit_cache_ttl_ms_;

  bool cache_result_valid_;

  std::unique_ptr<ThreadSynchronizer> thread_synchronizer_;
  DelayedMockUrlFetcher mock_fetcher_;
  CountingUrlAsyncFetcher counting_fetcher_;
  MockScheduler scheduler_;
  MemFileSystem file_system_;
  ThreadSafeLockManager lock_manager_;
  MockCacheUrlAsyncFetcherAsyncOpHooks mock_async_op_hooks_;
};

// A backend that writes its body via WriteShared must still have the bytes
// recorded into the HTTP cache by the cache-put wrapper and served to the
// client; a bypass here would silently cache a truncated value.
TEST_F(CacheUrlAsyncFetcherTest, WriteSharedBodyIsCachedOnMiss) {
  const GoogleString url = "http://www.example.com/write_shared.css";
  const GoogleString body = "write-shared body";
  WriteSharedUrlFetcher backend(&timer_, body, ttl_ms_);
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, http_cache_.get(),
                               fragment_, &mock_async_op_hooks_, &backend);

  GoogleString content;
  bool done = false;
  bool success = false;
  bool cacheable = false;
  ResponseHeaders response_headers;
  MockFetch* fetch =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content, &done, &success, &cacheable);
  fetch->set_response_headers(&response_headers);
  fetcher.Fetch(url, &handler_, fetch);
  EXPECT_TRUE(done);
  EXPECT_TRUE(success);
  EXPECT_EQ(1, backend.fetch_count());
  EXPECT_EQ(body, content);

  // The full body must be in the cache now.
  HTTPValue value;
  ResponseHeaders headers;
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kFound, kFetchStatusOK),
            Find(url, &value, &headers, &handler_));
  StringPiece cached_contents;
  ASSERT_TRUE(value.ExtractContents(&cached_contents));
  EXPECT_EQ(body, cached_contents);

  // A second fetch is served from the cache without touching the backend.
  GoogleString content2;
  bool done2 = false;
  bool success2 = false;
  bool cacheable2 = false;
  ResponseHeaders response_headers2;
  MockFetch* fetch2 =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content2, &done2, &success2, &cacheable2);
  fetch2->set_response_headers(&response_headers2);
  fetcher.Fetch(url, &handler_, fetch2);
  EXPECT_TRUE(done2);
  EXPECT_TRUE(success2);
  EXPECT_EQ(body, content2);
  EXPECT_EQ(1, backend.fetch_count());
}

TEST_F(CacheUrlAsyncFetcherTest, CacheableUrl) {
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Second fetch hits initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // ... and no extra fetches or inserts are needed.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  cache_fetcher_->set_proactively_freshen_user_facing_request(true);
  // Advance the time so that cache is about to expire.
  timer_.AdvanceMs(ttl_ms_ - 3 * Timer::kMinuteMs);
  ClearStats();

  // Make sure that if the request that triggers proactive fetching is a HEAD
  // we don't mess stuff up.
  RequestHeaders head_headers;
  head_headers.CopyFrom(empty_request_headers_);
  head_headers.set_method(RequestHeaders::kHead);
  FetchAndValidate(cache_url_, head_headers, true, HttpStatus::kOK, "",
                   kBackendFetch, false);
  // Fetch hits initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // Background fetch is triggered to populate the cache with newer value.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // This one is a GET, so it should actually get the bits.
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Fetch hits initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // No fetch as cache is update with earlier background fetch.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
  cache_fetcher_->set_proactively_freshen_user_facing_request(false);

  // Induce a fetch failure so we are forced to serve stale data from the cache.
  mock_fetcher_.Disable();

  timer_.AdvanceMs(2 * ttl_ms_);
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, false,
                   HttpStatus::kNotFound, "", kBackendFetch, false);
  // Cache entry is stale, so we must fetch again. However, the fetch fails.
  // Since the fetcher returns a 404 which is not a server error, we don't
  // return stale content.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, counting_fetcher_.failure_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  // Re-enable the fetcher.
  mock_fetcher_.Enable();

  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Cache entry is stale, so we must fetch again. This time the fetch succeeds.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  // Advance the time so that the response put into cache is now stale.
  timer_.AdvanceMs(2 * ttl_ms_);
  ClearStats();
  ResponseHeaders bad_headers;
  bad_headers.set_first_line(1, 1, 500, "Internal Server Error");
  bad_headers.SetDate(timer_.NowMs());
  mock_fetcher_.SetResponse(cache_url_, bad_headers, bad_body_);
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kFallbackFetch, false);
  // Since a fallback is present in cache, we don't serve out the 500 and
  // instead serve out the stale response.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(1, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // Disable serving of stale content if the fetch fails.
  cache_fetcher_->set_serve_stale_if_fetch_error(false);
  FetchAndValidate(cache_url_, empty_request_headers_, true,
                   HttpStatus::kInternalServerError, bad_body_, kBackendFetch,
                   false);
  // Since serving of stale content is disabled, we serve out the 500 instead
  // of the fallback value.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  // Enable serving of stale content if the fetch fails.
  cache_fetcher_->set_serve_stale_if_fetch_error(true);

  // Clear the LRU cache so that no fallback is available any more.
  lru_cache_.Clear();
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true,
                   HttpStatus::kInternalServerError, bad_body_, kBackendFetch,
                   false);
  // The fallback response is no longer available, hence we serve out the 500.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, ServeStaleContentWhileRevalidate) {
  // First css request to warm the cache.
  ExpectCache(cache_css_url_, cache_body_);
  ClearStats();

  cache_fetcher_->set_serve_stale_while_revalidate_threshold_sec(
      Timer::kDayMs * Timer::kSecondMs);
  // Advance the time so that values in cache is expired.
  timer_.AdvanceMs(ttl_ms_ + Timer::kHourMs);
  ClearStats();
  FetchAndValidate(cache_css_url_, empty_request_headers_, true,
                   HttpStatus::kOK, cache_body_,
                   kServeStaleContentWhileRevalidate, true);
  // Fetch hits initial cache lookup ...
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // Background fetch is triggered to populate the cache with newer value.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
  // Stale content is served.
  EXPECT_EQ(
      1, cache_fetcher_->fallback_responses_served_while_revalidate()->Get());

  ClearStats();
  FetchAndValidate(cache_css_url_, empty_request_headers_, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // Fetch hits initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // No fetch as cache is update with earlier background fetch.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
  EXPECT_EQ(
      0, cache_fetcher_->fallback_responses_served_while_revalidate()->Get());

  // First html request to warm the cache.
  ExpectCache(cache_url_, cache_body_);
  ClearStats();

  // Advance the time so that values in cache is expired.
  timer_.AdvanceMs(ttl_ms_ + Timer::kHourMs);
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Fetch hits initial cache lookup ...
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // Fetch is triggered to populate the cache with newer value.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
  // Stale content is not served for html requests.
  EXPECT_EQ(
      0, cache_fetcher_->fallback_responses_served_while_revalidate()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CachingWithHttpsHtmlCachingEnabled) {
  // With caching of html on https enabled, both html and css hosted on https
  // get cached.
  ClearStats();
  ExpectCache(cache_https_html_url_, cache_body_);

  ClearStats();
  ExpectServedFromCache(cache_https_html_url_, cache_body_);

  ClearStats();
  ExpectCache(cache_https_css_url_, cache_body_);

  ClearStats();
  ExpectServedFromCache(cache_https_css_url_, cache_body_);
}

TEST_F(CacheUrlAsyncFetcherTest, CachingWithHttpsHtmlCachingDisabled) {
  // With caching of html on https enabled, html hosted on https does not get
  // cached, while css does get cached.
  http_cache_->set_disable_html_caching_on_https(true);
  ClearStats();
  ExpectNoCacheWithOriginalCacheable(cache_https_html_url_, cache_body_);

  ClearStats();
  ExpectCache(cache_https_css_url_, cache_body_);

  ClearStats();
  ExpectServedFromCache(cache_https_css_url_, cache_body_);
}

TEST_F(CacheUrlAsyncFetcherTest, CacheableUrlCacheInvalidation) {
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Second fetch hits initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // ... and no extra fetches or inserts are needed.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  // Invalidate cache and fetch.
  cache_result_valid_ = false;
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Cache entry is invalid, so we must fetch again.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, NonCacheableUrl) {
  ClearStats();
  FetchAndValidate(nocache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   nocache_body_, kBackendFetch, false);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and we don't insert into cache because it's not cacheable.
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  // Same thing happens second time.
  ClearStats();
  FetchAndValidate(nocache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   nocache_body_, kBackendFetch, false);
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CheckEtags) {
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(etag_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  ClearStats();
  FetchAndValidate(etag_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Second fetch without the If-None-Match in the request hits initial cache
  // lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // ... and no extra fetches or inserts are needed.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Add(HttpAttributes::kIfNoneMatch, etag_);
  FetchAndValidate(etag_url_, request_headers, true, HttpStatus::kNotModified,
                   "", kBackendFetch, true);
  // The Etag matches and a 304 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Replace(HttpAttributes::kIfNoneMatch, "mismatch");
  FetchAndValidate(etag_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // The Etag does not match and a 200 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CheckLastModified) {
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(last_modified_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  ClearStats();
  FetchAndValidate(last_modified_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Second fetch without the If-Modified-Since in the request hits initial
  // cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // ... and no extra fetches or inserts are needed.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Add(HttpAttributes::kIfModifiedSince,
                      "Sat, 03 Apr 2010 18:51:26 GMT");
  FetchAndValidate(last_modified_url_, request_headers, true,
                   HttpStatus::kNotModified, "", kBackendFetch, true);
  // The last modified timestamp matches and a 304 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Replace(HttpAttributes::kIfModifiedSince,
                          "Sat, 02 Apr 2010 18:51:26 GMT");
  FetchAndValidate(last_modified_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // The last modified timestamp does not match and a 200 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CheckEtagAndLastModified) {
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  ClearStats();
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // Second fetch without the If-Modified-Since in the request hits initial
  // cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // ... and no extra fetches or inserts are needed.
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Add(HttpAttributes::kIfModifiedSince,
                      "Sat, 03 Apr 2010 18:51:26 GMT");
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kNotModified, "", kBackendFetch, true);
  // The last modified timestamp matches and a 304 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Add(HttpAttributes::kIfNoneMatch, "mismatch");
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // Even though the last modified timestamp matches, the Etag doesn't match
  // and a 200 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());

  ClearStats();
  request_headers.RemoveAll(HttpAttributes::kIfNoneMatch);
  request_headers.Replace(HttpAttributes::kIfModifiedSince,
                          "Sat, 02 Apr 2010 18:51:26 GMT");
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // The last modified timestamp does not match and a 200 is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  ClearStats();
  request_headers.Add(HttpAttributes::kIfNoneMatch, etag_);
  FetchAndValidate(etag_and_last_modified_url_, request_headers, true,
                   HttpStatus::kNotModified, "", kBackendFetch, true);
  // The etag matches even though the last modified timestamp doesn't and a 304
  // is served out.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CheckLastModifiedBased304Freshening) {
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(conditional_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(4, counting_fetcher_.byte_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());

  ClearStats();
  // Advance past expiration.
  timer_.AdvanceMs(2 * ttl_ms_);
  FetchAndValidate(conditional_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // Second fetch without the If-Modified-Since in the request finds the expired
  // entry in cache, uses the Last-Modified header stored there in the outgoing
  // fetch ...
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... receives a 304 from the backend and updates the cache.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(1, cache_fetcher_->num_conditional_refreshes()->Get());

  ClearStats();
  FetchAndValidate(conditional_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());

  ClearStats();
  // Advance past expiration.
  timer_.AdvanceMs(2 * ttl_ms_);
  // Send a request which already has an If-Modified-Since which is different
  // from the one in the cache and the fetcher.
  request_headers.Replace(HttpAttributes::kIfModifiedSince,
                          "Sat, 02 Apr 2010 18:51:26 GMT");
  FetchAndValidate(conditional_last_modified_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // The last modified timestamp does not match and a 200 is served out.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(4, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, CheckEtagBased304Freshening) {
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(conditional_etag_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(4, counting_fetcher_.byte_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());

  ClearStats();
  // Advance past expiration.
  timer_.AdvanceMs(2 * ttl_ms_);
  FetchAndValidate(conditional_etag_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // Second fetch without the If-None-Match in the request finds the expired
  // entry in cache, uses the Etag header stored there in the outgoing fetch ...
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... receives a 304 from the backend and updates the cache.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(1, cache_fetcher_->num_conditional_refreshes()->Get());

  ClearStats();
  // Advance past expiration.
  timer_.AdvanceMs(2 * ttl_ms_);
  // Send a request which already has an If-None-Match which is different
  // from the one in the cache and the fetcher.
  request_headers.Replace(HttpAttributes::kIfNoneMatch, "blah");
  FetchAndValidate(conditional_etag_url_, request_headers, true,
                   HttpStatus::kOK, cache_body_, kBackendFetch, true);
  // The last modified timestamp does not match and a 200 is served out.
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(4, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, Check304FresheningModifiedImplicitCacheTtl) {
  // First fetch misses initial cache lookup. The fetch succeeds and the result
  // is inserted in cache.
  RequestHeaders request_headers;
  ClearStats();
  FetchAndValidate(implicit_cache_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(4, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());

  ResponseHeaders response_headers;
  NullMessageHandler message_handler;
  HTTPValue value;
  StringPiece contents;
  ConstStringStarVector values;

  // Lookup the url in the cache and confirm the implicit cache ttl and the
  // max-age values are as expected.
  HTTPCache::FindResult found =
      Find(implicit_cache_url_, &value, &response_headers, &message_handler);
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kFound, kFetchStatusOK), found);
  EXPECT_TRUE(response_headers.headers_complete());
  EXPECT_TRUE(value.ExtractContents(&contents));
  EXPECT_TRUE(response_headers.Lookup(HttpAttributes::kCacheControl, &values));
  EXPECT_EQ(static_cast<size_t>(1), values.size());
  EXPECT_EQ(GoogleString("max-age=500"), *(values[0]));
  EXPECT_EQ(cache_body_, contents);

  // Second fetch misses the cache. A conditional fetch is done and the result
  // is inserted in the cache again. Implicit cache ttl is still the same, and
  // hence the max-age is the same as well.
  ClearStats();
  // Advancing by implicit_cache_ttl_ms_.
  timer_.AdvanceMs(implicit_cache_ttl_ms_);
  FetchAndValidate(implicit_cache_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(1, cache_fetcher_->num_conditional_refreshes()->Get());

  // Lookup the url in the cache and confirm the implicit cache ttl and max-age
  // values have not changed.
  found =
      Find(implicit_cache_url_, &value, &response_headers, &message_handler);
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kFound, kFetchStatusOK), found);
  EXPECT_TRUE(response_headers.headers_complete());
  EXPECT_TRUE(value.ExtractContents(&contents));
  EXPECT_TRUE(response_headers.Lookup(HttpAttributes::kCacheControl, &values));
  EXPECT_EQ(static_cast<size_t>(1), values.size());
  EXPECT_EQ(GoogleString("max-age=500"), *(values[0]));
  EXPECT_EQ(cache_body_, contents);

  // Change the value of the implicit cache ttl to some other value.
  // Confirm that the new response after the conditional fetch is now
  // inserted in the cache with the new implicit cache ttl and max-age.
  implicit_cache_ttl_ms_ = 700 * Timer::kSecondMs;
  ClearStats();
  // Advancing by implicit_cache_ttl_ms_.
  timer_.AdvanceMs(implicit_cache_ttl_ms_);
  FetchAndValidate(implicit_cache_url_, request_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  EXPECT_EQ(1, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, counting_fetcher_.byte_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(1, cache_fetcher_->num_conditional_refreshes()->Get());

  found =
      Find(implicit_cache_url_, &value, &response_headers, &message_handler);
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kFound, kFetchStatusOK), found);
  EXPECT_TRUE(response_headers.headers_complete());
  EXPECT_TRUE(value.ExtractContents(&contents));
  EXPECT_TRUE(response_headers.Lookup(HttpAttributes::kCacheControl, &values));
  EXPECT_EQ(static_cast<size_t>(1), values.size());
  EXPECT_EQ(GoogleString("max-age=700"), *(values[0]));
  EXPECT_EQ(cache_body_, contents);
}

// A proxy's cache hit on an entry the module fetched itself keeps the max-age
// derived for a response that stated no lifetime, as the proxy's own stored
// responses carry it.
TEST_F(CacheUrlAsyncFetcherTest, ProxyHitOnModuleFetchedEntryKeepsMaxAge) {
  const char kUrl[] = "http://www.example.com/fetched.css";
  ResponseHeaders headers(http_options_);
  headers.SetStatusAndReason(HttpStatus::kOK);
  headers.Add(HttpAttributes::kContentType, kContentTypeCss.mime_type());
  headers.SetDate(timer_.NowMs());
  headers.ComputeCaching();
  ASSERT_TRUE(headers.Has(HttpAttributes::kExpires));
  HTTPValue value;
  value.SetHeaders(&headers);
  value.Write("fetched", &handler_);
  http_cache_->PutFetchedInput(kUrl, fragment_, RequestHeaders::Properties(),
                               http_options_, &value, &handler_);

  GoogleString content;
  bool done = false, success = false, cacheable = false;
  ResponseHeaders served(http_options_);
  MockFetch* fetch =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content, &done, &success, &cacheable);
  fetch->set_response_headers(&served);
  cache_fetcher_->Fetch(kUrl, &handler_, fetch);
  ASSERT_TRUE(done);
  EXPECT_EQ("fetched", content);
  const char* cache_control = served.Lookup1(HttpAttributes::kCacheControl);
  ASSERT_NE(nullptr, cache_control);
  EXPECT_TRUE(StringCaseStartsWith(cache_control, "max-age=")) << cache_control;
}

TEST_F(CacheUrlAsyncFetcherTest, FetchFailedNoIgnore) {
  cache_fetcher_->set_ignore_recent_fetch_failed(false);

  ClearStats();
  FetchAndValidate(bad_url_, empty_request_headers_, true,
                   HttpStatus::kNotFound, bad_body_, kBackendFetch, false);
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  http_cache_->RememberFailure(bad_url_, fragment_, kFetchStatusOtherError,
                               &handler_);
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  // bad_url_, is not fetched the second time.
  ClearStats();
  FetchAndValidate(bad_url_, empty_request_headers_, false,
                   HttpStatus::kNotFound, "", kBackendFetch, true);
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, FetchFailedIgnore) {
  cache_fetcher_->set_ignore_recent_fetch_failed(true);

  ClearStats();
  FetchAndValidate(bad_url_, empty_request_headers_, true,
                   HttpStatus::kNotFound, bad_body_, kBackendFetch, false);
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());

  http_cache_->RememberFailure(bad_url_, fragment_, kFetchStatusOtherError,
                               &handler_);
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());

  // bad_url_, is fetched again the second time.
  ClearStats();
  FetchAndValidate(bad_url_, empty_request_headers_, true,
                   HttpStatus::kNotFound, bad_body_, kBackendFetch, false);
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, NoCacheEmpty) {
  const char url[] = "http://www.example.com/empty.html";
  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  int ttl_ms = 5 * Timer::kMinuteMs;
  response_headers.SetDateAndCaching(timer_.NowMs(), ttl_ms);

  GoogleString empty_contents = "";
  mock_fetcher_.SetResponse(url, response_headers, empty_contents);
  FetchAndValidate(url, empty_request_headers_, true, HttpStatus::kOK,
                   empty_contents, kBackendFetch, false);

  GoogleString non_empty_contents = "foobar";
  mock_fetcher_.SetResponse(url, response_headers, non_empty_contents);
  // cache_url_fetcher did not remember the empty contents.
  FetchAndValidate(url, empty_request_headers_, true, HttpStatus::kOK,
                   non_empty_contents, kBackendFetch, true);
}

TEST_F(CacheUrlAsyncFetcherTest, CacheNonEmpty) {
  // Companion test to NoCacheEmpty to make sure we are caching non-empty
  // through the same flow.
  const char url[] = "http://www.example.com/non_empty.html";
  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  int ttl_ms = 5 * Timer::kMinuteMs;
  response_headers.SetDateAndCaching(timer_.NowMs(), ttl_ms);

  GoogleString original_contents = "foo";
  mock_fetcher_.SetResponse(url, response_headers, original_contents);
  FetchAndValidate(url, empty_request_headers_, true, HttpStatus::kOK,
                   original_contents, kBackendFetch, true);

  GoogleString new_contents = "foobar";
  mock_fetcher_.SetResponse(url, response_headers, new_contents);
  // cache_url_fetcher did remember the original content.
  FetchAndValidate(url, empty_request_headers_, true, HttpStatus::kOK,
                   original_contents, kBackendFetch, true);
}

TEST_F(CacheUrlAsyncFetcherTest, NoCacheHtmlOnEmptyHeader) {
  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  response_headers.SetDate(timer_.NowMs());
  response_headers.RemoveAll(HttpAttributes::kCacheControl);
  const char url[] = "http://www.example.com/foo.html";
  mock_fetcher_.SetResponse(url, response_headers, "foo");

  ExpectNoCache(url, "foo");
}

TEST_F(CacheUrlAsyncFetcherTest, DoCacheHtmlOnEmptyHeader) {
  // When an option is set. We do cache things with no caching headers.
  cache_fetcher_->set_default_cache_html(true);

  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  response_headers.SetDate(timer_.NowMs());
  response_headers.RemoveAll(HttpAttributes::kCacheControl);
  const char url[] = "http://www.example.com/foo.html";
  mock_fetcher_.SetResponse(url, response_headers, "foo");

  ExpectCache(url, "foo");
}

// Even when set_default_cache_html(true), we still don't cache responses
// with Set-Cookie headers.
TEST_F(CacheUrlAsyncFetcherTest, NoCacheSetCookie) {
  cache_fetcher_->set_default_cache_html(true);

  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  response_headers.SetDate(timer_.NowMs());
  response_headers.RemoveAll(HttpAttributes::kCacheControl);
  response_headers.Add(HttpAttributes::kSetCookie, "foo=bar");
  const char url[] = "http://www.example.com/foo.html";
  mock_fetcher_.SetResponse(url, response_headers, "foo");

  ExpectNoCache(url, "foo");
}

// A response that sets a cookie is passed through but not stored, whatever
// its type and lifetime.
TEST_F(CacheUrlAsyncFetcherTest, ResponseSettingACookieIsNotStored) {
  const char kUrl[] = "http://www.example.com/sets/cookie";
  for (const char* content_type :
       {"application/javascript", "text/css", "image/png"}) {
    for (const char* cache_control :
         {"max-age=600", "public, max-age=600", "max-age=600, s-maxage=600"}) {
      SCOPED_TRACE(StrCat(content_type, " / ", cache_control));
      lru_cache_.Clear();
      ResponseHeaders headers;
      headers.SetStatusAndReason(HttpStatus::kOK);
      headers.SetDate(timer_.NowMs());
      headers.Add(HttpAttributes::kContentType, content_type);
      headers.Add(HttpAttributes::kCacheControl, cache_control);
      headers.Add(HttpAttributes::kSetCookie, "session=1");
      mock_fetcher_.SetResponse(kUrl, headers, "answer");
      ExpectNoCache(kUrl, "answer");
    }
  }
  lru_cache_.Clear();
}

TEST_F(CacheUrlAsyncFetcherTest, CachePublicSansTtl) {
  // TODO(sligocki): Should this work without default_cache_html == true?
  cache_fetcher_->set_default_cache_html(true);

  ResponseHeaders response_headers;
  SetDefaultHeaders(kContentTypeHtml, &response_headers);
  response_headers.SetDate(timer_.NowMs());
  response_headers.Replace(HttpAttributes::kCacheControl, "public");
  const char url[] = "http://www.example.com/foo.html";
  mock_fetcher_.SetResponse(url, response_headers, "foo");

  ExpectCache(url, "foo");
}

TEST_F(CacheUrlAsyncFetcherTest, CacheVaryForNonHtml) {
  // The content type here is image/png.

  RequestHeaders request_headers_with_cookies;
  request_headers_with_cookies.Add(HttpAttributes::kCookie, "c");

  // Respect Vary is disabled. Vary: Accept-Encoding is cached.
  mutable_vary_headers_.Add(HttpAttributes::kVary, "Accept-Encoding");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Accept-Encoding is cached.
  cache_fetcher_->set_respect_vary(true);
  http_options_.respect_vary = true;
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Accept-Encoding,User-Agent is not cached.
  mutable_vary_headers_.Add(HttpAttributes::kVary, "User-Agent");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is disabled. Vary: Accept-Encoding,User-Agent is still not
  // cached: the fetch carried the client's own request headers.
  cache_fetcher_->set_respect_vary(false);
  http_options_.respect_vary = false;
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is disabled, but we still respect Vary: Cookie for
  // non-html, whether or not the request has cookies.
  mutable_vary_headers_.Replace(HttpAttributes::kVary, "Cookie");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Cookie is not cached.
  cache_fetcher_->set_respect_vary(true);
  http_options_.respect_vary = true;
  ExpectNoCache(vary_url_, vary_body_);

  // Without clearing the cache send a request with cookies in the request. This
  // is not served from cache.
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Cookie is not cached.
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);
  lru_cache_.Clear();

  // Respect Vary is disabled, but Vary: Cookie is still not cached.
  cache_fetcher_->set_respect_vary(false);
  http_options_.respect_vary = false;
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);

  // Without clearing the cache, change respect vary to true. We should not
  // fetch the response that was inserted into the cache above.
  cache_fetcher_->set_respect_vary(true);
  http_options_.respect_vary = true;
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);

  lru_cache_.Clear();
}

// gzip is the only content coding the cache can undo for a client that did
// not ask for it, so a response in any other coding is not stored.
TEST_F(CacheUrlAsyncFetcherTest, ResponseInNonGzipContentCodingIsNotCached) {
  mutable_vary_headers_.Add(HttpAttributes::kVary, "Accept-Encoding");
  for (const char* coding :
       {"br", "zstd", "deflate", "br, gzip", "gzip, gzip"}) {
    mutable_vary_headers_.Replace(HttpAttributes::kContentEncoding, coding);
    mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
    ExpectNoCache(vary_url_, vary_body_);
    lru_cache_.Clear();
  }
  // A response without a real coding is still stored.
  mutable_vary_headers_.Replace(HttpAttributes::kContentEncoding, "identity");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();
}

// A gzip response is stored once and adapted to each client on a hit:
// served as stored to a client that accepts gzip, inflated for one that
// does not.
TEST_F(CacheUrlAsyncFetcherTest, SingleGzipResponseIsCachedAndAdapted) {
  const GoogleString url = "http://www.example.com/gzipped.css";
  const char kStyles[] = ".a { color: red; } .b { color: blue; }";
  GoogleString gzipped;
  StringWriter writer(&gzipped);
  ASSERT_TRUE(GzipInflater::Deflate(kStyles, GzipInflater::kGzip, &writer));
  ResponseHeaders gzip_headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &gzip_headers);
  gzip_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  gzip_headers.ComputeCaching();
  mock_fetcher_.SetResponse(url, gzip_headers, gzipped);
  // Keep gzip in the cache rather than inflating it on the way in.
  http_cache_->SetCompressionLevel(9);

  struct Expectation {
    bool accepts_gzip;
    int origin_fetches;
    const char* content_encoding;
    StringPiece body;
  };
  const Expectation kSteps[] = {
      {true, 1, HttpAttributes::kGzip, gzipped},  // Miss: filled from origin.
      {true, 0, HttpAttributes::kGzip, gzipped},  // Hit, as stored.
      {false, 0, nullptr, kStyles},               // Hit, inflated.
  };
  for (const Expectation& step : kSteps) {
    ClearStats();
    RequestContextPtr context(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    context->SetAcceptsGzip(step.accepts_gzip);
    StringAsyncFetch fetch(context);
    if (step.accepts_gzip) {
      fetch.request_headers()->Add(HttpAttributes::kAcceptEncoding,
                                   HttpAttributes::kGzip);
    }
    cache_fetcher_->Fetch(url, &handler_, &fetch);
    ASSERT_TRUE(fetch.done());
    EXPECT_TRUE(fetch.success());
    EXPECT_EQ(step.origin_fetches, counting_fetcher_.fetch_count());
    EXPECT_STREQ(step.content_encoding, fetch.response_headers()->Lookup1(
                                            HttpAttributes::kContentEncoding));
    EXPECT_EQ(step.body, fetch.buffer());
  }
}

// A cache-filling fetch asks the origin for gzip or for no content coding.
TEST_F(CacheUrlAsyncFetcherTest, CacheFillingFetchAsksOriginForGzipOrNothing) {
  const struct {
    const char* client_offers;
    const char* origin_receives;
  } kCases[] = {
      {"gzip, deflate, br", "gzip"},
      {"br;q=1.0, gzip", "gzip"},
      {"br, zstd", ""},
      {"deflate", ""},
      {"", ""},
  };
  for (const auto& c : kCases) {
    lru_cache_.Clear();
    ClearStats();
    StringAsyncFetch fetch(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    if (*c.client_offers != '\0') {
      fetch.request_headers()->Add(HttpAttributes::kAcceptEncoding,
                                   c.client_offers);
    }
    cache_fetcher_->Fetch(cache_css_url_, &handler_, &fetch);
    ASSERT_TRUE(fetch.done()) << c.client_offers;
    EXPECT_EQ(1, counting_fetcher_.fetch_count()) << c.client_offers;
    EXPECT_EQ(c.origin_receives, mock_fetcher_.last_accept_encoding())
        << c.client_offers;
  }
}

// The background freshen of an entry about to expire carries the client's
// request headers too, and is held to the same rule.
TEST_F(CacheUrlAsyncFetcherTest, BackgroundFreshenAsksOriginForGzipOrNothing) {
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  cache_fetcher_->set_proactively_freshen_user_facing_request(true);
  timer_.AdvanceMs(ttl_ms_ - 3 * Timer::kMinuteMs);

  ClearStats();
  RequestHeaders client_headers;
  client_headers.Add(HttpAttributes::kAcceptEncoding, "zstd, gzip, br");
  FetchAndValidate(cache_url_, client_headers, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Served from the cache; the only origin request is the freshen.
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ("gzip", mock_fetcher_.last_accept_encoding());
}

// A stored copy in a coding the cache cannot adapt, as written before the
// cache refused to store one, is never served: neither as a hit nor as the
// stale fallback when the origin fails.  It is fetched again instead.
TEST_F(CacheUrlAsyncFetcherTest, StoredCopyInOtherCodingIsFetchedAgain) {
  const char kStoredCopy[] = "stored copy in another coding";
  ResponseHeaders coded_headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &coded_headers);
  coded_headers.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  coded_headers.Add(HttpAttributes::kContentEncoding, "br");
  coded_headers.ComputeCaching();
  RequestHeaders::Properties no_properties;
  http_cache_->Put(cache_css_url_, fragment_, no_properties,
                   ResponseHeaders::kRespectVaryOnResources, &coded_headers,
                   kStoredCopy, &handler_);

  ClearStats();
  StringAsyncFetch fresh_fetch(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  cache_fetcher_->Fetch(cache_css_url_, &handler_, &fresh_fetch);
  ASSERT_TRUE(fresh_fetch.done());
  EXPECT_TRUE(fresh_fetch.success());
  EXPECT_EQ(cache_body_, fresh_fetch.buffer());
  EXPECT_FALSE(
      fresh_fetch.response_headers()->Has(HttpAttributes::kContentEncoding));
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());

  // Stale: with the origin failing, the stale copy must not be the fallback.
  lru_cache_.Clear();
  http_cache_->Put(cache_css_url_, fragment_, no_properties,
                   ResponseHeaders::kRespectVaryOnResources, &coded_headers,
                   kStoredCopy, &handler_);
  timer_.AdvanceMs(200 * Timer::kSecondMs);
  mock_fetcher_.Disable();
  ClearStats();
  StringAsyncFetch stale_fetch(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  cache_fetcher_->Fetch(cache_css_url_, &handler_, &stale_fetch);
  ASSERT_TRUE(stale_fetch.done());
  EXPECT_FALSE(stale_fetch.success());
  EXPECT_EQ(StringPiece::npos,
            StringPiece(stale_fetch.buffer()).find(kStoredCopy));
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
  mock_fetcher_.Enable();
}

// A fetch through this fetcher goes to the origin with the client's own
// request headers, so an answer the origin says varies on them is that
// client's alone.  With RespectVary off (the default) it must still not be
// stored and handed to the next client.
TEST_F(CacheUrlAsyncFetcherTest, AnswerVaryingOnClientHeadersIsNotShared) {
  ASSERT_FALSE(cache_fetcher_->respect_vary());
  ASSERT_FALSE(http_options_.respect_vary);

  RequestHeaders first_client;
  first_client.Add(HttpAttributes::kAccept, "image/webp,*/*");
  first_client.Add(HttpAttributes::kOrigin, "http://one.example.com");
  RequestHeaders second_client;

  for (const char* vary :
       {"Accept", "Origin", "accept", "Accept-Encoding, Origin", "*"}) {
    SCOPED_TRACE(vary);
    mutable_vary_headers_.Replace(HttpAttributes::kVary, vary);
    mutable_vary_headers_.ComputeCaching();
    mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_,
                              "first client's answer");
    // Fetched from the origin both times, never inserted.
    ExpectNoCacheWithRequestHeaders(vary_url_, "first client's answer",
                                    first_client);

    // The next client gets the origin's answer for its own request.
    mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_,
                              "second client's answer");
    ClearStats();
    FetchAndValidate(vary_url_, second_client, true, HttpStatus::kOK,
                     "second client's answer", kBackendFetch, false);
    EXPECT_EQ(1, counting_fetcher_.fetch_count());
    EXPECT_EQ(0, http_cache_->cache_hits()->Get());
    lru_cache_.Clear();
  }

  // Answers that vary on nothing, or only on Accept-Encoding, are still
  // stored and shared.
  mutable_vary_headers_.RemoveAll(HttpAttributes::kVary);
  mutable_vary_headers_.ComputeCaching();
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCacheWithRequestHeaders(vary_url_, vary_body_, first_client);
  lru_cache_.Clear();

  mutable_vary_headers_.Replace(HttpAttributes::kVary,
                                HttpAttributes::kAcceptEncoding);
  mutable_vary_headers_.ComputeCaching();
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCacheWithRequestHeaders(vary_url_, vary_body_, first_client);
  lru_cache_.Clear();
}

// An entry stored from a response served to a client, before the store side
// refused ones that vary on the request, is not served on a lookup either.
// One the module fetched itself still is, under the configured RespectVary.
TEST_F(CacheUrlAsyncFetcherTest, StoredClientAnswerVaryingOnRequestIsAMiss) {
  ASSERT_FALSE(cache_fetcher_->respect_vary());
  for (bool fetched_input : {false, true}) {
    SCOPED_TRACE(fetched_input ? "module-fetched" : "served to a client");
    lru_cache_.Clear();
    ResponseHeaders stored(http_options_);
    stored.CopyFrom(mutable_vary_headers_);
    stored.Replace(HttpAttributes::kVary, HttpAttributes::kAccept);
    stored.ComputeCaching();
    HTTPValue value;
    value.SetHeaders(&stored);
    value.Write("stored answer", &handler_);
    if (fetched_input) {
      http_cache_->PutFetchedInput(vary_url_, fragment_,
                                   RequestHeaders::Properties(), http_options_,
                                   &value, &handler_);
    } else {
      http_cache_->Put(vary_url_, fragment_, RequestHeaders::Properties(),
                       http_options_, &value, &handler_);
    }
    mock_fetcher_.SetResponse(vary_url_, stored, "origin answer");

    // With a backend: a miss, answered by the origin for this client.
    RequestHeaders client;
    client.Add(HttpAttributes::kAccept, "image/webp,*/*");
    ClearStats();
    FetchAndValidate(vary_url_, client, true, HttpStatus::kOK,
                     fetched_input ? "stored answer" : "origin answer",
                     kBackendFetch, fetched_input);
    EXPECT_EQ(fetched_input ? 1 : 0, http_cache_->cache_hits()->Get());
    EXPECT_EQ(fetched_input ? 0 : 1, counting_fetcher_.fetch_count());

    // Cache only, as in-place serving at the origin looks it up: not found.
    if (!fetched_input) {
      CacheUrlAsyncFetcher cache_only(&mock_hasher_, &lock_manager_,
                                      http_cache_.get(), fragment_,
                                      &mock_async_op_hooks_, nullptr);
      StringAsyncFetch fetch(
          RequestContext::NewTestRequestContext(thread_system_.get()));
      cache_only.Fetch(vary_url_, &handler_, &fetch);
      EXPECT_TRUE(fetch.done());
      EXPECT_FALSE(fetch.success());
      EXPECT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus,
                fetch.response_headers()->status_code());
    }
  }
  lru_cache_.Clear();
}

// The answer to a request that carried a cookie may be that visitor's own:
// it is stored for other requests only when the origin marks it shareable.
TEST_F(CacheUrlAsyncFetcherTest, CookieRequestAnswerIsSharedOnlyWhenMarked) {
  const char kUrl[] = "http://www.example.com/cookie/answer";
  struct Case {
    const char* content_type;
    const char* cache_control;  // nullptr: none
    bool stored_for_cookie;
    bool stored_without_cookie;
  };
  const Case kCases[] = {
      {"application/json", "max-age=600", false, true},
      {"application/json", "public, max-age=600", true, true},
      {"text/html", "max-age=600, s-maxage=600", true, true},
      {"text/html", "max-age=600, s-maxage=600, s-maxage=600", false, true},
      // An unreadable lifetime makes the response stale, so it is stored
      // for no request at all.
      {"text/html", "max-age=600, s-maxage=abc", false, false},
      {"application/unknown", "max-age=600", false, true},
      {"image/png", "max-age=600", true, true},
      {"text/css; charset=utf-8", "max-age=600", true, true},
      {"image/png", nullptr, false, true},  // the implicit lifetime only
  };
  RequestHeaders cookie;
  cookie.Add(HttpAttributes::kCookie, "session=1");
  RequestHeaders empty_cookie;
  empty_cookie.Add(HttpAttributes::kCookie, "");
  ASSERT_TRUE(empty_cookie.GetProperties().has_cookie);
  RequestHeaders cookie2;
  cookie2.Add(HttpAttributes::kCookie2, "$Version=1");
  RequestHeaders no_cookie;

  for (const Case& c : kCases) {
    for (const RequestHeaders* request :
         {&cookie, &empty_cookie, &cookie2, &no_cookie}) {
      SCOPED_TRACE(
          StrCat(c.content_type, " / ",
                 c.cache_control == nullptr ? "(none)" : c.cache_control,
                 request == &no_cookie ? " / no cookie" : " / cookie"));
      lru_cache_.Clear();
      ResponseHeaders headers;
      headers.SetStatusAndReason(HttpStatus::kOK);
      headers.SetDate(timer_.NowMs());
      headers.Add(HttpAttributes::kContentType, c.content_type);
      if (c.cache_control != nullptr) {
        headers.Add(HttpAttributes::kCacheControl, c.cache_control);
      }
      mock_fetcher_.SetResponse(kUrl, headers, "answer");
      if (request == &no_cookie ? c.stored_without_cookie
                                : c.stored_for_cookie) {
        ExpectCacheWithRequestHeaders(kUrl, "answer", *request);
      } else {
        ExpectNoCacheWithRequestHeaders(kUrl, "answer", *request);
      }
    }
  }
  lru_cache_.Clear();
}

// A background freshen repeats the request that triggered it, cookie
// included, and stores its answer under the same rule.
TEST_F(CacheUrlAsyncFetcherTest, CookieTriggeredFreshenFollowsTheCookieRule) {
  const char kUrl[] = "http://www.example.com/cookie/freshen.json";
  ResponseHeaders headers;
  headers.SetStatusAndReason(HttpStatus::kOK);
  headers.Add(HttpAttributes::kContentType, "application/json");
  headers.SetDateAndCaching(timer_.NowMs(), ttl_ms_);
  mock_fetcher_.SetResponse(kUrl, headers, "anonymous answer");
  // Stored for a request without a cookie.
  ExpectCache(kUrl, "anonymous answer");

  cache_fetcher_->set_proactively_freshen_user_facing_request(true);
  timer_.AdvanceMs(ttl_ms_ - 3 * Timer::kMinuteMs);
  headers.SetDateAndCaching(timer_.NowMs(), ttl_ms_);
  mock_fetcher_.SetResponse(kUrl, headers, "this visitor's answer");

  RequestHeaders cookie;
  cookie.Add(HttpAttributes::kCookie, "session=1");
  ClearStats();
  // Served from the cache; the freshen it starts shares this request's log
  // record, which records that its answer was not stored.
  FetchAndValidate(kUrl, cookie, true, HttpStatus::kOK, "anonymous answer",
                   kBackendFetch, false);
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  // The freshen ran, with the cookie, and did not store its answer.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  cache_fetcher_->set_proactively_freshen_user_facing_request(false);

  ClearStats();
  FetchAndValidate(kUrl, empty_request_headers_, true, HttpStatus::kOK,
                   "anonymous answer", kBackendFetch, true);
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  lru_cache_.Clear();
}

// An entry stored by an earlier version, without the current generation
// stamp, may have been stored for a request that carried a cookie: it is not
// served.  A current entry for the same response is.
TEST_F(CacheUrlAsyncFetcherTest, ClientEntryFromAnEarlierVersionIsAMiss) {
  const char kUrl[] = "http://www.example.com/cookie/earlier.png";
  ResponseHeaders headers(http_options_);
  headers.SetStatusAndReason(HttpStatus::kOK);
  headers.Add(HttpAttributes::kContentType, "image/png");
  headers.SetDateAndCaching(timer_.NowMs(), ttl_ms_);
  headers.Add(HttpAttributes::kEtag, "\"earlier\"");
  headers.ComputeCaching();
  HTTPValue earlier;
  earlier.SetHeaders(&headers);
  earlier.Write("earlier answer", &handler_);
  ASSERT_FALSE(earlier.IsCurrentClientEntry());
  lru_cache_.Put(http_cache_->CompositeKey(kUrl, fragment_), earlier.share());
  mock_fetcher_.SetResponse(kUrl, headers, "origin answer");

  ClearStats();
  FetchAndValidate(kUrl, empty_request_headers_, true, HttpStatus::kOK,
                   "origin answer", kBackendFetch, true);
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // The answer stored now carries the stamp and is served.
  ClearStats();
  FetchAndValidate(kUrl, empty_request_headers_, true, HttpStatus::kOK,
                   "origin answer", kBackendFetch, true);
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  lru_cache_.Clear();
}

TEST_F(CacheUrlAsyncFetcherTest, CacheVaryForHtml) {
  // The content type here is text/html. Unlike PNG and other resources, we
  // always respect Vary:Cookie on HTML even if RespectVary is off.

  mutable_vary_headers_.Replace(HttpAttributes::kContentType,
                                kContentTypeHtml.mime_type());

  RequestHeaders request_headers_with_cookies;
  request_headers_with_cookies.Add(HttpAttributes::kCookie, "c");

  // Respect Vary is disabled. Vary: Accept-Encoding is cached.
  mutable_vary_headers_.Add(HttpAttributes::kVary, "Accept-Encoding");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Accept-Encoding is cached.
  cache_fetcher_->set_respect_vary(true);
  http_options_.respect_vary = true;
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Accept-Encoding,User-Agent is not cached.
  mutable_vary_headers_.Add(HttpAttributes::kVary, "User-Agent");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is disabled. Vary: Accept-Encoding,User-Agent is not cached.
  cache_fetcher_->set_respect_vary(false);
  http_options_.respect_vary = false;
  ExpectNoCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is disabled. Vary: Cookie is cached. Note that the request has
  // no cookies.
  mutable_vary_headers_.Replace(HttpAttributes::kVary, "Cookie");
  mock_fetcher_.SetResponse(vary_url_, mutable_vary_headers_, vary_body_);
  ExpectCache(vary_url_, vary_body_);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Cookie is cached. Note that the request has
  // no cookies.
  cache_fetcher_->set_respect_vary(true);
  http_options_.respect_vary = true;
  ExpectCache(vary_url_, vary_body_);

  // Without clearing the cache send a request with cookies in the request. This
  // is not served from cache.
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);
  lru_cache_.Clear();

  // Respect Vary is enabled. Vary: Cookie is not cached since the request
  // has cookies set.
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);
  lru_cache_.Clear();

  // Respect Vary is disabled. Vary: Cookie is not cached since the request has
  // cookies set.
  cache_fetcher_->set_respect_vary(false);
  http_options_.respect_vary = false;
  ExpectNoCacheWithRequestHeaders(vary_url_, vary_body_,
                                  request_headers_with_cookies);
  lru_cache_.Clear();
}

TEST_F(CacheUrlAsyncFetcherTest, HeadServedFromCache) {
  ClearStats();

  // Issue a HEAD request.
  RequestHeaders head_request;
  head_request.set_method(RequestHeaders::kHead);
  FetchAndValidate(cache_url_, head_request, true, HttpStatus::kOK, "",
                   kBackendFetch, false);
  // First fetch misses initial cache lookup ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... but should not be inserted into the cache ...
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // Issue another HEAD request.
  FetchAndValidate(cache_url_, head_request, true, HttpStatus::kOK, "",
                   kBackendFetch, false);
  // Second fetch should miss again ...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // Now issue a GET.
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Should miss the cache.
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(0, http_cache_->cache_hits()->Get());
  EXPECT_EQ(1, http_cache_->cache_misses()->Get());
  // ... succeeds at fetch ...
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  // ... and inserts result into cache.
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // Issue the HEAD request again, this time it should be served from cache.
  FetchAndValidate(cache_url_, head_request, true, HttpStatus::kOK, "",
                   kBackendFetch, false);
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());

  ClearStats();
  // Replay the GET and ensure the HEAD request has not affected its cache
  // value.
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());
  EXPECT_EQ(0, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
}

TEST_F(CacheUrlAsyncFetcherTest, OPTIONS) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kOptions);
}

TEST_F(CacheUrlAsyncFetcherTest, GET) {
  // This is already tested above, but leave in for completeness.
  RequestHeaders request_header;
  request_header.set_method(RequestHeaders::kGet);
  ExpectCacheWithRequestHeaders(cache_url_, cache_body_, request_header);
}

TEST_F(CacheUrlAsyncFetcherTest, HEAD) {
  ExpectNoCacheWithMethodAndIsServable(cache_url_, "", RequestHeaders::kHead,
                                       true);
}

TEST_F(CacheUrlAsyncFetcherTest, POST) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kPost);
}

TEST_F(CacheUrlAsyncFetcherTest, PUT) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kPut);
}

TEST_F(CacheUrlAsyncFetcherTest, DELETE) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kDelete);
}

TEST_F(CacheUrlAsyncFetcherTest, TRACE) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kTrace);
}

TEST_F(CacheUrlAsyncFetcherTest, CONNECT) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kConnect);
}

TEST_F(CacheUrlAsyncFetcherTest, PATCH) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kPatch);
}

TEST_F(CacheUrlAsyncFetcherTest, ERROR) {
  ExpectNoCacheWithMethod(cache_url_, cache_body_, RequestHeaders::kError);
}

// Ensure that non-cacheable requests get kNotInCacheStatus set when there
// is no backup fetcher.
TEST_F(CacheUrlAsyncFetcherTest, NotInCache) {
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, http_cache_.get(),
                               fragment_, &mock_async_op_hooks_, nullptr);
  StringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  // Note: nocache_url_ is not even in the cache.
  fetcher.Fetch(nocache_url_, &handler_, &fetch);
  EXPECT_TRUE(fetch.done());
  EXPECT_FALSE(fetch.success());
  EXPECT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus,
            fetch.response_headers()->status_code());
}

// Ensure that non-GET requests get kNotInCacheStatus set when there is no
// backup fetcher.
TEST_F(CacheUrlAsyncFetcherTest, NotInCachePost) {
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, http_cache_.get(),
                               fragment_, &mock_async_op_hooks_, nullptr);
  StringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  fetch.request_headers()->set_method(RequestHeaders::kPost);

  // Put result in cache.
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &headers);
  http_cache_->Put(cache_url_, fragment_,
                   fetch.request_headers()->GetProperties(),
                   ResponseHeaders::kRespectVaryOnResources, &headers,
                   ".a { color: red; }", &handler_);
  fetcher.Fetch(cache_url_, &handler_, &fetch);
  EXPECT_TRUE(fetch.done());
  EXPECT_FALSE(fetch.success());
  EXPECT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus,
            fetch.response_headers()->status_code());
}

TEST_F(CacheUrlAsyncFetcherTest, TestParallelBackgroundFreshenCalls) {
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  cache_fetcher_->set_proactively_freshen_user_facing_request(true);
  // Advance the time so that cache is about to expire.
  timer_.AdvanceMs(ttl_ms_ - 3 * Timer::kMinuteMs);
  QueuedWorkerPool pool(1, "test", thread_system_.get());
  QueuedWorkerPool::Sequence* sequence = pool.NewSequence();
  ClearStats();
  thread_synchronizer_->EnableForPrefix(kFetchTriggeredPrefix);
  thread_synchronizer_->EnableForPrefix(kStartFetchPrefix);
  thread_synchronizer_->EnableForPrefix(kDelayedFetchFinishPrefix);

  // Start a fetch on Thread 1. This fetch will be delayed until another fetch
  // finishes on different thread and second fetch fails to acquire lock.
  // Order of the sequence:
  // 1) Fetch is triggered which issue a background fetch and able to acquire
  //    lock but this fetch is delayed until another fetch is also triggered.
  // 2) Second fetch is triggered and tries to acquire a lock but fails to do
  //    so.
  // 3) After second fetch is finished it signals first fetch.
  sequence->Add(
      MakeFunction(static_cast<CacheUrlAsyncFetcherTest*>(this),
                   &CacheUrlAsyncFetcherTest::TriggerDelayedFetchAndValidate));
  thread_synchronizer_->Wait(kFetchTriggeredPrefix);
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  thread_synchronizer_->Signal(kStartFetchPrefix);
  thread_synchronizer_->Wait(kDelayedFetchFinishPrefix);
  // Fetch hits initial cache lookup for the fetches...
  EXPECT_EQ(0, http_cache_->cache_expirations()->Get());
  EXPECT_EQ(2, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, http_cache_->cache_misses()->Get());
  // Background fetch is triggered to populate the cache with newer value. But
  // only fetch is able to update the value.
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->fallback_responses_served()->Get());
}

// A background freshen may get its fetch lock after the user-facing request
// has completed: the NamedLock contract lets the grant arrive later, from
// another thread (a scheduler wakeup, or another holder's Unlock).  By then
// every per-request object is gone, so the freshen must carry what it needs
// to build its cache-put wrapper rather than reach back into the finished
// request.
TEST_F(CacheUrlAsyncFetcherTest, BackgroundFreshenStartsAfterRequestFinished) {
  ClearStats();
  FetchAndValidate(cache_url_, empty_request_headers_, true, HttpStatus::kOK,
                   cache_body_, kBackendFetch, true);
  // Advance the time so that the cached value is about to expire.
  timer_.AdvanceMs(ttl_ms_ - 3 * Timer::kMinuteMs);

  DeferredGrantLockManager deferred_locks;
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &deferred_locks,
                               http_cache_.get(), fragment_,
                               &mock_async_op_hooks_, &counting_fetcher_);
  fetcher.set_proactively_freshen_user_facing_request(true);

  ClearStats();
  GoogleString content;
  bool done = false;
  bool success = false;
  bool cacheable = false;
  ResponseHeaders response_headers;
  MockFetch* fetch =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content, &done, &success, &cacheable);
  fetch->set_response_headers(&response_headers);
  fetcher.Fetch(cache_url_, &handler_, fetch);
  EXPECT_TRUE(done);
  EXPECT_TRUE(success);
  EXPECT_EQ(cache_body_, content);
  EXPECT_EQ(1, http_cache_->cache_hits()->Get());
  EXPECT_EQ(0, counting_fetcher_.fetch_count());

  // The request is finished; now the freshen gets its lock, fetches and
  // refreshes the cache.
  EXPECT_EQ(1, deferred_locks.GrantAll());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
}

// A stale-while-revalidate freshen holds the stale value only when its
// conditional fetch can revalidate it (a 200 with an ETag or Last-Modified):
// linking a mapped value copies the body, and the link is held for the whole
// lock wait.  Observed through the cached buffer's sharing: once the request
// has finished and the cache entry is dropped, only a linked freshen still
// shares the buffer.
TEST_F(CacheUrlAsyncFetcherTest, BackgroundFreshenLinksFallbackOnlyIfUsable) {
  const GoogleString plain_url = "http://www.example.com/plain_freshen.css";
  const GoogleString etag_url = "http://www.example.com/etag_freshen.css";
  ResponseHeaders headers;
  SetDefaultHeaders(kContentTypeCss, &headers);
  headers.SetDateAndCaching(timer_.NowMs(), ttl_ms_);
  mock_fetcher_.SetResponse(plain_url, headers, cache_body_);
  headers.Add(HttpAttributes::kEtag, etag_);
  mock_fetcher_.SetConditionalResponse(etag_url, -1, etag_, headers,
                                       cache_body_);
  ExpectCache(plain_url, cache_body_);
  ExpectCache(etag_url, cache_body_);
  // Expire both entries, still inside the serve-stale window.
  timer_.AdvanceMs(ttl_ms_ + Timer::kHourMs);

  DeferredGrantLockManager deferred_locks;
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &deferred_locks,
                               http_cache_.get(), fragment_,
                               &mock_async_op_hooks_, &counting_fetcher_);
  fetcher.set_serve_stale_while_revalidate_threshold_sec(Timer::kDayMs *
                                                         Timer::kSecondMs);
  fetcher.set_num_conditional_refreshes(
      cache_fetcher_->num_conditional_refreshes());
  fetcher.set_fallback_responses_served_while_revalidate(
      cache_fetcher_->fallback_responses_served_while_revalidate());

  // Serves url stale, then reports whether the pending freshen still shares
  // the cached buffer after the request finished.
  auto serve_stale_and_check_linked = [&](const GoogleString& url) {
    GoogleString content;
    bool done = false, success = false, cacheable = false;
    ResponseHeaders response_headers;
    MockFetch* fetch =
        new MockFetch(RequestContextPtr(new RequestContext(
                          http_options_, thread_system_->NewMutex(), nullptr)),
                      &content, &done, &success, &cacheable);
    fetch->set_response_headers(&response_headers);
    fetcher.Fetch(url, &handler_, fetch);
    EXPECT_TRUE(done);
    EXPECT_TRUE(success);
    EXPECT_EQ(cache_body_, content);
    EXPECT_EQ(0, counting_fetcher_.fetch_count());

    const GoogleString key = http_cache_->CompositeKey(url, fragment_);
    SharedString cached;
    {
      CacheInterface::SynchronousCallback callback;
      lru_cache_.Get(key, &callback);
      EXPECT_EQ(CacheInterface::kAvailable, callback.state());
      cached = callback.value().ToOwned();
    }
    lru_cache_.Delete(key);
    return !cached.unique();
  };

  ClearStats();
  EXPECT_FALSE(serve_stale_and_check_linked(plain_url));
  EXPECT_EQ(1, deferred_locks.GrantAll());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  EXPECT_EQ(0, cache_fetcher_->num_conditional_refreshes()->Get());

  ClearStats();
  EXPECT_TRUE(serve_stale_and_check_linked(etag_url));
  EXPECT_EQ(1, deferred_locks.GrantAll());
  EXPECT_EQ(1, counting_fetcher_.fetch_count());
  EXPECT_EQ(1, http_cache_->cache_inserts()->Get());
  // The linked value was revalidated by a 304 rather than re-downloaded.
  EXPECT_EQ(1, cache_fetcher_->num_conditional_refreshes()->Get());
}

// Deferred-delivery zero-copy serving (CycloneZeroCopy).  Drives a cache-hit
// serve through the response-sequence path: CacheFindCallback::Done defers
// Finish onto a worker-pool sequence, and the inner HTTPCacheCallback (which
// owns the CacheInterface mapped ref) is deleted as soon as Done returns --
// BEFORE Finish runs on the other thread.  So across the thread hop the
// CacheFindCallback's own http_value() keep-alive is the SOLE pin on the
// mmap region.  The backend poisons (mprotect PROT_NONE) each region on
// last-reference release, so a too-early keep-alive drop would fault when
// Finish calls ExtractContents.
TEST_F(CacheUrlAsyncFetcherTest, CycloneZeroCopyDeferredDelivery) {
  ClearStats();
  // Populate the shared LRU cache with a fresh cacheable entry.
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &headers);
  http_cache_->Put(cache_url_, fragment_,
                   empty_request_headers_.GetProperties(),
                   ResponseHeaders::kRespectVaryOnResources, &headers,
                   ".a { color: red; }", &handler_);

  // A zero-copy HTTPCache over a poisoning mapped backend, and a fetcher
  // whose delivery is deferred onto a sequence we drain by hand, so the
  // "inner HTTPCacheCallback deleted before Finish" ordering is
  // deterministic, not racy.
  MappedBackendCache mapped_backend(&lru_cache_);
  HTTPCache zero_copy_cache(&mapped_backend, &timer_, &mock_hasher_,
                            &statistics_);
  zero_copy_cache.set_cyclone_zero_copy_enabled(true);
  // No backup fetcher: set_response_sequence requires fetcher_ == NULL, and a
  // pure cache-hit serve needs none.
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, &zero_copy_cache,
                               fragment_, &mock_async_op_hooks_, nullptr);
  CapturingSequence sequence;
  fetcher.set_response_sequence(&sequence);

  GoogleString content;
  bool done = false, success = false, cacheable = false;
  MockFetch* fetch =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content, &done, &success, &cacheable);
  fetch->request_headers()->CopyFrom(empty_request_headers_);
  ResponseHeaders fetch_response_headers;
  fetch->set_response_headers(&fetch_response_headers);

  fetcher.Fetch(cache_url_, &handler_, fetch);
  // Delivery was deferred: the Find hit already ran (a mapped view was handed
  // out) and the inner HTTPCacheCallback has been destroyed, dropping its
  // mapped ref.  Nothing is delivered yet, and the borrow is still held --
  // its sole remaining pin is the CacheFindCallback's own http_value()
  // keep-alive.
  EXPECT_FALSE(done);
  EXPECT_EQ(1, mapped_backend.mapped_hits());
  EXPECT_EQ(0, mapped_backend.release_count());
  // Run the deferred Finish: it reads the (still-valid) mapped bytes, copies
  // them into the fetch, then self-deletes CacheFindCallback -- dropping the
  // last ref and poisoning the region.  A too-early keep-alive drop would
  // have faulted here.
  sequence.RunAll();

  EXPECT_TRUE(done);
  EXPECT_TRUE(success);
  EXPECT_EQ(".a { color: red; }", content);
  EXPECT_EQ(1, mapped_backend.mapped_hits());
  // Every borrow returned: no mmap-backed bytes outlive the serve.
  EXPECT_EQ(mapped_backend.mapped_hits(), mapped_backend.release_count());
}

// A MockFetch that additionally captures the data POINTER of every
// HandleWrite, so a test can prove which storage the port-facing write
// aliased.
class PointerCapturingMockFetch : public MockFetch {
 public:
  PointerCapturingMockFetch(const RequestContextPtr& ctx, GoogleString* content,
                            bool* done, bool* success,
                            bool* is_origin_cacheable,
                            const char** last_write_data)
      : MockFetch(ctx, content, done, success, is_origin_cacheable),
        last_write_data_(last_write_data) {}

  bool HandleWrite(const StringPiece& content,
                   MessageHandler* handler) override {
    *last_write_data_ = content.data();
    return MockFetch::HandleWrite(content, handler);
  }

 private:
  const char** last_write_data_;
};

// A raw mapped pointer must NEVER reach a port-facing Write() from
// the cache-hit serve -- ports may hand it to a client-paced send with no
// barrier and RecordingFetch records whatever it is handed.  The serve must
// deliver a verified COPY: the written bytes must not point into the mapped
// region.
TEST_F(CacheUrlAsyncFetcherTest, CycloneZeroCopyHitServesVerifiedCopy) {
  ClearStats();
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &headers);
  http_cache_->Put(cache_url_, fragment_,
                   empty_request_headers_.GetProperties(),
                   ResponseHeaders::kRespectVaryOnResources, &headers,
                   ".a { color: red; }", &handler_);

  MappedBackendCache mapped_backend(&lru_cache_);
  HTTPCache zero_copy_cache(&mapped_backend, &timer_, &mock_hasher_,
                            &statistics_);
  zero_copy_cache.set_cyclone_zero_copy_enabled(true);
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, &zero_copy_cache,
                               fragment_, &mock_async_op_hooks_, nullptr);

  GoogleString content;
  bool done = false, success = false, cacheable = false;
  const char* write_data = nullptr;
  PointerCapturingMockFetch* fetch = new PointerCapturingMockFetch(
      RequestContextPtr(new RequestContext(
          http_options_, thread_system_->NewMutex(), nullptr)),
      &content, &done, &success, &cacheable, &write_data);
  fetch->request_headers()->CopyFrom(empty_request_headers_);
  ResponseHeaders fetch_response_headers;
  fetch->set_response_headers(&fetch_response_headers);

  fetcher.Fetch(cache_url_, &handler_, fetch);

  EXPECT_TRUE(done);
  EXPECT_TRUE(success);
  EXPECT_EQ(".a { color: red; }", content);
  EXPECT_EQ(1, mapped_backend.mapped_hits());
  ASSERT_TRUE(write_data != nullptr);
  // The de-aliased serve: the bytes handed to Write() are owned, never a
  // pointer into the mmap region.
  EXPECT_FALSE(mapped_backend.ContainsPointer(write_data));
}

// A torn borrow (the wrap epoch moved between the cache read and the
// verified copy) must fail the cache serve closed -- headers uncommitted,
// no body -- rather than deliver garbage.
TEST_F(CacheUrlAsyncFetcherTest, CycloneZeroCopyHitTornFailsClosed) {
  ClearStats();
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 100, &headers);
  http_cache_->Put(cache_url_, fragment_,
                   empty_request_headers_.GetProperties(),
                   ResponseHeaders::kRespectVaryOnResources, &headers,
                   ".a { color: red; }", &handler_);

  MappedBackendCache mapped_backend(&lru_cache_);
  mapped_backend.set_strict_verdict(LeaseRenewal::kTorn);
  HTTPCache zero_copy_cache(&mapped_backend, &timer_, &mock_hasher_,
                            &statistics_);
  zero_copy_cache.set_cyclone_zero_copy_enabled(true);
  CacheUrlAsyncFetcher fetcher(&mock_hasher_, &lock_manager_, &zero_copy_cache,
                               fragment_, &mock_async_op_hooks_, nullptr);

  GoogleString content;
  bool done = false, success = false, cacheable = false;
  MockFetch* fetch =
      new MockFetch(RequestContextPtr(new RequestContext(
                        http_options_, thread_system_->NewMutex(), nullptr)),
                    &content, &done, &success, &cacheable);
  fetch->request_headers()->CopyFrom(empty_request_headers_);
  ResponseHeaders fetch_response_headers;
  fetch->set_response_headers(&fetch_response_headers);

  fetcher.Fetch(cache_url_, &handler_, fetch);

  EXPECT_TRUE(done);
  EXPECT_FALSE(success);
  EXPECT_EQ("", content);
  // The borrow was returned despite the failed serve.
  EXPECT_EQ(mapped_backend.mapped_hits(), mapped_backend.release_count());
}

// Which stored copies may answer a request that carries Origin.
TEST(CacheUrlAsyncFetcherCorsTest, CorsAllowsSharedCopy) {
  RequestHeaders plain;
  RequestHeaders from_a;
  from_a.Add(HttpAttributes::kOrigin, "https://a.example");
  ResponseHeaders none;
  ResponseHeaders any;
  any.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  ResponseHeaders only_a;
  only_a.Add(HttpAttributes::kAccessControlAllowOrigin, "https://a.example");
  ResponseHeaders only_b;
  only_b.Add(HttpAttributes::kAccessControlAllowOrigin, "https://b.example");
  ResponseHeaders two;
  two.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  two.Add(HttpAttributes::kAccessControlAllowOrigin, "https://a.example");

  for (const ResponseHeaders* r : {&none, &any, &only_a, &only_b, &two}) {
    EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(nullptr, *r));
    EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&plain, *r));
  }
  EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&from_a, none));
  EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&from_a, any));
  EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&from_a, only_a));
  EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&from_a, only_b));
  // Browsers refuse more than one Access-Control-Allow-Origin.
  EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&from_a, two));
}

// A request whose headers did not all fit is answered by no shared copy,
// with or without an Origin among the lines that were kept.
TEST(CacheUrlAsyncFetcherCorsTest, OverflowedRequestGetsNoSharedCopy) {
  ResponseHeaders any;
  any.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  for (bool with_origin : {false, true}) {
    RequestHeaders request;
    if (with_origin) {
      request.Add(HttpAttributes::kOrigin, "https://a.example");
    }
    EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&request, any));
    request.MarkHeadersOverflowed();
    EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(&request, any));
  }
}

// A credentialed cross-origin request (it carries cookies or credentials)
// is answered only by a copy that names its origin and allows credentials.
TEST(CacheUrlAsyncFetcherCorsTest, CredentialedRequest) {
  RequestHeaders with_cookie;
  with_cookie.Add(HttpAttributes::kOrigin, "https://a.example");
  with_cookie.Add(HttpAttributes::kCookie, "session=1");
  RequestHeaders with_auth;
  with_auth.Add(HttpAttributes::kOrigin, "https://a.example");
  with_auth.Add(HttpAttributes::kAuthorization, "Basic dTpw");
  ResponseHeaders any;
  any.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  ResponseHeaders any_with_credentials;
  any_with_credentials.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  any_with_credentials.Add(HttpAttributes::kAccessControlAllowCredentials,
                           "true");
  ResponseHeaders only_a;
  only_a.Add(HttpAttributes::kAccessControlAllowOrigin, "https://a.example");
  ResponseHeaders only_a_with_credentials;
  only_a_with_credentials.Add(HttpAttributes::kAccessControlAllowOrigin,
                              "https://a.example");
  only_a_with_credentials.Add(HttpAttributes::kAccessControlAllowCredentials,
                              "true");
  ResponseHeaders only_b_with_credentials;
  only_b_with_credentials.Add(HttpAttributes::kAccessControlAllowOrigin,
                              "https://b.example");
  only_b_with_credentials.Add(HttpAttributes::kAccessControlAllowCredentials,
                              "true");
  for (const RequestHeaders* request : {&with_cookie, &with_auth}) {
    EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(request, any));
    EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(
        request, any_with_credentials));
    EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(request, only_a));
    EXPECT_TRUE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(
        request, only_a_with_credentials));
    EXPECT_FALSE(CacheUrlAsyncFetcher::CorsAllowsSharedCopy(
        request, only_b_with_credentials));
  }
}

// Which responses were made for the one request that got them.
TEST(CacheUrlAsyncFetcherCorsTest, IsCorsSpecificResponse) {
  ResponseHeaders none;
  EXPECT_FALSE(CacheUrlAsyncFetcher::IsCorsSpecificResponse(none));
  ResponseHeaders any;
  any.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  EXPECT_FALSE(CacheUrlAsyncFetcher::IsCorsSpecificResponse(any));
  ResponseHeaders only_a;
  only_a.Add(HttpAttributes::kAccessControlAllowOrigin, "https://a.example");
  EXPECT_TRUE(CacheUrlAsyncFetcher::IsCorsSpecificResponse(only_a));
  ResponseHeaders vary;
  vary.Add(HttpAttributes::kAccessControlAllowOrigin, "*");
  vary.Add(HttpAttributes::kVary, "Accept-Encoding, origin");
  EXPECT_TRUE(CacheUrlAsyncFetcher::IsCorsSpecificResponse(vary));
}

}  // namespace

}  // namespace net_instaweb

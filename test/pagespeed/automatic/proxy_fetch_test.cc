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

// Unit-tests for ProxyFetch and related classes

#include "pagespeed/automatic/proxy_fetch.h"

#include <atomic>
#include <memory>

#include "base/logging.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/thread/thread_synchronizer.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/http/mock_callback.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

// A stripped-down mock of ProxyFetch, used for testing PropertyCacheComplete().
class MockProxyFetch : public ProxyFetch {
 public:
  MockProxyFetch(AsyncFetch* async_fetch, ProxyFetchFactory* factory,
                 ServerContext* server_context)
      : ProxyFetch("http://www.google.com", false, false,
                   nullptr,  // callback
                   async_fetch,
                   nullptr,  // no original content fetch
                   GetNewRewriteDriver(server_context, async_fetch),
                   server_context, server_context->timer(), factory),
        complete_(false) {
    response_headers()->set_status_code(HttpStatus::kOK);
  }

  ~MockProxyFetch() override {}

  static RewriteDriver* GetNewRewriteDriver(ServerContext* server_context,
                                            AsyncFetch* async_fetch) {
    RewriteDriver* driver =
        server_context->NewRewriteDriver(async_fetch->request_context());
    RequestHeaders headers;
    driver->SetRequestHeaders(headers);
    return driver;
  }

  void PropertyCacheComplete(
      ProxyFetchPropertyCallbackCollector* callback_collector) override {
    complete_ = true;
  }

  void Done(bool success) { HandleDone(success); }

  bool complete() const { return complete_; }

  RewriteDriver* driver() const { return driver_; }

  // Puts a property-cache lookup in flight, as InitiatePropertyCacheLookup
  // does for a real request.
  void SetPendingLookup(ProxyFetchPropertyCallbackCollector* collector) {
    ScopedMutex lock(mutex_.get());
    property_cache_callback_ = collector;
  }

  // Completes that lookup through ProxyFetch's own PropertyCacheComplete
  // (the override above only records the call). Takes ownership.
  void CompleteLookup(ProxyFetchPropertyCallbackCollector* collector) {
    ProxyFetch::PropertyCacheComplete(collector);
  }

 private:
  bool complete_;
  MockProxyFetch(const MockProxyFetch&) = delete;
  MockProxyFetch& operator=(const MockProxyFetch&) = delete;
};

// A wrapper around MockProxyFetch that manages all objects on the heap and
// initializes things for no parsing and then parses a token script. You must
// NOT call Done() on the MockProxyFetch object as we do it in our destructor.
class ManagedMockProxyFetch {
 public:
  ManagedMockProxyFetch(ServerContext* server_context,
                        bool allow_options_to_be_set_by_cookies,
                        StringPiece sticky_query_parameters,
                        StringPiece sticky_query_parameters_token,
                        StringPiece query_params, StringPiece option_cookies) {
    server_context->global_options()->ClearSignatureForTesting();
    server_context->global_options()->set_allow_options_to_be_set_by_cookies(
        allow_options_to_be_set_by_cookies);
    server_context->global_options()->set_sticky_query_parameters(
        sticky_query_parameters);
    // Suppresses parsing and the invocation of mock_proxy_fetch_->Done().
    server_context->global_options()->set_max_html_parse_bytes(0L);
    server_context->global_options()->ComputeSignature();
    message_handler_ = std::make_unique<NullMessageHandler>();
    async_fetch_ = std::make_unique<StringAsyncFetch>(
        RequestContext::NewTestRequestContext(server_context->thread_system()));
    async_fetch_->response_headers()->Add("Content-Type", "text/html");
    async_fetch_->response_headers()->ComputeCaching();
    async_fetch_->request_context()->set_sticky_query_parameters_token(
        sticky_query_parameters_token);
    fetch_factory_ = std::make_unique<ProxyFetchFactory>(server_context);
    mock_proxy_fetch_ = new MockProxyFetch(
        async_fetch_.get(), fetch_factory_.get(), server_context);
    mock_proxy_fetch_->driver()->set_pagespeed_query_params(query_params);
    mock_proxy_fetch_->driver()->set_pagespeed_option_cookies(option_cookies);
    mock_proxy_fetch_->Write("<html>HTML</html>.", message_handler_.get());
    mock_proxy_fetch_->Flush(message_handler_.get());
  }

  ~ManagedMockProxyFetch() { mock_proxy_fetch_->Done(true); }

  MockProxyFetch* mock_proxy_fetch() const { return mock_proxy_fetch_; }

 private:
  std::unique_ptr<NullMessageHandler> message_handler_;
  std::unique_ptr<StringAsyncFetch> async_fetch_;
  std::unique_ptr<ProxyFetchFactory> fetch_factory_;
  MockProxyFetch* mock_proxy_fetch_;  // Not scoped_ptr as it self-deletes.
};

class ProxyFetchPropertyCallbackCollectorTest : public RewriteTestBase {
 public:
  void PostLookupTask() { post_lookup_called_ = true; }
  void CheckPageNotNullPostLookupTask(
      ProxyFetchPropertyCallbackCollector* collector,
      WorkerTestBase::SyncPoint* sync_point) {
    EXPECT_TRUE(collector->fallback_property_page() != nullptr);
    sync_point->Notify();
  }

  void AddCheckPageNotNullPostLookupTask(
      ProxyFetchPropertyCallbackCollector* collector,
      WorkerTestBase::SyncPoint* sync_point) {
    collector->AddPostLookupTask(
        MakeFunction(this,
                     &ProxyFetchPropertyCallbackCollectorTest::
                         CheckPageNotNullPostLookupTask,
                     collector, sync_point));
  }

 protected:
  ProxyFetchPropertyCallbackCollectorTest()
      : thread_system_(Platform::CreateThreadSystem()),
        server_context_(server_context()),
        post_lookup_called_(false) {}

  std::unique_ptr<ThreadSystem> thread_system_;
  ServerContext* server_context_;

  // Create a collector.
  ProxyFetchPropertyCallbackCollector* MakeCollector() {
    ProxyFetchPropertyCallbackCollector* collector =
        new ProxyFetchPropertyCallbackCollector(
            server_context_, RewriteTestBase::kTestDomain,
            RequestContext::NewTestRequestContext(thread_system_.get()),
            options(), UserAgentMatcher::kDesktop);
    // Collector should not contain any PropertyPages
    EXPECT_EQ(nullptr, collector->ReleasePropertyPage(
                           ProxyFetchPropertyCallback::kPropertyCachePage));

    return collector;
  }

  void EnableCollectorPrefix() {
    ThreadSynchronizer* sync = server_context()->thread_synchronizer();
    sync->EnableForPrefix(ProxyFetch::kCollectorDoneFinish);
    sync->EnableForPrefix(ProxyFetch::kCollectorDetachFinish);
    sync->EnableForPrefix(ProxyFetch::kCollectorConnectProxyFetchFinish);
    sync->EnableForPrefix(ProxyFetch::kCollectorRequestHeadersCompleteFinish);
  }

  // Add a callback to the collector.
  ProxyFetchPropertyCallback* AddCallback(
      ProxyFetchPropertyCallbackCollector* collector,
      ProxyFetchPropertyCallback::PageType page_type) {
    AbstractMutex* mutex = thread_system_->NewMutex();
    DCHECK(page_type == ProxyFetchPropertyCallback::kPropertyCachePage);
    ProxyFetchPropertyCallback* callback = new ProxyFetchPropertyCallback(
        page_type, page_property_cache(), RewriteTestBase::kTestDomain, "hash",
        UserAgentMatcher::kDesktop, collector, mutex);
    EXPECT_EQ(page_type, callback->page_type());
    collector->AddCallback(callback);
    return callback;
  }

  void AddPostLookupConnectProxyFetchCallDone(
      ProxyFetchPropertyCallbackCollector* collector,
      MockProxyFetch* mock_proxy_fetch, ProxyFetchPropertyCallback* callback) {
    collector->AddPostLookupTask(MakeFunction(
        this, &ProxyFetchPropertyCallbackCollectorTest::PostLookupTask));
    collector->ConnectProxyFetch(mock_proxy_fetch);
    callback->Done(true);
  }

  void ConnectProxyFetchAddPostLookupCallDone(
      ProxyFetchPropertyCallbackCollector* collector,
      MockProxyFetch* mock_proxy_fetch, ProxyFetchPropertyCallback* callback) {
    collector->ConnectProxyFetch(mock_proxy_fetch);
    collector->AddPostLookupTask(MakeFunction(
        this, &ProxyFetchPropertyCallbackCollectorTest::PostLookupTask));
    callback->Done(true);
  }

  void CallDoneAddPostLookupConnectProxyFetch(
      ProxyFetchPropertyCallbackCollector* collector,
      MockProxyFetch* mock_proxy_fetch, ProxyFetchPropertyCallback* callback) {
    callback->Done(true);
    collector->AddPostLookupTask(MakeFunction(
        this, &ProxyFetchPropertyCallbackCollectorTest::PostLookupTask));
    collector->ConnectProxyFetch(mock_proxy_fetch);
  }

  void TestAddPostlookupTask(bool add_before_done,
                             bool add_before_proxy_fetch) {
    EnableCollectorPrefix();
    std::unique_ptr<ProxyFetchPropertyCallbackCollector> collector;
    collector.reset(MakeCollector());
    ProxyFetchPropertyCallback* page_callback = AddCallback(
        collector.get(), ProxyFetchPropertyCallback::kPropertyCachePage);
    ExpectStringAsyncFetch async_fetch(
        true, RequestContext::NewTestRequestContext(thread_system_.get()));
    ProxyFetchFactory factory(server_context_);
    MockProxyFetch* mock_proxy_fetch =
        new MockProxyFetch(&async_fetch, &factory, server_context_);
    if (add_before_done && add_before_proxy_fetch) {
      AddPostLookupConnectProxyFetchCallDone(collector.get(), mock_proxy_fetch,
                                             page_callback);
    } else if (add_before_done && !add_before_proxy_fetch) {
      ConnectProxyFetchAddPostLookupCallDone(collector.get(), mock_proxy_fetch,
                                             page_callback);
    } else if (!add_before_done && add_before_proxy_fetch) {
      CallDoneAddPostLookupConnectProxyFetch(collector.get(), mock_proxy_fetch,
                                             page_callback);
    } else {
      // Not handled. Make this fail.
    }
    collector->RequestHeadersComplete();
    EXPECT_TRUE(post_lookup_called_);
    mock_proxy_fetch->Done(true);
  }

 private:
  bool post_lookup_called_;

  ProxyFetchPropertyCallbackCollectorTest(const ProxyFetchPropertyCallbackCollectorTest&) = delete;
  ProxyFetchPropertyCallbackCollectorTest& operator=(const ProxyFetchPropertyCallbackCollectorTest&) = delete;
};

// Test fixture for ProxyFetch.
class ProxyFetchTest : public RewriteTestBase {};

TEST_F(ProxyFetchTest, TestInhibitParsing) {
  NullMessageHandler handler;
  server_context()->global_options()->ClearSignatureForTesting();
  server_context()->global_options()->set_max_html_parse_bytes(0L);
  server_context()->global_options()->ComputeSignature();
  StringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  fetch.response_headers()->Add("Content-Type", "text/html");
  fetch.response_headers()->ComputeCaching();
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&fetch, &factory, server_context());
  mock_proxy_fetch->Write("<html>HTML</html>.", &handler);
  mock_proxy_fetch->Flush(&handler);

  // We never parsed the HTML, but we did log HTML content type.
  EXPECT_FALSE(mock_proxy_fetch->started_parse_);
  {
    AbstractLogRecord* log_record =
        mock_proxy_fetch->request_context()->log_record();
    ScopedMutex lock(log_record->mutex());
    LoggingInfo* info = log_record->logging_info();
    EXPECT_TRUE(info->is_html_response());
  }

  mock_proxy_fetch->Done(true);
}

namespace {

class FlushLoggingStringAsyncFetch : public StringAsyncFetch {
 public:
  explicit FlushLoggingStringAsyncFetch(
      const RequestContextPtr& request_context)
      : StringAsyncFetch(request_context) {}

  ~FlushLoggingStringAsyncFetch() override {}

  bool HandleFlush(MessageHandler* handler) override {
    HandleWrite("|Flush|", handler);
    return true;
  }

 private:
  FlushLoggingStringAsyncFetch(const FlushLoggingStringAsyncFetch&) = delete;
  FlushLoggingStringAsyncFetch& operator=(const FlushLoggingStringAsyncFetch&) = delete;
};

class AbandonedStringAsyncFetch : public StringAsyncFetch {
 public:
  explicit AbandonedStringAsyncFetch(const RequestContextPtr& request_context)
      : StringAsyncFetch(request_context) {}

  bool IsAbandoned() const override { return abandoned_; }
  void Abandon() { abandoned_ = true; }

 private:
  std::atomic<bool> abandoned_{false};
};

}  // namespace

// Once the client is gone, the HTML that waits is dropped and not parsed.
TEST_F(ProxyFetchTest, AbandonedFetchDropsQueuedHtml) {
  NullMessageHandler handler;
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->DisableFilter(RewriteOptions::kAddHead);
  options->set_follow_flushes(true);
  options->ComputeSignature();
  ProxyFetchFactory factory(server_context_);
  for (const bool abandon : {false, true}) {
    AbandonedStringAsyncFetch fetch(RequestContext::NewTestRequestContext(
        server_context()->thread_system()));
    fetch.response_headers()->Add("Content-Type", "text/html");
    MockProxyFetch* proxy_fetch =
        new MockProxyFetch(&fetch, &factory, server_context());
    proxy_fetch->response_headers()->ComputeCaching();

    proxy_fetch->Write("<html><d>1</d>", &handler);
    proxy_fetch->Flush(&handler);
    mock_scheduler()->AwaitQuiescence();
    if (abandon) {
      fetch.Abandon();
    }
    for (int i = 0; i < 3; ++i) {
      proxy_fetch->Write("<d>2</d>", &handler);
      proxy_fetch->Flush(&handler);
      mock_scheduler()->AwaitQuiescence();
    }
    proxy_fetch->Done(true);
    mock_scheduler()->AwaitQuiescence();

    EXPECT_TRUE(fetch.done());
    EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
    EXPECT_EQ(!abandon, StringPiece(fetch.buffer())
                            .starts_with("<html><d>1</d><d>2</d><d>2</d><d>2"))
        << fetch.buffer();
    EXPECT_EQ(abandon, fetch.buffer().find("<d>2</d>") == GoogleString::npos)
        << fetch.buffer();
  }
}

TEST_F(ProxyFetchTest, TestFollowFlushes) {
  NullMessageHandler handler;
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->DisableFilter(RewriteOptions::kAddHead);
  options->set_follow_flushes(true);
  options->ComputeSignature();
  FlushLoggingStringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  fetch.response_headers()->Add("Content-Type", "text/html");
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&fetch, &factory, server_context());
  mock_proxy_fetch->response_headers()->ComputeCaching();

  // To get a more predictable output with regard to flush markers, we wait
  // for flushes to be fully processed before continuing. ProxyFetch may
  // otherwise aggregate, reposition, or ignore induced flushes.
  mock_proxy_fetch->Write("<html><d>1</d>", &handler);
  mock_proxy_fetch->Flush(&handler);
  mock_scheduler()->AwaitQuiescence();
  mock_proxy_fetch->Write("<d>2</d></html>", &handler);
  mock_proxy_fetch->Flush(&handler);
  mock_scheduler()->AwaitQuiescence();

  // Verify we are parsing HTML.
  EXPECT_TRUE(mock_proxy_fetch->started_parse_);

  mock_proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ("<html><d>1</d>|Flush|<d>2</d></html>|Flush||Flush|",
            fetch.buffer());

  // Test following flushes off behaves as expected.
  options->ClearSignatureForTesting();
  options->set_follow_flushes(false);
  options->ComputeSignature();

  FlushLoggingStringAsyncFetch fetch_off(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  fetch_off.response_headers()->Add("Content-Type", "text/html");

  mock_proxy_fetch = new MockProxyFetch(&fetch_off, &factory, server_context());
  mock_proxy_fetch->response_headers()->ComputeCaching();

  mock_proxy_fetch->Write("<html><d>1</d>", &handler);
  mock_proxy_fetch->Flush(&handler);
  mock_scheduler()->AwaitQuiescence();
  mock_proxy_fetch->Write("<d>2</d></html>", &handler);
  mock_proxy_fetch->Flush(&handler);
  mock_scheduler()->AwaitQuiescence();

  EXPECT_TRUE(mock_proxy_fetch->started_parse_);

  mock_proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ("<html><d>1</d><d>2</d></html>|Flush|", fetch_off.buffer());
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, EmptyCollectorTest) {
  // Test that creating an empty collector works.
  EnableCollectorPrefix();
  std::unique_ptr<ProxyFetchPropertyCallbackCollector> collector;
  collector.reset(MakeCollector());
  // This should not fail
  collector->Detach(HttpStatus::kUnknownStatusCode);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, DoneBeforeDetach) {
  EnableCollectorPrefix();
  // Test that calling Done() before Detach() works.
  ProxyFetchPropertyCallbackCollector* collector = MakeCollector();
  ProxyFetchPropertyCallback* callback =
      AddCallback(collector, ProxyFetchPropertyCallback::kPropertyCachePage);

  // callback->IsCacheValid could be called anytime before callback->Done.
  // Will return true because there are no cache invalidation URL patterns.
  EXPECT_TRUE(callback->IsCacheValid(1L));

  // Invoke the callback.
  callback->Done(true);

  // Collector should now have a page property.
  std::unique_ptr<AbstractPropertyPage> page;
  page.reset(collector->ReleaseFallbackPropertyPage());
  EXPECT_TRUE(nullptr != page.get());

  // This should not fail - will also delete the collector.
  collector->Detach(HttpStatus::kUnknownStatusCode);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, UrlInvalidDoneBeforeDetach) {
  EnableCollectorPrefix();
  // Invalidate all URLs cached before timestamp 2.
  options_->AddUrlCacheInvalidationEntry("*", 2L, true);
  // Test that calling Done() before Detach() works.
  ProxyFetchPropertyCallbackCollector* collector = MakeCollector();
  ProxyFetchPropertyCallback* callback =
      AddCallback(collector, ProxyFetchPropertyCallback::kPropertyCachePage);

  // callback->IsCacheValid could be called anytime before callback->Done.
  // Will return false due to the invalidation entry.
  EXPECT_FALSE(callback->IsCacheValid(1L));

  // Invoke the callback.
  callback->Done(true);

  // Collector should now have a page property.
  std::unique_ptr<AbstractPropertyPage> page;
  page.reset(collector->ReleaseFallbackPropertyPage());
  EXPECT_TRUE(nullptr != page.get());

  // This should not fail - will also delete the collector.
  collector->Detach(HttpStatus::kUnknownStatusCode);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, DetachBeforeDone) {
  EnableCollectorPrefix();
  // Test that calling Detach() before Done() works.
  ProxyFetchPropertyCallbackCollector* collector = MakeCollector();
  collector->RequestHeadersComplete();
  ProxyFetchPropertyCallback* callback =
      AddCallback(collector, ProxyFetchPropertyCallback::kPropertyCachePage);

  // callback->IsCacheValid could be called anytime before callback->Done.
  // Will return true because there are no cache invalidation URL patterns.
  EXPECT_TRUE(callback->IsCacheValid(1L));

  // Will not delete the collector since we did not call Done yet.
  collector->Detach(HttpStatus::kUnknownStatusCode);

  // This call is after Detach (but before callback->Done).
  // ProxyFetchPropertyCallbackCollector::IsCacheValid returns false if
  // detached.
  EXPECT_FALSE(callback->IsCacheValid(1L));

  // This will delete the collector.
  callback->Done(true);
}

// Records its own destruction so a test can tell whether the collector was
// freed.
class DeletionTrackingCollector : public ProxyFetchPropertyCallbackCollector {
 public:
  DeletionTrackingCollector(ServerContext* server_context, StringPiece url,
                            const RequestContextPtr& request_context,
                            const RewriteOptions* options, bool* deleted)
      : ProxyFetchPropertyCallbackCollector(server_context, url,
                                            request_context, options,
                                            UserAgentMatcher::kDesktop),
        deleted_(deleted) {}
  ~DeletionTrackingCollector() override { *deleted_ = true; }

 private:
  bool* deleted_;
};

TEST_F(ProxyFetchPropertyCallbackCollectorTest,
       DetachBeforeDoneWithoutRequestHeaders) {
  EnableCollectorPrefix();
  // A request rejected before any ProxyFetch exists detaches the collector
  // without RequestHeadersComplete() ever being called.  The lookup finishing
  // afterwards must still free the collector.
  bool deleted = false;
  ProxyFetchPropertyCallbackCollector* collector =
      new DeletionTrackingCollector(
          server_context_, kTestDomain,
          RequestContext::NewTestRequestContext(thread_system_.get()),
          options(), &deleted);
  ProxyFetchPropertyCallback* callback =
      AddCallback(collector, ProxyFetchPropertyCallback::kPropertyCachePage);

  collector->Detach(HttpStatus::kForbidden);
  EXPECT_FALSE(deleted);

  callback->Done(true);
  EXPECT_TRUE(deleted);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, DoneBeforeSetProxyFetch) {
  EnableCollectorPrefix();
  // Test that calling Done() before SetProxyFetch() works.
  std::unique_ptr<ProxyFetchPropertyCallbackCollector> collector;
  collector.reset(MakeCollector());
  ProxyFetchPropertyCallback* callback = AddCallback(
      collector.get(), ProxyFetchPropertyCallback::kPropertyCachePage);

  // callback->IsCacheValid could be called anytime before callback->Done.
  // Will return true because there are no cache invalidation URL patterns.
  EXPECT_TRUE(callback->IsCacheValid(1L));

  // Invoke the callback.
  callback->Done(true);

  // Construct mock ProxyFetch to test SetProxyFetch().
  ExpectStringAsyncFetch async_fetch(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&async_fetch, &factory, server_context_);

  // Should not be complete since SetProxyFetch() called first.
  EXPECT_FALSE(mock_proxy_fetch->complete());

  // Collector should now have a page property.
  std::unique_ptr<AbstractPropertyPage> page;
  page.reset(collector->ReleaseFallbackPropertyPage());
  EXPECT_TRUE(nullptr != page.get());

  collector.get()->ConnectProxyFetch(mock_proxy_fetch);
  // Should be complete since SetProxyFetch() called after Done().
  EXPECT_TRUE(mock_proxy_fetch->complete());

  // Needed for cleanup.
  mock_proxy_fetch->Done(true);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, SetProxyFetchBeforeDone) {
  EnableCollectorPrefix();
  // Test that calling SetProxyFetch() before Done() works.
  std::unique_ptr<ProxyFetchPropertyCallbackCollector> collector;
  collector.reset(MakeCollector());
  ProxyFetchPropertyCallback* callback = AddCallback(
      collector.get(), ProxyFetchPropertyCallback::kPropertyCachePage);

  // Construct mock ProxyFetch to test SetProxyFetch().
  ExpectStringAsyncFetch async_fetch(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&async_fetch, &factory, server_context_);

  // callback->IsCacheValid could be called anytime before callback->Done.
  // Will return true because there are no cache invalidation URL patterns.
  EXPECT_TRUE(callback->IsCacheValid(1L));

  collector.get()->ConnectProxyFetch(mock_proxy_fetch);
  // Should not be complete since SetProxyFetch() called first.
  EXPECT_FALSE(mock_proxy_fetch->complete());

  EXPECT_TRUE(callback->IsCacheValid(1L));

  // Now invoke the callback.
  callback->Done(true);

  // Collector should now have a page property.
  std::unique_ptr<AbstractPropertyPage> page;
  page.reset(collector->ReleaseFallbackPropertyPage());
  EXPECT_TRUE(nullptr != page.get());

  // Not yet complete since RequestHeadersComplete() not called yet.
  EXPECT_FALSE(mock_proxy_fetch->complete());

  collector->RequestHeadersComplete();

  // Should be complete since both Done() and RequestHeadersComplete() called.
  EXPECT_TRUE(mock_proxy_fetch->complete());

  // Needed for cleanup.
  mock_proxy_fetch->Done(true);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, PostLookupProxyFetchDone) {
  TestAddPostlookupTask(true, true);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, DonePostLookupProxyFetch) {
  TestAddPostlookupTask(false, true);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, ProxyFetchPostLookupDone) {
  TestAddPostlookupTask(true, false);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, FallbackPagePostLookupRace) {
  EnableCollectorPrefix();
  // This test will check PostLookup tasks should not have Null
  // fallback_property_page.
  std::unique_ptr<ProxyFetchPropertyCallbackCollector> collector;
  collector.reset(MakeCollector());
  collector->RequestHeadersComplete();
  ProxyFetchPropertyCallback* page_callback = AddCallback(
      collector.get(), ProxyFetchPropertyCallback::kPropertyCachePage);
  ExpectStringAsyncFetch async_fetch(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&async_fetch, &factory, server_context_);

  ThreadSystem* thread_system = server_context()->thread_system();
  QueuedWorkerPool pool(1, "test", thread_system);
  QueuedWorkerPool::Sequence* sequence = pool.NewSequence();
  WorkerTestBase::SyncPoint sync_point(thread_system);
  sequence->Add(
      MakeFunction(static_cast<ProxyFetchPropertyCallbackCollectorTest*>(this),
                   &ProxyFetchPropertyCallbackCollectorTest::
                       AddCheckPageNotNullPostLookupTask,
                   collector.get(), &sync_point));
  page_callback->Done(true);
  sync_point.Wait();
  collector->ConnectProxyFetch(mock_proxy_fetch);
  mock_proxy_fetch->Done(true);
}

TEST_F(ProxyFetchPropertyCallbackCollectorTest, TestOptionsValid) {
  RewriteOptions* options = new RewriteOptions(thread_system_.get());
  ProxyFetchPropertyCallbackCollector* collector =
      new ProxyFetchPropertyCallbackCollector(
          server_context_, RewriteTestBase::kTestDomain,
          RequestContext::NewTestRequestContext(thread_system_.get()), options,
          UserAgentMatcher::kDesktop);
  ThreadSynchronizer* sync = server_context()->thread_synchronizer();
  sync->EnableForPrefix(ProxyFetch::kCollectorFinish);
  sync->EnableForPrefix(ProxyFetch::kCollectorDetachStart);
  sync->EnableForPrefix(ProxyFetch::kCollectorRequestHeadersCompleteFinish);
  collector->RequestHeadersComplete();
  ProxyFetchPropertyCallback* page_callback =
      AddCallback(collector, ProxyFetchPropertyCallback::kPropertyCachePage);

  collector->Detach(HttpStatus::kUnknownStatusCode);
  delete options;
  collector->IsCacheValid(1L);
  sync->Signal(ProxyFetch::kCollectorDetachStart);
  page_callback->Done(true);
  sync->Wait(ProxyFetch::kCollectorFinish);
}

TEST_F(ProxyFetchTest, TestStickyPageSpeedOptions) {
  // The various options we set as cookies.
  StringPieceVector pagespeed_options;
  pagespeed_options.push_back("PageSpeedImageRecompressionQuality=77");
  pagespeed_options.push_back("ModPagespeedImageLimitOptimizedPercent=55");
  pagespeed_options.push_back("ModPagespeedCssInlineMaxBytes=19");
  GoogleString cookies = JoinCollection(pagespeed_options, "&");
  // Add the sticky query param as a QP to show that it's not set as a cookie.
  GoogleString params = StrCat("PageSpeedStickyQueryParameters=on&", cookies);
  // For producing the expected response headers cookies string.
  const char kCookiesPrefix[] = "[\"";
  const char kCookieSetExpires[] = "; Expires=Tue, 02 Feb 2010 19:01:26 GMT";
  const char kCookieClearExpires[] = "; Expires=Thu, 01 Jan 1970 00:00:00 GMT";
  const char kCookieAttrs[] = "; Domain=www.google.com; Path=/; HttpOnly";
  const char kCookiesSeparator[] = "\",\"";
  const char kCookiesSuffix[] = "\"]";
  GoogleString current_cookies = StrCat(
      kCookiesPrefix,
      JoinCollection(pagespeed_options, StrCat(kCookieSetExpires, kCookieAttrs,
                                               kCookiesSeparator)),
      kCookieSetExpires, kCookieAttrs, kCookiesSuffix);
  GoogleString expired_cookies =
      StrCat(kCookiesPrefix,
             JoinCollection(
                 pagespeed_options,
                 StrCat(kCookieClearExpires, kCookieAttrs, kCookiesSeparator)),
             kCookieClearExpires, kCookieAttrs, kCookiesSuffix);
  // Strip out the values from the expiration cookies. Pardon the hackiness.
  GlobalReplaceSubstring("=77;", ";", &expired_cookies);
  GlobalReplaceSubstring("=55;", ";", &expired_cookies);
  GlobalReplaceSubstring("=19;", ";", &expired_cookies);

  // 0. Allow options to be set by cookie but don't allow them to be sticky.
  {
    ManagedMockProxyFetch managed_mock(server_context_, true, "", "right value",
                                       params, "");
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_FALSE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ("", response_cookies);
  }
  // 1. Allow options to be set by cookie, allow them to be sticky, but don't
  //    ask for stickiness in the request.
  {
    ManagedMockProxyFetch managed_mock(server_context_, true, "right value", "",
                                       params, "");
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_FALSE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ("", response_cookies);
  }
  // 2. Don't allow options to be set by cookie, allow them to be made sticky,
  //    don't ask for stickiness in the request, but pass in some already-set
  //    cookies - these should be expired for us.
  {
    ManagedMockProxyFetch managed_mock(server_context_, false, "right value",
                                       "", "", cookies);
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_TRUE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ(expired_cookies, response_cookies);
  }
  // 3. Allow options to be set by cookie, allow them to be made sticky, and
  //    ask for stickiness in the request.
  {
    ManagedMockProxyFetch managed_mock(server_context_, true, "right value",
                                       "right value", params, "");
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_TRUE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ(current_cookies, response_cookies);
  }
  // 4. Pass in some options-as-cookies without any query params or changes.
  //    We expect no cookies in the response as the browser has them already.
  {
    ManagedMockProxyFetch managed_mock(server_context_, true, "right value", "",
                                       "", cookies);
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_FALSE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ("", response_cookies);
  }
  // 5. Explicitly ask for sticky options-by-cookies to be cleared.
  {
    ManagedMockProxyFetch managed_mock(server_context_, true, "right value",
                                       "different value", "", cookies);
    MockProxyFetch* mock_proxy_fetch = managed_mock.mock_proxy_fetch();
    GoogleString response_cookies;
    EXPECT_TRUE(mock_proxy_fetch->response_headers()->GetCookieString(
        &response_cookies));
    EXPECT_STREQ(expired_cookies, response_cookies);
  }
}

namespace {

// Records what the HTML worker hands the server port: the body, flush
// markers and how often HeadersComplete was called.
class HoldRecordingFetch : public StringAsyncFetch {
 public:
  explicit HoldRecordingFetch(const RequestContextPtr& request_context)
      : StringAsyncFetch(request_context), headers_complete_calls_(0) {}
  ~HoldRecordingFetch() override {}

  int headers_complete_calls() const { return headers_complete_calls_; }

 protected:
  void HandleHeadersComplete() override { ++headers_complete_calls_; }
  bool HandleFlush(MessageHandler* handler) override {
    HandleWrite("|Flush|", handler);
    return true;
  }

 private:
  int headers_complete_calls_;
  HoldRecordingFetch(const HoldRecordingFetch&) = delete;
  HoldRecordingFetch& operator=(const HoldRecordingFetch&) = delete;
};

// Longer than the 64-byte flush limit the tests set, so the HTML worker
// flushes before the document ends when it is allowed to run. The meta
// charset sits inside the first flush window and is merged into
// Content-Type by convert_meta_tags, a header edit the worker makes during
// that flush (after it, the headers are no longer editable).
const char kHeldPage[] =
    "<html><head><meta charset=\"iso-8859-1\"><title>held</title></head>"
    "<body><p>The response headers belong to the server port until the "
    "hold is released.</p></body></html>";

const char kHeldPageCharset[] = "iso-8859-1";

// The header ProxyFetch::AddPagespeedHeader adds on the request thread.
const char kXPageSpeed[] = "X-Page-Speed";

bool HasCharset(const ResponseHeaders& headers) {
  const char* type = headers.Lookup1(HttpAttributes::kContentType);
  return type != nullptr &&
         StringPiece(type).find(kHeldPageCharset) != StringPiece::npos;
}

}  // namespace

class ProxyFetchHoldTest : public ProxyFetchTest {
 protected:
  // HTML that flushes after 64 bytes, with a filter that edits the response
  // headers during that flush.
  void SetUpFlushingOptions() {
    RewriteOptions* options = server_context()->global_options();
    options->ClearSignatureForTesting();
    options->EnableFilter(RewriteOptions::kConvertMetaTags);
    options->set_flush_buffer_limit_bytes(64);
    options->ComputeSignature();
  }

  MockProxyFetch* NewHtmlProxyFetch(AsyncFetch* fetch,
                                    ProxyFetchFactory* factory) {
    fetch->response_headers()->Add(HttpAttributes::kContentType, "text/html");
    MockProxyFetch* proxy_fetch =
        new MockProxyFetch(fetch, factory, server_context());
    proxy_fetch->response_headers()->ComputeCaching();
    return proxy_fetch;
  }

  RequestContextPtr NewRequestContext() {
    return RequestContext::NewTestRequestContext(
        server_context()->thread_system());
  }

  NullMessageHandler handler_;
};

// While held, the HTML worker runs nothing: no output, no HeadersComplete, no
// header edit. The copy the server port takes then is the state after
// ProxyFetch's own header pass; the worker's edits come after the release.
TEST_F(ProxyFetchHoldTest, HoldKeepsHtmlWorkerOffHeaders) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  mock_scheduler()->AwaitQuiescence();

  EXPECT_EQ(0, fetch.headers_complete_calls());
  EXPECT_EQ("", fetch.buffer());
  EXPECT_FALSE(HasCharset(*fetch.response_headers()));
  // ProxyFetch's header pass, done on this thread, is in.
  EXPECT_TRUE(fetch.response_headers()->Has(kXPageSpeed));
  EXPECT_FALSE(fetch.response_headers()->Has(HttpAttributes::kEtag));

  // What the server port copies before it releases the worker.
  ResponseHeaders copy;
  copy.CopyFrom(*fetch.response_headers());

  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_NE("", fetch.buffer());
  EXPECT_TRUE(HasCharset(*fetch.response_headers()));
  EXPECT_FALSE(HasCharset(copy));

  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ(1, fetch.headers_complete_calls());
}

// Without a hold the same page reaches the worker at once (the behaviour
// every other server port keeps).
TEST_F(ProxyFetchHoldTest, UnheldWorkerRunsAtOnce) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->Write(kHeldPage, &handler_);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_NE("", fetch.buffer());
  EXPECT_TRUE(HasCharset(*fetch.response_headers()));

  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// prioritize_critical_images adds "Vary: Save-Data" on the first ParseText,
// whatever the page size. The token is put in before the hand-off, so the
// copy the server port takes while the worker is held already carries it,
// and the Vary set does not change after the release.
TEST_F(ProxyFetchHoldTest, SmallPageVarySaveDataInBeforeRelease) {
  factory()->set_use_beacon_results_in_filters(true);
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->EnableFilter(RewriteOptions::kPrioritizeCriticalImages);
  options->set_critical_images_beacon_enabled(true);
  options->set_image_recompress_quality(85);
  options->set_image_jpeg_quality_for_save_data(30);
  options->set_flush_html(false);
  options->ComputeSignature();
  ASSERT_TRUE(options->SupportSaveData());

  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  // Well under the default 100 KB flush limit.
  proxy_fetch->Write("<html><body><p>small</p></body></html>", &handler_);
  mock_scheduler()->AwaitQuiescence();

  ResponseHeaders copy;
  copy.CopyFrom(*fetch.response_headers());
  EXPECT_TRUE(copy.HasValueCaseInsensitive(HttpAttributes::kVary,
                                           HttpAttributes::kSaveData));
  ConstStringStarVector vary_before;
  copy.Lookup(HttpAttributes::kVary, &vary_before);

  proxy_fetch->ReleaseHtmlWorker();
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());

  ConstStringStarVector vary_after;
  fetch.response_headers()->Lookup(HttpAttributes::kVary, &vary_after);
  ASSERT_EQ(vary_before.size(), vary_after.size());
  for (size_t i = 0; i < vary_before.size(); ++i) {
    EXPECT_EQ(*vary_before[i], *vary_after[i]);
  }
}

// A property-cache lookup that completes while the worker is held schedules
// nothing; the release does.
TEST_F(ProxyFetchHoldTest, LookupCompletesWhileHeld) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);
  ProxyFetchPropertyCallbackCollector* collector =
      new ProxyFetchPropertyCallbackCollector(server_context(), kTestDomain,
                                              NewRequestContext(), options(),
                                              UserAgentMatcher::kDesktop);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  proxy_fetch->SetPendingLookup(collector);
  proxy_fetch->CompleteLookup(collector);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, fetch.headers_complete_calls());
  EXPECT_EQ("", fetch.buffer());

  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_NE("", fetch.buffer());

  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// A release while the lookup is still in flight schedules nothing; the
// lookup's completion does.
TEST_F(ProxyFetchHoldTest, ReleaseWhileLookupPending) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);
  ProxyFetchPropertyCallbackCollector* collector =
      new ProxyFetchPropertyCallbackCollector(server_context(), kTestDomain,
                                              NewRequestContext(), options(),
                                              UserAgentMatcher::kDesktop);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  proxy_fetch->SetPendingLookup(collector);
  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, fetch.headers_complete_calls());
  EXPECT_EQ("", fetch.buffer());

  proxy_fetch->CompleteLookup(collector);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_NE("", fetch.buffer());

  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// Done ends the hold: a missed release cannot stall the fetch.
TEST_F(ProxyFetchHoldTest, DoneReleasesHold) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_TRUE(fetch.done());
  EXPECT_TRUE(fetch.success());
}

TEST_F(ProxyFetchHoldTest, FailedDoneWhileHeld) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  proxy_fetch->Done(false);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_TRUE(fetch.done());
  EXPECT_FALSE(fetch.success());
}

// A release before anything was written leaves later writes on the normal
// path; a second release does nothing.
TEST_F(ProxyFetchHoldTest, ReleaseWithNothingQueuedThenWrite) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->ReleaseHtmlWorker();
  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ("", fetch.buffer());

  proxy_fetch->Write(kHeldPage, &handler_);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(1, fetch.headers_complete_calls());
  EXPECT_NE("", fetch.buffer());

  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// A network flush (follow_flushes) while held is kept, not dropped, and runs
// after the release.
TEST_F(ProxyFetchHoldTest, FollowedFlushWhileHeld) {
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->DisableFilter(RewriteOptions::kAddHead);
  options->set_follow_flushes(true);
  options->ComputeSignature();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write("<html><d>1</d>", &handler_);
  proxy_fetch->Flush(&handler_);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ("", fetch.buffer());

  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ("<html><d>1</d>|Flush|", fetch.buffer());

  proxy_fetch->Write("<d>2</d></html>", &handler_);
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ("<html><d>1</d>|Flush|<d>2</d></html>|Flush|", fetch.buffer());
}

// With flush_html the idle alarm is armed only once the worker has run, so
// time passing while held flushes nothing.
TEST_F(ProxyFetchHoldTest, IdleTimeWhileHeldFlushesNothing) {
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->EnableFilter(RewriteOptions::kConvertMetaTags);
  options->set_flush_html(true);
  options->set_idle_flush_time_ms(10);
  options->ComputeSignature();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  AdvanceTimeMs(100);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, fetch.headers_complete_calls());
  EXPECT_EQ("", fetch.buffer());
  EXPECT_FALSE(HasCharset(*fetch.response_headers()));

  proxy_fetch->ReleaseHtmlWorker();
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ(1, fetch.headers_complete_calls());
}

// Same as above, but the released worker runs before the fetch is done, so the
// idle alarm is armed while the response is still open.
TEST_F(ProxyFetchHoldTest, IdleTimeWhileHeldReleaseBeforeDone) {
  RewriteOptions* options = server_context()->global_options();
  options->ClearSignatureForTesting();
  options->EnableFilter(RewriteOptions::kConvertMetaTags);
  options->set_flush_html(true);
  options->set_idle_flush_time_ms(10);
  options->ComputeSignature();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  AdvanceTimeMs(100);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, fetch.headers_complete_calls());
  EXPECT_EQ("", fetch.buffer());

  proxy_fetch->ReleaseHtmlWorker();
  mock_scheduler()->AwaitQuiescence();
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
  EXPECT_EQ(1, fetch.headers_complete_calls());
}

// The hold gates the HTML parse only: a response that is not HTML passes
// straight through.
TEST_F(ProxyFetchTest, HoldIsInertForNonHtml) {
  NullMessageHandler handler;
  StringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  fetch.response_headers()->Add(HttpAttributes::kContentType, "text/plain");
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch =
      new MockProxyFetch(&fetch, &factory, server_context());
  proxy_fetch->response_headers()->ComputeCaching();

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write("plain text", &handler);
  EXPECT_FALSE(proxy_fetch->started_parse_);
  EXPECT_EQ("plain text", fetch.buffer());
  proxy_fetch->ReleaseHtmlWorker();
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// Copies the response headers on its own thread, the way the IIS request
// thread does in the send that carries them, until told to stop.
class HeaderCopyThread : public ThreadSystem::Thread {
 public:
  HeaderCopyThread(ThreadSystem* thread_system, const ResponseHeaders* headers)
      : Thread(thread_system, "header_copy", ThreadSystem::kJoinable),
        headers_(headers),
        stop_(false),
        rounds_(0) {}

  void Run() override {
    // At least a few rounds, then until the test thread is done driving the
    // rewriter.
    while (rounds_ < 50 || !stop_.load()) {
      copied_.clear();
      for (int i = 0, n = headers_->NumAttributes(); i < n; ++i) {
        StrAppend(&copied_, headers_->Name(i), ": ", headers_->Value(i), "\n");
      }
      ++rounds_;
    }
  }

  void Stop() { stop_.store(true); }
  const GoogleString& copied() const { return copied_; }

 private:
  const ResponseHeaders* headers_;
  std::atomic<bool> stop_;
  int rounds_;
  GoogleString copied_;
};

// Race witness for the TSAN build: one thread copies the response headers, as
// the IIS port does, while this thread drives the HTML rewriter, which would
// otherwise flush and edit them. With the hold there is no conflicting
// access; without it TSAN reports the copy against the rewriter's edits.
TEST_F(ProxyFetchHoldTest, HeaderCopyRacesNothingWhileHeld) {
  SetUpFlushingOptions();
  HoldRecordingFetch fetch(NewRequestContext());
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* proxy_fetch = NewHtmlProxyFetch(&fetch, &factory);

  proxy_fetch->HoldHtmlWorker();
  proxy_fetch->Write(kHeldPage, &handler_);
  HeaderCopyThread copier(server_context()->thread_system(),
                          fetch.response_headers());
  ASSERT_TRUE(copier.Start());
  mock_scheduler()->AwaitQuiescence();
  copier.Stop();
  copier.Join();
  EXPECT_NE(GoogleString::npos, copier.copied().find(kXPageSpeed));

  proxy_fetch->ReleaseHtmlWorker();
  proxy_fetch->Done(true);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_EQ(0, server_context()->num_active_rewrite_drivers());
}

// Verify that ProxyFetchFactory can be destroyed without crashing.
// Regression test for a SIGSEGV in spdlog::logger::sink_it_() triggered when
// the destructor called LOG() after the logging sink had been torn down during
// Apache child process shutdown.
TEST_F(ProxyFetchTest, DestroyFactoryNoCrash) {
  // Create and immediately destroy a factory with no outstanding fetches.
  { ProxyFetchFactory factory(server_context_); }
  // Test passes if we get here without crashing.
}

// Same as above but with a fetch that completes before the factory is destroyed.
TEST_F(ProxyFetchTest, DestroyFactoryAfterFetchNoCrash) {
  NullMessageHandler handler;
  server_context()->global_options()->ClearSignatureForTesting();
  server_context()->global_options()->set_max_html_parse_bytes(0L);
  server_context()->global_options()->ComputeSignature();
  StringAsyncFetch fetch(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  fetch.response_headers()->Add("Content-Type", "text/html");
  fetch.response_headers()->ComputeCaching();
  ProxyFetchFactory factory(server_context_);
  MockProxyFetch* mock_proxy_fetch =
      new MockProxyFetch(&fetch, &factory, server_context());
  mock_proxy_fetch->Write("<html>HTML</html>.", &handler);
  mock_proxy_fetch->Flush(&handler);
  mock_proxy_fetch->Done(true);
  // Factory is destroyed here — must not crash.
}

}  // namespace net_instaweb

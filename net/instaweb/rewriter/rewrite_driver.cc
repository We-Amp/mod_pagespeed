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

#include "net/instaweb/rewriter/public/rewrite_driver.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <list>
#include <map>
#include <memory>
#include <new>
#include <set>
#include <utility>  // for std::pair
#include <vector>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/flush_early.pb.h"
#include "net/instaweb/rewriter/public/common_filter.h"
#include "net/instaweb/rewriter/public/critical_selector_finder.h"
#include "net/instaweb/rewriter/public/css_outline_filter.h"
#include "net/instaweb/rewriter/public/css_tag_scanner.h"
#include "net/instaweb/rewriter/public/data_url_input_resource.h"
#include "net/instaweb/rewriter/public/debug_filter.h"
#include "net/instaweb/rewriter/public/dependency_tracker.h"
#include "net/instaweb/rewriter/public/dom_stats_filter.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/domain_rewrite_filter.h"
#include "net/instaweb/rewriter/public/downstream_cache_purger.h"
#include "net/instaweb/rewriter/public/file_input_resource.h"
#include "net/instaweb/rewriter/public/file_load_policy.h"
#include "net/instaweb/rewriter/public/html_vary_filter.h"
#include "net/instaweb/rewriter/public/in_place_rewrite_context.h"
#include "net/instaweb/rewriter/public/js_outline_filter.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/property_cache_util.h"
#include "net/instaweb/rewriter/public/refused_base_policy.h"
#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/rewrite_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/scan_filter.h"
#include "net/instaweb/rewriter/public/served_savings.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/url_input_resource.h"
#include "net/instaweb/rewriter/public/url_left_trim_filter.h"
#include "net/instaweb/rewriter/public/url_namer.h"
#include "net/instaweb/util/public/fallback_property_page.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/mapped_shared_string.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/proto_util.h"
#include "pagespeed/kernel/base/request_trace.h"
#include "pagespeed/kernel/base/sha1_signature.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/cache/cache_interface.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_filter.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/html_parse.h"
#include "pagespeed/kernel/html/html_writer_filter.h"
#include "pagespeed/kernel/http/compressed_body.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/thread/scheduler.h"
#include "pagespeed/kernel/thread/scheduler_sequence.h"
#include "pagespeed/kernel/util/statistics_logger.h"
#include "pagespeed/opt/logging/log_record.h"

namespace net_instaweb {

class RewriteDriverPool;

namespace {

const int kTestTimeoutMs = 10000;
const char kDeadlineExceeded[] = "deadline_exceeded";

// Bounds the number of comments one call of InsertDebugComments adds, that is,
// for each list of debug messages.
const int kMaxDebugCommentsPerList = 32;

// What a comment adds to the output besides its text: "<!--" and "-->".
const int64 kCommentDelimiterBytes = 7;

// Provides hook to CacheUrlAsyncFetcher to protect the lifetime of the
// RewriteDriver which owns fetcher, otherwise, fetcher may be deleted
// by the time background fetch completes.
class RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks
    : public CacheUrlAsyncFetcher::AsyncOpHooks {
 public:
  explicit RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks(
      RewriteDriver* rewrite_driver)
      : rewrite_driver_(rewrite_driver) {}

  ~RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks() override {}

  // TODO(pulkitg): Remove session fetchers, so that fetcher can live as long
  // server is alive and there is no need of
  // {Increment/Decrement}AsyncEventsCount().
  void StartAsyncOp() override {
    // Increment async_events_counts so that driver will be alive as long as
    // background fetch happens in CacheUrlAsyncFetcher.
    rewrite_driver_->IncrementAsyncEventsCount();
  }

  void FinishAsyncOp() override {
    rewrite_driver_->DecrementAsyncEventsCount();
  }

 private:
  RewriteDriver* rewrite_driver_;

  RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks(
      const RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks&) = delete;
  RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks& operator=(
      const RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks&) = delete;
};

// RAII guard that calls Statistics::UpdateConsoleLogIfRequired() on
// destruction.  Used in Fetch methods where "this" may be deleted before
// the function returns, so the statistics pointer must be captured up
// front; the server context's statistics outlives the driver.
class ScopedStatsLoggerUpdate {
 public:
  explicit ScopedStatsLoggerUpdate(Statistics* statistics)
      : statistics_(statistics) {}
  ~ScopedStatsLoggerUpdate() {
    if (statistics_ != nullptr) {
      statistics_->UpdateConsoleLogIfRequired();
    }
  }

 private:
  Statistics* const statistics_;
  ScopedStatsLoggerUpdate(const ScopedStatsLoggerUpdate&) = delete;
  ScopedStatsLoggerUpdate& operator=(const ScopedStatsLoggerUpdate&) = delete;
};

}  // namespace

const char RewriteDriver::kDomCohort[] = "dom";
const char RewriteDriver::kBeaconAskedCssCohort[] = "beacon_asked_css";
const char RewriteDriver::kBeaconCssCohort[] = "beacon_css";
const char RewriteDriver::kBeaconAskedImagesCohort[] = "beacon_asked_images";
const char RewriteDriver::kBeaconImagesCohort[] = "beacon_images";
const char RewriteDriver::kDependenciesCohort[] = "dependencies_cohort";
const char RewriteDriver::kSubresourcesPropertyName[] = "subresources";
const char RewriteDriver::kStatusCodePropertyName[] = "status_code";

const char RewriteDriver::kLastRequestTimestamp[] = "last_request_timestamp";
const char RewriteDriver::kParseSizeLimitExceeded[] =
    "parse_size_limit_exceeded";

int RewriteDriver::initialized_count_ = 0;

RewriteDriver::RewriteDriver(MessageHandler* message_handler,
                             FileSystem* file_system,
                             UrlAsyncFetcher* url_async_fetcher)
    : HtmlParse(message_handler),
      base_was_set_(false),
      refs_before_base_(false),
      other_base_problem_(false),
      filters_added_(false),
      externally_managed_(false),
      ref_counts_(this),
      release_driver_(false),
      waiting_(kNoWait),
      waiting_deadline_reached_(false),
      fully_rewrite_on_flush_(false),
      fast_blocking_rewrite_(true),
      flush_requested_(false),
      flush_occurred_(false),
      is_lazyload_script_flushed_(false),
      write_property_cache_dom_cohort_(false),
      should_skip_parsing_(kNotSet),
      response_headers_(nullptr),
      status_code_(HttpStatus::kUnknownStatusCode),
      max_page_processing_delay_ms_(-1),
      num_initiated_rewrites_(0),
      num_detached_rewrites_(0),
      possibly_quick_rewrites_(0),
      file_system_(file_system),
      server_context_(nullptr),
      scheduler_(nullptr),
      default_url_async_fetcher_(url_async_fetcher),
      url_async_fetcher_(default_url_async_fetcher_),
      dom_stats_filter_(nullptr),
      scan_filter_(this),
      controlling_pool_(nullptr),
      cache_url_async_fetcher_async_op_hooks_(
          new RewriteDriverCacheUrlAsyncFetcherAsyncOpHooks(this)),
      html_worker_(nullptr),
      rewrite_worker_(nullptr),
      low_priority_rewrite_worker_(nullptr),
      writer_(nullptr),
      fallback_property_page_(nullptr),
      owns_property_page_(false),
      device_type_(UserAgentMatcher::kDesktop),
      xhtml_mimetype_computed_(false),
      xhtml_status_(kXhtmlUnknown),
      num_inline_preview_images_(0),
      inlined_image_bytes_(0),
      debug_output_bytes_(0),
      debug_output_truncated_(false),
      debug_truncation_noted_(false),
      num_bytes_in_(0),
      debug_filter_(nullptr),
      can_rewrite_resources_(true),
      is_nested_(false),
      request_context_(nullptr),
      start_time_ms_(0),
      defer_instrumentation_script_(false),
      is_amp_(false),
      is_hydrated_document_(false),
      js_deferral_started_(false),
      downstream_cache_purger_(this)
// NOTE:  Be sure to clear per-request member variables in Clear()
{  // NOLINT  -- I want the initializer-list to end with that comment.
  // The Scan filter always goes first so it can find base-tags.
  early_pre_render_filters_.push_back(&scan_filter_);

  dependency_tracker_ = std::make_unique<DependencyTracker>(this);

  // Publish the initial (empty) CSP context version so that
  // content_security_policy() is always dereferenceable, even before
  // the first Clear().
  ClearCspPolicies();

  // Likewise for base_url() and decoded_base_url().
  ClearBaseUrls();
}

void RewriteDriver::PopulateRequestContext() {
  if ((request_context_.get() != nullptr && (request_headers_ != nullptr))) {
    request_context_->SetAcceptsWebp(
        request_properties_->SupportsWebpRewrittenUrls());
    // The broad bit above includes user-agent-derived grants (the legacy
    // Android allow-list and the no-navigation-Accept fallback). The
    // second bit records the narrower "the request itself advertised
    // image/webp" fact -- RequestProperties::SupportsWebpInPlace() is exactly
    // that predicate -- so that the Vary: Accept cache-validity check can
    // distinguish an observed Accept header from a UA guess (see
    // OptionsAwareHTTPCacheCallback::IsCacheValid).
    request_context_->SetAcceptsWebpViaAcceptHeader(
        request_properties_->SupportsWebpInPlace());
    // The AVIF counterpart, for the same cache-validity check. AVIF has no
    // user-agent-derived grant, so there is no broad bit to set
    // alongside it. SupportsAvifInPlace() ANDs the Accept-header fact with the
    // downstream cache's advertised AVIF capability, exactly as its WebP twin
    // above does -- so behind a PS-CapabilityList that omits the AVIF filter
    // id the bit is false even for a request that advertised image/avif. That
    // is the conservative direction (extra revalidation, never wrong bytes).
    // Must be stamped here, before the Freeze() below -- every setter
    // DCHECKs !frozen_.
    request_context_->SetAcceptsAvifViaAcceptHeader(
        request_properties_->SupportsAvifInPlace());
    request_context_->SetAcceptsGzip(request_properties_->AcceptsGzip());
    request_context_->Freeze();
  }
}

void RewriteDriver::SetRequestHeaders(const RequestHeaders& headers) {
  DCHECK(request_headers_.get() == nullptr);
  RequestHeaders* new_request_headers = new RequestHeaders();
  new_request_headers->CopyFrom(headers);
  new_request_headers->PopulateLazyCaches();
  request_headers_.reset(new_request_headers);
  ClearRequestProperties();

  const char* user_agent =
      request_headers_->Lookup1(HttpAttributes::kUserAgent);
  if (user_agent != nullptr) {
    user_agent_ = user_agent;
    request_properties_->SetUserAgent(user_agent_);
  }

  request_properties_->ParseRequestHeaders(*request_headers_);
  PopulateRequestContext();
}

void RewriteDriver::SetWebBotAuthVerdict(bool signature_verified_agent) {
  request_properties_->SetWebBotAuthVerdict(signature_verified_agent);
}

void RewriteDriver::set_request_context(const RequestContextPtr& x) {
  // Ideally, we would have a CHECK(x.get() != NULL) here, since all "real"
  // RewriteDrivers should have a valid request context.
  //
  // However, one use-case currently prevent this --
  // ServerContext::InitWorkersAndDecodingDriver() creates a new driver
  // to decode options. This creation, via NewUnmanagedRewriteDriver(), invokes
  // this method with the provided request context, which really should be NULL
  // because it is not associated with a request.
  //
  // In lieu of the significant refactor required to move option decoding out
  // of RewriteDriver or synthesizing a context, we allow NULL here, and opt
  // to instead CHECK aggressively on code paths that really should have a
  // request context; i.e., those necessarily associated with page serving
  // rather than option decoding.
  request_context_.reset(x);
  if (request_context_.get() != nullptr) {
    request_context_->log_record()->SetRewriterInfoMaxSize(
        options()->max_rewrite_info_log_size());
    request_context_->log_record()->SetAllowLoggingUrls(
        options()->allow_logging_urls_in_log_record());
    request_context_->log_record()->SetLogUrlIndices(
        options()->log_url_indices());
    PopulateRequestContext();
  }
}

AbstractLogRecord* RewriteDriver::log_record() {
  CHECK(request_context_.get() != nullptr);
  return request_context_->log_record();
}

RewriteDriver::~RewriteDriver() {
  if (rewrite_worker_ != nullptr) {
    scheduler_->UnregisterWorker(rewrite_worker_);
    server_context_->rewrite_workers()->FreeSequence(rewrite_worker_);
  }
  if (html_worker_ != nullptr) {
    scheduler_->UnregisterWorker(html_worker_);
    server_context_->html_workers()->FreeSequence(html_worker_);
  }
  if (low_priority_rewrite_worker_ != nullptr) {
    scheduler_->UnregisterWorker(low_priority_rewrite_worker_);
    server_context_->low_priority_rewrite_workers()->FreeSequence(
        low_priority_rewrite_worker_);
  }
  Clear();
  filters_to_delete_.clear();
  STLDeleteElements(&resource_claimants_);
}

RewriteDriver* RewriteDriver::Clone() {
  RewriteDriver* result;
  RewriteDriverPool* pool = controlling_pool();
  if (pool == nullptr) {
    // TODO(jmarantz): when used with SetParent, it should not be
    // necessary to clone the options here.  Once we set the child's
    // parent to this, the child will reference this->options() and
    // ignores its self_options_.  To exploit that, we'd need to
    // make a different entry-point for CloneAndSetParent.
    RewriteOptions* options_copy = options()->Clone();
    options_copy->ComputeSignature();
    result =
        server_context_->NewCustomRewriteDriver(options_copy, request_context_);
  } else {
    result = server_context_->NewRewriteDriverFromPool(pool, request_context_);
  }
  result->is_nested_ = true;

  // Remove any Via headers for the nested driver.  This is intended for
  // removing "Via:1.1 google", so that nested drivers don't wind up
  // adding cc:public into intermediate cached results.
  //
  // Note that we *do* want to propagate http/2 detection to nested drivers.
  // This is OK because it gets captured in the RequestContext, which is
  // shared, and is not reconstructed from request-headers.
  RequestHeaders headers;
  headers.CopyFrom(*request_headers_);
  headers.RemoveAll(HttpAttributes::kVia);
  result->SetRequestHeaders(headers);

  return result;
}

void RewriteDriver::Clear() NO_THREAD_SAFETY_ANALYSIS {
  if (scheduler_sequence_.get() != nullptr) {
    CleanupRequestThread();
  }

  HtmlParse::Clear();

  // If this was a fetch, fetch_rewrites_ may still hold a reference to a
  // RewriteContext.
  STLDeleteElements(&fetch_rewrites_);

  DCHECK(!flush_requested_);
  release_driver_ = false;
  downstream_cache_purger_.Clear();
  write_property_cache_dom_cohort_ = false;
  ClearBaseUrls();
  DCHECK(!base_url().IsAnyValid());
  fetch_url_.clear();

  if (!server_context_->shutting_down()) {
    if (!externally_managed_) {
      ref_counts_.DCheckAllCountsZero();
    }
    DCHECK(primary_rewrite_context_map_.empty());
    DCHECK(initiated_rewrites_.empty());
    DCHECK(detached_rewrites_.empty());
    DCHECK(rewrites_.empty());
    DCHECK_EQ(0, possibly_quick_rewrites_);
  }
  xhtml_mimetype_computed_ = false;
  xhtml_status_ = kXhtmlUnknown;

  should_skip_parsing_ = kNotSet;
  max_page_processing_delay_ms_ = -1;
  request_headers_.reset(nullptr);
  response_headers_ = nullptr;
  status_code_ = 0;
  page_may_be_private_ = false;
  flush_requested_ = false;
  flush_occurred_ = false;
  html_vary_tokens_added_.clear();
  defer_instrumentation_script_ = false;
  is_amp_ = false;
  is_hydrated_document_ = false;
  js_deferral_started_ = false;
  executing_rewrite_tasks_.set_value(false);
  is_lazyload_script_flushed_ = false;
  base_was_set_ = false;
  refs_before_base_ = false;
  other_base_problem_.store(false);
  containing_charset_.clear();
  document_bom_charset_.clear();
  fully_rewrite_on_flush_ = false;
  fast_blocking_rewrite_ = true;
  num_inline_preview_images_ = 0;
  inlined_image_bytes_ = 0;
  page_work_budget_.Reset();
  images_opted_out_.clear();
  debug_output_bytes_ = 0;
  debug_output_truncated_ = false;
  debug_truncation_noted_ = false;
  num_bytes_in_ = 0;
  flush_early_info_.reset(nullptr);
  can_rewrite_resources_ = true;
  is_nested_ = false;
  nested_fetch_may_fall_back_ = false;
  nested_for_requested_url_ = false;
  num_initiated_rewrites_ = 0;
  num_detached_rewrites_ = 0;
  if (request_context_.get() != nullptr) {
    request_context_->WriteBackgroundRewriteLog();
    request_context_.reset(nullptr);
  }
  start_time_ms_ = 0;

  critical_images_info_.reset(nullptr);
  critical_selector_info_.reset(nullptr);

  if (owns_property_page_) {
    delete fallback_property_page_;
  }
  fallback_property_page_ = nullptr;
  origin_property_page_.reset();
  owns_property_page_ = false;
  device_type_ = UserAgentMatcher::kDesktop;
  pagespeed_query_params_.clear();
  pagespeed_option_cookies_.clear();

  // Reset to the default fetcher from any session fetcher
  // (as the request is over).
  url_async_fetcher_ = default_url_async_fetcher_;
  STLDeleteElements(&owned_url_async_fetchers_);
  ClearRequestProperties();
  user_agent_.clear();

  ClearCspPolicies();
  server_csp_headers_.clear();
}

// Must be called with rewrite_mutex() held.
bool RewriteDriver::RewritesComplete() const {
  // 3 kinds of rewrites triggered from HTML:
  bool no_pending_rewrites =
      (ref_counts_.QueryCountMutexHeld(kRefPendingRewrites) == 0);
  bool no_deleting_rewrites =
      (ref_counts_.QueryCountMutexHeld(kRefDeletingRewrites) == 0);
  bool no_detached_rewrites = detached_rewrites_.empty();
  DCHECK_EQ(static_cast<int>(detached_rewrites_.size()),
            ref_counts_.QueryCountMutexHeld(kRefDetachedRewrites));

  // And also user-facing fetches. Note that background fetches are handled
  // by IsDone separately.
  bool no_user_facing_fetch =
      (ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing) == 0);

  return no_pending_rewrites && no_deleting_rewrites && no_detached_rewrites &&
         no_user_facing_fetch;
}

void RewriteDriver::WaitForCompletion() {
  BoundedWaitFor(kWaitForCompletion, -1);
}

void RewriteDriver::WaitForShutDown() { BoundedWaitFor(kWaitForShutDown, -1); }

void RewriteDriver::BoundedWaitFor(WaitMode mode, int64 timeout_ms) {
  SchedulerBlockingFunction wait(scheduler_);
  {
    ScopedMutex lock(rewrite_mutex());
    ref_counts_.AddRefMutexHeld(kRefUser);
    CheckForCompletionAsync(mode, timeout_ms, &wait);
  }
  wait.Block();
#ifndef NDEBUG
  {
    ScopedMutex lock(rewrite_mutex());
    CHECK_EQ(waiting_, kNoWait);
  }
#endif
  DropReference(kRefUser);
}

void RewriteDriver::CheckForCompletionAsync(WaitMode wait_mode,
                                            int64 timeout_ms, Function* done) {
  scheduler_->DCheckLocked();
  DCHECK_NE(kNoWait, wait_mode);
  DCHECK_EQ(kNoWait, waiting_);
  waiting_ = wait_mode;
  waiting_deadline_reached_ = false;

  int64 end_time_ms;
  if (timeout_ms <= 0) {
    end_time_ms = -1;  // Encodes unlimited
  } else {
    end_time_ms = server_context()->timer()->NowMonotonicMs() + timeout_ms;
  }

  TryCheckForCompletion(wait_mode, end_time_ms, done);
}

void RewriteDriver::TryCheckForCompletion(WaitMode wait_mode, int64 end_time_ms,
                                          Function* done)
    NO_THREAD_SAFETY_ANALYSIS {
  scheduler_->DCheckLocked();
  int64 now_ms = server_context_->timer()->NowMonotonicMs();
  int64 sleep_ms;
  if (end_time_ms < 0) {
    waiting_deadline_reached_ = false;  // Unlimited wait..
    sleep_ms = kTestTimeoutMs;
  } else {
    waiting_deadline_reached_ = (now_ms >= end_time_ms);
    if (waiting_deadline_reached_) {
      // If deadline is already reached if we keep going we will want to use
      // long sleeps since we expect to be woken up based on conditions.
      sleep_ms = kTestTimeoutMs;
    } else {
      sleep_ms = end_time_ms - now_ms;
    }
  }

  // Note that we may end up going past the deadline in order to make sure
  // that at least the metadata cache lookups have a chance to come in.
  if (!IsDone(wait_mode, waiting_deadline_reached_)) {
    scheduler_->TimedWaitMs(
        sleep_ms, MakeFunction(this, &RewriteDriver::TryCheckForCompletion,
                               wait_mode, end_time_ms, done));
  } else {
    // Done. Note that we may get deleted by our callback, so we have to
    // make sure to save the mutex pointer. The thread annotation can't deal
    // with this aliasing, hence the need for NO_THREAD_SAFETY_ANALYSIS above.
    AbstractMutex* mutex = rewrite_mutex();
    waiting_ = kNoWait;
    mutex->Unlock();
    done->CallRun();
    mutex->Lock();
  }
}

bool RewriteDriver::IsDone(WaitMode wait_mode, bool deadline_reached) {
  int async_events = ref_counts_.QueryCountMutexHeld(kRefAsyncEvents);
  if (async_events > 0 && WaitForPendingAsyncEvents(wait_mode)) {
    return false;
  }

  int render_blocking_async_events =
      ref_counts_.QueryCountMutexHeld(kRefRenderBlockingAsyncEvents);
  if (render_blocking_async_events > 0) {
    return false;
  }

  // Before deadline, we're happy only if we're 100% done.
  if (!deadline_reached) {
    bool have_background_fetch =
        (ref_counts_.QueryCountMutexHeld(kRefFetchBackground) != 0);
    return RewritesComplete() &&
           !((wait_mode == kWaitForShutDown) && have_background_fetch);
  } else {
    // When we've reached the deadline, if we're Render()'ing
    // we also give the jobs we can serve from cache a chance to finish
    // (so they always render).
    // We do not have to worry about possibly_quick_rewrites_ not being
    // incremented yet as jobs are only initiated from the HTML parse thread.
    if (wait_mode == kWaitForCachedRender) {
      return (possibly_quick_rewrites_ == 0);
    } else {
      return true;
    }
  }
}

void RewriteDriver::ExecuteFlushIfRequested() {
  if (flush_requested_) {
    Flush();
  }
}

void RewriteDriver::ExecuteFlushIfRequestedAsync(Function* callback) {
  if (flush_requested_) {
    FlushAsync(callback);
  } else {
    callback->CallRun();
  }
}

void RewriteDriver::Flush() {
  SchedulerBlockingFunction wait(scheduler_);
  FlushAsync(&wait);
  wait.Block();
  flush_requested_ = false;
}

void RewriteDriver::FlushAsync(Function* callback) {
  DCHECK(request_context_.get() != nullptr);
  TraceLiteral("RewriteDriver::FlushAsync()");
  flush_requested_ = false;

  // While events are buffered (until AmpDocumentFilter has decided whether
  // the document is AMP) the filters must not see them, and nothing can be
  // rendered. The flush still counts as having happened, as the response
  // headers may already have been sent; the Vary tokens are added now,
  // because HtmlVaryFilter will not get to run before they are.
  if (buffer_events()) {
    HtmlVaryFilter::AddVaryTokens(this);
    HtmlParse::Flush();
    flush_occurred_ = true;
    callback->CallRun();
    return;
  }

  if (debug_filter_ != nullptr) {
    debug_filter_->StartRender();
  }

  // Figure out which filters should be enabled and whether any enabled filter
  // can modify urls.
  DetermineFiltersBehavior();

  // is_hydrated_document_ is read per filter: ScanFilter comes first and can
  // set it during this very loop.
  for (auto filter : early_pre_render_filters_) {
    if (filter->is_enabled() &&
        !(is_hydrated_document_ && filter->SkippedOnHydratedPages())) {
      ApplyFilter(filter);
    }
  }
  for (auto filter : pre_render_filters_) {
    if (filter->is_enabled() &&
        !(is_hydrated_document_ && filter->SkippedOnHydratedPages())) {
      ApplyFilter(filter);
    }
  }

  if (is_hydrated_document_) {
    HtmlParse::DisableFiltersSkippedOnHydratedPages();
  }

  int num_rewrites = rewrites_.size();

  // Copy all of the RewriteContext* into the initiated_rewrites_ set
  // *before* initiating them, as we are doing this before we lock.
  // The RewriteThread can start mutating the initiated_rewrites_
  // set as soon as one is initiated.
  {
    // If not locked, this WRITE to initiated_rewrites_ can race with
    // locked READs of initiated_rewrites_ in RewriteComplete which
    // runs in the Rewrite thread.  Note that the DCHECK above, of
    // initiated_rewrites_.empty(), is a READ and it's OK to have
    // concurrent READs.
    ScopedMutex lock(rewrite_mutex());

    // Note that no actual resource Rewriting can occur until this point
    // is reached, where we initiate all the RewriteContexts.
    DCHECK(initiated_rewrites_.empty());

    DCHECK_EQ(ref_counts_.QueryCountMutexHeld(kRefPendingRewrites),
              num_rewrites);
    initiated_rewrites_.insert(rewrites_.begin(), rewrites_.end());
    num_initiated_rewrites_ += num_rewrites;

    // We must also start tasks while holding the lock, as otherwise a
    // successor task may complete and delete itself before we see if we
    // are the ones to start it.
    for (int i = 0; i < num_rewrites; ++i) {
      RewriteContext* rewrite_context = rewrites_[i];
      if (!rewrite_context->chained()) {
        rewrite_context->Initiate();
      }
    }
  }
  rewrites_.clear();

  {
    ScopedMutex lock(rewrite_mutex());
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchBackground));
    Function* flush_async_done = MakeFunction(
        this, &RewriteDriver::QueueFlushAsyncDone, num_rewrites, callback);
    if (fully_rewrite_on_flush_) {
      CheckForCompletionAsync(kWaitForCompletion, -1, flush_async_done);
    } else {
      int64 deadline = ComputeCurrentFlushWindowRewriteDelayMs();
      CheckForCompletionAsync(kWaitForCachedRender, deadline, flush_async_done);
    }
  }
}

int64 RewriteDriver::ComputeCurrentFlushWindowRewriteDelayMs() {
  int64 deadline = rewrite_deadline_ms();
  // If we've configured a max processing delay for the entire page, enforce
  // that limit here.
  if (max_page_processing_delay_ms_ > 0) {
    int64 ms_since_start =
        server_context_->timer()->NowMonotonicMs() - start_time_ms_;
    int64 ms_remaining = max_page_processing_delay_ms_ - ms_since_start;
    // If the deadline for the current flush window (deadline) is less
    // than the overall time remaining (ms_remaining), we enforce the
    // per-flush window deadline. Otherwise, we wait for the overall
    // page deadline.
    //
    // In any case, we require a minimum value of 1 millisecond since
    // a value <= 0 implies an unlimited wait.
    deadline =
        std::max(std::min(ms_remaining, deadline), static_cast<int64>(1));
  }
  return deadline;
}

void RewriteDriver::QueueFlushAsyncDone(int num_rewrites, Function* callback) {
  html_worker_->Add(MakeFunction(this, &RewriteDriver::FlushAsyncDone,
                                 num_rewrites, callback));
}

void RewriteDriver::FlushAsyncDone(int num_rewrites, Function* callback) {
  DCHECK(request_context_.get() != nullptr);
  TraceLiteral("RewriteDriver::FlushAsyncDone()");

  {
    ScopedMutex lock(rewrite_mutex());
    DCHECK_EQ(0, possibly_quick_rewrites_);
    int still_pending_rewrites =
        ref_counts_.QueryCountMutexHeld(kRefPendingRewrites);
    int completed_rewrites = num_rewrites - still_pending_rewrites;

    // If the output cache lookup came as a HIT in after the deadline, that
    // means that (a) we can't use the result and (b) we don't need
    // to re-initiate the rewrite since it was in fact in cache.  Hopefully
    // the cache system will respond to HIT by making the next HIT faster
    // so it meets our deadline.  In either case we will track with stats.
    //
    RewriteStats* stats = server_context_->rewrite_stats();
    stats->cached_output_hits()->Add(completed_rewrites);
    stats->cached_output_missed_deadline()->Add(still_pending_rewrites);
    {
      // Add completed_rewrites (from this flush window) to the logged value.
      ScopedMutex lock(log_record()->mutex());
      MetadataCacheInfo* metadata_log_info =
          log_record()->logging_info()->mutable_metadata_cache_info();
      metadata_log_info->set_num_rewrites_completed(
          metadata_log_info->num_rewrites_completed() + completed_rewrites);
    }

    // Detach all rewrites that are still outstanding, by moving them from
    // initiated_rewrites_ to detached_rewrites_; also notify them that they
    // will not be rendered.
    for (auto rewrite_context : initiated_rewrites_) {
      // If debugging is enabled, annotate that we have missed our rewrite
      // deadline.
      if (options()->Enabled(RewriteOptions::kDebug)) {
        for (int i = 0, n = rewrite_context->num_slots(); i < n; ++i) {
          ResourceSlotPtr slot = rewrite_context->slot(i);
          const char* id = rewrite_context->id();
          StringFilterMap::const_iterator p = resource_filter_map_.find(id);
          if (p != resource_filter_map_.end()) {
            RewriteFilter* filter = p->second;
            InsertDebugComment(DeadlineExceededMessage(filter->Name()),
                               slot->element());
          } else {
            InsertDebugComment(kDeadlineExceeded, slot->element());
          }
        }
      }
      rewrite_context->WillNotRender();
      detached_rewrites_.insert(rewrite_context);
      ++num_detached_rewrites_;
      ref_counts_.AddRefMutexHeld(kRefDetachedRewrites);
      ref_counts_.ReleaseRefMutexHeld(kRefPendingRewrites);
    }
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefPendingRewrites));
    initiated_rewrites_.clear();

    slots_.clear();
    inline_slots_.clear();
    inline_attribute_slots_.clear();
    // Nothing in this flush window renders any more, so write each srcset
    // back once with whatever its slots rendered.
    for (const auto& c : srcset_collections_) {
      c->Commit();
      c->Detach();
    }
    srcset_collections_.clear();
    images_opted_out_.clear();
  }

  // Notify all enabled pre-render filters that rendering is done.
  if (debug_filter_ != nullptr) {
    debug_filter_->RenderDone();
  }

  for (auto filter : early_pre_render_filters_) {
    if (filter->is_enabled()) {
      filter->RenderDone();
    }
  }
  for (auto filter : pre_render_filters_) {
    if (filter->is_enabled()) {
      filter->RenderDone();
    }
  }

  // Run all the post-render filters, and clear the event queue.
  HtmlParse::Flush();
  flush_occurred_ = true;
  callback->CallRun();
}

GoogleString RewriteDriver::DeadlineExceededMessage(StringPiece filter_name) {
  return StrCat(kDeadlineExceeded, " for filter ", filter_name);
}

// Initialize(), InitStats(), and Terminate() are defined in
// rewrite_driver_filter_init.cc to keep filter dependencies out of the
// core driver.

void RewriteDriver::SetServerContext(ServerContext* server_context)
    NO_THREAD_SAFETY_ANALYSIS {
  DCHECK(server_context_ == nullptr);
  server_context_ = server_context;
  scheduler_ = server_context_->scheduler();
  ref_counts_.set_mutex(rewrite_mutex());
  set_timer(server_context->timer());
  rewrite_worker_ = server_context_->rewrite_workers()->NewSequence();
  html_worker_ = server_context_->html_workers()->NewSequence();
  low_priority_rewrite_worker_ =
      server_context_->low_priority_rewrite_workers()->NewSequence();
  scheduler_->RegisterWorker(rewrite_worker_);
  scheduler_->RegisterWorker(html_worker_);
  scheduler_->RegisterWorker(low_priority_rewrite_worker_);
  dependency_tracker_->SetServerContext(server_context);

  RegisterBuiltinRewriteFilters();
}

PropertyCache::CohortVector RewriteDriver::GetCohortList(
    const PropertyCache* pcache, const RewriteOptions* options,
    const ServerContext* server_context) {
  const bool need_deps = options->NeedsDependenciesCohort();
  const RewriteDriverFactory* factory = server_context->factory();
  const bool need_css = UsesCssReports(*options, *factory);
  const bool need_images = UsesImageReports(*options, *factory);
  const BeaconCohorts& css = server_context->css_beacon_cohorts();
  const BeaconCohorts& images = server_context->image_beacon_cohorts();
  PropertyCache::CohortVector filtered_cohorts;
  for (const PropertyCache::Cohort* cohort : pcache->GetAllCohorts()) {
    if ((!need_deps && cohort == server_context->dependencies_cohort()) ||
        (!need_css && (cohort == css.requests || cohort == css.reports)) ||
        (!need_images &&
         (cohort == images.requests || cohort == images.reports))) {
      continue;
    }
    filtered_cohorts.push_back(cohort);
  }
  return filtered_cohorts;
}

void RewriteDriver::PropertyCacheSetupDone() { dependency_tracker_->Start(); }

RequestTrace* RewriteDriver::trace_context() {
  return request_context_.get() == nullptr
             ? nullptr
             : request_context_->root_trace_context();
}

void RewriteDriver::TracePrintf(const char* fmt, ...) {
  if (trace_context() == nullptr || !trace_context()->tracing_enabled()) {
    return;
  }
  va_list argp;
  va_start(argp, fmt);
  trace_context()->TraceVPrintf(fmt, argp);
  va_end(argp);
}

void RewriteDriver::TraceLiteral(const char* literal) {
  if (trace_context() == nullptr || !trace_context()->tracing_enabled()) {
    return;
  }
  trace_context()->TraceLiteral(literal);
}

void RewriteDriver::TraceString(const GoogleString& s) {
  if (trace_context() == nullptr || !trace_context()->tracing_enabled()) {
    return;
  }
  trace_context()->TraceString(s);
}

// AddFilters(), AddPreRenderFilters(), and AddPostRenderFilters() are
// defined in rewrite_driver_filter_init.cc to keep filter dependencies
// out of the core driver.

void RewriteDriver::AddOwnedEarlyPreRenderFilter(HtmlFilter* filter) {
  filters_to_delete_.emplace_back(filter);
  early_pre_render_filters_.push_back(filter);
}

void RewriteDriver::PrependOwnedPreRenderFilter(HtmlFilter* filter) {
  filters_to_delete_.emplace_back(filter);
  pre_render_filters_.push_front(filter);
}

void RewriteDriver::AppendOwnedPreRenderFilter(HtmlFilter* filter) {
  filters_to_delete_.emplace_back(filter);
  pre_render_filters_.push_back(filter);
}

void RewriteDriver::AppendUnownedPreRenderFilter(HtmlFilter* filter) {
  pre_render_filters_.push_back(filter);
}

void RewriteDriver::AddOwnedPostRenderFilter(HtmlFilter* filter) {
  filters_to_delete_.emplace_back(filter);
  AddUnownedPostRenderFilter(filter);
}

void RewriteDriver::AddUnownedPostRenderFilter(HtmlFilter* filter) {
  HtmlParse::AddFilter(filter);
}

void RewriteDriver::AppendRewriteFilter(RewriteFilter* filter) {
  CHECK(filter != nullptr);
  RegisterRewriteFilter(filter);
  pre_render_filters_.push_back(filter);
}

void RewriteDriver::PrependRewriteFilter(RewriteFilter* filter) {
  CHECK(filter != nullptr);
  RegisterRewriteFilter(filter);
  pre_render_filters_.push_front(filter);
}

void RewriteDriver::AddResourceUrlClaimant(ResourceUrlClaimant* claimant) {
  CHECK(claimant != nullptr);
  resource_claimants_.push_back(claimant);
}

void RewriteDriver::EnableRewriteFilter(const char* id) {
  RewriteFilter* filter = resource_filter_map_[id];
  CHECK(filter != nullptr);
  pre_render_filters_.push_back(filter);
}

void RewriteDriver::RegisterRewriteFilter(RewriteFilter* filter) {
  // Track resource_fetches if we care about statistics.  Note that
  // the statistics are owned by the server context, which generally
  // should be set up prior to the rewrite_driver.
  //
  // TODO(sligocki): It'd be nice to get this into the constructor.
  resource_filter_map_[filter->id()] = filter;
  filters_to_delete_.emplace_back(filter);
}

void RewriteDriver::SetWriter(Writer* writer) {
  writer_ = writer;
  if (html_writer_filter_ == nullptr) {
    html_writer_filter_ = std::make_unique<HtmlWriterFilter>(this);
    html_writer_filter_->set_case_fold(options()->lowercase_html_names());
    if (options()->Enabled(RewriteOptions::kHtmlWriterFilter)) {
      HtmlParse::AddFilter(html_writer_filter_.get());
    }
  }

  html_writer_filter_->set_writer(writer);
}

Statistics* RewriteDriver::statistics() const {
  return (server_context_ == nullptr) ? nullptr : server_context_->statistics();
}

void RewriteDriver::SetSessionFetcher(UrlAsyncFetcher* f) {
  url_async_fetcher_ = f;
  owned_url_async_fetchers_.push_back(f);
}

CacheUrlAsyncFetcher* RewriteDriver::CreateCustomCacheFetcher(
    UrlAsyncFetcher* base_fetcher) {
  return server_context()->CreateCustomCacheFetcher(
      options(), CacheFragment(), cache_url_async_fetcher_async_op_hooks_.get(),
      base_fetcher);
}

CacheUrlAsyncFetcher* RewriteDriver::CreateCacheFetcher() {
  return CreateCustomCacheFetcher(url_async_fetcher_);
}

CacheUrlAsyncFetcher* RewriteDriver::CreateCacheOnlyFetcher() {
  CacheUrlAsyncFetcher* fetcher = CreateCustomCacheFetcher(nullptr);
  if (scheduler_sequence_.get() != nullptr) {
    fetcher->set_response_sequence(scheduler_sequence_.get());
  }
  return fetcher;
}

bool RewriteDriver::Decode(StringPiece leaf,
                           ResourceNamer* resource_namer) const {
  return resource_namer->Decode(
      leaf, server_context()->hasher()->HashSizeInChars(), SignatureLength());
}

int RewriteDriver::SignatureLength() const {
  return options()->url_signing_key().empty()
             ? 0
             : options()->sha1signature()->SignatureSizeInChars();
}

bool RewriteDriver::DecodeOutputResourceNameHelper(
    const GoogleUrl& gurl, const RewriteOptions* options_to_use,
    const UrlNamer* url_namer, ResourceNamer* namer_out,
    OutputResourceKind* kind_out, RewriteFilter** filter_out,
    GoogleString* url_base, StringVector* urls) const {
  // In forward proxy in preserve-URLs mode we want to fetch .pagespeed.
  // resource, i.e. do not decode and and do not fetch original (especially
  // that encoded one will never be cached internally).
  if (options_to_use != nullptr && options_to_use->oblivious_pagespeed_urls()) {
    return false;
  }

  // First, we can't handle anything that's not a valid URL nor is named
  // properly as our resource.
  if (!gurl.IsWebValid()) {
    return false;
  }

  StringPiece name = gurl.LeafSansQuery();
  if (!Decode(name, namer_out)) {
    return false;
  }

  // URLs without any hash are rejected as well, as they do not produce
  // OutputResources with a computable URL. (We do accept 'wrong' hashes since
  // they could come up legitimately under some asynchrony scenarios)
  if (namer_out->hash().empty()) {
    return false;
  }

  GoogleString decoded_url;
  // If we are running in full proxy mode we need to ignore URLs where the leaf
  // is encoded but the URL as a whole isn't proxy encoded, since that can
  // happen when proxying from a server using mod_pagespeed.
  //
  // This is also important for XSS avoidance when running in proxy mode with
  // a relaxed lawyer, as it ensures that resources will only ever go under
  // the low-privilege proxy domain and not the trusted site domain.
  //
  // For input-only mode, we can't do this, however, as URLs we produce aren't
  // proxy encoded, and we need to be able to fetch (and therefore decode)
  // our own urls.
  //
  // TODO(morlovich): Send out PageSpeed = off header in features that use it
  // (measurement proxy?) to avoid the dual-pagespeed issue?
  //
  // If we are running in proxy mode and the URL is in the proxy domain, we
  // also need to ensure that the URL decodes correctly as otherwise we end
  // up with an invalid decoded base URL, which ultimately leads to inability
  // to rewrite the URL.
  UrlNamer::ProxyExtent proxy_mode = url_namer->ProxyMode();
  if (proxy_mode == UrlNamer::ProxyExtent::kFull ||
      (proxy_mode == UrlNamer::ProxyExtent::kInputOnly &&
       url_namer->IsProxyEncoded(gurl))) {
    if (!url_namer->IsProxyEncoded(gurl)) {
      message_handler()->Message(kInfo,
                                 "Decoding of resource name %s failed because "
                                 "it is not proxy encoded.",
                                 gurl.spec_c_str());
      return false;
    } else if (!url_namer->Decode(gurl, options_to_use, &decoded_url)) {
      message_handler()->Message(kInfo,
                                 "Decoding of resource name %s failed because "
                                 " the URL namer cannot decode it.",
                                 gurl.spec_c_str());
      return false;
    }
    GoogleUrl decoded_gurl(decoded_url);
    if (decoded_gurl.IsWebValid()) {
      *url_base = (decoded_gurl.AllExceptLeaf()).as_string();
    } else {
      return false;
    }
  } else {
    *url_base = (gurl.AllExceptLeaf()).as_string();
  }

  // Now let's reject as mal-formed if the id string is not
  // in the rewrite drivers. Also figure out the filter's preferred
  // resource kind.
  StringPiece id = namer_out->id();
  GoogleString id_str(id.data(), id.size());
  *kind_out = kRewrittenResource;
  StringFilterMap::const_iterator p = resource_filter_map_.find(id_str);
  if (p != resource_filter_map_.end()) {
    *filter_out = p->second;
    if ((*filter_out)->ComputeOnTheFly()) {
      *kind_out = kOnTheFlyResource;
    }
  } else if ((id == CssOutlineFilter::kFilterId) ||
             (id == JsOutlineFilter::kFilterId)) {
    // OutlineFilter is special because it's not a RewriteFilter -- it's
    // just an HtmlFilter, but it does encode rewritten resources that
    // must be served from the cache.
    //
    // TODO(jmarantz): figure out a better way to refactor this.
    // TODO(jmarantz): add a unit-test to show serving outline-filter resources.
    *kind_out = kOutlinedResource;
    *filter_out = nullptr;
  } else {
    message_handler()->Message(kInfo,
                               "Decoding of resource name %s failed because "
                               " there is no filter with id %s.",
                               gurl.spec_c_str(), id_str.c_str());
    return false;
  }

  // Check if filter-specific decoding works as well.
  // TODO(morlovich): This is doing some redundant work.
  if (*filter_out != nullptr) {
    ResourceContext resource_context;
    if (!(*filter_out)
             ->encoder()
             ->Decode(namer_out->name(), urls, &resource_context,
                      message_handler())) {
      message_handler()->Message(kInfo,
                                 "Decoding of resource name %s failed because "
                                 " filter %s cannot decode the URL.",
                                 gurl.spec_c_str(), (*filter_out)->Name());
      return false;
    }
  }

  // Check if the id string's filter is forbidden and reject the URL if so.
  if (options_to_use->Forbidden(id_str)) {
    message_handler()->Message(kInfo,
                               "Decoding of resource name %s failed because "
                               " filter_id %s is forbidden.",
                               gurl.spec_c_str(), id_str.c_str());
    return false;
  }

  return true;
}

bool RewriteDriver::DecodeOutputResourceName(
    const GoogleUrl& gurl, const RewriteOptions* options_to_use,
    const UrlNamer* url_namer, ResourceNamer* namer_out,
    OutputResourceKind* kind_out, RewriteFilter** filter_out) const {
  StringVector urls;
  GoogleString url_base;
  return DecodeOutputResourceNameHelper(gurl, options_to_use, url_namer,
                                        namer_out, kind_out, filter_out,
                                        &url_base, &urls);
}

bool RewriteDriver::DecodeUrl(const GoogleUrl& url,
                              StringVector* decoded_urls) const {
  return DecodeUrlGivenOptions(url, options(), server_context()->url_namer(),
                               decoded_urls);
}

bool RewriteDriver::DecodeUrlGivenOptions(const GoogleUrl& url,
                                          const RewriteOptions* options,
                                          const UrlNamer* url_namer,
                                          StringVector* decoded_urls) const {
  ResourceNamer namer;
  OutputResourceKind kind;
  RewriteFilter* filter = nullptr;
  GoogleString url_base;
  bool is_decoded = DecodeOutputResourceNameHelper(
      url, options, url_namer, &namer, &kind, &filter, &url_base, decoded_urls);
  if (is_decoded) {
    // A URL over the limits of the URLs this server writes is not decoded.
    if (!WithinGeneratedUrlLimits(namer, url_base, options)) {
      decoded_urls->clear();
      return false;
    }
    GoogleUrl gurl_base(url_base);
    for (auto& decoded_url : *decoded_urls) {
      GoogleUrl full_url(gurl_base, decoded_url);
      // The names we produce are always relative to url_base; reject any
      // other, as RewriteContext::PrepareFetch does.
      if (!full_url.IsWebValid() || full_url.Origin() != gurl_base.Origin()) {
        decoded_urls->clear();
        return false;
      }
      decoded_url = full_url.Spec().as_string();
    }
  }
  return is_decoded;
}

bool RewriteDriver::WithinGeneratedUrlLimits(
    const ResourceNamer& namer, StringPiece base_url,
    const RewriteOptions* options) const {
  const int64 leaf_size =
      namer.EventualSize(*server_context_->hasher(), SignatureLength());
  if (leaf_size > options->max_url_segment_size()) {
    return false;
  }
  // CreateOutputResourceWithPath measures the whole URL, before its signature
  // is added, against max_url_size(). Measuring the path alone keeps every
  // URL it wrote within the limit wherever it is served from.
  GoogleUrl base(base_url);
  StringPiece path = base.IsAnyValid() ? base.PathSansLeaf() : StringPiece();
  if (path.empty()) {
    path = base_url;
  }
  return static_cast<int64>(path.size()) + leaf_size - SignatureLength() <=
         options->max_url_size();
}

OutputResourcePtr RewriteDriver::DecodeOutputResource(
    const GoogleUrl& gurl, RewriteFilter** filter) const {
  bool invalid_signature = false;
  return DecodeOutputResource(gurl, filter, &invalid_signature);
}

OutputResourcePtr RewriteDriver::DecodeOutputResource(
    const GoogleUrl& gurl, RewriteFilter** filter,
    bool* invalid_signature) const {
  *invalid_signature = false;
  ResourceNamer namer;
  OutputResourceKind kind;
  if (!DecodeOutputResourceName(gurl, options(), server_context()->url_namer(),
                                &namer, &kind, filter)) {
    return OutputResourcePtr();
  }

  StringPiece base = gurl.AllExceptLeaf();
  OutputResourcePtr output_resource(
      new OutputResource(this, base, base, base, namer, kind));
  if (!output_resource.get()->CheckSignature()) {
    output_resource.clear();
    *invalid_signature = true;
  }
  return output_resource;
}

namespace {

class FilterFetch : public SharedAsyncFetch {
 public:
  FilterFetch(RewriteDriver* driver, AsyncFetch* async_fetch)
      : SharedAsyncFetch(async_fetch),
        driver_(driver),
        async_fetch_(async_fetch) {}
  ~FilterFetch() override {}

  // This fetch passes the response through as it is, so the sizes of the
  // output it is answered with hold for the fetch it wraps as well.
  void SetOwnOutputSizeRecord(
      const ResponseHeaders::SizeRecord& record) override {
    async_fetch_->SetOwnOutputSizeRecord(record);
  }

  // Answers a conditional request for output_resource. Always completes
  // async_fetch with a 304, with or without caching headers, and never
  // rebuilds the output. Filters that keep no metadata get a bare 304.
  static void StartNotModified(RewriteFilter* filter,
                               const OutputResourcePtr& output_resource,
                               AsyncFetch* async_fetch,
                               MessageHandler* handler) {
    RewriteDriver* driver = filter->driver();
    FilterFetch* filter_fetch = new FilterFetch(driver, async_fetch);
    filter_fetch->not_modified_ = true;
    RewriteContext* context = filter->MakeRewriteContext();
    if (context == nullptr ||
        !context->FetchNotModified(output_resource, filter_fetch, handler)) {
      ResponseHeaders* headers = async_fetch->response_headers();
      headers->Clear();
      headers->SetStatusAndReason(HttpStatus::kNotModified);
      filter_fetch->HeadersComplete();
      filter_fetch->Done(true);
    }
  }

  static bool Start(RewriteFilter* filter,
                    const OutputResourcePtr& output_resource,
                    AsyncFetch* async_fetch, MessageHandler* handler) {
    RewriteDriver* driver = filter->driver();
    FilterFetch* filter_fetch = new FilterFetch(driver, async_fetch);

    bool queued = false;
    RewriteContext* context = filter->MakeRewriteContext();
    DCHECK(context != nullptr);
    if (context != nullptr) {
      queued = context->Fetch(output_resource, filter_fetch, handler);
    }
    if (!queued) {
      RewriteStats* stats = driver->server_context()->rewrite_stats();
      stats->failed_filter_resource_fetches()->Add(1);
      async_fetch->Done(false);
      driver->FetchComplete();
      delete filter_fetch;
    }
    return queued;
  }

 protected:
  void HandleDone(bool success) override {
    RewriteStats* stats = driver_->server_context()->rewrite_stats();
    if (not_modified_) {
      // A revalidation serves no resource, so it counts as neither.
    } else if (success) {
      stats->succeeded_filter_resource_fetches()->Add(1);
    } else {
      stats->failed_filter_resource_fetches()->Add(1);
    }
    SharedAsyncFetch::HandleDone(success);
    driver_->FetchComplete();
    delete this;
  }

 private:
  RewriteDriver* driver_;
  AsyncFetch* async_fetch_;
  bool not_modified_ = false;
};

class CacheCallback : public OptionsAwareHTTPCacheCallback {
 public:
  CacheCallback(RewriteDriver* driver, RewriteFilter* filter,
                const OutputResourcePtr& output_resource,
                AsyncFetch* async_fetch, MessageHandler* handler)
      : OptionsAwareHTTPCacheCallback(driver->options(),
                                      async_fetch->request_context()),
        driver_(driver),
        filter_(filter),
        output_resource_(output_resource),
        async_fetch_(async_fetch),
        handler_(handler) {
    // Canonicalize the URL before looking it up.  Applies
    // rewrite-domain mappings, and reverses any sharding.  E.g.
    // if you have
    //     ModPagespeedMapRewriteDomain master alias
    //     ModPagespeedShardDomain master shard1,shard2
    // then this will convert:
    //    http://alias/foo    -->   http://master/foo
    //    http://shard1/foo   -->   http://master/foo
    //    http://shard2/foo   -->   http://master/foo
    //    http://master/foo   -->   http://master/foo
    canonical_url_ = output_resource_->HttpCacheKey();
  }

  ~CacheCallback() override {}

  void Find() {
    ServerContext* server_context = driver_->server_context();
    HTTPCache* http_cache = server_context->http_cache();
    http_cache->Find(canonical_url_, driver_->CacheFragment(), handler_, this);
  }

  bool IsCacheValid(const GoogleString& key,
                    const ResponseHeaders& headers) override {
    // If the user cares, don't try to send a rewritten .pagespeed. webp
    // resources to a browser that can't handle it.
    if (!driver_->options()->serve_rewritten_webp_urls_to_any_agent() &&
        (headers.DetermineContentType() == &kContentTypeWebp) &&
        !async_fetch_->request_context()->accepts_webp()) {
      return false;
    }
    // The same for AVIF. This is a distinct concern from the "Vary: Accept"
    // check in OptionsAwareHTTPCacheCallback::IsCacheValid below, and is NOT
    // covered by it: .pagespeed. output carries no Vary at all, so that clause
    // never fires here. The exposure this closes is that the HTTP cache key is
    // OutputResource::HttpCacheKey() -- the decoded, domain-mapped, unsharded
    // URL -- which does not encode the requester's capabilities. A committed
    // ".avif" entry minted by an AVIF-capable client is therefore a warm HIT
    // for a client that cannot decode AVIF, and reconstruction (where
    // ImageUrlEncoder's committed-URL reconcile lives) is short-circuited by
    // that hit. accepts_avif_via_accept_header() is used rather than a broad
    // twin because AVIF has only the one bit; it is the exact analogue of
    // accepts_webp() above, which is broad only because WebP has a
    // user-agent-derived grant to be broad about.
    if (!driver_->options()->serve_rewritten_avif_urls_to_any_agent() &&
        (headers.DetermineContentType() == &kContentTypeAvif) &&
        !async_fetch_->request_context()->accepts_avif_via_accept_header()) {
      return false;
    }
    return OptionsAwareHTTPCacheCallback::IsCacheValid(key, headers);
  }

  void Done(HTTPCache::FindResult find_result) override {
    // The cache may call us back on one of its own threads, but the fetch
    // we are feeding may only be safe to touch from the request thread
    // (e.g. Apache's unbuffered ApacheFetch, which streams straight to the
    // client).  When the driver has been switched to run its tasks on the
    // request thread (RewriteDriver::RunTasksOnRequestThread), deliver the
    // response there -- the same contract CacheUrlAsyncFetcher honors via
    // set_response_sequence for in-place fetches.  Otherwise deliver
    // inline, as before.
    Scheduler::Sequence* sequence = driver_->scheduler_sequence();
    if (sequence != nullptr) {
      sequence->Add(
          MakeFunction(this, &CacheCallback::DeliverDone, find_result));
    } else {
      DeliverDone(find_result);
    }
  }

  void DeliverDone(HTTPCache::FindResult find_result) {
    StringPiece content;
    ResponseHeaders* response_headers = async_fetch_->response_headers();
    if (find_result.status == HTTPCache::kFound) {
      RewriteStats* stats = driver_->server_context()->rewrite_stats();
      stats->cached_resource_fetches()->Add(1);

      // Bodies below this size keep the cheap copy: a dedicated aliased
      // ngx_buf_t + copy-out timer is not worth it for tiny resources.
      const size_t kZeroCopyServeMinBytes = size_t{16} * 1024;
      HTTPValue* value = http_value();
      // Zero-copy ALIASED serve (CycloneZeroCopyServe).  This is the
      // '.pagespeed.' rewritten-resource cache-hit serve: 'value' is the
      // single canonical optimized OutputResource, and async_fetch_ is a
      // pass-through ResourceFetch(SharedAsyncFetch) over the port base
      // fetch with NO RecordingFetch in the chain, so 'content' is served
      // verbatim; when it is a borrowed Cyclone mmap view we alias the
      // region into the port output buffer.  The mmap StringPiece is
      // extracted BEFORE output_resource_->Link collapses the mapped value
      // (Link -> HTTPValue::share() -> owned copy), and mapped_keepalive
      // pins the read handle (with its lease-renewal and wrap-detection
      // hooks) until the port send completes.  Recording/transforming
      // wrappers override WriteMapped to force the copying Write.
      HTTPCache* http_cache = driver_->server_context()->http_cache();
      MappedSharedString mapped_keepalive;
      const bool alias_serve =
          http_cache->cyclone_zero_copy_serve_enabled() && value->is_mapped() &&
          value->ExtractMappedContents(&content, &mapped_keepalive) &&
          content.size() >= kZeroCopyServeMinBytes;
      bool success = value->ExtractHeaders(response_headers, handler_);
      // The sizes stored with the entry, read here from the headers that
      // were just extracted: completing the headers below drops them.
      ResponseHeaders::SizeRecord size_record;
      const bool has_size_record =
          success && response_headers->GetSizeRecord(&size_record);
      if (has_size_record && driver_->is_nested()) {
        // The module's own fetch of this output, as the input of another
        // rewrite: that rewrite starts from these sizes.
        async_fetch_->SetOwnOutputSizeRecord(size_record);
      }
      if (success) {
        // output_resource_->Link routes to HTTPValue::share(), which
        // collapses a mapped (Cyclone zero-copy) value to owned storage --
        // the OutputResource outlives this serving scope.  For the aliased
        // serve 'content' was extracted before the collapse (it must alias
        // the mmap region) and stays valid via the HTTPValue's retained
        // keep-alive.  For the copying serve 'content' is extracted AFTER
        // the collapse, so it aliases the collapsed owned storage and the
        // WriteShared below hands the refcounted bytes to the port fetch
        // with no body copy.  ExtractContents cannot fail here: it checks a
        // strict subset of what ExtractHeaders just validated.
        output_resource_->Link(value, handler_);
        output_resource_->SetWritten(true);
        success = alias_serve || value->ExtractContents(&content);
      }
      if (success) {
        // This is a hash-committed .pagespeed. URL serve, so
        // upgrade to 'public, immutable' where publicly cacheable. Applied
        // to the wire response only -- the cached entry stays unstamped --
        // and only for external serving: a nested driver here means a
        // chained rewrite is fetching a .pagespeed. INPUT internally
        // (RewriteContext::FetchInputs), and stamping that would let
        // ApplyInputCacheControl read the synthetic 'public' as an
        // explicitly-public input and bake it into the outer stored entry.
        if (!driver_->is_nested()) {
          driver_->server_context()->ApplyRewrittenUrlCacheControl(
              response_headers);
        }
        async_fetch_->FixCacheControlForGoogleCache();
        // value->share() is owned heap storage by construction (share()
        // collapses any mapped view first); mapped bytes never ride the
        // WriteShared path -- their protection window is bounded, and they
        // go through WriteMapped with their keepalive instead.
        success = RewriteContext::CompleteWholeResponseHeaders(
                      canonical_url_, content, async_fetch_, handler_) &&
                  (alias_serve ? async_fetch_->WriteMapped(
                                     content, mapped_keepalive, handler_)
                               : async_fetch_->WriteShared(
                                     content, value->share(), handler_));
      }
      if (success) {
        ServedSavings::Response served;
        served.nested_driver = driver_->is_nested();
        served.request_headers = async_fetch_->request_headers();
        served.status_code = response_headers->status_code();
        if (has_size_record) {
          served.size_record = &size_record;
        } else if (ServedSavings::IsOptimizingFilter(
                       output_resource_->filter_prefix())) {
          // Not counted.  The cache holds no entry from before sizes were
          // stored, so this is an output written without knowing the size of
          // what it was made from, or a fault; say so once, so that a fault
          // does not go unseen.
          static std::atomic<bool> reported{false};
          if (!reported.load(std::memory_order_relaxed) &&
              !reported.exchange(true)) {
            handler_->Message(
                kInfo,
                "%s was served from the cache without the sizes it was "
                "stored with, and is not counted in the served-size "
                "statistics. Reported once.",
                canonical_url_.c_str());
          }
        }
        ServedSavings::Record(served, stats);
      }
      async_fetch_->Done(success);
      driver_->FetchComplete();
      delete this;
    } else {
      if (output_resource_->IsWritten()) {
        // OutputResources can also be loaded while not in cache if
        // FetchOutputResource() somehow got called on an already written
        // resource object (while the cache somehow decided not to store it).
        content = output_resource_->ExtractUncompressedContents();
        response_headers->CopyFrom(*output_resource_->UncompressedHeaders());
        ServerContext* server_context = driver_->server_context();
        HTTPCache* http_cache = server_context->http_cache();
        // The entry stored here carries the output's size record; the
        // headers go on to the client, so it comes off them again at once.
        ResponseHeaders::SizeRecord size_record;
        const bool has_size_record =
            output_resource_->GetSizeRecord(&size_record);
        if (has_size_record) {
          response_headers->SetSizeRecord(size_record);
        }
        http_cache->Put(canonical_url_, driver_->CacheFragment(),
                        RequestHeaders::Properties(),
                        (ResponseHeaders::GetVaryOption(
                            driver_->options()->respect_vary())),
                        response_headers, content, handler_);
        response_headers->ClearSizeRecord();
        // Stamp the wire response only, after the unstamped
        // headers went into the cache above; external serving only (see
        // the is_nested() rationale on the cache-hit branch above).
        if (!driver_->is_nested()) {
          server_context->ApplyRewrittenUrlCacheControl(response_headers);
        }
        async_fetch_->Done(RewriteContext::WriteWholeResponse(
            canonical_url_, content, async_fetch_, handler_, driver_,
            has_size_record ? &size_record : nullptr));
        driver_->FetchComplete();
      } else {
        // Use the filter to reconstruct.
        if (filter_ != nullptr) {
          FilterFetch::Start(filter_, output_resource_, async_fetch_, handler_);
        } else {
          response_headers->SetStatusAndReason(HttpStatus::kNotFound);
          async_fetch_->Done(false);
          driver_->FetchComplete();
        }
      }
      delete this;
    }
  }

 private:
  RewriteDriver* driver_;
  RewriteFilter* filter_;
  OutputResourcePtr output_resource_;
  AsyncFetch* async_fetch_;
  MessageHandler* handler_;
  GoogleString canonical_url_;
};

}  // namespace

bool RewriteDriver::FetchResource(const StringPiece& url,
                                  AsyncFetch* async_fetch) {
  DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
  DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchBackground));
  DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefParsing));
  bool handled = false;

  fetch_url_ = url.as_string();

  // Set the request headers if they haven't been yet.
  if (request_headers_ == nullptr &&
      async_fetch->request_headers() != nullptr) {
    SetRequestHeaders(*async_fetch->request_headers());
  }

  // Note that this does permission checking and parsing of the url, but doesn't
  // actually fetch any data until we specifically ask it to.
  RewriteFilter* filter = nullptr;
  GoogleUrl gurl(url);
  bool invalid_signature = false;
  OutputResourcePtr output_resource(
      DecodeOutputResource(gurl, &filter, &invalid_signature));

  if (output_resource.get() != nullptr) {
    handled = true;
    if (filter != nullptr) {
      // TODO(marq): This is a gross generalization. Remove this and properly
      // log the application of each rewrite filter.
      filter->LogFilterModifiedContent();
    }
    FetchOutputResource(output_resource, filter, async_fetch);
  } else if (invalid_signature) {
    // A .pagespeed. URL whose signature does not verify is refused here
    // with 403 Forbidden and is not passed on to any other handling.
    handled = true;
    ref_counts_.AddRef(kRefFetchUserFacing);
    ResponseHeaders* response_headers = async_fetch->response_headers();
    response_headers->Clear();
    response_headers->SetStatusAndReason(HttpStatus::kForbidden);
    response_headers->Add(HttpAttributes::kContentType,
                          kContentTypeText.mime_type());
    response_headers->Add(HttpAttributes::kCacheControl,
                          HttpAttributes::kNoCacheMaxAge0);
    response_headers->ComputeCaching();
    async_fetch->Write("Forbidden", message_handler());
    async_fetch->Done(true);
    FetchComplete();
  } else if (options()->in_place_rewriting_enabled()) {
    // This is an ajax resource.
    handled = true;
    // TODO(sligocki): Get rid of this fallback and make all callers call
    // FetchInPlaceResource when that is what they want.
    FetchInPlaceResource(gurl, true /* proxy_mode */, async_fetch);
  }

  // Note: "this" may have been deleted by this point. It is not safe to
  // reference data members.

  return handled;
}

namespace {

// Says on a file that is sent that its bytes depend on the Origin header.
class VaryOnOriginFetch : public SharedAsyncFetch {
 public:
  explicit VaryOnOriginFetch(AsyncFetch* base_fetch)
      : SharedAsyncFetch(base_fetch) {}

 protected:
  void HandleHeadersComplete() override {
    ResponseHeaders* headers = response_headers();
    if ((headers->status_code() == HttpStatus::kOK ||
         headers->status_code() == HttpStatus::kNotModified) &&
        !headers->HasValueCaseInsensitive(HttpAttributes::kVary, "*") &&
        !headers->HasValueCaseInsensitive(HttpAttributes::kVary,
                                          HttpAttributes::kOrigin)) {
      headers->Add(HttpAttributes::kVary, HttpAttributes::kOrigin);
    }
    SharedAsyncFetch::HandleHeadersComplete();
  }
  void HandleDone(bool success) override {
    SharedAsyncFetch::HandleDone(success);
    delete this;
  }
};

}  // namespace

void RewriteDriver::FetchInPlaceResource(const GoogleUrl& gurl, bool proxy_mode,
                                         AsyncFetch* async_fetch) {
  CHECK(gurl.IsWebValid()) << "Invalid URL " << gurl.spec_c_str();
  CHECK(request_headers_.get() != nullptr);
  gurl.Spec().CopyToString(&fetch_url_);
  StringPiece base = gurl.AllExceptLeaf();
  ResourceNamer namer;
  OutputResourcePtr output_resource(
      new OutputResource(this, base, base, base, namer, kRewrittenResource));
  SetBaseUrlForFetch(gurl.Spec());
  // Set the request headers if they haven't been yet.
  if (request_headers_ == nullptr &&
      async_fetch->request_headers() != nullptr) {
    SetRequestHeaders(*async_fetch->request_headers());
  }

  ref_counts_.AddRef(kRefFetchUserFacing);
  if (!proxy_mode && UrlNamesCompressedFile(gurl.PathAndLeaf())) {
    // The server states the coding of such a file by its name, whoever sends
    // the body, so what the cache holds must not take the file's place.
    async_fetch->response_headers()->set_status_code(
        CacheUrlAsyncFetcher::kNotInCacheStatus);
    async_fetch->Done(false);
    FetchComplete();
    return;
  }
  InPlaceRewriteContext* context = new InPlaceRewriteContext(this, gurl.Spec());
  context->set_proxy_mode(proxy_mode);
  bool vary_on_origin;
  context->set_original_only(server_context_->MustServeOriginal(
      gurl, request_headers_->LookupJoined(HttpAttributes::kOrigin),
      request_headers_->LookupJoined(HttpAttributes::kSecFetchSite),
      &vary_on_origin));
  if (vary_on_origin) {
    async_fetch = new VaryOnOriginFetch(async_fetch);
  }

  ScopedStatsLoggerUpdate stats_update(server_context_->statistics());

  if (!context->Fetch(output_resource, async_fetch, message_handler())) {
    // RewriteContext::Fetch can fail if the input URLs are undecodeable
    // or unfetchable. There is no decoding in this case, but unfetchability
    // is possible if we're given an https URL but have a fetcher that
    // can't do it. In that case, the only thing we can do is fail
    // and cleanup.
    async_fetch->Done(false);
    FetchComplete();
  }

  // Note: "this" may have been deleted by this point. It is not safe to
  // reference data members.
}

bool RewriteDriver::FetchOutputResource(
    const OutputResourcePtr& output_resource, RewriteFilter* filter,
    AsyncFetch* async_fetch) {
  // None of our resources ever change -- the hash of the content is embedded
  // in the filename.  This is why we serve them with very long cache
  // lifetimes.  However, when the user presses Reload, the browser may
  // attempt to validate that the cached copy is still fresh by sending a GET
  // with an If-Modified-Since header.  If this header is present, we should
  // return a 304 Not Modified, since any representation of the resource
  // that's in the browser's cache must be correct.
  //
  // Where a rewrite context can say so from metadata alone, the 304 also
  // carries the Cache-Control the full response would have; see
  // RewriteContext::FetchNotModified. An internal fetch by a nested driver
  // never stamps, so it keeps the bare 304.
  bool queued = false;
  ConstStringStarVector values;
  ScopedStatsLoggerUpdate stats_update(server_context_->statistics());
  if (async_fetch->request_headers()->Lookup(HttpAttributes::kIfModifiedSince,
                                             &values)) {
    if (filter != nullptr && !is_nested()) {
      SetBaseUrlForFetch(output_resource->url());
      ref_counts_.AddRef(kRefFetchUserFacing);
      FilterFetch::StartNotModified(filter, output_resource, async_fetch,
                                    message_handler());
      queued = true;
    } else {
      async_fetch->response_headers()->SetStatusAndReason(
          HttpStatus::kNotModified);
      async_fetch->HeadersComplete();
      async_fetch->Done(true);
      queued = false;
    }
  } else {
    SetBaseUrlForFetch(output_resource->url());
    ref_counts_.AddRef(kRefFetchUserFacing);
    if (output_resource->kind() == kOnTheFlyResource) {
      // Don't bother to look up the resource in the cache: ask the filter.
      if (filter != nullptr) {
        queued = FilterFetch::Start(filter, output_resource, async_fetch,
                                    message_handler());
      }
    } else {
      CacheCallback* cache_callback = new CacheCallback(
          this, filter, output_resource, async_fetch, message_handler());
      cache_callback->Find();
      queued = true;
    }
  }

  return queued;
}

void RewriteDriver::FetchComplete() { DropReference(kRefFetchUserFacing); }

void RewriteDriver::DetachFetch() {
  ScopedMutex lock(rewrite_mutex());
  CHECK_EQ(1, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
  CHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchBackground));
  ref_counts_.AddRefMutexHeld(kRefFetchBackground);
}

void RewriteDriver::DetachedFetchComplete() {
  DropReference(kRefFetchBackground);
}

bool RewriteDriver::MayRewriteUrl(
    const GoogleUrl& domain_url, const GoogleUrl& input_url,
    InlineAuthorizationPolicy inline_authorization_policy,
    IntendedFor intended_for, bool* is_authorized_domain) const {
  *is_authorized_domain = false;
  if (domain_url.IsWebValid()) {
    if (options()->IsAllowed(input_url.Spec()) ||
        (intended_for == kIntendedForInlining &&
         options()->IsAllowedWhenInlining(input_url.Spec()))) {
      *is_authorized_domain =
          options()->domain_lawyer()->IsDomainAuthorized(domain_url, input_url);
      if (!*is_authorized_domain &&
          inline_authorization_policy == kInlineUnauthorizedResources) {
        // We decide that this URL can be rewritten (true) but
        // is_authorized_domain will be retained as false to allow creation of
        // the Resource object in the correct cache key space.
        return true;
      }
    }
  }
  return *is_authorized_domain;
}

bool RewriteDriver::MatchesBaseUrl(const GoogleUrl& input_url) const {
  const GoogleUrl& decoded_base = decoded_base_url();
  return (decoded_base.IsWebValid() && options()->IsAllowed(input_url.Spec()) &&
          decoded_base.Origin() == input_url.Origin());
}

ResourcePtr RewriteDriver::CreateInputResource(const GoogleUrl& input_url,
                                               InputRole role,
                                               bool* is_authorized) {
  return CreateInputResource(input_url, kInlineOnlyAuthorizedResources,
                             kIntendedForGeneral, role, is_authorized);
}

ResourcePtr RewriteDriver::CreateInputResource(
    const GoogleUrl& input_url,
    InlineAuthorizationPolicy inline_authorization_policy,
    IntendedFor intended_for, InputRole role, bool* is_authorized) {
  *is_authorized = true;  // Must be false iff we fail b/c of authorization.
  ResourcePtr resource;
  bool may_rewrite = false;
  const GoogleUrl& decoded_base = decoded_base_url();
  if (input_url.SchemeIs("data")) {
    // Skip and silently ignore; don't log a failure.
    // For the moment we assume data: urls are small enough to not be worth
    // optimizing.  We have optimized them in the past, but that code is likely
    // to have bit-rotted since it was disabled.
    return resource;
  } else if (decoded_base.IsAnyValid()) {
    if (!IsLoadPermittedByCsp(input_url, role)) {
      *is_authorized = false;
      server_context_->rewrite_stats()->csp_blocked_rewrites()->Add(1);
      message_handler()->Message(kInfo, "CSP prevents use of '%s'",
                                 input_url.spec_c_str());
      return resource;
    }

    may_rewrite =
        MayRewriteUrl(decoded_base, input_url, inline_authorization_policy,
                      intended_for, is_authorized);
    // In the case where we are proxying and we have resources that have been
    // rewritten multiple times, input_url will still have the encoded domain,
    // and we can rewrite that, so test again but against the encoded base url.
    if (!may_rewrite) {
      UrlNamer* namer = server_context()->url_namer();
      GoogleString decoded_input;
      if (namer->Decode(input_url, options(), &decoded_input)) {
        GoogleUrl decoded_url(decoded_input);
        may_rewrite = MayRewriteUrl(decoded_base, decoded_url,
                                    inline_authorization_policy, intended_for,
                                    is_authorized);
      }
    }
  } else {
    // Shouldn't happen?
    message_handler()->Message(kFatal, "invalid decoded base url for '%s'",
                               input_url.spec_c_str());
    LOG(DFATAL);
  }
  RewriteStats* stats = server_context_->rewrite_stats();
  if (may_rewrite) {
    // *is_authorized may be true or false (if inlining an unauth'd URL).
    resource = CreateInputResourceUnchecked(input_url, *is_authorized);
    stats->resource_url_domain_acceptances()->Add(1);
  } else {
    DCHECK(!*is_authorized);
    message_handler()->Message(kInfo, "No permission to rewrite '%s'",
                               input_url.spec_c_str());
    stats->resource_url_domain_rejections()->Add(1);
  }
  return resource;
}

ResourcePtr RewriteDriver::CreateInputResourceAbsoluteUncheckedForTestsOnly(
    const StringPiece& absolute_url) {
  GoogleUrl url(absolute_url);
  if (!url.IsWebOrDataValid()) {
    // Note: Bad user-content can leave us here.  But it's really hard
    // to concatenate a valid protocol and domain onto an arbitrary string
    // and end up with an invalid GURL.
    message_handler()->Message(kInfo, "Invalid resource url '%s'",
                               url.spec_c_str());
    return ResourcePtr();
  }
  return CreateInputResourceUnchecked(url, true);
}

ResourcePtr RewriteDriver::CreateInputResourceUnchecked(
    const GoogleUrl& url, bool is_authorized_domain) {
  StringPiece url_string = url.Spec();
  ResourcePtr resource;

  if (IsResourceUrlClaimed(url)) {
    return resource;
  }

  if (url.SchemeIs("data")) {
    resource = DataUrlInputResource::Make(url_string, this);
    if (resource.get() == nullptr) {
      // Note: Bad user-content can leave us here.
      message_handler()->Message(kWarning, "Badly formatted data url '%s'",
                                 url.spec_c_str());
    }
  } else if (url.SchemeIs("http") || url.SchemeIs("https")) {
    // Note: type may be NULL if url has an unexpected or malformed extension.
    const ContentType* type = NameExtensionToContentType(url.LeafSansQuery());
    GoogleString filename;
    // A URL under a MapProxyDomain path lives on the proxied origin, not on
    // local disk, so a LoadFromFile prefix covering the proxy path itself must
    // not apply. A LoadFromFile rule written for the proxied origin does apply,
    // matching what happens when the origin URL is the input during HTML
    // rewriting.
    GoogleString mapped_url;
    GoogleString host_header;
    bool is_proxy = false;
    options()->domain_lawyer()->MapOriginUrl(url, &mapped_url, &host_header,
                                             &is_proxy);
    bool load_from_file = false;
    if (is_proxy) {
      GoogleUrl mapped_origin_gurl(mapped_url);
      load_from_file = mapped_origin_gurl.IsWebValid() &&
                       options()->file_load_policy()->ShouldLoadFromFile(
                           mapped_origin_gurl, &filename);
    } else {
      load_from_file =
          options()->file_load_policy()->ShouldLoadFromFile(url, &filename);
    }
    if (load_from_file) {
      resource.reset(new FileInputResource(this, type, url_string, filename));
    } else {
      // If the scheme is https and the fetcher doesn't support https, check
      // the mapped URL to see if that will be http, in which case the
      // fetcher will be able to handle it.
      GoogleUrl mapped_gurl(mapped_url);
      if (mapped_gurl.SchemeIs("http") ||
          (mapped_gurl.SchemeIs("https") &&
           url_async_fetcher_->SupportsHttps())) {
        resource.reset(
            new UrlInputResource(this, type, url_string, is_authorized_domain));
      } else {
        message_handler()->Message(
            kInfo, "Cannot fetch url '%s': as %s is not supported",
            url.spec_c_str(), mapped_gurl.Scheme().as_string().c_str());
      }
    }
  } else {
    // Note: Valid user-content can leave us here.
    // Specifically, any URLs with scheme other than data: or http: or https:.
    // TODO(sligocki): Is this true? Or will such URLs not make it this far?
    message_handler()->Message(kWarning, "Unsupported scheme '%s' for url '%s'",
                               url.Scheme().as_string().c_str(),
                               url.spec_c_str());
  }
  return resource;
}

bool RewriteDriver::IsResourceUrlClaimed(const GoogleUrl& url) const {
  for (auto resource_claimant : resource_claimants_) {
    bool claims = false;
    resource_claimant->Run(url, &claims);
    if (claims) {
      return true;
    }
  }
  return false;
}

bool RewriteDriver::HeadersMayBePrivate(const ResponseHeaders& headers,
                                        const RequestHeaders* request_headers) {
  if (headers.status_code() >= 400 || headers.Has(HttpAttributes::kSetCookie)) {
    return true;
  }
  ConstStringStarVector values;
  headers.Lookup(HttpAttributes::kCacheControl, &values);
  for (const GoogleString* value : values) {
    // "private" can also have a list of fields.
    if (StringCaseStartsWith(*value, "private") ||
        StringCaseStartsWith(*value, "no-store")) {
      return true;
    }
  }
  // The page depends on what these request headers say about the visitor. For a
  // visitor without them it is the page that everyone without them gets.
  values.clear();
  headers.Lookup(HttpAttributes::kVary, &values);
  for (const GoogleString* value : values) {
    if (*value == "*") {
      return true;
    }
    if ((StringCaseEqual(*value, HttpAttributes::kCookie) ||
         StringCaseEqual(*value, HttpAttributes::kAuthorization)) &&
        request_headers != nullptr && request_headers->Has(*value)) {
      return true;
    }
  }
  return false;
}

bool RewriteDriver::StartParseId(const StringPiece& url, const StringPiece& id,
                                 const ContentType& content_type) {
  if (response_headers_ != nullptr) {
    status_code_ = response_headers_->status_code();
    page_may_be_private_ |=
        HeadersMayBePrivate(*response_headers_, request_headers_.get());
  }
  page_may_be_private_ |= request_headers_ != nullptr &&
                          request_headers_->Has(HttpAttributes::kAuthorization);
  start_time_ms_ = server_context_->timer()->NowMonotonicMs();
  set_log_rewrite_timing(options()->log_rewrite_timing());

  if (debug_filter_ != nullptr) {
    debug_filter_->InitParse();
  }

  bool ret = HtmlParse::StartParseId(url, id, content_type);
  if (ret) {
    ScopedMutex lock(rewrite_mutex());
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefParsing));
    ref_counts_.AddRefMutexHeld(kRefParsing);
  }

  if (ret) {
    DCHECK(filters_added_);
    set_buffer_events(true);  // Release buffer when AMPness is discovered.
    base_was_set_ = false;
    inlined_image_bytes_ = 0;
    page_work_budget_.Reset();
    debug_output_bytes_ = 0;
    debug_output_truncated_ = false;
    debug_truncation_noted_ = false;
    if (is_url_valid()) {
      SetBaseUrl(google_url());
    }
  }

  can_rewrite_resources_ = server_context_->metadata_cache()->IsHealthy();
  return ret;
}

void RewriteDriver::ParseTextInternal(const char* content, int size) {
  num_bytes_in_ += size;
  if (ShouldSkipParsing()) {
    StringPiece sp(content, size);
    writer()->Write(sp, message_handler());
  } else if (debug_filter_ != nullptr) {
    debug_filter_->StartParse();
    HtmlParse::ParseTextInternal(content, size);
    debug_filter_->EndParse();
  } else {
    HtmlParse::ParseTextInternal(content, size);
  }
}

void RewriteDriver::SetBaseUrl(const GoogleUrl& url) {
  // Copy-on-write: rewrite threads may be reading the current version, so a
  // published version is never changed or freed before ClearBaseUrls().
  auto new_version = std::make_unique<BaseUrls>();
  new_version->base_url.Reset(url);
  UrlNamer* namer = server_context()->url_namer();
  GoogleString decoded_base;
  if (namer->Decode(url, options(), &decoded_base)) {
    new_version->decoded_base_url.Reset(decoded_base);
  } else {
    new_version->decoded_base_url.Reset(url);
  }
  DCHECK(new_version->decoded_base_url.IsAnyValid());
  base_urls_versions_.push_back(std::move(new_version));
  base_urls_snapshot_.store(base_urls_versions_.back().get(),
                            std::memory_order_release);
}

void RewriteDriver::ClearBaseUrls() {
  base_urls_versions_.clear();
  base_urls_versions_.push_back(std::make_unique<BaseUrls>());
  base_urls_snapshot_.store(base_urls_versions_.back().get(),
                            std::memory_order_release);
}

bool RewriteDriver::ShouldSkipParsing() {
  if (should_skip_parsing_ == kNotSet) {
    bool should_skip = false;
    PropertyPage* page = property_page();
    if (page != nullptr) {
      PropertyCache* pcache = server_context_->page_property_cache();
      const PropertyCache::Cohort* dom_cohort = pcache->GetCohort(kDomCohort);
      if (dom_cohort != nullptr) {
        PropertyValue* property_value =
            property_page()->GetProperty(dom_cohort, kParseSizeLimitExceeded);
        should_skip = property_value->has_value() &&
                      StringCaseEqual(property_value->value(), "1");
      }
    }
    should_skip_parsing_ = should_skip ? kTrue : kFalse;
  }
  return (should_skip_parsing_ == kTrue);
}

bool RewriteDriver::PrepareShouldSignal() {
  // Basically, we just save IsDone() from before state changes.
  return IsDone(waiting_, waiting_deadline_reached_);
}

void RewriteDriver::SignalIfRequired(bool result_of_prepare_should_signal) {
  // If we were already done before, or no one is waiting, no need to signal
  if (result_of_prepare_should_signal || waiting_ == kNoWait) {
    return;
  }

  if (IsDone(waiting_, waiting_deadline_reached_)) {
    // If someone is waiting, refcount shouldn't be 0!
    DCHECK(!release_driver_);
    scheduler_->Signal();
  }
}

void RewriteDriver::RewriteComplete(RewriteContext* rewrite_context,
                                    RenderOp render_op) {
  {
    ScopedMutex lock(rewrite_mutex());
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
    bool signal_cookie = PrepareShouldSignal();
    bool attached = false;

    // Rewrite transitions either pending -> deleting or detached -> deleting
    ref_counts_.AddRefMutexHeld(kRefDeletingRewrites);
    RewriteContextSet::iterator p = initiated_rewrites_.find(rewrite_context);
    if (p != initiated_rewrites_.end()) {
      if (rewrite_context->is_metadata_cache_miss()) {
        // If the rewrite completed within the deadline and it actually involved
        // and fetch rewrite (not a metadata hit or successful revalidate) then
        // bump up the corresponding counter in log record.
        ScopedMutex lock(log_record()->mutex());
        MetadataCacheInfo* metadata_log_info =
            log_record()->logging_info()->mutable_metadata_cache_info();
        metadata_log_info->set_num_successful_rewrites_on_miss(
            metadata_log_info->num_successful_rewrites_on_miss() + 1);
      }
      initiated_rewrites_.erase(p);
      attached = true;

      ref_counts_.ReleaseRefMutexHeld(kRefPendingRewrites);
      if (!rewrite_context->slow()) {
        --possibly_quick_rewrites_;
      }
    } else {
      int erased = detached_rewrites_.erase(rewrite_context);
      CHECK_EQ(1, erased) << " rewrite_context " << rewrite_context
                          << " not in either detached_rewrites or "
                          << "initiated_rewrites_";
      ref_counts_.ReleaseRefMutexHeld(kRefDetachedRewrites);
    }
    // release_driver_ should be false since we moved a count between
    // categories, and didn't change the total.
    DCHECK(!release_driver_) << ref_counts_.DebugStringMutexHeld();
    if (!attached) {
      render_op = RenderOp::kDontRender;
    }
    rewrite_context->Propagate(render_op);
    SignalIfRequired(signal_cookie);
  }
}

void RewriteDriver::ReportSlowRewrites(int num) {
  ScopedMutex lock(rewrite_mutex());
  bool signal_cookie = PrepareShouldSignal();
  possibly_quick_rewrites_ -= num;
  CHECK_LE(0, possibly_quick_rewrites_) << base_url().Spec();
  SignalIfRequired(signal_cookie);
}

void RewriteDriver::DeleteRewriteContext(RewriteContext* rewrite_context) {
  delete rewrite_context;
  DropReference(kRefDeletingRewrites);
}

void RewriteDriver::PossiblyPurgeCachedResponseAndReleaseDriver() {
  DCHECK(!externally_managed_);
  // We might temporarily (due to purging) revive the object here, so
  // better clear the "we were told it's dead!" bit. release_driver_ is
  // guarded by rewrite_mutex(), which LastRefRemoved() holds when it sets it,
  // and which the caller (DropReference) has already dropped. Take it just
  // for the write; the purge and the release below must run without it,
  // since they can call back into this driver and into the server context.
  {
    ScopedMutex lock(rewrite_mutex());
    release_driver_ = false;
  }
  if (downstream_cache_purger_.MaybeIssuePurge(google_url())) {
    return;
  }
  server_context_->ReleaseRewriteDriver(this);
}

RewriteContext* RewriteDriver::RegisterForPartitionKey(
    const GoogleString& partition_key, RewriteContext* candidate) {
  std::pair<PrimaryRewriteContextMap::iterator, bool> insert_result =
      primary_rewrite_context_map_.insert(
          std::make_pair(partition_key, candidate));
  if (insert_result.second) {
    // Our value is new, so just return NULL.
    return nullptr;
  } else {
    // Insert failed, return the old value.
    return insert_result.first->second;
  }
}

void RewriteDriver::DeregisterForPartitionKey(const GoogleString& partition_key,
                                              RewriteContext* rewrite_context) {
  // If the context being deleted is the primary for some cache key,
  // deregister it.
  PrimaryRewriteContextMap::iterator i =
      primary_rewrite_context_map_.find(partition_key);
  if ((i != primary_rewrite_context_map_.end()) &&
      (i->second == rewrite_context)) {
    primary_rewrite_context_map_.erase(i);
  }
}

void RewriteDriver::WriteDomCohortIntoPropertyCache() {
  // Only update the property cache if there is a filter or option enabled that
  // actually makes use of it.
  if (!(write_property_cache_dom_cohort_ ||
        options()->max_html_parse_bytes() > 0)) {
    return;
  }

  PropertyPage* page = property_page();
  // Dont update property cache value if we are flushing early.
  // TODO(jud): Is this the best place to check for shutting down? It might
  // make more sense for this check to be done at the property cache or
  // lower level.
  if (server_context_->shutting_down() || page == nullptr ||
      !owns_property_page_) {
    return;
  }
  // Update the timestamp of the last request in both actual property page
  // and property page with fallback values.
  UpdatePropertyValueInDomCohort(
      fallback_property_page(), kLastRequestTimestamp,
      Integer64ToString(server_context()->timer()->NowMs()));
  // Update the status code of the last request.
  if (status_code_ != HttpStatus::kUnknownStatusCode) {
    UpdatePropertyValueInDomCohort(fallback_property_page(),
                                   kStatusCodePropertyName,
                                   IntegerToString(status_code_));
  }
  if (options()->max_html_parse_bytes() > 0) {
    // Update whether the page exceeded the html parse size limit.
    UpdatePropertyValueInDomCohort(
        page, kParseSizeLimitExceeded,
        num_bytes_in_ > options()->max_html_parse_bytes() ? "1" : "0");
  }
  if (flush_early_info_.get() != nullptr) {
    GoogleString value;
    if (flush_early_info_->SerializeToString(&value)) {
      UpdatePropertyValueInDomCohort(fallback_property_page(),
                                     kSubresourcesPropertyName, value);
    }
  }
  // Write dom cohort for both actual property page and property page with
  // fallback values.
  fallback_property_page()->WriteCohort(server_context()->dom_cohort());
}

void RewriteDriver::UpdatePropertyValueInDomCohort(AbstractPropertyPage* page,
                                                   StringPiece property_name,
                                                   StringPiece property_value) {
  if (page == nullptr || !owns_property_page_) {
    return;
  }
  page->UpdateValue(server_context()->dom_cohort(), property_name,
                    property_value);
}

void RewriteDriver::Cleanup() {
  {
    // TODO(morlovich): Clean this up, it's a rather inappropriate place to
    // do this.
    ScopedMutex lock(log_record()->mutex());
    if (!log_record()->logging_info()->has_experiment_id()) {
      log_record()->logging_info()->set_experiment_id(
          options()->experiment_id());
    }
  }
  DropReference(kRefUser);
}

void RewriteDriver::AddUserReference() { ref_counts_.AddRef(kRefUser); }

namespace {

void AppendBool(GoogleString* out, const char* name, bool val) {
  StrAppend(out, name, ": ", val ? "true\n" : "false\n");
}

}  // namespace

GoogleString RewriteDriver::ToStringLockHeld(
    bool show_detached_contexts) const {
  GoogleString out;
  StrAppend(&out, "URL: ", google_url().Spec(), "\n");
  StrAppend(&out, "decoded_base: ", decoded_base_url().Spec(), "\n");
  AppendBool(&out, "base_was_set", base_was_set_);
  StrAppend(&out, "containing_charset: ", containing_charset_, "\n");
  AppendBool(&out, "filters_added", filters_added_);
  AppendBool(&out, "externally_managed", externally_managed_);
  switch (waiting_) {
    case kNoWait:
      StrAppend(&out, "waiting: kNoWait\n");
      break;
    case kWaitForCompletion:
      StrAppend(&out, "waiting: kWaitForCompletion\n");
      break;
    case kWaitForCachedRender:
      StrAppend(&out, "waiting: kWaitForCachedRender\n");
      break;
    case kWaitForShutDown:
      StrAppend(&out, "waiting: kWaitForShutDown\n");
      break;
    default:
      StrAppend(&out, "waiting: ", IntegerToString(waiting_));
      break;
  }
  AppendBool(&out, "waiting_deadline_reached", waiting_deadline_reached_);
  StrAppend(&out, "detached_rewrites_.size(): ",
            IntegerToString(detached_rewrites_.size()), "\n");

  if (show_detached_contexts) {
    for (auto detached_rewrite : detached_rewrites_) {
      StrAppend(&out, "  Detached Rewrite:\n",
                detached_rewrite->ToStringWithPrefix("  "));
    }
  }
  AppendBool(&out, "RewritesComplete()", RewritesComplete());
  AppendBool(&out, "fully_rewrite_on_flush", fully_rewrite_on_flush_);
  AppendBool(&out, "fast_blocking_rewrite", fast_blocking_rewrite_);
  AppendBool(&out, "flush_requested", flush_requested_);
  AppendBool(&out, "flush_occurred", flush_occurred_);
  AppendBool(&out, "is_lazyload_script_flushed", is_lazyload_script_flushed_);
  AppendBool(&out, "release_driver", release_driver_);
  AppendBool(&out, "write_property_cache_dom_cohort",
             write_property_cache_dom_cohort_);
  AppendBool(&out, "owns_property_page", owns_property_page_);
  AppendBool(&out, "xhtml_mimetype_computed", xhtml_mimetype_computed_);
  AppendBool(&out, "can_rewrite_resources", can_rewrite_resources_);
  AppendBool(&out, "is_nested", is_nested());
  StrAppend(&out, "ref counts:\n", ref_counts_.DebugStringMutexHeld());
  return out;
}

GoogleString RewriteDriver::ToString(bool show_detached_contexts) const {
  ScopedMutex lock(rewrite_mutex());
  return ToStringLockHeld(show_detached_contexts);
}

void RewriteDriver::PrintState(bool show_detached_contexts) {
  fputs(ToString(show_detached_contexts).c_str(), stderr);
  fputc('\n', stderr);
}

void RewriteDriver::PrintStateToErrorLog(bool show_detached_contexts) {
  message_handler()->MessageS(kError, ToString(show_detached_contexts));
}

void RewriteDriver::LogStats() {
  if (dom_stats_filter_ != nullptr && log_record() != nullptr) {
    log_record()->SetImageStats(dom_stats_filter_->num_img_tags(),
                                dom_stats_filter_->num_inlined_img_tags(),
                                dom_stats_filter_->num_critical_images_used());
    log_record()->SetResourceCounts(dom_stats_filter_->num_external_css(),
                                    dom_stats_filter_->num_scripts());
  }
  request_properties_->LogDeviceInfo(
      log_record(), options()->enable_aggressive_rewriters_for_mobile());
  bool is_xhr =
      request_headers() != nullptr && request_headers()->IsXmlHttpRequest();
  log_record()->LogIsXhr(is_xhr);
}

void RewriteDriver::FinishParse() {
  SchedulerBlockingFunction wait(scheduler_);
  FinishParseAsync(&wait);
  wait.Block();
}

void RewriteDriver::FinishParseAsync(Function* callback) {
  HtmlParse::BeginFinishParse();
  FlushAsync(
      MakeFunction(this, &RewriteDriver::QueueFinishParseAfterFlush, callback));
}

void RewriteDriver::QueueFinishParseAfterFlush(Function* user_callback) {
  Function* finish_parse =
      MakeFunction(this, &RewriteDriver::FinishParseAfterFlush, user_callback);
  html_worker_->Add(finish_parse);
}

void RewriteDriver::FinishParseAfterFlush(Function* user_callback) {
  DCHECK_EQ(0U, GetEventQueueSize());
  HtmlParse::EndFinishParse();
  LogStats();
  WriteDomCohortIntoPropertyCache();
  dependency_tracker_->FinishedParsing();

  // Update stats.
  RewriteStats* stats = server_context_->rewrite_stats();
  stats->rewrite_latency_histogram()->Add(std::max<int64>(
      0, server_context_->timer()->NowMonotonicMs() - start_time_ms_));
  stats->total_rewrite_count()->IncBy(1);

  // Update statistics log.
  server_context_->statistics()->UpdateConsoleLogIfRequired();

  DropReference(kRefParsing);
  Cleanup();
  if (user_callback != nullptr) {
    user_callback->CallRun();
  }
}

void RewriteDriver::InfoAt(const RewriteContext* context, const char* msg,
                           ...) {
  va_list args;
  va_start(args, msg);

  if ((context == nullptr) || (context->num_slots() == 0)) {
    InfoHereV(msg, args);
  } else {
    GoogleString new_msg;
    for (int c = 0; c < context->num_slots(); ++c) {
      StrAppend(&new_msg, context->slot(c)->LocationString(),
                ((c == context->num_slots() - 1) ? ": " : " "));
    }
    StringAppendV(&new_msg, msg, args);
    message_handler()->MessageS(kInfo, new_msg);
  }

  va_end(args);
}

// Constructs name and URL for the specified input resource and encoder.
bool RewriteDriver::GenerateOutputResourceNameAndUrl(
    const UrlSegmentEncoder* encoder, const ResourceContext* data,
    const ResourcePtr& input_resource, GoogleString* name,
    GoogleUrl* mapped_gurl, GoogleString* failure_reason) {
  if (input_resource.get() == nullptr) {
    *failure_reason = "No input resource.";
    return false;
  }

  // TODO(jmarantz): It would be more efficient to pass in the base
  // document GURL or save that in the input resource.
  GoogleUrl unmapped_gurl(input_resource->url());
  GoogleString mapped_domain;  // Unused. TODO(sligocki): Stop setting this?
  // Get the domain and URL after any domain lawyer rewriting.
  if (!options()->IsAllowed(unmapped_gurl.Spec())) {
    *failure_reason = StrCat("Rewriting disallowed for ", unmapped_gurl.Spec());
    return false;
  }

  if (!options()->domain_lawyer()->MapRequestToDomain(
          unmapped_gurl, unmapped_gurl.Spec(), &mapped_domain, mapped_gurl,
          server_context_->message_handler())) {
    *failure_reason =
        StrCat("Domain not authorized for ", unmapped_gurl.Spec());
    return false;
  }

  StringVector v;
  v.push_back(mapped_gurl->LeafWithQuery().as_string());
  encoder->Encode(v, data, name);
  return true;
}

// Constructs an output resource corresponding to the specified input resource
// and encoded using the provided encoder.
OutputResourcePtr RewriteDriver::CreateOutputResourceFromResource(
    const char* filter_id, const UrlSegmentEncoder* encoder,
    const ResourceContext* data, const ResourcePtr& input_resource,
    OutputResourceKind kind, GoogleString* failure_reason) {
  OutputResourcePtr result;
  GoogleString name;
  GoogleUrl mapped_gurl;
  if (!GenerateOutputResourceNameAndUrl(encoder, data, input_resource, &name,
                                        &mapped_gurl, failure_reason)) {
    return result;
  }

  // TODO(jmarantz): It would be more efficient to pass in the base
  // document GURL or save that in the input resource.
  GoogleUrl unmapped_gurl(input_resource->url());

  result.reset(CreateOutputResourceWithMappedPath(
      mapped_gurl.AllExceptLeaf(), unmapped_gurl.AllExceptLeaf(), filter_id,
      name, kind, failure_reason));

  CHECK(input_resource->is_authorized_domain());
  return result;
}

void RewriteDriver::PopulateResourceNamer(const StringPiece& filter_id,
                                          const StringPiece& name,
                                          ResourceNamer* full_name) {
  full_name->set_id(filter_id);
  full_name->set_name(name);
  full_name->set_experiment(options()->GetExperimentStateStr());

  // Note that we never populate ResourceNamer::options for in place resource
  // rewrites.
  if (filter_id != RewriteOptions::kInPlaceRewriteId &&
      !full_name->has_experiment() && options()->add_options_to_urls()) {
    GoogleString resource_option =
        RewriteQuery::GenerateResourceOption(filter_id, this);
    full_name->set_options(resource_option);
  } else {
    full_name->set_options("");
  }
}

OutputResourcePtr RewriteDriver::CreateOutputResourceWithPath(
    const StringPiece& mapped_path, const StringPiece& unmapped_path,
    const StringPiece& base_url, const StringPiece& filter_id,
    const StringPiece& name, OutputResourceKind kind,
    GoogleString* failure_reason) {
  ResourceNamer full_name;
  PopulateResourceNamer(filter_id, name, &full_name);
  OutputResourcePtr resource;
  int max_leaf_size =
      full_name.EventualSize(*server_context_->hasher(), SignatureLength()) +
      ContentType::MaxProducedExtensionLength();
  if (max_leaf_size > options()->max_url_segment_size()) {
    *failure_reason = "Rewritten URL segment too long.";
    return resource;
  }

  bool no_hash = false;
  int extra_len = 0;
  Hasher* hasher = server_context()->hasher();
  if (full_name.hash().empty()) {
    // Content and content type are not present. So set some nonzero hash and
    // assume largest possible extension.
    no_hash = true;
    full_name.set_hash(GoogleString(hasher->HashSizeInChars(), '#'));
    extra_len = ContentType::MaxProducedExtensionLength();
  }
  resource.reset(new OutputResource(this, mapped_path, unmapped_path, base_url,
                                    full_name, kind));

  if (options()->max_url_size() <
      (static_cast<int>(resource->url().size()) + extra_len)) {
    *failure_reason = StrCat("Rewritten URL too long: ", resource->url());
    resource.clear();
    return resource;
  }
  if (no_hash) {
    resource->clear_hash();
  }
  return resource;
}

OutputResourcePtr RewriteDriver::CreateOutputResourceWithUnmappedUrl(
    const GoogleUrl& unmapped_gurl, const StringPiece& filter_id,
    const StringPiece& name, OutputResourceKind kind,
    GoogleString* failure_reason) {
  OutputResourcePtr resource;
  GoogleString mapped_domain;  // Unused. TODO(sligocki): Stop setting this?
  GoogleUrl mapped_gurl;
  // Get the domain and URL after any domain lawyer rewriting.
  if (!options()->IsAllowed(unmapped_gurl.Spec())) {
    *failure_reason = StrCat("Rewriting disallowed for ", unmapped_gurl.Spec());
    return resource;
  }
  if (!options()->domain_lawyer()->MapRequestToDomain(
          unmapped_gurl, unmapped_gurl.Spec(), &mapped_domain, &mapped_gurl,
          server_context_->message_handler())) {
    *failure_reason =
        StrCat("Domain not authorized for ", unmapped_gurl.Spec());
    return resource;
  }

  resource.reset(CreateOutputResourceWithMappedPath(
      mapped_gurl.AllExceptLeaf(), unmapped_gurl.AllExceptLeaf(), filter_id,
      name, kind, failure_reason));
  return resource;
}

void RewriteDriver::SetBaseUrlIfUnset(const StringPiece& new_base) {
  // Base url is relative to the document URL in HTML5, but not in
  // HTML4.01.  FF3.x does it HTML4.01 way, Chrome, Opera 11 and FF4
  // betas do it according to HTML5, as is our implementation here.
  const GoogleUrl& current_base_url = base_url();
  GoogleUrl new_base_url(current_base_url, new_base);
  if (new_base_url.IsAnyValid()) {
    if (base_was_set_) {
      if (new_base_url.Spec() != current_base_url.Spec()) {
        InfoHere("Conflicting base tags: %s and %s", new_base_url.spec_c_str(),
                 current_base_url.spec_c_str());
      }
    } else {
      base_was_set_ = true;
      SetBaseUrl(new_base_url);
    }
  } else {
    InfoHere("Invalid base tag %s relative to %s", new_base.as_string().c_str(),
             current_base_url.spec_c_str());
    if (RefusedBaseLeavesBaseUnknown()) {
      set_other_base_problem();
    }
  }
}

void RewriteDriver::SetBaseUrlForFetch(const StringPiece& url) {
  // Set the base url for the resource fetch.  This corresponds to where the
  // fetched resource resides (which might or might not be where the original
  // resource lived).

  // TODO(jmaessen): we're re-constructing a GoogleUrl after having already
  // done so (repeatedly over several calls) in DecodeOutputResource!  Gah!
  // We at least assume that the base url is valid since it was checked when
  // output_resource was created.
  GoogleUrl base_gurl(url);
  DCHECK(base_gurl.IsAnyValid());
  SetBaseUrl(base_gurl);
  base_was_set_ = false;
}

RewriteFilter* RewriteDriver::FindFilter(const StringPiece& id) const {
  RewriteFilter* filter = nullptr;
  StringFilterMap::const_iterator p = resource_filter_map_.find(id.as_string());
  if (p != resource_filter_map_.end()) {
    filter = p->second;
  }
  return filter;
}

HtmlResourceSlotPtr RewriteDriver::GetSlot(const ResourcePtr& resource,
                                           HtmlElement* elt,
                                           HtmlElement::Attribute* attr) {
  HtmlResourceSlotPtr slot(new HtmlResourceSlot(resource, elt, attr, this));
  std::pair<HtmlResourceSlotSet::iterator, bool> iter_inserted =
      slots_.insert(slot);
  if (!iter_inserted.second) {
    // The slot was already in the set.  Release the one we just
    // allocated and use the one already in.
    HtmlResourceSlotSet::iterator iter = iter_inserted.first;
    slot.reset(*iter);
  }
  return slot;
}

InlineResourceSlotPtr RewriteDriver::GetInlineSlot(
    const ResourcePtr& resource, HtmlCharactersNode* char_node,
    InlineStyleMode mode) {
  InlineResourceSlotPtr slot(
      new InlineResourceSlot(resource, char_node, UrlLine(), mode));
  std::pair<InlineResourceSlotSet::iterator, bool> iter_inserted =
      inline_slots_.insert(slot);
  if (!iter_inserted.second) {
    // The slot was already in the set.  Release the one we just
    // allocated and use the one already in.
    InlineResourceSlotSet::iterator iter = iter_inserted.first;
    slot.reset(*iter);
  }
  return slot;
}

InlineAttributeSlotPtr RewriteDriver::GetInlineAttributeSlot(
    const ResourcePtr& resource, HtmlElement* element,
    HtmlElement::Attribute* attribute) {
  InlineAttributeSlotPtr slot(
      new InlineAttributeSlot(resource, element, attribute, UrlLine()));
  std::pair<InlineAttributeSlotSet::iterator, bool> iter_inserted =
      inline_attribute_slots_.insert(slot);
  if (!iter_inserted.second) {
    // The slot was already in the set.  Release the one we just
    // allocated and use the one already in.
    InlineAttributeSlotSet::iterator iter = iter_inserted.first;
    slot.reset(*iter);
  }
  return slot;
}

SrcSetSlotCollectionPtr RewriteDriver::GetSrcSetSlotCollection(
    CommonFilter* filter, HtmlElement* element, HtmlElement::Attribute* attr) {
  SrcSetSlotCollectionPtr collection(
      new SrcSetSlotCollection(this, element, attr));
  std::pair<SrcSetSlotCollectionSet::iterator, bool> iter_inserted =
      srcset_collections_.insert(collection);
  if (iter_inserted.second) {
    // Inserted successfully, we are first here, so actually parse the
    // attribute, create resources, slots, etc.
    collection->Initialize(filter);
  } else {
    // The slot was already in the set.  Release the one we just
    // allocated and use the one already in. Sanity check policy stuff,
    // though --- all filters sharing this slot must have a consistent
    // policy on what resources can be created.
    SrcSetSlotCollectionSet::iterator iter = iter_inserted.first;
    CHECK_EQ(filter->AllowUnauthorizedDomain(),
             (*iter)->filter()->AllowUnauthorizedDomain());
    CHECK_EQ(filter->IntendedForInlining(),
             (*iter)->filter()->IntendedForInlining());

    collection.reset(*iter);
  }
  return collection;
}

SrcSetSlotCollectionPtr RewriteDriver::GetCheckedSrcSetSlotCollection(
    CommonFilter* filter, HtmlElement* element, HtmlElement::Attribute* attr) {
  if (images_opted_out_.count(element) > 0 ||
      element->HasAttribute(HtmlName::kDataPagespeedNoTransform) ||
      element->HasAttribute(HtmlName::kPagespeedNoTransform) ||
      attr->DecodedValueOrNull() == nullptr) {
    return SrcSetSlotCollectionPtr();
  }
  std::vector<SrcSetSlotCollection::ImageCandidate> candidates;
  SrcSetSlotCollection::ParseSrcSet(attr->DecodedValueOrNull(), &candidates);
  if (!SrcSetSlotCollection::IsValidSrcSet(candidates)) {
    return SrcSetSlotCollectionPtr();
  }
  SrcSetSlotCollectionPtr key(new SrcSetSlotCollection(this, element, attr));
  // An attribute that already has slots was counted, or did not have to be.
  // One that was refused is refused again: what is left only shrinks.
  if (srcset_collections_.find(key) == srcset_collections_.end() &&
      !page_work_budget()->TakeSrcsetCandidates(std::min<int64>(
          candidates.size(), SrcSetSlotCollection::kMaxSlots))) {
    return SrcSetSlotCollectionPtr();
  }
  return GetSrcSetSlotCollection(filter, element, attr);
}

bool RewriteDriver::InitiateRewrite(RewriteContext* rewrite_context) {
#ifndef NDEBUG
  {
    ScopedMutex lock(rewrite_mutex());
    DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
  }
#endif

  // Drop all rewrites if metadata_cache is unhealthy.  This has
  // got to be done 100% or not at all, otherwise we can wind up with
  // a broken slot-context graph.
  //
  // Note that we strobe cache health at the beginning of request
  // (StartParseId), so that we don't decide in the middle of an HTML
  // rewrite that we won't be able to initialize the resource, thus leaving
  // us with a partially constructed slot-graph.
  if (!can_rewrite_resources_) {
    if (rewrites_.empty()) {
      rewrite_context->DetachSlots();
      delete rewrite_context;
      return false;
    } else {
      // A programming error has allowed a RewriteContext to be added
      // despite not being able to rewrite resources.  Log a fatal for
      // debug builds, and otherwise fall through to keep the context-slot
      // graph coherent.
      LOG(DFATAL)
          << "Unexpected queued RewriteContext when cannot rewrite resources";
    }
  }
  rewrites_.push_back(rewrite_context);
  {
    ScopedMutex lock(rewrite_mutex());
    ref_counts_.AddRefMutexHeld(kRefPendingRewrites);
    ++possibly_quick_rewrites_;
  }
  return true;
}

void RewriteDriver::InitiateFetch(RewriteContext* rewrite_context) {
  // TODO(jmarantz): consider setting a bit in the RewriteContext
  // based on server_context_->metadata_cache()->IsHealthy() to tell
  // the system not to perform any optimization on single resources,
  // since the results would not wind up cached.  Instead, just serve
  // the origin resource as it's fetched.  For combined resources, of
  // course, we'll have to run the combiner logic on the fetched data
  // after we collect it all in memory.
  DCHECK_EQ(0, ref_counts_.QueryCountMutexHeld(kRefParsing));
  DCHECK_EQ(1, ref_counts_.QueryCountMutexHeld(kRefFetchUserFacing));
  fetch_rewrites_.push_back(rewrite_context);
}

bool RewriteDriver::SkipJsDeferralOnHydratedPage() const {
  return !options()->Enabled(RewriteOptions::kDisableJavascript) &&
         !js_deferral_started_;
}

bool RewriteDriver::MayCacheExtendCss() const {
  return options()->Enabled(RewriteOptions::kExtendCacheCss) &&
         !is_hydrated_document_;
}

bool RewriteDriver::MayCacheExtendImages() const {
  return options()->Enabled(RewriteOptions::kExtendCacheImages);
}

bool RewriteDriver::MayCacheExtendPdfs() const {
  return options()->Enabled(RewriteOptions::kExtendCachePdfs);
}

bool RewriteDriver::MayCacheExtendScripts() const {
  return options()->Enabled(RewriteOptions::kExtendCacheScripts) &&
         !is_hydrated_document_;
}

void RewriteDriver::AddRewriteTask(Function* task) {
  // Note that we hold no locks when we make the decision about whether to
  // schedule on the scheduler_sequence_, so once the driver starts running
  // tasks, we must consider scheduler_sequence_ to be immutable.  This
  // bool helps enforce that invariant.
  executing_rewrite_tasks_.set_value(true);

  if (scheduler_sequence_.get() != nullptr) {
    scheduler_sequence_->Add(task);
  } else {
    rewrite_worker_->Add(task);
  }
}

void RewriteDriver::AddLowPriorityRewriteTask(Function* task) {
  low_priority_rewrite_worker_->Add(task);
}

OptionsAwareHTTPCacheCallback::OptionsAwareHTTPCacheCallback(
    const RewriteOptions* rewrite_options, const RequestContextPtr& request_ctx)
    : HTTPCache::Callback(request_ctx, RequestHeaders::Properties()),
      rewrite_options_(rewrite_options) {
  // We initialize the callback with a blank RequestHeaders::Properties,
  // rather than extracing the actual request properties from
  // request_ctx->request_headers().  This is because, with our domain
  // mapping, we don't know for sure whether cookies should apply
  // to Vary:Cacheable resources.  So we pessimistically assume there
  // are cookies by initializing a blank one.

  response_headers()->set_implicit_cache_ttl_ms(
      rewrite_options->implicit_cache_ttl_ms());
}

OptionsAwareHTTPCacheCallback::~OptionsAwareHTTPCacheCallback() {}

namespace {

// #737: does this cached entry claim it was selected by the request's Accept
// header -- or vary on dimensions nobody can restate? Case-insensitive
// because a Vary value lists field NAMES, which are RFC 9110 tokens ("Vary:
// accept" is the same claim as "Vary: Accept"); and "Vary: *" means the
// response varies on unspecified dimensions, so reusing it as-selected is
// never safe (RFC 9110 section 12.5.5). The byte-exact HasValue this
// replaces missed both legal spellings, which let an origin's lowercase
// Vary or wildcard bypass the WebP/AVIF as-selected guards entirely.
// SCOPE, stated because the wildcard invites a broader reading: these arms
// fire only for a request whose Accept did NOT advertise the format -- the
// decode-safety question they exist for. For an advertising request a
// Vary: * entry is reused exactly as before this fix; whether Vary: *
// should revalidate for EVERY request is general Vary policy
// (RespectVaryOnResources), deliberately not decided inside a format
// guard.
bool VaryClaimsAcceptOrWildcard(const ResponseHeaders& headers) {
  return headers.HasValueCaseInsensitive(HttpAttributes::kVary,
                                         HttpAttributes::kAccept) ||
         headers.HasValueCaseInsensitive(HttpAttributes::kVary, "*");
}

}  // namespace

bool OptionsAwareHTTPCacheCallback::IsCacheValid(
    const GoogleString& key, const ResponseHeaders& headers) {
  return IsCacheValid(key, *rewrite_options_, request_context(), headers);
}

ResponseHeaders::VaryOption
OptionsAwareHTTPCacheCallback::RespectVaryOnResources() const {
  return ResponseHeaders::GetVaryOption(rewrite_options_->respect_vary());
}

// static
bool OptionsAwareHTTPCacheCallback::IsCacheValid(
    const GoogleString& url, const RewriteOptions& rewrite_options,
    const RequestContextPtr& request_ctx, const ResponseHeaders& headers) {
  // A cached WebP response that says "Vary: Accept" was selected by an Accept
  // header, so it is valid for this request only if this request's own Accept
  // header would have selected it too. The narrow accepts_webp bit is used
  // deliberately: a user-agent-derived grant (legacy Android, or the
  // Safari/Firefox no-navigation-Accept fallback) means the client would
  // DECODE the bytes, but the entry's Vary claim would be false as-selected,
  // so those requests revalidate against the origin instead of reusing the
  // entry. This is stricter than the behavior before the Safari/Firefox
  // fallback existed, which reused such entries for the legacy-Android UA
  // grant as well. The .pagespeed. resource path
  // (CacheCallback::IsCacheValid in this file) intentionally keeps consulting
  // the broad accepts_webp() bit -- there the format is committed in the URL
  // and rewritten .webp entries carry no Vary: Accept, so this clause does
  // not fire for them.
  // The Vary test is the case-insensitive token-plus-wildcard one:
  // "Vary: accept" makes the same as-selected claim, and a "Vary: *" entry
  // varies on dimensions this callback cannot restate, so neither is valid
  // for a request whose own Accept header did not select it.
  if ((headers.DetermineContentType() == &kContentTypeWebp) &&
      !request_ctx->accepts_webp_via_accept_header() &&
      VaryClaimsAcceptOrWildcard(headers)) {
    return false;
  }

  // The same rule for AVIF. Without this arm a cached image/avif response that
  // an origin selected on Accept is reused for clients that never advertised
  // image/avif -- bytes they cannot decode. AVIF has no user-agent-derived
  // grant to reason about (there is no legacy no-Accept AVIF population), so
  // there is only the one bit and the arm is the strict mirror of the WebP one
  // above: same narrow Accept-header-only test, same widened #737 Vary test
  // (case-insensitive token, wildcard included). Entries with no such Vary claim are
  // untouched, as are all .pagespeed. resource URLs.
  if ((headers.DetermineContentType() == &kContentTypeAvif) &&
      !request_ctx->accepts_avif_via_accept_header() &&
      VaryClaimsAcceptOrWildcard(headers)) {
    return false;
  }

  return (headers.has_date_ms() &&
          rewrite_options.IsUrlCacheValid(url, headers.date_ms(),
                                          true /* search_wildcards */));
}

int64 OptionsAwareHTTPCacheCallback::OverrideCacheTtlMs(
    const GoogleString& key) {
  if (rewrite_options_->IsCacheTtlOverridden(key)) {
    return rewrite_options_->override_caching_ttl_ms();
  }
  return -1;
}

RewriteDriver::CssResolutionStatus RewriteDriver::ResolveCssUrls(
    const GoogleUrl& input_css_base, const StringPiece& output_css_base,
    const StringPiece& contents, Writer* writer, MessageHandler* handler) {
  GoogleUrl output_base(output_css_base);
  bool proxy_mode;
  // When the page's base URL is not known (see other_base_problem()), a URL
  // relative to it could resolve elsewhere in a browser, so the URLs are
  // written absolute.
  const bool base_unknown = other_base_problem();
  if (ShouldAbsolutifyUrl(input_css_base, output_base, &proxy_mode) ||
      base_unknown) {
    RewriteDomainTransformer transformer(&input_css_base, &output_base,
                                         server_context(), options(),
                                         message_handler());
    if (proxy_mode || base_unknown) {
      // If URLs are being rewritten to a proxy domain, then trimming
      // them based purely on the domain-lawyer mappings is going to
      // relativize them so that they cannot be resolved properly in
      // their intended context.
      //
      // TODO(jmarantz): Consider merging the url_namer with DomainLawyer
      // so that DomainLawyer::WillDomainChange will be accurate.
      transformer.set_trim_urls(false);
    }
    if (CssTagScanner::TransformUrls(contents, writer, &transformer, handler)) {
      return kSuccess;
    } else {
      return kWriteFailed;
    }
  }
  return kNoResolutionNeeded;
}

bool RewriteDriver::ShouldAbsolutifyUrl(const GoogleUrl& input_base,
                                        const GoogleUrl& output_base,
                                        bool* proxy_mode) const {
  bool result = false;
  const UrlNamer* url_namer = server_context_->url_namer();
  bool proxying_on_output =
      (url_namer->ProxyMode() == UrlNamer::ProxyExtent::kFull);

  if (proxying_on_output) {  // NOLINT(bugprone-branch-clone)
    result = true;
  } else if (input_base.AllExceptLeaf() != output_base.AllExceptLeaf()) {
    result = true;
  } else {
    const DomainLawyer* domain_lawyer = options()->domain_lawyer();
    result = domain_lawyer->WillDomainChange(input_base);
  }

  if (proxy_mode != nullptr) {
    *proxy_mode = proxying_on_output;
  }

  return result;
}

PropertyPage* RewriteDriver::property_page() const {
  return fallback_property_page_ == nullptr
             ? nullptr
             : fallback_property_page_->actual_property_page();
}

PropertyPage* RewriteDriver::origin_property_page() const {
  return origin_property_page_.get();
}

// This is in the .cc rather than the header to avoid the need to
// include property_cache.h in the header.
void RewriteDriver::set_property_page(PropertyPage* page) {
  if (page == nullptr) {
    set_fallback_property_page(nullptr);
    return;
  }
  FallbackPropertyPage* fallback_page = new FallbackPropertyPage(page, nullptr);
  set_fallback_property_page(fallback_page);
}

void RewriteDriver::set_fallback_property_page(FallbackPropertyPage* page) {
  if (owns_property_page_) {
    delete fallback_property_page_;
  }
  fallback_property_page_ = page;
  owns_property_page_ = true;
}

void RewriteDriver::set_unowned_fallback_property_page(
    FallbackPropertyPage* page) {
  if (owns_property_page_) {
    delete fallback_property_page_;
  }
  fallback_property_page_ = page;
  owns_property_page_ = false;
}

void RewriteDriver::set_origin_property_page(PropertyPage* page) {
  origin_property_page_.reset(page);
}

void RewriteDriver::increment_num_inline_preview_images() {
  ++num_inline_preview_images_;
}

bool RewriteDriver::ReserveInlinedImageBytes(int64 num_bytes) {
  const int64 limit = options()->document_image_inline_max_bytes();
  int64 used = inlined_image_bytes_.load();
  do {
    if (num_bytes < 0 || used > limit || num_bytes > limit - used) {
      return false;
    }
  } while (!inlined_image_bytes_.compare_exchange_weak(used, used + num_bytes));
  return true;
}

StringPiece RewriteDriver::RefCategoryName(RefCategory cat) {
  switch (cat) {
    case kRefUser:
      return "User references";
    case kRefParsing:
      return "Parsing";
    case kRefPendingRewrites:
      return "Pending rewrites";
    case kRefDetachedRewrites:
      return "Detached rewrites";
    case kRefDeletingRewrites:
      return "Deleting rewrites";
    case kRefFetchUserFacing:
      return "User-facing fetch rewrite";
    case kRefFetchBackground:
      return "Background fetch rewrite";
    case kRefAsyncEvents:
      return "Misc async event";
    case kRefRenderBlockingAsyncEvents:
      return "Misc async event that's render-blocking";
    case kNumRefCategories:
      break;
  }
  LOG(DFATAL) << "Invalid argument to RefCategoryName" << cat;
  return "";
}

void RewriteDriver::LastRefRemoved() {
  if (!externally_managed_) {
    release_driver_ = true;
  } else {
    ref_counts_.DCheckAllCountsZeroMutexHeld();

    // In externally managed mode, we always keep at least one "user"
    // reference to the driver for our bookkeeping purposes.
    ref_counts_.AddRefMutexHeld(kRefUser);
  }
}

void RewriteDriver::DropReference(RefCategory ref_cat) {
  bool should_release = false;
  {
    ScopedMutex lock(rewrite_mutex());
    bool signal_cookie = PrepareShouldSignal();
    ref_counts_.ReleaseRefMutexHeld(ref_cat);
    should_release = release_driver_;
    SignalIfRequired(signal_cookie);
  }
  if (should_release) {
    PossiblyPurgeCachedResponseAndReleaseDriver();
  }
}

void RewriteDriver::IncrementAsyncEventsCount() {
  ref_counts_.AddRef(kRefAsyncEvents);
}

void RewriteDriver::DecrementAsyncEventsCount() {
  DropReference(kRefAsyncEvents);
}

void RewriteDriver::IncrementRenderBlockingAsyncEventsCount() {
  ref_counts_.AddRef(kRefRenderBlockingAsyncEvents);
}

void RewriteDriver::DecrementRenderBlockingAsyncEventsCount() {
  DropReference(kRefRenderBlockingAsyncEvents);
}

void RewriteDriver::EnableBlockingRewrite(RequestHeaders* request_headers) {
  if (!options()->blocking_rewrite_key().empty()) {
    const char* blocking_rewrite_key =
        request_headers->Lookup1(HttpAttributes::kXPsaBlockingRewrite);
    if (blocking_rewrite_key != nullptr) {
      if (options()->blocking_rewrite_key() == blocking_rewrite_key) {
        set_fully_rewrite_on_flush(true);
      }
      // TODO(bharathbhushan): Allow for multiple PSAs on the request path by
      // interpreting the value as a comma separated list of keys and avoid
      // removing this header unconditionally.
      request_headers->RemoveAll(HttpAttributes::kXPsaBlockingRewrite);
    }
  }
  if (!fully_rewrite_on_flush() &&
      options()->IsBlockingRewriteRefererUrlPatternPresent()) {
    const char* referer = request_headers->Lookup1(HttpAttributes::kReferer);
    if (referer != nullptr &&
        options()->IsBlockingRewriteEnabledForReferer(referer)) {
      set_fully_rewrite_on_flush(true);
    }
  }
  if (fully_rewrite_on_flush()) {
    const char* blocking_rewrite_mode(
        request_headers->Lookup1(HttpAttributes::kXPsaBlockingRewriteMode));
    if (blocking_rewrite_mode != nullptr) {
      StringPiece mode(HttpAttributes::kXPsaBlockingRewriteModeSlow);
      if (blocking_rewrite_mode == mode) {
        // Don't wait for async events.
        set_fast_blocking_rewrite(false);
      }
      request_headers->RemoveAll(HttpAttributes::kXPsaBlockingRewriteMode);
    }
  }
}

RewriteDriver::XhtmlStatus RewriteDriver::MimeTypeXhtmlStatus() {
  if (!xhtml_mimetype_computed_ &&
      server_context_->response_headers_finalized() &&
      (response_headers_ != nullptr)) {
    xhtml_mimetype_computed_ = true;
    const ContentType* content_type = response_headers_->DetermineContentType();
    if (content_type != nullptr) {
      if (content_type->IsXmlLike()) {
        xhtml_status_ = kIsXhtml;
      } else {
        xhtml_status_ = kIsNotXhtml;
      }
    }
  }
  return xhtml_status_;
}

FlushEarlyInfo* RewriteDriver::flush_early_info() {
  if (flush_early_info_.get() == nullptr) {
    PropertyCacheDecodeResult status;
    flush_early_info_.reset(DecodeFromPropertyCache<FlushEarlyInfo>(
        server_context()->page_property_cache(), fallback_property_page(),
        server_context()->dom_cohort(), kSubresourcesPropertyName,
        -1 /* no ttl checking*/, &status));
    if (status != kPropertyCacheDecodeOk) {
      flush_early_info_ = std::make_unique<FlushEarlyInfo>();
    }
  }
  return flush_early_info_.get();
}

int64 RewriteDriver::DebugOutputBytesRemaining() const {
  const int64 limit = options()->debug_output_max_bytes();
  if (limit <= 0) {
    return -1;
  }
  if (debug_output_truncated_.load()) {
    return 0;
  }
  return std::max<int64>(0, limit - debug_output_bytes_.load());
}

bool RewriteDriver::ReserveDebugOutputBytes(int64 num_bytes) {
  const int64 limit = options()->debug_output_max_bytes();
  if (limit <= 0) {
    return true;
  }
  int64 used = debug_output_bytes_.load();
  while (!debug_output_truncated_.load() && num_bytes <= limit - used) {
    if (debug_output_bytes_.compare_exchange_weak(used, used + num_bytes)) {
      return true;
    }
  }
  debug_output_truncated_ = true;
  return false;
}

GoogleString RewriteDriver::DebugTruncatedMessage() const {
  return StrCat("Debug output truncated at ",
                RewriteOptions::kDebugOutputMaxBytes, "=",
                Integer64ToString(options()->debug_output_max_bytes()));
}

HtmlNode* RewriteDriver::InsertBoundedDebugComment(StringPiece escaped,
                                                   HtmlNode* node) {
  if (!ReserveDebugOutputBytes(static_cast<int64>(escaped.size()) +
                               kCommentDelimiterBytes)) {
    if (!debug_truncation_noted_.exchange(true)) {
      InsertDebugCommentNode(
          node, NewCommentNode(node->parent(), DebugTruncatedMessage()));
    }
    return nullptr;
  }
  HtmlNode* comment_node = NewCommentNode(node->parent(), escaped);
  InsertDebugCommentNode(node, comment_node);
  return comment_node;
}

void RewriteDriver::InsertDebugCommentNode(HtmlNode* node, HtmlNode* comment) {
  // Right after an element whose text is in the passed-through rest of the
  // page, such as a huge script, the comment would land inside that text;
  // it goes before the element instead.
  if (IsPassedThroughElement(node)) {
    InsertNodeBeforeNode(node, comment);
  } else {
    InsertNodeAfterNode(node, comment);
  }
}

HtmlNode* RewriteDriver::NewBudgetedDebugCommentNode(StringPiece unescaped) {
  GoogleString escaped;
  HtmlKeywords::Escape(unescaped, &escaped);
  if (!ReserveDebugOutputBytes(static_cast<int64>(escaped.size()) +
                               kCommentDelimiterBytes)) {
    if (!debug_truncation_noted_.exchange(true)) {
      return NewCommentNode(nullptr, DebugTruncatedMessage());
    }
    return nullptr;
  }
  return NewCommentNode(nullptr, escaped);
}

bool RewriteDriver::InsertDebugCommentHere(StringPiece unescaped) {
  GoogleString escaped;
  HtmlKeywords::Escape(unescaped, &escaped);
  const int64 size =
      static_cast<int64>(escaped.size()) + kCommentDelimiterBytes;
  if (!ReserveDebugOutputBytes(size)) {
    if (!debug_truncation_noted_.load() &&
        InsertComment(DebugTruncatedMessage())) {
      debug_truncation_noted_ = true;
    }
    return true;
  }
  if (!InsertComment(unescaped)) {
    // Not placed: give the bytes back so a later attempt can use them.
    if (options()->debug_output_max_bytes() > 0) {
      debug_output_bytes_ -= size;
    }
    return false;
  }
  return true;
}

void RewriteDriver::InsertDebugComment(StringPiece unescaped, HtmlNode* node) {
  if (DebugMode() && node != nullptr && IsRewritable(node)) {
    GoogleString escaped;
    HtmlKeywords::Escape(unescaped, &escaped);
    InsertBoundedDebugComment(escaped, node);
  }
}

void RewriteDriver::InsertDebugComments(
    const protobuf::RepeatedPtrField<GoogleString>& unescaped_messages,
    HtmlElement* element) {
  if (DebugMode() && element != nullptr && IsRewritable(element)) {
    HtmlNode* preceding_node = element;
    int num_messages = unescaped_messages.size();
    int num_inserted = std::min(num_messages, kMaxDebugCommentsPerList);
    for (int i = 0; i < num_inserted; ++i) {
      GoogleString escaped;
      HtmlKeywords::Escape(unescaped_messages.Get(i), &escaped);
      HtmlNode* comment_node =
          InsertBoundedDebugComment(escaped, preceding_node);
      if (comment_node == nullptr) {
        return;
      }
      preceding_node = comment_node;
    }
    if (num_messages > num_inserted) {
      InsertBoundedDebugComment(
          StrCat(IntegerToString(num_messages - num_inserted),
                 " more debug messages omitted"),
          preceding_node);
    }
  }
}

void RewriteDriver::InsertUnauthorizedDomainDebugComment(StringPiece url,
                                                         InputRole role,
                                                         HtmlElement* element) {
  if (DebugMode() && element != nullptr && IsRewritable(element)) {
    GoogleUrl gurl(url);
    InsertBoundedDebugComment(
        GenerateUnauthorizedDomainDebugComment(gurl, role), element);
  }
}

GoogleString RewriteDriver::GenerateUnauthorizedDomainDebugComment(
    const GoogleUrl& gurl, InputRole role) {
  GoogleString comment("The preceding resource was not rewritten because ");
  // Note: this is all being defensive - at the time of writing I believe
  // url will always be a valid URL.
  if (gurl.IsWebValid()) {
    StrAppend(&comment, "its domain (", gurl.Host(), ") is not authorized");
  } else if (gurl.IsWebOrDataValid()) {
    StrAppend(&comment, "it is a data URI");
  } else if (!IsLoadPermittedByCsp(gurl, role)) {
    StrAppend(&comment, "CSP disallows its fetch");
  } else {
    StrAppend(&comment, "it is not authorized");
  }
  GoogleString escaped;
  HtmlKeywords::Escape(comment, &escaped);
  return escaped;
}

bool RewriteDriver::UsesCssReports(const RewriteOptions& options,
                                   const RewriteDriverFactory& factory) {
  return (options.Enabled(RewriteOptions::kPrioritizeCriticalCss) &&
          factory.UseBeaconResultsInFilters()) ||
         options.Enabled(RewriteOptions::kComputeCriticalCss);
}

bool RewriteDriver::UsesImageReports(const RewriteOptions& options,
                                     const RewriteDriverFactory& factory) {
  return (options.Enabled(RewriteOptions::kLazyloadImages) ||
          options.Enabled(RewriteOptions::kInlineImages) ||
          options.Enabled(RewriteOptions::kDelayImages) ||
          options.Enabled(RewriteOptions::kPrioritizeCriticalImages) ||
          options.Enabled(RewriteOptions::kResizeToRenderedImageDimensions)) &&
         options.critical_images_beacon_enabled() &&
         factory.UseBeaconResultsInFilters();
}

bool RewriteDriver::is_critical_images_beacon_enabled() {
  return UsesImageReports(*options(), *server_context_->factory()) &&
         server_context_->page_property_cache()->enabled();
}

bool RewriteDriver::Write(const ResourceVector& inputs,
                          const StringPiece& contents, const ContentType* type,
                          StringPiece charset, OutputResource* output,
                          StringPiece ext_override) {
  output->SetType(type);
  if (!ext_override.empty()) {
    output->mutable_full_name()->set_ext(ext_override);
  }
  output->set_charset(charset);
  ResponseHeaders* meta_data = output->response_headers();
  bool clear_last_modified = false;

  // Transfer Last-Modified from the input for single-input on-the-fly
  // resources.
  if ((inputs.size() == 1) && (output->kind() == kOnTheFlyResource)) {
    const ResponseHeaders* input_headers = inputs[0]->response_headers();
    const char* last_modified =
        input_headers->Lookup1(HttpAttributes::kLastModified);
    if (last_modified == nullptr) {
      clear_last_modified = true;
    } else {
      meta_data->Add(HttpAttributes::kLastModified, last_modified);
    }
  }

  server_context_->SetDefaultLongCacheHeaders(
      type, charset, output->cache_control_suffix(), meta_data);
  if (clear_last_modified) {
    meta_data->RemoveAll(HttpAttributes::kLastModified);
  }
  meta_data->SetStatusAndReason(HttpStatus::kOK);
  server_context_->ApplyInputCacheControl(inputs, meta_data);
  server_context_->AddOriginalContentLengthHeader(inputs, meta_data);

  // Record the sizes with the stored copy of the output: the uncompressed
  // size of what it was made from, the size of its body, and its filter.  An
  // input that has a record of its own counts with the size it began with,
  // so a chain of rewrites keeps the size of the original files.  As with the
  // header above, nothing is recorded unless every input's size is known.
  bool sizes_known = !inputs.empty();
  ResponseHeaders::SizeRecord size_record;
  for (const auto& input : inputs) {
    ResponseHeaders::SizeRecord input_record;
    if (input->GetSizeRecord(&input_record)) {
      size_record.original_size += input_record.original_size;
    } else if (input->loaded()) {
      size_record.original_size += input->UncompressedContentsSize();
    } else {
      sizes_known = false;
    }
  }
  if (sizes_known) {
    size_record.optimized_size = contents.size();
    output->filter_prefix().CopyToString(&size_record.filter_id);
    output->set_size_record(size_record);
  }

  // The URL for any resource we will write includes the hash of contents,
  // so it can can live, essentially, forever. So compute this hash,
  // and cache the output using meta_data's default headers which are to cache
  // forever.
  MessageHandler* handler = message_handler();
  Writer* writer = output->BeginWrite(handler);
  bool ret = (writer != nullptr);
  if (ret) {
    ret = writer->Write(contents, handler);
    output->EndWrite(handler);

    HTTPCache* http_cache = server_context_->http_cache();
    if (output->kind() != kOnTheFlyResource &&
        output->kind() != kInlineResource && output->store_in_http_cache() &&
        (http_cache->force_caching() || meta_data->IsProxyCacheable())) {
      // This URL should already be mapped to the canonical rewrite domain,
      // But we should store its unsharded form in the cache.
      http_cache->Put(
          output->HttpCacheKey(), CacheFragment(), RequestHeaders::Properties(),
          options()->ComputeHttpOptions(), &output->value_, handler);
    }

    // If we're asked to, also save a debug dump
    if (server_context_->store_outputs_in_file_system()) {
      output->DumpToDisk(handler);
    }

    // If our URL is derived from some pre-existing URL (and not invented by
    // us due to something like outlining), cache the mapping from original URL
    // to the constructed one.
    if (output->kind() == kRewrittenResource ||
        output->kind() == kOnTheFlyResource) {
      CachedResult* cached = output->EnsureCachedResultCreated();
      cached->set_optimizable(true);
      cached->set_url(output->url());  // Note: output->url() will be sharded.
      GoogleString cache_control =
          meta_data->LookupJoined(HttpAttributes::kCacheControl);
      if (!cache_control.empty()) {
        cached->set_output_cache_control(cache_control);
      }
    }
  } else {
    // Note that we've already gotten a "could not open file" message;
    // this just serves to explain why and suggest a remedy.
    handler->Message(kInfo,
                     "Could not create output resource"
                     " (bad filename prefix '%s'?)",
                     server_context_->filename_prefix().as_string().c_str());
  }
  return ret;
}

void RewriteDriver::DetermineFiltersBehaviorImpl() {
  DetermineFilterListBehavior(early_pre_render_filters_);
  DetermineFilterListBehavior(pre_render_filters_);

  // Call parent to set up post render filters.
  HtmlParse::DetermineFiltersBehaviorImpl();
}

void RewriteDriver::ClearRequestProperties() {
  request_properties_ = std::make_unique<RequestProperties>(
      server_context_->user_agent_matcher());
}

const GoogleString& RewriteDriver::CacheFragment() const {
  CHECK(options_ != nullptr);
  const GoogleString& fragment = options_->cache_fragment();
  if (!fragment.empty()) {
    return fragment;
  }
  CHECK(request_context_.get() != nullptr) << "NULL request context in "
                                           << "RewriteDriver::CacheFragment";
  return request_context_->minimal_private_suffix();
}

bool RewriteDriver::SetOrClearPageSpeedOptionCookies(
    const GoogleUrl& gurl, ResponseHeaders* response_headers) {
  StringPiece required_token(options_->sticky_query_parameters());
  StringPiece provided_token(request_context_->sticky_query_parameters_token());
  // These are mutually exclusive but provide a way of specifying "do nothing".
  bool set_cookies = false;
  bool clear_cookies = false;

  if (options_->allow_options_to_be_set_by_cookies() &&
      !required_token.empty() && required_token == provided_token) {
    // Make the current options sticky if we allow options to be set by
    // cookies (otherwise why bother?), there is a token specified in the
    // configuration, and the token specified in the request matches the
    // one in the configuration.
    set_cookies = true;
  } else if (!pagespeed_option_cookies_.empty() && !required_token.empty() &&
             !provided_token.empty() &&
             required_token !=
                 provided_token) {  // NOLINT(bugprone-branch-clone)
    // Clear the current option cookies if there are any, there is a token
    // specified in the configuration, there is a token in the request, and
    // the token specified in the request does NOT match the one in the
    // configuration - treat that as a specific request to clear the cookies.
    clear_cookies = true;
  } else if (!pagespeed_option_cookies_.empty() &&
             !options_->allow_options_to_be_set_by_cookies()) {
    // Clear the current option cookies if there any but we no longer allow
    // options to be set by cookies.
    clear_cookies = true;
  }

  if (!set_cookies && !clear_cookies) {
    return false;
  }

  // We need to not set cookies for the option that triggered this.
  const GoogleString old_option_name(
      StrCat(RewriteQuery::kPageSpeed, RewriteOptions::kStickyQueryParameters));
  const GoogleString new_option_name(StrCat(
      RewriteQuery::kModPagespeed, RewriteOptions::kStickyQueryParameters));
  StringPieceVector exclusions;
  exclusions.push_back(old_option_name);
  exclusions.push_back(new_option_name);
  bool result = false;
  if (set_cookies) {
    int64 expiration_time_ms = (server_context()->timer()->NowMs() +
                                options_->option_cookies_duration_ms());
    result = response_headers->SetQueryParamsAsCookies(
        gurl, pagespeed_query_params_, exclusions, expiration_time_ms);
  } else /* ASSERT: clear_cookies == true */ {
    result = response_headers->ClearOptionCookies(
        gurl, pagespeed_option_cookies_, exclusions);
  }
  if (result) {
    response_headers->ComputeCaching();
  }

  return result;
}

bool RewriteDriver::LookupMetadataForOutputResource(
    StringPiece url, GoogleString* error_out,
    RewriteContext::CacheLookupResultCallback* callback) {
  RewriteFilter* filter = nullptr;
  GoogleUrl gurl(url);

  if (!gurl.IsWebValid()) {
    *error_out = "Unable to parse URL.";
    return false;
  }

  // The setup is different depending on if url is .pagespeed. resource or an
  // in-place rewritten one.
  bool is_pagespeed_resource = server_context_->IsPagespeedResource(gurl);

  SetBaseUrlForFetch(gurl.Spec());
  OutputResourcePtr output_resource;

  if (is_pagespeed_resource) {
    output_resource.reset(DecodeOutputResource(gurl, &filter));
  } else {
    StringPiece base = gurl.AllExceptLeaf();
    ResourceNamer namer;
    output_resource.reset(
        new OutputResource(this, base, base, base, namer, kRewrittenResource));
  }

  if (output_resource.get() == nullptr ||
      (filter == nullptr && is_pagespeed_resource)) {
    *error_out = "Unable to decode resource.";
    return false;
  }

  std::unique_ptr<RewriteContext> context;
  if (is_pagespeed_resource) {
    context.reset(filter->MakeRewriteContext());
  } else {
    context = std::make_unique<InPlaceRewriteContext>(this, gurl.Spec());
  }

  return RewriteContext::LookupMetadataForOutputResourceImpl(
      output_resource, gurl, context.release(), this, error_out, callback);
}

void RewriteDriver::RunTasksOnRequestThread() {
  // Note that we hold no locks when we make the decision about whether to
  // add rewrite tasks on the scheduler_sequence_, so RunTasksOnRequestThread
  // can only be called prior to running tasks.
  CHECK(!executing_rewrite_tasks_.value());
  scheduler_sequence_.reset(scheduler_->NewSequence());
}

// ForwardToSequence requires the caller to hold the scheduler mutex and does
// not acquire it. This method's declaration states that requirement, but the
// analyzer cannot relate rewrite_mutex() to the scheduler_->mutex() form
// through the indirection of scheduler_sequence_.
void RewriteDriver::SwitchToQueuedWorkerPool() NO_THREAD_SAFETY_ANALYSIS {
  scheduler_sequence_->ForwardToSequence(rewrite_worker_);
}

void RewriteDriver::CleanupRequestThread() {
  ScopedMutex lock(rewrite_mutex());
  scheduler_sequence_.reset();
}

Sequence* RewriteDriver::rewrite_worker() {
  if (scheduler_sequence_.get() == nullptr) {
    return rewrite_worker_;
  }
  return scheduler_sequence_.get();
}

void RewriteDriver::SetIsAmpDocument(bool is_amp) {
  if (is_amp) {
    DisableFiltersInjectingScripts(early_pre_render_filters_);
    DisableFiltersInjectingScripts(pre_render_filters_);
    HtmlParse::DisableFiltersInjectingScripts();
  }
  is_amp_ = is_amp;
  set_buffer_events(false);
}

void RewriteDriver::ClearCspPolicies() {
  csp_context_versions_.clear();
  csp_context_versions_.push_back(std::make_unique<CspContext>());
  csp_context_snapshot_.store(csp_context_versions_.back().get(),
                              std::memory_order_release);
}

void RewriteDriver::AddCspPolicy(std::unique_ptr<CspPolicy> policy) {
  if (policy == nullptr) {
    return;
  }
  // The policies all have to agree, so the ones past the limit can't just be
  // ignored: one that permits nothing stands in for them. Its base-uri makes us
  // give up on <base> (see ScanFilter), as we can't tell whether the browser
  // would honor it. The same goes for a policy that takes the document past
  // its limit of source expressions, as the check of one URL may walk them all.
  const CspContext& current = *csp_context_versions_.back();
  const size_t num_policies = current.policies_size();
  if (num_policies > kMaxCspPolicies) {
    return;
  }
  if (num_policies == kMaxCspPolicies ||
      current.NumSourceExpressions() + policy->NumSourceExpressions() >
          kMaxCspSourceExpressions) {
    policy = CspPolicy::Parse("default-src 'none'; base-uri 'self'");
  }
  // Copy-on-write: rewrite threads may be reading the current version
  // concurrently, so a published version is never mutated in place.
  // Copying shares the (immutable) policies rather than duplicating
  // them.
  auto new_version =
      std::make_unique<CspContext>(*csp_context_versions_.back());
  new_version->AddPolicy(std::move(policy));
  csp_context_versions_.push_back(std::move(new_version));
  csp_context_snapshot_.store(csp_context_versions_.back().get(),
                              std::memory_order_release);
}

bool RewriteDriver::IsLoadPermittedByCsp(const GoogleUrl& url,
                                         CspDirective role) {
  const CspContext& csp_context = content_security_policy();
  if (csp_context.empty()) {
    return true;
  }

  // A check may compare the URL with every source expression, so it counts
  // that many against the document's budget. Past the budget the answer is the
  // safe one: not permitted, which leaves the URL as written.
  if (!page_work_budget_.TakeCspSourceMatches(
          csp_context.NumSourceExpressions())) {
    return false;
  }

  return csp_context.CanLoadUrl(role, google_url(), url);
}

bool RewriteDriver::IsLoadPermittedByCsp(const GoogleUrl& url, InputRole role) {
  switch (role) {
    case InputRole::kScript:
      return IsLoadPermittedByCsp(url, CspDirective::kScriptSrc);
    case InputRole::kStyle:
      return IsLoadPermittedByCsp(url, CspDirective::kStyleSrc);
    case InputRole::kImg:
      return IsLoadPermittedByCsp(url, CspDirective::kImgSrc);
    case InputRole::kUnknown:
      // Weird type, not sure what policy to check.
      return content_security_policy().empty();
    case InputRole::kReconstruction:
      // All OK.
      return true;
  }
  LOG(DFATAL) << "Weird input as role= to IsLoadPermittedByCsp";
  return false;
}

}  // namespace net_instaweb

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

#include "pagespeed/system/system_server_context.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>
#include <system_error>
#include <utility>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "net/instaweb/http/public/url_async_fetcher_stats.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/split_statistics.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/statistics_logger.h"
#include "pagespeed/system/add_headers_fetcher.h"
#include "pagespeed/system/admin_path_shortener.h"
#include "pagespeed/system/cache_flush_file.h"
#include "pagespeed/system/loopback_route_fetcher.h"
#include "pagespeed/system/operator_policy.h"
#include "pagespeed/system/system_cache_path.h"
#include "pagespeed/system/system_caches.h"
#include "pagespeed/system/system_request_context.h"
#include "pagespeed/system/system_rewrite_driver_factory.h"
#include "pagespeed/system/system_rewrite_options.h"

namespace net_instaweb {

class PurgeSet;

namespace {

const char kHtmlRewriteTimeUsHistogram[] = "Html Time us Histogram";
// Most pages take well under a millisecond and a few take much longer, so
// the histogram's buckets are two significant digits wide, up to 10^7
// microseconds (10 seconds).
const int kHtmlRewriteTimeUsMaxPowerOfTen = 7;
const char kLocalFetcherStatsPrefix[] = "http";
const char kCacheFlushCount[] = "cache_flush_count";
const char kPurgesBlocked[] = "purges_blocked";
const char kCacheFlushTimestampMs[] = "cache_flush_timestamp_ms";
const char kStatistics404Count[] = "statistics_404_count";

int64 NextCreationIndex() {
  static std::atomic<int64> next_index{0};
  return next_index.fetch_add(1, std::memory_order_relaxed);
}

}  // namespace

SystemServerContext::SystemServerContext(RewriteDriverFactory* factory,
                                         StringPiece hostname, int port)
    : ServerContext(factory),
      initialized_(false),
      use_per_vhost_statistics_(false),
      cache_flush_mutex_(thread_system()->NewMutex()),
      last_cache_flush_check_sec_(0),
      last_seen_cache_flush_timestamp_ms_(0),
      cache_flush_count_(nullptr),         // Lazy-initialized under mutex.
      cache_flush_timestamp_ms_(nullptr),  // Lazy-initialized under mutex.
      html_rewrite_time_us_histogram_(nullptr),
      local_statistics_(nullptr),
      hostname_identifier_(StrCat(hostname, ":", IntegerToString(port))),
      display_host_(port == 0 ? GoogleString(hostname)
                              : StrCat(hostname, ":", IntegerToString(port))),
      creation_index_(NextCreationIndex()),
      system_caches_(nullptr),
      cache_path_(nullptr) {
  global_system_rewrite_options()->set_description(hostname_identifier_);
}

SystemServerContext::~SystemServerContext() {
  if (cache_path_ != nullptr) {
    cache_path_->RemoveServerContext(this);
  }
}

void SystemServerContext::SetCachePath(SystemCachePath* cache_path) {
  DCHECK(cache_path_ == nullptr);
  cache_path_ = cache_path;
  cache_path->AddServerContext(this);
}

// If we haven't checked the timestamp of $FILE_PREFIX/cache.flush in the past
// cache_flush_poll_interval_sec_ seconds do so, and if the timestamp has
// expired then update the cache_invalidation_timestamp in global_options,
// thus flushing the cache.
void SystemServerContext::FlushCacheIfNecessary() {
  if (global_system_rewrite_options()->enable_cache_purge()) {
    if (cache_path_ != nullptr) {
      cache_path_->FlushCacheIfNecessary();
    }
  } else {
    CheckLegacyGlobalCacheFlushFile();
  }

  // Advance the statistics log on a wall-clock cadence that does not depend
  // on this request having driven an HTML rewrite or a pagespeed-resource
  // fetch. Those are the only paths that otherwise tick the console log, so
  // under pass-through/static/cached traffic the log never grows and the
  // /pagespeed_admin Graphs page flatlines even though the live Statistics
  // counters keep moving. This hook runs on every request across all ports
  // (nginx, Apache, IIS); the tick is internally throttled to
  // StatisticsLoggingIntervalMs via a non-blocking TryLock on the logger's
  // own timestamp mutex, so on all but ~one request per interval it is a
  // cheap no-op and can neither block nor contend with the cache-flush
  // mutex above.
  statistics()->UpdateConsoleLogIfRequired();
}

void SystemServerContext::CheckLegacyGlobalCacheFlushFile() {
  int64 cache_flush_poll_interval_sec =
      global_system_rewrite_options()->cache_flush_poll_interval_sec();
  if (cache_flush_poll_interval_sec > 0) {
    int64 now_sec = timer()->NowMs() / Timer::kSecondMs;
    bool check_cache_file = false;
    {
      ScopedMutex lock(cache_flush_mutex_.get());
      if (cache_flush_count_ == nullptr) {
        cache_flush_count_ = statistics()->GetVariable(kCacheFlushCount);
      }
      if (cache_flush_timestamp_ms_ == nullptr) {
        cache_flush_timestamp_ms_ =
            statistics()->GetUpDownCounter(kCacheFlushTimestampMs);
      }
      // The statistic holds the last flush timestamp any server context
      // sharing these statistics applied: this site's other processes, but
      // also, when statistics are not kept per virtual host (the Apache
      // default), hosts that watch a different cache.flush. So a change is
      // only a hint that a flush happened: read this context's own file now
      // instead of waiting for the poll interval. Adopting the statistic's
      // value itself would apply another host's flush, and only in the
      // processes that served a request while it was there, so the
      // processes of one site would end up with different options
      // signatures (and property-cache keys) for good.
      int64 shared_timestamp_ms = cache_flush_timestamp_ms_->Get();
      if ((now_sec >=
           (last_cache_flush_check_sec_ + cache_flush_poll_interval_sec)) ||
          (shared_timestamp_ms != last_seen_cache_flush_timestamp_ms_)) {
        last_cache_flush_check_sec_ = now_sec;
        last_seen_cache_flush_timestamp_ms_ = shared_timestamp_ms;
        check_cache_file = true;
      }
    }

    if (check_cache_file) {
      const GoogleString cache_flush_filename =
          FlushFile(global_system_rewrite_options()->cache_flush_settings());
      int64 cache_flush_timestamp_sec;
      NullMessageHandler null_handler;
      if (file_system()->Mtime(cache_flush_filename, &cache_flush_timestamp_sec,
                               &null_handler)) {
        int64 timestamp_ms = cache_flush_timestamp_sec * Timer::kSecondMs;

        bool flushed = UpdateCacheFlushTimestampMs(timestamp_ms);

        // The multiple child processes each must independently
        // discover a fresh cache.flush and update the options. However,
        // as shown in
        //     http://github.com/apache/incubator-pagespeed-mod/issues/568
        // we should only bump the flush-count and print a warning to
        // the log once per new timestamp.
        if (flushed && (timestamp_ms !=
                        cache_flush_timestamp_ms_->SetReturningPreviousValue(
                            timestamp_ms))) {
          int count = cache_flush_count_->Add(1);
          message_handler()->Message(kWarning, "Cache Flush %d", count);
        }
      }
    }
  }
}

PurgeVerdict SystemServerContext::JudgePurge(
    PurgeWay way, bool whole, bool server_wide_console,
    const RewriteOptions* request_options, bool request_is_local,
    const std::vector<SystemServerContext*>& url_sites) {
  const SystemRewriteOptions* site = global_system_rewrite_options();
  PurgeFacts facts;
  facts.way = way;
  facts.whole = whole;
  facts.server_wide_console = server_wide_console;
  facts.site = site->block_purges();
  facts.global = server_wide_block_purges_.value_or(facts.site);
  if (request_options != nullptr) {
    // Holds the site's value where no directory sets one of its own.
    facts.directory =
        SystemRewriteOptions::DynamicCast(request_options)->block_purges();
  }
  if (whole) {
    facts.reaches_other_sites = cache_path_may_be_shared_;
    if (cache_path_ != nullptr) {
      cache_path_->FindOtherSites(this, way, &facts.reaches_other_sites,
                                  &facts.other_site_refuses);
    }
  }
  if (server_wide_console && !whole) {
    facts.url_sites.push_back(facts.site);
    for (SystemServerContext* url_site : url_sites) {
      facts.url_sites.push_back(
          url_site->global_system_rewrite_options()->block_purges());
    }
  }
  facts.console_is_public = site->public_admin_access();
  facts.request_is_local = request_is_local;
  return DecidePurge(facts);
}

void SystemServerContext::NoteBlockedPurge(PurgeVerdict verdict) {
  statistics()->GetVariable(kPurgesBlocked)->Add(1);
  int count;
  {
    const int64 now_ms = timer()->NowMs();
    std::lock_guard<std::mutex> lock(blocked_purges_mutex_);
    BlockedPurges& blocked = blocked_purges_[verdict];
    ++blocked.unlogged;
    if (blocked.last_logged_ms != 0 &&
        now_ms - blocked.last_logged_ms < Timer::kMinuteMs) {
      return;
    }
    blocked.last_logged_ms = now_ms;
    count = blocked.unlogged;
    blocked.unlogged = 0;
  }
  message_handler()->Message(
      kWarning, "Refused %d %s for %s: %s", count,
      count == 1 ? "purge" : "purges", hostname_identifier().c_str(),
      verdict == PurgeVerdict::kPublicConsole
          ? "the console is public, so it purges only for this server itself "
            "(BlockPurges none allows everyone)"
          : StrCat(SystemRewriteOptions::kBlockPurges, " (",
                   PurgeVerdictName(verdict), ")")
                .c_str());
}

void SystemServerContext::PurgeMethodRequest(
    StringPiece url, const RewriteOptions* request_options, AsyncFetch* fetch) {
  const PurgeVerdict verdict =
      JudgePurge(PurgeWay::kMethod, strings::EndsWith(url, "*"),
                 false /* server_wide_console */, request_options,
                 false /* request_is_local: not read for the method */);
  if (verdict == PurgeVerdict::kAllowed) {
    // A record that evicts another one raises the time before which the whole
    // cache counts as purged, so that takes the right to purge all of it.
    const bool may_evict =
        JudgePurge(PurgeWay::kMethod, true /* whole */,
                   false /* server_wide_console */, request_options,
                   false /* request_is_local */) == PurgeVerdict::kAllowed;
    admin_site_->Purge(url, cache_path_, fetch, may_evict,
                       HttpStatus::kUnavailable /* failed_status */,
                       nullptr /* system_caches */);
    return;
  }
  NoteBlockedPurge(verdict);
  ResponseHeaders* headers = fetch->response_headers();
  headers->SetStatusAndReason(HttpStatus::kForbidden);
  headers->Replace(HttpAttributes::kContentType, "text/plain");
  headers->Replace(HttpAttributes::kCacheControl, "no-store");
  fetch->Write(StrCat("Purge refused: ", SystemRewriteOptions::kBlockPurges,
                      " (", PurgeVerdictName(verdict), ")\n"),
               message_handler());
  fetch->Done(true);
}

void SystemServerContext::UpdateCachePurgeSet(
    const CopyOnWrite<PurgeSet>& purge_set) {
  global_options()->UpdateCachePurgeSet(purge_set);
  if (cache_flush_count_ == nullptr) {
    cache_flush_count_ = statistics()->GetVariable(kCacheFlushCount);
  }
  cache_flush_count_->Add(1);
}

bool SystemServerContext::UpdateCacheFlushTimestampMs(int64 timestamp_ms) {
  return global_options()->UpdateCacheInvalidationTimestampMs(timestamp_ms);
}

void SystemServerContext::AddHtmlRewriteTimeUs(int64 rewrite_time_us) {
  if (html_rewrite_time_us_histogram_ != nullptr) {
    html_rewrite_time_us_histogram_->Add(rewrite_time_us);
  }
}

SystemRewriteOptions* SystemServerContext::global_system_rewrite_options() {
  SystemRewriteOptions* out =
      dynamic_cast<SystemRewriteOptions*>(global_options());
  CHECK(out != nullptr);
  return out;
}

namespace {

// mod_pagespeed 2.1 has no license state: production use is free, so there is
// nothing to assert and the token machinery is gone. Releases before it read
// a token from <parent of FileCachePath>/pagespeed.license, so an upgraded
// install may still carry that file. It is ignored — never read, never
// deleted — and mentioned once per process at INFO so the operator knows it
// can go. Process-wide latch: Apache runs PostInitHook once per vhost and one
// line is enough.
std::atomic<bool> stale_license_file_noticed{false};

void NoticeStaleLicenseFileOnce(const GoogleString& file_cache_path,
                                MessageHandler* handler) {
  if (file_cache_path.empty() ||
      stale_license_file_noticed.load(std::memory_order_relaxed)) {
    return;
  }
  // Same derivation the old reader used: strip trailing separators, then take
  // the parent of the cache directory.
  GoogleString dir(file_cache_path);
  while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) {
    dir.pop_back();
  }
  const std::filesystem::path license_file =
      std::filesystem::path(dir).parent_path() / "pagespeed.license";
  std::error_code ec;
  if (!std::filesystem::exists(license_file, ec)) {
    return;
  }
  if (stale_license_file_noticed.exchange(true, std::memory_order_relaxed)) {
    return;
  }
  handler->Message(kInfo,
                   "%s: this file is no longer read since 2.1 and can be "
                   "removed",
                   license_file.string().c_str());
}

}  // namespace

void ResetStaleLicenseFileNoticeForTesting() {
  stale_license_file_noticed.store(false, std::memory_order_relaxed);
}

void SystemServerContext::PostInitHook() {
  ServerContext::PostInitHook();
  if (is_decoding_stub()) {
    // The stub decoding context exists only to back the shared decoding
    // driver: it runs on default options (no FileCachePath) and never
    // serves requests, so it gets no AdminSite.
    return;
  }
  admin_site_ = std::make_unique<AdminSite>(timer(), message_handler(),
                                            NewDaemonReader());
  NoticeStaleLicenseFileOnce(global_system_rewrite_options()->file_cache_path(),
                             message_handler());
}

void SystemServerContext::SetAdminSiteForTesting(
    std::unique_ptr<AdminSite> admin_site) {
  admin_site_ = std::move(admin_site);
}

DaemonReader* SystemServerContext::NewDaemonReader() {
  // No daemon transport by default; ports with a curl-based fetcher override.
  return nullptr;
}

void SystemServerContext::CreateLocalStatistics(
    Statistics* global_statistics, SystemRewriteDriverFactory* factory) {
  local_statistics_ = factory->AllocateAndInitSharedMemStatistics(
      true /* local */, hostname_identifier(),
      *global_system_rewrite_options());
  auto split_statistics = std::make_unique<SplitStatistics>(
      factory->thread_system(), local_statistics_, global_statistics);
  // The disk cache is one resource shared by every virtual host and its
  // counters are kept on the global object only; let this view read them.
  SystemCaches::MarkSharedStats(split_statistics.get());
  split_statistics_ = std::move(split_statistics);
  // local_statistics_ was ::InitStat'd by AllocateAndInitSharedMemStatistics,
  // but we need to take care of split_statistics_.
  factory->NonStaticInitStats(split_statistics_.get());
  StatisticsLogger* logger = split_statistics_->console_logger();
  if (logger != nullptr) {
    // The console draws its graphs from the log, next to the values of
    // split_statistics_.
    logger->set_statistics(split_statistics_.get());
  }
}

void SystemServerContext::InitStats(Statistics* statistics) {
  statistics->AddVariable(kCacheFlushCount);
  statistics->AddVariable(kPurgesBlocked);
  statistics->AddUpDownCounter(kCacheFlushTimestampMs);
  statistics->AddVariable(kStatistics404Count);
  Histogram* html_rewrite_time_us_histogram =
      statistics->AddHistogram(kHtmlRewriteTimeUsHistogram);
  html_rewrite_time_us_histogram->SetTwoDigitBuckets(
      kHtmlRewriteTimeUsMaxPowerOfTen);
  UrlAsyncFetcherStats::InitStats(kLocalFetcherStatsPrefix, statistics);
}

Variable* SystemServerContext::statistics_404_count() {
  return statistics()->GetVariable(kStatistics404Count);
}

void SystemServerContext::ChildInit(SystemRewriteDriverFactory* factory) {
  DCHECK(!initialized_);
  use_per_vhost_statistics_ = factory->use_per_vhost_statistics();
  if (!initialized_ && !global_options()->unplugged()) {
    initialized_ = true;
    system_caches_ = factory->caches();
    set_lock_manager(
        factory->caches()->GetLockManager(global_system_rewrite_options()));
    UrlAsyncFetcher* fetcher =
        factory->GetFetcher(global_system_rewrite_options());
    set_default_system_fetcher(fetcher);

    if (split_statistics_.get() != nullptr) {
      // Readjust the SHM stuff for the new process
      local_statistics_->Init(false, message_handler());

      // Create local stats for the ServerContext, and fill in its
      // statistics() and rewrite_stats() using them; if we didn't do this here
      // they would get set to the factory's by the InitServerContext call
      // below.
      set_statistics(split_statistics_.get());
      local_rewrite_stats_ = std::make_unique<RewriteStats>(
          factory->HasWaveforms(), split_statistics_.get(),
          factory->thread_system(), factory->timer());
      set_rewrite_stats(local_rewrite_stats_.get());

      // In case of gzip fetching, we will have the UrlAsyncFetcherStats take
      // care of decompression rather than the original fetcher, so we get
      // correct numbers for bytes fetched.
      bool fetch_with_gzip = global_system_rewrite_options()->fetch_with_gzip();
      if (fetch_with_gzip) {
        fetcher->set_fetch_with_gzip(false);
      }
      stats_fetcher_ = std::make_unique<UrlAsyncFetcherStats>(
          kLocalFetcherStatsPrefix, fetcher, factory->timer(),
          split_statistics_.get());
      if (fetch_with_gzip) {
        stats_fetcher_->set_fetch_with_gzip(true);
      }
      set_default_system_fetcher(stats_fetcher_.get());
    }

    // To allow Flush to come in while multiple threads might be
    // referencing the signature, we must be able to mutate the
    // timestamp and signature atomically.  RewriteOptions supports
    // an optional read/writer lock for this purpose.
    global_options()->set_cache_invalidation_timestamp_mutex(
        thread_system()->NewRWLock());
    factory->InitServerContext(this);

    html_rewrite_time_us_histogram_ =
        statistics()->GetHistogram(kHtmlRewriteTimeUsHistogram);
    // Resolved once, so counting a page is plain increments.  No engine,
    // optimizer or response copy is involved.
    if (global_options()->agent_class_counters()) {
      agent_class_counters_ =
          std::make_unique<const DaemonHtmlAgentClassCounters>(statistics());
      daemon_html_latency_histograms_ =
          std::make_unique<const DaemonHtmlLatencyHistograms>(statistics());
    }
    // Only a server type that verifies Web Bot Auth builds the service; on
    // the others the WebBotAuth* options stay inert.
    const SystemRewriteOptions* system_options =
        global_system_rewrite_options();
    if (factory->SupportsWebBotAuth() && system_options->web_bot_auth()) {
      WebBotAuthServiceConfig config;
      config.telemetry = system_options->web_bot_auth_telemetry();
      config.accept_unknown_signers =
          system_options->web_bot_auth_accept_unknown_signers();
      config.verified_bots = system_options->web_bot_auth_verified_bots();
      config.key_directory_file =
          system_options->web_bot_auth_key_directory_file();
      config.key_directory_url =
          system_options->web_bot_auth_key_directory_url();
      config.key_directory_allowlist =
          system_options->web_bot_auth_key_directory_allowlist();
      config.directory_host = system_options->web_bot_auth_directory_host();
      web_bot_auth_service_ = std::make_unique<const WebBotAuthService>(
          config, file_system(), factory->timer(), message_handler(),
          metadata_cache(), statistics());
    }
  }
}

void SystemServerContext::ApplySessionFetchers(const RequestContextPtr& request,
                                               RewriteDriver* driver) {
  const SystemRewriteOptions* conf =
      SystemRewriteOptions::DynamicCast(driver->options());
  CHECK(conf != nullptr);

  SystemRequestContext* system_request =
      SystemRequestContext::DynamicCast(request.get());
  if (system_request == nullptr) {
    return;  // decoding_driver has a null RequestContext.
  }

  // Note that these fetchers are applied in the opposite order of how they are
  // added: the last one added here is the first one applied and vice versa.
  //
  // Currently, we want AddHeadersFetcher running first, then
  // LoopbackRouteFetcher (and then the base fetcher).
  SystemRewriteOptions* options = global_system_rewrite_options();
  if (!options->disable_loopback_routing() && !options->slurping_enabled() &&
      !options->test_proxy()) {
    // Note the port here is our port, not from the request, since
    // LoopbackRouteFetcher may decide we should be talking to ourselves.
    driver->SetSessionFetcher(new LoopbackRouteFetcher(
        driver->options(), system_request->local_ip(),
        system_request->local_port(), system_request->local_scheme(),
        driver->async_fetcher()));
  }

  if (driver->options()->num_custom_fetch_headers() > 0) {
    driver->SetSessionFetcher(
        new AddHeadersFetcher(driver->options(), driver->async_fetcher()));
  }
}

void SystemServerContext::CollapseConfigOverlaysAndComputeSignatures() {
  ComputeSignature(global_system_rewrite_options());
}

// Handler which serves PSOL console.
void SystemServerContext::ConsoleHandler(const SystemRewriteOptions& options,
                                         AdminSite::AdminSource source,
                                         const QueryParams& query_params,
                                         AsyncFetch* fetch) {
  admin_site_->ConsoleHandler(*global_system_rewrite_options(), options, source,
                              query_params, fetch, statistics());
}

void SystemServerContext::StatisticsHandler(const RewriteOptions& options,
                                            bool is_global_request,
                                            AdminSite::AdminSource source,
                                            AsyncFetch* fetch) {
  if (!use_per_vhost_statistics_) {
    is_global_request = true;
  }
  Statistics* stats =
      is_global_request ? factory()->statistics() : statistics();
  // A public console sees no internal host name.
  const bool public_admin =
      global_system_rewrite_options()->public_admin_access();
  admin_site_->StatisticsHandler(
      options, source, fetch, stats, is_global_request,
      public_admin ? MaskInternalHostPort(display_host()) : display_host());
}

void SystemServerContext::ConsoleJsonHandler(const QueryParams& params,
                                             AsyncFetch* fetch) {
  admin_site_->ConsoleJsonHandler(params, fetch, statistics());
}

void SystemServerContext::PrintHistograms(bool is_global_request,
                                          AdminSite::AdminSource source,
                                          AsyncFetch* fetch) {
  Statistics* stats =
      is_global_request ? factory()->statistics() : statistics();
  QueryParams no_params;
  admin_site_->PrintHistograms(source, no_params, fetch, stats);
}

void SystemServerContext::PrintCaches(bool is_global,
                                      AdminSite::AdminSource source,
                                      const GoogleUrl& stripped_gurl,
                                      const QueryParams& query_params,
                                      const RewriteOptions* options,
                                      AsyncFetch* fetch) {
  admin_site_->PrintCaches(
      is_global, source, stripped_gurl, query_params, options, cache_path(),
      fetch, system_caches_, filesystem_metadata_cache(), http_cache(),
      metadata_cache(), page_property_cache(), this,
      global_system_rewrite_options()->public_admin_access(),
      false /* request_is_local */);
}

void SystemServerContext::PrintConfig(AdminSite::AdminSource source,
                                      AsyncFetch* fetch) {
  admin_site_->PrintConfig(
      source, fetch, *global_system_rewrite_options(),
      *global_system_rewrite_options(), false, display_host(),
      use_per_vhost_statistics_, server_type(),
      global_system_rewrite_options()->public_admin_access());
}

void SystemServerContext::MessageHistoryHandler(const RewriteOptions& options,
                                                AdminSite::AdminSource source,
                                                const QueryParams& query_params,
                                                AsyncFetch* fetch) {
  admin_site_->MessageHistoryHandler(
      options, source, query_params, fetch,
      global_system_rewrite_options()->public_admin_access());
}

void SystemServerContext::AdminPage(bool is_global,
                                    const GoogleUrl& stripped_gurl,
                                    const QueryParams& query_params,
                                    const RewriteOptions* options,
                                    AsyncFetch* fetch, StringPiece request_body,
                                    StringPiece own_serve_host,
                                    bool request_is_local) {
  Statistics* stats = is_global ? factory()->statistics() : statistics();
  admin_site_->AdminPage(is_global, stripped_gurl, query_params, options,
                         cache_path(), fetch, system_caches_,
                         filesystem_metadata_cache(), http_cache(),
                         metadata_cache(), page_property_cache(), this, stats,
                         stats, global_system_rewrite_options(), request_body,
                         own_serve_host, request_is_local);
}

void SystemServerContext::StatisticsPage(bool is_global,
                                         const QueryParams& query_params,
                                         const RewriteOptions* options,
                                         AsyncFetch* fetch) {
  Statistics* stats = is_global ? factory()->statistics() : statistics();
  admin_site_->StatisticsPage(is_global, query_params, options, fetch,
                              system_caches_, filesystem_metadata_cache(),
                              http_cache(), metadata_cache(),
                              page_property_cache(), this, stats, stats,
                              global_system_rewrite_options());
}

}  // namespace net_instaweb

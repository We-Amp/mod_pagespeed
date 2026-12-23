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

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_REWRITE_STATS_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_REWRITE_STATS_H_

#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/thread_system.h"

namespace net_instaweb {

class Timer;
class Waveform;

// Collects a few specific statistics variables related to Rewriting.
class RewriteStats {
 public:
  static const char kNumCacheControlRewritableResources[];
  static const char kNumCacheControlNotRewritableResources[];
  static const char kNumResourceFetchSuccesses[];
  static const char kNumResourceFetchFailures[];
  // Fetches of the original of a requested rewritten (.pagespeed.) URL that the
  // origin answered with 404 or 410. Such a fetch completed, so it is also in
  // kNumResourceFetchSuccesses.
  static const char kNumResourceFetchesOriginalGone[];
  static const char kResourceUrlDomainAcceptances[];
  static const char kResourceUrlDomainRejections[];
  static const char kCspBlockedRewrites[];

  // Variable tracking number of downstream cache purges issued.
  static const char kDownstreamCachePurgeAttempts[];
  // Variable tracking number of downstream cache purges that were
  // successful (200s).
  static const char kSuccessfulDownstreamCachePurges[];
  // Sizes of optimized responses this server sent, one pair per type: the
  // uncompressed size of what each response was made from, and the
  // uncompressed size of the optimized body.  They grow each time such a
  // response is sent, from the cache as well, unlike the totals the filters
  // keep, which grow once when a resource is optimized.  The difference of a
  // pair is what was saved; it can be negative.
  static const char kImageServedOriginalBytes[];
  static const char kImageServedOptimizedBytes[];
  static const char kCssServedOriginalBytes[];
  static const char kCssServedOptimizedBytes[];
  static const char kJavascriptServedOriginalBytes[];
  static const char kJavascriptServedOptimizedBytes[];
  static const char kIproDaemonServedImageOriginalBytes[];
  static const char kIproDaemonServedImageOptimizedBytes[];
  static const char kIproDaemonServedCssOriginalBytes[];
  static const char kIproDaemonServedCssOptimizedBytes[];
  static const char kIproDaemonServedJsOriginalBytes[];
  static const char kIproDaemonServedJsOptimizedBytes[];

  // When this module's shared statistics were initialised, in epoch
  // milliseconds -- the time base every counter in the shared set counts
  // from.  Set once by the root process as it creates the shared segment
  // (before any child exists); read by the admin console to stamp "since"
  // on every headline number.  A deployment without shared statistics
  // leaves it at zero, which reads as "since restart".
  static const char kProcessStartMs[];
  // When the HTML cache latency histograms
  // (pagespeed/system/daemon_html_latency.h) started counting, in epoch
  // milliseconds: set with kProcessStartMs, by the same root process.
  static const char kDaemonHtmlLatencySinceMs[];

  RewriteStats(bool has_waveforms, Statistics* stats,
               ThreadSystem* thread_system, Timer* timer);
  ~RewriteStats();

  static void InitStats(Statistics* statistics);

  Variable* cached_output_hits() { return cached_output_hits_; }
  Variable* cached_output_missed_deadline() {
    return cached_output_missed_deadline_;
  }
  Variable* cached_output_misses() { return cached_output_misses_; }
  Variable* cached_resource_fetches() { return cached_resource_fetches_; }
  Variable* failed_filter_resource_fetches() {
    return failed_filter_resource_fetches_;
  }
  Variable* num_cache_control_rewritable_resources() {
    return num_cache_control_rewritable_resources_;
  }
  Variable* num_cache_control_not_rewritable_resources() {
    return num_cache_control_not_rewritable_resources_;
  }
  Variable* num_flushes() { return num_flushes_; }
  Variable* resource_404_count() { return resource_404_count_; }
  Variable* resource_url_domain_acceptances() {
    return resource_url_domain_acceptances_;
  }
  Variable* resource_url_domain_rejections() {
    return resource_url_domain_rejections_;
  }
  Variable* csp_blocked_rewrites() { return csp_blocked_rewrites_; }
  Variable* slurp_404_count() { return slurp_404_count_; }
  Variable* succeeded_filter_resource_fetches() {
    return succeeded_filter_resource_fetches_;
  }
  Variable* total_page_load_ms() { return total_page_load_ms_; }
  // Note: page_load_count is a misnomer, it is really beacon count.
  // TODO(sligocki): Rename to something more clear.
  Variable* page_load_count() { return page_load_count_; }
  // Number of beacon POSTs that arrived flagged as truncated: the client
  // overflowed its payload budget and dropped part of its data.
  Variable* beacon_overflow_count() { return beacon_overflow_count_; }
  Variable* fallback_responses_served() { return fallback_responses_served_; }

  Variable* num_proactively_freshen_user_facing_request() {
    return num_proactively_freshen_user_facing_request_;
  }

  Variable* fallback_responses_served_while_revalidate() {
    return fallback_responses_served_while_revalidate_;
  }

  Variable* num_conditional_refreshes() { return num_conditional_refreshes_; }

  Variable* ipro_served() { return ipro_served_; }
  Variable* ipro_not_in_cache() { return ipro_not_in_cache_; }
  Variable* ipro_not_rewritable() { return ipro_not_rewritable_; }

  // The daemon substrate's three serving outcomes; see the comment beside
  // their names in rewrite_stats.cc for why they are not the three above.
  // The refusal reasons DaemonHtmlCache counts one by one, each as
  // daemon_html_refused_<reason>, ending in nullptr.  These are the library's
  // closed set of reason names, plus no_lifetime_absent and
  // no_lifetime_no_cache, the engine's two parts of no_lifetime (counted
  // beside it, never instead of it); a name outside it goes to
  // daemon_html_refused_other.  The HTML cache engine reads the counters by
  // name (pagespeed/system/daemon_html_engine.h).
  static const char* const kDaemonHtmlRefusedReasons[];

  // The HTML cache engine (DaemonHtmlCache serve-variants): its counters,
  // and the reasons a Markdown request falls through, each counted as
  // daemon_markdown_fallthrough_<reason>.  Both nullptr-terminated.  The
  // reasons are the library's serve reasons (ps_html_serve_reason_name) in
  // its order, then the engine's own, then "other" for anything else.
  static const char* const kDaemonHtmlEngineCounters[];
  static const char* const kDaemonMarkdownFallthroughReasons[];
  // daemon_html_serve_gap_<code> for each, nullptr-terminated; and the
  // optimizer library's C API minor (0 = none loaded).
  static const char* const kDaemonHtmlServeGapCodes[];
  static const char kDaemonOptimizerApiMinor[];
  // The fall-throughs for the stored entry's own record (C API 1.15), both
  // bodies, and those of an HTML lookup in serve-cached-html, the library's
  // among them: daemon_html_fallthrough_<reason>, "other" for a reason with
  // no counter of its own.  nullptr-terminated.
  static const char* const kDaemonHtmlFallthroughReasons[];
  // serve-cached-html's shadow sample: the reasons a sampled request would
  // have fallen through for under scope all
  // (daemon_html_would_fallthrough_<reason>).
  static const char* const kDaemonHtmlWouldFallthroughReasons[];
  // The grace window (C API 1.18): why a lookup that found an entry past
  // its lifetime got no grace (daemon_html_grace_vetoed_<cause>).
  // nullptr-terminated.
  static const char* const kDaemonHtmlGraceVetoCauses[];

  Variable* ipro_daemon_served() { return ipro_daemon_served_; }
  Variable* ipro_daemon_served_original() {
    return ipro_daemon_served_original_;
  }
  Variable* ipro_daemon_fallthrough() { return ipro_daemon_fallthrough_; }

  // Per-content-class splits of served and fallthrough (not partition
  // members; see the comment beside their names in rewrite_stats.cc).
  Variable* ipro_daemon_served_css() { return ipro_daemon_served_css_; }
  Variable* ipro_daemon_served_js() { return ipro_daemon_served_js_; }
  Variable* ipro_daemon_served_image() { return ipro_daemon_served_image_; }
  Variable* ipro_daemon_served_other() { return ipro_daemon_served_other_; }
  Variable* ipro_daemon_fallthrough_css() {
    return ipro_daemon_fallthrough_css_;
  }
  Variable* ipro_daemon_fallthrough_js() { return ipro_daemon_fallthrough_js_; }
  Variable* ipro_daemon_fallthrough_image() {
    return ipro_daemon_fallthrough_image_;
  }
  // Per-type split of ipro_daemon_served_original; the four add up to it.
  Variable* ipro_daemon_served_original_css() {
    return ipro_daemon_served_original_css_;
  }
  Variable* ipro_daemon_served_original_js() {
    return ipro_daemon_served_original_js_;
  }
  Variable* ipro_daemon_served_original_image() {
    return ipro_daemon_served_original_image_;
  }
  Variable* ipro_daemon_served_original_other() {
    return ipro_daemon_served_original_other_;
  }

  // Worker re-notifies sent on fallback hits, and sends that FAILED.  NOT
  // partition members: every fallback hit is already counted in
  // ipro_daemon_served.  Only send outcomes move these two -- see the
  // comment beside their names in rewrite_stats.cc.
  Variable* ipro_daemon_fallback_notified() {
    return ipro_daemon_fallback_notified_;
  }
  Variable* ipro_daemon_fallback_notify_failed() {
    return ipro_daemon_fallback_notify_failed_;
  }

  // Origin-refreshed sentinels sent on age-expired variant fall-throughs,
  // and sends that FAILED.  NOT partition members either: every flagged
  // fall-through is already counted in ipro_daemon_fallthrough.  Only send
  // outcomes move these two -- see the comment beside their names in
  // rewrite_stats.cc.
  Variable* ipro_daemon_refresh_notified() {
    return ipro_daemon_refresh_notified_;
  }
  Variable* ipro_daemon_refresh_notify_failed() {
    return ipro_daemon_refresh_notify_failed_;
  }

  // Durable-original serves where no variant of any kind exists for the URL.
  // Not a partition member: each is already in ipro_daemon_served_original.
  Variable* ipro_daemon_served_original_only() {
    return ipro_daemon_served_original_only_;
  }

  // Notifications sent after serving a stored original whose optimized copy
  // has gone missing, or that has no variant at all (asks, not heals), and
  // sends that FAILED.  NOT partition members either: every such serve is
  // already counted in ipro_daemon_served_original.  Only send outcomes move
  // these two -- see the comment beside their names in rewrite_stats.cc.
  Variable* ipro_daemon_heal_notified() { return ipro_daemon_heal_notified_; }
  Variable* ipro_daemon_heal_notify_failed() {
    return ipro_daemon_heal_notify_failed_;
  }

  // Requests the optimizer-worker arms declined because they named no site:
  // nothing was read, written or sent for them.  Non-zero means a server
  // whose configuration gives a block no site, which should not happen.
  Variable* daemon_serve_declined_no_site() {
    return daemon_serve_declined_no_site_;
  }
  Variable* daemon_record_declined_no_site() {
    return daemon_record_declined_no_site_;
  }
  // Requests for a stored entry an admin purge covers, sent to the origin.
  // A purge of everything, and a URL purge after the purge set is full,
  // move every older entry of the cache path here once.
  Variable* ipro_daemon_fallthrough_purged() {
    return ipro_daemon_fallthrough_purged_;
  }
  // Requests that asked for a fresh or an untransformed answer and got the
  // usual one because of IgnoreClientDirectives.
  Variable* client_directives_ignored() { return client_directives_ignored_; }

  Variable* downstream_cache_purge_attempts() {
    return downstream_cache_purge_attempts_;
  }
  Variable* successful_downstream_cache_purges() {
    return successful_downstream_cache_purges_;
  }
  Variable* image_served_original_bytes() {
    return image_served_original_bytes_;
  }
  Variable* image_served_optimized_bytes() {
    return image_served_optimized_bytes_;
  }
  Variable* css_served_original_bytes() { return css_served_original_bytes_; }
  Variable* css_served_optimized_bytes() { return css_served_optimized_bytes_; }
  Variable* javascript_served_original_bytes() {
    return javascript_served_original_bytes_;
  }
  Variable* javascript_served_optimized_bytes() {
    return javascript_served_optimized_bytes_;
  }

  // The same two sizes for optimized responses answered from the optimizer's
  // cache, per type.  A family of its own: a request is answered either by
  // the module's own rewriting or from the optimizer's cache, never both, so
  // the two families never count one response twice and can be read apart.
  // Moved only by RecordDaemonServeCounters.
  Variable* ipro_daemon_served_image_original_bytes() {
    return ipro_daemon_served_image_original_bytes_;
  }
  Variable* ipro_daemon_served_image_optimized_bytes() {
    return ipro_daemon_served_image_optimized_bytes_;
  }
  Variable* ipro_daemon_served_css_original_bytes() {
    return ipro_daemon_served_css_original_bytes_;
  }
  Variable* ipro_daemon_served_css_optimized_bytes() {
    return ipro_daemon_served_css_optimized_bytes_;
  }
  Variable* ipro_daemon_served_js_original_bytes() {
    return ipro_daemon_served_js_original_bytes_;
  }
  Variable* ipro_daemon_served_js_optimized_bytes() {
    return ipro_daemon_served_js_optimized_bytes_;
  }

  Histogram* beacon_timings_ms_histogram() {
    return beacon_timings_ms_histogram_;
  }
  // Core Web Vitals reported by the add_instrumentation beacon.
  Histogram* beacon_lcp_ms_histogram() { return beacon_lcp_ms_histogram_; }
  // CLS in fixed-point milli-units: a CLS of 0.1 is recorded as 100.
  Histogram* beacon_cls_milli_histogram() {
    return beacon_cls_milli_histogram_;
  }
  Histogram* beacon_inp_ms_histogram() { return beacon_inp_ms_histogram_; }
  Histogram* beacon_ttfb_ms_histogram() { return beacon_ttfb_ms_histogram_; }
  // .pagespeed. resource latency in ms.
  Histogram* fetch_latency_histogram() { return fetch_latency_histogram_; }
  // HTML rewrite latency in ms.
  Histogram* rewrite_latency_histogram() { return rewrite_latency_histogram_; }
  Histogram* backend_latency_histogram() { return backend_latency_histogram_; }

  // Number of .pagespeed. resources fetched.
  TimedVariable* total_fetch_count() { return total_fetch_count_; }
  // Number of HTML pages rewritten.
  TimedVariable* total_rewrite_count() { return total_rewrite_count_; }

  // Returns a waveform object for recording the current thread-queue depth.
  // Note: for servers that don't support waveforms, null will be returned.
  Waveform* thread_queue_depth(RewriteDriverFactory::WorkerPoolCategory pool) {
    return thread_queue_depths_[pool].get();
  }

  TimedVariable* num_rewrites_executed() { return num_rewrites_executed_; }
  TimedVariable* num_rewrites_dropped() { return num_rewrites_dropped_; }

 private:
  Variable* cached_output_hits_;
  Variable* cached_output_missed_deadline_;
  Variable* cached_output_misses_;
  Variable* cached_resource_fetches_;
  Variable* failed_filter_resource_fetches_;
  Variable* num_cache_control_rewritable_resources_;
  Variable* num_cache_control_not_rewritable_resources_;
  Variable* num_flushes_;
  Variable* beacon_overflow_count_;
  Variable* page_load_count_;
  Variable* resource_404_count_;
  Variable* resource_url_domain_acceptances_;
  Variable* resource_url_domain_rejections_;
  Variable* csp_blocked_rewrites_;
  Variable* slurp_404_count_;
  Variable* succeeded_filter_resource_fetches_;
  Variable* total_page_load_ms_;
  Variable* fallback_responses_served_;
  Variable* num_proactively_freshen_user_facing_request_;
  Variable* fallback_responses_served_while_revalidate_;
  Variable* num_conditional_refreshes_;
  Variable* ipro_served_;
  Variable* ipro_not_in_cache_;
  Variable* ipro_not_rewritable_;
  Variable* ipro_daemon_served_;
  Variable* ipro_daemon_served_original_;
  Variable* ipro_daemon_fallthrough_;
  Variable* ipro_daemon_served_css_;
  Variable* ipro_daemon_served_js_;
  Variable* ipro_daemon_served_image_;
  Variable* ipro_daemon_served_other_;
  Variable* ipro_daemon_fallthrough_css_;
  Variable* ipro_daemon_fallthrough_js_;
  Variable* ipro_daemon_fallthrough_image_;
  Variable* ipro_daemon_served_original_css_;
  Variable* ipro_daemon_served_original_js_;
  Variable* ipro_daemon_served_original_image_;
  Variable* ipro_daemon_served_original_other_;
  Variable* ipro_daemon_fallback_notified_;
  Variable* ipro_daemon_fallback_notify_failed_;
  Variable* ipro_daemon_refresh_notified_;
  Variable* ipro_daemon_refresh_notify_failed_;
  Variable* ipro_daemon_served_original_only_;
  Variable* ipro_daemon_heal_notified_;
  Variable* ipro_daemon_heal_notify_failed_;
  Variable* daemon_serve_declined_no_site_;
  Variable* daemon_record_declined_no_site_;
  Variable* ipro_daemon_fallthrough_purged_;
  Variable* client_directives_ignored_;
  Variable* downstream_cache_purge_attempts_;
  Variable* successful_downstream_cache_purges_;
  Variable* image_served_original_bytes_;
  Variable* image_served_optimized_bytes_;
  Variable* css_served_original_bytes_;
  Variable* css_served_optimized_bytes_;
  Variable* javascript_served_original_bytes_;
  Variable* javascript_served_optimized_bytes_;
  Variable* ipro_daemon_served_image_original_bytes_;
  Variable* ipro_daemon_served_image_optimized_bytes_;
  Variable* ipro_daemon_served_css_original_bytes_;
  Variable* ipro_daemon_served_css_optimized_bytes_;
  Variable* ipro_daemon_served_js_original_bytes_;
  Variable* ipro_daemon_served_js_optimized_bytes_;

  Histogram* beacon_timings_ms_histogram_;
  Histogram* beacon_lcp_ms_histogram_;
  Histogram* beacon_cls_milli_histogram_;
  Histogram* beacon_inp_ms_histogram_;
  Histogram* beacon_ttfb_ms_histogram_;
  Histogram* fetch_latency_histogram_;
  Histogram* rewrite_latency_histogram_;
  Histogram* backend_latency_histogram_;

  TimedVariable* total_fetch_count_;
  TimedVariable* total_rewrite_count_;
  TimedVariable* num_rewrites_executed_;
  TimedVariable* num_rewrites_dropped_;

  std::vector<std::unique_ptr<Waveform>> thread_queue_depths_;

  RewriteStats(const RewriteStats&) = delete;
  RewriteStats& operator=(const RewriteStats&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_REWRITE_STATS_H_

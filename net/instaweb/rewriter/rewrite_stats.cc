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

#include "net/instaweb/rewriter/public/rewrite_stats.h"

#include <initializer_list>
#include <memory>

#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/waveform.h"

namespace net_instaweb {

namespace {

const char kCachedOutputMissedDeadline[] =
    "rewrite_cached_output_missed_deadline";
const char kCachedOutputHits[] = "rewrite_cached_output_hits";
const char kCachedOutputMisses[] = "rewrite_cached_output_misses";
const char kInstawebResource404Count[] = "resource_404_count";
const char kInstawebSlurp404Count[] = "slurp_404_count";
const char kResourceFetchesCached[] = "resource_fetches_cached";
const char kResourceFetchConstructSuccesses[] =
    "resource_fetch_construct_successes";
const char kResourceFetchConstructFailures[] =
    "resource_fetch_construct_failures";
const char kNumFlushes[] = "num_flushes";
const char kFallbackResponsesServed[] = "num_fallback_responses_served";
const char kProactivelyFreshenUserFacingRequest[] =
    "num_proactively_freshen_user_facing_request";
const char kFallbackResponsesServedWhileRevalidate[] =
    "num_fallback_responses_served_while_revalidate";
const char kNumConditionalRefreshes[] = "num_conditional_refreshes";

const char kIproServed[] = "ipro_served";
const char kIproNotInCache[] = "ipro_not_in_cache";
const char kIproNotRewritable[] = "ipro_not_rewritable";

// The daemon substrate's serving counters, and they are deliberately NOT the
// three above.  Those three partition the CLASSIC in-place path -- served
// from this module's own cache, missing from it, or not rewritable by it --
// and a substrate that never consults that cache would leave all three at
// zero however busy it was.  These three partition the other substrate's
// serves: an optimized variant handed back from the optimizer's shared
// cache, the stored ORIGINAL's bytes (no variant exists for the URL yet,
// which is every serve while the optimizer is down), or declined, in
// which case the request goes out by the plain (non-in-place) path exactly as
// if this module were not installed.  Their SUM is the number of in-place
// eligible requests on that substrate, which is what makes them continuous
// with the classic three rather than a parallel vocabulary.
// DaemonHtmlCache report-only.  evaluated = would_store + refused, plus any
// classify_failed.  would_store_no_notify and would_store_bytes are inside
// would_store; the refused_<reason> counters partition refused (but for
// refused_no_lifetime_absent and refused_no_lifetime_no_cache, the two parts
// of refused_no_lifetime).  would_store_agent_default is inside would_store:
// pages judged storable (not entries written) only through
// DaemonHtmlCacheAgentDefaultMaxAge, would_store_rule_fill likewise through a
// DaemonHtmlCachePolicy rule's default-max-age.  would_store_validators_only
// is inside would_store too: pages judged storable only with a lifetime of 0
// kept for their ETag or Last-Modified, with no caching header (never served,
// as the lookups are fresh-only; a default lifetime stores them).
// unavailable counts HTML responses no installed library could classify, and
// is not inside evaluated.
const char* const kDaemonHtmlCounters[] = {
    "daemon_html_evaluated",
    "daemon_html_would_store",
    "daemon_html_would_store_no_notify",
    "daemon_html_would_store_agent_default",
    "daemon_html_would_store_rule_fill",
    "daemon_html_would_store_validators_only",
    "daemon_html_would_store_bytes",
    "daemon_html_refused",
    "daemon_html_refused_other",
    "daemon_html_unavailable",
    "daemon_html_classify_failed",
    "daemon_html_log_dropped",
};

const char kIproDaemonServed[] = "ipro_daemon_served";
const char kIproDaemonServedOriginal[] = "ipro_daemon_served_original";
const char kIproDaemonFallthrough[] = "ipro_daemon_fallthrough";

// The per-class SPLITS of the served and fallthrough counters above --
// not new partition members: every count here is already inside its
// total.  served_<class>
// moves on the serve leg, from the served entry's stored content class
// (css, js, image, other; a served entry classed html has no split and
// stays only in the total).  fallthrough_<class> moves in the record arm,
// where the origin response's own Content-Type makes the class known for
// sure -- at the serve seam a cold key leaves the class unread.  A
// fall-through whose class is never learned (a HEAD request, an aborted
// response, a recorder that could not be built, a response the gate breaks
// on before classification) also stays only in the total, so each class
// sum can trail its total by exactly those.  The "not optimizable"
// remainder an operator sees is the fall-through total minus
// css+js+image.
const char kIproDaemonServedCss[] = "ipro_daemon_served_css";
const char kIproDaemonServedJs[] = "ipro_daemon_served_js";
const char kIproDaemonServedImage[] = "ipro_daemon_served_image";
const char kIproDaemonServedOther[] = "ipro_daemon_served_other";
const char kIproDaemonFallthroughCss[] = "ipro_daemon_fallthrough_css";
const char kIproDaemonFallthroughJs[] = "ipro_daemon_fallthrough_js";
const char kIproDaemonFallthroughImage[] = "ipro_daemon_fallthrough_image";

// The per-type split of ipro_daemon_served_original, by the stored entry's
// content class.  Unlike the served split above it is a partition of its
// total: a class that is not css, js or image (html included) counts as
// other, so the four always add up to ipro_daemon_served_original.
const char kIproDaemonServedOriginalCss[] = "ipro_daemon_served_original_css";
const char kIproDaemonServedOriginalJs[] = "ipro_daemon_served_original_js";
const char kIproDaemonServedOriginalImage[] =
    "ipro_daemon_served_original_image";
const char kIproDaemonServedOriginalOther[] =
    "ipro_daemon_served_original_other";

// NOT PART OF THE PARTITION ABOVE, and deliberately so.  This counts the
// worker re-notifies sent on FALLBACK HITS -- serves of a variant that is not
// the one the client's mask names on the viewport, density, Save-Data or
// format axes.  Every one of them is already inside `ipro_daemon_served` (a
// fallback hit IS a serve), so adding it to that sum would double-count.
// What it observes is the convergence mechanism itself: how often this
// substrate had to ask the worker for a variant the family did not hold.
const char kIproDaemonFallbackNotified[] = "ipro_daemon_fallback_notified";

// The failure half of the pair, and the pair is the point: a re-notify send
// is fire-and-forget, so without this counter a dead notify socket is
// indistinguishable from a quiet converged family -- both leave
// `ipro_daemon_fallback_notified` flat.  Only SEND OUTCOMES move these two:
// a suppressed re-notify (the Vary: Accept gate, an unnameable option
// context) moves neither, so suppression reads as both flat while fallback
// serves continue, and a delivery failure reads as this one climbing.
const char kIproDaemonFallbackNotifyFailed[] =
    "ipro_daemon_fallback_notify_failed";

// THE SECOND NOTIFICATION PAIR, and likewise NOT part of the partition: this
// counts origin-refreshed sentinels sent on AGE-EXPIRED VARIANT fall-throughs
// -- declines of a selected variant that aged past its effective freshness
// lifetime, the one fall-through the worker cannot recover from on its own
// because its processed-set dedup swallows the plain re-record notification.
// Every one of them is already inside `ipro_daemon_fallthrough`.
// What it observes is the heal: how often this substrate asked the worker to
// purge a stale variant set and rebuild from the re-fetched original.
const char kIproDaemonRefreshNotified[] = "ipro_daemon_refresh_notified";

// The failure half, on the same terms as the fallback pair: only SEND
// OUTCOMES move these two, so a suppression (an unflagged fall-through, an
// unnameable option context) reads as both flat while fall-throughs
// continue, and a dead notify socket reads as this one climbing.
const char kIproDaemonRefreshNotifyFailed[] =
    "ipro_daemon_refresh_notify_failed";

// Durable-original serves where the cache holds no variant of any kind for
// the URL.  Every one is already inside `ipro_daemon_served_original`.  A
// count that keeps climbing while the optimizer worker is healthy means the
// worker is not producing variants for those URLs.
// A stylesheet or script is counted once per URL per window per process (only
// on the request that does the gzip look), while an image is counted on every
// serve.
const char kIproDaemonServedOriginalOnly[] = "ipro_daemon_served_original_only";

// THE THIRD NOTIFICATION PAIR, and likewise NOT part of the partition: this
// counts notifications sent after the substrate served a stored original and
// either found that the optimized copy the optimizer had written for a
// stylesheet or script is gone while its compressed copies remain, or found
// no variant of any kind in the cache (an original recorded while the worker
// was down, images included).  Every one of those serves is already inside
// `ipro_daemon_served_original`.  It
// counts ASKS, not heals: how often this server asked for a copy to be made
// again.  It keeps climbing, about once per URL per window, for an original
// the worker never turns into a variant (for example content with nothing to
// gain), and it keeps climbing -- about once per URL per window per
// process -- for a URL whose copy the optimizer does not write back, for
// instance because its content type was switched off after the compressed
// copies were stored.
const char kIproDaemonHealNotified[] = "ipro_daemon_heal_notified";

// The failure half, on the same terms as the two pairs above: only SEND
// OUTCOMES move these two, so a dead notify socket reads as this one
// climbing.
const char kIproDaemonHealNotifyFailed[] = "ipro_daemon_heal_notify_failed";

// Requests the optimizer-worker arms declined for naming no site.
const char kDaemonServeDeclinedNoSite[] = "daemon_serve_declined_no_site";
const char kDaemonRecordDeclinedNoSite[] = "daemon_record_declined_no_site";
// A failed read of a site's purge time beside the optimizer's cache by the
// file purge fence: the site's stored files are not served until a read
// succeeds (DaemonFilePurgeFence::kEpochReadFailed).
const char kIproDaemonPurgeEpochReadFailed[] =
    "ipro_daemon_purge_epoch_read_failed";
// Requests for a stored entry that an admin purge covers (the fall-through
// reason "purged"): sent to the origin and stored again.  Already inside
// `ipro_daemon_fallthrough`.
const char kIproDaemonFallthroughPurged[] = "ipro_daemon_fallthrough_purged";
// Requests whose reload or no-transform IgnoreClientDirectives left without
// effect, where honouring it would have given another answer.
const char kClientDirectivesIgnored[] = "client_directives_ignored";

const char* kWaveFormCounters[RewriteDriverFactory::kNumWorkerPools] = {
    "html-worker-queue-depth", "rewrite-worker-queue-depth",
    "low-priority-worked-queue-depth"};

// Variables for the beacon to increment.  These are currently handled in
// mod_pagespeed_handler on apache.  The average load time in milliseconds is
// total_page_load_ms / page_load_count.  Note that these are not updated
// together atomically, so you might get a slightly bogus value.
//
// We also keep a histogram, kBeaconTimingsMsHistogram of these.
const char kTotalPageLoadMs[] = "total_page_load_ms";
const char kPageLoadCount[] = "page_load_count";
const char kBeaconOverflowCount[] = "beacon_overflow_count";

const int kNumWaveformSamples = 200;

// Histogram names.
const char kBeaconTimingsMsHistogram[] = "Beacon Reported Load Time (ms)";
// Core Web Vitals histograms fed by the add_instrumentation beacon.  CLS is
// reported in fixed-point milli-units (a CLS of 0.1 arrives as 100) so it
// stays an integer end-to-end.
const char kBeaconLcpMsHistogram[] = "Beacon Reported LCP (ms)";
const char kBeaconClsMilliHistogram[] = "Beacon Reported CLS (milli-units)";
const char kBeaconInpMsHistogram[] = "Beacon Reported INP (ms)";
const char kBeaconTtfbMsHistogram[] = "Beacon Reported TTFB (ms)";
const char kFetchLatencyHistogram[] = "Pagespeed Resource Latency Histogram";
const char kRewriteLatencyHistogram[] = "Rewrite Latency Histogram";
const char kBackendLatencyHistogram[] =
    "Backend Fetch First Byte Latency Histogram";

// The histograms above use two-significant-digit buckets
// (Histogram::SetTwoDigitBuckets): one unit wide below 100, then never wider
// than a tenth of their lower bound. The millisecond ones go up to 10^6 ms
// (about 17 minutes), which covers every beacon value accepted (at most 10
// minutes, see server_context.cc) and any realistic fetch or rewrite. CLS
// arrives in milli-units and is accepted up to 100000, so it gets the same
// upper bound: values below 100 (a CLS under 0.1) keep a bucket of their own
// and the 0.1 and 0.25 thresholds are bucket edges. Negative values, which a
// clock going backwards can produce for the latencies, land in the bottom
// catcher bucket and still count towards the minimum.
const int kMsHistogramMaxPowerOfTen = 6;
const int kClsMilliHistogramMaxPowerOfTen = 6;
// The HTML cache latency histograms, in microseconds: up to 10^7 (10 s), as
// kDaemonHtmlLatencyMaxPowerOfTen (daemon_html_latency_test checks the
// layout).
const int kLatencyUsHistogramMaxPowerOfTen = 7;

// TimedVariable names.
const char kTotalFetchCount[] = "total_fetch_count";
const char kTotalRewriteCount[] = "total_rewrite_count";
const char kRewritesExecuted[] = "num_rewrites_executed";
const char kRewritesDropped[] = "num_rewrites_dropped";

}  // namespace

const char RewriteStats::kNumCacheControlRewritableResources[] =
    "num_cache_control_rewritable_resources";
const char RewriteStats::kNumCacheControlNotRewritableResources[] =
    "num_cache_control_not_rewritable_resources";
const char RewriteStats::kNumResourceFetchSuccesses[] =
    "num_resource_fetch_successes";
const char RewriteStats::kNumResourceFetchFailures[] =
    "num_resource_fetch_failures";
const char RewriteStats::kNumResourceFetchesOriginalGone[] =
    "num_resource_fetches_original_gone";
// Num of URLs we could have rewritten and were authorized to rewrite.
const char RewriteStats::kResourceUrlDomainAcceptances[] =
    "resource_url_domain_acceptances";
// Num of URLs we could have rewritten, but were not authorized to rewrite
// because of the domain they are on.
const char RewriteStats::kResourceUrlDomainRejections[] =
    "resource_url_domain_rejections";
// Num of rewrites suppressed because a Content-Security-Policy on the
// page did not permit them (input use, output rendering, or inlining).
const char RewriteStats::kCspBlockedRewrites[] = "csp_blocked_rewrites";

const char RewriteStats::kDownstreamCachePurgeAttempts[] =
    "downstream_cache_purge_attempts";
const char RewriteStats::kSuccessfulDownstreamCachePurges[] =
    "successful_downstream_cache_purges";
const char RewriteStats::kImageServedOriginalBytes[] =
    "image_served_original_bytes";
const char RewriteStats::kImageServedOptimizedBytes[] =
    "image_served_optimized_bytes";
const char RewriteStats::kCssServedOriginalBytes[] =
    "css_served_original_bytes";
const char RewriteStats::kCssServedOptimizedBytes[] =
    "css_served_optimized_bytes";
const char RewriteStats::kJavascriptServedOriginalBytes[] =
    "javascript_served_original_bytes";
const char RewriteStats::kJavascriptServedOptimizedBytes[] =
    "javascript_served_optimized_bytes";
const char RewriteStats::kIproDaemonServedImageOriginalBytes[] =
    "ipro_daemon_served_image_original_bytes";
const char RewriteStats::kIproDaemonServedImageOptimizedBytes[] =
    "ipro_daemon_served_image_optimized_bytes";
const char RewriteStats::kIproDaemonServedCssOriginalBytes[] =
    "ipro_daemon_served_css_original_bytes";
const char RewriteStats::kIproDaemonServedCssOptimizedBytes[] =
    "ipro_daemon_served_css_optimized_bytes";
const char RewriteStats::kIproDaemonServedJsOriginalBytes[] =
    "ipro_daemon_served_js_original_bytes";
const char RewriteStats::kIproDaemonServedJsOptimizedBytes[] =
    "ipro_daemon_served_js_optimized_bytes";
const char RewriteStats::kProcessStartMs[] = "process_start_ms";
const char RewriteStats::kDaemonHtmlLatencySinceMs[] =
    "daemon_html_latency_since_ms";

// In Apache, this is called in the root process to establish shared memory
// boundaries prior to the primary initialization of RewriteDriverFactories.
//
// Note that there are other statistics owned by filters and subsystems,
// that must get the some treatment.
const char* const RewriteStats::kDaemonHtmlRefusedReasons[] = {
    "method",
    "status",
    "incomplete",
    "auth_request",
    "cookie_request",
    "set_cookie",
    "private",
    "no_store",
    "no_lifetime",
    // The engine's two parts of no_lifetime, which sum to it (and are not
    // themselves members of the partition of refused): the origin sent no
    // caching line at all (DaemonHtmlIsCachingLine, as the origin sent them,
    // including one the server hid, and as the server sends them, the
    // module's own lines left out), or it sent one that gives no usable
    // lifetime (no-cache, max-age=0, an expired Expires, ...).
    "no_lifetime_absent",
    "no_lifetime_no_cache",
    "vary",
    "headers",
    "nonce_csp",
    "nonce_link",
    "content_type",
    "encoding",
    "size",
    "url",
    "personalisation_signal",
    // C API 1.15: a cache-deception path, and an ignore-listed cookie's value
    // echoed into the page (the engine's own check).
    "path",
    "cookie_echo",
    // DaemonHtmlCachePolicy: a path an off rule keeps out of the HTML cache,
    // and, with rules configured, a path that is not in canonical form.
    "rule_off",
    "rule_noncanonical",
    nullptr,
};

// The HTML cache engine.  stored counts entries written and kept (a store
// removed again for a purge race is purge_race_refused instead); removed
// counts every removal call that succeeded, of which removed_on_refusal and
// the purge race are parts.  serve_unavailable counts HTML responses in the
// serve-variants mode while the library or the worker does not allow
// serving.  markdown_served and markdown_not_modified count 200 and 304
// answers; served_without_preference and transport_conflict must stay 0.
const char* const RewriteStats::kDaemonHtmlEngineCounters[] = {
    "daemon_html_stored",
    "daemon_html_refused_budget",
    "daemon_html_refused_url_disagree",
    "daemon_html_refused_request_header",
    // C API 1.15: a request with Authorization, Proxy-Authorization or an
    // authenticated user, never read or stored.
    "daemon_html_refused_auth",
    // A stored page from before C API 1.15 written again on its next miss.
    "daemon_html_upgrade_restores",
    // A serve the credentialed policy forbids, refused at emit; must stay 0.
    "daemon_html_served_credentialed_refused",
    "daemon_html_sidecar_write_failed",
    "daemon_html_sidecar_unpaired_stale",
    "daemon_html_purge_race_refused",
    "daemon_html_removed",
    "daemon_html_removed_on_refusal",
    // A stored page removed because a DaemonHtmlCachePolicy off rule now
    // covers its path (at the first clean GET of it).
    "daemon_html_removed_rule_off",
    // A response whose path a DaemonHtmlCachePolicy rule with grace= or
    // scope= matched, but which holds ";" or a backslash: the virtual
    // host's values applied instead (an off rule still applies).
    "daemon_html_rule_positive_ignored",
    "daemon_html_restore_skipped",
    // A failed read of the site's purge-epoch file: the site's stored copies
    // count as purged until a read succeeds.
    "daemon_html_epoch_read_failed",
    "daemon_html_epoch_write_failed",
    "daemon_html_purge_remove_failed",
    "daemon_html_serve_unavailable",
    // HTML responses and Markdown requests in the serve-cached-html mode
    // while the library lacks C API 1.15, so the vhost runs report-only.
    "daemon_html_serve_cached_html_unavailable",
    "daemon_html_notify_sent",
    "daemon_html_notify_limited",
    "daemon_markdown_served",
    "daemon_markdown_not_modified",
    "daemon_markdown_served_without_preference",
    "daemon_markdown_transport_conflict",
    // With a library that publishes C API 1.16: the coding of each Markdown
    // 200 (they sum to daemon_markdown_served), the coded copies a request
    // preferred that were missing or not bound, and the requests to the
    // optimizer to write them (at most one per page per process).
    "daemon_markdown_served_br",
    "daemon_markdown_served_gzip",
    "daemon_markdown_served_identity",
    "daemon_markdown_encoded_copy_missing",
    "daemon_markdown_encoded_copy_unbound",
    "daemon_markdown_compress_demand_sent",
    // Coded answers the server sent as the plain copy instead, because one of
    // its body filters would have rewritten the coded bytes (nginx).
    "daemon_markdown_coded_fallback",
    // Unconditional Markdown requests (a GET that prefers Markdown, with no
    // If-None-Match or If-Modified-Since), each counted in one bucket where
    // it is counted as served or as a fall-through.  The buckets come from
    // pagespeed/system/daemon_markdown_reasons.h; unmapped counts a reason
    // that has no row there and must stay 0.
    "daemon_markdown_unconditional_hit",
    "daemon_markdown_unconditional_miss_no_copy",
    "daemon_markdown_unconditional_miss_no_page",
    "daemon_markdown_unconditional_miss_stale_page",
    "daemon_markdown_unconditional_excluded",
    "daemon_markdown_unconditional_unmapped",
    // The agent class of each HTML page response (daemon_html_agent_class.h),
    // counted once per client request where AgentClassCounters is on (the
    // default): c1, c3 and c4 partition them; c1_not_ready and
    // signature_failed are parts of c3 and c4.
    "daemon_html_agent_class_c1",
    "daemon_html_agent_class_c3",
    "daemon_html_agent_class_c4",
    "daemon_html_agent_class_c1_not_ready",
    "daemon_html_agent_class_signature_failed",
    // serve-cached-html.  served_html counts stored pages answered; the four
    // that follow partition it by the request's agent class (a known agent's
    // signature, its User-Agent token, a Markdown preference whose copy could
    // not be sent, or none).  agent_html_requests counts the agent-classed
    // GET and HEAD HTML requests evaluated, served or not.
    "daemon_html_served_html",
    "daemon_html_served_html_c1",
    "daemon_html_served_html_c3",
    "daemon_html_served_html_markdown_preference",
    "daemon_html_served_html_unclassed",
    "daemon_html_agent_html_requests",
    // The shadow sample of requests the scope keeps from the cache: how many
    // were read, how many scope all would have served, and how many of those
    // the origin then answered with another body.
    "daemon_html_shadow_sampled",
    "daemon_html_would_serve_html",
    "daemon_html_would_serve_body_differs",
    // A page stored again within its lifetime with another body.
    "daemon_html_fresh_body_changed",
    // Checks that must stay 0: a recording started for a request the cache
    // answered, a stored header block holding a line a hit never carries,
    // and a validation asked for although the request ruled it out.
    "daemon_html_hit_recorded",
    "daemon_html_hit_forbidden_header",
    "daemon_html_unexpected_validate",
    // Unsafe requests (POST, PUT, DELETE, ...) answered with a non-error
    // status that fenced and removed their page, and removals that failed.
    "daemon_html_invalidated_unsafe",
    "daemon_html_invalidate_failed",
    // Internal requests (subrequests and internal redirects) and the target
    // binding: one the engine did not evaluate (the cause in the decision
    // line), a page stored or served for a request an internal rewrite
    // answered, and a store that replaced an entry recorded under another
    // stamp (another target or policy).
    "daemon_html_internal_refused",
    "daemon_html_internal_stored",
    "daemon_html_internal_served_html",
    "daemon_markdown_internal_served",
    "daemon_html_restored_stamp_mismatch",
    // The circuit breaker: trips by class, each process counting the trips
    // it made (summed over processes where statistics are shared); re-arms
    // made and refused (a newer trip landed); trip records that could not
    // be read (the site then runs report-only); and trips that could not be
    // written (retried at every breaker tick).
    "daemon_html_breaker_tripped_hit_path",
    "daemon_html_breaker_tripped_content",
    "daemon_html_breaker_rearmed",
    "daemon_html_breaker_rearm_refused",
    "daemon_html_breaker_file_unreadable",
    "daemon_html_trip_write_failed",
    // The grace window (DaemonHtmlCacheGrace, C API 1.18): stored pages and
    // Markdown copies answered past their lifetime inside the window (parts
    // of served_html and daemon_markdown_served), the requests sent to the
    // origin to store such a page again (one per page per 30 seconds per
    // process), and stale entries removed on a revoking answer: a 200 the
    // store refused for a reason of the response, or another final status.
    "daemon_html_served_stale_grace_html",
    "daemon_html_served_stale_grace_markdown",
    "daemon_html_grace_refresh",
    "daemon_html_removed_stale_refused",
    "daemon_html_removed_stale_status",
    nullptr,
};

const char* const RewriteStats::kDaemonHtmlGraceVetoCauses[] = {
    // The origin said must-revalidate or proxy-revalidate (a no-cache page
    // on the HTML path falls through as needs_validation instead).
    "no_stale",
    // The origin sent s-maxage without stale-while-revalidate.
    "s_maxage",
    // The request sent max-age or min-fresh.
    "client",
    // The request carried a blocking cookie.
    "cookie",
    // Auto grace for a page stored under DaemonHtmlCacheAgentDefaultMaxAge.
    "agent_default",
    // Auto grace for a page stored under a DaemonHtmlCachePolicy rule's
    // default-max-age.
    "rule_fill",
    // The stored header block could not be evaluated (an older entry).
    "unparsed",
    nullptr,
};

// What keeps agent serving off, one gauge each, the time (Unix seconds) a
// virtual host was last seen with the gap, 0 for never:
// daemon_html_serve_gap_<code>.  The codes are the module rows of
// pagespeed/system/daemon_html_serve_gaps.cc, in its order
// (daemon_html_serve_gaps_test checks).
const char* const RewriteStats::kDaemonHtmlServeGapCodes[] = {
    "library_missing",           "library_below_1_15",
    "module_agent_optimize_off", "module_report_only",
    "worker_config_missing",     "worker_agent_optimize_off",
    "worker_html_mode",          "logdir_unset",
    "policy_rule_refused",       nullptr,
};
const char RewriteStats::kDaemonOptimizerApiMinor[] =
    "daemon_optimizer_api_minor";

const char* const RewriteStats::kDaemonMarkdownFallthroughReasons[] = {
    // ps_html_serve_reason_name, in the library's order.
    "fresh",
    "mode",
    "auth_request",
    "cookie_request",
    "client_no_cache",
    "needs_validation",
    "stale",
    "headers_not_reproducible",
    "sidecar_missing",
    "purged",
    "absent",
    "binding_stale",
    "parent_stale",
    "method",
    "range",
    "cors",
    "no_transform",
    "withheld",
    "skew",
    // C API 1.16: the request accepts no coding the copy is stored in.
    "no_acceptable_encoding",
    // The engine's own.
    "sidecar_unpaired",
    "url_disagree",
    "request_header",
    // C API 1.15: the request guard's path rule.
    "path",
    // The page or the copy was held by another process; it may be there.
    "busy",
    "other",
    nullptr,
};

const char* const RewriteStats::kDaemonHtmlFallthroughReasons[] = {
    // The stored entry's record (C API 1.15), for either body.
    "legacy_entry",
    "policy_mismatch",
    "credentialed",
    // serve-cached-html: an HTML request kept from the cache by the scope,
    // an entry past the DaemonHtmlCacheMaxAge cap, a conditional request,
    // and a path the library refuses.
    "scope",
    "capped",
    "conditional",
    "path",
    // A stored page with no rewriter filter in the request's chain to replay
    // it to (the Apache port): the request went to the origin.
    "no_rewriter_filter",
    // A server that reads off its event thread had no room to queue the
    // serve's reads (the request went to the origin).
    "serve_queue_full",
    // DaemonHtmlCachePolicy, for either body: a path an off rule keeps out
    // of the HTML cache, and (with rules configured) a path not in
    // canonical form.  Never read.
    "rule_off",
    "rule_noncanonical",
    // serve-cached-html: the page was held by another process; it may be
    // there.
    "busy",
    // serve-cached-html: the optimizer library's other fall-throughs for a
    // stored page (ps_html_serve_reason_name, in its order), and "other"
    // for a reason this module has no counter for.
    "mode",
    "auth_request",
    "cookie_request",
    "client_no_cache",
    "needs_validation",
    "stale",
    "headers_not_reproducible",
    "sidecar_missing",
    "purged",
    "absent",
    "method",
    "range",
    "cors",
    "no_transform",
    "skew",
    "other",
    nullptr,
};

const char* const RewriteStats::kDaemonHtmlWouldFallthroughReasons[] = {
    // ps_html_serve_reason_name, in the library's order, through C API 1.16.
    "fresh",
    "mode",
    "auth_request",
    "cookie_request",
    "client_no_cache",
    "needs_validation",
    "stale",
    "headers_not_reproducible",
    "sidecar_missing",
    "purged",
    "absent",
    "binding_stale",
    "parent_stale",
    "method",
    "range",
    "cors",
    "no_transform",
    "withheld",
    "skew",
    "scope",
    "capped",
    "conditional",
    "credentialed",
    "legacy_entry",
    "policy_mismatch",
    "request_header",
    "path",
    "no_acceptable_encoding",
    "other",
    nullptr,
};

void RewriteStats::InitStats(Statistics* statistics) {
  statistics->AddVariable(kResourceUrlDomainAcceptances);
  statistics->AddVariable(kResourceUrlDomainRejections);
  statistics->AddVariable(kCspBlockedRewrites);
  statistics->AddVariable(kCachedOutputMissedDeadline);
  statistics->AddVariable(kCachedOutputHits);
  statistics->AddVariable(kCachedOutputMisses);
  statistics->AddVariable(kInstawebResource404Count);
  statistics->AddVariable(kInstawebSlurp404Count);
  statistics->AddVariable(kTotalPageLoadMs);
  statistics->AddVariable(kPageLoadCount);
  statistics->AddVariable(kBeaconOverflowCount);
  statistics->AddVariable(kResourceFetchesCached);
  statistics->AddVariable(kResourceFetchConstructSuccesses);
  statistics->AddVariable(kResourceFetchConstructFailures);
  statistics->AddVariable(kNumCacheControlRewritableResources);
  statistics->AddVariable(kNumCacheControlNotRewritableResources);
  statistics->AddVariable(kNumFlushes);
  for (const char* name :
       {kBeaconTimingsMsHistogram, kBeaconLcpMsHistogram, kBeaconInpMsHistogram,
        kBeaconTtfbMsHistogram, kFetchLatencyHistogram,
        kRewriteLatencyHistogram, kBackendLatencyHistogram}) {
    statistics->AddHistogram(name)->SetTwoDigitBuckets(
        kMsHistogramMaxPowerOfTen);
  }
  statistics->AddHistogram(kBeaconClsMilliHistogram)
      ->SetTwoDigitBuckets(kClsMilliHistogramMaxPowerOfTen);
  // The HTML cache latency histograms (pagespeed/system/daemon_html_latency.h,
  // whose test checks these names): microseconds, up to 10^7 (10 s).
  for (const char* name :
       {"daemon_html_latency_served_agent_us",
        "daemon_html_latency_served_browser_us",
        "daemon_html_latency_miss_agent_us",
        "daemon_html_latency_miss_browser_us",
        "daemon_html_latency_ineligible_us", "daemon_html_latency_uncached_us",
        "daemon_html_latency_markdown_served_us",
        "daemon_html_latency_ineligible_agent_us",
        "daemon_html_latency_ineligible_browser_us",
        "daemon_html_latency_uncached_agent_us",
        "daemon_html_latency_uncached_browser_us"}) {
    statistics->AddHistogram(name)->SetTwoDigitBuckets(
        kLatencyUsHistogramMaxPowerOfTen);
  }
  // One counter beside each served and miss histogram, counting its samples.
  for (const char* name :
       {"daemon_html_lookup_served_agent", "daemon_html_lookup_served_browser",
        "daemon_html_lookup_miss_agent", "daemon_html_lookup_miss_browser"}) {
    statistics->AddVariable(name);
  }
  statistics->AddVariable(kFallbackResponsesServed);
  statistics->AddVariable(kProactivelyFreshenUserFacingRequest);
  statistics->AddVariable(kFallbackResponsesServedWhileRevalidate);
  statistics->AddVariable(kNumConditionalRefreshes);
  statistics->AddVariable(kIproServed);
  statistics->AddVariable(kIproNotInCache);
  statistics->AddVariable(kIproNotRewritable);
  for (const char* counter : kDaemonHtmlCounters) {
    statistics->AddVariable(counter);
  }
  for (const char* const* reason = kDaemonHtmlRefusedReasons;
       *reason != nullptr; ++reason) {
    statistics->AddVariable(StrCat("daemon_html_refused_", *reason));
  }
  for (const char* const* counter = kDaemonHtmlEngineCounters;
       *counter != nullptr; ++counter) {
    statistics->AddVariable(*counter);
  }
  for (const char* const* reason = kDaemonMarkdownFallthroughReasons;
       *reason != nullptr; ++reason) {
    statistics->AddVariable(StrCat("daemon_markdown_fallthrough_", *reason));
  }
  for (const char* const* reason = kDaemonHtmlFallthroughReasons;
       *reason != nullptr; ++reason) {
    statistics->AddVariable(StrCat("daemon_html_fallthrough_", *reason));
  }
  for (const char* const* reason = kDaemonHtmlWouldFallthroughReasons;
       *reason != nullptr; ++reason) {
    statistics->AddVariable(StrCat("daemon_html_would_fallthrough_", *reason));
  }
  for (const char* const* cause = kDaemonHtmlGraceVetoCauses; *cause != nullptr;
       ++cause) {
    statistics->AddVariable(StrCat("daemon_html_grace_vetoed_", *cause));
  }
  // Gauges, set by the HTML cache engine at each reading of its serving
  // conditions; the console reads them raw.
  for (const char* const* code = kDaemonHtmlServeGapCodes; *code != nullptr;
       ++code) {
    statistics->AddUpDownCounter(StrCat("daemon_html_serve_gap_", *code));
  }
  statistics->AddUpDownCounter(kDaemonOptimizerApiMinor);
  statistics->AddVariable(kIproDaemonServed);
  statistics->AddVariable(kIproDaemonServedOriginal);
  statistics->AddVariable(kIproDaemonFallthrough);
  statistics->AddVariable(kIproDaemonServedCss);
  statistics->AddVariable(kIproDaemonServedJs);
  statistics->AddVariable(kIproDaemonServedImage);
  statistics->AddVariable(kIproDaemonServedOther);
  statistics->AddVariable(kIproDaemonFallthroughCss);
  statistics->AddVariable(kIproDaemonFallthroughJs);
  statistics->AddVariable(kIproDaemonFallthroughImage);
  statistics->AddVariable(kIproDaemonServedOriginalCss);
  statistics->AddVariable(kIproDaemonServedOriginalJs);
  statistics->AddVariable(kIproDaemonServedOriginalImage);
  statistics->AddVariable(kIproDaemonServedOriginalOther);
  // A gauge, not a counter: the console reads it raw and never differences
  // it (it rides stats_json's gauges list).
  statistics->AddUpDownCounter(kProcessStartMs);
  // When the HTML cache latency histograms started counting: set with
  // process_start_ms, a gauge like it.
  statistics->AddUpDownCounter(kDaemonHtmlLatencySinceMs);
  statistics->AddVariable(kIproDaemonFallbackNotified);
  statistics->AddVariable(kIproDaemonFallbackNotifyFailed);
  statistics->AddVariable(kIproDaemonRefreshNotified);
  statistics->AddVariable(kIproDaemonRefreshNotifyFailed);
  statistics->AddVariable(kIproDaemonServedOriginalOnly);
  statistics->AddVariable(kIproDaemonHealNotified);
  statistics->AddVariable(kIproDaemonHealNotifyFailed);
  statistics->AddVariable(kDaemonServeDeclinedNoSite);
  statistics->AddVariable(kDaemonRecordDeclinedNoSite);
  statistics->AddVariable(kIproDaemonPurgeEpochReadFailed);
  statistics->AddVariable(kIproDaemonFallthroughPurged);
  statistics->AddVariable(kClientDirectivesIgnored);
  statistics->AddVariable(kDownstreamCachePurgeAttempts);
  statistics->AddVariable(kSuccessfulDownstreamCachePurges);
  statistics->AddVariable(kImageServedOriginalBytes);
  statistics->AddVariable(kImageServedOptimizedBytes);
  statistics->AddVariable(kCssServedOriginalBytes);
  statistics->AddVariable(kCssServedOptimizedBytes);
  statistics->AddVariable(kJavascriptServedOriginalBytes);
  statistics->AddVariable(kJavascriptServedOptimizedBytes);
  statistics->AddVariable(kIproDaemonServedImageOriginalBytes);
  statistics->AddVariable(kIproDaemonServedImageOptimizedBytes);
  statistics->AddVariable(kIproDaemonServedCssOriginalBytes);
  statistics->AddVariable(kIproDaemonServedCssOptimizedBytes);
  statistics->AddVariable(kIproDaemonServedJsOriginalBytes);
  statistics->AddVariable(kIproDaemonServedJsOptimizedBytes);
  statistics->AddTimedVariable(kTotalFetchCount, Statistics::kDefaultGroup);
  statistics->AddTimedVariable(kTotalRewriteCount, Statistics::kDefaultGroup);
  statistics->AddTimedVariable(kRewritesExecuted, Statistics::kDefaultGroup);
  statistics->AddTimedVariable(kRewritesDropped, Statistics::kDefaultGroup);
  statistics->AddVariable(kNumResourceFetchSuccesses);
  statistics->AddVariable(kNumResourceFetchFailures);
  statistics->AddVariable(kNumResourceFetchesOriginalGone);

  for (auto& counter_name : kWaveFormCounters) {
    statistics->AddUpDownCounter(counter_name);
  }
}

// This is called when a RewriteDriverFactory is created, and adds
// common statistics to a public structure.
//
// Note that there are other statistics owned by filters and subsystems,
// that must get the some treatment.
RewriteStats::RewriteStats(bool has_waveforms, Statistics* stats,
                           ThreadSystem* thread_system, Timer* timer)
    : cached_output_hits_(stats->GetVariable(kCachedOutputHits)),
      cached_output_missed_deadline_(
          stats->GetVariable(kCachedOutputMissedDeadline)),
      cached_output_misses_(stats->GetVariable(kCachedOutputMisses)),
      cached_resource_fetches_(stats->GetVariable(kResourceFetchesCached)),
      failed_filter_resource_fetches_(
          stats->GetVariable(kResourceFetchConstructFailures)),
      num_cache_control_rewritable_resources_(
          stats->GetVariable(kNumCacheControlRewritableResources)),
      num_cache_control_not_rewritable_resources_(
          stats->GetVariable(kNumCacheControlNotRewritableResources)),
      num_flushes_(stats->GetVariable(kNumFlushes)),
      beacon_overflow_count_(stats->GetVariable(kBeaconOverflowCount)),
      page_load_count_(stats->GetVariable(kPageLoadCount)),
      resource_404_count_(stats->GetVariable(kInstawebResource404Count)),
      resource_url_domain_acceptances_(
          stats->GetVariable(kResourceUrlDomainAcceptances)),
      resource_url_domain_rejections_(
          stats->GetVariable(kResourceUrlDomainRejections)),
      csp_blocked_rewrites_(stats->GetVariable(kCspBlockedRewrites)),
      slurp_404_count_(stats->GetVariable(kInstawebSlurp404Count)),
      succeeded_filter_resource_fetches_(
          stats->GetVariable(kResourceFetchConstructSuccesses)),
      total_page_load_ms_(stats->GetVariable(kTotalPageLoadMs)),
      fallback_responses_served_(stats->GetVariable(kFallbackResponsesServed)),
      num_proactively_freshen_user_facing_request_(
          stats->GetVariable(kProactivelyFreshenUserFacingRequest)),
      fallback_responses_served_while_revalidate_(
          stats->GetVariable(kFallbackResponsesServedWhileRevalidate)),
      num_conditional_refreshes_(stats->GetVariable(kNumConditionalRefreshes)),
      ipro_served_(stats->GetVariable(kIproServed)),
      ipro_not_in_cache_(stats->GetVariable(kIproNotInCache)),
      ipro_not_rewritable_(stats->GetVariable(kIproNotRewritable)),
      ipro_daemon_served_(stats->GetVariable(kIproDaemonServed)),
      ipro_daemon_served_original_(
          stats->GetVariable(kIproDaemonServedOriginal)),
      ipro_daemon_fallthrough_(stats->GetVariable(kIproDaemonFallthrough)),
      ipro_daemon_served_css_(stats->GetVariable(kIproDaemonServedCss)),
      ipro_daemon_served_js_(stats->GetVariable(kIproDaemonServedJs)),
      ipro_daemon_served_image_(stats->GetVariable(kIproDaemonServedImage)),
      ipro_daemon_served_other_(stats->GetVariable(kIproDaemonServedOther)),
      ipro_daemon_fallthrough_css_(
          stats->GetVariable(kIproDaemonFallthroughCss)),
      ipro_daemon_fallthrough_js_(stats->GetVariable(kIproDaemonFallthroughJs)),
      ipro_daemon_fallthrough_image_(
          stats->GetVariable(kIproDaemonFallthroughImage)),
      ipro_daemon_served_original_css_(
          stats->GetVariable(kIproDaemonServedOriginalCss)),
      ipro_daemon_served_original_js_(
          stats->GetVariable(kIproDaemonServedOriginalJs)),
      ipro_daemon_served_original_image_(
          stats->GetVariable(kIproDaemonServedOriginalImage)),
      ipro_daemon_served_original_other_(
          stats->GetVariable(kIproDaemonServedOriginalOther)),
      ipro_daemon_fallback_notified_(
          stats->GetVariable(kIproDaemonFallbackNotified)),
      ipro_daemon_fallback_notify_failed_(
          stats->GetVariable(kIproDaemonFallbackNotifyFailed)),
      ipro_daemon_refresh_notified_(
          stats->GetVariable(kIproDaemonRefreshNotified)),
      ipro_daemon_refresh_notify_failed_(
          stats->GetVariable(kIproDaemonRefreshNotifyFailed)),
      ipro_daemon_served_original_only_(
          stats->GetVariable(kIproDaemonServedOriginalOnly)),
      ipro_daemon_heal_notified_(stats->GetVariable(kIproDaemonHealNotified)),
      ipro_daemon_heal_notify_failed_(
          stats->GetVariable(kIproDaemonHealNotifyFailed)),
      daemon_serve_declined_no_site_(
          stats->GetVariable(kDaemonServeDeclinedNoSite)),
      daemon_record_declined_no_site_(
          stats->GetVariable(kDaemonRecordDeclinedNoSite)),
      ipro_daemon_fallthrough_purged_(
          stats->GetVariable(kIproDaemonFallthroughPurged)),
      client_directives_ignored_(stats->GetVariable(kClientDirectivesIgnored)),
      downstream_cache_purge_attempts_(
          stats->GetVariable(kDownstreamCachePurgeAttempts)),
      successful_downstream_cache_purges_(
          stats->GetVariable(kSuccessfulDownstreamCachePurges)),
      image_served_original_bytes_(
          stats->GetVariable(kImageServedOriginalBytes)),
      image_served_optimized_bytes_(
          stats->GetVariable(kImageServedOptimizedBytes)),
      css_served_original_bytes_(stats->GetVariable(kCssServedOriginalBytes)),
      css_served_optimized_bytes_(stats->GetVariable(kCssServedOptimizedBytes)),
      javascript_served_original_bytes_(
          stats->GetVariable(kJavascriptServedOriginalBytes)),
      javascript_served_optimized_bytes_(
          stats->GetVariable(kJavascriptServedOptimizedBytes)),
      ipro_daemon_served_image_original_bytes_(
          stats->GetVariable(kIproDaemonServedImageOriginalBytes)),
      ipro_daemon_served_image_optimized_bytes_(
          stats->GetVariable(kIproDaemonServedImageOptimizedBytes)),
      ipro_daemon_served_css_original_bytes_(
          stats->GetVariable(kIproDaemonServedCssOriginalBytes)),
      ipro_daemon_served_css_optimized_bytes_(
          stats->GetVariable(kIproDaemonServedCssOptimizedBytes)),
      ipro_daemon_served_js_original_bytes_(
          stats->GetVariable(kIproDaemonServedJsOriginalBytes)),
      ipro_daemon_served_js_optimized_bytes_(
          stats->GetVariable(kIproDaemonServedJsOptimizedBytes)),
      beacon_timings_ms_histogram_(
          stats->GetHistogram(kBeaconTimingsMsHistogram)),
      beacon_lcp_ms_histogram_(stats->GetHistogram(kBeaconLcpMsHistogram)),
      beacon_cls_milli_histogram_(
          stats->GetHistogram(kBeaconClsMilliHistogram)),
      beacon_inp_ms_histogram_(stats->GetHistogram(kBeaconInpMsHistogram)),
      beacon_ttfb_ms_histogram_(stats->GetHistogram(kBeaconTtfbMsHistogram)),
      fetch_latency_histogram_(stats->GetHistogram(kFetchLatencyHistogram)),
      rewrite_latency_histogram_(stats->GetHistogram(kRewriteLatencyHistogram)),
      backend_latency_histogram_(stats->GetHistogram(kBackendLatencyHistogram)),
      total_fetch_count_(stats->GetTimedVariable(kTotalFetchCount)),
      total_rewrite_count_(stats->GetTimedVariable(kTotalRewriteCount)),
      num_rewrites_executed_(stats->GetTimedVariable(kRewritesExecuted)),
      num_rewrites_dropped_(stats->GetTimedVariable(kRewritesDropped)) {
  for (auto& counter_name : kWaveFormCounters) {
    if (has_waveforms) {
      thread_queue_depths_.push_back(
          std::make_unique<Waveform>(thread_system, timer, kNumWaveformSamples,
                                     stats->GetUpDownCounter(counter_name)));
    } else {
      thread_queue_depths_.push_back(nullptr);
    }
  }
}

RewriteStats::~RewriteStats() = default;

}  // namespace net_instaweb

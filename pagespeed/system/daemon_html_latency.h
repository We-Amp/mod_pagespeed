// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// How long an HTML page response takes, for the HTML cache's histograms.
//
// The interval runs from the port's first request hook (a monotonic
// microsecond stamp, DaemonHtmlLatencyNowUs) to the moment the complete
// response leaves the module's last output stage for the server to send:
// the final write is not part of it.  A page larger than one output window
// is passed on in parts before its end, so for such a page the earlier
// parts' writes (and a slow client's) are.  An aborted response is not
// recorded.
//
// The population is the one the agent-class counters count
// (daemon_html_agent_class.h: c1 + c3 + c4), once per client request, on a
// server whose HTML cache is on in any mode (the port stamps the start where
// the cache engine reads the class), so there the seven histograms together
// hold one sample per counted response that ran to its end.  Each
// sample goes to one histogram by what the HTML cache did with the request
// (DaemonHtmlLatencyOutcome) and, for a served page and a miss, by whether
// the request came from an identified agent (class 1 or 3) or not (class 0):
//
//   daemon_html_latency_served_agent_us     stored page served, agent
//   daemon_html_latency_served_browser_us   stored page served, other
//   daemon_html_latency_miss_agent_us       looked up, nothing servable,
//                                           agent
//   daemon_html_latency_miss_browser_us     looked up, nothing servable,
//                                           other
//   daemon_html_latency_ineligible_us       not eligible for the cache, any
//                                           class
//   daemon_html_latency_uncached_us         never looked up, any class
//   daemon_html_latency_markdown_served_us  Markdown answer from the store
//
// A sample that goes to daemon_html_latency_ineligible_us or
// daemon_html_latency_uncached_us also goes to that histogram's twin for its
// class, so these two stay the totals and the twins split them:
//
//   daemon_html_latency_ineligible_agent_us    not eligible, agent
//   daemon_html_latency_ineligible_browser_us  not eligible, other
//   daemon_html_latency_uncached_agent_us      never looked up, agent
//   daemon_html_latency_uncached_browser_us    never looked up, other
//
// Beside the four served and miss histograms, one counter each counts the
// samples its histogram takes, so a reader of the counters alone (the
// statistics JSON) has the lookups by class without reading histograms:
//
//   daemon_html_lookup_served_agent    daemon_html_latency_served_agent_us
//   daemon_html_lookup_served_browser  daemon_html_latency_served_browser_us
//   daemon_html_lookup_miss_agent      daemon_html_latency_miss_agent_us
//   daemon_html_lookup_miss_browser    daemon_html_latency_miss_browser_us
//
// Like the histograms they count only counted requests, and stay at zero
// with the agent-class counters off.
//
// The histograms are registered by RewriteStats::InitStats with
// two-significant-digit buckets up to 10^7 us (10 s).  Like every module
// statistic they count from the moment the statistics segment was created;
// daemon_html_latency_since_ms (RewriteStats::kDaemonHtmlLatencySinceMs)
// holds that moment, in Unix milliseconds.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_LATENCY_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_LATENCY_H_

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class Histogram;
class Statistics;
class Variable;

extern const char kDaemonHtmlLatencyServedAgentUs[];
extern const char kDaemonHtmlLatencyServedBrowserUs[];
extern const char kDaemonHtmlLatencyMissAgentUs[];
extern const char kDaemonHtmlLatencyMissBrowserUs[];
extern const char kDaemonHtmlLatencyIneligibleUs[];
extern const char kDaemonHtmlLatencyUncachedUs[];
extern const char kDaemonHtmlLatencyMarkdownServedUs[];
// The seven names above, in that order, then null: one sample per counted
// response lands in exactly one of them.
extern const char* const kDaemonHtmlLatencyHistogramNames[];
extern const char kDaemonHtmlLatencyIneligibleAgentUs[];
extern const char kDaemonHtmlLatencyIneligibleBrowserUs[];
extern const char kDaemonHtmlLatencyUncachedAgentUs[];
extern const char kDaemonHtmlLatencyUncachedBrowserUs[];
// The four class twins above, in that order, then null.
extern const char* const kDaemonHtmlLatencyClassHistogramNames[];
extern const char kDaemonHtmlLookupServedAgent[];
extern const char kDaemonHtmlLookupServedBrowser[];
extern const char kDaemonHtmlLookupMissAgent[];
extern const char kDaemonHtmlLookupMissBrowser[];
// The four lookup counters above, in that order, then null.
extern const char* const kDaemonHtmlLookupCounterNames[];
// The histograms' bucket layout (Histogram::SetTwoDigitBuckets).
constexpr int kDaemonHtmlLatencyMaxPowerOfTen = 7;

// What the HTML cache did with the request.
enum class DaemonHtmlLatencyOutcome {
  kUncached,        // never looked up (the default)
  kServed,          // the stored page was served
  kMiss,            // looked up, nothing servable; or a capacity/error case
  kIneligible,      // kept from the cache before or by the request guard
  kMarkdownServed,  // a Markdown answer from the store
};

// A monotonic clock, in microseconds.
int64 DaemonHtmlLatencyNowUs();

// The outcome of a fall-through with `reason` (DaemonHtmlServeResult::
// reason): kUncached for the empty reason (the request was not looked up),
// else the reason's row of the table.  Sets *known to whether the reason has
// a row; a reason without one is a miss.
DaemonHtmlLatencyOutcome DaemonHtmlLatencyOutcomeOfFallThrough(
    StringPiece reason, bool* known = nullptr);

// The histograms and the lookup counters, resolved once per server (like the
// agent-class counters), so recording a sample needs no name lookup.  Null
// statistics, or a name that is not registered, leaves that histogram or
// counter null and unrecorded.
struct DaemonHtmlLatencyHistograms {
  explicit DaemonHtmlLatencyHistograms(Statistics* statistics);
  Histogram* served_agent = nullptr;
  Histogram* served_browser = nullptr;
  Histogram* miss_agent = nullptr;
  Histogram* miss_browser = nullptr;
  Histogram* ineligible = nullptr;
  Histogram* uncached = nullptr;
  Histogram* markdown_served = nullptr;
  Histogram* ineligible_agent = nullptr;
  Histogram* ineligible_browser = nullptr;
  Histogram* uncached_agent = nullptr;
  Histogram* uncached_browser = nullptr;
  Variable* lookup_served_agent = nullptr;
  Variable* lookup_served_browser = nullptr;
  Variable* lookup_miss_agent = nullptr;
  Variable* lookup_miss_browser = nullptr;
};

// The histogram a sample with `outcome` from a request of `agent_class`
// goes to; null when `histograms` is null or the histogram is not resolved.
Histogram* DaemonHtmlLatencyHistogramFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class);

// The class twin a sample with `outcome` from a request of `agent_class`
// also goes to: for kIneligible and kUncached only, else null; null too when
// `histograms` is null or the twin is not resolved.
Histogram* DaemonHtmlLatencyClassHistogramFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class);

// The lookup counter that counts the samples of the histogram a sample with
// `outcome` from a request of `agent_class` goes to: for kServed and kMiss
// only, else null; null too when `histograms` is null or the counter is not
// resolved.
Variable* DaemonHtmlLookupCounterFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class);

// Adds end_us - start_us to the outcome's histogram, and to its class twin
// when it has one, and adds one to the histogram's lookup counter when it
// has one.  Records nothing, and returns false, without a start
// (start_us <= 0), for a negative interval (a clock that went backwards), or
// with no histogram.
bool RecordDaemonHtmlLatency(const DaemonHtmlLatencyHistograms* histograms,
                             DaemonHtmlLatencyOutcome outcome, int agent_class,
                             int64 start_us, int64 end_us);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_LATENCY_H_

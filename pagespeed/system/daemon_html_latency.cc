// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_latency.h"

#include <chrono>

#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/system/daemon_html_agent_class.h"

namespace net_instaweb {

const char kDaemonHtmlLatencyServedAgentUs[] =
    "daemon_html_latency_served_agent_us";
const char kDaemonHtmlLatencyServedBrowserUs[] =
    "daemon_html_latency_served_browser_us";
const char kDaemonHtmlLatencyMissAgentUs[] =
    "daemon_html_latency_miss_agent_us";
const char kDaemonHtmlLatencyMissBrowserUs[] =
    "daemon_html_latency_miss_browser_us";
const char kDaemonHtmlLatencyIneligibleUs[] =
    "daemon_html_latency_ineligible_us";
const char kDaemonHtmlLatencyUncachedUs[] = "daemon_html_latency_uncached_us";
const char kDaemonHtmlLatencyMarkdownServedUs[] =
    "daemon_html_latency_markdown_served_us";
const char* const kDaemonHtmlLatencyHistogramNames[] = {
    kDaemonHtmlLatencyServedAgentUs,    kDaemonHtmlLatencyServedBrowserUs,
    kDaemonHtmlLatencyMissAgentUs,      kDaemonHtmlLatencyMissBrowserUs,
    kDaemonHtmlLatencyIneligibleUs,     kDaemonHtmlLatencyUncachedUs,
    kDaemonHtmlLatencyMarkdownServedUs, nullptr,
};
const char kDaemonHtmlLatencyIneligibleAgentUs[] =
    "daemon_html_latency_ineligible_agent_us";
const char kDaemonHtmlLatencyIneligibleBrowserUs[] =
    "daemon_html_latency_ineligible_browser_us";
const char kDaemonHtmlLatencyUncachedAgentUs[] =
    "daemon_html_latency_uncached_agent_us";
const char kDaemonHtmlLatencyUncachedBrowserUs[] =
    "daemon_html_latency_uncached_browser_us";
const char* const kDaemonHtmlLatencyClassHistogramNames[] = {
    kDaemonHtmlLatencyIneligibleAgentUs,
    kDaemonHtmlLatencyIneligibleBrowserUs,
    kDaemonHtmlLatencyUncachedAgentUs,
    kDaemonHtmlLatencyUncachedBrowserUs,
    nullptr,
};
const char kDaemonHtmlLookupServedAgent[] = "daemon_html_lookup_served_agent";
const char kDaemonHtmlLookupServedBrowser[] =
    "daemon_html_lookup_served_browser";
const char kDaemonHtmlLookupMissAgent[] = "daemon_html_lookup_miss_agent";
const char kDaemonHtmlLookupMissBrowser[] = "daemon_html_lookup_miss_browser";
const char* const kDaemonHtmlLookupCounterNames[] = {
    kDaemonHtmlLookupServedAgent,
    kDaemonHtmlLookupServedBrowser,
    kDaemonHtmlLookupMissAgent,
    kDaemonHtmlLookupMissBrowser,
    nullptr,
};

namespace {

struct ReasonRow {
  const char* reason;
  DaemonHtmlLatencyOutcome outcome;
};

constexpr DaemonHtmlLatencyOutcome kMiss = DaemonHtmlLatencyOutcome::kMiss;
constexpr DaemonHtmlLatencyOutcome kIneligible =
    DaemonHtmlLatencyOutcome::kIneligible;

// Every fall-through reason the engine gives (RewriteStats'
// kDaemonHtmlFallthroughReasons, kDaemonMarkdownFallthroughReasons and
// kDaemonHtmlWouldFallthroughReasons, and the engine's own), with its group.
// daemon_html_latency_test fails for a reason of those lists without a row.
//   miss        the lookup ran and found nothing servable, or the module
//               wanted to look up and could not (capacity, error, other)
//   ineligible  the request was kept from the cache before the lookup, or by
//               the request guard
constexpr ReasonRow kReasonRows[] = {
    // Miss: the stored entry is absent or unusable.
    {"absent", kMiss},
    {"busy", kMiss},
    {"stale", kMiss},
    {"purged", kMiss},
    {"needs_validation", kMiss},
    {"sidecar_missing", kMiss},
    {"sidecar_unpaired", kMiss},
    {"headers_not_reproducible", kMiss},
    {"skew", kMiss},
    {"legacy_entry", kMiss},
    {"policy_mismatch", kMiss},
    {"capped", kMiss},
    {"binding_stale", kMiss},
    {"parent_stale", kMiss},
    {"withheld", kMiss},
    {"no_acceptable_encoding", kMiss},
    {"grace_refresh", kMiss},
    // Miss: capacity and errors; their own counters tell them apart.
    {"serve_queue_full", kMiss},
    {"no_rewriter_filter", kMiss},
    {"other", kMiss},
    // Ineligible: kept from the cache.
    {"scope", kIneligible},
    {"mode", kIneligible},
    {"auth_request", kIneligible},
    {"cookie_request", kIneligible},
    {"credentialed", kIneligible},
    {"client_no_cache", kIneligible},
    {"conditional", kIneligible},
    {"method", kIneligible},
    {"range", kIneligible},
    {"cors", kIneligible},
    {"no_transform", kIneligible},
    {"path", kIneligible},
    {"rule_off", kIneligible},
    {"rule_noncanonical", kIneligible},
    {"url_disagree", kIneligible},
    {"request_header", kIneligible},
    {"internal", kIneligible},
};

Histogram* Find(Statistics* statistics, const char* name) {
  return statistics == nullptr ? nullptr : statistics->FindHistogram(name);
}

Variable* FindCounter(Statistics* statistics, const char* name) {
  return statistics == nullptr ? nullptr : statistics->FindVariable(name);
}

bool IsAgent(int agent_class) {
  return agent_class == kDaemonHtmlAgentClassSigned ||
         agent_class == kDaemonHtmlAgentClassToken;
}

}  // namespace

int64 DaemonHtmlLatencyNowUs() {
  return std::chrono::duration_cast<std::chrono::microseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

DaemonHtmlLatencyOutcome DaemonHtmlLatencyOutcomeOfFallThrough(
    StringPiece reason, bool* known) {
  if (reason.empty()) {
    if (known != nullptr) *known = true;
    return DaemonHtmlLatencyOutcome::kUncached;
  }
  for (const ReasonRow& row : kReasonRows) {
    if (reason == row.reason) {
      if (known != nullptr) *known = true;
      return row.outcome;
    }
  }
  if (known != nullptr) *known = false;
  return kMiss;
}

DaemonHtmlLatencyHistograms::DaemonHtmlLatencyHistograms(Statistics* statistics)
    : served_agent(Find(statistics, kDaemonHtmlLatencyServedAgentUs)),
      served_browser(Find(statistics, kDaemonHtmlLatencyServedBrowserUs)),
      miss_agent(Find(statistics, kDaemonHtmlLatencyMissAgentUs)),
      miss_browser(Find(statistics, kDaemonHtmlLatencyMissBrowserUs)),
      ineligible(Find(statistics, kDaemonHtmlLatencyIneligibleUs)),
      uncached(Find(statistics, kDaemonHtmlLatencyUncachedUs)),
      markdown_served(Find(statistics, kDaemonHtmlLatencyMarkdownServedUs)),
      ineligible_agent(Find(statistics, kDaemonHtmlLatencyIneligibleAgentUs)),
      ineligible_browser(
          Find(statistics, kDaemonHtmlLatencyIneligibleBrowserUs)),
      uncached_agent(Find(statistics, kDaemonHtmlLatencyUncachedAgentUs)),
      uncached_browser(Find(statistics, kDaemonHtmlLatencyUncachedBrowserUs)),
      lookup_served_agent(
          FindCounter(statistics, kDaemonHtmlLookupServedAgent)),
      lookup_served_browser(
          FindCounter(statistics, kDaemonHtmlLookupServedBrowser)),
      lookup_miss_agent(FindCounter(statistics, kDaemonHtmlLookupMissAgent)),
      lookup_miss_browser(
          FindCounter(statistics, kDaemonHtmlLookupMissBrowser)) {}

Histogram* DaemonHtmlLatencyHistogramFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class) {
  if (histograms == nullptr) return nullptr;
  switch (outcome) {
    case DaemonHtmlLatencyOutcome::kServed:
      return IsAgent(agent_class) ? histograms->served_agent
                                  : histograms->served_browser;
    case DaemonHtmlLatencyOutcome::kMiss:
      return IsAgent(agent_class) ? histograms->miss_agent
                                  : histograms->miss_browser;
    case DaemonHtmlLatencyOutcome::kIneligible:
      return histograms->ineligible;
    case DaemonHtmlLatencyOutcome::kMarkdownServed:
      return histograms->markdown_served;
    case DaemonHtmlLatencyOutcome::kUncached:
      return histograms->uncached;
  }
  return nullptr;
}

Histogram* DaemonHtmlLatencyClassHistogramFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class) {
  if (histograms == nullptr) return nullptr;
  switch (outcome) {
    case DaemonHtmlLatencyOutcome::kIneligible:
      return IsAgent(agent_class) ? histograms->ineligible_agent
                                  : histograms->ineligible_browser;
    case DaemonHtmlLatencyOutcome::kUncached:
      return IsAgent(agent_class) ? histograms->uncached_agent
                                  : histograms->uncached_browser;
    case DaemonHtmlLatencyOutcome::kServed:
    case DaemonHtmlLatencyOutcome::kMiss:
    case DaemonHtmlLatencyOutcome::kMarkdownServed:
      return nullptr;
  }
  return nullptr;
}

Variable* DaemonHtmlLookupCounterFor(
    const DaemonHtmlLatencyHistograms* histograms,
    DaemonHtmlLatencyOutcome outcome, int agent_class) {
  if (histograms == nullptr) return nullptr;
  switch (outcome) {
    case DaemonHtmlLatencyOutcome::kServed:
      return IsAgent(agent_class) ? histograms->lookup_served_agent
                                  : histograms->lookup_served_browser;
    case DaemonHtmlLatencyOutcome::kMiss:
      return IsAgent(agent_class) ? histograms->lookup_miss_agent
                                  : histograms->lookup_miss_browser;
    case DaemonHtmlLatencyOutcome::kIneligible:
    case DaemonHtmlLatencyOutcome::kUncached:
    case DaemonHtmlLatencyOutcome::kMarkdownServed:
      return nullptr;
  }
  return nullptr;
}

bool RecordDaemonHtmlLatency(const DaemonHtmlLatencyHistograms* histograms,
                             DaemonHtmlLatencyOutcome outcome, int agent_class,
                             int64 start_us, int64 end_us) {
  if (start_us <= 0 || end_us < start_us) return false;
  Histogram* histogram =
      DaemonHtmlLatencyHistogramFor(histograms, outcome, agent_class);
  if (histogram == nullptr) return false;
  const double interval_us = static_cast<double>(end_us - start_us);
  histogram->Add(interval_us);
  Histogram* twin =
      DaemonHtmlLatencyClassHistogramFor(histograms, outcome, agent_class);
  if (twin != nullptr) twin->Add(interval_us);
  Variable* counter =
      DaemonHtmlLookupCounterFor(histograms, outcome, agent_class);
  if (counter != nullptr) counter->Add(1);
  return true;
}

}  // namespace net_instaweb

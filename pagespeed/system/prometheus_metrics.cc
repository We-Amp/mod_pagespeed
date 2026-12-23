// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/prometheus_metrics.h"

#include <cmath>
#include <cstddef>

#include "pagespeed/kernel/base/statistics.h"

namespace net_instaweb {

const char kPrometheusContentType[] =
    "text/plain; version=0.0.4; charset=utf-8";
// Not a name a host can have.
const char kPrometheusOtherHosts[] = "(other)";

namespace {

constexpr size_t kMaxLabelValueBytes = 128;

// The servers whose code can move a statistic.  Every server registers every
// statistic, so a row a server never counts would read 0 there forever; it is
// left out instead.
enum Servers {
  kNginx = 1,
  kApache = 2,
  kIis = 4,
  kEnvoy = 8,
  kNginxApache = kNginx | kApache,
  kAllButEnvoy = kNginx | kApache | kIis,
  kEveryServer = kNginx | kApache | kIis | kEnvoy,
};

// A server type without a name (a test's) gets every row.
int ServerOf(StringPiece server_type) {
  if (server_type == "nginx") return kNginx;
  if (server_type == "apache") return kApache;
  if (server_type == "iis") return kIis;
  if (server_type == "envoy") return kEnvoy;
  return kEveryServer;
}

// One sample of a counter.  The rows of one family are adjacent and carry the
// same help text.
struct CounterRow {
  const char* family;
  const char* help;
  const char* labels;  // without braces, "" for none
  const char* statistic;
  int servers = kEveryServer;
};

constexpr char kRewrites[] = "pagespeed_module_rewrites_total";
constexpr char kRewritesHelp[] =
    "Optimizations of a resource that were run, or dropped because the server "
    "was busy.";
constexpr char kPageOptimizations[] =
    "pagespeed_module_page_optimizations_total";
constexpr char kPageOptimizationsHelp[] =
    "Optimizations wanted for a page, by whether the result, stored or new, "
    "was there in time to be used in that page. Not a cache hit rate, and not "
    "to be divided by rewrite_cache_misses_total.";
constexpr char kOptimizations[] = "pagespeed_module_optimizations_total";
constexpr char kOptimizationsHelp[] =
    "Images, stylesheets and scripts the module optimized itself, inline "
    "blocks included. Counted when optimized, not when served; js counts every "
    "script minified without an error, also one that did not get smaller.";
constexpr char kOriginalBytes[] =
    "pagespeed_module_original_bytes_served_total";
constexpr char kOriginalBytesHelp[] =
    "Size of the originals behind the responses the module optimized itself, "
    "counted per response sent. Answers from the optimizer's cache are in the "
    "optimizer's pagespeed_original_bytes_served_total.";
constexpr char kOptimizedBytes[] =
    "pagespeed_module_optimized_bytes_served_total";
constexpr char kOptimizedBytesHelp[] =
    "Size of the responses the module optimized itself, before compression, "
    "counted per response sent.";
constexpr char kInPlace[] = "pagespeed_module_inplace_requests_total";
constexpr char kInPlaceHelp[] =
    "Requests for a resource under its own URL, by what the module's own cache "
    "had for it.";
constexpr char kOptimizerRequests[] =
    "pagespeed_module_optimizer_requests_total";
constexpr char kOptimizerRequestsHelp[] =
    "Requests looked up in the optimizer's cache: answered with an optimized "
    "copy, with the stored original, or declined and sent on to the site.";
constexpr char kNotifications[] =
    "pagespeed_module_optimizer_notifications_total";
constexpr char kNotificationsHelp[] =
    "Follow-up notifications to the optimizer: for a better fitting copy "
    "(fallback), an expired one (refresh) or a missing one (heal). A rising "
    "failed count means the optimizer cannot be reached.";
constexpr char kHttpCache[] = "pagespeed_module_http_cache_lookups_total";
constexpr char kHttpCacheHelp[] = "Lookups in the module's HTTP cache.";
constexpr char kDiskCache[] = "pagespeed_module_disk_cache_lookups_total";
constexpr char kDiskCacheHelp[] =
    "Lookups in the module's cache on disk. Always the whole server's.";
constexpr char kFetches[] = "pagespeed_module_resource_fetches_total";
constexpr char kFetchesHelp[] = "Resources fetched in order to optimize them.";
constexpr char kHtmlResponses[] = "pagespeed_module_html_responses_total";
constexpr char kHtmlResponsesHelp[] =
    "HTML pages and Markdown answers sent with status 200, by client: an AI "
    "agent with a verified signature, an AI agent by its User-Agent, or "
    "anything else. Counted while AgentClassCounters is on.";
constexpr char kHtmlCacheServed[] = "pagespeed_module_html_cache_served_total";
constexpr char kHtmlCacheServedHelp[] =
    "Pages answered from the HTML cache, as HTML or as Markdown.";
constexpr char kBreaker[] = "pagespeed_module_html_cache_breaker_trips_total";
constexpr char kBreakerHelp[] =
    "Times the HTML cache's circuit breaker tripped, by class of the check "
    "that failed. Each server process counts for itself, so one incident can "
    "add more than one.";

constexpr CounterRow kCounters[] = {
    {"pagespeed_module_html_rewrites_total", "HTML pages rewritten.", "",
     "total_rewrite_count"},
    {kRewrites, kRewritesHelp, "result=\"executed\"", "num_rewrites_executed"},
    {kRewrites, kRewritesHelp, "result=\"dropped\"", "num_rewrites_dropped"},
    {kPageOptimizations, kPageOptimizationsHelp, "result=\"in_time\"",
     "rewrite_cached_output_hits"},
    {kPageOptimizations, kPageOptimizationsHelp, "result=\"missed_deadline\"",
     "rewrite_cached_output_missed_deadline"},
    {"pagespeed_module_rewrite_cache_misses_total",
     "Lookups of a stored optimization result where nothing usable was "
     "stored. A stored result that has expired or is outdated is not counted, "
     "and there is no matching count of hits; not to be divided by "
     "page_optimizations_total.",
     "", "rewrite_cached_output_misses"},
    {kOptimizations, kOptimizationsHelp, "type=\"css\"",
     "css_filter_blocks_rewritten"},
    {kOptimizations, kOptimizationsHelp, "type=\"js\"",
     "javascript_blocks_minified"},
    {kOptimizations, kOptimizationsHelp, "type=\"image\"", "image_rewrites"},
    {kOriginalBytes, kOriginalBytesHelp, "type=\"css\"",
     "css_served_original_bytes"},
    {kOriginalBytes, kOriginalBytesHelp, "type=\"js\"",
     "javascript_served_original_bytes"},
    {kOriginalBytes, kOriginalBytesHelp, "type=\"image\"",
     "image_served_original_bytes"},
    {kOptimizedBytes, kOptimizedBytesHelp, "type=\"css\"",
     "css_served_optimized_bytes"},
    {kOptimizedBytes, kOptimizedBytesHelp, "type=\"js\"",
     "javascript_served_optimized_bytes"},
    {kOptimizedBytes, kOptimizedBytesHelp, "type=\"image\"",
     "image_served_optimized_bytes"},
    {kInPlace, kInPlaceHelp, "result=\"served\"", "ipro_served", kAllButEnvoy},
    {kInPlace, kInPlaceHelp, "result=\"not_in_cache\"", "ipro_not_in_cache",
     kAllButEnvoy},
    {kInPlace, kInPlaceHelp, "result=\"not_rewritable\"", "ipro_not_rewritable",
     kNginxApache},
    {kOptimizerRequests, kOptimizerRequestsHelp, "result=\"optimized\"",
     "ipro_daemon_served", kAllButEnvoy},
    {kOptimizerRequests, kOptimizerRequestsHelp, "result=\"original\"",
     "ipro_daemon_served_original", kAllButEnvoy},
    {kOptimizerRequests, kOptimizerRequestsHelp, "result=\"declined\"",
     "ipro_daemon_fallthrough", kAllButEnvoy},
    {kNotifications, kNotificationsHelp, "reason=\"fallback\",result=\"sent\"",
     "ipro_daemon_fallback_notified", kAllButEnvoy},
    {kNotifications, kNotificationsHelp,
     "reason=\"fallback\",result=\"failed\"",
     "ipro_daemon_fallback_notify_failed", kAllButEnvoy},
    {kNotifications, kNotificationsHelp, "reason=\"refresh\",result=\"sent\"",
     "ipro_daemon_refresh_notified", kAllButEnvoy},
    {kNotifications, kNotificationsHelp, "reason=\"refresh\",result=\"failed\"",
     "ipro_daemon_refresh_notify_failed", kAllButEnvoy},
    {kNotifications, kNotificationsHelp, "reason=\"heal\",result=\"sent\"",
     "ipro_daemon_heal_notified", kAllButEnvoy},
    {kNotifications, kNotificationsHelp, "reason=\"heal\",result=\"failed\"",
     "ipro_daemon_heal_notify_failed", kAllButEnvoy},
    {kHttpCache, kHttpCacheHelp, "result=\"hit\"", "cache_hits"},
    {kHttpCache, kHttpCacheHelp, "result=\"miss\"", "cache_misses"},
    {kDiskCache, kDiskCacheHelp, "result=\"hit\"", "cyclone_cache_hits"},
    {kDiskCache, kDiskCacheHelp, "result=\"miss\"", "cyclone_cache_misses"},
    {"pagespeed_module_disk_cache_write_failures_total",
     "Writes the module's cache on disk could not store. Always the whole "
     "server's.",
     "", "cyclone_cache_failures"},
    {kFetches, kFetchesHelp, "result=\"success\"",
     "num_resource_fetch_successes"},
    {kFetches, kFetchesHelp, "result=\"failure\"",
     "num_resource_fetch_failures"},
    {"pagespeed_module_purges_refused_total",
     "Purges over the network that were refused: by BlockPurges, or because a "
     "public console purges only for the server itself.",
     "", "purges_blocked"},
    {kHtmlResponses, kHtmlResponsesHelp, "client=\"signed_agent\"",
     "daemon_html_agent_class_c1", kNginxApache},
    {kHtmlResponses, kHtmlResponsesHelp, "client=\"agent\"",
     "daemon_html_agent_class_c3"},
    {kHtmlResponses, kHtmlResponsesHelp, "client=\"other\"",
     "daemon_html_agent_class_c4"},
    {"pagespeed_module_html_cache_stored_total",
     "Pages stored in the HTML cache.", "", "daemon_html_stored", kAllButEnvoy},
    {kHtmlCacheServed, kHtmlCacheServedHelp, "format=\"html\"",
     "daemon_html_served_html", kNginxApache},
    {kHtmlCacheServed, kHtmlCacheServedHelp, "format=\"markdown\"",
     "daemon_markdown_served", kAllButEnvoy},
    {kBreaker, kBreakerHelp, "class=\"hit_path\"",
     "daemon_html_breaker_tripped_hit_path", kAllButEnvoy},
    {kBreaker, kBreakerHelp, "class=\"content\"",
     "daemon_html_breaker_tripped_content", kAllButEnvoy},
};

// Bucket bounds in the statistic's own unit.  Each is an edge of the
// statistic's buckets (at most two significant digits, see
// Histogram::SetTwoDigitBuckets), so the count below a bound is exact.  The
// source buckets include their start, not their end: a value exactly on a
// bound is counted in the next one.
constexpr int64 kLatencyMsBounds[] = {5,    10,   25,   50,    100,   250,  500,
                                      1000, 2500, 5000, 10000, 30000, 60000};
constexpr int64 kPageMsBounds[] = {100,  200,  500,  800,  1200,  1800,  2500,
                                   3000, 4000, 6000, 8000, 10000, 20000, 60000};
constexpr int64 kInpMsBounds[] = {16,  50,  100,  200,  300, 400,
                                  500, 750, 1000, 2000, 5000};
constexpr int64 kLatencyUsBounds[] = {
    100,   250,    500,    1000,   2500,    5000,    10000,  25000,
    50000, 100000, 250000, 500000, 1000000, 2500000, 5000000};
constexpr int64 kClsMilliBounds[] = {10, 25, 50, 100, 150, 200, 250, 500, 1000};

struct Bounds {
  const int64* values;
  size_t size;
};

template <size_t N>
constexpr Bounds MakeBounds(const int64 (&values)[N]) {
  return Bounds{values, N};
}

struct HistogramRow {
  const char* family;
  const char* help;
  const char* labels;
  const char* statistic;
  int decimals;  // the statistic counts in units of 10^-decimals
  Bounds bounds;
  int servers = kEveryServer;
};

constexpr char kHtmlDuration[] =
    "pagespeed_module_html_response_duration_seconds";
constexpr char kHtmlDurationHelp[] =
    "Time from the module's first look at a request for a page until its "
    "response is complete, on sites with the HTML cache and AgentClassCounters "
    "on: served as HTML from the cache, missed, ineligible (kept from it) or "
    "uncached (never looked up), for any AI agent, signed ones included, and "
    "for other clients. Markdown answers are not in it.";

constexpr HistogramRow kHistograms[] = {
    {"pagespeed_module_html_rewrite_duration_seconds",
     "Time from the start to the end of rewriting an HTML page, waiting for "
     "the site included.",
     "", "Rewrite Latency Histogram", 3, MakeBounds(kLatencyMsBounds)},
    {"pagespeed_module_backend_first_byte_seconds",
     "Time to the first byte of a response the module fetched from another "
     "server to answer a request, as a proxy does (MapProxyDomain).",
     "", "Backend Fetch First Byte Latency Histogram", 3,
     MakeBounds(kLatencyMsBounds), kNginxApache},
    {kHtmlDuration, kHtmlDurationHelp,
     "outcome=\"served\",client=\"any_agent\"",
     "daemon_html_latency_served_agent_us", 6, MakeBounds(kLatencyUsBounds),
     kNginxApache},
    {kHtmlDuration, kHtmlDurationHelp, "outcome=\"served\",client=\"other\"",
     "daemon_html_latency_served_browser_us", 6, MakeBounds(kLatencyUsBounds),
     kNginxApache},
    {kHtmlDuration, kHtmlDurationHelp, "outcome=\"miss\",client=\"any_agent\"",
     "daemon_html_latency_miss_agent_us", 6, MakeBounds(kLatencyUsBounds),
     kAllButEnvoy},
    {kHtmlDuration, kHtmlDurationHelp, "outcome=\"miss\",client=\"other\"",
     "daemon_html_latency_miss_browser_us", 6, MakeBounds(kLatencyUsBounds),
     kAllButEnvoy},
    {kHtmlDuration, kHtmlDurationHelp,
     "outcome=\"ineligible\",client=\"any_agent\"",
     "daemon_html_latency_ineligible_agent_us", 6, MakeBounds(kLatencyUsBounds),
     kAllButEnvoy},
    {kHtmlDuration, kHtmlDurationHelp,
     "outcome=\"ineligible\",client=\"other\"",
     "daemon_html_latency_ineligible_browser_us", 6,
     MakeBounds(kLatencyUsBounds), kAllButEnvoy},
    {kHtmlDuration, kHtmlDurationHelp,
     "outcome=\"uncached\",client=\"any_agent\"",
     "daemon_html_latency_uncached_agent_us", 6, MakeBounds(kLatencyUsBounds),
     kAllButEnvoy},
    {kHtmlDuration, kHtmlDurationHelp, "outcome=\"uncached\",client=\"other\"",
     "daemon_html_latency_uncached_browser_us", 6, MakeBounds(kLatencyUsBounds),
     kAllButEnvoy},
    {"pagespeed_module_beacon_page_load_seconds",
     "Page load time reported by browsers (add_instrumentation).", "",
     "Beacon Reported Load Time (ms)", 3, MakeBounds(kPageMsBounds),
     kAllButEnvoy},
    {"pagespeed_module_beacon_lcp_seconds",
     "Largest Contentful Paint reported by browsers (add_instrumentation).", "",
     "Beacon Reported LCP (ms)", 3, MakeBounds(kPageMsBounds), kAllButEnvoy},
    {"pagespeed_module_beacon_ttfb_seconds",
     "Time to first byte reported by browsers (add_instrumentation).", "",
     "Beacon Reported TTFB (ms)", 3, MakeBounds(kPageMsBounds), kAllButEnvoy},
    {"pagespeed_module_beacon_inp_seconds",
     "Interaction to Next Paint reported by browsers (add_instrumentation).",
     "", "Beacon Reported INP (ms)", 3, MakeBounds(kInpMsBounds), kAllButEnvoy},
    {"pagespeed_module_beacon_cls",
     "Cumulative Layout Shift reported by browsers (add_instrumentation).", "",
     "Beacon Reported CLS (milli-units)", 3, MakeBounds(kClsMilliBounds),
     kAllButEnvoy},
};

// `value` units of 10^-decimals as an exact decimal: (46240, 3) is "46.24".
// Written digit by digit, so no locale and no rounding is involved.
GoogleString Decimal(int64 value, int decimals) {
  int64 scale = 1;
  for (int i = 0; i < decimals; ++i) scale *= 10;
  GoogleString out;
  if (value < 0) {
    out = "-";
    value = -value;
  }
  StrAppend(&out, Integer64ToString(value / scale));
  int64 fraction = value % scale;
  if (fraction != 0) {
    out += '.';
    while (fraction != 0) {
      scale /= 10;
      out += static_cast<char>('0' + fraction / scale);
      fraction %= scale;
    }
  }
  return out;
}

void AppendHeader(StringPiece family, StringPiece help, StringPiece type,
                  GoogleString* out) {
  StrAppend(out, "# HELP ", family, " ", help, "\n");
  StrAppend(out, "# TYPE ", family, " ", type, "\n");
}

void AppendSample(StringPiece name, StringPiece labels, StringPiece value,
                  GoogleString* out) {
  StrAppend(out, name);
  if (!labels.empty()) StrAppend(out, "{", labels, "}");
  StrAppend(out, " ", value, "\n");
}

// False when there is no such statistic or it could not be attached.
bool ReadCounter(Statistics* statistics, const char* name, int64* value) {
  if (Variable* variable = statistics->FindVariable(name)) {
    *value = variable->Get();
  } else if (TimedVariable* timed = statistics->FindTimedVariable(name)) {
    *value = timed->Get(TimedVariable::START);
  } else {
    return false;
  }
  return *value >= 0;
}

void AppendHistogram(const HistogramRow& row, Histogram* histogram,
                     const HistogramSnapshot& snapshot, GoogleString* out) {
  const GoogleString bucket = StrCat(row.family, "_bucket");
  const GoogleString prefix =
      row.labels[0] == '\0' ? GoogleString() : StrCat(row.labels, ",");
  double cumulative = 0;
  size_t next = 0;
  for (size_t b = 0; b < row.bounds.size; ++b) {
    const int64 bound = row.bounds.values[b];
    while (next < snapshot.buckets.size() &&
           histogram->BucketLimit(static_cast<int>(next)) <=
               static_cast<double>(bound)) {
      cumulative += snapshot.buckets[next++];
    }
    AppendSample(bucket,
                 StrCat(prefix, "le=\"", Decimal(bound, row.decimals), "\""),
                 Integer64ToString(static_cast<int64>(cumulative)), out);
  }
  const GoogleString count =
      Integer64ToString(static_cast<int64>(snapshot.count));
  AppendSample(bucket, StrCat(prefix, "le=\"+Inf\""), count, out);
  AppendSample(StrCat(row.family, "_sum"), row.labels,
               Decimal(std::llround(snapshot.sum), row.decimals), out);
  AppendSample(StrCat(row.family, "_count"), row.labels, count, out);
}

void AppendHosts(const std::vector<PrometheusHostRow>& hosts,
                 StringPiece family, StringPiece help,
                 int64 PrometheusHostRow::* field, GoogleString* out) {
  AppendHeader(family, help, "counter", out);
  for (const PrometheusHostRow& row : hosts) {
    AppendSample(family,
                 StrCat("host=\"", PrometheusLabelValue(row.host), "\""),
                 Integer64ToString(row.*field), out);
  }
}

}  // namespace

GoogleString PrometheusLabelValue(StringPiece value) {
  if (value.size() > kMaxLabelValueBytes) {
    size_t end = kMaxLabelValueBytes;
    // Not inside a UTF-8 character: value[end] must not continue one.
    while (end > 0 && (static_cast<unsigned char>(value[end]) & 0xC0) == 0x80) {
      --end;
    }
    value = value.substr(0, end);
  }
  GoogleString out;
  for (const char c : value) {
    const unsigned char byte = static_cast<unsigned char>(c);
    if (c == '\\' || c == '"') {
      out += '\\';
      out += c;
    } else if (c == '\n') {
      out += "\\n";
    } else if (byte >= 0x20 && byte != 0x7f) {
      out += c;
    }
  }
  return out;
}

GoogleString PrometheusMetricsText(const PrometheusMetricsInput& input) {
  Statistics* statistics = input.statistics;
  const int server = ServerOf(input.server);
  GoogleString out;
  out.reserve(size_t{32} * 1024);

  static constexpr char kInfo[] = "pagespeed_module_info";
  AppendHeader(kInfo,
               "Version of the module, the web server it runs in, and whether "
               "these metrics are the whole server's or one site's; always 1.",
               "gauge", &out);
  GoogleString labels =
      StrCat("version=\"", PrometheusLabelValue(input.version), "\",server=\"",
             PrometheusLabelValue(input.server));
  StrAppend(&labels, "\",scope=\"", input.whole_server ? "server" : "site",
            "\"");
  AppendSample(kInfo, labels, "1", &out);

  UpDownCounter* start = statistics->FindUpDownCounter("process_start_ms");
  const int64 start_ms = start == nullptr ? 0 : start->Get();
  if (start_ms > 0) {
    static constexpr char kStart[] = "pagespeed_module_start_time_seconds";
    AppendHeader(kStart,
                 "Unix time since which these metrics count: the last start or "
                 "reload of the web server.",
                 "gauge", &out);
    AppendSample(kStart, "", Decimal(start_ms, 3), &out);
  }

  StringPiece family;
  for (const CounterRow& row : kCounters) {
    int64 value = 0;
    if ((row.servers & server) == 0) continue;
    if (!ReadCounter(statistics, row.statistic, &value)) continue;
    if (family != row.family) {
      family = row.family;
      AppendHeader(family, row.help, "counter", &out);
    }
    AppendSample(family, row.labels, Integer64ToString(value), &out);
  }

  if (!input.hosts.empty()) {
    AppendHosts(input.hosts,
                "pagespeed_module_host_original_bytes_served_total",
                "Size of the originals behind the responses the module "
                "optimized itself, per host. Up to 32 hosts, the first in the "
                "configuration; the rest under (other).",
                &PrometheusHostRow::original_bytes, &out);
    AppendHosts(input.hosts,
                "pagespeed_module_host_optimized_bytes_served_total",
                "Size of the responses the module optimized itself, per host.",
                &PrometheusHostRow::optimized_bytes, &out);
  }

  HistogramSnapshot snapshot;
  for (const HistogramRow& row : kHistograms) {
    if ((row.servers & server) == 0) continue;
    Histogram* histogram = statistics->FindHistogram(row.statistic);
    if (histogram == nullptr) continue;
    histogram->GetSnapshot(&snapshot);
    if (snapshot.count < 0) continue;
    if (family != row.family) {
      family = row.family;
      AppendHeader(family, row.help, "histogram", &out);
    }
    AppendHistogram(row, histogram, snapshot, &out);
  }
  return out;
}

void PrometheusStatisticNames(StringVector* scalars, StringVector* histograms) {
  for (const CounterRow& row : kCounters) scalars->push_back(row.statistic);
  for (const HistogramRow& row : kHistograms) {
    histograms->push_back(row.statistic);
  }
}

}  // namespace net_instaweb

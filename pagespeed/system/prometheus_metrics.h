// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The module's metrics in the Prometheus text exposition format (0.0.4).
//
// The metrics are a fixed table (prometheus_metrics.cc), not a dump of the
// statistics: names, types and labels are documented for users and stay as
// they are.  Every name starts with pagespeed_module_.  The optimizer exports
// its own metrics as pagespeed_*, and its served-bytes totals contain the
// answers this module sent from the optimizer's cache, so the two never share
// a name and those answers are not repeated here.

#ifndef PAGESPEED_SYSTEM_PROMETHEUS_METRICS_H_
#define PAGESPEED_SYSTEM_PROMETHEUS_METRICS_H_

#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class Statistics;

// The Content-Type of the answer.
extern const char kPrometheusContentType[];

// At most this many host names in the per-host metrics; the other hosts are
// added up under kPrometheusOtherHosts.
constexpr int kPrometheusHostLimit = 32;
extern const char kPrometheusOtherHosts[];

struct PrometheusHostRow {
  GoogleString host;
  int64 original_bytes = 0;
  int64 optimized_bytes = 0;
};

struct PrometheusMetricsInput {
  Statistics* statistics = nullptr;
  StringPiece version;
  // SystemServerContext::server_type().
  StringPiece server;
  // Whether `statistics` are the whole server's or one site's.
  bool whole_server = true;
  // One row per host name.  Empty: no per-host metrics.
  std::vector<PrometheusHostRow> hosts;
};

// The whole answer.  Left out: a metric this server type never counts, one
// whose statistic is not registered, and one whose shared memory could not be
// attached.
GoogleString PrometheusMetricsText(const PrometheusMetricsInput& input);

// `value` as the text between the quotes of a label value: backslash, double
// quote and newline escaped, other control characters dropped, at most 128
// bytes of `value` and never part of a UTF-8 character.
GoogleString PrometheusLabelValue(StringPiece value);

// The names of the statistics the table reads, for tests.
void PrometheusStatisticNames(StringVector* scalars, StringVector* histograms);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_PROMETHEUS_METRICS_H_

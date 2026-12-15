// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_SERVE_GAPS_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_SERVE_GAPS_H_

#include <cstddef>
#include <cstdint>

namespace net_instaweb {

// What keeps the HTML cache from serving agents, one entry per missing
// piece, each with the line that fixes it.  Serving agents needs all of:
// an optimizer library with C API 1.15 or later, the optimizer worker
// running with agent optimization on and deriving Markdown copies,
// DaemonHtmlCache set to a serve mode, and AgentOptimize on.  Neither
// directive turns on the other: the operator sets both, and each missing
// piece is named.
//
// THE SINGLE SOURCE.  The admin console (console/src/lib/utils/html-cache.ts,
// HTML_CACHE_GAPS) carries a copy of the module rows, and
// test/doctor/serve_gap_tables.py fails CI when a copy drifts from
// kDaemonHtmlServeGapTable.  Every module row has a gauge,
// daemon_html_serve_gap_<code> (RewriteStats::kDaemonHtmlServeGapCodes): the
// time (Unix seconds) a virtual host was last seen with the gap, 0 for never.
// A reader counts a gap as current while that time is at most
// kDaemonHtmlServeGapFreshS old: the module re-stamps a gap at least every
// 30 seconds while it has traffic or ticks, and a fixed gap stops being
// re-stamped.
inline constexpr int kDaemonHtmlServeGapFreshS = 600;
enum class DaemonHtmlServeGap {
  kLibraryMissing,
  kLibraryBelow15,
  kModuleAgentOptimizeOff,
  kModuleReportOnly,
  kWorkerConfigMissing,
  kWorkerAgentOptimizeOff,
  kWorkerHtmlMode,
  kLogDirUnset,
  // A DaemonHtmlCachePolicy line of this virtual host was refused (IIS logs
  // and skips such a line), so the HTML cache stores and serves nothing.
  kPolicyRuleRefused,
  // Found only by pagespeed-doctor, which can see process start times; the
  // module never sets it and has no statistic for it.
  kRestartOrder,
  kCount,
};

enum class DaemonHtmlServeGapSeverity {
  // Agent serving is off until it is fixed; logged as a warning.
  kBlocking,
  // Report-only is the operator's choice: logged as info, never a warning.
  kInfo,
  // Serving is not affected (the decision log is off); a warning.
  kAdvisory,
};

struct DaemonHtmlServeGapRow {
  DaemonHtmlServeGap gap;
  const char* code;
  DaemonHtmlServeGapSeverity severity;
  // True when the module evaluates it (and has its statistic).
  bool module;
  // What is missing, as a log line names it.
  const char* what;
  // The fix, one line.
  const char* fix;
};

// Indexed by DaemonHtmlServeGap.
extern const DaemonHtmlServeGapRow
    kDaemonHtmlServeGapTable[static_cast<size_t>(DaemonHtmlServeGap::kCount)];

const DaemonHtmlServeGapRow& DaemonHtmlServeGapInfo(DaemonHtmlServeGap gap);

// A set of gaps, one bit per DaemonHtmlServeGap.
using DaemonHtmlServeGaps = uint32_t;
inline constexpr DaemonHtmlServeGaps DaemonHtmlServeGapBit(
    DaemonHtmlServeGap gap) {
  return DaemonHtmlServeGaps{1} << static_cast<int>(gap);
}
// The gaps that keep agent serving off.
DaemonHtmlServeGaps DaemonHtmlServeBlockingGaps();

// What the module reads, as it reads it.  The worker values are read only
// when DaemonHtmlServeReadsWorker says so; otherwise they are ignored.
struct DaemonHtmlServeInputs {
  // An optimizer library is loaded, and which serve sets it binds.
  bool library = false;
  bool set14 = false;  // DaemonAbi::HasHtmlServeSet
  bool set15 = false;  // DaemonAbi::HasHtmlServe15Set
  // The engine's own mode is a serve mode, and its AgentOptimize.  These
  // decide serving.
  bool serve_mode = false;
  bool agent_optimize = false;
  // The same two as the operator configured them; they differ from the two
  // above only where a port runs a serving configuration report-only
  // (NewDaemonHtmlEngineForPort), so each is true whenever its engine
  // value is.  They decide only which gaps are named.
  bool configured_serve_mode = false;
  bool configured_agent_optimize = false;
  // The credentialed policy has a stamp (ApplyPolicySettings ran).
  bool policy_stamped = false;
  // The worker, from pagespeed-shared.conf: ReadSharedConfigModuleMarkdown
  // (1, 0, or -1 for no statement), whether ReadSharedConfigHtmlMode is
  // markdown-static or markdown-rendered, and ReadSharedConfigAgentEntitled
  // (1 when on; anything else means off or unknown).  The library answers 0,
  // not -1, when the file is missing, so whether the file is there is read
  // apart: worker_config_present.
  int worker_stated_markdown = -1;
  bool worker_html_mode_markdown = false;
  int worker_entitled = -1;
  bool worker_config_present = false;
  bool log_dir_set = false;
  // A DaemonHtmlCachePolicy line of this configuration was refused: the
  // engine runs report-only whatever was configured.
  bool policy_rule_refused = false;
};

// Whether the worker's published state is read at all: only for a
// configuration that serves, with the serve set bound and, with the 1.15
// set, a stamped policy.  Exactly the reads the engine made before the gap
// table existed.
bool DaemonHtmlServeReadsWorker(const DaemonHtmlServeInputs& in);

struct DaemonHtmlServeState {
  DaemonHtmlServeGaps gaps = 0;
  // Not an operator gap: a configuration that serves (serve mode and
  // AgentOptimize on) had its policy settings not applied, so nothing is
  // stored or served (fails closed).
  bool policy_unstamped = false;
  bool serving = false;
};

DaemonHtmlServeState EvaluateDaemonHtmlServe(const DaemonHtmlServeInputs& in);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_SERVE_GAPS_H_

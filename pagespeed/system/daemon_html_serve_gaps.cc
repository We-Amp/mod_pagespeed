// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_serve_gaps.h"

namespace net_instaweb {

namespace {

constexpr DaemonHtmlServeGapSeverity kBlocking =
    DaemonHtmlServeGapSeverity::kBlocking;
constexpr DaemonHtmlServeGapSeverity kInfo = DaemonHtmlServeGapSeverity::kInfo;
constexpr DaemonHtmlServeGapSeverity kAdvisory =
    DaemonHtmlServeGapSeverity::kAdvisory;

}  // namespace

// Public operator text: plain and short.  test/doctor/serve_gap_tables.py
// reads the rows between the markers; keep one row per brace pair.
// BEGIN SERVE GAP TABLE
const DaemonHtmlServeGapRow kDaemonHtmlServeGapTable[static_cast<size_t>(
    DaemonHtmlServeGap::kCount)] = {
    {DaemonHtmlServeGap::kLibraryMissing, "library_missing", kBlocking, true,
     "no optimizer library is loaded",
     "Install pagespeed-optimizer, set DaemonSocketPath, then restart "
     "the web server."},
    {DaemonHtmlServeGap::kLibraryBelow15, "library_below_1_15", kBlocking, true,
     "the optimizer library is older than C API 1.15",
     "Upgrade pagespeed-optimizer to C API 1.15 or later, restart it, "
     "then restart (not reload) the web server."},
    {DaemonHtmlServeGap::kModuleAgentOptimizeOff, "module_agent_optimize_off",
     kBlocking, true, "AgentOptimize is off",
     "Add AgentOptimize on next to DaemonHtmlCache, at server or "
     "virtual-host level."},
    {DaemonHtmlServeGap::kModuleReportOnly, "module_report_only", kInfo, true,
     "DaemonHtmlCache is report-only",
     "To serve agents, set DaemonHtmlCache serve-variants after "
     "reading the report-only counters."},
    {DaemonHtmlServeGap::kWorkerConfigMissing, "worker_config_missing",
     kBlocking, true, "the optimizer's pagespeed-shared.conf cannot be read",
     "Start the optimizer on the volume named by DaemonVolumePath."},
    {DaemonHtmlServeGap::kWorkerAgentOptimizeOff, "worker_agent_optimize_off",
     kBlocking, true, "the optimizer runs with agent optimization off",
     "Start the optimizer with --agent-optimize (Docker: "
     "PAGESPEED_AGENT_OPTIMIZE=true) and restart it."},
    {DaemonHtmlServeGap::kWorkerHtmlMode, "worker_html_mode", kBlocking, true,
     "the optimizer does not derive Markdown copies of stored pages",
     "Upgrade pagespeed-optimizer (C API 1.17 derives them in html_mode "
     "full), or set html_mode to markdown-static on the optimizer."},
    {DaemonHtmlServeGap::kLogDirUnset, "logdir_unset", kAdvisory, true,
     "LogDir is not set, so the decision log is off",
     "Set LogDir to a directory the web server user can write, for "
     "the decision log."},
    {DaemonHtmlServeGap::kPolicyRuleRefused, "policy_rule_refused", kBlocking,
     true,
     "a DaemonHtmlCachePolicy line was refused, so the HTML cache stores "
     "and serves nothing",
     "Correct or remove the refused DaemonHtmlCachePolicy line named in "
     "the server's log, then restart the web server."},
    {DaemonHtmlServeGap::kRestartOrder, "restart_order", kAdvisory, false,
     "the web server still uses an optimizer library that was "
     "replaced",
     "Restart pagespeed-optimizer, then restart (not reload) the web "
     "server."},
};
// END SERVE GAP TABLE

const DaemonHtmlServeGapRow& DaemonHtmlServeGapInfo(DaemonHtmlServeGap gap) {
  return kDaemonHtmlServeGapTable[static_cast<size_t>(gap)];
}

DaemonHtmlServeGaps DaemonHtmlServeBlockingGaps() {
  DaemonHtmlServeGaps blocking = 0;
  for (const DaemonHtmlServeGapRow& row : kDaemonHtmlServeGapTable) {
    if (row.severity == DaemonHtmlServeGapSeverity::kBlocking) {
      blocking |= DaemonHtmlServeGapBit(row.gap);
    }
  }
  return blocking;
}

bool DaemonHtmlServeReadsWorker(const DaemonHtmlServeInputs& in) {
  return in.library && in.set14 && in.serve_mode && in.agent_optimize &&
         !(in.set15 && !in.policy_stamped);
}

DaemonHtmlServeState EvaluateDaemonHtmlServe(const DaemonHtmlServeInputs& in) {
  DaemonHtmlServeState state;
  auto add = [&state](DaemonHtmlServeGap gap) {
    state.gaps |= DaemonHtmlServeGapBit(gap);
  };
  // The library and the module, for a configuration that asks to serve.
  if (in.configured_serve_mode) {
    if (!in.library) {
      add(DaemonHtmlServeGap::kLibraryMissing);
    } else if (!in.set14 || !in.set15) {
      add(DaemonHtmlServeGap::kLibraryBelow15);
    }
    if (!in.configured_agent_optimize) {
      add(DaemonHtmlServeGap::kModuleAgentOptimizeOff);
    }
  } else if (in.configured_agent_optimize) {
    add(DaemonHtmlServeGap::kModuleReportOnly);
  }
  // Named whatever else is configured: the cache of this virtual host is
  // closed until the line is corrected.
  if (in.policy_rule_refused) add(DaemonHtmlServeGap::kPolicyRuleRefused);
  // Only a configuration that serves needs the stamp: a port that runs a
  // configuration report-only never applies its policy settings.
  state.policy_unstamped = in.serve_mode && in.agent_optimize && in.library &&
                           in.set14 && in.set15 && !in.policy_stamped;
  // The worker: only once the module asks to serve, as before.
  const bool reads_worker = DaemonHtmlServeReadsWorker(in);
  if (reads_worker) {
    // The worker's own statement (C API 1.17) when it makes one; otherwise
    // only a markdown-* html_mode means it derives the copies.
    const bool markdown = in.worker_stated_markdown >= 0
                              ? in.worker_stated_markdown == 1
                              : in.worker_html_mode_markdown;
    // Only agent optimization reported on (1) serves, as before.  When it is
    // not, a missing pagespeed-shared.conf is the reason to name: the
    // optimizer has not started on this volume.
    if (in.worker_entitled != 1 && !in.worker_config_present) {
      add(DaemonHtmlServeGap::kWorkerConfigMissing);
    } else {
      if (in.worker_entitled != 1) {
        add(DaemonHtmlServeGap::kWorkerAgentOptimizeOff);
      }
      if (!markdown) add(DaemonHtmlServeGap::kWorkerHtmlMode);
    }
  }
  if (!in.log_dir_set) add(DaemonHtmlServeGap::kLogDirUnset);
  state.serving = in.serve_mode && in.agent_optimize && reads_worker &&
                  !state.policy_unstamped &&
                  (state.gaps & DaemonHtmlServeBlockingGaps()) == 0;
  return state;
}

}  // namespace net_instaweb

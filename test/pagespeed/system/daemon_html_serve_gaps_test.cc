// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The missing-piece table, and the proof that naming every missing piece
// changed no serve decision: for every combination of what the module reads,
// EvaluateDaemonHtmlServe serves exactly when the earlier if-chain did, and
// reads the worker exactly when it did.

#include "pagespeed/system/daemon_html_serve_gaps.h"

#include <set>
#include <string>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// The serve decision exactly as DaemonHtmlEngine::ReadConditions made it
// before the gap table, restated over the same inputs, line for line:
//   set      = abi != nullptr && abi->HasHtmlServeSet()
//   below15  = Serve15SetMissing()
//   if (!set) ...                                   no worker read
//   else if (mode < serve-variants || !AgentOptimize) no worker read
//   else if (HasHtmlServe15Set() && policy_stamp == 0) no worker read
//   else { markdown = stated >= 0 ? stated == 1 : markdown-* html_mode;
//          entitled = ReadSharedConfigAgentEntitled == 1; }
//   now_serving = set && markdown && entitled && !below15
bool OldServing(const DaemonHtmlServeInputs& in, bool* reads_worker) {
  const bool set = in.library && in.set14;
  const bool below15 = in.serve_mode && in.library && in.set14 && !in.set15;
  bool markdown = false;
  bool entitled = false;
  *reads_worker = false;
  if (!set) {
  } else if (!in.serve_mode || !in.agent_optimize) {
  } else if (in.set15 && !in.policy_stamped) {
  } else {
    *reads_worker = true;
    markdown = in.worker_stated_markdown >= 0 ? in.worker_stated_markdown == 1
                                              : in.worker_html_mode_markdown;
    entitled = in.worker_entitled == 1;
  }
  return set && markdown && entitled && !below15;
}

// One row of the truth table: everything the module knows before it reads
// the worker, one bit each.
enum ModuleBit {
  kLibrary,
  kSet14,
  kSet15,
  kServeMode,
  kAgentOptimize,
  kStamped,
  kConfiguredServeMode,
  kConfiguredAgentOptimize,
  kLogDir,
  kModuleBits,
};
const char* const kModuleBitNames[kModuleBits] = {
    "library",       "set14",   "set15",    "serveMode",
    "agentOptimize", "stamped", "cfgServe", "cfgAgentOptimize",
    "logDir"};

DaemonHtmlServeInputs ModuleInputs(int row) {
  auto bit = [row](ModuleBit b) { return (row >> b) & 1; };
  DaemonHtmlServeInputs in;
  in.library = bit(kLibrary);
  in.set14 = bit(kSet14);
  in.set15 = bit(kSet15);
  in.serve_mode = bit(kServeMode);
  in.agent_optimize = bit(kAgentOptimize);
  in.policy_stamped = bit(kStamped);
  in.configured_serve_mode = bit(kConfiguredServeMode);
  in.configured_agent_optimize = bit(kConfiguredAgentOptimize);
  in.log_dir_set = bit(kLogDir);
  return in;
}

// A port only ever lowers what was configured (NewDaemonHtmlEngineForPort
// runs a serving configuration report-only), never raises it.
bool Reachable(const DaemonHtmlServeInputs& in) {
  return (!in.serve_mode || in.configured_serve_mode) &&
         (!in.agent_optimize || in.configured_agent_optimize);
}

std::string RowName(const testing::TestParamInfo<int>& info) {
  std::string name;
  for (int b = 0; b < kModuleBits; ++b) {
    if (!name.empty()) name += "_";
    name += kModuleBitNames[b];
    name += ((info.param >> b) & 1) ? "1" : "0";
  }
  return name;
}

class DaemonHtmlServeTruthTable : public testing::TestWithParam<int> {};

// Each module row against every worker state: stated -1/0/1, html_mode
// markdown-* or not, entitled -1/0/1/2 (only 1 is "on"), and
// pagespeed-shared.conf there or not.
TEST_P(DaemonHtmlServeTruthTable, ServeDecisionIsUnchanged) {
  DaemonHtmlServeInputs in = ModuleInputs(GetParam());
  if (!Reachable(in)) GTEST_SKIP() << "a port never raises the configuration";
  for (int stated : {-1, 0, 1}) {
    for (bool html_mode_markdown : {false, true}) {
      for (int entitled : {-1, 0, 1, 2}) {
        for (bool config_present : {false, true}) {
          in.worker_stated_markdown = stated;
          in.worker_html_mode_markdown = html_mode_markdown;
          in.worker_entitled = entitled;
          in.worker_config_present = config_present;
          SCOPED_TRACE(testing::Message()
                       << "stated=" << stated << " html_mode_markdown="
                       << html_mode_markdown << " entitled=" << entitled
                       << " config_present=" << config_present);
          bool old_reads = false;
          const bool old_serving = OldServing(in, &old_reads);
          const DaemonHtmlServeState state = EvaluateDaemonHtmlServe(in);
          // The invariant: the same decision, from the same reads.
          EXPECT_EQ(old_serving, state.serving);
          EXPECT_EQ(old_reads, DaemonHtmlServeReadsWorker(in));
          // And the table states it: a configuration that serves serves
          // exactly when nothing blocking is missing.
          if (in.serve_mode && in.agent_optimize &&
              in.configured_serve_mode == in.serve_mode &&
              in.configured_agent_optimize == in.agent_optimize) {
            EXPECT_EQ(state.serving,
                      (state.gaps & DaemonHtmlServeBlockingGaps()) == 0 &&
                          !state.policy_unstamped);
          }
          // Not serving always has a reason.
          if (!state.serving && in.configured_serve_mode) {
            EXPECT_TRUE((state.gaps & DaemonHtmlServeBlockingGaps()) != 0 ||
                        state.policy_unstamped || !in.serve_mode ||
                        !in.agent_optimize);
          }
          // Serving never comes with a blocking gap.
          if (state.serving) {
            EXPECT_EQ(0u, state.gaps & DaemonHtmlServeBlockingGaps());
          }
        }
      }
    }
  }
}

INSTANTIATE_TEST_SUITE_P(AllModuleRows, DaemonHtmlServeTruthTable,
                         testing::Range(0, 1 << kModuleBits), RowName);

// Everything in place: serving, nothing missing.
DaemonHtmlServeInputs AllInPlace() {
  DaemonHtmlServeInputs in;
  in.library = in.set14 = in.set15 = true;
  in.serve_mode = in.configured_serve_mode = true;
  in.agent_optimize = in.configured_agent_optimize = true;
  in.policy_stamped = true;
  in.worker_stated_markdown = 1;
  in.worker_entitled = 1;
  in.worker_config_present = true;
  in.log_dir_set = true;
  return in;
}

DaemonHtmlServeGaps Bit(DaemonHtmlServeGap gap) {
  return DaemonHtmlServeGapBit(gap);
}

TEST(DaemonHtmlServeGapsTest, EachMissingPieceAlone) {
  EXPECT_TRUE(EvaluateDaemonHtmlServe(AllInPlace()).serving);
  EXPECT_EQ(0u, EvaluateDaemonHtmlServe(AllInPlace()).gaps);

  struct Case {
    const char* what;
    void (*knock_out)(DaemonHtmlServeInputs*);
    DaemonHtmlServeGaps want;
    bool serving;
  };
  const Case cases[] = {
      {"no library", [](DaemonHtmlServeInputs* in) { in->library = false; },
       Bit(DaemonHtmlServeGap::kLibraryMissing), false},
      {"1.14 only", [](DaemonHtmlServeInputs* in) { in->set15 = false; },
       Bit(DaemonHtmlServeGap::kLibraryBelow15), false},
      {"below 1.14",
       [](DaemonHtmlServeInputs* in) { in->set14 = in->set15 = false; },
       Bit(DaemonHtmlServeGap::kLibraryBelow15), false},
      {"AgentOptimize off",
       [](DaemonHtmlServeInputs* in) {
         in->agent_optimize = in->configured_agent_optimize = false;
       },
       Bit(DaemonHtmlServeGap::kModuleAgentOptimizeOff), false},
      {"report-only",
       [](DaemonHtmlServeInputs* in) {
         in->serve_mode = in->configured_serve_mode = false;
       },
       Bit(DaemonHtmlServeGap::kModuleReportOnly), false},
      // The library answers 0 for a missing file; the file is looked at.
      {"no shared config",
       [](DaemonHtmlServeInputs* in) {
         in->worker_entitled = 0;
         in->worker_config_present = false;
         in->worker_stated_markdown = -1;
       },
       Bit(DaemonHtmlServeGap::kWorkerConfigMissing), false},
      {"worker agent-optimize off",
       [](DaemonHtmlServeInputs* in) { in->worker_entitled = 0; },
       Bit(DaemonHtmlServeGap::kWorkerAgentOptimizeOff), false},
      // Only 1 is "on", as before.
      {"worker answers 2",
       [](DaemonHtmlServeInputs* in) { in->worker_entitled = 2; },
       Bit(DaemonHtmlServeGap::kWorkerAgentOptimizeOff), false},
      {"worker states no copies",
       [](DaemonHtmlServeInputs* in) { in->worker_stated_markdown = 0; },
       Bit(DaemonHtmlServeGap::kWorkerHtmlMode), false},
      {"older worker, html_mode full",
       [](DaemonHtmlServeInputs* in) {
         in->worker_stated_markdown = -1;
         in->worker_html_mode_markdown = false;
       },
       Bit(DaemonHtmlServeGap::kWorkerHtmlMode), false},
      // The decision log is off, serving is not.
      {"no LogDir", [](DaemonHtmlServeInputs* in) { in->log_dir_set = false; },
       Bit(DaemonHtmlServeGap::kLogDirUnset), true},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.what);
    DaemonHtmlServeInputs in = AllInPlace();
    c.knock_out(&in);
    const DaemonHtmlServeState state = EvaluateDaemonHtmlServe(in);
    EXPECT_EQ(c.want, state.gaps);
    EXPECT_EQ(c.serving, state.serving);
    EXPECT_FALSE(state.policy_unstamped);
  }
}

TEST(DaemonHtmlServeGapsTest, EveryPieceTheModuleCanSeeIsNamedAtOnce) {
  // A serve mode without AgentOptimize, on a port that runs it report-only,
  // with no library: both are named.
  DaemonHtmlServeInputs in;
  in.configured_serve_mode = true;
  const DaemonHtmlServeState state = EvaluateDaemonHtmlServe(in);
  EXPECT_EQ(Bit(DaemonHtmlServeGap::kLibraryMissing) |
                Bit(DaemonHtmlServeGap::kModuleAgentOptimizeOff) |
                Bit(DaemonHtmlServeGap::kLogDirUnset),
            state.gaps);
  EXPECT_FALSE(state.serving);

  // The worker is read only once the module asks to serve, as before: with
  // AgentOptimize off its state is not looked at.
  DaemonHtmlServeInputs off = AllInPlace();
  off.agent_optimize = off.configured_agent_optimize = false;
  off.worker_entitled = 0;
  EXPECT_FALSE(DaemonHtmlServeReadsWorker(off));
  EXPECT_EQ(Bit(DaemonHtmlServeGap::kModuleAgentOptimizeOff),
            EvaluateDaemonHtmlServe(off).gaps);

  // Two worker pieces at once.
  DaemonHtmlServeInputs worker = AllInPlace();
  worker.worker_entitled = 0;
  worker.worker_stated_markdown = 0;
  EXPECT_EQ(Bit(DaemonHtmlServeGap::kWorkerAgentOptimizeOff) |
                Bit(DaemonHtmlServeGap::kWorkerHtmlMode),
            EvaluateDaemonHtmlServe(worker).gaps);

  // An unstamped policy is not an operator gap, but it does not serve.
  DaemonHtmlServeInputs unstamped = AllInPlace();
  unstamped.policy_stamped = false;
  const DaemonHtmlServeState s = EvaluateDaemonHtmlServe(unstamped);
  EXPECT_TRUE(s.policy_unstamped);
  EXPECT_FALSE(s.serving);
  EXPECT_EQ(0u, s.gaps);
}

TEST(DaemonHtmlServeGapsTest, TheTableIsWellFormed) {
  std::set<std::string> codes;
  std::vector<std::string> module_codes;
  for (size_t i = 0; i < static_cast<size_t>(DaemonHtmlServeGap::kCount); ++i) {
    const DaemonHtmlServeGapRow& row = kDaemonHtmlServeGapTable[i];
    SCOPED_TRACE(row.code);
    EXPECT_EQ(i, static_cast<size_t>(row.gap)) << "rows are in enum order";
    EXPECT_TRUE(codes.insert(row.code).second) << "codes are unique";
    for (const char c : std::string(row.code)) {
      EXPECT_TRUE((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_');
    }
    ASSERT_NE(nullptr, row.what);
    ASSERT_NE(nullptr, row.fix);
    EXPECT_FALSE(std::string(row.what).empty());
    EXPECT_EQ('.', std::string(row.fix).back()) << "a fix is one sentence";
    if (row.module) module_codes.push_back(row.code);
  }
  // Each module row has its statistic, registered in the same order.
  std::vector<std::string> registered;
  for (const char* const* code = RewriteStats::kDaemonHtmlServeGapCodes;
       *code != nullptr; ++code) {
    registered.push_back(*code);
  }
  EXPECT_EQ(module_codes, registered);
  // Only module_report_only is info-level.
  for (const DaemonHtmlServeGapRow& row : kDaemonHtmlServeGapTable) {
    EXPECT_EQ(row.gap == DaemonHtmlServeGap::kModuleReportOnly,
              row.severity == DaemonHtmlServeGapSeverity::kInfo)
        << row.code;
  }
}

}  // namespace
}  // namespace net_instaweb

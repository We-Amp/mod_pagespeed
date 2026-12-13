// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The per-request cost of the HTML cache's agent class on the unknown path
// (a browser User-Agent: every table token is scanned for, none matches),
// against the same work with an empty table.  Both include the counter
// increments such a request pays: its class counter, and one more increment
// standing in for the serve scope's pre-gate counter.
//
// AgentClassCounters (on by default) pays, per HTML page response, one slot
// resolve (the token scan) and one counter increment.  The second and third
// cases measure that per-page path as the ports run it, with the counters in
// SharedMemStatistics (the shared-memory variables Apache and nginx use,
// whose Add takes a mutex) rather than SimpleStats, alone and with several
// threads counting at once.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <thread>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/known_agent_table.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {
namespace {

const char* const kBrowsers[] = {
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, "
    "like Gecko) Chrome/131.0.0.0 Safari/537.36",
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 "
    "(KHTML, like Gecko) Version/18.1 Safari/605.1.15",
    "Mozilla/5.0 (X11; Linux x86_64; rv:133.0) Gecko/20100101 Firefox/133.0",
    "Mozilla/5.0 (iPhone; CPU iPhone OS 18_1 like Mac OS X) AppleWebKit/"
    "605.1.15 (KHTML, like Gecko) Version/18.1 Mobile/15E148 Safari/604.1",
    "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like "
    "Gecko) Chrome/131.0.0.0 Mobile Safari/537.36",
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, "
    "like Gecko) Chrome/131.0.0.0 Safari/537.36 Edg/131.0.0.0",
    "curl/8.5.0",
    "",
};

constexpr int kRounds = 2000000;

double NsPerRequest(const KnownAgentMatcher* matcher,
                    const DaemonHtmlAgentClassCounters* counters,
                    Variable* pregate, int* sink) {
  const size_t n = sizeof(kBrowsers) / sizeof(kBrowsers[0]);
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kRounds; ++i) {
    const DaemonHtmlAgentClass result = ClassifyDaemonHtmlAgent(
        kBrowsers[i % n], DaemonHtmlAgentSignature::kNone, matcher);
    CountDaemonHtmlAgentClass(result, counters);
    pregate->Add(1);
    *sink += result.agent_class;
  }
  const auto end = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(end - start).count() /
         kRounds;
}

TEST(DaemonHtmlAgentClassSpeedTest, UnknownPathAgainstAnEmptyClassifier) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  RewriteStats::InitStats(&stats);
  Variable* pregate = stats.AddVariable("pregate_stand_in");
  // Resolved once, as the engine holds them.
  const DaemonHtmlAgentClassCounters counters(&stats);
  const KnownAgent unused[] = {{"x", 1, KnownAgentKind::kOther}};
  KnownAgentMatcher empty(unused, 0);
  const KnownAgentMatcher* table = &KnownAgentMatcher::Default();
  int sink = 0;
  // Warm both, then alternate so neither run gets the warmer cache.
  NsPerRequest(&empty, &counters, pregate, &sink);
  NsPerRequest(table, &counters, pregate, &sink);
  std::vector<double> empty_ns, table_ns;
  for (int run = 0; run < 5; ++run) {
    empty_ns.push_back(NsPerRequest(&empty, &counters, pregate, &sink));
    table_ns.push_back(NsPerRequest(table, &counters, pregate, &sink));
  }
  std::sort(empty_ns.begin(), empty_ns.end());
  std::sort(table_ns.begin(), table_ns.end());
  printf(
      "agent class, unknown path, %zu tokens, median of 5 x %d requests:\n"
      "  empty classifier + counters: %.1f ns/request\n"
      "  table classifier + counters: %.1f ns/request\n"
      "  classifier cost:             %.1f ns/request\n",
      table->size(), kRounds, empty_ns[2], table_ns[2],
      table_ns[2] - empty_ns[2]);
  EXPECT_EQ(0, sink);
}

// One HTML page as a port counts it: a fresh slot (one per client request),
// resolved from the User-Agent, counted once.
double NsPerPage(const DaemonHtmlAgentClassCounters* counters, int rounds,
                 int offset, int* sink) {
  const size_t n = sizeof(kBrowsers) / sizeof(kBrowsers[0]);
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < rounds; ++i) {
    DaemonHtmlAgentClassSlot slot;
    *sink += slot.Resolve(kBrowsers[(i + offset) % n],
                          DaemonHtmlAgentSignature::kNone);
    slot.CountOnce(counters);
  }
  const auto end = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(end - start).count() / rounds;
}

double Median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

// SharedMemStatistics over in-process shared memory, initialized as the
// root process initializes it.
class SharedMemStats {
 public:
  SharedMemStats()
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        file_system_(threads_.get(), &timer_),
        shm_(threads_.get()),
        stats_(3000, 10, "/stats.log", false, "agent_class_bench", &shm_,
               &handler_, &file_system_, &timer_) {
    RewriteStats::InitStats(&stats_);
    CHECK(stats_.Init(true, &handler_));
  }
  ~SharedMemStats() { stats_.GlobalCleanup(&handler_); }
  Statistics* stats() { return &stats_; }

 private:
  std::unique_ptr<ThreadSystem> threads_;
  NullMessageHandler handler_;
  MockTimer timer_;
  MemFileSystem file_system_;
  InProcessSharedMem shm_;
  SharedMemStatistics stats_;
};

TEST(DaemonHtmlAgentClassSpeedTest, PerPageWithSharedMemCounters) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats simple(threads.get());
  RewriteStats::InitStats(&simple);
  const DaemonHtmlAgentClassCounters simple_counters(&simple);
  SharedMemStats shared;
  const DaemonHtmlAgentClassCounters shared_counters(shared.stats());
  ASSERT_NE(nullptr, shared_counters.c4);
  int sink = 0;
  NsPerPage(nullptr, kRounds, 0, &sink);
  NsPerPage(&simple_counters, kRounds, 0, &sink);
  NsPerPage(&shared_counters, kRounds, 0, &sink);
  std::vector<double> off_ns, simple_ns, shared_ns;
  for (int run = 0; run < 5; ++run) {
    off_ns.push_back(NsPerPage(nullptr, kRounds, 0, &sink));
    simple_ns.push_back(NsPerPage(&simple_counters, kRounds, 0, &sink));
    shared_ns.push_back(NsPerPage(&shared_counters, kRounds, 0, &sink));
  }
  printf(
      "agent class per HTML page (slot resolve + count), browser UAs, "
      "median of 5 x %d pages, 1 thread:\n"
      "  counting off (resolve only):   %.1f ns/page\n"
      "  SimpleStats counters:          %.1f ns/page\n"
      "  SharedMemStatistics counters:  %.1f ns/page\n"
      "  shared-memory increment cost:  %.1f ns/page\n",
      kRounds, Median(off_ns), Median(simple_ns), Median(shared_ns),
      Median(shared_ns) - Median(off_ns));
  EXPECT_EQ(0, sink);
  // 1 warm-up and 5 measured rounds, on c4 (every browser UA is unknown).
  EXPECT_EQ(6 * kRounds,
            shared.stats()->GetVariable(kDaemonHtmlAgentClassC4)->Get());
}

// Several threads count at once into the same shared-memory counter (every
// page is a browser, so all of them hit c4): the worst case for the
// counter's mutex.
TEST(DaemonHtmlAgentClassSpeedTest, SharedMemCountersUnderContention) {
  SharedMemStats shared;
  const DaemonHtmlAgentClassCounters counters(shared.stats());
  for (const int n_threads : {1, 4, 8}) {
    std::vector<double> wall_ns;
    for (int run = 0; run < 5; ++run) {
      const int per_thread = kRounds / n_threads;
      std::vector<int> sinks(n_threads, 0);
      const auto start = std::chrono::steady_clock::now();
      std::vector<std::thread> workers;
      for (int t = 0; t < n_threads; ++t) {
        workers.emplace_back(
            [&, t] { NsPerPage(&counters, per_thread, t, &sinks[t]); });
      }
      for (std::thread& w : workers) w.join();
      const auto end = std::chrono::steady_clock::now();
      // Each thread's own time per page: what a request on it pays.
      wall_ns.push_back(
          std::chrono::duration<double, std::nano>(end - start).count() /
          per_thread);
      for (int sink : sinks) EXPECT_EQ(0, sink);
    }
    printf(
        "agent class per HTML page, SharedMemStatistics, %d thread%s "
        "counting at once, median of 5: %.1f ns/page per thread\n",
        n_threads, n_threads == 1 ? "" : "s", Median(wall_ns));
  }
}

}  // namespace
}  // namespace net_instaweb

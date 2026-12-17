// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The per-page cost of the HTML cache latency histograms on the hot path:
// the start stamp, the end stamp and one sample into a shared-memory
// histogram, as a port pays it for each counted HTML page response.  With
// per-virtual-host statistics (SplitStatistics) a sample is written twice,
// to the host's histogram and the global one; the "split" case measures
// that by recording into two histograms.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {
namespace {

constexpr int kRounds = 2000000;

double Median(std::vector<double> v) {
  std::sort(v.begin(), v.end());
  return v[v.size() / 2];
}

// SharedMemStatistics over in-process shared memory, initialized as the
// root process initializes it.
class SharedMemStats {
 public:
  explicit SharedMemStats(const char* name)
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        file_system_(threads_.get(), &timer_),
        shm_(threads_.get()),
        stats_(3000, 10, "/stats.log", false, name, &shm_, &handler_,
               &file_system_, &timer_) {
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

// One page: start stamp, end stamp, and the sample into `copies` sets of
// histograms (1: global statistics only; 2: per-host and global).
double NsPerPage(const DaemonHtmlLatencyHistograms* a,
                 const DaemonHtmlLatencyHistograms* b, int rounds) {
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < rounds; ++i) {
    const int64 start_us = DaemonHtmlLatencyNowUs();
    const int64 end_us = DaemonHtmlLatencyNowUs() + 1 + (i & 1023);
    RecordDaemonHtmlLatency(a, DaemonHtmlLatencyOutcome::kServed, 3, start_us,
                            end_us);
    if (b != nullptr) {
      RecordDaemonHtmlLatency(b, DaemonHtmlLatencyOutcome::kServed, 3,
                              start_us, end_us);
    }
  }
  const auto end = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(end - start).count() / rounds;
}

double NsPerClockRead(int rounds, int64* sink) {
  const auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < rounds; ++i) *sink += DaemonHtmlLatencyNowUs() & 1;
  const auto end = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(end - start).count() / rounds;
}

TEST(DaemonHtmlLatencySpeedTest, PerPageCost) {
  SharedMemStats global("latency_bench_global");
  SharedMemStats host("latency_bench_host");
  const DaemonHtmlLatencyHistograms global_h(global.stats());
  const DaemonHtmlLatencyHistograms host_h(host.stats());
  ASSERT_NE(nullptr, global_h.served_agent);
  int64 sink = 0;
  NsPerClockRead(kRounds, &sink);
  NsPerPage(&global_h, nullptr, kRounds);
  std::vector<double> clock_ns, one_ns, split_ns;
  for (int run = 0; run < 5; ++run) {
    clock_ns.push_back(NsPerClockRead(kRounds, &sink));
    one_ns.push_back(NsPerPage(&global_h, nullptr, kRounds));
    split_ns.push_back(NsPerPage(&host_h, &global_h, kRounds));
  }
  printf(
      "HTML cache latency sample per HTML page, median of 5 x %d pages, "
      "1 thread:\n"
      "  one clock read:                       %.1f ns\n"
      "  2 clock reads + 1 shared-memory Add:  %.1f ns/page\n"
      "  2 clock reads + 2 Adds (per-host):    %.1f ns/page\n",
      kRounds, Median(clock_ns), Median(one_ns), Median(split_ns));
  EXPECT_GE(sink, 0);
  EXPECT_EQ(6.0 * kRounds + 5.0 * kRounds,
            global.stats()
                ->GetHistogram(kDaemonHtmlLatencyServedAgentUs)
                ->Count());
}

}  // namespace
}  // namespace net_instaweb

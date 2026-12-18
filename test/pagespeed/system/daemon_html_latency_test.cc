// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The HTML cache latency histograms: every fall-through reason has a group,
// the record helper routes and drops samples, the once-per-request slot
// records once and only for a counted request, and the histograms are
// registered with two-digit microsecond buckets in shared memory.

#include "pagespeed/system/daemon_html_latency.h"

#include <algorithm>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {

namespace {

using Outcome = DaemonHtmlLatencyOutcome;

// 100 one-unit buckets, 90 per decade for 10^2..10^7, two catchers.
constexpr int kBuckets = 100 + 90 * 5 + 2;

// The engine's own fall-through reasons that are in none of RewriteStats'
// reason lists.
const char* const kEngineOwnReasons[] = {
    "internal",         "grace_refresh",      "url_disagree",
    "request_header",   "no_rewriter_filter", "serve_queue_full",
    "sidecar_unpaired", "rule_off",           "rule_noncanonical",
};

class DaemonHtmlLatencyTest : public testing::Test {
 protected:
  DaemonHtmlLatencyTest()
      : threads_(Platform::CreateThreadSystem()),
        timer_(threads_->NewMutex(), MockTimer::kApr_5_2010_ms),
        fs_(threads_.get(), &timer_),
        shm_(new InProcessSharedMem(threads_.get())),
        stats_(new SharedMemStatistics(
            3000 /* log dump interval */, 100000 /* max log size kb */,
            "/stats.log", false /* no log */, "in_mem", shm_.get(), &handler_,
            &fs_, &timer_)) {
    RewriteStats::InitStats(stats_.get());
    EXPECT_TRUE(stats_->Init(true, &handler_));
    histograms_ = std::make_unique<DaemonHtmlLatencyHistograms>(stats_.get());
  }

  ~DaemonHtmlLatencyTest() override { stats_->GlobalCleanup(&handler_); }

  double Count(const char* name) { return stats_->GetHistogram(name)->Count(); }

  // The sum of all seven histograms' counts.
  double Total() {
    double total = 0;
    for (const char* const* name = kDaemonHtmlLatencyHistogramNames;
         *name != nullptr; ++name) {
      total += Count(*name);
    }
    return total;
  }

  // The sum of the four class twins' counts.
  double ClassTotal() {
    double total = 0;
    for (const char* const* name = kDaemonHtmlLatencyClassHistogramNames;
         *name != nullptr; ++name) {
      total += Count(*name);
    }
    return total;
  }

  int64 Counter(const char* name) { return stats_->GetVariable(name)->Get(); }

  // Each lookup counter equals its histogram's sample count.
  void ExpectCountersMatchHistograms() {
    EXPECT_EQ(Count(kDaemonHtmlLatencyServedAgentUs),
              static_cast<double>(Counter(kDaemonHtmlLookupServedAgent)));
    EXPECT_EQ(Count(kDaemonHtmlLatencyServedBrowserUs),
              static_cast<double>(Counter(kDaemonHtmlLookupServedBrowser)));
    EXPECT_EQ(Count(kDaemonHtmlLatencyMissAgentUs),
              static_cast<double>(Counter(kDaemonHtmlLookupMissAgent)));
    EXPECT_EQ(Count(kDaemonHtmlLatencyMissBrowserUs),
              static_cast<double>(Counter(kDaemonHtmlLookupMissBrowser)));
  }

  static int BucketOf(Histogram* h, double value) {
    for (int i = 0; i < h->NumBuckets(); ++i) {
      if (h->BucketStart(i) <= value && value < h->BucketLimit(i)) return i;
    }
    return -1;
  }

  std::unique_ptr<ThreadSystem> threads_;
  MockTimer timer_;
  MemFileSystem fs_;
  GoogleMessageHandler handler_;
  std::unique_ptr<InProcessSharedMem> shm_;
  std::unique_ptr<SharedMemStatistics> stats_;
  std::unique_ptr<DaemonHtmlLatencyHistograms> histograms_;
};

void ExpectEveryReasonGrouped(const char* const* reasons, const char* list) {
  for (const char* const* reason = reasons; *reason != nullptr; ++reason) {
    // "fresh" names a serve, never a fall-through.
    if (StringPiece(*reason) == "fresh") continue;
    bool known = false;
    DaemonHtmlLatencyOutcomeOfFallThrough(*reason, &known);
    EXPECT_TRUE(known) << list << " reason \"" << *reason
                       << "\" has no row in daemon_html_latency.cc's table";
  }
}

TEST_F(DaemonHtmlLatencyTest, EveryFallThroughReasonHasAGroup) {
  ExpectEveryReasonGrouped(RewriteStats::kDaemonHtmlFallthroughReasons,
                           "kDaemonHtmlFallthroughReasons");
  ExpectEveryReasonGrouped(RewriteStats::kDaemonMarkdownFallthroughReasons,
                           "kDaemonMarkdownFallthroughReasons");
  ExpectEveryReasonGrouped(RewriteStats::kDaemonHtmlWouldFallthroughReasons,
                           "kDaemonHtmlWouldFallthroughReasons");
  for (const char* reason : kEngineOwnReasons) {
    bool known = false;
    DaemonHtmlLatencyOutcomeOfFallThrough(reason, &known);
    EXPECT_TRUE(known) << reason;
  }
}

TEST_F(DaemonHtmlLatencyTest, ReasonGroups) {
  for (const char* reason :
       {"absent", "stale", "purged", "needs_validation", "sidecar_missing",
        "sidecar_unpaired", "headers_not_reproducible", "skew", "legacy_entry",
        "policy_mismatch", "capped", "serve_queue_full", "no_rewriter_filter",
        "other", "grace_refresh"}) {
    EXPECT_EQ(Outcome::kMiss, DaemonHtmlLatencyOutcomeOfFallThrough(reason))
        << reason;
  }
  for (const char* reason :
       {"scope", "mode", "auth_request", "cookie_request", "credentialed",
        "client_no_cache", "conditional", "method", "range", "cors",
        "no_transform", "path", "rule_off", "rule_noncanonical", "url_disagree",
        "request_header", "internal"}) {
    EXPECT_EQ(Outcome::kIneligible,
              DaemonHtmlLatencyOutcomeOfFallThrough(reason))
        << reason;
  }
  // Not looked up at all.
  bool known = false;
  EXPECT_EQ(Outcome::kUncached,
            DaemonHtmlLatencyOutcomeOfFallThrough("", &known));
  EXPECT_TRUE(known);
  // A reason without a row is a miss, and says so.
  EXPECT_EQ(Outcome::kMiss,
            DaemonHtmlLatencyOutcomeOfFallThrough("brand_new", &known));
  EXPECT_FALSE(known);
}

TEST_F(DaemonHtmlLatencyTest, OutcomeOfAServeResult) {
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kAsOrigin;
  result.reason = "fresh";
  EXPECT_EQ(Outcome::kServed, DaemonHtmlLatencyOutcomeOf(result));
  result.reason = "stale_grace";
  EXPECT_EQ(Outcome::kServed, DaemonHtmlLatencyOutcomeOf(result));
  result.kind = DaemonHtmlServeResult::kFinal;
  EXPECT_EQ(Outcome::kMarkdownServed, DaemonHtmlLatencyOutcomeOf(result));
  result.kind = DaemonHtmlServeResult::kFallThrough;
  result.reason = "absent";
  EXPECT_EQ(Outcome::kMiss, DaemonHtmlLatencyOutcomeOf(result));
  result.reason = "scope";
  EXPECT_EQ(Outcome::kIneligible, DaemonHtmlLatencyOutcomeOf(result));
  result.reason = "";
  EXPECT_EQ(Outcome::kUncached, DaemonHtmlLatencyOutcomeOf(result));
}

// Where the port does not serve the stored page, only a request whose
// Accept names Markdown is looked up: any other keeps kUncached, as on
// Apache, whatever reason the engine gave it.
TEST_F(DaemonHtmlLatencyTest, LookedUpOnlyForAPageOrAMarkdownRequest) {
  DaemonHtmlRequestFacts facts;
  EXPECT_TRUE(DaemonHtmlLatencyLookedUp(facts, true));
  EXPECT_FALSE(DaemonHtmlLatencyLookedUp(facts, false));
  facts.accept_lines = {"text/html,application/xhtml+xml", "*/*;q=0.8"};
  EXPECT_FALSE(DaemonHtmlLatencyLookedUp(facts, false));
  EXPECT_TRUE(DaemonHtmlLatencyLookedUp(facts, true));
  facts.accept_lines.push_back("Text/Markdown");
  EXPECT_TRUE(DaemonHtmlLatencyLookedUp(facts, false));
}

TEST_F(DaemonHtmlLatencyTest, RegisteredWithTwoDigitMicrosecondBuckets) {
  std::vector<const char*> all;
  for (const char* const* list : {kDaemonHtmlLatencyHistogramNames,
                                  kDaemonHtmlLatencyClassHistogramNames}) {
    for (const char* const* name = list; *name != nullptr; ++name) {
      all.push_back(*name);
    }
  }
  EXPECT_EQ(11u, all.size());
  for (const char* const* name = all.data(); name != all.data() + all.size();
       ++name) {
    Histogram* h = stats_->FindHistogram(*name);
    ASSERT_NE(nullptr, h) << *name << " is not registered by InitStats";
    EXPECT_EQ(kBuckets, h->NumBuckets()) << *name;
    // One microsecond wide below 100 us.
    for (double v : {1.0, 57.0, 99.0}) {
      const int i = BucketOf(h, v);
      ASSERT_GT(i, 0) << v;
      EXPECT_EQ(1.0, h->BucketLimit(i) - h->BucketStart(i)) << v;
    }
    // Never wider than a tenth of the lower bound up to 10 s.
    for (double v : {150.0, 999.0, 12345.0, 987654.0, 9999999.0}) {
      const int i = BucketOf(h, v);
      ASSERT_GT(i, 0) << v;
      ASSERT_LT(i, h->NumBuckets() - 1) << v << " is in the top catcher";
      EXPECT_LE(h->BucketLimit(i) - h->BucketStart(i),
                std::max(1.0, 0.1 * h->BucketStart(i)))
          << v;
    }
    // Above 10 s: the top catcher.
    EXPECT_EQ(h->NumBuckets() - 1, BucketOf(h, 2e7)) << *name;
  }
  EXPECT_NE(nullptr,
            stats_->FindUpDownCounter(RewriteStats::kDaemonHtmlLatencySinceMs));
}

TEST_F(DaemonHtmlLatencyTest, HistogramsResolveOnce) {
  EXPECT_NE(nullptr, histograms_->served_agent);
  EXPECT_NE(nullptr, histograms_->served_browser);
  EXPECT_NE(nullptr, histograms_->miss_agent);
  EXPECT_NE(nullptr, histograms_->miss_browser);
  EXPECT_NE(nullptr, histograms_->ineligible);
  EXPECT_NE(nullptr, histograms_->uncached);
  EXPECT_NE(nullptr, histograms_->markdown_served);
  EXPECT_NE(nullptr, histograms_->ineligible_agent);
  EXPECT_NE(nullptr, histograms_->ineligible_browser);
  EXPECT_NE(nullptr, histograms_->uncached_agent);
  EXPECT_NE(nullptr, histograms_->uncached_browser);
  // Without statistics nothing resolves, and nothing is recorded.
  DaemonHtmlLatencyHistograms none(nullptr);
  EXPECT_EQ(nullptr, none.served_agent);
  EXPECT_FALSE(RecordDaemonHtmlLatency(&none, Outcome::kServed, 3, 10, 20));
  EXPECT_FALSE(RecordDaemonHtmlLatency(nullptr, Outcome::kServed, 3, 10, 20));
}

TEST_F(DaemonHtmlLatencyTest, RecordRoutesByOutcomeAndClass) {
  struct Case {
    Outcome outcome;
    int agent_class;
    const char* histogram;
  };
  const Case cases[] = {
      {Outcome::kServed, kDaemonHtmlAgentClassSigned,
       kDaemonHtmlLatencyServedAgentUs},
      {Outcome::kServed, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyServedAgentUs},
      {Outcome::kServed, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyServedBrowserUs},
      {Outcome::kMiss, kDaemonHtmlAgentClassSigned,
       kDaemonHtmlLatencyMissAgentUs},
      {Outcome::kMiss, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyMissAgentUs},
      {Outcome::kMiss, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyMissBrowserUs},
      {Outcome::kIneligible, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyIneligibleUs},
      {Outcome::kIneligible, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyIneligibleUs},
      {Outcome::kUncached, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyUncachedUs},
      {Outcome::kUncached, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyUncachedUs},
      {Outcome::kMarkdownServed, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyMarkdownServedUs},
  };
  for (const Case& c : cases) {
    const double before = Count(c.histogram);
    const double total_before = Total();
    EXPECT_TRUE(RecordDaemonHtmlLatency(histograms_.get(), c.outcome,
                                        c.agent_class, 1000, 1250))
        << c.histogram;
    EXPECT_EQ(before + 1, Count(c.histogram)) << c.histogram;
    EXPECT_EQ(total_before + 1, Total()) << c.histogram;
  }
  // The value is the interval, in microseconds.
  Histogram* h = stats_->GetHistogram(kDaemonHtmlLatencyMarkdownServedUs);
  EXPECT_EQ(250, h->Maximum());
  EXPECT_EQ(250, h->Minimum());
}

// Every outcome and class lands in exactly one of the seven histograms; a
// sample that is not eligible or not looked up also lands in exactly one
// class twin, so the two totals keep counting every such request.
TEST_F(DaemonHtmlLatencyTest, ClassTwinsSplitTheTwoTotals) {
  struct Case {
    Outcome outcome;
    int agent_class;
    const char* histogram;
    const char* twin;  // null: no twin
  };
  const Case cases[] = {
      {Outcome::kIneligible, kDaemonHtmlAgentClassSigned,
       kDaemonHtmlLatencyIneligibleUs, kDaemonHtmlLatencyIneligibleAgentUs},
      {Outcome::kIneligible, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyIneligibleUs, kDaemonHtmlLatencyIneligibleAgentUs},
      {Outcome::kIneligible, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyIneligibleUs, kDaemonHtmlLatencyIneligibleBrowserUs},
      {Outcome::kUncached, kDaemonHtmlAgentClassSigned,
       kDaemonHtmlLatencyUncachedUs, kDaemonHtmlLatencyUncachedAgentUs},
      {Outcome::kUncached, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyUncachedUs, kDaemonHtmlLatencyUncachedAgentUs},
      {Outcome::kUncached, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyUncachedUs, kDaemonHtmlLatencyUncachedBrowserUs},
      {Outcome::kServed, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyServedAgentUs, nullptr},
      {Outcome::kServed, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyServedBrowserUs, nullptr},
      {Outcome::kMiss, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyMissAgentUs, nullptr},
      {Outcome::kMiss, kDaemonHtmlAgentClassUnknown,
       kDaemonHtmlLatencyMissBrowserUs, nullptr},
      {Outcome::kMarkdownServed, kDaemonHtmlAgentClassToken,
       kDaemonHtmlLatencyMarkdownServedUs, nullptr},
  };
  for (const Case& c : cases) {
    const double before = Count(c.histogram);
    const double total_before = Total();
    const double twins_before = ClassTotal();
    const double twin_before = c.twin != nullptr ? Count(c.twin) : 0;
    EXPECT_TRUE(RecordDaemonHtmlLatency(histograms_.get(), c.outcome,
                                        c.agent_class, 1000, 1300))
        << c.histogram;
    EXPECT_EQ(before + 1, Count(c.histogram)) << c.histogram;
    EXPECT_EQ(total_before + 1, Total()) << c.histogram;
    if (c.twin == nullptr) {
      EXPECT_EQ(twins_before, ClassTotal()) << c.histogram;
    } else {
      EXPECT_EQ(twins_before + 1, ClassTotal()) << c.twin;
      EXPECT_EQ(twin_before + 1, Count(c.twin)) << c.twin;
      EXPECT_EQ(300, stats_->GetHistogram(c.twin)->Maximum()) << c.twin;
    }
  }
  // The twins add up to their totals.
  EXPECT_EQ(Count(kDaemonHtmlLatencyIneligibleUs),
            Count(kDaemonHtmlLatencyIneligibleAgentUs) +
                Count(kDaemonHtmlLatencyIneligibleBrowserUs));
  EXPECT_EQ(Count(kDaemonHtmlLatencyUncachedUs),
            Count(kDaemonHtmlLatencyUncachedAgentUs) +
                Count(kDaemonHtmlLatencyUncachedBrowserUs));
}

// With the agent-class counters off the server holds no histograms and no
// request is counted, so nothing is recorded: not in a twin, and not in a
// total either.  Where a twin is not registered, the total still records.
TEST_F(DaemonHtmlLatencyTest, NothingInATwinWithoutClassCounting) {
  EXPECT_FALSE(RecordDaemonHtmlLatency(nullptr, Outcome::kIneligible,
                                       kDaemonHtmlAgentClassToken, 10, 20));
  DaemonHtmlAgentClassSlot slot;
  slot.Resolve("curl/8.0", DaemonHtmlAgentSignature::kNone);
  slot.StampLatencyStart(1000);
  slot.set_latency_outcome(Outcome::kUncached);
  slot.CountOnce(nullptr);
  EXPECT_FALSE(slot.counted());
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  EXPECT_EQ(0, Total());
  EXPECT_EQ(0, ClassTotal());

  DaemonHtmlLatencyHistograms no_twins(stats_.get());
  no_twins.ineligible_agent = nullptr;
  no_twins.ineligible_browser = nullptr;
  no_twins.uncached_agent = nullptr;
  no_twins.uncached_browser = nullptr;
  EXPECT_TRUE(RecordDaemonHtmlLatency(&no_twins, Outcome::kIneligible,
                                      kDaemonHtmlAgentClassUnknown, 10, 20));
  EXPECT_EQ(1, Count(kDaemonHtmlLatencyIneligibleUs));
  EXPECT_EQ(0, ClassTotal());
}

// The histograms leaf answers every registered histogram name, so the four
// twins are in the list it serves.
TEST_F(DaemonHtmlLatencyTest, TwinsAreInTheRegisteredNameList) {
  const StringVector& names = stats_->HistogramNames();
  for (const char* const* name = kDaemonHtmlLatencyClassHistogramNames;
       *name != nullptr; ++name) {
    EXPECT_NE(names.end(), std::find(names.begin(), names.end(), *name))
        << *name;
  }
  for (const char* name : {"daemon_html_latency_ineligible_agent_us",
                           "daemon_html_latency_ineligible_browser_us",
                           "daemon_html_latency_uncached_agent_us",
                           "daemon_html_latency_uncached_browser_us"}) {
    EXPECT_NE(names.end(), std::find(names.begin(), names.end(), name)) << name;
  }
}

// The four lookup counters count exactly the samples their histograms take:
// a sample the histogram drops is not counted either, and an outcome without
// a lookup counter moves none.
TEST_F(DaemonHtmlLatencyTest, LookupCountersCountTheirHistogramsSamples) {
  for (const char* const* name = kDaemonHtmlLookupCounterNames;
       *name != nullptr; ++name) {
    ASSERT_NE(nullptr, stats_->FindVariable(*name))
        << *name << " is not registered by InitStats";
  }
  EXPECT_NE(nullptr, histograms_->lookup_served_agent);
  EXPECT_NE(nullptr, histograms_->lookup_served_browser);
  EXPECT_NE(nullptr, histograms_->lookup_miss_agent);
  EXPECT_NE(nullptr, histograms_->lookup_miss_browser);

  struct Step {
    Outcome outcome;
    int agent_class;
    int64 start_us;
    int64 end_us;
  };
  const Step steps[] = {
      {Outcome::kServed, kDaemonHtmlAgentClassSigned, 100, 200},
      {Outcome::kServed, kDaemonHtmlAgentClassToken, 100, 300},
      {Outcome::kServed, kDaemonHtmlAgentClassUnknown, 100, 400},
      {Outcome::kMiss, kDaemonHtmlAgentClassToken, 100, 200},
      {Outcome::kMiss, kDaemonHtmlAgentClassUnknown, 100, 200},
      {Outcome::kMiss, kDaemonHtmlAgentClassUnknown, 100, 250},
      // Dropped by the histogram, so not counted: no start, and a clock
      // that went backwards.
      {Outcome::kServed, kDaemonHtmlAgentClassToken, 0, 300},
      {Outcome::kMiss, kDaemonHtmlAgentClassUnknown, 500, 400},
      // Outcomes without a lookup counter.
      {Outcome::kIneligible, kDaemonHtmlAgentClassToken, 100, 200},
      {Outcome::kUncached, kDaemonHtmlAgentClassUnknown, 100, 200},
      {Outcome::kMarkdownServed, kDaemonHtmlAgentClassToken, 100, 200},
  };
  for (const Step& s : steps) {
    RecordDaemonHtmlLatency(histograms_.get(), s.outcome, s.agent_class,
                            s.start_us, s.end_us);
    ExpectCountersMatchHistograms();
  }
  EXPECT_EQ(2, Counter(kDaemonHtmlLookupServedAgent));
  EXPECT_EQ(1, Counter(kDaemonHtmlLookupServedBrowser));
  EXPECT_EQ(1, Counter(kDaemonHtmlLookupMissAgent));
  EXPECT_EQ(2, Counter(kDaemonHtmlLookupMissBrowser));

  // Through the once-per-request slot: an uncounted request takes no sample
  // and moves no counter; a counted one moves exactly one, once.
  DaemonHtmlAgentClassCounters counters(stats_.get());
  DaemonHtmlAgentClassSlot slot;
  slot.Resolve("Mozilla/5.0 (compatible; GPTBot/1.2)",
               DaemonHtmlAgentSignature::kNone);
  slot.StampLatencyStart(1000);
  slot.set_latency_outcome(Outcome::kServed);
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  ExpectCountersMatchHistograms();
  slot.CountOnce(&counters);
  EXPECT_TRUE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 3000));
  ExpectCountersMatchHistograms();
  EXPECT_EQ(3, Counter(kDaemonHtmlLookupServedAgent));
}

// With the agent-class counters off the server resolves no histograms and
// counts no request, so all four lookup counters stay at zero.
TEST_F(DaemonHtmlLatencyTest, LookupCountersStayZeroWithoutClassCounting) {
  for (Outcome outcome : {Outcome::kServed, Outcome::kMiss}) {
    for (int agent_class :
         {kDaemonHtmlAgentClassSigned, kDaemonHtmlAgentClassToken,
          kDaemonHtmlAgentClassUnknown}) {
      EXPECT_FALSE(
          RecordDaemonHtmlLatency(nullptr, outcome, agent_class, 100, 200));
      DaemonHtmlAgentClassSlot slot;
      slot.Resolve("curl/8.0", DaemonHtmlAgentSignature::kNone);
      slot.StampLatencyStart(100);
      slot.set_latency_outcome(outcome);
      slot.CountOnce(nullptr);
      EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 200));
    }
  }
  for (const char* const* name = kDaemonHtmlLookupCounterNames;
       *name != nullptr; ++name) {
    EXPECT_EQ(0, Counter(*name)) << *name;
  }
}

TEST_F(DaemonHtmlLatencyTest, RecordDropsMissingStartsAndBackwardClocks) {
  EXPECT_FALSE(
      RecordDaemonHtmlLatency(histograms_.get(), Outcome::kServed, 3, 0, 500));
  EXPECT_FALSE(RecordDaemonHtmlLatency(histograms_.get(), Outcome::kServed, 3,
                                       -40, 500));
  EXPECT_FALSE(RecordDaemonHtmlLatency(histograms_.get(), Outcome::kServed, 3,
                                       500, 499));
  EXPECT_EQ(0, Total());
  // A response within the clock's resolution is a sample of 0 us.
  EXPECT_TRUE(RecordDaemonHtmlLatency(histograms_.get(), Outcome::kServed, 3,
                                      500, 500));
  EXPECT_EQ(1, Total());
}

TEST_F(DaemonHtmlLatencyTest, NowIsMonotonicMicroseconds) {
  const int64 a = DaemonHtmlLatencyNowUs();
  const int64 b = DaemonHtmlLatencyNowUs();
  EXPECT_GT(a, 0);
  EXPECT_LE(a, b);
}

// The slot: one sample per counted client request, the first start kept.
TEST_F(DaemonHtmlLatencyTest, SlotRecordsOnceForACountedRequest) {
  DaemonHtmlAgentClassCounters counters(stats_.get());
  DaemonHtmlAgentClassSlot slot;
  slot.Resolve("Mozilla/5.0 (compatible; GPTBot/1.2)",
               DaemonHtmlAgentSignature::kNone);
  slot.StampLatencyStart(1000);
  // An internal redirect's second pass stamps again: the first is kept.
  slot.StampLatencyStart(5000);
  EXPECT_EQ(1000, slot.latency_start_us());
  EXPECT_EQ(Outcome::kUncached, slot.latency_outcome());
  slot.set_latency_outcome(Outcome::kMiss);
  // Not counted yet: nothing recorded, and the slot may still record.
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  EXPECT_EQ(0, Total());
  slot.CountOnce(&counters);
  EXPECT_TRUE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  EXPECT_EQ(1, Count(kDaemonHtmlLatencyMissAgentUs));
  // Once: a second end of stream records nothing.
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 3000));
  EXPECT_EQ(1, Total());
  EXPECT_EQ(1, stats_->GetVariable(kDaemonHtmlAgentClassC3)->Get());
}

TEST_F(DaemonHtmlLatencyTest, SlotWithoutAStartRecordsNothing) {
  DaemonHtmlAgentClassCounters counters(stats_.get());
  DaemonHtmlAgentClassSlot slot;
  slot.Resolve("curl/8.0", DaemonHtmlAgentSignature::kNone);
  slot.CountOnce(&counters);
  EXPECT_FALSE(slot.RecordLatencyOnce(histograms_.get(), 2000));
  EXPECT_EQ(0, Total());
}

}  // namespace

}  // namespace net_instaweb

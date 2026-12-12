// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The HTML cache engine's ticks on a thread of their own (Apache, IIS): a
// request posts them and goes on, never waiting for the purge-epoch file.

#include "pagespeed/system/daemon_html_tick_runner.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#ifndef _WIN32
#include <pthread.h>
#include <signal.h>
#endif

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_breaker.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/fake_daemon_volume.h"
#include "test/pagespeed/system/injected_verdict_daemon_abi.h"

namespace net_instaweb {
namespace {

using Tick = DaemonHtmlTickRunner::Tick;

const int64 kNowMs = 1790000000000LL;
const char kSite[] =
    "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac5831";
// Long enough that a test which waits this long has failed.
constexpr auto kGiveUp = std::chrono::seconds(30);

// A gate a tick waits at until the test opens it.
class Gate {
 public:
  void Open() {
    std::lock_guard<std::mutex> lock(mutex_);
    open_ = true;
    cv_.notify_all();
  }
  bool WaitOpen() {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, kGiveUp, [this] { return open_; });
  }
  bool is_open() {
    std::lock_guard<std::mutex> lock(mutex_);
    return open_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool open_ = false;
};

TEST(DaemonHtmlTickRunnerTest, APostReturnsWhileItsTickIsStillRunning) {
  DaemonHtmlTickRunner runner;
  Gate started;
  Gate release;
  std::atomic<bool> finished{false};
  std::thread::id ran_on;
  ASSERT_TRUE(runner.Post(Tick::kStatistics, [&] {
    ran_on = std::this_thread::get_id();
    started.Open();
    release.WaitOpen();
    finished = true;
  }));
  // Back here while the tick waits: the caller never runs it.
  ASSERT_TRUE(started.WaitOpen());
  EXPECT_FALSE(finished.load());
  EXPECT_NE(std::this_thread::get_id(), ran_on);
  release.Open();
  runner.ShutDown();
  EXPECT_TRUE(finished.load());
}

TEST(DaemonHtmlTickRunnerTest, ATickIsDroppedWhileOneOfItsKindIsBusy) {
  DaemonHtmlTickRunner runner;
  Gate started;
  Gate release;
  std::atomic<int> polls{0};
  std::atomic<int> breakers{0};
  ASSERT_TRUE(runner.Post(Tick::kPurgePoll, [&] {
    ++polls;
    started.Open();
    release.WaitOpen();
  }));
  ASSERT_TRUE(started.WaitOpen());
  // Running: another purge poll is dropped, a breaker tick queues.
  EXPECT_FALSE(runner.Post(Tick::kPurgePoll, [&] { ++polls; }));
  EXPECT_TRUE(runner.Post(Tick::kBreaker, [&] { ++breakers; }));
  // Queued: another breaker tick is dropped.
  EXPECT_FALSE(runner.Post(Tick::kBreaker, [&] { ++breakers; }));
  release.Open();
  // Once the first is done, a purge poll is taken again.
  const auto deadline = std::chrono::steady_clock::now() + kGiveUp;
  bool posted = false;
  while (!posted && std::chrono::steady_clock::now() < deadline) {
    posted = runner.Post(Tick::kPurgePoll, [&] { ++polls; });
    if (!posted) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_TRUE(posted);
  // A shutdown drops queued ticks: let both run first.
  while ((polls.load() < 2 || breakers.load() < 1) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  runner.ShutDown();
  EXPECT_EQ(2, polls.load());
  EXPECT_EQ(1, breakers.load());
}

TEST(DaemonHtmlTickRunnerTest, AShutDownDropsQueuedTicksAndWaitsForTheRunning) {
  DaemonHtmlTickRunner runner;
  Gate started;
  Gate release;
  std::atomic<bool> first_done{false};
  std::atomic<bool> queued_ran{false};
  ASSERT_TRUE(runner.Post(Tick::kStatistics, [&] {
    started.Open();
    release.WaitOpen();
    first_done = true;
  }));
  ASSERT_TRUE(started.WaitOpen());
  ASSERT_TRUE(runner.Post(Tick::kBreaker, [&] { queued_ran = true; }));
  // A tick is running: a bounded shutdown says so and leaves it be.
  EXPECT_FALSE(runner.ShutDownFor(10));
  EXPECT_FALSE(first_done.load());
  // Nothing is taken once shutting down.
  EXPECT_FALSE(runner.Post(Tick::kPurgePoll, [] {}));
  release.Open();
  EXPECT_TRUE(runner.ShutDownFor(30 * 1000));
  EXPECT_TRUE(first_done.load());
  EXPECT_FALSE(queued_ran.load());
}

TEST(DaemonHtmlTickRunnerTest, AShutDownBeforeAnyPostStartsNoThread) {
  DaemonHtmlTickRunner runner;
  EXPECT_TRUE(runner.ShutDownFor(0));
  EXPECT_FALSE(runner.Post(Tick::kPurgePoll, [] {}));
}

TEST(DaemonHtmlTickRunnerTest, AShutDownFromATickReturnsWithoutWaiting) {
  DaemonHtmlTickRunner runner;
  Gate done;
  std::atomic<int> result{-1};
  ASSERT_TRUE(runner.Post(Tick::kBreaker, [&] {
    // The thread cannot wait for itself: an overrun, never a join.
    result = runner.ShutDownFor(30 * 1000) ? 1 : 0;
    done.Open();
  }));
  ASSERT_TRUE(done.WaitOpen());
  EXPECT_EQ(0, result.load());
  EXPECT_FALSE(runner.Post(Tick::kPurgePoll, [] {}));
  runner.ShutDown();
}

TEST(DaemonHtmlTickRunnerTest, AShutDownGivesUpWhenItCannotTakeTheLock) {
  DaemonHtmlTickRunner runner;
  Gate ran;
  ASSERT_TRUE(runner.Post(Tick::kPurgePoll, [&] { ran.Open(); }));
  ASSERT_TRUE(ran.WaitOpen());
  bool shut_down = true;
  {
    // As a request thread inside Post that a stop signal interrupted.
    std::unique_lock<std::timed_mutex> held = runner.LockForTesting();
    std::thread stopper([&] { shut_down = runner.ShutDownFor(20); });
    stopper.join();
  }
  EXPECT_FALSE(shut_down);
  // Later posts are refused all the same.
  EXPECT_FALSE(runner.Post(Tick::kStatistics, [] {}));
  runner.ShutDown();
}

#ifndef _WIN32
TEST(DaemonHtmlTickRunnerTest, TheTickThreadTakesNoSignal) {
  DaemonHtmlTickRunner runner;
  Gate done;
  sigset_t mask;
  sigemptyset(&mask);
  ASSERT_TRUE(runner.Post(Tick::kStatistics, [&] {
    pthread_sigmask(SIG_BLOCK, nullptr, &mask);
    done.Open();
  }));
  ASSERT_TRUE(done.WaitOpen());
  runner.ShutDown();
  for (int sig : {SIGTERM, SIGHUP, SIGINT, SIGUSR1, SIGALRM, SIGCHLD}) {
    EXPECT_EQ(1, sigismember(&mask, sig)) << sig;
  }
}
#endif

class Source : public DaemonHtmlPurgeSource {
 public:
  bool IsUrlValidIgnoringGlobal(const GoogleString& url,
                                int64 time_ms) const override {
    return purge_set.IsValidIgnoringGlobal(url, time_ms);
  }
  int64 GlobalInvalidationTimestampMs() const override {
    return purge_set.global_invalidation_timestamp_ms();
  }
  bool FlushFileMtimeMs(int64* mtime_ms) const override { return false; }
  PurgeSet purge_set{1 << 16};
};

// A purge-epoch file whose lock another process holds: once armed, a read
// waits until the test releases it.
class SlowEpochAbi : public InjectedVerdictDaemonAbi {
 public:
  explicit SlowEpochAbi(const DaemonAbi* inner)
      : InjectedVerdictDaemonAbi(inner) {}

  int CacheReadSitePurgeEpoch(void* cache, const char* site,
                              uint64_t* out_epoch_s) const override {
    if (armed.load()) {
      reading.Open();
      release.WaitOpen();
      reads_done.fetch_add(1);
    }
    return InjectedVerdictDaemonAbi::CacheReadSitePurgeEpoch(cache, site,
                                                             out_epoch_s);
  }

  std::atomic<bool> armed{false};
  mutable Gate reading;
  mutable Gate release;
  mutable std::atomic<int> reads_done{0};
};

// The breaker's record, kept in memory and shared by the engines of one
// test as the record file is by a server's processes, whose no-wait read
// can be made to find the lock held or the file unreadable.
class PeekFaultStore : public DaemonHtmlTripStore {
 public:
  PeekFaultStore(std::shared_ptr<DaemonHtmlTripStore> inner,
                 std::atomic<bool>* busy, std::atomic<bool>* unreadable)
      : inner_(std::move(inner)), busy_(busy), unreadable_(unreadable) {}
  DaemonHtmlTripRead Read(DaemonHtmlTripRecord* record,
                          bool wait_for_empty) override {
    return inner_->Read(record, wait_for_empty);
  }
  DaemonHtmlTripRead TryRead(DaemonHtmlTripRecord* record) override {
    if (busy_->load()) return DaemonHtmlTripRead::kBusy;
    if (unreadable_->load()) return DaemonHtmlTripRead::kUnreadable;
    return inner_->TryRead(record);
  }
  bool Update(
      DaemonHtmlTripUpdate kind,
      const std::function<bool(DaemonHtmlTripRead, const DaemonHtmlTripRecord&,
                               DaemonHtmlTripRecord*)>& decide) override {
    return inner_->Update(kind, decide);
  }

 private:
  std::shared_ptr<DaemonHtmlTripStore> inner_;
  std::atomic<bool>* busy_;
  std::atomic<bool>* unreadable_;
};

class InlinePort : public DaemonHtmlPort {
 public:
  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult&, bool) override {
    return true;
  }
  void MarkNoCompress() override {}
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }
  bool ServesAsOrigin() const override { return true; }
};

class DaemonHtmlTickRunnerEngineTest : public testing::Test {
 protected:
  DaemonHtmlTickRunnerEngineTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, kNowMs),
        stats_(thread_system_.get()),
        limiter_(1),
        abi_(&volume_) {
    RewriteStats::InitStats(&stats_);
    abi_.mutable_injection()->has_set_15 = true;
    abi_.mutable_injection()->wants_markdown = 1;
    abi_.mutable_injection()->facts.flags = kPsHtmlFactsPresent;
    abi_.mutable_injection()->facts.stored_at = 1789999990;
  }

  DaemonHtmlRequestFacts MarkdownRequest() {
    DaemonHtmlRequestFacts f;
    f.method = "GET";
    f.scheme = "https";
    f.host = "www.example.test";
    f.path = "/page";
    f.site = kSite;
    f.url_agreed = true;
    f.options_enabled_and_allowed = true;
    f.accept_lines = {"text/markdown"};
    f.capture_start_ms = timer_.NowMs();
    return f;
  }

  std::unique_ptr<DaemonHtmlEngine> NewEngine() {
    DaemonHtmlEngine::Config config;
    config.mode = DaemonHtmlMode::kServeVariants;
    config.agent_optimize = true;
    config.host_names.primary = "www.example.test";
    config.site = kSite;
    config.policy_stamp = 0x5A5A;
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = &abi_;
    deps.substrate.cache = &volume_;
    deps.purge_source = &source_;
    deps.statistics = &stats_;
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.limiter = &limiter_;
    deps.budget = &budget_;
    deps.trip_store_factory = [this](const GoogleString&) {
      return std::unique_ptr<DaemonHtmlTripStore>(
          new PeekFaultStore(record_, &record_busy_, &record_unreadable_));
    };
    return std::make_unique<DaemonHtmlEngine>(config, deps);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  MockMessageHandler handler_{new NullMutex};
  DaemonHealNotifyLimiter limiter_;
  DaemonHtmlByteBudget budget_;
  Source source_;
  FakeDaemonVolume volume_;
  SlowEpochAbi abi_;
  std::shared_ptr<DaemonHtmlTripStore> record_{NewDaemonHtmlTripMemoryStore()};
  std::atomic<bool> record_busy_{false};
  std::atomic<bool> record_unreadable_{false};
};

// The statistics tick re-reads the site's purge epoch.  With its file's lock
// held elsewhere the read waits; the request that found the tick due has
// already gone on.
TEST_F(DaemonHtmlTickRunnerEngineTest, ARequestNeverWaitsForTheEpochRead) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  DaemonHtmlTickRunner runner;
  abi_.armed = true;
  runner.PostDue(engine.get(), kNowMs, /*cache_flush_poll_interval_sec=*/5);
  // PostDue has returned; the read is in progress on the tick thread, or
  // about to be, and cannot finish before it is released.
  ASSERT_TRUE(abi_.reading.WaitOpen());
  EXPECT_EQ(0, abi_.reads_done.load());
  // Within the same intervals nothing more is posted, however many
  // requests come by.
  runner.PostDue(engine.get(), kNowMs + 1, 5);
  abi_.release.Open();
  runner.ShutDown();
  EXPECT_EQ(1, abi_.reads_done.load());
}

// As Apache and IIS run it: the breaker peek on, the ticks on the runner.
// The request reads the breaker's record only without waiting; when that
// read tells nothing, or finds the record unreadable, nothing is answered
// from the cache, while the tick that would read it properly is still
// stuck behind the epoch file's lock.
TEST_F(DaemonHtmlTickRunnerEngineTest, ThePeekDecidesWhileTheTicksAreStuck) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  engine->set_breaker_peek_before_serve(/*cache_flush_poll_interval_sec=*/5);
  InlinePort port;
  // Fresh at creation: served.
  engine->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(1u, abi_.serve_requests().size());

  // A tick later, with the record's lock held elsewhere and the epoch file
  // stuck: the request's tick point returns at once.
  timer_.AdvanceMs(6 * Timer::kSecondMs);
  record_busy_ = true;
  abi_.armed = true;
  DaemonHtmlTickRunner runner;
  runner.PostDue(engine.get(), timer_.NowMs(), 5);
  ASSERT_TRUE(abi_.reading.WaitOpen());
  EXPECT_EQ(0, abi_.reads_done.load());
  // The serve decision peeks again, learns nothing, and reads nothing.
  DaemonHtmlServeResult result = engine->Serve(MarkdownRequest(), &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  EXPECT_EQ(1u, abi_.serve_requests().size());
  abi_.release.Open();
  runner.ShutDown();

  // An unreadable record trips the content class at once: still nothing.
  record_busy_ = false;
  record_unreadable_ = true;
  abi_.armed = false;
  timer_.AdvanceMs(6 * Timer::kSecondMs);
  result = engine->Serve(MarkdownRequest(), &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  EXPECT_EQ(1u, abi_.serve_requests().size());
}

// Another process re-arms the breaker.  Only a breaker tick can adopt the
// re-arm (it reads the purge epoch first), so the first request here after
// it runs that tick itself, before its serve decision, and is answered from
// the cache again at once rather than at a later request.
TEST_F(DaemonHtmlTickRunnerEngineTest, ARequestAdoptsAReArmBeforeItIsDecided) {
  std::unique_ptr<DaemonHtmlEngine> here = NewEngine();
  std::unique_ptr<DaemonHtmlEngine> there = NewEngine();
  here->set_breaker_peek_before_serve(/*cache_flush_poll_interval_sec=*/5);
  InlinePort port;
  here->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  // Only the synchronous part of the request's tick point runs: nothing is
  // posted to a tick thread, so nothing else touches the engines.
  DaemonHtmlTickRunner runner;
  runner.ShutDown();

  // A content trip in the record, adopted by the other process.
  const int64 trip_time_s = kNowMs / Timer::kSecondMs;
  ASSERT_TRUE(record_->Update(
      DaemonHtmlTripUpdate::kTrip,
      [trip_time_s](DaemonHtmlTripRead, const DaemonHtmlTripRecord& current,
                    DaemonHtmlTripRecord* next) {
        *next = current;
        next->state = DaemonHtmlBreakerState::kContent;
        next->counter = DaemonHtmlInvariant::kHitForbiddenHeader;
        next->trip_time_s = trip_time_s;
        return true;
      }));
  there->OnBreakerTick();
  timer_.AdvanceMs(6 * Timer::kSecondMs);
  runner.PostDue(here.get(), timer_.NowMs(), 5);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            here->Serve(MarkdownRequest(), &port).kind);
  EXPECT_EQ(1u, abi_.serve_requests().size());

  // The other process re-arms it.
  DaemonHtmlRearmOutcome outcome = DaemonHtmlRearmOutcome::kFailed;
  there->RearmBreaker(0, trip_time_s,
                      [&outcome](const DaemonHtmlRearmResult& result) {
                        outcome = result.outcome;
                      });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kRearmed, outcome);
  timer_.AdvanceMs(6 * Timer::kSecondMs);
  // The peek alone cannot adopt it: the serve decision learns nothing.
  here->Serve(MarkdownRequest(), &port);
  EXPECT_EQ(1u, abi_.serve_requests().size());
  // The request's tick point adopts it, and the request is served.
  runner.PostDue(here.get(), timer_.NowMs(), 5);
  here->Serve(MarkdownRequest(), &port);
  EXPECT_EQ(2u, abi_.serve_requests().size());
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_refresher.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#ifndef _WIN32
#include <pthread.h>

#include <csignal>
#endif

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/system/daemon_file_purge_fence.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/fake_daemon_volume.h"

namespace net_instaweb {

namespace {

const int64 kNowMs = 2000 * Timer::kSecondMs;

// A latch the tests open once.
class Gate {
 public:
  void Open() {
    std::lock_guard<std::mutex> lock(mutex_);
    open_ = true;
    cv_.notify_all();
  }
  void Wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return open_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool open_ = false;
};

// Counts up, and lets a test wait for a count.
class Counter {
 public:
  void Add() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++count_;
    cv_.notify_all();
  }
  bool WaitFor(int count) {
    std::unique_lock<std::mutex> lock(mutex_);
    return cv_.wait_for(lock, std::chrono::seconds(30),
                        [this, count] { return count_ >= count; });
  }
  int count() {
    std::lock_guard<std::mutex> lock(mutex_);
    return count_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  int count_ = 0;
};

#ifndef _WIN32
// The refresher's thread takes no signal, and a post leaves the caller's
// signal mask as it found it.
TEST(DaemonFilePurgeRefresherTest, TheThreadTakesNoSignal) {
  DaemonFilePurgeRefresher refresher;
  sigset_t before;
  sigemptyset(&before);
  sigaddset(&before, SIGUSR2);
  sigset_t saved;
  ASSERT_EQ(0, pthread_sigmask(SIG_SETMASK, &before, &saved));
  int key = 0;
  Gate done;
  sigset_t mask;
  sigemptyset(&mask);
  ASSERT_TRUE(refresher.Post(&key, [&] {
    pthread_sigmask(SIG_BLOCK, nullptr, &mask);
    done.Open();
  }));
  sigset_t after;
  pthread_sigmask(SIG_SETMASK, &saved, &after);
  done.Wait();
  refresher.ShutDown();
  for (int sig : {SIGTERM, SIGHUP, SIGINT, SIGUSR1, SIGALRM, SIGCHLD}) {
    EXPECT_EQ(1, sigismember(&mask, sig)) << sig;
    EXPECT_EQ(0, sigismember(&after, sig)) << sig;
  }
  EXPECT_EQ(1, sigismember(&after, SIGUSR2));
}
#endif

TEST(DaemonFilePurgeRefresherTest, OneThreadRunsTheWorkOfEveryKey) {
  DaemonFilePurgeRefresher refresher;
  constexpr int kKeys = 50;
  int keys[kKeys];
  std::mutex mutex;
  std::set<std::thread::id> threads;
  Counter done;
  std::vector<std::thread> posters;
  for (int p = 0; p < 5; ++p) {
    posters.emplace_back([&, p] {
      for (int k = p; k < kKeys; k += 5) {
        EXPECT_TRUE(refresher.Post(&keys[k], [&] {
          {
            std::lock_guard<std::mutex> lock(mutex);
            threads.insert(std::this_thread::get_id());
          }
          done.Add();
        }));
      }
    });
  }
  for (std::thread& poster : posters) poster.join();
  ASSERT_TRUE(done.WaitFor(kKeys));
  std::lock_guard<std::mutex> lock(mutex);
  EXPECT_EQ(1u, threads.size());
  EXPECT_EQ(0u, threads.count(std::this_thread::get_id()));
}

// While the work of a key is queued or running, another post of it is
// dropped: a slow refresh never piles up, and a key never queues twice.
TEST(DaemonFilePurgeRefresherTest, ASlowWorkDoesNotPileUp) {
  DaemonFilePurgeRefresher refresher;
  int slow_key = 0;
  int other_key = 0;
  Gate gate;
  Counter started;
  std::atomic<int> slow_runs{0};
  std::atomic<int> other_runs{0};
  ASSERT_TRUE(refresher.Post(&slow_key, [&] {
    started.Add();
    gate.Wait();
    ++slow_runs;
  }));
  ASSERT_TRUE(started.WaitFor(1));
  for (int i = 0; i < 100; ++i) {
    EXPECT_FALSE(refresher.Post(&slow_key, [&] { ++slow_runs; }));
  }
  EXPECT_TRUE(refresher.Post(&other_key, [&] { ++other_runs; }));
  for (int i = 0; i < 100; ++i) {
    EXPECT_FALSE(refresher.Post(&other_key, [&] { ++other_runs; }));
  }
  gate.Open();
  refresher.ShutDown();
  EXPECT_EQ(1, slow_runs.load());
  // Queued behind the slow work and dropped by the shutdown, or run before
  // it: once at most.
  EXPECT_GE(1, other_runs.load());
}

TEST(DaemonFilePurgeRefresherTest, ACancelDropsQueuedWorkAndWaitsForRunning) {
  DaemonFilePurgeRefresher refresher;
  int running_key = 0;
  int queued_key = 0;
  Gate gate;
  Counter started;
  std::atomic<bool> queued_ran{false};
  ASSERT_TRUE(refresher.Post(&running_key, [&] {
    started.Add();
    gate.Wait();
  }));
  ASSERT_TRUE(started.WaitFor(1));
  ASSERT_TRUE(refresher.Post(&queued_key, [&] { queued_ran = true; }));
  EXPECT_TRUE(refresher.CancelFor(&queued_key, 0));
  // Still running: not within the bound.
  EXPECT_FALSE(refresher.CancelFor(&running_key, 20));
  gate.Open();
  EXPECT_TRUE(refresher.CancelFor(&running_key, 30 * 1000));
  // The key can be posted again once cancelled.
  Counter after;
  EXPECT_TRUE(refresher.Post(&running_key, [&] { after.Add(); }));
  EXPECT_TRUE(after.WaitFor(1));
  refresher.ShutDown();
  EXPECT_FALSE(queued_ran.load());
  EXPECT_FALSE(refresher.Post(&queued_key, [] {}));
}

TEST(DaemonFilePurgeRefresherTest, ADrainWaitsForAnyWorkWithinItsBound) {
  DaemonFilePurgeRefresher refresher;
  EXPECT_TRUE(refresher.DrainFor(0)) << "no thread yet";
  int running_key = 0;
  int queued_key = 0;
  Gate gate;
  Counter started;
  std::atomic<bool> finished{false};
  std::atomic<bool> queued_ran{false};
  ASSERT_TRUE(refresher.Post(&running_key, [&] {
    started.Add();
    gate.Wait();
    finished = true;
  }));
  ASSERT_TRUE(started.WaitFor(1));
  ASSERT_TRUE(refresher.Post(&queued_key, [&] { queued_ran = true; }));
  EXPECT_FALSE(refresher.DrainFor(20));
  EXPECT_FALSE(finished.load());
  gate.Open();
  EXPECT_TRUE(refresher.DrainFor(int64{30} * 1000));
  EXPECT_TRUE(finished.load());
  EXPECT_FALSE(queued_ran.load());

  // Not shut down: a process that goes on can post, the dropped key too.
  Counter after;
  EXPECT_TRUE(refresher.Post(&queued_key, [&] { after.Add(); }));
  EXPECT_TRUE(after.WaitFor(1));

  // From its own thread it cannot wait for itself.
  std::atomic<bool> drained{true};
  Counter asked;
  ASSERT_TRUE(refresher.Post(&running_key, [&] {
    drained = refresher.DrainFor(int64{30} * 1000);
    asked.Add();
  }));
  ASSERT_TRUE(asked.WaitFor(1));
  EXPECT_FALSE(drained.load());
}

// The purge-time reads of many fences, on one refresher: all on its one
// thread, never on the request's, and a slow read of one fence is not asked
// for again while it runs.
class SlowEpochVolume : public FakeDaemonVolume {
 public:
  int CacheReadSitePurgeEpoch(void* cache, const char* site,
                              uint64_t* out) const override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      threads_.insert(std::this_thread::get_id());
    }
    if (slow_site_ == site) {
      slow_started_.Add();
      slow_gate_.Wait();
    }
    const int rc = FakeDaemonVolume::CacheReadSitePurgeEpoch(cache, site, out);
    reads_.Add();
    return rc;
  }

  GoogleString slow_site_;
  mutable Gate slow_gate_;
  mutable Counter slow_started_;
  mutable Counter reads_;
  mutable std::mutex mutex_;
  mutable std::set<std::thread::id> threads_;
};

TEST(DaemonFilePurgeRefresherTest, OneThreadReadsForManyFences) {
  std::unique_ptr<ThreadSystem> thread_system(Platform::CreateThreadSystem());
  MockTimer timer(thread_system->NewMutex(), kNowMs);
  SlowEpochVolume volume;
  int token = 0;
  DaemonFilePurgeRefresher refresher;
  constexpr int kFences = 20;
  std::vector<std::unique_ptr<DaemonFilePurgeFence>> fences;
  for (int i = 0; i < kFences; ++i) {
    DaemonFilePurgeFence::Deps deps;
    deps.abi = &volume;
    deps.cache_source = [&token]() -> void* { return &token; };
    deps.sites = {StrCat("site-", Integer64ToString(i))};
    deps.timer = &timer;
    deps.post_refresh = [&refresher](DaemonFilePurgeFence* fence,
                                     std::function<void()> work) {
      return refresher.Post(fence, std::move(work));
    };
    fences.push_back(
        std::make_unique<DaemonFilePurgeFence>(std::move(deps), nullptr));
  }
  volume.slow_site_ = "site-0";

  for (int round = 0; round < 3; ++round) {
    for (auto& fence : fences) {
      fence->Covers(fence->sites()[0], "http", "a.test", "/x.css", 0);
    }
  }
  ASSERT_TRUE(volume.slow_started_.WaitFor(1));
  // The slow one is due again, and asked for again: nothing is posted while
  // its read runs.
  timer.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  for (int i = 0; i < 100; ++i) {
    fences[0]->Covers("site-0", "http", "a.test", "/x.css", 0);
  }
  volume.slow_gate_.Open();
  ASSERT_TRUE(volume.reads_.WaitFor(kFences));
  for (auto& fence : fences) refresher.Cancel(fence.get());
  // One read per fence, the slow one included, all on one thread that is
  // not this one.
  EXPECT_EQ(kFences, volume.reads_.count());
  std::lock_guard<std::mutex> lock(volume.mutex_);
  EXPECT_EQ(1u, volume.threads_.size());
  EXPECT_EQ(0u, volume.threads_.count(std::this_thread::get_id()));
}

}  // namespace

}  // namespace net_instaweb

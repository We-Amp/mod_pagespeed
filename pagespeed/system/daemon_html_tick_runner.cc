// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_tick_runner.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#ifndef _WIN32
#include <pthread.h>

#include <csignal>
#endif

#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/daemon_html_engine.h"

namespace net_instaweb {

namespace {

// Blocks every signal on the calling thread while it lives, then restores
// the mask.  A prefork child's stop handler runs on the request thread and
// destroys the runner; it must never run while that thread holds the
// runner's lock or waits on it.  Nothing on Windows.
class ScopedSignalBlock {
 public:
  ScopedSignalBlock() {
#ifndef _WIN32
    sigset_t all;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &previous_);
#endif
  }
  ~ScopedSignalBlock() {
#ifndef _WIN32
    pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
#endif
  }
  ScopedSignalBlock(const ScopedSignalBlock&) = delete;
  ScopedSignalBlock& operator=(const ScopedSignalBlock&) = delete;

 private:
#ifndef _WIN32
  sigset_t previous_;
#endif
};

}  // namespace

DaemonHtmlTickRunner::~DaemonHtmlTickRunner() { ShutDown(); }

bool DaemonHtmlTickRunner::StartThreadLocked() {
  if (thread_.joinable()) return true;
  // The caller blocks every signal, so the thread starts with none, before
  // Run blocks them too.
  try {
    thread_ = std::thread([this] { Run(); });
  } catch (const std::exception&) {
    return false;
  }
  return true;
}

bool DaemonHtmlTickRunner::Post(Tick tick, std::function<void()> work) {
  const int kind = static_cast<int>(tick);
  // Declared first: the mask is restored after the lock is released.
  ScopedSignalBlock no_signals;
  std::lock_guard<std::timed_mutex> lock(mutex_);
  if (stopping_ || busy_[kind]) return false;
  if (!StartThreadLocked()) return false;
  busy_[kind] = true;
  queue_.push_back(Item{tick, std::move(work)});
  wake_.notify_one();
  return true;
}

void DaemonHtmlTickRunner::AdoptOnTickThread(DaemonHtmlEngine* engine) {
  const int kind = static_cast<int>(Tick::kBreaker);
  // Declared first: the mask is restored after the lock is released, so no
  // stop handler runs while this thread holds the lock or waits.
  ScopedSignalBlock no_signals;
  std::unique_lock<std::timed_mutex> lock(mutex_);
  // A breaker tick queued or running adopts the re-arm when it reads the
  // record; this request does not wait for it.
  if (stopping_ || busy_[kind]) return;
  if (!StartThreadLocked()) return;
  busy_[kind] = true;
  // Ahead of a queued purge poll or statistics tick.
  queue_.push_front(
      Item{Tick::kBreaker, [engine] { engine->OnBreakerTick(); }});
  wake_.notify_one();
  const uint64 target = breaker_ticks_done_ + 1;
  breaker_done_.wait_for(
      lock,
      std::chrono::milliseconds(std::max<int64>(0, adopt_wait_ms_.load())),
      [this, target] { return breaker_ticks_done_ >= target; });
}

void DaemonHtmlTickRunner::Run() {
#ifndef _WIN32
  // No signal is delivered here: the server uses them (Apache's SIGTERM
  // runs a prefork child's exit), as on every other thread this module
  // starts (SystemThreadSystem::BeforeThreadRunHook).
  sigset_t all;
  sigfillset(&all);
  pthread_sigmask(SIG_BLOCK, &all, nullptr);
#endif
  std::unique_lock<std::timed_mutex> lock(mutex_);
  while (true) {
    wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
    if (stopping_) return;
    Item item = std::move(queue_.front());
    queue_.pop_front();
    running_ = true;
    lock.unlock();
    item.work();
    // Whatever the work holds goes before the tick counts as done.
    item.work = nullptr;
    lock.lock();
    running_ = false;
    busy_[static_cast<int>(item.tick)] = false;
    if (item.tick == Tick::kBreaker) {
      ++breaker_ticks_done_;
      breaker_done_.notify_all();
    }
    idle_.notify_all();
  }
}

void DaemonHtmlTickRunner::PostDue(DaemonHtmlEngine* engine, int64 now_ms,
                                   int64 cache_flush_poll_interval_sec) {
  // The breaker record, read without waiting on this thread when the last
  // read is a tick old, before any tick is posted: the serve decision then
  // finds it fresh, and the two never contend for it.  A raise applies at
  // once.  A re-arm (a record of a newer generation) only a breaker tick can
  // adopt, as it reads the purge epoch first: it goes to the tick thread,
  // and this request waits for it at most the adopt wait, or not at all
  // while a breaker tick is already queued or running.  If that tick cannot
  // adopt it, the first request of the next breaker interval that finds it
  // waits again: at most one adopt wait per breaker interval.
  bool needs_tick = false;
  if (!engine->RefreshBreakerBeforeServe(&needs_tick) && needs_tick) {
    AdoptOnTickThread(engine);
  }
  // One request in each process claims each due tick; the others go on.
  const int64 poll_ms =
      std::max<int64>(1, cache_flush_poll_interval_sec) * Timer::kSecondMs;
  int64 last = last_poll_ms_.load();
  if (now_ms - last >= poll_ms &&
      last_poll_ms_.compare_exchange_strong(last, now_ms)) {
    Post(Tick::kPurgePoll, [engine] { engine->OnPurgePollTick(); });
  }
  last = last_stats_ms_.load();
  if (now_ms - last >= kStatisticsTickMs &&
      last_stats_ms_.compare_exchange_strong(last, now_ms)) {
    Post(Tick::kStatistics, [engine] { engine->OnStatisticsTick(); });
  }
  if (engine->BreakerTickDue(cache_flush_poll_interval_sec)) {
    Post(Tick::kBreaker, [engine] { engine->OnBreakerTick(); });
  }
}

bool DaemonHtmlTickRunner::ShutDownFor(int64 timeout_ms) {
  const auto deadline =
      std::chrono::steady_clock::now() +
      std::chrono::milliseconds(std::max<int64>(0, timeout_ms));
  stopping_ = true;
  std::deque<Item> dropped;
  std::thread to_join;
  {
    std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
    if (!lock.try_lock_until(deadline)) return false;
    dropped.swap(queue_);
    wake_.notify_all();
    if (!thread_.joinable()) return true;
    // From a tick: the thread cannot wait for itself.
    if (thread_.get_id() == std::this_thread::get_id()) return false;
    if (!idle_.wait_until(lock, deadline, [this] { return !running_; })) {
      return false;
    }
    to_join = std::move(thread_);
  }
  to_join.join();
  return true;
}

void DaemonHtmlTickRunner::ShutDown() {
  stopping_ = true;
  std::deque<Item> dropped;
  std::thread to_join;
  {
    std::unique_lock<std::timed_mutex> lock(mutex_);
    dropped.swap(queue_);
    wake_.notify_all();
    if (!thread_.joinable()) return;
    to_join = std::move(thread_);
  }
  to_join.join();
}

}  // namespace net_instaweb

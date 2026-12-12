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

DaemonHtmlTickRunner::~DaemonHtmlTickRunner() { ShutDown(); }

bool DaemonHtmlTickRunner::Post(Tick tick, std::function<void()> work) {
  const int kind = static_cast<int>(tick);
  std::lock_guard<std::timed_mutex> lock(mutex_);
  if (stopping_ || busy_[kind]) return false;
  if (!thread_.joinable()) {
#ifndef _WIN32
    // Started with every signal blocked, so none reaches it before Run
    // blocks them too.
    sigset_t all, previous;
    sigfillset(&all);
    pthread_sigmask(SIG_SETMASK, &all, &previous);
#endif
    bool started = true;
    try {
      thread_ = std::thread([this] { Run(); });
    } catch (const std::exception&) {
      started = false;
    }
#ifndef _WIN32
    pthread_sigmask(SIG_SETMASK, &previous, nullptr);
#endif
    if (!started) return false;
  }
  busy_[kind] = true;
  queue_.push_back(Item{tick, std::move(work)});
  wake_.notify_one();
  return true;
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
    idle_.notify_all();
  }
}

void DaemonHtmlTickRunner::PostDue(DaemonHtmlEngine* engine, int64 now_ms,
                                   int64 cache_flush_poll_interval_sec) {
  // The breaker record, read without waiting on this thread when the last
  // read is a tick old, before any tick is posted: the serve decision then
  // finds it fresh, and the two never contend for it.  A raise applies at
  // once.  A re-arm (a record of a newer generation) only a breaker tick can
  // adopt, as it reads the purge epoch first: the first request in this
  // process that finds it runs that tick here, so it is decided on the
  // re-armed state as before.  Requests that find it meanwhile wait for that
  // tick (or for a breaker tick the tick thread is running) on
  // breaker_mutex_.  The tick can wait for the record and the purge-epoch
  // file; while the epoch cannot be read, the re-arm is not adopted and the
  // check repeats at most once per breaker tick interval (5 s at most).
  // These are the only ticks a request ever waits for.
  bool needs_tick = false;
  if (!engine->RefreshBreakerBeforeServe(&needs_tick) && needs_tick) {
    std::lock_guard<std::mutex> lock(breaker_mutex_);
    // Another request, or the tick thread, may have adopted it meanwhile.
    if (!engine->RefreshBreakerBeforeServe(&needs_tick) && needs_tick) {
      engine->OnBreakerTick();
    }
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
    Post(Tick::kBreaker, [this, engine] {
      std::lock_guard<std::mutex> lock(breaker_mutex_);
      engine->OnBreakerTick();
    });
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

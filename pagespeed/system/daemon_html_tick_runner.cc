// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_tick_runner.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/daemon_html_engine.h"

namespace net_instaweb {

DaemonHtmlTickRunner::~DaemonHtmlTickRunner() { ShutDown(); }

bool DaemonHtmlTickRunner::Post(Tick tick, std::function<void()> work) {
  const int kind = static_cast<int>(tick);
  std::lock_guard<std::mutex> lock(mutex_);
  if (stopping_ || busy_[kind]) return false;
  if (!thread_.joinable()) {
    try {
      thread_ = std::thread([this] { Run(); });
    } catch (const std::exception&) {
      return false;
    }
  }
  busy_[kind] = true;
  queue_.push_back(Item{tick, std::move(work)});
  wake_.notify_one();
  return true;
}

void DaemonHtmlTickRunner::Run() {
  std::unique_lock<std::mutex> lock(mutex_);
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
  // finds it fresh, and the two never contend for it.
  engine->RefreshBreakerBeforeServe();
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
  std::deque<Item> dropped;
  std::thread to_join;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    stopping_ = true;
    dropped.swap(queue_);
    wake_.notify_all();
    if (!thread_.joinable()) return true;
    if (!idle_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                        [this] { return !running_; })) {
      return false;
    }
    to_join = std::move(thread_);
  }
  to_join.join();
  return true;
}

void DaemonHtmlTickRunner::ShutDown() {
  std::deque<Item> dropped;
  std::thread to_join;
  {
    std::unique_lock<std::mutex> lock(mutex_);
    stopping_ = true;
    dropped.swap(queue_);
    wake_.notify_all();
    if (!thread_.joinable()) return;
    to_join = std::move(thread_);
  }
  to_join.join();
}

}  // namespace net_instaweb

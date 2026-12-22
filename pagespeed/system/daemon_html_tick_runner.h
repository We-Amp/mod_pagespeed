// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_TICK_RUNNER_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_TICK_RUNNER_H_

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

#include "pagespeed/kernel/base/basictypes.h"

namespace net_instaweb {

class DaemonHtmlEngine;

// Runs the HTML cache engine's periodic ticks (purge poll, statistics,
// circuit breaker) on one background thread, for a server whose requests
// would otherwise run them inline (Apache, IIS).  The ticks read and write
// the site's purge-epoch file and the breaker's record, which can wait for a
// file lock and a flush; a request only posts the tick and goes on.
//
// One per server context.  The thread starts at the first post, never at
// construction, so a server that forks its workers (Apache) starts it in
// the worker that serves the request, never in the parent before the fork.
//
// Ticks run one at a time, in the order they were posted.  While a tick of
// one kind is queued or running, another of that kind is dropped (the next
// interval posts it again), so a slow disk never piles ticks up.  Nothing
// posted here ever runs on the posting thread.
class DaemonHtmlTickRunner {
 public:
  enum class Tick { kPurgePoll = 0, kStatistics = 1, kBreaker = 2 };
  static constexpr int64 kStatisticsTickMs = 10 * 1000;

  DaemonHtmlTickRunner() = default;
  // ShutDown().
  ~DaemonHtmlTickRunner();

  // Queues `work` as a tick of kind `tick` and returns at once.  False, and
  // `work` dropped unrun, while a tick of that kind is queued or running,
  // once shut down, or when the thread could not be started (the next post
  // tries again).
  bool Post(Tick tick, std::function<void()> work);

  // A request's tick point: posts each of `engine`'s ticks that is due at
  // `now_ms` (the purge poll every max(1, poll) seconds, the statistics
  // every kStatisticsTickMs, the breaker as DaemonHtmlEngine::
  // BreakerTickDue says).  First, on the calling thread, reads the
  // breaker's record without waiting when the last read is a tick old
  // (DaemonHtmlEngine::RefreshBreakerBeforeServe), so the request's serve
  // decision finds it fresh.  A re-arm found that way (a record of a newer
  // generation, which only a breaker tick can adopt) is handed to the tick
  // thread ahead of any queued tick, and the request waits for it at most
  // the adopt wait (kAdoptWaitMs); while a breaker tick is already queued or
  // running, the request does not wait at all.  A request not adopted in
  // time is decided as the peek left it: not from the cache.  A breaker tick
  // that could not adopt it (the purge epoch unreadable) leaves the record
  // fresh for one breaker interval, after which the next request that finds
  // the re-arm waits again: at most one adopt wait per breaker interval in
  // each process.  The engine
  // must have the peek turned on (set_breaker_peek_before_serve) and must
  // outlive this runner's shutdown.
  void PostDue(DaemonHtmlEngine* engine, int64 now_ms,
               int64 cache_flush_poll_interval_sec);

  // The longest a request waits for the tick thread to adopt a re-arm.
  static constexpr int64 kAdoptWaitMs = 250;
  // Tests only: another adopt wait.
  void set_adopt_wait_ms_for_testing(int64 ms) { adopt_wait_ms_ = ms; }

  // Drops every queued tick, refuses later posts, and waits up to
  // `timeout_ms` for a running tick to finish.  True when the thread is
  // gone (or never started).  False when a tick is still running, when the
  // runner's lock could not be taken within `timeout_ms` (a prefork child
  // stopping from a signal handler that interrupted a request inside
  // Post), or when called from the tick thread itself: then neither this
  // object nor anything a tick reaches may be destroyed; the caller leaves
  // them to the process exit.  Never waits longer than `timeout_ms`.  A runner
  // whose stop timed out still has a joinable thread, and its destructor would
  // wait for it without limit: that is safe only because the owner is then
  // never destroyed (Apache leaves it to the process exit, IIS leaves the
  // factory undeleted).
  bool ShutDownFor(int64 timeout_ms);
  // As ShutDownFor, waiting as long as the running tick takes.
  void ShutDown();

  // Tests only: holds the runner's lock while the returned lock lives.
  std::unique_lock<std::timed_mutex> LockForTesting() {
    return std::unique_lock<std::timed_mutex>(mutex_);
  }

 private:
  static constexpr int kTicks = 3;
  struct Item {
    Tick tick;
    std::function<void()> work;
  };

  void Run();
  // With mutex_ held: starts the thread unless it runs.  False when it
  // could not be started.
  bool StartThreadLocked();
  // PostDue's re-arm hand-off: queues a breaker tick of `engine` at the
  // front and waits for it at most adopt_wait_ms_.  Returns at once while a
  // breaker tick is queued or running, or once shutting down.
  void AdoptOnTickThread(DaemonHtmlEngine* engine);

  // Timed, so a shutdown never waits for it longer than its bound.
  std::timed_mutex mutex_;
  std::condition_variable_any wake_;
  std::condition_variable_any idle_;
  // Breaker ticks completed, and the signal of each: the adopt wait's
  // alone (a shutdown never touches it).
  uint64 breaker_ticks_done_ = 0;
  std::condition_variable_any breaker_done_;
  std::deque<Item> queue_;
  // Per kind: queued or running.
  bool busy_[kTicks] = {false, false, false};
  bool running_ = false;
  // Set before the lock is taken, so a shutdown that cannot take it still
  // stops later posts and ticks.
  std::atomic<bool> stopping_{false};
  std::thread thread_;

  std::atomic<int64> adopt_wait_ms_{kAdoptWaitMs};

  // When each tick was last posted, or 0.
  std::atomic<int64> last_poll_ms_{0};
  std::atomic<int64> last_stats_ms_{0};

  DaemonHtmlTickRunner(const DaemonHtmlTickRunner&) = delete;
  DaemonHtmlTickRunner& operator=(const DaemonHtmlTickRunner&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_TICK_RUNNER_H_

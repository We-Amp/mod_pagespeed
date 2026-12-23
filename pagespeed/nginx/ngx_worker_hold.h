/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 We-Amp B.V.
 */

// Keeps an nginx worker process that is stopping gracefully until the requests
// that wait for the module are answered.
//
// Such a worker leaves as soon as no timer is left, and a request that waits
// for the module alone has none of nginx's.  This class counts those requests
// and says when the caller's one timer has to run.  nginx gives a module no
// call when a graceful stop begins, and looks for timers right after it, so
// the timer runs whenever a request waits, stopping or not.
//
// Deliberately nginx-free so it is unit tested standalone
// (test/pagespeed/nginx).  Used on the event thread only.

#ifndef NGX_WORKER_HOLD_H_
#define NGX_WORKER_HOLD_H_

#include <cstdint>

namespace net_instaweb {

class NgxWorkerHold {
 public:
  // The longest a stopping worker is held, and what a configured
  // worker_shutdown_timeout is extended by: when that expires nginx ends the
  // requests, which releases them here.
  static const int64_t kMaxHoldMs = 60 * 1000;
  static const int64_t kShutdownTimeoutSlackMs = 2 * 1000;

  enum class Tick {
    kIdle,      // Nothing waits: leave the timer off.
    kContinue,  // Run the timer again.
    kGiveUp,    // The limit is reached, just now: leave the timer off.
  };

  // A request starts to wait.  True: start the timer.
  bool Acquire();
  // A request no longer waits.  True: stop the timer.
  bool Release();
  // The timer ran.  shutdown_timeout_ms is worker_shutdown_timeout, 0 if not
  // set.  The limit counts from the first tick that sees the worker stopping.
  Tick OnTimer(bool stopping, int64_t now_ms, int64_t shutdown_timeout_ms);

  int waiting() const { return waiting_; }

 private:
  int waiting_ = 0;
  bool stop_seen_ = false;
  bool given_up_ = false;  // Final: this worker is not held again.
  int64_t stop_seen_ms_ = 0;
};

}  // namespace net_instaweb

#endif  // NGX_WORKER_HOLD_H_

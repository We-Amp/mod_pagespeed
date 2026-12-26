/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 We-Amp B.V.
 */

#include "pagespeed/nginx/ngx_worker_hold.h"

#include <algorithm>

namespace net_instaweb {

const int64_t NgxWorkerHold::kMaxHoldMs;
const int64_t NgxWorkerHold::kShutdownTimeoutSlackMs;

bool NgxWorkerHold::Acquire() { return ++waiting_ == 1 && !given_up_; }

bool NgxWorkerHold::Release() {
  if (waiting_ == 0) {
    return false;
  }
  return --waiting_ == 0;
}

NgxWorkerHold::Tick NgxWorkerHold::OnTimer(bool stopping, int64_t now_ms,
                                           int64_t shutdown_timeout_ms) {
  if (waiting_ == 0 || given_up_) {
    return Tick::kIdle;
  }
  if (!stopping) {
    return Tick::kContinue;
  }
  if (!stop_seen_) {
    stop_seen_ = true;
    stop_seen_ms_ = now_ms;
  }
  int64_t limit_ms = kMaxHoldMs;
  if (shutdown_timeout_ms > 0) {
    limit_ms =
        std::min(limit_ms, shutdown_timeout_ms + kShutdownTimeoutSlackMs);
  }
  if (now_ms - stop_seen_ms_ < limit_ms) {
    return Tick::kContinue;
  }
  given_up_ = true;
  return Tick::kGiveUp;
}

}  // namespace net_instaweb

/*
 * SPDX-License-Identifier: Apache-2.0
 * Copyright (c) 2026 We-Amp B.V.
 */

#include "pagespeed/nginx/ngx_worker_hold.h"

#include "gtest/gtest.h"

namespace net_instaweb {
namespace {

using Tick = NgxWorkerHold::Tick;

TEST(NgxWorkerHoldTest, TimerRunsWhileARequestWaits) {
  NgxWorkerHold hold;
  EXPECT_EQ(Tick::kIdle, hold.OnTimer(false, 0, 0));
  EXPECT_TRUE(hold.Acquire());
  EXPECT_FALSE(hold.Acquire());
  EXPECT_EQ(2, hold.waiting());
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(false, 1000, 0));
  EXPECT_FALSE(hold.Release());
  EXPECT_TRUE(hold.Release());
  EXPECT_EQ(Tick::kIdle, hold.OnTimer(true, 2000, 0));
  EXPECT_TRUE(hold.Acquire());
}

TEST(NgxWorkerHoldTest, ReleaseWithoutAcquireIsHarmless) {
  NgxWorkerHold hold;
  EXPECT_FALSE(hold.Release());
  EXPECT_EQ(0, hold.waiting());
  EXPECT_TRUE(hold.Acquire());
}

TEST(NgxWorkerHoldTest, LimitCountsFromTheStop) {
  NgxWorkerHold hold;
  hold.Acquire();
  const int64_t stop = 10 * NgxWorkerHold::kMaxHoldMs;
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(false, stop - 1, 0));
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(true, stop, 0));
  EXPECT_EQ(Tick::kContinue,
            hold.OnTimer(true, stop + NgxWorkerHold::kMaxHoldMs - 1, 0));
  EXPECT_EQ(Tick::kGiveUp,
            hold.OnTimer(true, stop + NgxWorkerHold::kMaxHoldMs, 0));
}

TEST(NgxWorkerHoldTest, TheLimitIsFinal) {
  NgxWorkerHold hold;
  hold.Acquire();
  hold.OnTimer(true, 0, 0);
  EXPECT_EQ(Tick::kGiveUp, hold.OnTimer(true, NgxWorkerHold::kMaxHoldMs, 0));
  EXPECT_EQ(Tick::kIdle, hold.OnTimer(true, NgxWorkerHold::kMaxHoldMs + 1, 0));
  hold.Release();
  EXPECT_FALSE(hold.Acquire());
}

TEST(NgxWorkerHoldTest, ShorterShutdownTimeoutLowersTheLimit) {
  NgxWorkerHold hold;
  hold.Acquire();
  const int64_t limit = 5000 + NgxWorkerHold::kShutdownTimeoutSlackMs;
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(true, 0, 5000));
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(true, limit - 1, 5000));
  EXPECT_EQ(Tick::kGiveUp, hold.OnTimer(true, limit, 5000));
}

TEST(NgxWorkerHoldTest, LongerShutdownTimeoutDoesNotRaiseIt) {
  NgxWorkerHold hold;
  hold.Acquire();
  const int64_t hour = 3600 * 1000;
  EXPECT_EQ(Tick::kContinue, hold.OnTimer(true, 0, hour));
  EXPECT_EQ(Tick::kGiveUp, hold.OnTimer(true, NgxWorkerHold::kMaxHoldMs, hour));
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/optimizer_volume_state.h"

#include <algorithm>
#include <chrono>
#include <utility>

#include "pagespeed/kernel/base/statistics.h"

namespace net_instaweb {

const char OptimizerVolumeState::kAttachedMs[] = "optimizer_volume_attached_ms";
const char OptimizerVolumeState::kFailedMs[] = "optimizer_volume_failed_ms";
const char OptimizerVolumeState::kFailingSinceMs[] =
    "optimizer_volume_failing_since_ms";
const char OptimizerVolumeState::kReason[] = "optimizer_volume_reason";
const char OptimizerVolumeState::kGaveUpMs[] = "optimizer_volume_gave_up_ms";

namespace {

// Another process can have read the clock just after this one.
constexpr int64_t kFutureToleranceMs = int64_t{60} * 1000;

void ClearIfInFuture(UpDownCounter* gauge, int64_t now_ms) {
  if (gauge->Get() > now_ms + kFutureToleranceMs) {
    gauge->Set(0);
  }
}

}  // namespace

void OptimizerVolumeState::InitStats(Statistics* statistics) {
  // Global: every virtual host's console reads the whole server's state.
  for (const char* name :
       {kAttachedMs, kFailedMs, kFailingSinceMs, kReason, kGaveUpMs}) {
    statistics->AddGlobalUpDownCounter(name);
  }
}

OptimizerVolumeState::OptimizerVolumeState()
    : wall_clock_([] {
        return static_cast<int64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count());
      }) {}

void OptimizerVolumeState::set_wall_clock_for_testing(Clock clock) {
  std::lock_guard<std::mutex> lock(mu_);
  wall_clock_ = std::move(clock);
}

void OptimizerVolumeState::AddStatistics(Statistics* statistics,
                                         int64_t monotonic_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  if (statistics == nullptr || std::find(statistics_.begin(), statistics_.end(),
                                         statistics) != statistics_.end()) {
    return;
  }
  statistics_.push_back(statistics);
  WriteLocked(statistics, /*was_failing=*/false, monotonic_ms);
}

void OptimizerVolumeState::RemoveStatistics(Statistics* statistics) {
  std::lock_guard<std::mutex> lock(mu_);
  statistics_.erase(
      std::remove(statistics_.begin(), statistics_.end(), statistics),
      statistics_.end());
}

void OptimizerVolumeState::NoteAttached(int64_t monotonic_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  NoteLocked(State::kAttached, OptimizerVolumeProblem::kNone, false,
             monotonic_ms);
}

void OptimizerVolumeState::NoteFailing(OptimizerVolumeProblem problem,
                                       bool gave_up, int64_t monotonic_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  NoteLocked(State::kFailing, problem, gave_up, monotonic_ms);
}

void OptimizerVolumeState::Renew(int64_t monotonic_ms) {
  std::lock_guard<std::mutex> lock(mu_);
  NoteLocked(state_, problem_, gave_up_, monotonic_ms);
}

bool OptimizerVolumeState::failing_past_grace(int64_t monotonic_ms) const {
  std::lock_guard<std::mutex> lock(mu_);
  return state_ == State::kFailing &&
         (gave_up_ || monotonic_ms - failing_since_monotonic_ms_ >= kGraceMs);
}

void OptimizerVolumeState::NoteLocked(State state,
                                      OptimizerVolumeProblem problem,
                                      bool gave_up, int64_t monotonic_ms) {
  if (state == State::kUnknown) {
    return;
  }
  const bool changed =
      state != state_ || problem != problem_ || gave_up != gave_up_;
  if (!changed && monotonic_ms < next_renewal_ms_) {
    return;
  }
  const bool was_failing = state_ == State::kFailing;
  if (state == State::kFailing && !was_failing) {
    failing_since_monotonic_ms_ = monotonic_ms;
  }
  state_ = state;
  problem_ = problem;
  gave_up_ = gave_up;
  next_renewal_ms_ = monotonic_ms + kRenewMs;
  for (Statistics* statistics : statistics_) {
    WriteLocked(statistics, was_failing, monotonic_ms);
  }
}

void OptimizerVolumeState::WriteLocked(Statistics* statistics, bool was_failing,
                                       int64_t monotonic_ms) {
  if (state_ == State::kUnknown) {
    return;
  }
  const int64_t now_ms = wall_clock_();
  UpDownCounter* attached = statistics->GetUpDownCounter(kAttachedMs);
  UpDownCounter* failed = statistics->GetUpDownCounter(kFailedMs);
  UpDownCounter* since = statistics->GetUpDownCounter(kFailingSinceMs);
  UpDownCounter* gave_up = statistics->GetUpDownCounter(kGaveUpMs);
  for (UpDownCounter* gauge : {attached, failed, since, gave_up}) {
    ClearIfInFuture(gauge, now_ms);
  }
  if (state_ == State::kAttached) {
    // The end of this process's own failure ends the period, unless another
    // process has reported a failure since: that one may still last.
    if ((was_failing && failed->Get() == last_failed_wall_ms_) ||
        failed->Get() + kStaleMs <= now_ms) {
      since->Set(0);
    }
    attached->Set(now_ms);
    return;
  }
  const int64_t own_since_ms =
      now_ms - (monotonic_ms - failing_since_monotonic_ms_);
  const int64_t since_ms = since->Get();
  // Also when no process has the volume open: whoever failed has not said so
  // for so long that it may have ended, and this failure can be a new one.
  const bool earlier_failure_is_over =
      failed->Get() + kStaleMs <= std::max(attached->Get(), now_ms);
  if (since_ms <= 0 || since_ms > own_since_ms || earlier_failure_is_over) {
    since->Set(own_since_ms);
  }
  statistics->GetUpDownCounter(kReason)->Set(static_cast<int64_t>(problem_));
  if (gave_up_) {
    gave_up->Set(now_ms);
  }
  failed->Set(now_ms);
  last_failed_wall_ms_ = now_ms;
}

}  // namespace net_instaweb

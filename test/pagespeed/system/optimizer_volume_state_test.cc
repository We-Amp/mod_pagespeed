// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The published state of the optimizer's cache volume: several processes
// write the same gauges, and processes come and go without cleaning up.

#include "pagespeed/system/optimizer_volume_state.h"

#include <cstdint>
#include <memory>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_statistics.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {
namespace {

using Problem = OptimizerVolumeProblem;
constexpr int64_t kMinute = int64_t{60} * 1000;

class OptimizerVolumeStateTest : public testing::Test {
 protected:
  OptimizerVolumeStateTest()
      : threads_(Platform::CreateThreadSystem()), stats_(threads_.get()) {
    OptimizerVolumeState::InitStats(&stats_);
  }

  // One server process.
  std::unique_ptr<OptimizerVolumeState> Process() {
    auto state = std::make_unique<OptimizerVolumeState>();
    state->set_wall_clock_for_testing([this] { return wall_ms_; });
    state->AddStatistics(&stats_, mono_ms_);
    return state;
  }

  void Pass(int64_t ms) {
    wall_ms_ += ms;
    mono_ms_ += ms;
  }

  int64_t Get(const char* name) {
    return stats_.GetUpDownCounter(name)->Get();
  }

  // The reader's rules, as the class comment gives them and the admin console
  // applies them.
  bool Failing() {
    return Get(OptimizerVolumeState::kFailedMs) > 0 &&
           Get(OptimizerVolumeState::kFailedMs) +
                   OptimizerVolumeState::kStaleMs >
               Get(OptimizerVolumeState::kAttachedMs);
  }
  bool GaveUp() {
    return Failing() && Get(OptimizerVolumeState::kGaveUpMs) +
                                OptimizerVolumeState::kStaleMs >
                            Get(OptimizerVolumeState::kFailedMs);
  }
  bool Shown() {
    const int64_t since = Get(OptimizerVolumeState::kFailingSinceMs);
    return GaveUp() || (Failing() && since > 0 &&
                        Get(OptimizerVolumeState::kFailedMs) - since >=
                            OptimizerVolumeState::kGraceMs);
  }

  std::unique_ptr<ThreadSystem> threads_;
  SimpleStats stats_;
  int64_t wall_ms_ = 1790000000000;
  int64_t mono_ms_ = 5000;
};

TEST_F(OptimizerVolumeStateTest, NothingIsWrittenWithoutAState) {
  auto process = Process();
  process->Renew(mono_ms_);
  EXPECT_EQ(0, Get(OptimizerVolumeState::kAttachedMs));
  EXPECT_EQ(0, Get(OptimizerVolumeState::kFailedMs));
  EXPECT_FALSE(Shown());
}

TEST_F(OptimizerVolumeStateTest, WritesOnAChangeAndThenOncePerRenewal) {
  auto process = Process();
  process->NoteFailing(Problem::kMissing, false, mono_ms_);
  const int64_t first = Get(OptimizerVolumeState::kFailedMs);
  EXPECT_EQ(wall_ms_, first);
  EXPECT_EQ(static_cast<int64_t>(Problem::kMissing),
            Get(OptimizerVolumeState::kReason));

  Pass(kMinute - 1);
  process->NoteFailing(Problem::kMissing, false, mono_ms_);
  process->Renew(mono_ms_);
  EXPECT_EQ(first, Get(OptimizerVolumeState::kFailedMs)) << "written early";
  Pass(1);
  process->Renew(mono_ms_);
  EXPECT_EQ(wall_ms_, Get(OptimizerVolumeState::kFailedMs));
  EXPECT_EQ(first, Get(OptimizerVolumeState::kFailingSinceMs));

  // Another reason is a change, and does not start a new period.
  Pass(1);
  process->NoteFailing(Problem::kDamaged, false, mono_ms_);
  EXPECT_EQ(wall_ms_, Get(OptimizerVolumeState::kFailedMs));
  EXPECT_EQ(static_cast<int64_t>(Problem::kDamaged),
            Get(OptimizerVolumeState::kReason));
  EXPECT_EQ(first, Get(OptimizerVolumeState::kFailingSinceMs));
}

TEST_F(OptimizerVolumeStateTest, AStartOrAPurgeStaysWithinTheGrace) {
  auto process = Process();
  process->NoteFailing(Problem::kMissing, false, mono_ms_);
  Pass(kMinute);
  process->Renew(mono_ms_);
  EXPECT_FALSE(Shown());
  EXPECT_FALSE(process->failing_past_grace(mono_ms_));
  process->NoteAttached(mono_ms_);
  EXPECT_FALSE(Shown());
  EXPECT_EQ(0, Get(OptimizerVolumeState::kFailingSinceMs));

  // Later, a purge: its grace starts anew.
  Pass(60 * kMinute);
  process->NoteFailing(Problem::kChangedWhileOpening, false, mono_ms_);
  EXPECT_FALSE(Shown());
}

TEST_F(OptimizerVolumeStateTest, ALastingFailureShowsAndEndsWithTheRecovery) {
  auto process = Process();
  process->NoteFailing(Problem::kMissing, false, mono_ms_);
  for (int i = 0; i < 2; ++i) {
    EXPECT_FALSE(Shown());
    Pass(kMinute);
    process->Renew(mono_ms_);
  }
  EXPECT_TRUE(Shown());
  EXPECT_FALSE(GaveUp());
  EXPECT_TRUE(process->failing_past_grace(mono_ms_));

  process->NoteAttached(mono_ms_);
  EXPECT_FALSE(Shown());
  EXPECT_FALSE(process->failing_past_grace(mono_ms_));
}

TEST_F(OptimizerVolumeStateTest, FreshProcessesThatAttachDoNotHideAFailure) {
  // Workers that are recycled often: only a process that was itself failing
  // ends the period.
  auto failing = Process();
  failing->NoteFailing(Problem::kNoPermission, false, mono_ms_);
  for (int i = 0; i < 6; ++i) {
    Process()->NoteAttached(mono_ms_);
    Pass(kMinute / 2);
    failing->Renew(mono_ms_);
  }
  EXPECT_TRUE(Shown());

  // One of two failing processes recovers: the other one puts the start of
  // its own failure back.
  auto second = Process();
  second->NoteFailing(Problem::kNoPermission, false, mono_ms_);
  second->NoteAttached(mono_ms_);
  EXPECT_FALSE(Shown());
  Pass(kMinute);
  second->Renew(mono_ms_);
  failing->Renew(mono_ms_);
  EXPECT_TRUE(Shown());
}

TEST_F(OptimizerVolumeStateTest, OneOfSeveralThatRecoversDoesNotHideTheRest) {
  auto first = Process();
  auto second = Process();
  first->NoteFailing(Problem::kMissing, false, mono_ms_);
  Pass(10);
  second->NoteFailing(Problem::kMissing, false, mono_ms_);
  for (int i = 0; i < 3; ++i) {
    Pass(kMinute);
    first->Renew(mono_ms_);
    Pass(10);
    second->Renew(mono_ms_);
  }
  EXPECT_TRUE(Shown());
  Pass(10);
  first->NoteAttached(mono_ms_);
  EXPECT_TRUE(Shown());
  Pass(10);
  second->NoteAttached(mono_ms_);
  EXPECT_FALSE(Shown());
  EXPECT_EQ(0, Get(OptimizerVolumeState::kFailingSinceMs));
}

TEST_F(OptimizerVolumeStateTest, AnAttachedProcessClearsAFailureThatIsOver) {
  Process()->NoteFailing(Problem::kMissing, false, mono_ms_);  // and it ends
  auto attached = Process();
  attached->NoteAttached(mono_ms_);
  EXPECT_LT(0, Get(OptimizerVolumeState::kFailingSinceMs));
  Pass(3 * kMinute);
  attached->Renew(mono_ms_);
  EXPECT_EQ(0, Get(OptimizerVolumeState::kFailingSinceMs));
}

TEST_F(OptimizerVolumeStateTest, AFailureAfterAnIdleTimeHasItsOwnStart) {
  // A process fails and ends; then nothing happens, so no process with the
  // volume open says that it is over.
  auto ended = Process();
  ended->NoteFailing(Problem::kMissing, false, mono_ms_);
  ended.reset();
  Pass(60 * kMinute);
  auto process = Process();
  process->NoteFailing(Problem::kBusy, false, mono_ms_);
  EXPECT_EQ(wall_ms_, Get(OptimizerVolumeState::kFailingSinceMs));
  EXPECT_FALSE(Shown());

  // The same process, idle while it fails: its start is still the real one.
  const int64_t since = wall_ms_;
  Pass(60 * kMinute);
  process->Renew(mono_ms_);
  EXPECT_EQ(since, Get(OptimizerVolumeState::kFailingSinceMs));
  EXPECT_TRUE(Shown());
}

TEST_F(OptimizerVolumeStateTest, AProcessThatEndedLeavesNothingBehind) {
  auto attached = Process();
  attached->NoteAttached(mono_ms_);
  for (const bool gave_up : {false, true}) {
    SCOPED_TRACE(gave_up);
    auto failing = Process();
    failing->NoteFailing(Problem::kNoPermission, gave_up, mono_ms_);
    Pass(2 * kMinute);
    failing->Renew(mono_ms_);
    attached->Renew(mono_ms_);
    EXPECT_TRUE(Shown());
    EXPECT_EQ(gave_up, GaveUp());
    failing.reset();
    for (int i = 0; i < 3; ++i) {
      Pass(kMinute);
      attached->Renew(mono_ms_);
    }
    EXPECT_FALSE(Failing());
    EXPECT_FALSE(GaveUp());

    // A later failure gets its own grace, not the old start.
    auto later = Process();
    later->NoteFailing(Problem::kMissing, false, mono_ms_);
    EXPECT_FALSE(Shown());
    later->NoteAttached(mono_ms_);
  }
}

TEST_F(OptimizerVolumeStateTest, AGiveUpEndsWithItsProcessWhileAnotherWaits) {
  auto gave_up = Process();
  auto waiting = Process();
  gave_up->NoteFailing(Problem::kNoPermission, true, mono_ms_);
  waiting->NoteFailing(Problem::kMissing, false, mono_ms_);
  EXPECT_TRUE(GaveUp());
  gave_up.reset();
  for (int i = 0; i < 3; ++i) {
    Pass(kMinute);
    waiting->Renew(mono_ms_);
  }
  EXPECT_TRUE(Shown());
  EXPECT_FALSE(GaveUp());
  EXPECT_EQ(static_cast<int64_t>(Problem::kMissing),
            Get(OptimizerVolumeState::kReason));
}

TEST_F(OptimizerVolumeStateTest, AnIdleServerKeepsItsLastKnownState) {
  auto process = Process();
  process->NoteFailing(Problem::kMissing, true, mono_ms_);
  Pass(int64_t{24} * 60 * kMinute);
  EXPECT_TRUE(Shown());
}

TEST_F(OptimizerVolumeStateTest, TheClockCanJumpBack) {
  // A failure that ended just before the jump does not stay.
  auto process = Process();
  process->NoteFailing(Problem::kMissing, true, mono_ms_);
  wall_ms_ -= int64_t{24} * 60 * kMinute;
  process->NoteAttached(mono_ms_);
  EXPECT_FALSE(Shown());
  EXPECT_FALSE(Failing());

  // One that starts after the jump is not hidden by an attach before it.
  wall_ms_ -= int64_t{24} * 60 * kMinute;
  auto failing = Process();
  failing->NoteFailing(Problem::kMissing, false, mono_ms_);
  Pass(2 * kMinute);
  failing->Renew(mono_ms_);
  EXPECT_TRUE(Shown());

  // One that lasts across the jump stays shown, from its real start.
  wall_ms_ -= int64_t{24} * 60 * kMinute;
  Pass(kMinute);
  failing->Renew(mono_ms_);
  EXPECT_TRUE(Shown());
  EXPECT_EQ(wall_ms_ - 3 * kMinute, Get(OptimizerVolumeState::kFailingSinceMs));
}

TEST_F(OptimizerVolumeStateTest, StatisticsCanBeAddedLateAndRemoved) {
  OptimizerVolumeState state;
  state.set_wall_clock_for_testing([this] { return wall_ms_; });
  state.NoteFailing(Problem::kBusy, false, mono_ms_);
  EXPECT_EQ(0, Get(OptimizerVolumeState::kFailedMs));
  Pass(kMinute / 2);
  state.AddStatistics(&stats_, mono_ms_);
  state.AddStatistics(&stats_, mono_ms_);  // a second host of the same server
  EXPECT_EQ(wall_ms_, Get(OptimizerVolumeState::kFailedMs));
  EXPECT_EQ(wall_ms_ - kMinute / 2,
            Get(OptimizerVolumeState::kFailingSinceMs));

  state.RemoveStatistics(&stats_);
  const int64_t before = Get(OptimizerVolumeState::kFailedMs);
  Pass(5 * kMinute);
  state.Renew(mono_ms_);
  EXPECT_EQ(before, Get(OptimizerVolumeState::kFailedMs));
}

TEST_F(OptimizerVolumeStateTest, AReloadStartsWithEmptyGauges) {
  // The root process makes a new segment for each configuration while old
  // children still write to theirs.
  NullMessageHandler handler;
  MockTimer timer(threads_->NewMutex(), wall_ms_);
  MemFileSystem fs(threads_.get(), &timer);
  InProcessSharedMem old_memory(threads_.get());
  InProcessSharedMem new_memory(threads_.get());
  const auto segment = [&](InProcessSharedMem* memory) {
    auto stats = std::make_unique<SharedMemStatistics>(
        3000, 100000, "/stats.log", false, "in_mem", memory, &handler, &fs,
        &timer);
    OptimizerVolumeState::InitStats(stats.get());
    EXPECT_TRUE(stats->Init(true, &handler));
    return stats;
  };
  auto old_stats = segment(&old_memory);
  OptimizerVolumeState old_child;
  old_child.set_wall_clock_for_testing([this] { return wall_ms_; });
  old_child.AddStatistics(old_stats.get(), mono_ms_);
  old_child.NoteFailing(Problem::kNoPermission, true, mono_ms_);
  EXPECT_LT(0, old_stats->GetUpDownCounter(OptimizerVolumeState::kGaveUpMs)
                   ->Get());

  auto new_stats = segment(&new_memory);
  Pass(kMinute);
  old_child.Renew(mono_ms_);
  for (const char* name :
       {OptimizerVolumeState::kAttachedMs, OptimizerVolumeState::kFailedMs,
        OptimizerVolumeState::kFailingSinceMs, OptimizerVolumeState::kReason,
        OptimizerVolumeState::kGaveUpMs}) {
    EXPECT_EQ(0, new_stats->GetUpDownCounter(name)->Get()) << name;
  }
  old_stats->GlobalCleanup(&handler);
  new_stats->GlobalCleanup(&handler);
}

}  // namespace
}  // namespace net_instaweb

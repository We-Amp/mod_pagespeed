/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 * 
 *   http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include "pagespeed/kernel/cache/purge_context.h"

#include <memory>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/named_lock_manager.h"
#include "pagespeed/kernel/base/null_statistics.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/util/threadsafe_lock_manager.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"

namespace {

const int kMaxBytes = 100;
const char kPurgeFile[] = "/cache/cache.flush";

}  // namespace

namespace net_instaweb {

class PurgeContextTest : public ::testing::Test,
                         public ::testing::WithParamInterface<bool> {
 public:
  bool PollAndTest(const GoogleString& url, int64 now_ms,
                   const CopyOnWrite<PurgeSet>& purge_set,
                   PurgeContext* purge_context) {
    purge_context->PollFileSystem();
    return purge_set->IsValid(url, now_ms);
  }

  bool PollAndTest1(const GoogleString& url, int64 now_ms) {
    return PollAndTest(url, now_ms, purge_set1_, purge_context1_.get());
  }

  bool PollAndTest2(const GoogleString& url, int64 now_ms) {
    return PollAndTest(url, now_ms, purge_set2_, purge_context2_.get());
  }

 protected:
  PurgeContextTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms),
        message_handler_(thread_system_->NewMutex()),
        file_system_(thread_system_.get(), &timer_),
        scheduler_(thread_system_.get(), &timer_),
        lock_manager_(&scheduler_) {
    if (HasValidStats()) {
      statistics_ = std::make_unique<SimpleStats>(thread_system_.get());
    } else {
      statistics_ = std::make_unique<NullStatistics>();
    }
    PurgeContext::InitStats(statistics_.get());
    purge_context1_.reset(MakePurgeContext());
    purge_context2_.reset(MakePurgeContext());

    purge_context1_->SetUpdateCallback(
        NewPermanentCallback(this, &PurgeContextTest::UpdatePurgeSet1));
    SetCallback2();

    message_handler_.AddPatternToSkipPrinting("*opening input file*");
  }

  void SetCallback2() {
    purge_context2_->SetUpdateCallback(
        NewPermanentCallback(this, &PurgeContextTest::UpdatePurgeSet2));
  }

  bool HasValidStats() const { return GetParam(); }

  PurgeContext* MakePurgeContext() {
    return new PurgeContext(kPurgeFile, &file_system_, &timer_, kMaxBytes,
                            thread_system_.get(), &lock_manager_, &scheduler_,
                            statistics_.get(), &message_handler_);
  }

  void ExpectSuccessHelper(bool x, StringPiece reason) { EXPECT_TRUE(x); }
  PurgeContext::PurgeCallback* ExpectSuccess() {
    return NewCallback(this, &PurgeContextTest::ExpectSuccessHelper);
  }

  void ExpectPurgeSetFullHelper(bool x, StringPiece reason) {
    EXPECT_FALSE(x);
    EXPECT_EQ(PurgeContext::kPurgeSetFull, reason);
    ++num_refused_;
  }
  PurgeContext::PurgeCallback* ExpectPurgeSetFull() {
    return NewCallback(this, &PurgeContextTest::ExpectPurgeSetFullHelper);
  }

  // Overwrites a file the purge context just wrote, so its verify fails.
  void ClobberFile(const GoogleString& filename) {
    ++num_clobbers_;
    ASSERT_TRUE(file_system_.WriteFile(filename.c_str(), "clobbered",
                                       &message_handler_));
  }
  MemFileSystem::FileCallback* ClobberOnWrite() {
    return NewCallback(this, &PurgeContextTest::ClobberFile);
  }

  int file_parse_failures() {
    return statistics_->GetVariable(PurgeContext::kFileParseFailures)->Get();
  }

  int num_file_stats() {
    return statistics_->GetVariable(PurgeContext::kFileStats)->Get();
  }

  int ExpectStat(int expected_value) const {
    return HasValidStats() ? expected_value : 0;
  }

  int file_writes() {
    return statistics_->GetVariable(PurgeContext::kFileWrites)->Get();
  }

  void UpdatePurgeSet1(const CopyOnWrite<PurgeSet>& purge_set) {
    purge_set1_ = purge_set;
  }

  void UpdatePurgeSet2(const CopyOnWrite<PurgeSet>& purge_set) {
    purge_set2_ = purge_set;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  MockMessageHandler message_handler_;
  MemFileSystem file_system_;
  MockScheduler scheduler_;
  ThreadSafeLockManager lock_manager_;
  std::unique_ptr<Statistics> statistics_;
  std::unique_ptr<PurgeContext> purge_context1_;
  std::unique_ptr<PurgeContext> purge_context2_;
  CopyOnWrite<PurgeSet> purge_set1_;
  CopyOnWrite<PurgeSet> purge_set2_;
  int num_refused_ = 0;
  int num_clobbers_ = 0;
};

TEST_P(PurgeContextTest, Empty) { EXPECT_TRUE(PollAndTest1("a", 500)); }

TEST_P(PurgeContextTest, InvalidationSharing) {
  // Set up a write-delay on purge_context1_, but let purge_context2_ have
  // immediate writes.
  purge_context1_->set_request_batching_delay_ms(1000);

  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->SetCachePurgeGlobalTimestampMs(400000, ExpectSuccess());
  purge_context1_->AddPurgeUrl("a", 500000, ExpectSuccess());
  EXPECT_EQ(0, file_writes());
  EXPECT_EQ(0, num_file_stats());

  // Prior to waiting for the new purge requests to be written, the purges
  // will not take effect.
  EXPECT_TRUE(PollAndTest1("a", 500000));
  EXPECT_TRUE(PollAndTest1("b", 399999));

  // Wait a second for the write-timer to fire, then both purges will be
  // written together in one file-write.
  scheduler_.AdvanceTimeMs(1000);
  EXPECT_EQ(ExpectStat(1), file_writes());
  EXPECT_EQ(ExpectStat(2), num_file_stats());

  if (!HasValidStats()) {
    scheduler_.AdvanceTimeMs(6000);
  }

  EXPECT_FALSE(PollAndTest1("a", 500000));
  EXPECT_TRUE(PollAndTest1("a", 500001));
  EXPECT_FALSE(PollAndTest1("b", 399999));
  EXPECT_FALSE(PollAndTest1("b", 400000));
  EXPECT_TRUE(PollAndTest1("b", 400001));

  // These will get transmitted to purge_context2_, which has not
  // yet read the cache invalidation file, but will pick up the
  // changes from the file system.
  EXPECT_FALSE(PollAndTest2("a", 500000));
  EXPECT_TRUE(PollAndTest2("a", 500001));
  EXPECT_FALSE(PollAndTest2("b", 399999));
  EXPECT_FALSE(PollAndTest2("b", 400000));
  EXPECT_TRUE(PollAndTest2("b", 400001));

  EXPECT_EQ(ExpectStat(4), num_file_stats());

  // Now push a time-based flush the other direction.  Because
  // we only poll the file system periodically we do have to advance
  // time.
  purge_context2_->SetCachePurgeGlobalTimestampMs(600000, ExpectSuccess());

  if (!HasValidStats()) {
    scheduler_.AdvanceTimeMs(6000);
  }

  // This will have immediate effect because purge_context2_ has no write-delay.
  EXPECT_FALSE(PollAndTest2("a", 500001));

  // There will also be no delay for purge_context1 because purge_context2_
  // found a new version of the purge file, it updated shared stat "purge_index"
  // which is cheaply checked in every context on every poll.
  EXPECT_FALSE(PollAndTest1("a", 500001));
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);  // force poll
  EXPECT_FALSE(PollAndTest1("a", 500001));
  EXPECT_TRUE(PollAndTest1("b", 600001));
  EXPECT_FALSE(PollAndTest2("a", 500001));
  EXPECT_TRUE(PollAndTest2("b", 600001));

  // Now invalidate 'b' till 700k.
  purge_context2_->AddPurgeUrl("b", 700000, ExpectSuccess());
  scheduler_.AdvanceTimeMs(HasValidStats() ? 1000 : 6000);
  EXPECT_FALSE(PollAndTest2("b", 700000));

  // Again, this new value is immediately reflected in purge_context1.
  EXPECT_FALSE(PollAndTest1("b", 700000));
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);  // force poll
  EXPECT_FALSE(PollAndTest1("b", 700000));
  EXPECT_TRUE(PollAndTest1("b", 700001));
  EXPECT_FALSE(PollAndTest2("b", 700000));
  EXPECT_TRUE(PollAndTest2("b", 700001));
  EXPECT_EQ(0, file_parse_failures());
}

TEST_P(PurgeContextTest, NonEvictingPurgeRefusedWhenSetIsFull) {
  // Each record costs its URL plus 8 bytes: two of these fit in kMaxBytes.
  const GoogleString url1 = StrCat("http://a.example/", GoogleString(20, '1'));
  const GoogleString url2 = StrCat("http://a.example/", GoogleString(20, '2'));
  const GoogleString url3 = StrCat("http://a.example/", GoogleString(20, '3'));
  scheduler_.AdvanceTimeMs(1000);
  const int64 cached_ms = timer_.NowMs();  // when another site cached "b"
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url1, timer_.NowMs(),
                                              ExpectSuccess());
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url2, timer_.NowMs(),
                                              ExpectSuccess());
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url3, timer_.NowMs(),
                                              ExpectPurgeSetFull());
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);  // force poll
  EXPECT_EQ(1, num_refused_);

  // The refused purge evicted nothing, so the whole-cache invalidation
  // timestamp did not move and other entries stay valid, in this context and
  // in the other one sharing the file.
  EXPECT_TRUE(PollAndTest1("b", cached_ms));
  EXPECT_TRUE(PollAndTest2("b", cached_ms));
  EXPECT_FALSE(PollAndTest1(url1, cached_ms + 1000));
  EXPECT_FALSE(PollAndTest2(url2, cached_ms + 2000));
  EXPECT_TRUE(PollAndTest1(url3, cached_ms));

  // An evicting purge (the whole-server console) still makes room.
  purge_context1_->AddPurgeUrl(url3, timer_.NowMs(), ExpectSuccess());
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);  // force poll
  EXPECT_FALSE(PollAndTest1(url3, cached_ms));
  EXPECT_FALSE(PollAndTest1("b", cached_ms));
  EXPECT_EQ(0, file_parse_failures());
}

TEST_P(PurgeContextTest, RefusedOnlyRoundLeavesPurgeFileAlone) {
  // Two of these fill kMaxBytes.
  const GoogleString url1 = StrCat("http://a.example/", GoogleString(20, '1'));
  const GoogleString url2 = StrCat("http://a.example/", GoogleString(20, '2'));
  const GoogleString url3 = StrCat("http://a.example/", GoogleString(20, '3'));
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url1, timer_.NowMs(),
                                              ExpectSuccess());
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url2, timer_.NowMs(),
                                              ExpectSuccess());
  scheduler_.AdvanceTimeMs(1000);
  GoogleString before;
  ASSERT_TRUE(file_system_.ReadFile(kPurgeFile, &before, &message_handler_));
  const int writes_before = file_writes();

  // A round in which the only purge is refused writes nothing: a write here
  // would be clobbered and fail its verify.
  file_system_.set_write_callback(ClobberOnWrite());
  purge_context1_->AddPurgeUrlWithoutEviction(url3, timer_.NowMs(),
                                              ExpectPurgeSetFull());
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);
  EXPECT_EQ(1, num_refused_);
  EXPECT_EQ(0, num_clobbers_);
  EXPECT_EQ(writes_before, file_writes());
  GoogleString after;
  ASSERT_TRUE(file_system_.ReadFile(kPurgeFile, &after, &message_handler_));
  EXPECT_EQ(before, after);
  file_system_.set_write_callback(nullptr);
}

TEST_P(PurgeContextTest, EmptyPurgeFile) {
  // The currently documented mechanism to flush the entire cache is
  // to simply touch CACHE_DIR/cache.flush.  This mode of operation
  // requires disabling purging in the context.
  purge_context1_->set_enable_purge(false);
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);
  ASSERT_TRUE(file_system_.WriteFile(kPurgeFile, "", &message_handler_));
  EXPECT_FALSE(PollAndTest1("b", timer_.NowMs() - 1));
  EXPECT_TRUE(PollAndTest1("b", timer_.NowMs() + 1));
  EXPECT_EQ(0, file_parse_failures());
}

// The flush file next to the purge file, with individual purging on.
class PurgeContextFlushFileTest : public PurgeContextTest {
 protected:
  static constexpr char kFlushFile[] = "/cache/touch.flush";

  PurgeContextFlushFileTest() {
    purge_context1_->set_flush_file(kFlushFile);
    purge_context2_->set_flush_file(kFlushFile);
  }

  // As `touch` does it, with the clock at `time_ms`.
  void Touch(int64 time_ms) {
    const int64 back_us = timer_.NowUs() - time_ms * Timer::kMsUs;
    timer_.StepWallClockBackUs(back_us);
    ASSERT_TRUE(file_system_.WriteFile(kFlushFile, "", &message_handler_));
    timer_.StepWallClockBackUs(-back_us);
  }

  void Poll() {
    scheduler_.AdvanceTimeMs(6 * Timer::kSecondMs);
    purge_context1_->PollFileSystem();
    purge_context2_->PollFileSystem();
  }

  // What both processes make of an entry of that time.
  bool Valid(const GoogleString& url, int64 time_ms) {
    const bool valid = purge_set1_->IsValid(url, time_ms);
    EXPECT_EQ(valid, purge_set2_->IsValid(url, time_ms)) << url;
    return valid;
  }

  // Makes the second context the one of another cache path.
  void UseOtherFiles(StringPiece purge_file, StringPiece flush_file) {
    purge_context2_ = std::make_unique<PurgeContext>(
        purge_file, &file_system_, &timer_, kMaxBytes, thread_system_.get(),
        &lock_manager_, &scheduler_, statistics_.get(), &message_handler_);
    purge_context2_->set_flush_file(flush_file);
    SetCallback2();
  }

  GoogleString PurgeRecord() {
    GoogleString record;
    file_system_.ReadFile(kPurgeFile, &record, &message_handler_);
    return record;
  }
};

TEST_P(PurgeContextFlushFileTest, ATouchFlushesAndNoLaterPurgeUndoesIt) {
  const int64 before = timer_.NowMs() - 1;
  purge_context1_->AddPurgeUrl("a", before - 1000, ExpectSuccess());
  Poll();
  EXPECT_FALSE(Valid("a", before - 1000));
  EXPECT_TRUE(Valid("b", before));
  const GoogleString record = PurgeRecord();

  Touch(timer_.NowMs());
  const int64 flushed = timer_.NowMs();
  Poll();
  EXPECT_FALSE(Valid("b", before));
  EXPECT_TRUE(Valid("b", flushed + 1000));
  EXPECT_EQ(record, PurgeRecord()) << "the flush went into the purge record";

  // Longer after the flush than the clock skew a purge set accepts.
  scheduler_.AdvanceTimeMs(2 * PurgeSet::kClockSkewAllowanceMs);
  purge_context2_->AddPurgeUrl("c", timer_.NowMs(), ExpectSuccess());
  const int64 purged = timer_.NowMs();
  Poll();
  EXPECT_FALSE(Valid("c", purged));
  EXPECT_FALSE(Valid("b", before));
  EXPECT_TRUE(Valid("b", flushed + 1000));
  EXPECT_THAT(PurgeRecord(), ::testing::Not(::testing::HasSubstr(
                                 Integer64ToString(flushed / 1000 * 1000))));
}

TEST_P(PurgeContextFlushFileTest, PurgesAloneNeverFlush) {
  const int64 stored = timer_.NowMs();
  Poll();
  for (const char* url : {"a", "c", "d"}) {
    purge_context1_->AddPurgeUrl(url, timer_.NowMs(), ExpectSuccess());
    Poll();
  }
  EXPECT_FALSE(Valid("a", stored));
  EXPECT_TRUE(Valid("b", stored));
}

TEST_P(PurgeContextFlushFileTest, AnOldFileFlushesOnceAtTheStart) {
  Touch(timer_.NowMs() - Timer::kDayMs);
  const int64 touched = timer_.NowMs() - Timer::kDayMs;
  Poll();
  EXPECT_FALSE(Valid("b", touched - 1000));
  EXPECT_TRUE(Valid("b", touched + 1000));
  // The same file is not a change: nobody is told to read again.
  const int64 index =
      statistics_->GetVariable(PurgeContext::kPurgeIndex)->Get();
  Poll();
  Poll();
  EXPECT_EQ(index, statistics_->GetVariable(PurgeContext::kPurgeIndex)->Get());
}

TEST_P(PurgeContextFlushFileTest, ATimeInTheFutureWaitsForTheClock) {
  const int64 stored = timer_.NowMs();
  const int64 flush_time = stored + Timer::kHourMs;
  Touch(flush_time);
  Poll();
  Poll();
  EXPECT_TRUE(Valid("b", stored));
  // One warning of each process, naming the file.
  const int warnings = 2;
  EXPECT_EQ(warnings, message_handler_.MessagesOfType(kWarning));
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler_.Dump(&writer);
  EXPECT_THAT(messages, ::testing::HasSubstr(kFlushFile));

  scheduler_.AdvanceTimeMs(Timer::kHourMs);
  Poll();
  EXPECT_FALSE(Valid("b", stored));
  // Unchanged, not the time at which each process saw it.
  EXPECT_FALSE(Valid("b", flush_time / 1000 * 1000));
  EXPECT_TRUE(Valid("b", flush_time / 1000 * 1000 + 1));
  EXPECT_EQ(warnings, message_handler_.MessagesOfType(kWarning));
}

// A process that reads the files because of somebody's purge may be the first
// to see a touch; the others are told, as they are about a purge.
TEST_P(PurgeContextFlushFileTest, WhoeverSeesTheTouchTellsTheOthers) {
  if (!HasValidStats()) {
    return;
  }
  const int64 stored = timer_.NowMs();
  Poll();
  purge_context1_->AddPurgeUrl("a", timer_.NowMs(), ExpectSuccess());
  purge_context2_->PollFileSystem();
  scheduler_.AdvanceTimeMs(2000);
  Touch(timer_.NowMs());
  // The poll interval has not passed: only a signal makes them read.
  purge_context1_->PollFileSystem();
  purge_context2_->PollFileSystem();
  EXPECT_FALSE(Valid("b", stored));
}

// Somebody else's poll, maybe of another file, says nothing about this file.
TEST_P(PurgeContextFlushFileTest, ANewProcessReadsTheFileAtItsFirstPoll) {
  const int64 stored = timer_.NowMs();
  scheduler_.AdvanceTimeMs(2000);
  Touch(timer_.NowMs());
  statistics_->GetUpDownCounter("_purge_poll_timestamp_ms")
      ->Set(timer_.NowMs());
  purge_context1_->PollFileSystem();
  EXPECT_FALSE(purge_set1_->IsValid("b", stored));
}

// Cache paths share the statistics.  Requests for the site of one of them must
// not put off the polls for another.
TEST_P(PurgeContextFlushFileTest, ABusyCachePathDoesNotDelayAnother) {
  const char kOtherPurgeFile[] = "/other/cache.purge";
  const char kOtherFlushFile[] = "/other/cache.flush";
  UseOtherFiles(kOtherPurgeFile, kOtherFlushFile);

  const int64 limit_ms = PurgeContext::kCheckCacheIntervalMs;
  // Polls both, the busy one first, until the other sees what was changed.
  const auto delay_ms = [&](const GoogleString& url, int64 stored) {
    const int64 kStepMs = 100;
    int64 waited_ms = 0;
    while (purge_set2_->IsValid(url, stored) && waited_ms < Timer::kMinuteMs) {
      scheduler_.AdvanceTimeMs(kStepMs);
      waited_ms += kStepMs;
      purge_context1_->PollFileSystem();
      purge_context2_->PollFileSystem();
    }
    return waited_ms;
  };
  purge_context1_->PollFileSystem();
  purge_context2_->PollFileSystem();

  scheduler_.AdvanceTimeMs(2000);
  int64 stored = timer_.NowMs() - 2000;
  ASSERT_TRUE(file_system_.WriteFile(kOtherFlushFile, "", &message_handler_));
  EXPECT_GE(limit_ms, delay_ms("b", stored));

  // The same for an edit of the purge file.
  scheduler_.AdvanceTimeMs(2000);
  stored = timer_.NowMs();
  ASSERT_TRUE(file_system_.WriteFile(
      kOtherPurgeFile, StrCat("-1\n", Integer64ToString(stored), " c\n"),
      &message_handler_));
  EXPECT_GE(limit_ms, delay_ms("c", stored));
}

// Tidying up after a flush does not bring back what it flushed.
TEST_P(PurgeContextFlushFileTest, RemovingTheFileDoesNotUndoTheFlush) {
  const int64 stored = timer_.NowMs();
  scheduler_.AdvanceTimeMs(2000);
  Touch(timer_.NowMs());
  Poll();
  EXPECT_FALSE(Valid("b", stored));
  ASSERT_TRUE(file_system_.RemoveFile(kFlushFile, &message_handler_));
  Poll();
  purge_context1_->AddPurgeUrl("a", timer_.NowMs(), ExpectSuccess());
  Poll();
  EXPECT_FALSE(Valid("b", stored));
}

// The flush covers the records in a full purge file, so they make room.
TEST_P(PurgeContextFlushFileTest, ATouchMakesRoomInAFullRecord) {
  const GoogleString url1 = StrCat("http://a.example/", GoogleString(20, '1'));
  const GoogleString url2 = StrCat("http://a.example/", GoogleString(20, '2'));
  const GoogleString url3 = StrCat("http://a.example/", GoogleString(20, '3'));
  for (const GoogleString& url : {url1, url2}) {
    purge_context1_->AddPurgeUrlWithoutEviction(url, timer_.NowMs(),
                                                ExpectSuccess());
  }
  Poll();
  purge_context1_->AddPurgeUrlWithoutEviction(url3, timer_.NowMs(),
                                              ExpectPurgeSetFull());
  EXPECT_EQ(1, num_refused_);

  scheduler_.AdvanceTimeMs(2000);
  Touch(timer_.NowMs());
  Poll();
  const int64 stored = timer_.NowMs();
  scheduler_.AdvanceTimeMs(1000);
  purge_context1_->AddPurgeUrlWithoutEviction(url3, timer_.NowMs(),
                                              ExpectSuccess());
  Poll();
  EXPECT_FALSE(Valid(url3, stored));
  EXPECT_TRUE(Valid(url1, stored));
  EXPECT_TRUE(Valid("b", stored));
}

INSTANTIATE_TEST_SUITE_P(PurgeContextFlushFileTestInstance,
                         PurgeContextFlushFileTest, ::testing::Bool());

// NOTE: LockContentionFailure, LockContentionSuccess, FileWriteConflict, and
// FileWriteConflictWithInterveningUpdate tests were removed when
// FileSystemLockManager was replaced by ThreadSafeLockManager. These tests
// tested file-based lock stealing behavior that doesn't apply to in-memory
// locking.

TEST_P(PurgeContextTest, InvalidTimestampInPurgeRecord) {
  ASSERT_TRUE(
      file_system_.WriteFile(kPurgeFile,
                             "-1\n"               // Valid initial timestamp
                             "x\n"                // not enough tokens
                             "2000000000000 y\n"  // timestamp(ms) in far future
                             "-2 z\n"             // timestamp(ms) in far past
                             "500 a\n",  // valid record should be parsed.
                             &message_handler_));
  EXPECT_FALSE(PollAndTest1("a", 500));
  EXPECT_EQ(ExpectStat(3), file_parse_failures());
  scheduler_.AdvanceTimeMs(10 * Timer::kSecondMs);  // force poll
  EXPECT_TRUE(PollAndTest1("a", 501));
  EXPECT_EQ(ExpectStat(6), file_parse_failures());
}

// We test with use_null_statistics == GetParam() as both true and false.
INSTANTIATE_TEST_SUITE_P(PurgeContextTestInstance, PurgeContextTest,
                         ::testing::Bool());

}  // namespace net_instaweb

// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/util/integrity_pin_table.h"

#ifndef _WIN32
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"

namespace net_instaweb {

using Answer = IntegrityPinTable::Answer;
using LogClaim = IntegrityPinTable::LogClaim;
using PinResult = IntegrityPinTable::PinResult;

class IntegrityPinTableTest : public testing::Test {
 protected:
  static constexpr int64 kDay = Timer::kDayMs;
  static constexpr int64 kNow = 20800 * kDay + 5000;

  IntegrityPinTableTest() : handler_(new NullMutex) {}

  void SetUp() override {
    directory_ = StrCat(
        GTestTempDir(), "/pins-",
        testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(directory_);
    std::filesystem::create_directories(directory_);
    path_ = StrCat(directory_, "/", IntegrityPinTable::kFileName);
  }
  void TearDown() override { std::filesystem::remove_all(directory_); }

  std::unique_ptr<IntegrityPinTable> Open(int64 now_ms = kNow) {
    return IntegrityPinTable::Open(directory_, now_ms, &handler_);
  }

  int FilesInDirectory() {
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(directory_)) {
      (void)entry;
      ++count;
    }
    return count;
  }

  // `count` names that share the bucket of the first one.
  static std::vector<GoogleString> NamesInOneBucket(
      const IntegrityPinTable& table, StringPiece owner, int count) {
    std::vector<GoogleString> names;
    uint64 bucket = 0;
    for (int i = 0; static_cast<int>(names.size()) < count; ++i) {
      const GoogleString name = StrCat("/", IntegerToString(i));
      const uint64 its_bucket =
          table.Hash(owner, name) % IntegrityPinTable::kBuckets;
      if (names.empty()) {
        bucket = its_bucket;
      }
      if (its_bucket == bucket) {
        names.push_back(name);
      }
    }
    return names;
  }

  // Pins `count` names of `owner` that start with `prefix`, for pages of
  // `server`, and returns the last result. A name in a full bucket uses no
  // place of the budget, and the seed decides which names those are, so they
  // do not count here.
  static PinResult PinNames(IntegrityPinTable* table, StringPiece owner,
                            StringPiece server, int count, int64 now_ms,
                            StringPiece prefix) {
    PinResult result = PinResult::kNoRoom;
    for (int i = 0; count > 0; ++i) {
      result = table->Pin(owner, StrCat(prefix, IntegerToString(i)), server,
                          now_ms);
      count -= result == PinResult::kNoRoom ? 0 : 1;
    }
    return result;
  }

  // Uses `count` places of the budget of `server`, exactly when the names are
  // new today. True when none was refused.
  static bool Use(IntegrityPinTable* table, StringPiece server, int count,
                  int64 now_ms, StringPiece prefix = "/") {
    // A refusal lasts for the day, unless the name is known.
    const PinResult last =
        PinNames(table, server, server, count, now_ms, prefix);
    return last != PinResult::kOverBudget &&
           last != PinResult::kOverSharedBudget;
  }

#ifndef _WIN32
  // Runs `body` in `count` processes at once. True when it is true in all.
  static bool InProcesses(int count, const std::function<bool(int)>& body) {
    int start[2];
    CHECK_EQ(0, pipe(start));
    std::vector<pid_t> children;
    for (int i = 0; i < count; ++i) {
      const pid_t child = fork();
      CHECK_GE(child, 0);
      if (child == 0) {
        close(start[1]);
        char byte;
        (void)!read(start[0], &byte, 1);  // Returns when the parent closes.
        _exit(body(i) ? 0 : 1);
      }
      children.push_back(child);
    }
    close(start[0]);
    close(start[1]);
    bool ok = true;
    for (pid_t child : children) {
      int status = 0;
      ok = waitpid(child, &status, 0) == child && WIFEXITED(status) &&
           WEXITSTATUS(status) == 0 && ok;
    }
    return ok;
  }
#endif

  MockMessageHandler handler_;
  GoogleString directory_;
  GoogleString path_;
};

TEST_F(IntegrityPinTableTest, PinsAreFoundUnderTheirOwnerOnly) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_EQ(kNow, table->created_ms());
  EXPECT_EQ(Answer::kNotPinned, table->Lookup("a", "/x.js", kNow));
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", "/x.js", "a", kNow));
  EXPECT_EQ(PinResult::kKnown, table->Pin("a", "/x.js", "a", kNow));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/x.js", kNow));
  EXPECT_EQ(Answer::kNotPinned, table->Lookup("b", "/x.js", kNow));
  EXPECT_EQ(Answer::kNotPinned, table->Lookup("a", "/y.js", kNow));
  EXPECT_EQ(Answer::kNotPinned, table->Lookup("a/", "x.js", kNow));
  // A pin has no end.
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/x.js", kNow + 999 * kDay));
  EXPECT_EQ(1, table->GetUsage(kNow).pins);
}

TEST_F(IntegrityPinTableTest, AFullBucketAnswersPinnedUntilItHasRoom) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 10);
  for (int i = 0; i < 8; ++i) {
    EXPECT_EQ(Answer::kNotPinned, table->Lookup("a", names[8], kNow));
    EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[i], "a", kNow));
  }
  EXPECT_EQ(PinResult::kNoRoom, table->Pin("a", names[8], "a", kNow));
  EXPECT_EQ(Answer::kFullBucket, table->Lookup("a", names[8], kNow));
  EXPECT_EQ(Answer::kFullBucket, table->Lookup("a", names[9], kNow));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", names[0], kNow));
  EXPECT_EQ(1, table->GetUsage(kNow).full_buckets);
  EXPECT_EQ(PinResult::kNoRoom, table->Pin("a", names[8], "a", kNow + kDay));
  EXPECT_EQ(Answer::kFullBucket, table->Lookup("a", names[8], kNow + kDay));

  // The day after, all but the names that were seen again can go. Until the
  // end of that day the name without room counts as pinned, like any other.
  int64 later = kNow + 2 * kDay;
  EXPECT_EQ(PinResult::kKnown, table->Pin("a", names[0], "a", later));
  EXPECT_EQ(Answer::kFullBucket, table->Lookup("a", names[8], later));
  EXPECT_EQ(1, table->GetUsage(later).full_buckets);
  later += kDay;
  EXPECT_EQ(Answer::kNotPinned, table->Lookup("a", names[8], later));
  EXPECT_EQ(0, table->GetUsage(later).full_buckets);
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[8], "a", later));
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[9], "a", later));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", names[0], later));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", names[8], later));
  EXPECT_EQ(8, table->GetUsage(later).pins);
}

// A name that finds no room must count as pinned for as long as one that does:
// to the end of the next day, whatever the age of the others.
TEST_F(IntegrityPinTableTest, ANameWithoutRoomIsKeptOverMidnight) {
  auto table = Open();
  const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 10);
  const int64 midnight = kNow - 5000 + kDay;
  for (int i = 0; i < 8; ++i) {
    table->Pin("a", names[i], "a", midnight - (i == 7 ? 1 : kDay + 1));
  }
  EXPECT_EQ(PinResult::kNoRoom,
            table->Pin("a", names[8], "a", midnight - 1));
  EXPECT_EQ(Answer::kFullBucket,
            table->Lookup("a", names[8], midnight - 1));
  EXPECT_EQ(Answer::kFullBucket, table->Lookup("a", names[8], midnight));
  EXPECT_EQ(1, table->GetUsage(midnight).full_buckets);
  // Neither a restart nor a name that takes an old place ends it.
  table = Open(midnight);
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[9], "a", midnight));
  EXPECT_EQ(Answer::kFullBucket,
            table->Lookup("a", names[8], midnight + kDay - 1));
  // Seen no more, it ends with the day.
  EXPECT_EQ(Answer::kNotPinned,
            table->Lookup("a", names[8], midnight + kDay));
  EXPECT_EQ(0, table->GetUsage(midnight + kDay).full_buckets);
}

// Each day new names come first, so that one finds no room. It never gets
// another answer than that, and has a place as soon as the others stay away.
TEST_F(IntegrityPinTableTest, ABucketThatStaysFull) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 9);
  for (int hour = 0; hour < 10 * 24; ++hour) {
    const int64 now = kNow + hour * Timer::kHourMs;
    if (hour % 24 == 0) {
      for (int i = 0; i < 8; ++i) {
        ASSERT_NE(PinResult::kNoRoom, table->Pin("a", names[i], "a", now));
      }
      ASSERT_EQ(PinResult::kNoRoom, table->Pin("a", names[8], "a", now));
    }
    ASSERT_EQ(Answer::kFullBucket, table->Lookup("a", names[8], now)) << hour;
  }
  const int64 later = kNow + 11 * kDay;
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[8], "a", later));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", names[8], later));
}

TEST_F(IntegrityPinTableTest, TheOldestEntryGoesFirst) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 9);
  for (int i = 0; i < 8; ++i) {
    // The fourth is the oldest.
    table->Pin("a", names[i], "a", kNow + (i == 3 ? 0 : 1 + i) * kDay);
  }
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[8], "a", kNow + 20 * kDay));
  for (int i = 0; i < 9; ++i) {
    EXPECT_EQ(i != 3, table->Lookup("a", names[i], kNow + 20 * kDay) ==
                          Answer::kPinned)
        << i;
  }
}

TEST_F(IntegrityPinTableTest, EntriesOfAClockThatWasAheadGoFirst) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 9);
  for (int i = 0; i < 8; ++i) {
    table->Pin("a", names[i], "a", kNow + (i == 5 ? 1000 : -100) * kDay);
  }
  EXPECT_EQ(0, table->GetUsage(kNow).full_buckets);
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", names[8], "a", kNow));
  EXPECT_NE(Answer::kPinned, table->Lookup("a", names[5], kNow));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", names[4], kNow));
}

TEST_F(IntegrityPinTableTest, EverythingIsPinnedForThirtyDays) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_FALSE(table->IsEverythingPinned("a", kNow));
  table->PinEverything("a", kNow);
  EXPECT_TRUE(table->IsEverythingPinned("a", kNow));
  EXPECT_FALSE(table->IsEverythingPinned("b", kNow));
  EXPECT_EQ(1, table->GetUsage(kNow).wildcards);
  EXPECT_TRUE(table->IsEverythingPinned("a", kNow + 30 * kDay));
  EXPECT_FALSE(table->IsEverythingPinned("a", kNow + 31 * kDay));
  EXPECT_EQ(0, table->GetUsage(kNow + 31 * kDay).wildcards);
  // Counted from the last call.
  table->PinEverything("a", kNow + 20 * kDay);
  EXPECT_TRUE(table->IsEverythingPinned("a", kNow + 50 * kDay));
  EXPECT_EQ(1, table->GetUsage(kNow + 50 * kDay).wildcards);

  // An owner for which there is no place left is not forgotten: everything
  // of every owner is pinned then.
  for (int i = 1; i < IntegrityPinTable::kMaxWildcards; ++i) {
    table->PinEverything(IntegerToString(i), kNow + 20 * kDay);
  }
  EXPECT_FALSE(table->IsEverythingPinned("b", kNow + 20 * kDay));
  table->PinEverything("one more", kNow + 20 * kDay);
  EXPECT_TRUE(table->IsEverythingPinned("one more", kNow + 20 * kDay));
  // The place of an owner whose time is over is used again.
  const int64 later = kNow + 60 * kDay;
  EXPECT_FALSE(table->IsEverythingPinned("one more", later));
  table->PinEverything("one more", later);
  EXPECT_TRUE(table->IsEverythingPinned("one more", later));
  EXPECT_FALSE(table->IsEverythingPinned("b", later));
}

TEST_F(IntegrityPinTableTest, LogsAreClaimedOnceADay) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_TRUE(table->ClaimFullBucketLog(kNow));
  EXPECT_FALSE(table->ClaimFullBucketLog(kNow + 1));
  EXPECT_TRUE(table->ClaimFullBucketLog(kNow + kDay));
  EXPECT_FALSE(table->ClaimFullBucketLog(kNow + kDay));
  table->PinEverything("a", kNow);
  table->PinEverything("b", kNow);
  EXPECT_EQ(LogClaim::kServer, table->ClaimWildcardLog("a", kNow));
  EXPECT_EQ(LogClaim::kNone, table->ClaimWildcardLog("a", kNow));
  EXPECT_EQ(LogClaim::kServer, table->ClaimWildcardLog("b", kNow));
  EXPECT_EQ(LogClaim::kServer, table->ClaimWildcardLog("a", kNow + kDay));
}

constexpr int kLimit = IntegrityPinTable::kMaxPlacesPerDay;

TEST_F(IntegrityPinTableTest, AServerPastItsBudgetLeavesTheOthersAlone) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_TRUE(Use(table.get(), "a", kLimit, kNow));
  // A name of today is free.
  EXPECT_TRUE(Use(table.get(), "a", kLimit, kNow));
  EXPECT_FALSE(table->IsOverBudget("a", false, kNow));
  EXPECT_EQ(kLimit, table->GetUsage(kNow).pins);

  for (int i = 0; i < 100000; ++i) {
    ASSERT_NE(PinResult::kAdded,
              table->Pin("a", StrCat("/more", IntegerToString(i)), "a", kNow));
  }
  EXPECT_EQ(kLimit, table->GetUsage(kNow).pins);
  EXPECT_TRUE(table->IsOverBudget("a", false, kNow));
  EXPECT_FALSE(table->IsOverBudget("a", true /* images */, kNow));
  EXPECT_FALSE(table->IsOverBudget("b", false, kNow));
  EXPECT_FALSE(table->WasForeignNameRefused(kNow));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/1", kNow));
  // The others keep their own budget.
  EXPECT_TRUE(Use(table.get(), "b", kLimit, kNow));
  EXPECT_FALSE(table->IsOverBudget("b", false, kNow));
  EXPECT_EQ(2 * kLimit, table->GetUsage(kNow).pins);
  EXPECT_GE(5, table->GetUsage(kNow).full_buckets);
  EXPECT_EQ(2, table->GetUsage(kNow).budgets);
  EXPECT_EQ(1, table->GetUsage(kNow).over_budget);
}

// Else a server could keep the names of all days.
TEST_F(IntegrityPinTableTest, ANameOfAnEarlierDayIsPaidForAgain) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  for (int day = 0; day < 20; ++day) {
    const int64 now = kNow + day * kDay;
    for (int older = 0; older <= day; ++older) {
      Use(table.get(), "a", kLimit / 2, now,
          StrCat("/", IntegerToString(older), "/"));
    }
    EXPECT_EQ(day > 1, table->IsOverBudget("a", false, now)) << day;
    EXPECT_GE(5, table->GetUsage(now).full_buckets) << day;
  }
}

TEST_F(IntegrityPinTableTest, OverBudgetLastsAsLongAsAPin) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  // The last moment of a day counts for that day.
  const int64 late = kNow - 5000 + kDay - 1;
  EXPECT_TRUE(Use(table.get(), "a", kLimit, kNow));
  EXPECT_FALSE(Use(table.get(), "a", 1, late, "/more"));
  EXPECT_TRUE(table->IsOverBudget("a", false, late + 1));
  EXPECT_TRUE(table->IsOverBudget("a", false, late + kDay));
  EXPECT_FALSE(table->IsOverBudget("a", false, late + kDay + 1));
  // The budget is there again the day after.
  EXPECT_TRUE(Use(table.get(), "a", kLimit, late + 1, "/more"));
  // A process that is not past midnight yet does not shorten it.
  EXPECT_FALSE(Use(table.get(), "a", 1, late + 1, "/other"));
  EXPECT_FALSE(Use(table.get(), "a", 1, late, "/other"));
  EXPECT_TRUE(table->IsOverBudget("a", false, late + 2 * kDay));
  EXPECT_FALSE(table->IsOverBudget("a", false, late + 2 * kDay + 1));
}

TEST_F(IntegrityPinTableTest, OverBudgetEveryDayNeverEnds) {
  auto table = Open();
  EXPECT_FALSE(Use(table.get(), "a", kLimit + 1, kNow, "/0/"));
  for (int hour = 1; hour < 5 * 24; ++hour) {
    const int64 now = kNow + hour * Timer::kHourMs;
    ASSERT_TRUE(table->IsOverBudget("a", false, now)) << hour;
    if (hour % 24 == 20) {
      EXPECT_FALSE(Use(table.get(), "a", kLimit + 1, now,
                       StrCat("/", IntegerToString(hour), "/")));
      table = Open(now);  // A restart.
    }
  }
}

TEST_F(IntegrityPinTableTest, OverBudgetIsKeptInTheFile) {
  auto table = Open();
  auto other = Open();
  EXPECT_FALSE(Use(table.get(), "a", kLimit + 1, kNow));
  EXPECT_TRUE(other->IsOverBudget("a", false, kNow));
  EXPECT_EQ(PinResult::kOverBudget,
            PinNames(other.get(), "a", "a", 1, kNow, "/more"));
  EXPECT_FALSE(other->WasForeignNameRefused(kNow));
  EXPECT_EQ(PinResult::kOverBudget,
            PinNames(other.get(), "host x", "a", 1, kNow, "/m"));
  EXPECT_TRUE(table->WasForeignNameRefused(kNow));
  table->NoteRefusedImage("a", kNow);
  table.reset();
  other.reset();
  table = Open(kNow + kDay);
  EXPECT_TRUE(table->IsOverBudget("a", false, kNow + kDay));
  EXPECT_TRUE(table->IsOverBudget("a", true /* images */, kNow + kDay));
  EXPECT_TRUE(table->WasForeignNameRefused(kNow + kDay));
  EXPECT_FALSE(table->IsOverBudget("a", true /* images */, kNow + 2 * kDay));
  EXPECT_FALSE(table->WasForeignNameRefused(kNow + 2 * kDay));
}

TEST_F(IntegrityPinTableTest, ANameOfAnotherHostIsPaidForByThePagesServer) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_EQ(PinResult::kAdded,
            PinNames(table.get(), "host x", "a", kLimit, kNow, "/"));
  EXPECT_FALSE(table->WasForeignNameRefused(kNow));
  EXPECT_EQ(PinResult::kOverBudget,
            PinNames(table.get(), "host x", "a", 1, kNow, "/m"));
  EXPECT_TRUE(table->WasForeignNameRefused(kNow));
  EXPECT_TRUE(table->IsOverBudget("a", false, kNow));
  EXPECT_FALSE(table->IsOverBudget("host x", false, kNow));
  EXPECT_EQ(PinResult::kAdded,
            PinNames(table.get(), "host x", "b", 1, kNow, "/m"));
}

TEST_F(IntegrityPinTableTest, ServersWithoutABudgetOfTheirOwnShareOne) {
  constexpr int kServers = IntegrityPinTable::kMaxServers;
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  for (int i = 0; i < kServers; ++i) {
    ASSERT_TRUE(Use(table.get(), IntegerToString(i), 1, kNow));
  }
  EXPECT_EQ(kServers, table->GetUsage(kNow).budgets);
  EXPECT_TRUE(Use(table.get(), "x", kLimit - 1, kNow));
  EXPECT_TRUE(Use(table.get(), "y", 1, kNow));
  EXPECT_EQ(PinResult::kOverSharedBudget,
            PinNames(table.get(), "y", "y", 1, kNow, "/m"));
  EXPECT_TRUE(table->IsOverBudget("y", false, kNow));
  EXPECT_FALSE(table->IsOverBudget("x", false, kNow));
  EXPECT_FALSE(table->IsOverBudget("1", false, kNow));
  EXPECT_TRUE(Use(table.get(), "1", kLimit, kNow));
  // The places are free again on the next day.
  EXPECT_EQ(0, table->GetUsage(kNow + kDay).budgets);
  EXPECT_TRUE(Use(table.get(), "y", kLimit, kNow + kDay));
  EXPECT_EQ(1, table->GetUsage(kNow + kDay).budgets);
}

TEST_F(IntegrityPinTableTest, OverBudgetLogsAreClaimedOnceADay) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  EXPECT_EQ(LogClaim::kNone, table->ClaimOverBudgetLog("a", kNow));
  EXPECT_FALSE(Use(table.get(), "a", kLimit + 1, kNow));
  EXPECT_EQ(LogClaim::kServer, table->ClaimOverBudgetLog("a", kNow));
  EXPECT_EQ(LogClaim::kNone, table->ClaimOverBudgetLog("a", kNow));
  EXPECT_EQ(LogClaim::kNone, table->ClaimOverBudgetLog("b", kNow));
  EXPECT_EQ(LogClaim::kServer, table->ClaimOverBudgetLog("a", kNow + kDay));
  EXPECT_TRUE(table->ClaimForeignNameLog(kNow));
  EXPECT_FALSE(table->ClaimForeignNameLog(kNow));
  EXPECT_TRUE(table->ClaimForeignNameLog(kNow + kDay));

  for (int i = 0; i < IntegrityPinTable::kMaxWildcards; ++i) {
    table->PinEverything(IntegerToString(i), kNow);
  }
  EXPECT_EQ(LogClaim::kNone, table->ClaimWildcardLog("one more", kNow));
  table->PinEverything("one more", kNow);
  EXPECT_EQ(LogClaim::kAllServers, table->ClaimWildcardLog("one more", kNow));
  EXPECT_EQ(LogClaim::kNone, table->ClaimWildcardLog("b", kNow));
}

TEST_F(IntegrityPinTableTest, AFileOfTheFirstVersionIsLeftAlone) {
  const GoogleString old_path = StrCat(directory_, "/integrity-pins.v1");
  const GoogleString contents =
      StrCat(GoogleString("integrity-pins1", 16), GoogleString(528368, 'x'));
  std::ofstream(old_path, std::ios::binary) << contents;
  auto table = Open();
  EXPECT_TRUE(table->is_persistent());
  EXPECT_EQ(kNow, table->created_ms());
  EXPECT_EQ(0, table->GetUsage(kNow).pins);
  table->Pin("a", "/x.js", "a", kNow);
  EXPECT_EQ(0, handler_.SeriousMessages());
  std::ifstream old_file(old_path, std::ios::binary);
  EXPECT_TRUE(contents ==
              GoogleString(std::istreambuf_iterator<char>(old_file), {}));

  // Also under the name of this version.
  table.reset();
  std::filesystem::copy_file(old_path, path_,
                             std::filesystem::copy_options::overwrite_existing);
  table = Open(kNow + 1);
  EXPECT_TRUE(table->is_persistent());
  EXPECT_EQ(kNow + 1, table->created_ms());
  EXPECT_EQ(0, table->GetUsage(kNow).pins);
}

TEST_F(IntegrityPinTableTest, TheFileKeepsPinsAndItsAge) {
  {
    auto table = Open();
    EXPECT_TRUE(table->is_persistent());
    EXPECT_EQ(PinResult::kAdded, table->Pin("a", "/x.js", "a", kNow));
    // A second server on the same directory, while the first one runs.
    auto other = Open(kNow + 1);
    EXPECT_EQ(Answer::kPinned, other->Lookup("a", "/x.js", kNow));
    EXPECT_EQ(PinResult::kAdded, other->Pin("a", "/y.js", "a", kNow));
    EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/y.js", kNow));
  }
  auto table = Open(kNow + 5 * kDay);
  EXPECT_EQ(kNow, table->created_ms());
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/x.js", kNow + 5 * kDay));
  EXPECT_EQ(1, FilesInDirectory());
  EXPECT_EQ(0, handler_.SeriousMessages());
}

TEST_F(IntegrityPinTableTest, ADamagedFileIsReplacedAndNotWrittenTo) {
  auto first = Open();
  first->Pin("a", "/x.js", "a", kNow);
#ifndef _WIN32
  {
    // Another server has the file mapped while its header is damaged.
    std::fstream file(path_, std::ios::in | std::ios::out | std::ios::binary);
    file.write("something else", 14);
  }
  auto second = Open(kNow + 1);
  EXPECT_TRUE(second->is_persistent());
  EXPECT_EQ(kNow + 1, second->created_ms());
  EXPECT_EQ(Answer::kNotPinned, second->Lookup("a", "/x.js", kNow));
  EXPECT_EQ(Answer::kPinned, first->Lookup("a", "/x.js", kNow));
  EXPECT_EQ(1, handler_.SeriousMessages());
  second.reset();
#endif
  first.reset();

  std::filesystem::resize_file(path_, 100);
  auto third = Open(kNow + 2);
  EXPECT_TRUE(third->is_persistent());
  EXPECT_EQ(kNow + 2, third->created_ms());
  EXPECT_EQ(2, FilesInDirectory());  // It and the damaged one.
}

TEST_F(IntegrityPinTableTest, NoDirectoryMeansMemoryOnly) {
  std::filesystem::remove_all(directory_);
  auto table = Open();
  EXPECT_FALSE(table->is_persistent());
  EXPECT_EQ(1, handler_.SeriousMessages());
  EXPECT_EQ(PinResult::kAdded, table->Pin("a", "/x.js", "a", kNow));
  EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/x.js", kNow));
}

#ifndef _WIN32

TEST_F(IntegrityPinTableTest, ALinkIsNotFollowed) {
  const GoogleString target = StrCat(directory_, "/target");
  std::ofstream(target) << "precious";
  std::filesystem::create_symlink(target, path_);
  auto table = Open();
  EXPECT_FALSE(table->is_persistent());
  EXPECT_EQ(8, std::filesystem::file_size(target));
  EXPECT_TRUE(std::filesystem::is_symlink(path_));
}

TEST_F(IntegrityPinTableTest, AFifoDoesNotBlockTheStart) {
  ASSERT_EQ(0, mkfifo(path_.c_str(), 0600));
  EXPECT_FALSE(Open()->is_persistent());
}

TEST_F(IntegrityPinTableTest, AFullDiskIsNoticedAtTheStart) {
  EXPECT_TRUE(InProcesses(1, [this](int) {
    signal(SIGXFSZ, SIG_IGN);
    const struct rlimit limit = {100000, 100000};
    setrlimit(RLIMIT_FSIZE, &limit);
    auto table = Open();
    return !table->is_persistent() &&
           table->Pin("a", "/x.js", "a", kNow) == PinResult::kAdded;
  }));
  EXPECT_EQ(0, FilesInDirectory());
}

TEST_F(IntegrityPinTableTest, ProcessesThatStartAtOnceShareOneFile) {
  for (int round = 0; round < 20; ++round) {
    const bool damaged = round % 2 == 1;
    std::filesystem::remove(path_);
    std::filesystem::remove(StrCat(path_, ".bad"));
    if (damaged) {
      std::ofstream(path_) << "damaged";
    }
    ASSERT_TRUE(InProcesses(16, [this](int i) {
      auto table = Open();
      return table->is_persistent() &&
             table->Pin("a", IntegerToString(i), "a", kNow) == PinResult::kAdded;
    }));
    auto table = Open();
    for (int i = 0; i < 16; ++i) {
      ASSERT_EQ(Answer::kPinned, table->Lookup("a", IntegerToString(i), kNow))
          << "round " << round << " process " << i;
    }
    EXPECT_EQ(damaged ? 2 : 1, FilesInDirectory());
  }
}

TEST_F(IntegrityPinTableTest, ForkedProcessesSeeEachOthersPins) {
  for (bool persistent : {true, false}) {
    auto table =
        persistent ? Open() : IntegrityPinTable::CreateAnonymous(kNow);
    ASSERT_EQ(persistent, table->is_persistent());
    ASSERT_TRUE(InProcesses(1, [&](int) {
      return table->Pin("a", "/x.js", "a", kNow) == PinResult::kAdded;
    }));
    EXPECT_TRUE(InProcesses(1, [&](int) {
      return table->Lookup("a", "/x.js", kNow) == Answer::kPinned;
    }));
    EXPECT_EQ(Answer::kPinned, table->Lookup("a", "/x.js", kNow));
  }
}

// Processes that write to one bucket at the same moment lose no pin, neither
// in free places nor in those of old entries, and store no name twice.
TEST_F(IntegrityPinTableTest, NoPinIsLostWhenProcessesWriteAtOnce) {
  for (int round = 0; round < 100; ++round) {
    auto table = IntegrityPinTable::CreateAnonymous(kNow);
    const std::vector<GoogleString> names = NamesInOneBucket(*table, "a", 16);
    if (round % 2 == 1) {
      for (int i = 8; i < 16; ++i) {
        table->Pin("a", names[i], "a", kNow - (3 + i) * kDay);
      }
    }
    // Each name comes from two processes.
    ASSERT_TRUE(InProcesses(8, [&](int i) {
      return table->Pin("a", names[i % 4], "a", kNow) != PinResult::kNoRoom &&
             table->Pin("a", names[4 + i % 4], "a", kNow) != PinResult::kNoRoom;
    }));
    for (int i = 0; i < 8; ++i) {
      ASSERT_EQ(Answer::kPinned, table->Lookup("a", names[i], kNow))
          << "round " << round << " name " << i;
    }
    ASSERT_EQ(8, table->GetUsage(kNow).pins);
  }
}

// Exactly the budget is given out, also around midnight, and whoever is
// refused leaves the mark before the call returns.
TEST_F(IntegrityPinTableTest, ProcessesShareABudgetToTheLastPlace) {
  auto table = IntegrityPinTable::CreateAnonymous(kNow);
  const int64 midnight = kNow - 5000 + kDay;
  for (int64 now : {kNow, midnight, midnight + kDay}) {
    ASSERT_TRUE(InProcesses(8, [&](int process) {
      for (int i = 0; i < kLimit / 8; ++i) {
        const PinResult result = table->Pin(
            "a",
            StrCat("/", IntegerToString(process), "/", IntegerToString(i)),
            "a", now);
        if (result == PinResult::kOverBudget ||
            result == PinResult::kOverSharedBudget) {
          return false;
        }
      }
      return true;
    }));
    // A full bucket is not charged.
    int left = 0;
    while (table->Pin("a", StrCat("/left", IntegerToString(left)), "a", now) !=
           PinResult::kOverBudget) {
      ++left;
    }
    EXPECT_GE(5, left);
  }
  ASSERT_TRUE(InProcesses(8, [&](int process) {
    const GoogleString server = StrCat("server", IntegerToString(process % 4));
    int i = 0;
    while (table->Pin(server,
                      StrCat("/", IntegerToString(process), "/",
                             IntegerToString(i)),
                      server, kNow + 9 * kDay) != PinResult::kOverBudget) {
      ++i;
    }
    return table->IsOverBudget(server, false, kNow + 9 * kDay);
  }));
  EXPECT_EQ(4, table->GetUsage(kNow + 9 * kDay).over_budget);
}

#endif  // !_WIN32

}  // namespace net_instaweb

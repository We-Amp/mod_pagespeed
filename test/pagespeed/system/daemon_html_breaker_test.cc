// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The HTML cache circuit breaker: the record and its file (fail closed on
// every outcome but a missing file), trips (max-merged within a generation,
// applied in memory at once, a failed write retried), adoption at the tick,
// compare-and-clear re-arm, logging once per transition across processes,
// and the engine: each invariant counter trips its site to the right mode,
// the trip survives a new engine, a second engine sees it within one
// breaker tick whatever the purge-poll setting, and a content re-arm purges.

#include "pagespeed/system/daemon_html_breaker.h"

#ifndef _WIN32
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/fake_daemon_volume.h"
#include "test/pagespeed/system/injected_verdict_daemon_abi.h"

namespace net_instaweb {
namespace {

const int64 kNowMs = 1790000000000LL;
const char kSite[] =
    "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac5831";

using State = DaemonHtmlBreakerState;
using Inv = DaemonHtmlInvariant;

// A fresh volume path in the test's temporary directory: its trip record
// does not exist yet.
GoogleString FreshVolumePath() {
  static std::atomic<int> seq{0};
  return StrCat(GTestTempDir(), "/breaker-volume-",
                IntegerToString(seq.fetch_add(1)));
}

GoogleString TripPathFor(const GoogleString& volume) {
  return DaemonHtmlTripPath(volume, kSite);
}

void WriteFile(const GoogleString& path, const GoogleString& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
}

GoogleString ReadFile(const GoogleString& path) {
  std::ifstream in(path, std::ios::binary);
  return GoogleString((std::istreambuf_iterator<char>(in)),
                      std::istreambuf_iterator<char>());
}

bool FileExists(const GoogleString& path) {
  std::ifstream in(path, std::ios::binary);
  return in.good();
}

// Injected faults, shared with the store that applies them.
struct Faults {
  std::atomic<int> update_failures{0};
  std::atomic<bool> read_unreadable{false};
  // TryRead finds the lock held.
  std::atomic<bool> try_busy{false};
};

class FaultStore : public DaemonHtmlTripStore {
 public:
  FaultStore(std::unique_ptr<DaemonHtmlTripStore> inner, Faults* faults)
      : inner_(std::move(inner)), faults_(faults) {}
  DaemonHtmlTripRead Read(DaemonHtmlTripRecord* record,
                          bool wait_for_empty) override {
    if (faults_->read_unreadable.load()) return DaemonHtmlTripRead::kUnreadable;
    return inner_->Read(record, wait_for_empty);
  }
  DaemonHtmlTripRead TryRead(DaemonHtmlTripRecord* record) override {
    if (faults_->try_busy.load()) return DaemonHtmlTripRead::kBusy;
    if (faults_->read_unreadable.load()) return DaemonHtmlTripRead::kUnreadable;
    return inner_->TryRead(record);
  }
  bool Update(
      DaemonHtmlTripUpdate kind,
      const std::function<bool(DaemonHtmlTripRead, const DaemonHtmlTripRecord&,
                               DaemonHtmlTripRecord*)>& decide) override {
    if (faults_->update_failures.load() > 0) {
      faults_->update_failures.fetch_sub(1);
      return false;
    }
    return inner_->Update(kind, decide);
  }

 private:
  std::unique_ptr<DaemonHtmlTripStore> inner_;
  Faults* faults_;
};

class BreakerHarness {
 public:
  BreakerHarness()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, kNowMs),
        stats_(thread_system_.get()) {
    RewriteStats::InitStats(&stats_);
  }

  std::unique_ptr<DaemonHtmlBreaker> Make(const GoogleString& path,
                                          Faults* faults = nullptr) {
    DaemonHtmlBreaker::Deps deps;
    std::unique_ptr<DaemonHtmlTripStore> store =
        NewDaemonHtmlTripFileStore(path);
    if (faults != nullptr) {
      store = std::make_unique<FaultStore>(std::move(store), faults);
    }
    deps.store = std::move(store);
    deps.persisted = true;
    deps.site_label = "www.example.test";
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.tripped_hit_path = Var("daemon_html_breaker_tripped_hit_path");
    deps.tripped_content = Var("daemon_html_breaker_tripped_content");
    deps.rearmed = Var("daemon_html_breaker_rearmed");
    deps.rearm_refused = Var("daemon_html_breaker_rearm_refused");
    deps.file_unreadable = Var("daemon_html_breaker_file_unreadable");
    deps.write_failed = Var("daemon_html_trip_write_failed");
    return std::make_unique<DaemonHtmlBreaker>(std::move(deps));
  }

  Variable* Var(const char* name) { return stats_.GetVariable(name); }
  int64 Count(const char* name) { return Var(name)->Get(); }
  // Error lines naming a breaker transition.
  int TripLines() { return CountLines("breaker tripped"); }
  int CountLines(const char* needle) {
    GoogleString out;
    StringWriter writer(&out);
    handler_.Dump(&writer);
    int n = 0;
    for (size_t at = out.find(needle); at != GoogleString::npos;
         at = out.find(needle, at + 1)) {
      ++n;
    }
    return n;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  // Breakers made here may log from several threads at once (each stands in
  // for a separate process that shares this one handler), so the handler's
  // buffer needs a real mutex.
  MockMessageHandler handler_{thread_system_->NewMutex()};
};

bool AlwaysPurged() { return true; }

// ---------------------------------------------------------------------------
// The record

TEST(DaemonHtmlTripRecordTest, RoundTripsEveryState) {
  for (const DaemonHtmlTripRecord& r :
       {DaemonHtmlTripRecord(),
        DaemonHtmlTripRecord{7, State::kHitPath, Inv::kUnexpectedValidate,
                             1790000000},
        DaemonHtmlTripRecord{UINT64_MAX - 1, State::kContent,
                             Inv::kServedCredentialedRefused, INT64_MAX - 1}}) {
    const GoogleString bytes = RenderDaemonHtmlTripRecord(r);
    EXPECT_EQ(DaemonHtmlTripRecordBytes(), bytes.size());
    DaemonHtmlTripRecord back;
    ASSERT_TRUE(ParseDaemonHtmlTripRecord(bytes, &back)) << bytes;
    EXPECT_TRUE(back == r);
  }
}

TEST(DaemonHtmlTripRecordTest, AnythingButAWholeRecordIsRefused) {
  const GoogleString good = RenderDaemonHtmlTripRecord(
      {3, State::kContent, Inv::kHitForbiddenHeader, 1790000000});
  DaemonHtmlTripRecord out;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(good, &out));
  // Short, long, empty.
  EXPECT_FALSE(
      ParseDaemonHtmlTripRecord(good.substr(0, good.size() - 1), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(StrCat(good, "x"), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord("", &out));
  // Every single byte changed: never another well-formed record (the
  // checksum, or the fixed shape, catches it).
  for (size_t i = 0; i < good.size(); ++i) {
    GoogleString bad = good;
    bad[i] = bad[i] == '0' ? '1' : '0';
    EXPECT_FALSE(ParseDaemonHtmlTripRecord(bad, &out)) << "byte " << i;
  }
  // A torn overwrite: the head of one record over the tail of another.
  const GoogleString other =
      RenderDaemonHtmlTripRecord({4, State::kArmed, Inv::kNone, 0});
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      StrCat(other.substr(0, 30), good.substr(30)), &out));
  // Well formed but not a record this build writes: a state past content,
  // a counter of the other class, an armed record with a counter.
  auto with_sum = [](GoogleString body) {
    // Re-render through a record to get a valid checksum is impossible for
    // these, so build them by hand and fix the sum.
    uint64 h = 14695981039346656037ULL;
    for (const char c : body) {
      h ^= static_cast<uint8_t>(c);
      h *= 1099511628211ULL;
    }
    char sum[18];
    std::snprintf(sum, sizeof(sum), "%016llx\n",
                  static_cast<unsigned long long>(h));
    return StrCat(body, sum);
  };
  const GoogleString gen(20, '0');
  const GoogleString time = "00000000001790000000";
  EXPECT_TRUE(ParseDaemonHtmlTripRecord(
      with_sum(StrCat("pshb1 ", gen, " 2 01 ", time, " ")), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      with_sum(StrCat("pshb1 ", gen, " 3 01 ", time, " ")), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      with_sum(StrCat("pshb1 ", gen, " 2 03 ", time, " ")), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      with_sum(StrCat("pshb1 ", gen, " 0 01 ", time, " ")), &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      with_sum(StrCat("pshb1 ", gen, " 1 05 ", time, " ")), &out));
}

// A generation or trip time at its maximum could not be moved forward:
// refused as unreadable.
TEST(DaemonHtmlTripRecordTest, ValuesThatCannotBeIncrementedAreRefused) {
  DaemonHtmlTripRecord out;
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      RenderDaemonHtmlTripRecord(
          {UINT64_MAX, State::kContent, Inv::kHitForbiddenHeader, 5}),
      &out));
  EXPECT_FALSE(ParseDaemonHtmlTripRecord(
      RenderDaemonHtmlTripRecord(
          {3, State::kContent, Inv::kHitForbiddenHeader, INT64_MAX}),
      &out));
}

TEST(DaemonHtmlTripRecordTest, ThePathNeedsAVolumeAndASiteId) {
  EXPECT_EQ(StrCat("/v/cache.html-trip.", kSite),
            DaemonHtmlTripPath("/v/cache", kSite));
  EXPECT_EQ("", DaemonHtmlTripPath("", kSite));
  EXPECT_EQ("", DaemonHtmlTripPath("/v/cache", "../../etc/passwd"));
  EXPECT_EQ("", DaemonHtmlTripPath("/v/cache", GoogleString(64, 'A')));
}

TEST(DaemonHtmlBreakerModeTest, EachClassCapsItsMode) {
  EXPECT_EQ(3, DaemonHtmlBreakerModeRankCap(State::kArmed));
  EXPECT_EQ(2, DaemonHtmlBreakerModeRankCap(State::kHitPath));
  EXPECT_EQ(1, DaemonHtmlBreakerModeRankCap(State::kContent));
  EXPECT_EQ(State::kContent,
            DaemonHtmlInvariantClass(Inv::kHitForbiddenHeader));
  EXPECT_EQ(State::kContent,
            DaemonHtmlInvariantClass(Inv::kServedCredentialedRefused));
  EXPECT_EQ(State::kHitPath, DaemonHtmlInvariantClass(Inv::kHitRecorded));
  EXPECT_EQ(State::kHitPath,
            DaemonHtmlInvariantClass(Inv::kUnexpectedValidate));
}

// ---------------------------------------------------------------------------
// The file rows

// ENOENT is the first install: armed, generation 0, nothing counted.
TEST(DaemonHtmlBreakerFileTest, AMissingFileIsArmed) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  b->OnTick();
  EXPECT_EQ(State::kArmed, b->state());
  EXPECT_EQ(0u, b->Status().record.generation);
  EXPECT_FALSE(b->Status().unreadable);
  EXPECT_EQ(0, h.Count("daemon_html_breaker_file_unreadable"));
  // Reading never creates it.
  EXPECT_FALSE(FileExists(path));
}

// Every other outcome is tripped at the strongest class, counted once per
// transition and logged.
TEST(DaemonHtmlBreakerFileTest, EveryUnreadableRecordFailsClosed) {
  struct Case {
    const char* name;
    std::function<void(const GoogleString& path)> make;
  };
  const GoogleString good = RenderDaemonHtmlTripRecord(DaemonHtmlTripRecord());
  const std::vector<Case> cases = {
      {"short",
       [&](const GoogleString& p) { WriteFile(p, good.substr(0, 20)); }},
      {"malformed",
       [&](const GoogleString& p) {
         GoogleString bad = good;
         bad[10] = 'x';
         WriteFile(p, bad);
       }},
      {"longer",
       [&](const GoogleString& p) { WriteFile(p, StrCat(good, good)); }},
#ifndef _WIN32
      // An I/O error: a directory where the record should be.
      {"directory", [](const GoogleString& p) { ::mkdir(p.c_str(), 0700); }},
      // A symbolic link is never followed.
      {"symlink",
       [&](const GoogleString& p) {
         const GoogleString target = StrCat(p, ".target");
         WriteFile(target, good);
         ASSERT_EQ(0, ::symlink(target.c_str(), p.c_str()));
       }},
#endif
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    BreakerHarness h;
    const GoogleString path = TripPathFor(FreshVolumePath());
    c.make(path);
    std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
    b->OnTick();
    EXPECT_EQ(State::kContent, b->state());
    EXPECT_TRUE(b->Status().unreadable);
    EXPECT_EQ(1, h.Count("daemon_html_breaker_file_unreadable"));
    EXPECT_EQ(1, h.CountLines("cannot be read"));
    // Once per transition, not once per tick.
    b->OnTick();
    EXPECT_EQ(1, h.Count("daemon_html_breaker_file_unreadable"));
    EXPECT_EQ(State::kContent, b->state());
  }
}

// A permission error: injected (a test that runs as root reads any file),
// and, where the test does not run as root, real.
TEST(DaemonHtmlBreakerFileTest, APermissionErrorFailsClosed) {
  BreakerHarness h;
  Faults faults;
  faults.read_unreadable = true;
  std::unique_ptr<DaemonHtmlBreaker> b =
      h.Make(TripPathFor(FreshVolumePath()), &faults);
  b->OnTick();
  EXPECT_EQ(State::kContent, b->state());
  EXPECT_EQ(1, h.Count("daemon_html_breaker_file_unreadable"));
#ifndef _WIN32
  if (::geteuid() != 0) {
    BreakerHarness h2;
    const GoogleString path = TripPathFor(FreshVolumePath());
    WriteFile(path, RenderDaemonHtmlTripRecord(DaemonHtmlTripRecord()));
    ASSERT_EQ(0, ::chmod(path.c_str(), 0));
    std::unique_ptr<DaemonHtmlBreaker> real = h2.Make(path);
    real->OnTick();
    EXPECT_EQ(State::kContent, real->state());
    EXPECT_EQ(1, h2.Count("daemon_html_breaker_file_unreadable"));
  }
#endif
}

// An empty file is a creator that has not written yet: waited on, then
// unreadable (its creator died first).
TEST(DaemonHtmlBreakerFileTest, AnEmptyFileIsWaitedOnThenUnreadable) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  WriteFile(path, "");
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  b->OnTick();
  EXPECT_EQ(State::kContent, b->state());
  // A writer reads it as "nothing recorded yet" and writes a whole record.
  std::unique_ptr<DaemonHtmlBreaker> w = h.Make(path);
  ASSERT_TRUE(w->NoteInvariant(Inv::kHitRecorded));
  w->FlushPending();
  // Leaving report-only needs the owner's epoch read (see
  // LeavingContentWaitsForTheEpochRead).
  b->OnTick([] { return true; });
  EXPECT_EQ(State::kHitPath, b->state());
}

// Re-arm writes a cleared record of the next generation and never unlinks
// the file.
TEST(DaemonHtmlBreakerFileTest, ReArmLeavesAClearedRecordInPlace) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  b->OnTick();
  ASSERT_TRUE(b->NoteInvariant(Inv::kHitRecorded));
  b->FlushPending();
  const DaemonHtmlTripRecord tripped = b->Status().record;
  EXPECT_EQ(State::kHitPath, tripped.state);
  const DaemonHtmlRearmResult r =
      b->Rearm(tripped.generation, tripped.trip_time_s, AlwaysPurged);
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, r.outcome);
  ASSERT_TRUE(FileExists(path));
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kArmed, on_disk.state);
  EXPECT_EQ(tripped.generation + 1, on_disk.generation);
  EXPECT_EQ(State::kArmed, b->state());
#ifndef _WIN32
  struct stat st;
  ASSERT_EQ(0, ::stat(path.c_str(), &st));
  EXPECT_EQ(0660u, st.st_mode & 0777u);
#endif
}

// A re-arm on a site that never tripped answers "not tripped" and leaves
// no file: the site stays armed in every process.
TEST(DaemonHtmlBreakerFileTest, ReArmOnANeverTrippedSiteCreatesNoFile) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  b->OnTick();
  int purges = 0;
  for (const auto& [gen, time] :
       {std::pair<uint64, int64>{0, 0}, std::pair<uint64, int64>{3, 9}}) {
    const DaemonHtmlRearmResult r = b->Rearm(gen, time, [&] {
      ++purges;
      return true;
    });
    EXPECT_EQ(DaemonHtmlRearmOutcome::kNotTripped, r.outcome);
  }
  EXPECT_EQ(0, purges);
  EXPECT_FALSE(FileExists(path));
  b->OnTick();
  EXPECT_EQ(State::kArmed, b->state());
  std::unique_ptr<DaemonHtmlBreaker> fresh = h.Make(path);
  fresh->OnTick();
  EXPECT_EQ(State::kArmed, fresh->state());
  EXPECT_EQ(0, h.Count("daemon_html_breaker_file_unreadable"));
}

// The file of a first trip whose writer died (or hit ENOSPC) after creating
// it and before writing: after a restart every process runs report-only,
// and the console's re-arm (0:0) purges and writes a cleared record.
TEST(DaemonHtmlBreakerFileTest, AnEmptyFileLeftByACrashIsClearedByZeroZero) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  // The failed first write: the file created, nothing written, and the
  // writer gone (its waiting trip with it).
  WriteFile(path, "");
  std::unique_ptr<DaemonHtmlBreaker> restarted = h.Make(path);
  restarted->OnTick([] { return true; });
  ASSERT_EQ(State::kContent, restarted->state());
  ASSERT_TRUE(restarted->Status().unreadable);
  // Not a trip it can name: refused.
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused,
            restarted->Rearm(0, 5, AlwaysPurged).outcome);
  int purges = 0;
  const DaemonHtmlRearmResult r = restarted->Rearm(0, 0, [&] {
    ++purges;
    return true;
  });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, r.outcome);
  EXPECT_TRUE(r.before_unreadable);
  EXPECT_EQ(1, purges);
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kArmed, on_disk.state);
  EXPECT_EQ(1u, on_disk.generation);
  EXPECT_EQ(State::kArmed, restarted->state());
  std::unique_ptr<DaemonHtmlBreaker> other = h.Make(path);
  other->OnTick([] { return true; });
  EXPECT_EQ(State::kArmed, other->state());
}

// An empty file is waited on once, on the way into unreadable, not at every
// tick after that.
TEST(DaemonHtmlBreakerFileTest, AnEmptyFileIsWaitedOnOncePerTransition) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  WriteFile(path, "");
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  const auto t0 = std::chrono::steady_clock::now();
  b->OnTick();
  const auto t1 = std::chrono::steady_clock::now();
  for (int i = 0; i < 5; ++i) b->OnTick();
  const auto t2 = std::chrono::steady_clock::now();
  EXPECT_EQ(State::kContent, b->state());
  EXPECT_GE(t1 - t0, std::chrono::milliseconds(1500));
  EXPECT_LT(t2 - t1, std::chrono::milliseconds(500));
}

// ---------------------------------------------------------------------------
// Trips

TEST(DaemonHtmlBreakerTest, ATripAppliesAtOnceAndPersists) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> other = h.Make(path);
  a->OnTick();
  other->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  // In memory, before any I/O.
  EXPECT_EQ(State::kContent, a->state());
  EXPECT_TRUE(a->Status().write_pending);
  EXPECT_EQ(1, h.Count("daemon_html_breaker_tripped_content"));
  // Another instance knows nothing until the record is written and read.
  EXPECT_EQ(State::kArmed, other->state());
  a->FlushPending();
  EXPECT_FALSE(a->Status().write_pending);
  other->OnTick();
  EXPECT_EQ(State::kContent, other->state());
  EXPECT_EQ(Inv::kHitForbiddenHeader, other->Status().record.counter);
  EXPECT_EQ(kNowMs / 1000, other->Status().record.trip_time_s);
  // A new instance (a restart, a configuration reload) reads it again.
  std::unique_ptr<DaemonHtmlBreaker> restarted = h.Make(path);
  restarted->OnTick();
  EXPECT_EQ(State::kContent, restarted->state());
  // One line, from the writer.
  EXPECT_EQ(1, h.TripLines());
}

TEST(DaemonHtmlBreakerTest, AWeakerTripNeverLowersAStrongerOne) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  a->OnTick();
  b->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kServedCredentialedRefused));
  a->FlushPending();
  // b has not read it yet and trips the weaker class: written as the
  // larger of the two, so the record stays content.
  ASSERT_TRUE(b->NoteInvariant(Inv::kUnexpectedValidate));
  EXPECT_EQ(State::kHitPath, b->state());
  b->FlushPending();
  EXPECT_EQ(State::kContent, b->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  EXPECT_EQ(Inv::kServedCredentialedRefused, on_disk.counter);
  // In one process too: a hit-path trip after a content one changes
  // nothing.
  EXPECT_TRUE(a->NoteInvariant(Inv::kHitRecorded) == false ||
              a->state() == State::kContent);
  a->FlushPending();
  EXPECT_EQ(State::kContent, a->state());
  // A stronger trip after a weaker one raises it, in the same generation.
  BreakerHarness h2;
  const GoogleString path2 = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> c = h2.Make(path2);
  c->OnTick();
  ASSERT_TRUE(c->NoteInvariant(Inv::kHitRecorded));
  c->FlushPending();
  ASSERT_TRUE(c->NoteInvariant(Inv::kHitForbiddenHeader));
  c->FlushPending();
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path2), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  EXPECT_EQ(0u, on_disk.generation);
  EXPECT_EQ(2, h2.TripLines());  // two transitions
}

// A failed write keeps the process tripped, counts and logs once, and is
// retried at every tick until it lands; a second process then sees it.
TEST(DaemonHtmlBreakerTest, AFailedWriteIsRetriedUntilItLands) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  Faults faults;
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path, &faults);
  std::unique_ptr<DaemonHtmlBreaker> other = h.Make(path);
  a->OnTick();
  other->OnTick();
  faults.update_failures = 3;
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  a->FlushPending();  // fails
  EXPECT_EQ(State::kContent, a->state());
  EXPECT_TRUE(a->Status().write_pending);
  EXPECT_EQ(1, h.Count("daemon_html_trip_write_failed"));
  EXPECT_EQ(1, h.CountLines("could not write the trip"));
  a->OnTick();  // fails
  a->OnTick();  // fails
  EXPECT_EQ(3, h.Count("daemon_html_trip_write_failed"));
  EXPECT_EQ(1, h.CountLines("could not write the trip"));  // once
  EXPECT_EQ(State::kContent, a->state());
  other->OnTick();
  EXPECT_EQ(State::kArmed, other->state());
  a->OnTick();  // lands
  EXPECT_FALSE(a->Status().write_pending);
  EXPECT_EQ(State::kContent, a->state());
  other->OnTick();
  EXPECT_EQ(State::kContent, other->state());
  EXPECT_EQ(1, h.TripLines());
}

// ---------------------------------------------------------------------------
// Re-arm

TEST(DaemonHtmlBreakerTest, ReArmComparesAndClears) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  a->OnTick();
  b->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kUnexpectedValidate));
  a->FlushPending();
  b->OnTick();
  // What the console shows: generation 0, the trip time.
  const DaemonHtmlTripRecord shown = b->Status().record;
  ASSERT_EQ(State::kHitPath, shown.state);
  // Not tripped / wrong generation / wrong time: refused, nothing written.
  EXPECT_EQ(
      DaemonHtmlRearmOutcome::kRefused,
      b->Rearm(shown.generation + 1, shown.trip_time_s, AlwaysPurged).outcome);
  EXPECT_EQ(
      DaemonHtmlRearmOutcome::kRefused,
      b->Rearm(shown.generation, shown.trip_time_s + 1, AlwaysPurged).outcome);
  EXPECT_EQ(2, h.Count("daemon_html_breaker_rearm_refused"));
  EXPECT_EQ(State::kHitPath, b->state());
  // The one it names: cleared, generation + 1; a hit-path re-arm does not
  // purge.
  bool purged = false;
  const DaemonHtmlRearmResult r =
      b->Rearm(shown.generation, shown.trip_time_s, [&] {
        purged = true;
        return true;
      });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, r.outcome);
  EXPECT_FALSE(purged);
  EXPECT_EQ(shown.generation + 1, r.after.generation);
  EXPECT_EQ(State::kArmed, b->state());
  EXPECT_EQ(1, h.Count("daemon_html_breaker_rearmed"));
  EXPECT_EQ(1, h.CountLines("re-armed for site"));
  // The tripping process adopts the cleared record at its tick and never
  // writes its old trip back, however many ticks follow.
  EXPECT_EQ(State::kHitPath, a->state());
  // A new generation is adopted only after the purge epoch is read again.
  a->OnTick();
  EXPECT_EQ(State::kHitPath, a->state());
  for (int i = 0; i < 3; ++i) a->OnTick([] { return true; });
  EXPECT_EQ(State::kArmed, a->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kArmed, on_disk.state);
  EXPECT_EQ(shown.generation + 1, on_disk.generation);
  // Nothing to re-arm now.
  EXPECT_EQ(DaemonHtmlRearmOutcome::kNotTripped,
            b->Rearm(on_disk.generation, 0, AlwaysPurged).outcome);
  // Re-armed once, logged once.
  EXPECT_EQ(1, h.CountLines("re-armed for site"));
}

// A trip that lands between the console's read and the re-arm makes the
// re-arm refuse.
TEST(DaemonHtmlBreakerTest, ATripSinceTheConsoleReadRefusesTheReArm) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  a->OnTick();
  b->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitRecorded));
  a->FlushPending();
  b->OnTick();
  const DaemonHtmlTripRecord shown = b->Status().record;  // the console read
  h.timer_.AdvanceMs(2000);
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));  // lands
  a->FlushPending();
  const DaemonHtmlRearmResult r =
      b->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged);
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused, r.outcome);
  EXPECT_EQ(State::kContent, r.before.state);
  EXPECT_EQ(1, h.Count("daemon_html_breaker_rearm_refused"));
  b->OnTick();
  EXPECT_EQ(State::kContent, b->state());
}

// The same when the newer trip lands in the same second: the record's trip
// time still moves, so the pair the operator names no longer matches.
TEST(DaemonHtmlBreakerTest, ASameSecondTripStillRefusesTheReArm) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  a->OnTick();
  b->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kUnexpectedValidate));
  a->FlushPending();
  b->OnTick();
  const DaemonHtmlTripRecord shown = b->Status().record;
  ASSERT_TRUE(b->NoteInvariant(Inv::kServedCredentialedRefused));
  b->FlushPending();  // the clock has not moved
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  EXPECT_EQ(shown.generation, on_disk.generation);
  EXPECT_EQ(shown.trip_time_s + 1, on_disk.trip_time_s);
  EXPECT_EQ(
      DaemonHtmlRearmOutcome::kRefused,
      a->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  EXPECT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      a->Rearm(on_disk.generation, on_disk.trip_time_s, AlwaysPurged).outcome);
}

// A content re-arm purges first, and clears only when the purge was
// written.
TEST(DaemonHtmlBreakerTest, AContentReArmPurgesFirst) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  a->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kServedCredentialedRefused));
  a->FlushPending();
  const DaemonHtmlTripRecord shown = a->Status().record;
  const DaemonHtmlRearmResult failed =
      a->Rearm(shown.generation, shown.trip_time_s, [] { return false; });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kFailed, failed.outcome);
  EXPECT_EQ(State::kContent, a->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  int purges = 0;
  const DaemonHtmlRearmResult ok =
      a->Rearm(shown.generation, shown.trip_time_s, [&] {
        ++purges;
        return true;
      });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, ok.outcome);
  EXPECT_EQ(1, purges);
  EXPECT_EQ(State::kArmed, a->state());
}

// A trip of this process that is not written yet survives a re-arm of an
// older trip, and is written into the new generation.
TEST(DaemonHtmlBreakerTest, AWaitingTripSurvivesAReArm) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  Faults faults;
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path, &faults);
  a->OnTick();
  b->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitRecorded));
  a->FlushPending();
  b->OnTick();
  // b's own content trip fails to write.
  faults.update_failures = 1;
  ASSERT_TRUE(b->NoteInvariant(Inv::kHitForbiddenHeader));
  b->FlushPending();
  ASSERT_TRUE(b->Status().write_pending);
  // The operator re-arms the hit-path trip they saw.
  const DaemonHtmlTripRecord shown = a->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      a->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  // b is still tripped, and its next tick writes the trip into generation 1.
  b->OnTick();
  EXPECT_EQ(State::kContent, b->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  EXPECT_EQ(shown.generation + 1, on_disk.generation);
  a->OnTick();
  EXPECT_EQ(State::kContent, a->state());
}

// This process runs tripped as soon as it notes a trip; the record is
// written a moment later.  A re-arm handled in that window writes the trip
// first, so it answers with the real outcome instead of "not tripped".
TEST(DaemonHtmlBreakerTest, AReArmSeesThisProcessesUnwrittenTrip) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  a->OnTick();
  // Armed, nothing waiting: nothing to re-arm.
  EXPECT_EQ(DaemonHtmlRearmOutcome::kNotTripped,
            a->Rearm(0, 0, AlwaysPurged).outcome);
  ASSERT_TRUE(a->NoteInvariant(Inv::kUnexpectedValidate));
  ASSERT_EQ(State::kHitPath, a->state());
  ASSERT_TRUE(a->Status().write_pending);
  const DaemonHtmlTripRecord waiting = a->Status().pending;
  // An armed record's view (0:0) no longer matches: refused, naming the
  // trip that is now in the record.
  const DaemonHtmlRearmResult r = a->Rearm(0, 0, AlwaysPurged);
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused, r.outcome);
  EXPECT_EQ(State::kHitPath, r.before.state);
  EXPECT_EQ(waiting.trip_time_s, r.before.trip_time_s);
  EXPECT_NE(GoogleString::npos,
            r.message.find("refused: the record now holds"));
  EXPECT_FALSE(a->Status().write_pending);
  EXPECT_EQ(State::kHitPath, a->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kHitPath, on_disk.state);
  EXPECT_EQ(1, h.Count("daemon_html_breaker_rearm_refused"));
}

// The same window, with a re-arm that names the trip as it will be
// written: it is written, then cleared.
TEST(DaemonHtmlBreakerTest, AReArmNamingAnUnwrittenTripClearsIt) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  a->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitRecorded));
  const DaemonHtmlTripRecord waiting = a->Status().pending;
  const DaemonHtmlRearmResult r =
      a->Rearm(0, waiting.trip_time_s, AlwaysPurged);
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, r.outcome);
  EXPECT_EQ(1u, r.after.generation);
  EXPECT_FALSE(a->Status().write_pending);
  EXPECT_EQ(State::kArmed, a->state());
  // Nothing comes back at the next tick.
  a->OnTick([] { return true; });
  EXPECT_EQ(State::kArmed, a->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kArmed, on_disk.state);
  EXPECT_EQ(1u, on_disk.generation);
}

// When the waiting trip cannot be written, the record stays armed but this
// process stays tripped: the re-arm fails instead of claiming success.
TEST(DaemonHtmlBreakerTest, AReArmOverATripThatCannotBeWrittenFails) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  Faults faults;
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path, &faults);
  a->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  faults.update_failures = 1;  // the write before the comparison
  const DaemonHtmlRearmResult r = a->Rearm(0, 0, AlwaysPurged);
  EXPECT_EQ(DaemonHtmlRearmOutcome::kFailed, r.outcome);
  EXPECT_NE(GoogleString::npos,
            r.message.find("has a trip that is not in the record yet"));
  EXPECT_TRUE(a->Status().write_pending);
  EXPECT_EQ(State::kContent, a->state());
  EXPECT_EQ(0, h.Count("daemon_html_breaker_rearmed"));
  // Once the trip lands, the re-arm is refused with the record to name.
  a->OnTick();
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused,
            a->Rearm(0, 0, AlwaysPurged).outcome);
}

// An unreadable record is cleared only by naming generation 0 and trip
// time 0, as a content trip (purged first).
TEST(DaemonHtmlBreakerTest, AnUnreadableRecordIsClearedOnlyWhenNamed) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  WriteFile(path, "garbage");
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  a->OnTick();
  ASSERT_EQ(State::kContent, a->state());
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused,
            a->Rearm(1, 5, AlwaysPurged).outcome);
  int purges = 0;
  const DaemonHtmlRearmResult r = a->Rearm(0, 0, [&] {
    ++purges;
    return true;
  });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, r.outcome);
  EXPECT_TRUE(r.before_unreadable);
  EXPECT_EQ(1, purges);
  EXPECT_EQ(State::kArmed, a->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kArmed, on_disk.state);
}

// Leaving content needs the owner's word that the purge epoch was re-read.
TEST(DaemonHtmlBreakerTest, LeavingContentWaitsForTheEpochRead) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
  a->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  a->FlushPending();
  b->OnTick();
  ASSERT_EQ(State::kContent, b->state());
  const DaemonHtmlTripRecord shown = a->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      a->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  int reads = 0;
  b->OnTick([&] {
    ++reads;
    return false;
  });
  EXPECT_EQ(State::kContent, b->state());
  b->OnTick();  // no hook: never lowered
  EXPECT_EQ(State::kContent, b->state());
  b->OnTick([&] {
    ++reads;
    return true;
  });
  EXPECT_EQ(State::kArmed, b->state());
  EXPECT_EQ(2, reads);
}

// A flush never lowers the published state: a process that adopted a
// content trip, with a weaker trip of its own waiting, writes that trip
// into the generation a re-arm made, and stays at content until its tick
// has read the purge epoch again.
TEST(DaemonHtmlBreakerTest, AFlushIntoANewGenerationNeverLowersTheState) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  Faults faults;
  std::unique_ptr<DaemonHtmlBreaker> p = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> q = h.Make(path, &faults);
  p->OnTick();
  q->OnTick();
  ASSERT_TRUE(p->NoteInvariant(Inv::kHitForbiddenHeader));
  p->FlushPending();
  q->OnTick([] { return true; });
  ASSERT_EQ(State::kContent, q->state());
  faults.update_failures = 1;
  ASSERT_TRUE(q->NoteInvariant(Inv::kHitRecorded));
  q->FlushPending();  // fails: waits
  const DaemonHtmlTripRecord shown = p->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      p->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  q->FlushPending();  // lands, in generation 1
  EXPECT_EQ(State::kContent, q->state());
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kHitPath, on_disk.state);
  EXPECT_EQ(1u, on_disk.generation);
  int fences = 0;
  q->OnTick([&] {
    ++fences;
    return false;
  });
  EXPECT_EQ(State::kContent, q->state());  // the epoch read failed
  q->OnTick([&] {
    ++fences;
    return true;
  });
  EXPECT_EQ(State::kHitPath, q->state());
  EXPECT_EQ(2, fences);
}

// A process that never saw the trip (trip and re-arm both within its tick
// interval) reads the purge epoch again before it adopts the new
// generation.
TEST(DaemonHtmlBreakerTest, ANewGenerationIsAdoptedOnlyAfterTheEpochRead) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> p = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> r = h.Make(path);
  p->OnTick();
  r->OnTick();
  ASSERT_TRUE(p->NoteInvariant(Inv::kServedCredentialedRefused));
  p->FlushPending();
  const DaemonHtmlTripRecord shown = p->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      p->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  int fences = 0;
  r->OnTick([&] {
    ++fences;
    return false;
  });
  EXPECT_EQ(0u, r->Status().record.generation);  // not adopted
  r->OnTick([&] {
    ++fences;
    return true;
  });
  EXPECT_EQ(1u, r->Status().record.generation);
  EXPECT_EQ(State::kArmed, r->state());
  EXPECT_EQ(2, fences);
  // The same generation again: no epoch read needed.
  r->OnTick([&] {
    ++fences;
    return true;
  });
  EXPECT_EQ(2, fences);
}

// The read that never waits: raises at once, never lowers, and tells
// nothing when the lock is held or the file is empty.
TEST(DaemonHtmlBreakerTest, PeekRaiseOnlyRaises) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  Faults faults;
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path, &faults);
  a->OnTick();
  b->OnTick();
  EXPECT_TRUE(b->PeekRaise());  // no file
  EXPECT_EQ(State::kArmed, b->state());
  ASSERT_TRUE(a->NoteInvariant(Inv::kUnexpectedValidate));
  a->FlushPending();
  faults.try_busy = true;
  EXPECT_FALSE(b->PeekRaise());
  EXPECT_EQ(State::kArmed, b->state());
  faults.try_busy = false;
  EXPECT_TRUE(b->PeekRaise());
  EXPECT_EQ(State::kHitPath, b->state());
  // A re-arm is never adopted by a peek, and a record of another
  // generation tells nothing: that request is not answered from the cache.
  const DaemonHtmlTripRecord shown = a->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      a->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  EXPECT_FALSE(b->PeekRaise());
  EXPECT_EQ(State::kHitPath, b->state());
  b->OnTick([] { return true; });
  EXPECT_EQ(State::kArmed, b->state());
  // An unreadable record raises to content; an empty one tells nothing.
  WriteFile(path, "garbage");
  EXPECT_TRUE(b->PeekRaise());
  EXPECT_EQ(State::kContent, b->state());
  BreakerHarness h2;
  const GoogleString empty = TripPathFor(FreshVolumePath());
  WriteFile(empty, "");
  std::unique_ptr<DaemonHtmlBreaker> c = h2.Make(empty);
  EXPECT_FALSE(c->PeekRaise());
  EXPECT_EQ(State::kArmed, c->state());
}

// When the epoch read fails nothing is adopted, but a stronger record of a
// new generation still applies at once: a raise never waits on the fence.
TEST(DaemonHtmlBreakerTest, AFailedFenceReadStillRaises) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> p = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> r = h.Make(path);
  p->OnTick();
  r->OnTick();
  ASSERT_TRUE(p->NoteInvariant(Inv::kHitRecorded));
  p->FlushPending();
  const DaemonHtmlTripRecord shown = p->Status().record;
  ASSERT_EQ(
      DaemonHtmlRearmOutcome::kRearmed,
      p->Rearm(shown.generation, shown.trip_time_s, AlwaysPurged).outcome);
  ASSERT_TRUE(p->NoteInvariant(Inv::kHitForbiddenHeader));
  p->FlushPending();  // a content trip in generation 1
  r->OnTick([] { return false; });
  EXPECT_EQ(State::kContent, r->state());
  EXPECT_EQ(0u, r->Status().record.generation);  // not adopted
  r->OnTick([] { return true; });
  EXPECT_EQ(State::kContent, r->state());
  EXPECT_EQ(1u, r->Status().record.generation);
}

// A flush that finds the record weaker than the one adopted in the same
// generation (the file was removed) does not lower the state.
TEST(DaemonHtmlBreakerTest, AFlushOverARemovedRecordNeverLowersTheState) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::unique_ptr<DaemonHtmlBreaker> p = h.Make(path);
  std::unique_ptr<DaemonHtmlBreaker> q = h.Make(path);
  p->OnTick();
  q->OnTick();
  ASSERT_TRUE(p->NoteInvariant(Inv::kHitForbiddenHeader));
  p->FlushPending();
  q->OnTick();
  ASSERT_EQ(State::kContent, q->state());
  ASSERT_EQ(0, std::remove(path.c_str()));
  ASSERT_TRUE(q->NoteInvariant(Inv::kHitRecorded));
  q->FlushPending();  // writes hit-path into generation 0 over no file
  EXPECT_EQ(State::kContent, q->state());
}

// N instances learning of one trip give one error line.
TEST(DaemonHtmlBreakerTest, ManyReadersOfOneTripLogOneLine) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::vector<std::unique_ptr<DaemonHtmlBreaker>> readers;
  readers.reserve(8);
  for (int i = 0; i < 8; ++i) {
    readers.push_back(h.Make(path));
    readers.back()->OnTick();
  }
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  a->FlushPending();
  for (int round = 0; round < 3; ++round) {
    for (auto& r : readers) r->OnTick();
  }
  for (auto& r : readers) EXPECT_EQ(State::kContent, r->state());
  EXPECT_EQ(1, h.TripLines());
}

// Concurrent trips from many threads: one record, the strongest class, no
// lost write.
TEST(DaemonHtmlBreakerTest, ConcurrentTripsMergeToTheStrongest) {
  BreakerHarness h;
  const GoogleString path = TripPathFor(FreshVolumePath());
  std::vector<std::unique_ptr<DaemonHtmlBreaker>> breakers;
  breakers.reserve(8);
  for (int i = 0; i < 8; ++i) breakers.push_back(h.Make(path));
  std::vector<std::thread> threads;
  threads.reserve(8);
  for (int i = 0; i < 8; ++i) {
    DaemonHtmlBreaker* b = breakers[i].get();
    const Inv c = i % 2 == 0 ? Inv::kHitRecorded : Inv::kHitForbiddenHeader;
    threads.emplace_back([b, c] {
      b->NoteInvariant(c);
      b->FlushPending();
      b->OnTick();
    });
  }
  for (std::thread& t : threads) t.join();
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
  EXPECT_EQ(0u, on_disk.generation);
  for (auto& b : breakers) {
    b->OnTick();
    EXPECT_EQ(State::kContent, b->state());
  }
  // At most one line per transition: armed to hit-path, hit-path to content.
  EXPECT_GE(h.TripLines(), 1);
  EXPECT_LE(h.TripLines(), 2);
}

#ifndef _WIN32

// ---------------------------------------------------------------------------
// Across processes (the OS lock, not the process mutex)

// A child process: runs `body`, exits with its result.
template <typename F>
pid_t Spawn(F body) {
  const pid_t pid = ::fork();
  if (pid == 0) {
    const int rc = body();
    ::_exit(rc);
  }
  return pid;
}

int Wait(pid_t pid) {
  int status = 0;
  if (::waitpid(pid, &status, 0) != pid || !WIFEXITED(status)) return -1;
  return WEXITSTATUS(status);
}

// A second process sees the trip at its next tick.
TEST(DaemonHtmlBreakerProcessTest, ASecondProcessSeesTheTripAfterOneTick) {
  const GoogleString path = TripPathFor(FreshVolumePath());
  int go[2];
  int ready[2];
  ASSERT_EQ(0, ::pipe(go));
  ASSERT_EQ(0, ::pipe(ready));
  const pid_t child = Spawn([&]() -> int {
    BreakerHarness h;
    std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
    b->OnTick();
    if (b->state() != State::kArmed) return 10;
    char c = 0;
    if (::write(ready[1], "r", 1) != 1) return 11;
    if (::read(go[0], &c, 1) != 1) return 12;
    // Before its tick it still runs armed: nothing reaches it but the file.
    if (b->state() != State::kArmed) return 13;
    b->OnTick();
    if (b->state() != State::kContent) return 14;
    return h.TripLines();  // a reader logs nothing
  });
  char c = 0;
  ASSERT_EQ(1, ::read(ready[0], &c, 1));
  BreakerHarness h;
  std::unique_ptr<DaemonHtmlBreaker> a = h.Make(path);
  a->OnTick();
  ASSERT_TRUE(a->NoteInvariant(Inv::kHitForbiddenHeader));
  a->FlushPending();
  ASSERT_EQ(1, ::write(go[1], "g", 1));
  EXPECT_EQ(0, Wait(child));
  EXPECT_EQ(1, h.TripLines());
}

// N processes learning of one trip give one error line in all; concurrent
// writers in several processes keep one consistent record.
TEST(DaemonHtmlBreakerProcessTest, ManyProcessesOneLine) {
  const GoogleString path = TripPathFor(FreshVolumePath());
  constexpr int kReaders = 6;
  int go[2];
  ASSERT_EQ(0, ::pipe(go));
  std::vector<pid_t> readers;
  readers.reserve(kReaders);
  for (int i = 0; i < kReaders; ++i) {
    readers.push_back(Spawn([&]() -> int {
      BreakerHarness h;
      std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
      b->OnTick();
      char c = 0;
      if (::read(go[0], &c, 1) != 1) return 20;
      for (int round = 0; round < 3; ++round) b->OnTick();
      if (b->state() != State::kContent) return 21;
      return h.TripLines();
    }));
  }
  // Two writers in two processes at once, of both classes.
  std::vector<pid_t> writers;
  for (const Inv c : {Inv::kHitRecorded, Inv::kHitForbiddenHeader}) {
    writers.push_back(Spawn([&path, c]() -> int {
      BreakerHarness h;
      std::unique_ptr<DaemonHtmlBreaker> b = h.Make(path);
      b->OnTick();
      b->NoteInvariant(c);
      b->FlushPending();
      return h.TripLines();
    }));
  }
  int writer_lines = 0;
  for (pid_t w : writers) {
    const int rc = Wait(w);
    ASSERT_GE(rc, 0);
    writer_lines += rc;
  }
  // armed -> content, or armed -> hit-path -> content: one line per
  // transition, written by the process that made it.
  EXPECT_GE(writer_lines, 1);
  EXPECT_LE(writer_lines, 2);
  for (int i = 0; i < kReaders; ++i) ASSERT_EQ(1, ::write(go[1], "g", 1));
  for (pid_t r : readers) EXPECT_EQ(0, Wait(r));
  DaemonHtmlTripRecord on_disk;
  ASSERT_TRUE(ParseDaemonHtmlTripRecord(ReadFile(path), &on_disk));
  EXPECT_EQ(State::kContent, on_disk.state);
}

#endif  // !_WIN32

// ---------------------------------------------------------------------------
// The engine

class Source : public DaemonHtmlPurgeSource {
 public:
  bool IsUrlValidIgnoringGlobal(const GoogleString& url,
                                int64 time_ms) const override {
    return purge_set.IsValidIgnoringGlobal(url, time_ms);
  }
  int64 GlobalInvalidationTimestampMs() const override {
    return purge_set.global_invalidation_timestamp_ms();
  }
  bool FlushFileMtimeMs(int64*) const override { return false; }
  PurgeSet purge_set{1 << 16};
};

class InlinePort : public DaemonHtmlPort {
 public:
  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult&, bool) override {
    ++emits;
    return true;
  }
  void MarkNoCompress() override {}
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }
  bool ServesAsOrigin() const override { return true; }
  bool EmitAsOrigin(const DaemonHtmlServeResult&) override {
    ++as_origin;
    return true;
  }
  int emits = 0;
  int as_origin = 0;
};

// The injected-verdict library with a purge epoch that every engine of the
// test shares, as the epoch file beside a volume is.
class EpochAbi : public InjectedVerdictDaemonAbi {
 public:
  explicit EpochAbi(const DaemonAbi* inner) : InjectedVerdictDaemonAbi(inner) {}
  int CacheWriteSitePurgeEpoch(void* cache, const char* site,
                               uint64_t epoch_s) const override {
    const int rc = InjectedVerdictDaemonAbi::CacheWriteSitePurgeEpoch(
        cache, site, epoch_s);
    if (rc == kPsOk && epoch_s > stored_epoch_) stored_epoch_ = epoch_s;
    ++epoch_writes;
    return rc;
  }
  int CacheReadSitePurgeEpoch(void* cache, const char* site,
                              uint64_t* out) const override {
    const int rc =
        InjectedVerdictDaemonAbi::CacheReadSitePurgeEpoch(cache, site, out);
    if (rc == kPsOk && out != nullptr) *out = stored_epoch_;
    return rc;
  }
  // Every store classification answers "store" (both views), so a
  // recording really stores unless the engine itself refuses.
  int HtmlStoreClassify(int, const char*, const char*, uint32_t, int,
                        const char* const*, const char* const*, size_t,
                        uint64_t, int, const char*, size_t, uint64_t, uint32_t,
                        int* out_reason, uint32_t* out_lifetime_s,
                        uint32_t* out_flags, uint16_t* out_cc_flags,
                        int* out_sidecar, char* detail, size_t capacity,
                        size_t* out_detail_len) const override {
    ++store_classifications;
    *out_reason = 0;
    *out_lifetime_s = 300;
    *out_flags = 0;
    *out_cc_flags = 0;
    *out_sidecar = 0;
    *out_detail_len = 0;
    if (capacity > 0) detail[0] = '\0';
    return kPsHtmlStoreActionStore;
  }
  const char* HtmlStoreReasonName(int reason) const override {
    return reason == 0 ? "none" : nullptr;
  }
  mutable uint64_t stored_epoch_ = 0;
  mutable int epoch_writes = 0;
  mutable int store_classifications = 0;
};

class DaemonHtmlBreakerEngineTest : public testing::Test {
 protected:
  DaemonHtmlBreakerEngineTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, kNowMs),
        stats_(thread_system_.get()),
        limiter_(1),
        abi_(&volume_),
        volume_path_(FreshVolumePath()) {
    RewriteStats::InitStats(&stats_);
    config_.mode = DaemonHtmlMode::kServeCachedHtml;
    config_.agent_optimize = true;
    config_.serve_scope = kPsHtmlServeScopeAll;
    config_.host_names.primary = "www.example.test";
    config_.site = kSite;
    config_.policy_stamp = 0x5A5A;
    HtmlServeInjection* in = abi_.mutable_injection();
    in->has_set_15 = true;
    in->facts.flags = kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 |
                      kPsHtmlFactsAnonymousRecorded;
    in->facts.entry_policy_stamp = 0x5A5A;
    in->facts.stored_at = 1789999990;
  }

  std::unique_ptr<DaemonHtmlEngine> NewEngine(Faults* faults = nullptr) {
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = &abi_;
    deps.substrate.cache = &volume_;
    deps.substrate.cache_path = volume_path_;
    deps.purge_source = &source_;
    deps.statistics = &stats_;
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.limiter = &limiter_;
    deps.budget = &budget_;
    if (faults != nullptr) {
      deps.trip_store_factory = [faults](const GoogleString& path) {
        return std::unique_ptr<DaemonHtmlTripStore>(
            new FaultStore(NewDaemonHtmlTripFileStore(path), faults));
      };
    }
    return std::make_unique<DaemonHtmlEngine>(config_, deps);
  }

  DaemonHtmlRequestFacts Request(bool markdown) {
    DaemonHtmlRequestFacts f;
    f.method = "GET";
    f.scheme = "https";
    f.host = "www.example.test";
    f.path = "/page";
    f.raw_path = "/page";
    f.site = kSite;
    f.url_agreed = true;
    f.options_enabled_and_allowed = true;
    f.accept_lines = {markdown ? "text/markdown" : "text/html"};
    f.agent_class = 3;
    f.capture_start_ms = kNowMs;
    return f;
  }

  void Verdict(int action) {
    HtmlServeInjection* in = abi_.mutable_injection();
    in->verdict = PsHtmlServeVerdict();
    in->verdict.struct_size = sizeof(PsHtmlServeVerdict);
    in->verdict.action = action;
    in->verdict.wants_markdown = in->wants_markdown;
  }

  // Each invariant counter, moved by the injected verdict it guards.
  void MoveInvariant(DaemonHtmlEngine* engine, Inv counter) {
    InlinePort port;
    switch (counter) {
      case Inv::kHitRecorded: {
        DaemonHtmlRequestFacts f = Request(false);
        f.served_from_cache = true;
        EXPECT_EQ(nullptr, engine->StartRecording(f, &port));
        break;
      }
      case Inv::kUnexpectedValidate:
        abi_.mutable_injection()->wants_markdown = 0;
        Verdict(kPsHtmlServeActionValidate);
        engine->Serve(Request(false), &port);
        break;
      case Inv::kServedCredentialedRefused:
        // The library says serve the Markdown copy of an entry the policy
        // forbids (no v2 bit).
        abi_.mutable_injection()->wants_markdown = 1;
        abi_.mutable_injection()->facts.flags &= ~kPsHtmlFactsStoreV2;
        Verdict(kPsHtmlServeActionServeMarkdown);
        engine->Serve(Request(true), &port);
        abi_.mutable_injection()->facts.flags |= kPsHtmlFactsStoreV2;
        break;
      case Inv::kHitForbiddenHeader:
      case Inv::kNone:
        ADD_FAILURE() << "moved by the conformance rows";
        break;
    }
    EXPECT_EQ(1, stats_.GetVariable(DaemonHtmlInvariantName(counter))->Get());
  }

  void CheckTripsTo(Inv counter, DaemonHtmlMode mode) {
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    ASSERT_EQ(DaemonHtmlMode::kServeCachedHtml, engine->effective_mode());
    MoveInvariant(engine.get(), counter);
    EXPECT_EQ(mode, engine->effective_mode());
    EXPECT_FALSE(engine->BreakerStatus().write_pending);
    EXPECT_EQ(1, TripLines());
    // The next requests: a content trip reads nothing for either body; a
    // hit-path trip still answers Markdown (sent as mode 2) and no longer
    // looks up the page.
    InlinePort port;
    abi_.mutable_injection()->wants_markdown = 1;
    Verdict(kPsHtmlServeActionFallThrough);
    abi_.ResetHtmlCalls();
    engine->Serve(Request(true), &port);
    if (mode == DaemonHtmlMode::kReportOnly) {
      EXPECT_TRUE(abi_.serve_requests().empty());
    } else {
      ASSERT_EQ(1u, abi_.serve_requests().size());
      EXPECT_EQ(kPsHtmlCacheServeVariants, abi_.serve_requests()[0].mode);
    }
    abi_.mutable_injection()->wants_markdown = 0;
    abi_.ResetHtmlCalls();
    EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
              engine->Serve(Request(false), &port).kind);
    EXPECT_TRUE(abi_.serve_requests().empty());
    EXPECT_EQ(0, port.as_origin);
    // A restart, and a reload with the same configuration, read it again;
    // no tick clears it.
    engine.reset();
    std::unique_ptr<DaemonHtmlEngine> restarted = NewEngine();
    EXPECT_EQ(mode, restarted->effective_mode());
    restarted->OnPurgePollTick();
    restarted->OnStatisticsTick();
    restarted->OnBreakerTick();
    EXPECT_EQ(mode, restarted->effective_mode());
    // Learnt from the record: no second line.
    EXPECT_EQ(1, TripLines());
  }

  int TripLines() {
    GoogleString out;
    StringWriter writer(&out);
    handler_.Dump(&writer);
    int n = 0;
    for (size_t at = out.find("breaker tripped"); at != GoogleString::npos;
         at = out.find("breaker tripped", at + 1)) {
      ++n;
    }
    return n;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  MockMessageHandler handler_{new NullMutex};
  DaemonHealNotifyLimiter limiter_;
  DaemonHtmlByteBudget budget_;
  Source source_;
  FakeDaemonVolume volume_;
  EpochAbi abi_;
  GoogleString volume_path_;
  DaemonHtmlEngine::Config config_;
};

// Each invariant counter trips the site to its class's mode, in this engine
// at once (the next request already runs it) and in a new engine (a restart
// or a configuration reload) from the record.
TEST_F(DaemonHtmlBreakerEngineTest, HitRecordedTripsToServeVariants) {
  CheckTripsTo(Inv::kHitRecorded, DaemonHtmlMode::kServeVariants);
}

TEST_F(DaemonHtmlBreakerEngineTest, UnexpectedValidateTripsToServeVariants) {
  CheckTripsTo(Inv::kUnexpectedValidate, DaemonHtmlMode::kServeVariants);
}

TEST_F(DaemonHtmlBreakerEngineTest, CredentialedRefusedTripsToReportOnly) {
  CheckTripsTo(Inv::kServedCredentialedRefused, DaemonHtmlMode::kReportOnly);
}

// One captured 200, as a port records it: true when it was recorded at all.
bool CaptureOne(DaemonHtmlEngine* engine, DaemonHtmlPort* port,
                const DaemonHtmlRequestFacts& facts,
                const std::function<void()>& before_finish) {
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(facts, port);
  if (rec == nullptr) return false;
  const DaemonHtmlHeaderLines origin = {{"Content-Type", "text/html"},
                                        {"Cache-Control", "max-age=300"}};
  rec->set_status(200);
  rec->SetOriginHeaders(origin);
  rec->NoteStoreHeaders(origin);
  rec->AddBody("<html><body>hello</body></html>", 31);
  rec->set_body_ended();
  if (before_finish) before_finish();
  rec->Finish(false);
  return true;
}

// The control: with the breaker armed, the same recording stores.
TEST_F(DaemonHtmlBreakerEngineTest, WithNoTripTheRecordingStores) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  ASSERT_TRUE(CaptureOne(engine.get(), &port, Request(false), nullptr));
  EXPECT_GT(abi_.store_classifications, 0);
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_stored")->Get());
}

// A content trip stops storing: a recording started after it only reports.
TEST_F(DaemonHtmlBreakerEngineTest, AContentTripStopsStoring) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  MoveInvariant(engine.get(), Inv::kServedCredentialedRefused);
  InlinePort port;
  ASSERT_TRUE(CaptureOne(engine.get(), &port, Request(false), nullptr));
  EXPECT_GT(abi_.store_classifications, 0);  // classified, for the report
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_stored")->Get());
}

// nginx, a worker idle through a content trip and its re-arm: its next
// request reads a record of another generation, which tells nothing, so it
// answers nothing from the cache; only its tick adopts the re-arm, after the
// purge epoch is read again, and then the entries from before the re-arm
// are fenced.
TEST_F(DaemonHtmlBreakerEngineTest,
       AnIdleWorkerServesNothingBeforeTheReArmFence) {
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  std::unique_ptr<DaemonHtmlEngine> idle = NewEngine();
  idle->set_breaker_peek_before_serve(0);
  MoveInvariant(a.get(), Inv::kServedCredentialedRefused);
  const DaemonHtmlBreakerStatus shown = a->BreakerStatus();
  DaemonHtmlRearmResult result;
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kRearmed, result.outcome);
  timer_.AdvanceMs(1000);
  InlinePort port;
  abi_.mutable_injection()->wants_markdown = 1;
  Verdict(kPsHtmlServeActionServeMarkdown);
  abi_.ResetHtmlCalls();
  for (int i = 0; i < 3; ++i) {
    const DaemonHtmlServeResult r = idle->Serve(Request(true), &port);
    EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, r.kind);
  }
  EXPECT_TRUE(abi_.serve_requests().empty());  // nothing read or judged
  EXPECT_EQ(0, port.emits);
  idle->OnBreakerTick();
  Verdict(kPsHtmlServeActionFallThrough);
  abi_.ResetHtmlCalls();
  idle->Serve(Request(true), &port);
  ASSERT_FALSE(abi_.serve_facts().empty());
  EXPECT_NE(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);
}

// A recording started before a content trip stores nothing when it
// finishes after it.
TEST_F(DaemonHtmlBreakerEngineTest, AStoreInFlightAcrossAContentTripIsRefused) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  ASSERT_TRUE(CaptureOne(engine.get(), &port, Request(false), [&] {
    MoveInvariant(engine.get(), Inv::kServedCredentialedRefused);
  }));
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_stored")->Get());
  for (const InjectedHtmlCall& call : abi_.html_calls()) {
    EXPECT_NE("ps_cache_write_headers_sidecar_site", call.fn);
  }
}

// A second engine sees a trip within one breaker tick, at most 5 s,
// whether CacheFlushPollIntervalSec is 0 or 3600.
TEST_F(DaemonHtmlBreakerEngineTest, ASecondEngineSeesATripWithinFiveSeconds) {
  for (const int64 poll_s : {int64{0}, int64{3600}}) {
    SCOPED_TRACE(
        StrCat("CacheFlushPollIntervalSec ", Integer64ToString(poll_s)));
    volume_path_ = FreshVolumePath();
    std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
    std::unique_ptr<DaemonHtmlEngine> b = NewEngine();
    MoveInvariant(a.get(), Inv::kHitRecorded);
    stats_.Clear();
    EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, b->effective_mode());
    const int64 interval = DaemonHtmlEngine::BreakerTickIntervalMs(poll_s);
    EXPECT_LE(interval, 5000);
    timer_.AdvanceMs(interval - 1);
    EXPECT_FALSE(b->BreakerTickDue(poll_s));
    timer_.AdvanceMs(1);
    ASSERT_TRUE(b->BreakerTickDue(poll_s));
    EXPECT_FALSE(b->BreakerTickDue(poll_s));  // one caller claims it
    b->OnBreakerTick();
    EXPECT_EQ(DaemonHtmlMode::kServeVariants, b->effective_mode());
  }
  EXPECT_EQ(1000, DaemonHtmlEngine::BreakerTickIntervalMs(-5));
  EXPECT_EQ(1000, DaemonHtmlEngine::BreakerTickIntervalMs(0));
  EXPECT_EQ(3000, DaemonHtmlEngine::BreakerTickIntervalMs(3));
  EXPECT_EQ(5000, DaemonHtmlEngine::BreakerTickIntervalMs(5));
  EXPECT_EQ(5000, DaemonHtmlEngine::BreakerTickIntervalMs(3600));
}

// The tick runs while the configured mode stores and serves, whatever the
// trip lowered it to; never for report-only.
TEST_F(DaemonHtmlBreakerEngineTest, TheTickFollowsTheConfiguredMode) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  MoveInvariant(engine.get(), Inv::kServedCredentialedRefused);
  ASSERT_EQ(DaemonHtmlMode::kReportOnly, engine->effective_mode());
  timer_.AdvanceMs(5000);
  EXPECT_TRUE(engine->BreakerTickDue(1));
  config_.mode = DaemonHtmlMode::kReportOnly;
  std::unique_ptr<DaemonHtmlEngine> reporting = NewEngine();
  timer_.AdvanceMs(5000);
  EXPECT_FALSE(reporting->BreakerTickDue(1));
}

// A failed write keeps the engine tripped and lands on a later tick.
TEST_F(DaemonHtmlBreakerEngineTest, AFailedTripWriteLandsOnALaterTick) {
  Faults faults;
  faults.update_failures = 1;
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine(&faults);
  std::unique_ptr<DaemonHtmlEngine> b = NewEngine();
  MoveInvariant(a.get(), Inv::kUnexpectedValidate);
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, a->effective_mode());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_trip_write_failed")->Get());
  b->OnBreakerTick();
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, b->effective_mode());
  a->OnBreakerTick();
  b->OnBreakerTick();
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, b->effective_mode());
  EXPECT_EQ(1, TripLines());
}

// Re-arming a content trip purges the site: every entry stored before the
// re-arm is fenced in this engine at once and in another before it leaves
// report-only; a hit-path re-arm purges nothing.
TEST_F(DaemonHtmlBreakerEngineTest, AContentReArmFencesEveryEarlierEntry) {
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  std::unique_ptr<DaemonHtmlEngine> b = NewEngine();
  MoveInvariant(a.get(), Inv::kServedCredentialedRefused);
  b->OnBreakerTick();
  ASSERT_EQ(DaemonHtmlMode::kReportOnly, b->effective_mode());
  const DaemonHtmlBreakerStatus shown = a->BreakerStatus();
  // A stale console view is refused.
  DaemonHtmlRearmResult result;
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s + 1,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRefused, result.outcome);
  EXPECT_EQ(0, abi_.epoch_writes);
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kRearmed, result.outcome);
  EXPECT_EQ(1, abi_.epoch_writes);
  EXPECT_EQ(static_cast<uint64_t>(kNowMs / 1000), abi_.stored_epoch_);
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, a->effective_mode());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_breaker_rearmed")->Get());
  // The entry (stored before the re-arm) is purged here...
  InlinePort port;
  abi_.ResetHtmlCalls();
  abi_.mutable_injection()->wants_markdown = 1;
  Verdict(kPsHtmlServeActionFallThrough);
  a->Serve(Request(true), &port);
  // The Markdown classification first (a second one, for the page, follows
  // its fall-through).
  ASSERT_FALSE(abi_.serve_facts().empty());
  EXPECT_NE(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);
  // ...and in the other engine as soon as it leaves report-only.
  b->OnBreakerTick();
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, b->effective_mode());
  abi_.ResetHtmlCalls();
  b->Serve(Request(true), &port);
  // The Markdown classification first (a second one, for the page, follows
  // its fall-through).
  ASSERT_FALSE(abi_.serve_facts().empty());
  EXPECT_NE(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);
  // A new store (after the re-arm second) is not fenced.
  timer_.AdvanceMs(2000);
  abi_.mutable_injection()->facts.stored_at =
      static_cast<uint32>(timer_.NowMs() / 1000);
  abi_.ResetHtmlCalls();
  b->Serve(Request(true), &port);
  // The Markdown classification first (a second one, for the page, follows
  // its fall-through).
  ASSERT_FALSE(abi_.serve_facts().empty());
  EXPECT_EQ(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);

  // A hit-path re-arm purges nothing.
  volume_path_ = FreshVolumePath();
  abi_.mutable_injection()->facts.stored_at = 1789999990;
  std::unique_ptr<DaemonHtmlEngine> c = NewEngine();
  MoveInvariant(c.get(), Inv::kHitRecorded);
  const DaemonHtmlBreakerStatus hit = c->BreakerStatus();
  c->RearmBreaker(hit.record.generation, hit.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kRearmed, result.outcome);
  EXPECT_EQ(1, abi_.epoch_writes);
}

// A content re-arm that cannot write the purge keeps the trip.
TEST_F(DaemonHtmlBreakerEngineTest, AContentReArmWithoutAPurgeKeepsTheTrip) {
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  MoveInvariant(a.get(), Inv::kServedCredentialedRefused);
  abi_.mutable_injection()->epoch_write_rc = 2;  // PS_ERR_IO
  const DaemonHtmlBreakerStatus shown = a->BreakerStatus();
  DaemonHtmlRearmResult result;
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kFailed, result.outcome);
  EXPECT_EQ(DaemonHtmlMode::kReportOnly, a->effective_mode());
}

// A re-arm whose epoch write fails logs one warning naming the site and the
// volume; a later failing write logs again only a minute after the line.
TEST_F(DaemonHtmlBreakerEngineTest, AFailedReArmEpochWriteIsLogged) {
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  MoveInvariant(a.get(), Inv::kServedCredentialedRefused);
  Variable* failed = stats_.GetVariable("daemon_html_epoch_write_failed");
  const int64 failed_before = failed->Get();
  auto write_lines = [this] {
    GoogleString out;
    StringWriter writer(&out);
    handler_.Dump(&writer);
    const GoogleString line =
        StrCat("DaemonHtmlCache: purge epoch write failed for site ", kSite,
               " beside ", volume_path_,
               " (fake error); further write failures are "
               "logged at most once a minute");
    int n = 0;
    for (size_t at = out.find(line); at != GoogleString::npos;
         at = out.find(line, at + 1)) {
      ++n;
    }
    return n;
  };
  abi_.mutable_injection()->epoch_write_rc = 2;  // PS_ERR_IO
  DaemonHtmlBreakerStatus shown = a->BreakerStatus();
  DaemonHtmlRearmResult result;
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kFailed, result.outcome);
  EXPECT_EQ(1, failed->Get() - failed_before);
  EXPECT_EQ(1, write_lines());

  // A re-arm that writes the epoch does not lift the limit: the next failing
  // write, a global purge's on the poll tick, is counted but not logged
  // within the minute, and logged again once the minute is over.
  abi_.mutable_injection()->epoch_write_rc = kPsOk;
  shown = a->BreakerStatus();
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  ASSERT_EQ(DaemonHtmlRearmOutcome::kRearmed, result.outcome);
  EXPECT_EQ(1, write_lines());
  abi_.mutable_injection()->epoch_write_rc = 2;
  timer_.AdvanceMs(2000);
  source_.purge_set.UpdateGlobalInvalidationTimestampMs(timer_.NowMs() - 1000);
  a->OnPurgePollTick();
  EXPECT_EQ(2, failed->Get() - failed_before);
  EXPECT_EQ(1, write_lines());
  timer_.AdvanceMs(60 * 1000);
  a->OnPurgePollTick();
  EXPECT_EQ(3, failed->Get() - failed_before);
  EXPECT_EQ(2, write_lines());
}

// With no volume path the breaker still trips and re-arms, in memory.
TEST_F(DaemonHtmlBreakerEngineTest, WithoutAVolumePathTheRecordIsInMemory) {
  volume_path_.clear();
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  EXPECT_FALSE(a->BreakerStatus().persisted);
  MoveInvariant(a.get(), Inv::kHitRecorded);
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, a->effective_mode());
  const DaemonHtmlBreakerStatus shown = a->BreakerStatus();
  DaemonHtmlRearmResult result;
  a->RearmBreaker(shown.record.generation, shown.record.trip_time_s,
                  [&](const DaemonHtmlRearmResult& r) { result = r; });
  EXPECT_EQ(DaemonHtmlRearmOutcome::kRearmed, result.outcome);
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, a->effective_mode());
}

// A trip made between a split serve's PrepareServe and FinishServe is
// honoured at the emit.
TEST_F(DaemonHtmlBreakerEngineTest, ATripDuringASplitServeIsHonouredAtTheEmit) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  abi_.mutable_injection()->wants_markdown = 1;
  Verdict(kPsHtmlServeActionServeMarkdown);
  InlinePort port;
  DaemonHtmlEngine::PendingServe pending =
      engine->PrepareServe(Request(true), &port);
  ASSERT_TRUE(pending.needs_read());
  pending.Read();
  // Another request trips the content class meanwhile.
  DaemonHtmlBreaker* breaker = engine->breaker();
  ASSERT_TRUE(breaker->NoteInvariant(Inv::kHitForbiddenHeader));
  breaker->FlushPending();
  const DaemonHtmlServeResult result = engine->FinishServe(std::move(pending));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  EXPECT_EQ(0, port.emits);
}

// nginx: the tick runs on the runner, so the serve decision reads the
// record itself, without waiting, once the last read is a tick old: a worker
// that saw no request since another one tripped the site never answers its
// next request from the cache.  Only raises; a read that tells nothing
// answers nothing from the cache.
TEST_F(DaemonHtmlBreakerEngineTest, APeekBeforeTheServeDecisionRaisesTheTrip) {
  Faults faults;
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  std::unique_ptr<DaemonHtmlEngine> b = NewEngine(&faults);
  b->set_breaker_peek_before_serve(0);
  InlinePort port;
  abi_.mutable_injection()->wants_markdown = 1;
  Verdict(kPsHtmlServeActionFallThrough);
  // Fresh at creation: decided without a read.
  abi_.ResetHtmlCalls();
  b->Serve(Request(true), &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
  MoveInvariant(a.get(), Inv::kServedCredentialedRefused);
  // Within one tick of its last read: the old state still decides.
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, b->effective_mode());
  // A tick later (1 s with CacheFlushPollIntervalSec 0), and no tick ran:
  // the next request is decided after the peek, and answers nothing.
  timer_.AdvanceMs(1000);
  abi_.ResetHtmlCalls();
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            b->Serve(Request(true), &port).kind);
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_EQ(DaemonHtmlMode::kReportOnly, b->effective_mode());

  // A lock held at the peek: that request is not answered from the cache,
  // and nothing is learnt.
  volume_path_ = FreshVolumePath();
  Faults busy;
  std::unique_ptr<DaemonHtmlEngine> c = NewEngine(&busy);
  c->set_breaker_peek_before_serve(3600);
  timer_.AdvanceMs(5000);
  busy.try_busy = true;
  abi_.ResetHtmlCalls();
  const DaemonHtmlServeResult r = c->Serve(Request(true), &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, r.kind);
  EXPECT_EQ("mode", r.reason);
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, c->effective_mode());
  // The lock free again: read, and decided on it.
  busy.try_busy = false;
  abi_.ResetHtmlCalls();
  c->Serve(Request(true), &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
  // The port's tick path read it first (as nginx does before it posts the
  // tick to its runner): the serve decision finds it fresh, so a record the
  // runner holds at that moment does not turn the request away.
  timer_.AdvanceMs(5000);
  busy.try_busy = false;
  EXPECT_TRUE(c->RefreshBreakerBeforeServe());
  busy.try_busy = true;
  abi_.ResetHtmlCalls();
  c->Serve(Request(true), &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
  busy.try_busy = false;
  // Off (the default): never read before a serve.
  std::unique_ptr<DaemonHtmlEngine> d = NewEngine(&busy);
  busy.try_busy = true;
  timer_.AdvanceMs(10000);
  abi_.ResetHtmlCalls();
  d->Serve(Request(true), &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
}

#ifndef _WIN32

// The poll-interval rows across two real processes: the second process
// sees the trip at its first breaker tick, at most 5 s later, with
// CacheFlushPollIntervalSec 0 and 3600.
TEST_F(DaemonHtmlBreakerEngineTest, ASecondProcessSeesATripWithinFiveSeconds) {
  for (const int64 poll_s : {int64{0}, int64{3600}}) {
    SCOPED_TRACE(
        StrCat("CacheFlushPollIntervalSec ", Integer64ToString(poll_s)));
    volume_path_ = FreshVolumePath();
    std::unique_ptr<DaemonHtmlEngine> b = NewEngine();
    int go[2];
    ASSERT_EQ(0, ::pipe(go));
    const pid_t child = ::fork();
    if (child == 0) {
      char c = 0;
      if (::read(go[0], &c, 1) != 1) ::_exit(10);
      if (b->effective_mode() != DaemonHtmlMode::kServeCachedHtml) ::_exit(11);
      const int64 interval = DaemonHtmlEngine::BreakerTickIntervalMs(poll_s);
      if (interval > 5000) ::_exit(12);
      timer_.AdvanceMs(interval - 1);
      if (b->BreakerTickDue(poll_s)) ::_exit(15);  // not due 1 ms early
      timer_.AdvanceMs(1);
      if (!b->BreakerTickDue(poll_s)) ::_exit(13);
      b->OnBreakerTick();
      // Capped to serve-variants: below serve-cached-html, still serving.
      const DaemonHtmlMode m = b->effective_mode();
      ::_exit(m >= DaemonHtmlMode::kServeVariants &&
                      m < DaemonHtmlMode::kServeCachedHtml
                  ? 0
                  : 14);
    }
    ASSERT_GT(child, 0);
    std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
    MoveInvariant(a.get(), Inv::kHitRecorded);
    stats_.Clear();
    ASSERT_EQ(1, ::write(go[1], "g", 1));
    int status = 0;
    ASSERT_EQ(child, ::waitpid(child, &status, 0));
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(0, WEXITSTATUS(status));
    ::close(go[0]);
    ::close(go[1]);
  }
}

#endif  // !_WIN32

}  // namespace
}  // namespace net_instaweb

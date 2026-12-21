// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_fence.h"

#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/fake_daemon_volume.h"

namespace net_instaweb {

namespace {

const int64 kNowMs = 2000 * Timer::kSecondMs;
const char kSiteA[] =
    "2007f4b98af3e43f6c81272c8606ea77a35978dd7a5c0ee623f15036edac5831";
const char kSiteB[] =
    "aa0942729434a062e91650377ed9ccf92bd3d92dc590bbb9b3ee5210ddcd4542";
const char kSiteC[] =
    "0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f0f";

// The purge state another process's purge reaches this one through.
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

// The removals a fence asks for, with the answer set per site, and its
// reads and writes of the purge time.
class RemoveAbi : public FakeDaemonVolume {
 public:
  int CacheRemoveSite(void* cache, const char* url, const char* hostname,
                      const char* scheme, const char* site) const override {
    removals.push_back(StrCat(scheme, " ", hostname, " ", url, " ", site));
    auto rc = rc_by_site.find(site);
    return rc == rc_by_site.end() ? kPsErrNotFound : rc->second;
  }
  int CacheReadSitePurgeEpoch(void* cache, const char* site,
                              uint64_t* out) const override {
    reads.push_back(site);
    if (read_rc != kPsOk) return read_rc;
    return FakeDaemonVolume::CacheReadSitePurgeEpoch(cache, site, out);
  }
  int CacheWriteSitePurgeEpoch(void* cache, const char* site,
                               uint64_t epoch_s) const override {
    writes.push_back(StrCat(site, " ", Integer64ToString(epoch_s)));
    if (write_rc != kPsOk) return write_rc;
    return FakeDaemonVolume::CacheWriteSitePurgeEpoch(cache, site, epoch_s);
  }
  // The purge time stored for `site`, or 0.
  uint64_t Epoch(const char* site) const {
    uint64_t epoch_s = 0;
    FakeDaemonVolume::CacheReadSitePurgeEpoch(nullptr, site, &epoch_s);
    return epoch_s;
  }
  mutable std::vector<GoogleString> removals;
  mutable std::vector<GoogleString> reads;
  mutable std::vector<GoogleString> writes;
  std::map<GoogleString, int> rc_by_site;
  int read_rc = kPsOk;
  int write_rc = kPsOk;
};

class DaemonFilePurgeFenceTest : public testing::Test {
 protected:
  DaemonFilePurgeFenceTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, kNowMs),
        stats_(thread_system_.get()) {
    RewriteStats::InitStats(&stats_);
  }

  // A fence whose refreshes are queued in posted_ (run with RunPosted).
  std::unique_ptr<DaemonFilePurgeFence> NewFence(
      std::vector<GoogleString> sites, bool with_cache = true,
      Source** source_out = nullptr) {
    has_cache_ = with_cache;
    DaemonFilePurgeFence::Deps deps;
    deps.abi = &abi_;
    deps.cache_source = [this]() -> void* {
      return has_cache_ ? &volume_token_ : nullptr;
    };
    deps.sites = std::move(sites);
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.statistics = &stats_;
    deps.post_refresh = [this](DaemonFilePurgeFence*,
                               std::function<void()> work) {
      posted_.push_back(std::move(work));
      return true;
    };
    auto source = std::make_unique<Source>();
    if (source_out != nullptr) *source_out = source.get();
    return std::make_unique<DaemonFilePurgeFence>(std::move(deps),
                                                  std::move(source));
  }

  // Runs the refreshes posted so far; returns how many there were.
  int RunPosted() {
    std::vector<std::function<void()>> posted;
    posted.swap(posted_);
    for (const auto& work : posted) work();
    return static_cast<int>(posted.size());
  }

  // A request for each of the fence's sites, and the refresh it posts: the
  // fence has read every site's purge time.
  void ReadEpochs(DaemonFilePurgeFence* fence) {
    for (const GoogleString& site : fence->sites()) {
      fence->Covers(site, "http", "warm.test", "/", 0);
    }
    RunPosted();
  }

  int64 ReadFailures() {
    return stats_.GetVariable(DaemonFilePurgeFence::kEpochReadFailed)->Get();
  }

  static DaemonHtmlPurgeOutcome Purge(DaemonFilePurgeFence* fence,
                                      StringPiece url, bool global = false,
                                      GoogleString* reason = nullptr) {
    bool done = false;
    DaemonHtmlPurgeOutcome outcome = DaemonHtmlPurgeOutcome::kNotCleared;
    fence->OnAdminPurge(url, global, kNowMs,
                        [&](DaemonHtmlPurgeOutcome o, const GoogleString& r) {
                          done = true;
                          outcome = o;
                          if (reason != nullptr) *reason = r;
                        });
    EXPECT_TRUE(done) << url;
    return outcome;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  MockMessageHandler handler_{new NullMutex};
  RemoveAbi abi_;
  int volume_token_ = 0;
  bool has_cache_ = true;
  std::vector<std::function<void()>> posted_;
};

TEST_F(DaemonFilePurgeFenceTest, SplitsAUrlAsTheFileEntriesAreKeyed) {
  GoogleString scheme, host, path;
  ASSERT_TRUE(DaemonFilePurgeFence::SplitPurgeUrl(
      "http://WWW.Example.TEST:80/a/b.css?v=1#top", &scheme, &host, &path));
  EXPECT_EQ("http", scheme);
  EXPECT_EQ("www.example.test", host);
  EXPECT_EQ("/a/b.css?v=1", path);
  ASSERT_TRUE(DaemonFilePurgeFence::SplitPurgeUrl("https://a.test:8443",
                                                  &scheme, &host, &path));
  EXPECT_EQ("a.test:8443", host);
  EXPECT_EQ("/", path);
  EXPECT_FALSE(
      DaemonFilePurgeFence::SplitPurgeUrl("/a/b.css", &scheme, &host, &path));
}

TEST_F(DaemonFilePurgeFenceTest, AUrlPurgeCoversOnlyThatUrlAtOrBeforeIt) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  ReadEpochs(fence.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  fence->NoteUrlPurge("http://A.test/x.css", kNowMs);
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test:80", "/x.css", now_s - 60));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s + 1));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/y.css", now_s));
  EXPECT_FALSE(fence->Covers(kSiteA, "https", "a.test", "/x.css", now_s));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test:8080", "/x.css", now_s));
}

// A fragment names no other entry: the purge covers the URL without it.
TEST_F(DaemonFilePurgeFenceTest, AFragmentIsDroppedFromThePurge) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  ReadEpochs(fence.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  Purge(fence.get(), "http://a.test/x.css?v=1#top");
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css?v=1", now_s));
  EXPECT_EQ(
      std::vector<GoogleString>({StrCat("http a.test /x.css?v=1 ", kSiteA)}),
      abi_.removals);
}

// Another process sees a URL purge with a fragment only through the keys
// the admin purge put in the purge set, and is fenced by them.
TEST_F(DaemonFilePurgeFenceTest, APeerIsFencedByAPurgeWithAFragment) {
  Source* source = nullptr;
  std::unique_ptr<DaemonFilePurgeFence> peer =
      NewFence({kSiteA}, true, &source);
  ReadEpochs(peer.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  for (const GoogleString& key :
       DaemonHtmlPurgeKeys("http://A.test:8080/x.css?v=1#top")) {
    source->purge_set.Put(key, kNowMs);
  }
  EXPECT_TRUE(peer->Covers(kSiteA, "http", "a.test:8080", "/x.css?v=1", now_s));
  EXPECT_FALSE(
      peer->Covers(kSiteA, "http", "a.test:8080", "/x.css?v=1", now_s + 1));
  EXPECT_FALSE(peer->Covers(kSiteA, "http", "a.test:8080", "/x.css", now_s));
}

TEST_F(DaemonFilePurgeFenceTest, AnotherProcesssPurgeIsSeenThroughThePurgeSet) {
  Source* source = nullptr;
  std::unique_ptr<DaemonFilePurgeFence> fence =
      NewFence({kSiteA}, true, &source);
  ReadEpochs(fence.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  // The purge set keeps its times moving forward: the global purge first.
  source->purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 10000);
  source->purge_set.Put("http://a.test:8080/x.css", kNowMs);
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test:8080", "/x.css", now_s));
  EXPECT_FALSE(
      fence->Covers(kSiteA, "http", "a.test:8080", "/x.css", now_s + 1));
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "b.test", "/y.css", now_s - 10));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "b.test", "/y.css", now_s - 9));
}

// With no HTML cache engine acting on the server, a purge of everything
// writes the purge time beside the volume for the fence's own site.
TEST_F(DaemonFilePurgeFenceTest, APurgeOfEverythingWritesThePurgeTime) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  ReadEpochs(fence.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  // A purge time later than now is written as now.
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            Purge(fence.get(), "http://a.test/*", true));
  EXPECT_TRUE(abi_.removals.empty());
  EXPECT_EQ(std::vector<GoogleString>(
                {StrCat(kSiteA, " ", Integer64ToString(now_s))}),
            abi_.writes);
  EXPECT_EQ(now_s, abi_.Epoch(kSiteA));
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "b.test", "/y.css", now_s));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "b.test", "/y.css", now_s + 1));
}

TEST_F(DaemonFilePurgeFenceTest, AFailedPurgeTimeWriteIsFailedWithAReason) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  abi_.write_rc = kPsErrNoSpace;
  GoogleString reason;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kFailed,
            Purge(fence.get(), "http://a.test/*", true, &reason));
  EXPECT_EQ("the optimizer cache's purge time could not be written", reason);
  // Still covered in this process.
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  abi_.write_rc = kPsOk;
  ReadEpochs(fence.get());
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "b.test", "/y.css", now_s));
}

TEST_F(DaemonFilePurgeFenceTest, APurgeOfEverythingWithNoHandleIsNotCleared) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA}, false);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            Purge(fence.get(), "http://a.test/*", true));
  EXPECT_TRUE(abi_.writes.empty());
}

// Three servers on one cache path, none with an HTML cache engine: each
// writes the purge time of its own site, once.
TEST_F(DaemonFilePurgeFenceTest, EverySiteOnThePathWritesItsOwnPurgeTime) {
  std::unique_ptr<DaemonFilePurgeFence> a = NewFence({kSiteA});
  std::unique_ptr<DaemonFilePurgeFence> b = NewFence({kSiteB});
  std::unique_ptr<DaemonFilePurgeFence> c = NewFence({kSiteC});
  DaemonHtmlPurgeOutcome reply = DaemonHtmlPurgeOutcome::kNotCleared;
  for (DaemonFilePurgeFence* fence : {a.get(), b.get(), c.get()}) {
    reply = CombineDaemonHtmlPurgeOutcomes(
        reply, Purge(fence, "http://a.test/*", true));
  }
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared, reply);
  const GoogleString now = Integer64ToString(kNowMs / Timer::kSecondMs);
  EXPECT_EQ(std::vector<GoogleString>({StrCat(kSiteA, " ", now),
                                       StrCat(kSiteB, " ", now),
                                       StrCat(kSiteC, " ", now)}),
            abi_.writes);
}

// Every fence on the cache path removes, whatever host the URL names, under
// its own site and with the host and port as the URL gives them.
TEST_F(DaemonFilePurgeFenceTest, EverySiteOnThePathRemovesTheUrl) {
  std::unique_ptr<DaemonFilePurgeFence> a = NewFence({kSiteA});
  std::unique_ptr<DaemonFilePurgeFence> b = NewFence({kSiteB});
  std::unique_ptr<DaemonFilePurgeFence> c = NewFence({kSiteC});
  const char kUrl[] = "http://a.test:8080/x.css?v=2";

  DaemonHtmlPurgeOutcome reply = DaemonHtmlPurgeOutcome::kNotCleared;
  for (DaemonFilePurgeFence* fence : {a.get(), b.get(), c.get()}) {
    reply = CombineDaemonHtmlPurgeOutcomes(reply, Purge(fence, kUrl));
  }
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNoneStored, reply);
  EXPECT_EQ(std::vector<GoogleString>(
                {StrCat("http a.test:8080 /x.css?v=2 ", kSiteA),
                 StrCat("http a.test:8080 /x.css?v=2 ", kSiteB),
                 StrCat("http a.test:8080 /x.css?v=2 ", kSiteC)}),
            abi_.removals);

  abi_.removals.clear();
  abi_.rc_by_site[kSiteB] = kPsOk;
  reply = DaemonHtmlPurgeOutcome::kNotCleared;
  for (DaemonFilePurgeFence* fence : {a.get(), b.get(), c.get()}) {
    reply = CombineDaemonHtmlPurgeOutcomes(reply, Purge(fence, kUrl));
  }
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared, reply);
  EXPECT_EQ(3u, abi_.removals.size());
}

TEST_F(DaemonFilePurgeFenceTest, AFailedRemovalIsFailedWithAReason) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  abi_.rc_by_site[kSiteA] = kPsErrInvalidArg;
  GoogleString reason;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kFailed,
            Purge(fence.get(), "http://a.test/x.css", false, &reason));
  EXPECT_FALSE(reason.empty());
}

// A configuration several server records share removes under each of their
// sites.
TEST_F(DaemonFilePurgeFenceTest, ASharedConfigurationRemovesUnderEachSite) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA, kSiteB});
  abi_.rc_by_site[kSiteB] = kPsOk;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            Purge(fence.get(), "http://b.test/x.css"));
  EXPECT_EQ(std::vector<GoogleString>({StrCat("http b.test /x.css ", kSiteA),
                                       StrCat("http b.test /x.css ", kSiteB)}),
            abi_.removals);
}

TEST_F(DaemonFilePurgeFenceTest, NoHandleIsNotClearedButStillFenced) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA}, false);
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            Purge(fence.get(), "http://a.test/x.css"));
  EXPECT_TRUE(abi_.removals.empty());
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
}

TEST_F(DaemonFilePurgeFenceTest, NoFenceWithoutALibraryOrASite) {
  EXPECT_EQ(nullptr, NewDaemonFilePurgeFenceForServer(
                         nullptr, false, nullptr, nullptr, {kSiteA}, &timer_,
                         nullptr, nullptr, nullptr));
}

// ---------------------------------------------------------------------------
// The purge time beside the volume, as the fence reads it.
// ---------------------------------------------------------------------------

TEST_F(DaemonFilePurgeFenceTest, AnUnreadSiteIsCoveredEntirely) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 later_s = static_cast<uint32>(kNowMs / Timer::kSecondMs) + 100;
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", later_s));
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(std::vector<GoogleString>({kSiteA}), abi_.reads);
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", later_s));
}

// The read a serving process asks for at start: every site is read before
// any request, so the first request is neither fenced nor posts a read.
TEST_F(DaemonFilePurgeFenceTest,
       AReadAskedForAtStartLiftsTheFenceForEverySite) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA, kSiteB});
  const uint32 later_s = static_cast<uint32>(kNowMs / Timer::kSecondMs) + 100;
  fence->RequestRead();
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(std::vector<GoogleString>({kSiteA, kSiteB}), abi_.reads);
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", later_s));
  EXPECT_FALSE(fence->Covers(kSiteB, "http", "b.test", "/x.css", later_s));
  EXPECT_EQ(0, RunPosted());
}

// Asked for at start with no handle yet: nothing is read, and the sites stay
// covered until a request asks again after the interval.
TEST_F(DaemonFilePurgeFenceTest, AReadAskedForAtStartWithNoHandleReadsNothing) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA}, false);
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  fence->RequestRead();
  EXPECT_EQ(1, RunPosted());
  EXPECT_TRUE(abi_.reads.empty());
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
}

// A process whose volume handle is opened on first use opens it just before
// the start read: the handle appears after the read was asked for without
// one, and every site is read in that same refresh, not a read interval
// later.
TEST_F(DaemonFilePurgeFenceTest, AHandleOpenedBeforeTheStartReadIsReadAtOnce) {
  std::unique_ptr<DaemonFilePurgeFence> fence =
      NewFence({kSiteA, kSiteB}, false);
  const uint32 later_s = static_cast<uint32>(kNowMs / Timer::kSecondMs) + 100;
  int opens = 0;
  fence->RequestRead([this, &opens] {
    ++opens;
    has_cache_ = true;
  });
  EXPECT_EQ(0, opens);
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(1, opens);
  EXPECT_EQ(std::vector<GoogleString>({kSiteA, kSiteB}), abi_.reads);
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", later_s));
  EXPECT_FALSE(fence->Covers(kSiteB, "http", "b.test", "/x.css", later_s));
  EXPECT_EQ(0, RunPosted());
}

// A refresh a request already queued runs as queued: the start read adds
// nothing to it, and runs nothing before it.
TEST_F(DaemonFilePurgeFenceTest, AStartReadBehindAQueuedRefreshRunsNothing) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA, kSiteB});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s);
  int opens = 0;
  fence->RequestRead([&opens] { ++opens; });
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(0, opens);
  // Both sites were asked for by then, and both are read.
  EXPECT_EQ(std::vector<GoogleString>({kSiteA, kSiteB}), abi_.reads);
}

// A site that is not one of the fence's is asked of the purges only.
TEST_F(DaemonFilePurgeFenceTest, AnotherSiteIsAskedOfThePurgesOnly) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_FALSE(fence->Covers(kSiteC, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(0, RunPosted());
}

TEST_F(DaemonFilePurgeFenceTest, NoReadBeforeAHandleExists) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA}, false);
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(1, RunPosted());
  EXPECT_TRUE(abi_.reads.empty());
  // Not asked again before the interval is over, handle or not.
  has_cache_ = true;
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(0, RunPosted());
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(std::vector<GoogleString>({kSiteA}), abi_.reads);
}

TEST_F(DaemonFilePurgeFenceTest, OneReadPerIntervalHoweverManyRequests) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  for (int i = 0; i < 100; ++i) {
    fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s);
  }
  // One refresh posted while one is queued, and one read.
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(1u, abi_.reads.size());
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs - 1);
  for (int i = 0; i < 100; ++i) {
    fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s);
  }
  EXPECT_EQ(0, RunPosted());
  timer_.AdvanceMs(1);
  for (int i = 0; i < 100; ++i) {
    fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s);
  }
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(2u, abi_.reads.size());
  // No request in the next interval: nothing is read.
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  fence->Refresh();
  EXPECT_EQ(2u, abi_.reads.size());
}

// A configuration several server records share reads the purge time of
// each site that had a request, and of no other.
TEST_F(DaemonFilePurgeFenceTest, OnlyASiteWithARequestIsRead) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA, kSiteB});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  abi_.CacheWriteSitePurgeEpoch(nullptr, kSiteA, now_s - 10);
  fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s);
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(std::vector<GoogleString>({kSiteA}), abi_.reads);
  // Each site keeps its own purge time; the unread one covers everything.
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s - 10));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s - 9));
  EXPECT_TRUE(fence->Covers(kSiteB, "http", "b.test", "/x.css", now_s));
  EXPECT_EQ(1, RunPosted());
  EXPECT_EQ(std::vector<GoogleString>({kSiteA, kSiteB}), abi_.reads);
  EXPECT_FALSE(fence->Covers(kSiteB, "http", "b.test", "/x.css", now_s - 9));
}

// The compare is the HTML cache's: an entry stored at the purge time, or
// before, is covered, one stored a second later is not.
TEST_F(DaemonFilePurgeFenceTest, ThePurgeTimeCoversAtAndBelow) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 purge_s = 1500;
  abi_.CacheWriteSitePurgeEpoch(nullptr, kSiteA, purge_s);
  ReadEpochs(fence.get());
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", purge_s - 1));
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", purge_s));
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", purge_s + 1));
}

TEST_F(DaemonFilePurgeFenceTest, AFailedReadFencesUntilAGoodReadLiftsIt) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  ReadEpochs(fence.get());
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));

  abi_.read_rc = kPsErrNoSpace;
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_TRUE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(1, ReadFailures());
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));

  // Still failing: counted every time, logged once a minute at most.
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_EQ(2, ReadFailures());
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochFailureLogIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_EQ(3, ReadFailures());
  EXPECT_EQ(2, handler_.MessagesOfType(kWarning));

  abi_.read_rc = kPsOk;
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(3, ReadFailures());
}

// A purge of everything another process made reaches this one through the
// purge set; the refresh writes its purge time once, and again for a newer
// one.
// A closed fence posts no refresh, however due its sites are, and still
// answers from what it read.
TEST_F(DaemonFilePurgeFenceTest, AClosedFencePostsNoRefresh) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  ReadEpochs(fence.get());
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  fence->Close();
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  EXPECT_FALSE(fence->Covers(kSiteA, "http", "a.test", "/x.css", now_s));
  EXPECT_EQ(0, RunPosted());
  EXPECT_EQ(1u, abi_.reads.size());
}

TEST_F(DaemonFilePurgeFenceTest, ThePurgeTimeIsWrittenOncePerPurgeSeen) {
  Source* source = nullptr;
  std::unique_ptr<DaemonFilePurgeFence> fence =
      NewFence({kSiteA}, true, &source);
  source->purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 5000);
  ReadEpochs(fence.get());
  const GoogleString first = StrCat(kSiteA, " ", Integer64ToString(1995));
  EXPECT_EQ(std::vector<GoogleString>({first}), abi_.writes);

  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_EQ(std::vector<GoogleString>({first}), abi_.writes);

  source->purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs + 5000);
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_EQ(std::vector<GoogleString>(
                {first, StrCat(kSiteA, " ", Integer64ToString(2005))}),
            abi_.writes);
}

// A purge of everything this process made and wrote is not written again.
TEST_F(DaemonFilePurgeFenceTest, ItsOwnPurgeIsNotWrittenAgain) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  ReadEpochs(fence.get());
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            Purge(fence.get(), "http://a.test/*", true));
  timer_.AdvanceMs(DaemonFilePurgeFence::kEpochReadIntervalMs);
  ReadEpochs(fence.get());
  EXPECT_EQ(1u, abi_.writes.size());
}

}  // namespace

}  // namespace net_instaweb

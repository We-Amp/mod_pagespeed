// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_fence.h"

#include <map>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "test/pagespeed/kernel/base/gtest.h"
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

// The removals a fence asks for, with the answer set per site.
class RemoveAbi : public FakeDaemonVolume {
 public:
  int CacheRemoveSite(void* cache, const char* url, const char* hostname,
                      const char* scheme, const char* site) const override {
    removals.push_back(StrCat(scheme, " ", hostname, " ", url, " ", site));
    auto rc = rc_by_site.find(site);
    return rc == rc_by_site.end() ? kPsErrNotFound : rc->second;
  }
  mutable std::vector<GoogleString> removals;
  std::map<GoogleString, int> rc_by_site;
};

class DaemonFilePurgeFenceTest : public testing::Test {
 protected:
  DaemonFilePurgeFenceTest() : timer_(new NullMutex, kNowMs) {}

  std::unique_ptr<DaemonFilePurgeFence> NewFence(
      std::vector<GoogleString> sites, bool with_cache = true,
      Source** source_out = nullptr) {
    DaemonFilePurgeFence::Deps deps;
    deps.abi = &abi_;
    deps.cache_source = [this, with_cache]() -> void* {
      return with_cache ? &volume_token_ : nullptr;
    };
    deps.sites = std::move(sites);
    deps.timer = &timer_;
    auto source = std::make_unique<Source>();
    if (source_out != nullptr) *source_out = source.get();
    return std::make_unique<DaemonFilePurgeFence>(std::move(deps),
                                                  std::move(source));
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

  MockTimer timer_;
  RemoveAbi abi_;
  int volume_token_ = 0;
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
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_FALSE(fence->Covers("http", "a.test", "/x.css", now_s));
  fence->NoteUrlPurge("http://A.test/x.css", kNowMs);
  EXPECT_TRUE(fence->Covers("http", "a.test", "/x.css", now_s));
  EXPECT_TRUE(fence->Covers("http", "a.test:80", "/x.css", now_s - 60));
  EXPECT_FALSE(fence->Covers("http", "a.test", "/x.css", now_s + 1));
  EXPECT_FALSE(fence->Covers("http", "a.test", "/y.css", now_s));
  EXPECT_FALSE(fence->Covers("https", "a.test", "/x.css", now_s));
  EXPECT_FALSE(fence->Covers("http", "a.test:8080", "/x.css", now_s));
}

TEST_F(DaemonFilePurgeFenceTest, AnotherProcesssPurgeIsSeenThroughThePurgeSet) {
  Source* source = nullptr;
  std::unique_ptr<DaemonFilePurgeFence> fence =
      NewFence({kSiteA}, true, &source);
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  // The purge set keeps its times moving forward: the global purge first.
  source->purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 10000);
  source->purge_set.Put("http://a.test:8080/x.css", kNowMs);
  EXPECT_TRUE(fence->Covers("http", "a.test:8080", "/x.css", now_s));
  EXPECT_FALSE(fence->Covers("http", "a.test:8080", "/x.css", now_s + 1));
  EXPECT_TRUE(fence->Covers("http", "b.test", "/y.css", now_s - 10));
  EXPECT_FALSE(fence->Covers("http", "b.test", "/y.css", now_s - 9));
}

TEST_F(DaemonFilePurgeFenceTest, APurgeOfEverythingIsNotedAndNotCleared) {
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence({kSiteA});
  const uint32 now_s = static_cast<uint32>(kNowMs / Timer::kSecondMs);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            Purge(fence.get(), "http://a.test/*", true));
  EXPECT_TRUE(abi_.removals.empty());
  EXPECT_TRUE(fence->Covers("http", "b.test", "/y.css", now_s));
  EXPECT_FALSE(fence->Covers("http", "b.test", "/y.css", now_s + 1));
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
  EXPECT_TRUE(fence->Covers("http", "a.test", "/x.css", now_s));
}

TEST_F(DaemonFilePurgeFenceTest, NoFenceWithoutALibraryOrASite) {
  EXPECT_EQ(nullptr, NewDaemonFilePurgeFenceForServer(
                         nullptr, false, nullptr, nullptr, {kSiteA}, &timer_,
                         nullptr, nullptr));
}

}  // namespace

}  // namespace net_instaweb

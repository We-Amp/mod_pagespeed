// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// Unit tests of the HTML cache engine's own pieces that the conformance rows
// do not reach one by one: the purge-key normalisation, the purge oracle's
// fail-closed epoch and its clamp, and the byte budget under contention.
// The rows themselves run in daemon_html_conformance_test.cc.

#include "pagespeed/system/daemon_html_engine.h"

#ifndef _WIN32
#include <unistd.h>
#endif

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "openssl/sha.h"
#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_file_purge_fence.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "pagespeed/system/daemon_html_serve_gaps.h"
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

class Source : public DaemonHtmlPurgeSource {
 public:
  bool IsUrlValidIgnoringGlobal(const GoogleString& url,
                                int64 time_ms) const override {
    return purge_set.IsValidIgnoringGlobal(url, time_ms);
  }
  int64 GlobalInvalidationTimestampMs() const override {
    return purge_set.global_invalidation_timestamp_ms();
  }
  bool FlushFileMtimeMs(int64* mtime_ms) const override {
    if (flush_ms < 0) return false;
    *mtime_ms = flush_ms;
    return true;
  }
  PurgeSet purge_set{1 << 16};
  int64 flush_ms = -1;
};

TEST(DaemonHtmlPurgeKeysTest, NormalisedFormOnlyWhenItDiffers) {
  EXPECT_EQ(std::vector<GoogleString>({"https://www.example.test/page"}),
            DaemonHtmlPurgeKeys("https://www.example.test/page"));
  EXPECT_EQ(std::vector<GoogleString>({"https://WWW.Example.Test:443/Page",
                                       "https://www.example.test/Page"}),
            DaemonHtmlPurgeKeys("https://WWW.Example.Test:443/Page"));
  EXPECT_EQ("http://example.test/a?Q=1",
            DaemonHtmlNormalizePurgeUrl("http://Example.TEST:80/a?Q=1"));
  // A non-default port stays; so does the other scheme's default.
  EXPECT_EQ("https://example.test:80/a",
            DaemonHtmlNormalizePurgeUrl("https://example.test:80/a"));
  EXPECT_EQ("http://example.test:8080",
            DaemonHtmlNormalizePurgeUrl("http://Example.test:8080"));
  // A fragment: also the normalised form without it.
  EXPECT_EQ(std::vector<GoogleString>(
                {"https://a.test/x.css#f", "https://a.test/x.css"}),
            DaemonHtmlPurgeKeys("https://a.test/x.css#f"));
  EXPECT_EQ(std::vector<GoogleString>({"https://A.test:443/x.css#f",
                                       "https://a.test/x.css#f",
                                       "https://a.test/x.css"}),
            DaemonHtmlPurgeKeys("https://A.test:443/x.css#f"));
  // Not an http(s) URL: only itself.
  EXPECT_EQ(std::vector<GoogleString>({"/relative/Path"}),
            DaemonHtmlPurgeKeys("/relative/Path"));
}

TEST(DaemonHtmlPurgeOracleTest, AFailedEpochReadFencesTheWholeSite) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  EXPECT_FALSE(oracle.Purged("https://a.test/", 1790000000));
  oracle.SetSiteEpoch(false, 0);
  EXPECT_TRUE(oracle.Purged("https://a.test/", 1790000000));
  EXPECT_TRUE(oracle.Purged("https://b.test/", 4000000000u));
  oracle.SetSiteEpoch(true, 1789999990);
  EXPECT_FALSE(oracle.Purged("https://a.test/", 1790000000));
  EXPECT_TRUE(oracle.Purged("https://a.test/", 1789999990));
  // A later successful read never lowers the epoch.
  oracle.SetSiteEpoch(true, 10);
  EXPECT_TRUE(oracle.Purged("https://a.test/", 1789999990));
}

// Pages from before the server knew which files they name with a hash.
TEST(DaemonHtmlPurgeOracleTest, NothingFromBeforeTheFloorIsUsed) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  const uint32 now_s = static_cast<uint32>(kNowMs / 1000);
  EXPECT_FALSE(oracle.Purged("https://a.test/", now_s - 10));
  oracle.RaiseFloor(kNowMs - 10000);
  EXPECT_TRUE(oracle.Purged("https://a.test/", now_s - 10));
  EXPECT_FALSE(oracle.Purged("https://a.test/", now_s - 9));
  // A floor set by a clock that was ahead does not reach into the future.
  oracle.RaiseFloor(kNowMs + 1000000);
  EXPECT_TRUE(oracle.Purged("https://a.test/", now_s));
  EXPECT_FALSE(oracle.Purged("https://a.test/", now_s + 1));
}

// A URL purge the bounded map had to forget still fences everything stored
// at or before it, whatever its URL, and nothing newer.
TEST(DaemonHtmlPurgeOracleTest, AForgottenUrlPurgeStillFences) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  const uint32 before_s = static_cast<uint32>(kNowMs / 1000 - 100);
  oracle.NoteUrlPurge("https://a.test/first", kNowMs - 50000);
  for (size_t i = 0; i < DaemonHtmlPurgeOracle::kLocalUrlPurgesMax; ++i) {
    oracle.NoteUrlPurge(StrCat("https://a.test/", IntegerToString(i)),
                        kNowMs - 1000);
  }
  // "first" was the oldest and is forgotten: still fenced.
  EXPECT_TRUE(oracle.Purged("https://a.test/first", before_s));
  EXPECT_TRUE(oracle.Purged("https://a.test/never-purged", before_s));
  // Newer than the forgotten purge, and never purged: not fenced.
  EXPECT_FALSE(oracle.Purged("https://a.test/never-purged",
                             static_cast<uint32>(kNowMs / 1000 - 10)));
  EXPECT_TRUE(oracle.Purged("https://a.test/7",
                            static_cast<uint32>(kNowMs / 1000 - 10)));
}

// A URL purge time is never later than now.
TEST(DaemonHtmlPurgeOracleTest, AFutureUrlPurgeTimeIsClamped) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  oracle.NoteUrlPurge("https://a.test/", kNowMs + 3600 * 1000);
  EXPECT_TRUE(
      oracle.Purged("https://a.test/", static_cast<uint32>(kNowMs / 1000)));
  EXPECT_FALSE(
      oracle.Purged("https://a.test/", static_cast<uint32>(kNowMs / 1000 + 1)));
}

TEST(DaemonHtmlPurgeOracleTest, AFutureGlobalTimeIsClampedWhenFirstSeen) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  source.flush_ms = kNowMs + 3600 * 1000;
  EXPECT_EQ(kNowMs, oracle.Observe());
  timer.AdvanceMs(10 * 1000);
  // Seen again unchanged: still the moment it was first observed.
  EXPECT_EQ(kNowMs, oracle.Observe());
  EXPECT_FALSE(oracle.Purged("https://a.test/", 1790000010));
  EXPECT_TRUE(oracle.Purged("https://a.test/", 1790000000));
  // The same for the process's own global timestamp.
  ASSERT_TRUE(source.purge_set.UpdateGlobalInvalidationTimestampMs(
      kNowMs + 3600 * 1000));
  EXPECT_FALSE(oracle.Purged("https://a.test/", 1790000011));
  EXPECT_TRUE(oracle.Purged("https://a.test/", 1790000010));
}

TEST(DaemonHtmlPurgeOracleTest, UrlPurgesAreSecondGranular) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  ASSERT_TRUE(source.purge_set.Put("https://a.test/p", kNowMs + 999));
  // Stored in the same second as the purge: purged.
  EXPECT_TRUE(oracle.Purged("https://a.test/p", 1790000000));
  EXPECT_FALSE(oracle.Purged("https://a.test/p", 1790000001));
  EXPECT_FALSE(oracle.Purged("https://a.test/other", 1790000000));
}

// The unsafe-method fence map is bounded: one fence more than it holds drops
// the oldest, which then has only the bound every other process has, and
// nothing else moves: no other key is fenced and the global purge time stays.
TEST(DaemonHtmlPurgeOracleTest, TheUnsafeFenceMapDropsItsOldestWhenFull) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  oracle.SetUnsafeRetentionCap(60);
  const uint32 before_s = static_cast<uint32>(kNowMs / 1000 - 10);
  const size_t max = DaemonHtmlPurgeOracle::kUnsafeFencesMax;
  for (size_t i = 0; i <= max; ++i) {
    oracle.NoteUnsafeInvalidation(StrCat("https://a.test/", IntegerToString(i)),
                                  kNowMs - 1000 + static_cast<int64>(i % 500));
  }
  EXPECT_EQ(max, oracle.unsafe_fences_size());
  EXPECT_FALSE(oracle.Purged("https://a.test/0", before_s));
  EXPECT_TRUE(oracle.Purged("https://a.test/1", before_s));
  EXPECT_TRUE(
      oracle.Purged(StrCat("https://a.test/", IntegerToString(max)), before_s));
  EXPECT_FALSE(oracle.Purged("https://a.test/never", before_s));
  EXPECT_LT(oracle.Observe(), 0);
  // At or before the fence: an entry stored in the second of the unsafe
  // request is fenced, the next second is not.
  oracle.NoteUnsafeInvalidation("https://a.test/now", kNowMs);
  EXPECT_TRUE(oracle.UnsafeFenced("https://a.test/now",
                                  static_cast<uint32>(kNowMs / 1000)));
  EXPECT_FALSE(oracle.UnsafeFenced("https://a.test/now",
                                   static_cast<uint32>(kNowMs / 1000 + 1)));
  // A fence time is never later than now.
  oracle.NoteUnsafeInvalidation("https://a.test/later", kNowMs + 3600 * 1000);
  EXPECT_FALSE(oracle.UnsafeFenced("https://a.test/later",
                                   static_cast<uint32>(kNowMs / 1000 + 1)));
}

// The time the optimizer last emptied its whole cache covers everything
// inserted at or before it, is never taken as later than now, and is asked
// anew each time.
TEST(DaemonHtmlPurgeOracleTest, AnEmptiedCacheCoversWhatWasInsertedBefore) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  const uint32 now_s = static_cast<uint32>(kNowMs / 1000);
  EXPECT_FALSE(oracle.VolumeReplacedSince(now_s - 100));
  int64 replaced_ms = 0;
  oracle.set_volume_replaced_source([&replaced_ms]() { return replaced_ms; });
  // Never emptied.
  EXPECT_FALSE(oracle.VolumeReplacedSince(0));
  EXPECT_FALSE(oracle.Purged("https://a.test/p", now_s - 100));
  replaced_ms = kNowMs - 10 * 1000;
  EXPECT_TRUE(oracle.VolumeReplacedSince(now_s - 11));
  EXPECT_TRUE(oracle.VolumeReplacedSince(now_s - 10));
  EXPECT_FALSE(oracle.VolumeReplacedSince(now_s - 9));
  EXPECT_TRUE(oracle.Purged("https://a.test/p", now_s - 10));
  EXPECT_FALSE(oracle.Purged("https://a.test/p", now_s - 9));
  // A time in the future is taken as now: it covers what is stored up to
  // now, and nothing stored later (until the clock has moved on).
  replaced_ms = kNowMs + 3600 * 1000;
  EXPECT_TRUE(oracle.VolumeReplacedSince(now_s));
  EXPECT_FALSE(oracle.VolumeReplacedSince(now_s + 1));
  EXPECT_FALSE(oracle.Purged("https://a.test/p", now_s + 1));
}

// How long an unsafe fence lasts: twice the larger of the cap and 60 s; with
// no cap, until the bounded map drops it.
TEST(DaemonHtmlPurgeOracleTest, TheUnsafeFenceRetentionFollowsTheCap) {
  struct Case {
    uint32 cap_s;
    int64 retention_s;
  };
  const Case kCases[] = {{60, 120}, {30, 120}, {3600, 7200}};
  for (const Case& c : kCases) {
    SCOPED_TRACE(StrCat("cap ", IntegerToString(c.cap_s)));
    MockTimer timer(new NullMutex, kNowMs);
    Source source;
    DaemonHtmlPurgeOracle oracle(&source, &timer);
    oracle.SetUnsafeRetentionCap(c.cap_s);
    oracle.NoteUnsafeInvalidation("https://a.test/p", kNowMs);
    const uint32 stored_s = static_cast<uint32>(kNowMs / 1000 - 1);
    timer.AdvanceMs(c.retention_s * 1000 - 1);
    // Another fence's eviction pass leaves this one while it lasts.
    oracle.NoteUnsafeInvalidation("https://a.test/q", timer.NowMs());
    EXPECT_TRUE(oracle.UnsafeFenced("https://a.test/p", stored_s));
    timer.AdvanceMs(1);
    EXPECT_FALSE(oracle.UnsafeFenced("https://a.test/p", stored_s));
  }
}

// With no cap a fence is never dropped for its age: a stored page may stay
// fresh for longer than any fixed time.
TEST(DaemonHtmlPurgeOracleTest, WithoutACapAnUnsafeFenceIsNeverAged) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  oracle.SetUnsafeRetentionCap(0);
  oracle.NoteUnsafeInvalidation("https://a.test/p", kNowMs);
  const uint32 stored_s = static_cast<uint32>(kNowMs / 1000 - 1);
  timer.AdvanceMs(int64{400} * 24 * 3600 * 1000);
  oracle.NoteUnsafeInvalidation("https://a.test/q", timer.NowMs());
  EXPECT_TRUE(oracle.UnsafeFenced("https://a.test/p", stored_s));
  EXPECT_EQ(2u, oracle.unsafe_fences_size());
}

// A fence names the stored entry: every port spelling of its host, never
// another scheme or path.
TEST(DaemonHtmlPurgeOracleTest, AnUnsafeFenceCoversEveryPortSpelling) {
  MockTimer timer(new NullMutex, kNowMs);
  Source source;
  DaemonHtmlPurgeOracle oracle(&source, &timer);
  oracle.NoteUnsafeInvalidation("https://a.test:8443/p?x=1", kNowMs);
  const uint32 stored_s = static_cast<uint32>(kNowMs / 1000 - 1);
  EXPECT_TRUE(oracle.UnsafeFenced("https://a.test/p?x=1", stored_s));
  EXPECT_TRUE(oracle.UnsafeFenced("https://a.test:9/p?x=1", stored_s));
  EXPECT_FALSE(oracle.UnsafeFenced("http://a.test/p?x=1", stored_s));
  EXPECT_FALSE(oracle.UnsafeFenced("https://a.test/p", stored_s));
  EXPECT_FALSE(oracle.UnsafeFenced("https://b.test/p?x=1", stored_s));
  oracle.NoteUnsafeInvalidation("https://[::1]:8443/v6", kNowMs);
  EXPECT_TRUE(oracle.UnsafeFenced("https://[::1]/v6", stored_s));
}

// Location and Content-Location references, resolved as RFC 3986 section
// 5.2 says (its section 5.4 examples among them).
TEST(DaemonHtmlResolveReferenceTest, ResolvesEveryReferenceForm) {
  auto resolve = [](StringPiece ref) {
    return DaemonHtmlResolveReference("http", "a", "/b/c/d;p?q", ref);
  };
  EXPECT_EQ("http://a/b/c/g", resolve("g"));
  EXPECT_EQ("http://a/b/c/g", resolve("./g"));
  EXPECT_EQ("http://a/b/c/g/", resolve("g/"));
  EXPECT_EQ("http://a/g", resolve("/g"));
  EXPECT_EQ("http://g/", resolve("//g"));
  EXPECT_EQ("http://a/b/c/d;p?y", resolve("?y"));
  EXPECT_EQ("http://a/b/c/g?y", resolve("g?y"));
  EXPECT_EQ("http://a/b/c/d;p?q", resolve("#s"));
  EXPECT_EQ("http://a/b/c/d;p?q", resolve(""));
  EXPECT_EQ("http://a/b/c/", resolve("."));
  EXPECT_EQ("http://a/b/", resolve(".."));
  EXPECT_EQ("http://a/b/g", resolve("../g"));
  EXPECT_EQ("http://a/", resolve("../.."));
  EXPECT_EQ("http://a/g", resolve("../../../g"));
  EXPECT_EQ("http://a/g", resolve("/./g"));
  EXPECT_EQ("http://a/b/c/g.", resolve("g."));
  EXPECT_EQ("http://a/b/g", resolve("./../g"));
  EXPECT_EQ("http://a/b/c/y", resolve("g/../y"));
  EXPECT_EQ("https://h/x", resolve("HTTPS://h/x/../x"));
  EXPECT_EQ("", resolve("mailto:a@b"));
  EXPECT_EQ("", resolve("http:g"));
  EXPECT_EQ("http://a/b/c/g", resolve("  g  "));
}

TEST(DaemonHtmlByteBudgetTest, NeverExceedsItsCapacityUnderContention) {
  DaemonHtmlByteBudget budget(1000);
  std::atomic<int64> peak{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&budget, &peak] {
      for (int i = 0; i < 20000; ++i) {
        if (budget.TryReserve(7)) {
          const int64 used = budget.in_use();
          int64 seen = peak.load();
          while (used > seen && !peak.compare_exchange_weak(seen, used)) {
          }
          budget.Release(7);
        }
      }
    });
  }
  for (std::thread& t : threads) t.join();
  EXPECT_EQ(0, budget.in_use());
  EXPECT_LE(peak.load(), 1000);
  EXPECT_FALSE(budget.TryReserve(1001));
  EXPECT_TRUE(budget.TryReserve(1000));
  EXPECT_FALSE(budget.TryReserve(1));
  budget.Release(1000);
}

TEST(DaemonHtmlAjaxMarkerTest, NamesTheMarkersTheServerPortsTreatAsAjax) {
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With", "XMLHttpRequest"));
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("x-requested-with", " xmlhttprequest "));
  EXPECT_EQ(nullptr,
            DaemonHtmlAjaxMarker("X-Requested-With", "com.example.app"));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("X-Requested-With", ""));
  // Repeated lines a server joined, and a list sent as one line.
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With",
                                    "XMLHttpRequest, XMLHttpRequest"));
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With", "foo, xmlhttprequest"));
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With", "XMLHttpRequest,x"));
  EXPECT_EQ(nullptr,
            DaemonHtmlAjaxMarker("X-Requested-With", "com.example.app, other"));
  // Contained anywhere, as an origin matching the token anywhere reads it.
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With", "XMLHttpRequestX"));
  EXPECT_STREQ("X-Requested-With",
               DaemonHtmlAjaxMarker("X-Requested-With", "my-xmlhttprequest"));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("X-Requested-With", "XMLHttp"));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("X-Requested-With", " , "));
  EXPECT_STREQ("X-MicrosoftAjax",
               DaemonHtmlAjaxMarker("X-MICROSOFTAJAX", "Delta=true"));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("X-MicrosoftAjax", " "));
  EXPECT_STREQ("X-Prototype-Version",
               DaemonHtmlAjaxMarker("X-Prototype-Version", "1.7.3"));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("X-Prototype-Version", ""));
  EXPECT_EQ(nullptr, DaemonHtmlAjaxMarker("Accept", "XMLHttpRequest"));
}

// The grace window's refresh tokens: one per stored entry per window, keyed
// on the entry's identity and the second it was stored (a re-store starts a
// new window at once), bounded by forgetting the oldest key.
TEST(DaemonHtmlGraceLeakTest, OneTokenPerEntryPerWindow) {
  DaemonHtmlGraceLeak leak;
  const int64 now = 1790000000;
  EXPECT_TRUE(leak.TryTake("https://a.test/p", 100, now));
  EXPECT_FALSE(leak.TryTake("https://a.test/p", 100, now));
  EXPECT_FALSE(leak.TryTake("https://a.test/p", 100,
                            now + DaemonHtmlGraceLeak::kWindowS - 1));
  // Another entry, or the same URL stored again, has its own token.
  EXPECT_TRUE(leak.TryTake("https://a.test/q", 100, now));
  EXPECT_TRUE(leak.TryTake("https://a.test/p", 101, now));
  // The window over, one more request refreshes.
  EXPECT_TRUE(leak.TryTake("https://a.test/p", 100,
                           now + DaemonHtmlGraceLeak::kWindowS));
  EXPECT_FALSE(leak.TryTake("https://a.test/p", 100,
                            now + DaemonHtmlGraceLeak::kWindowS));
  // A clock that went back never hands out a second token in the window.
  EXPECT_TRUE(leak.TryTake("https://a.test/p", 100, now - 100));
  EXPECT_EQ(3u, leak.size());
}

TEST(DaemonHtmlGraceLeakTest, BoundedOldestFirst) {
  DaemonHtmlGraceLeak leak(/*capacity=*/2);
  EXPECT_TRUE(leak.TryTake("a", 1, 10));
  EXPECT_TRUE(leak.TryTake("b", 1, 10));
  EXPECT_TRUE(leak.TryTake("c", 1, 10));
  EXPECT_EQ(2u, leak.size());
  // "a" was forgotten: its next request takes a token again.
  EXPECT_TRUE(leak.TryTake("a", 1, 11));
  EXPECT_FALSE(leak.TryTake("c", 1, 11));
  // No room to keep a token: the request goes to the origin, as it would
  // without grace.
  DaemonHtmlGraceLeak none(/*capacity=*/0);
  EXPECT_TRUE(none.TryTake("a", 1, 10));
  EXPECT_TRUE(none.TryTake("a", 1, 10));
}

class InlinePort : public DaemonHtmlPort {
 public:
  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult&, bool) override {
    return true;
  }
  void MarkNoCompress() override {}
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }
  // A port that answers with the stored page, so the HTML lookup runs.
  bool ServesAsOrigin() const override { return true; }
};

// The injected-verdict library with store verdicts: each call of the store
// classifier takes the next action and reason (refuse, "mode" when none).
class StoreAbi : public InjectedVerdictDaemonAbi {
 public:
  explicit StoreAbi(const DaemonAbi* inner) : InjectedVerdictDaemonAbi(inner) {}

  void Queue(int action, const char* reason) {
    verdicts_.push_back({action, reason});
  }

  int HtmlStoreClassify(int mode, const char*, const char*,
                        uint32_t request_flags, int, const char* const* names,
                        const char* const* values, size_t count, uint64_t, int,
                        const char* prefix, size_t prefix_len, uint64_t,
                        uint32_t, int* out_reason, uint32_t* out_lifetime_s,
                        uint32_t* out_flags, uint16_t* out_cc_flags,
                        int* out_sidecar, char* detail, size_t capacity,
                        size_t* out_detail_len) const override {
    store_modes.push_back(mode);
    store_request_flags.push_back(request_flags);
    DaemonHtmlHeaderLines view;
    for (size_t i = 0; i < count; ++i) view.emplace_back(names[i], values[i]);
    store_views.push_back(view);
    if (by_lifetime) {
      return ClassifyByLifetime(mode, request_flags, view, out_reason,
                                out_lifetime_s, out_flags, out_cc_flags,
                                out_sidecar, detail, capacity, out_detail_len);
    }
    std::pair<int, const char*> v = {kPsHtmlStoreActionRefuse, "mode"};
    if (!verdicts_.empty()) {
      v = verdicts_.front();
      verdicts_.erase(verdicts_.begin());
    }
    if (reads_head &&
        StringPiece(prefix, prefix_len).find("</head>") == StringPiece::npos) {
      v = {kPsHtmlStoreActionRefuse, "incomplete"};
    }
    *out_reason = 0;
    for (size_t i = 0; i < std::size(kReasons); ++i) {
      if (GoogleString(kReasons[i]) == v.second) {
        *out_reason = static_cast<int>(i);
      }
    }
    *out_lifetime_s = 300;
    *out_flags = 0;
    *out_cc_flags = 0;
    *out_sidecar = 0;
    *out_detail_len = 0;
    if (capacity > 0) detail[0] = '\0';
    return v.first;
  }
  const char* HtmlStoreReasonName(int reason) const override {
    return reason >= 0 && static_cast<size_t>(reason) < std::size(kReasons)
               ? kReasons[reason]
               : nullptr;
  }

  // With a value set, the cookie classifier reports it as the one
  // ignorable value, found in the first Cookie line that holds it.
  int HtmlClassifyCookies(const char* const* lines, size_t line_count,
                          int ignore_builtin, const char* const* additions,
                          size_t addition_count,
                          PsHtmlCookieSpan* ignorable_values,
                          size_t ignorable_capacity,
                          PsHtmlCookieClass* out) const override {
    const int rc = InjectedVerdictDaemonAbi::HtmlClassifyCookies(
        lines, line_count, ignore_builtin, additions, addition_count,
        ignorable_values, ignorable_capacity, out);
    if (rc != 0 || ignorable_value.empty()) return rc;
    for (size_t i = 0; i < line_count; ++i) {
      const char* at = lines[i] == nullptr
                           ? nullptr
                           : strstr(lines[i], ignorable_value.c_str());
      if (at != nullptr && ignorable_capacity > 0) {
        ignorable_values[0] = {i, static_cast<size_t>(at - lines[i]),
                               ignorable_value.size()};
        out->ignorable_count = 1;
        break;
      }
    }
    return rc;
  }
  GoogleString ignorable_value;

  // The mode, request flags and header view of every store classification,
  // in order.
  mutable std::vector<int> store_modes;
  mutable std::vector<uint32_t> store_request_flags;
  mutable std::vector<DaemonHtmlHeaderLines> store_views;

  // When set, the store classifier answers from the view instead of the
  // queue, as the library's lifetime rule does in outline: a positive
  // max-age without no-cache stores, and so does any response with a
  // validator (a non-empty ETag or Last-Modified), with the lifetime it
  // states (0 without a max-age) and needs-validation when that is 0 or
  // no-cache is present (refused for `refuse_with_lifetime` when that is
  // set, as a later rule would); anything else refuses as no_lifetime.  An
  // Expires line states a lifetime the fake never parses: 0.  The request
  // is anonymous unless it carried a credential or a blocking cookie.
  //
  // It is an outline, not the library: it sets the out flags (anonymous,
  // needs-validation, has-validators) on a refusal too, where the library
  // leaves them clear; it compares header names and values as given, with
  // no TrimOws, so a validator of only whitespace counts as present; and it
  // reads max-age alone, ignoring s-maxage (and every other directive but
  // no-cache).  A test that depends on any of these differences tests the
  // fake, not the engine.
  bool by_lifetime = false;

  // When set, a page whose head does not end in the bytes given is refused.
  bool reads_head = false;
  const char* refuse_with_lifetime = nullptr;

 private:
  int ClassifyByLifetime(int mode, uint32_t request_flags,
                         const DaemonHtmlHeaderLines& view, int* out_reason,
                         uint32_t* out_lifetime_s, uint32_t* out_flags,
                         uint16_t* out_cc_flags, int* out_sidecar, char* detail,
                         size_t capacity, size_t* out_detail_len) const {
    uint32_t max_age = 0;
    bool max_age_present = false;
    bool expires = false;
    bool has_validators = false;
    bool no_cache = false;
    uint16_t cc = 0;
    for (const auto& [name, value] : view) {
      if ((StringCaseEqual(name, "ETag") ||
           StringCaseEqual(name, "Last-Modified")) &&
          !value.empty()) {
        has_validators = true;
      }
      if (StringCaseEqual(name, "Expires")) expires = true;
      if (!StringCaseEqual(name, "Cache-Control")) continue;
      cc |= kPsCcOriginHeaderPresent;
      if (value.find("no-cache") != GoogleString::npos) {
        no_cache = true;
        cc |= kPsCcOriginNoCache;
      }
      const size_t at = value.find("max-age=");
      if (at != GoogleString::npos) {
        max_age_present = true;
        max_age = static_cast<uint32_t>(atoi(value.c_str() + at + 8));
      }
    }
    const bool lifetime_explicit = max_age_present || expires;
    const bool needs_validation = max_age == 0 || no_cache;
    *out_flags =
        (request_flags & 7u) == 0 ? kPsHtmlStoreFlagRequestAnonymous : 0u;
    if (needs_validation) *out_flags |= kNeedsValidationBit;
    if (has_validators) *out_flags |= kHasValidatorsBit;
    *out_cc_flags = cc;
    *out_sidecar = 0;
    *out_detail_len = 0;
    if (capacity > 0) detail[0] = '\0';
    const char* reason = "no_lifetime";
    int action = kPsHtmlStoreActionRefuse;
    *out_lifetime_s = 0;
    if ((lifetime_explicit || has_validators) &&
        (!needs_validation || has_validators)) {
      *out_lifetime_s = max_age;
      if (lifetime_explicit) {
        *out_flags |= 1u;  // PS_HTML_STORE_FLAG_LIFETIME_EXPLICIT
      }
      if (refuse_with_lifetime != nullptr) {
        reason = refuse_with_lifetime;
      } else {
        reason = "none";
        action = mode == kPsHtmlCacheReportOnly ? kPsHtmlStoreActionWouldStore
                                                : kPsHtmlStoreActionStore;
      }
    }
    *out_reason = 0;
    for (size_t i = 0; i < std::size(kReasons); ++i) {
      if (GoogleString(kReasons[i]) == reason) {
        *out_reason = static_cast<int>(i);
      }
    }
    return action;
  }

  static constexpr const char* kReasons[] = {
      "none", "mode", "private", "no_lifetime", "size", "incomplete"};

 public:
  // PS_HTML_STORE_FLAG_NEEDS_VALIDATION and PS_HTML_STORE_FLAG_HAS_VALIDATORS;
  // the binding names no constant for them.
  static constexpr uint32_t kNeedsValidationBit = 2u;
  static constexpr uint32_t kHasValidatorsBit = 4u;

 private:
  mutable std::vector<std::pair<int, const char*>> verdicts_;
};

class DaemonHtmlEngineTest : public testing::Test {
 protected:
  DaemonHtmlEngineTest()
      : thread_system_(Platform::CreateThreadSystem()),
        timer_(new NullMutex, kNowMs),
        stats_(thread_system_.get()),
        limiter_(1),
        abi_(&volume_) {
    RewriteStats::InitStats(&stats_);
    config_.mode = DaemonHtmlMode::kServeVariants;
    config_.agent_optimize = true;
    config_.host_names.primary = "www.example.test";
    config_.site = kSite;
    // A 1.15 library, the one every server needs to serve from the cache;
    // a test of an earlier library turns the set off.
    abi_.mutable_injection()->has_set_15 = true;
    abi_.mutable_injection()->wants_markdown = 1;
    abi_.mutable_injection()->facts.flags = kPsHtmlFactsPresent;
    abi_.mutable_injection()->facts.stored_at = 1789999990;
  }

  std::unique_ptr<DaemonHtmlEngine> NewEngine(bool with_abi = true,
                                              bool with_cache = true) {
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = with_abi ? &abi_ : nullptr;
    deps.substrate.cache = with_cache ? &volume_ : nullptr;
    if (volume_replaced_ms_) {
      deps.substrate.volume_replaced_ms = volume_replaced_ms_;
    }
    deps.substrate.cache_path = cache_path_;
    deps.purge_source = &source_;
    deps.statistics = &stats_;
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.limiter = &limiter_;
    deps.budget = &budget_;
    deps.integrity_pins_created_ms = integrity_pins_created_ms_;
    // As a port's configuration load would (ApplyPolicySettings): with the
    // 1.15 set, the policy has a stamp unless a test says otherwise.
    DaemonHtmlEngine::Config config = config_;
    if (apply_stamp_ && with_abi && abi_.HasHtmlServe15Set() &&
        config.policy_stamp == 0) {
      config.policy_stamp = 0x5A5A;
    }
    return std::make_unique<DaemonHtmlEngine>(config, deps);
  }
  bool apply_stamp_ = true;
  // When set, the engine is told when the optimizer last emptied its whole
  // cache (DaemonHtmlSubstrate::volume_replaced_ms).
  std::function<int64()> volume_replaced_ms_;
  int64 integrity_pins_created_ms_ = 0;
  GoogleString cache_path_;
  int64 Gauge(const char* code) {
    return stats_.GetUpDownCounter(StrCat("daemon_html_serve_gap_", code))
        ->Get();
  }

  DaemonHtmlRequestFacts MarkdownRequest() {
    DaemonHtmlRequestFacts f;
    f.method = "GET";
    f.scheme = "https";
    f.host = "www.example.test";
    f.path = "/page";
    f.site = kSite;
    f.url_agreed = true;
    f.options_enabled_and_allowed = true;
    f.accept_lines = {"text/markdown"};
    f.capture_start_ms = kNowMs;
    return f;
  }

  // One captured 200 with the given origin lines and store-snapshot lines.
  void Capture(DaemonHtmlEngine* engine, DaemonHtmlPort* port,
               const DaemonHtmlHeaderLines& origin,
               const DaemonHtmlHeaderLines& at_store,
               const DaemonHtmlRequestFacts& facts) {
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(origin);
    rec->NoteStoreHeaders(at_store);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
  }

  // Everything the handler was given, as one string.
  GoogleString Logged() {
    GoogleString out;
    StringWriter writer(&out);
    handler_.Dump(&writer);
    return out;
  }

  int CallsOf(const char* fn) const {
    int n = 0;
    for (const GoogleString& name : abi_.CallNames()) {
      if (name == fn) ++n;
    }
    return n;
  }

  // A request carrying only Cookie: _ga=GA1.2.3.
  DaemonHtmlRequestFacts AnalyticsCookieRequest() {
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.has_cookie = true;
    facts.cookie_lines = {"_ga=GA1.2.3"};
    return facts;
  }

  // Serves and captures one request carrying only Cookie: _ga=GA1.2.3, with
  // the library refusing the store, and checks HAS_COOKIE on the serve
  // request and on every store classification (`cookie_flag`), with
  // nothing written.
  void ExpectAnalyticsCookieFlag(DaemonHtmlEngine* engine, bool cookie_flag) {
    InlinePort port;
    const DaemonHtmlRequestFacts facts = AnalyticsCookieRequest();
    engine->Serve(facts, &port);
    ASSERT_EQ(1u, abi_.serve_requests().size());
    EXPECT_EQ(cookie_flag, (abi_.serve_requests()[0].request_flags &
                            kPsHtmlServeRequestHasCookie) != 0);
    abi_.Queue(kPsHtmlStoreActionRefuse, "private");
    abi_.Queue(kPsHtmlStoreActionRefuse, "private");
    Capture(engine, &port, kOrigin, kOrigin, facts);
    ASSERT_FALSE(abi_.store_request_flags.empty());
    for (uint32_t flags : abi_.store_request_flags) {
      EXPECT_EQ(cookie_flag, (flags & kStoreRequestHasCookieBit) != 0);
    }
    EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
    EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  }

  // The store request's HAS_COOKIE bit (PS_HTML_STORE_REQUEST_HAS_COOKIE),
  // the engine's own kStoreRequestHasCookie; the binding names no constant
  // for it.
  static constexpr uint32_t kStoreRequestHasCookieBit = 4u;
  // PS_HTML_STORE_REQUEST_HAS_AUTHORIZATION, the engine's own
  // kStoreRequestHasAuthorization.
  static constexpr uint32_t kStoreRequestHasAuthorizationBit = 1u;
  static constexpr char kBody[] = "<html><body>hello</body></html>";
  const DaemonHtmlHeaderLines kOrigin = {{"Content-Type", "text/html"},
                                         {"Cache-Control", "max-age=300"}};

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  MockMessageHandler handler_{new NullMutex};
  DaemonHealNotifyLimiter limiter_;
  DaemonHtmlByteBudget budget_;
  Source source_;
  FakeDaemonVolume volume_;
  StoreAbi abi_;
  DaemonHtmlEngine::Config config_;
};

TEST_F(DaemonHtmlEngineTest, AnEpochReadFailureFencesEveryServe) {
  abi_.mutable_injection()->epoch_read_rc = 2;  // PS_ERR_IO
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  engine->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(1u, abi_.serve_facts().size());
  EXPECT_NE(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);

  // Read again on the statistics tick: a good read lifts the fence.
  abi_.mutable_injection()->epoch_read_rc = kPsOk;
  abi_.mutable_injection()->epoch = 0;
  engine->OnStatisticsTick();
  engine->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(2u, abi_.serve_facts().size());
  EXPECT_EQ(0u, abi_.serve_facts()[1].flags & kPsHtmlFactsPurged);

  // And a failing one puts it back.
  abi_.mutable_injection()->epoch_read_rc = 3;  // PS_ERR_CORRUPTED
  engine->OnStatisticsTick();
  engine->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(3u, abi_.serve_facts().size());
  EXPECT_NE(0u, abi_.serve_facts()[2].flags & kPsHtmlFactsPurged);
}

// How many times `line` (a whole message) was logged.
int LinesLogged(const GoogleString& logged, const GoogleString& line) {
  int n = 0;
  for (size_t at = logged.find(line); at != GoogleString::npos;
       at = logged.find(line, at + 1)) {
    ++n;
  }
  return n;
}

// How many warnings name a failed purge-epoch `operation` ("read" or
// "write").
int EpochFailureLines(const GoogleString& logged, const char* operation) {
  return LinesLogged(logged, StrCat("DaemonHtmlCache: purge epoch ", operation,
                                    " failed for site "));
}

// The whole warning for a failed purge-epoch `operation` of kSite, with the
// library's `error`, as an engine without a volume path logs it.
GoogleString EpochFailureLine(const char* operation, const char* error) {
  return StrCat("DaemonHtmlCache: purge epoch ", operation, " failed for site ",
                kSite, " (", error, "); further ", operation,
                " failures are logged at most once a minute");
}

TEST_F(DaemonHtmlEngineTest, AFailedEpochReadIsCounted) {
  Variable* failed = stats_.GetVariable("daemon_html_epoch_read_failed");
  abi_.mutable_injection()->epoch_read_rc = 2;  // PS_ERR_IO
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  // Every read so far failed, and each is counted.
  const int reads = CallsOf("ps_cache_read_site_purge_epoch");
  ASSERT_LT(0, reads);
  EXPECT_EQ(reads, failed->Get());
  engine->OnStatisticsTick();
  EXPECT_EQ(reads + 1, CallsOf("ps_cache_read_site_purge_epoch"));
  EXPECT_EQ(reads + 1, failed->Get());

  // A good read is not counted.
  abi_.mutable_injection()->epoch_read_rc = kPsOk;
  engine->OnStatisticsTick();
  EXPECT_EQ(reads + 2, CallsOf("ps_cache_read_site_purge_epoch"));
  EXPECT_EQ(reads + 1, failed->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_epoch_write_failed")->Get());
}

TEST_F(DaemonHtmlEngineTest, AFailedEpochReadIsLoggedOncePerMinute) {
  abi_.mutable_injection()->epoch_read_rc = 2;  // PS_ERR_IO
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  // The constructor reads twice (its own read and the breaker's): one line,
  // naming the site and the error class (the library gave no reason).
  const GoogleString io_line = EpochFailureLine("read", "fake error");
  EXPECT_EQ(1, LinesLogged(Logged(), io_line)) << Logged();
  EXPECT_EQ(1, EpochFailureLines(Logged(), "read"));
  engine->OnStatisticsTick();
  engine->OnStatisticsTick();
  EXPECT_EQ(1, EpochFailureLines(Logged(), "read"));

  // A good read in between does not lift the limit: the next failure in the
  // same minute is counted but not logged.
  abi_.mutable_injection()->epoch_read_rc = kPsOk;
  engine->OnStatisticsTick();
  abi_.mutable_injection()->epoch_read_rc = 3;  // PS_ERR_CORRUPTED
  volume_.last_error_message = "the purge epoch file is unreadable";
  timer_.AdvanceMs(60 * 1000 - 1);
  engine->OnStatisticsTick();
  EXPECT_EQ(1, EpochFailureLines(Logged(), "read"));

  // A minute after the line, the next failure is logged again, with the
  // library's reason after the class.
  timer_.AdvanceMs(1);
  engine->OnStatisticsTick();
  EXPECT_EQ(2, EpochFailureLines(Logged(), "read"));
  EXPECT_EQ(
      1, LinesLogged(Logged(), EpochFailureLine("read",
                                                "fake error: the purge epoch "
                                                "file is unreadable")))
      << Logged();
  engine->OnStatisticsTick();
  EXPECT_EQ(2, EpochFailureLines(Logged(), "read"));
}

TEST_F(DaemonHtmlEngineTest, AFailedEpochWriteIsLoggedAndHidesNoFailedRead) {
  source_.purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 5000);
  abi_.mutable_injection()->epoch_write_rc = 2;  // PS_ERR_IO
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(1, EpochFailureLines(Logged(), "write"));
  EXPECT_EQ(0, EpochFailureLines(Logged(), "read"));
  // Retried on each tick, and counted each time, but logged once.
  engine->OnPurgePollTick();
  engine->OnPurgePollTick();
  EXPECT_EQ(3, CallsOf("ps_cache_write_site_purge_epoch"));
  EXPECT_EQ(3, stats_.GetVariable("daemon_html_epoch_write_failed")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_epoch_read_failed")->Get());
  EXPECT_EQ(1, EpochFailureLines(Logged(), "write"));

  // A failing read still gets its own line while writes keep failing, in
  // the same minute as the write's line.
  abi_.mutable_injection()->epoch_read_rc = 2;
  engine->OnStatisticsTick();
  EXPECT_EQ(1, EpochFailureLines(Logged(), "read"));
  EXPECT_EQ(1, EpochFailureLines(Logged(), "write"));

  // A minute later the write is logged again; that line does not stand in
  // for the read, which logs again on its own next failure.
  timer_.AdvanceMs(60 * 1000);
  engine->OnPurgePollTick();
  EXPECT_EQ(2, EpochFailureLines(Logged(), "write"));
  EXPECT_EQ(1, EpochFailureLines(Logged(), "read"));
  engine->OnStatisticsTick();
  EXPECT_EQ(2, EpochFailureLines(Logged(), "read"));
  EXPECT_EQ(2, EpochFailureLines(Logged(), "write"));
}

TEST_F(DaemonHtmlEngineTest, AnOlderLibraryMakesNoVolumeCallAtAll) {
  abi_.mutable_injection()->has_set = false;
  abi_.mutable_injection()->unavailable_reason = "C API 1.12";
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  EXPECT_FALSE(engine->serving());
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(MarkdownRequest(), &port).kind);
  engine->OnPurgePollTick();
  engine->OnStatisticsTick();
  bool done = false;
  bool ok = false;
  engine->OnAdminPurge("https://www.example.test/*", true, kNowMs,
                       [&](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                         done = true;
                         ok = o != DaemonHtmlPurgeOutcome::kFailed;
                       });
  EXPECT_TRUE(done);
  EXPECT_TRUE(ok);
  EXPECT_TRUE(abi_.html_calls().empty()) << abi_.CallNames().size();
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
}

// C API 1.17: the worker states whether it derives the Markdown copies of
// pages this module stores, and from then on it does so in html_mode full
// too.  Its statement decides; its html_mode is not consulted.
TEST_F(DaemonHtmlEngineTest, TheWorkersStatementDecidesNotItsHtmlMode) {
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->html_mode = kPsHtmlModeFull;
  abi_.mutable_injection()->module_markdown = 1;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_TRUE(engine->serving()) << "full, with the copies stated";
  EXPECT_EQ(1, CallsOf("ps_read_shared_config_module_markdown"));
  EXPECT_EQ(0, CallsOf("ps_read_shared_config_html_mode"));

  // The worker stops deriving them (its html_mode went to off): report-only,
  // with a reason that says so, even though the fake's mode reads markdown.
  abi_.mutable_injection()->html_mode = kPsHtmlModeMarkdownStatic;
  abi_.mutable_injection()->module_markdown = 0;
  engine->OnPurgePollTick();
  EXPECT_FALSE(engine->serving());
  EXPECT_NE(GoogleString::npos,
            Logged().find("does not derive Markdown copies of stored "
                          "pages"))
      << Logged();

  // And back.
  abi_.mutable_injection()->html_mode = kPsHtmlModeFull;
  abi_.mutable_injection()->module_markdown = 1;
  engine->OnPurgePollTick();
  EXPECT_TRUE(engine->serving());
  EXPECT_NE(GoogleString::npos, Logged().find("allow serving")) << Logged();
}

// A worker that states nothing (-1: it predates C API 1.17), or a library
// without the 1.17 set, keeps the earlier rule: only a markdown-* html_mode
// means the worker derives the copies, so full runs report-only.
TEST_F(DaemonHtmlEngineTest, WithoutTheStatementOnlyAMarkdownModeServes) {
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->html_mode = kPsHtmlModeFull;
  for (const bool set17 : {true, false}) {
    SCOPED_TRACE(set17 ? "older worker" : "older library");
    abi_.mutable_injection()->has_set_17 = set17;
    // Without the set the library is never asked, whatever the worker says.
    abi_.mutable_injection()->module_markdown = set17 ? -1 : 1;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    EXPECT_FALSE(engine->serving()) << "full";
    abi_.mutable_injection()->html_mode = kPsHtmlModeMarkdownRendered;
    engine->OnPurgePollTick();
    EXPECT_TRUE(engine->serving()) << "markdown-rendered";
    abi_.mutable_injection()->html_mode = kPsHtmlModeFull;
    engine->OnPurgePollTick();
    EXPECT_FALSE(engine->serving());
    EXPECT_NE(GoogleString::npos,
              Logged().find("does not derive Markdown copies of stored "
                            "pages"))
        << Logged();
  }
}

// The engine decides with EvaluateDaemonHtmlServe and nothing else: over
// every library, configuration and worker state the fake can stand for, its
// serving() and serve_gaps() are the evaluation of what it read, and each
// module gap's 0/1 statistic follows.  (daemon_html_serve_gaps_test proves
// the evaluation serves exactly when the earlier if-chain did.)
TEST_F(DaemonHtmlEngineTest, ServingIsTheEvaluationOfWhatWasRead) {
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  int rows = 0;
  for (const bool set14 : {false, true}) {
    for (const bool set15 : {false, true}) {
      for (const bool serve : {false, true}) {
        for (const bool agent : {false, true}) {
          for (const bool stamped : {false, true}) {
            for (const int stated : {-1, 0, 1}) {
              for (const bool markdown_mode : {false, true}) {
                for (const int entitled : {-1, 0, 1, 2}) {
                  SCOPED_TRACE(testing::Message()
                               << "set14=" << set14 << " set15=" << set15
                               << " serve=" << serve << " agent=" << agent
                               << " stamped=" << stamped << " stated=" << stated
                               << " markdown_mode=" << markdown_mode
                               << " entitled=" << entitled);
                  HtmlServeInjection* fake = abi_.mutable_injection();
                  fake->has_set = set14;
                  fake->has_set_15 = set15;
                  fake->module_markdown = stated;
                  fake->html_mode = markdown_mode ? kPsHtmlModeMarkdownStatic
                                                  : kPsHtmlModeFull;
                  fake->agent_entitled = entitled;
                  config_.mode = serve ? DaemonHtmlMode::kServeVariants
                                       : DaemonHtmlMode::kReportOnly;
                  config_.agent_optimize = agent;
                  config_.policy_stamp = stamped ? 0x5A5A : 0;
                  apply_stamp_ = false;
                  timer_.AdvanceMs(1000);
                  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
                  DaemonHtmlServeInputs in;
                  in.library = true;
                  in.set14 = set14;
                  in.set15 = set14 && set15;
                  in.serve_mode = in.configured_serve_mode = serve;
                  in.agent_optimize = in.configured_agent_optimize = agent;
                  in.policy_stamped = stamped;
                  in.worker_stated_markdown = set14 && set15 ? stated : -1;
                  in.worker_html_mode_markdown = markdown_mode;
                  in.worker_entitled = entitled;
                  // No volume path here: the library's -1 is all there is.
                  in.worker_config_present = entitled >= 0;
                  in.log_dir_set = false;
                  const DaemonHtmlServeState want = EvaluateDaemonHtmlServe(in);
                  EXPECT_EQ(want.serving, engine->serving());
                  EXPECT_EQ(want.gaps, engine->serve_gaps());
                  // Each gap the engine has is stamped now; no other is.
                  for (const DaemonHtmlServeGapRow& row :
                       kDaemonHtmlServeGapTable) {
                    if (!row.module) continue;
                    EXPECT_EQ(
                        (want.gaps & DaemonHtmlServeGapBit(row.gap)) != 0,
                        stats_.GetUpDownCounter(
                                  StrCat("daemon_html_serve_gap_", row.code))
                                ->Get() == timer_.NowMs() / 1000)
                        << row.code;
                  }
                  ++rows;
                }
              }
            }
          }
        }
      }
    }
  }
  EXPECT_EQ(2 * 2 * 2 * 2 * 2 * 3 * 2 * 4, rows);
}

// A change of state logs one line per missing piece, each with its fix,
// once: neither a later tick in the same state nor a request repeats it.
TEST_F(DaemonHtmlEngineTest, EachMissingPieceIsLoggedOncePerState) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->serving());
  EXPECT_EQ(0u, engine->serve_gaps() &
                    ~DaemonHtmlServeGapBit(DaemonHtmlServeGap::kLogDirUnset));
  EXPECT_EQ(14, stats_.GetUpDownCounter("daemon_optimizer_api_minor")->Get());
  const int before = handler_.MessagesOfType(kWarning);
  abi_.mutable_injection()->agent_entitled = 0;
  abi_.mutable_injection()->html_mode = kPsHtmlModeFull;
  engine->OnPurgePollTick();
  EXPECT_FALSE(engine->serving());
  EXPECT_EQ(before + 2, handler_.MessagesOfType(kWarning));
  const GoogleString logged = Logged();
  EXPECT_NE(GoogleString::npos,
            logged.find("DaemonHtmlCache: agent serving is off: the optimizer "
                        "runs with agent optimization off; fix: Start the "
                        "optimizer with --agent-optimize"))
      << logged;
  EXPECT_NE(GoogleString::npos,
            logged.find("agent serving is off: the optimizer does not derive "
                        "Markdown copies of stored pages; fix: "))
      << logged;
  const int64 seen_s = timer_.NowMs() / 1000;
  EXPECT_EQ(seen_s, Gauge("worker_agent_optimize_off"));
  EXPECT_EQ(seen_s, Gauge("worker_html_mode"));
  // The same state: nothing more, from a tick or from requests.
  engine->OnPurgePollTick();
  InlinePort port;
  for (int i = 0; i < 3; ++i) {
    engine->Serve(MarkdownRequest(), &port);
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(MarkdownRequest(), &port);
    if (rec != nullptr) rec->Finish(false);
  }
  EXPECT_EQ(before + 2, handler_.MessagesOfType(kWarning));
  // One piece fixed: the state changed, so the piece still missing is
  // named again, alone.
  abi_.mutable_injection()->agent_entitled = 1;
  timer_.AdvanceMs(5000);
  engine->OnPurgePollTick();
  EXPECT_EQ(before + 3, handler_.MessagesOfType(kWarning));
  // The fixed piece is no longer stamped; the missing one is.
  EXPECT_EQ(seen_s, Gauge("worker_agent_optimize_off"));
  EXPECT_EQ(seen_s + 5, Gauge("worker_html_mode"));
  // Both fixed: serving, and neither is stamped again.
  abi_.mutable_injection()->html_mode = kPsHtmlModeMarkdownStatic;
  timer_.AdvanceMs(5000);
  engine->OnPurgePollTick();
  EXPECT_TRUE(engine->serving());
  EXPECT_EQ(before + 3, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(seen_s + 5, Gauge("worker_html_mode"));
}

// The configuration's own gaps are named when the engine is built, once:
// a serve mode without AgentOptimize is a warning; report-only with
// AgentOptimize on is the operator's choice, an info line.  Neither turns
// the other on.
TEST_F(DaemonHtmlEngineTest, TheConfigurationsOwnGapsAreNamedAtBuild) {
  config_.agent_optimize = false;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_FALSE(engine->serving());
  EXPECT_EQ(DaemonHtmlServeGapBit(DaemonHtmlServeGap::kModuleAgentOptimizeOff),
            engine->serve_gaps() &
                ~DaemonHtmlServeGapBit(DaemonHtmlServeGap::kLogDirUnset));
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_NE(GoogleString::npos,
            Logged().find("agent serving is off: AgentOptimize is off; fix: "
                          "Add AgentOptimize on next to DaemonHtmlCache"))
      << Logged();
  engine->OnPurgePollTick();
  engine->OnPurgePollTick();
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(0, CallsOf("ps_read_shared_config_agent_entitled"))
      << "the worker is read only once the module asks to serve";

  config_.agent_optimize = true;
  config_.mode = DaemonHtmlMode::kReportOnly;
  const int infos = handler_.MessagesOfType(kInfo);
  const int64 first_s = timer_.NowMs() / 1000;
  EXPECT_EQ(first_s, Gauge("module_agent_optimize_off"));
  EXPECT_EQ(0, Gauge("module_report_only"));
  timer_.AdvanceMs(1000);
  engine = NewEngine();
  EXPECT_FALSE(engine->serving());
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(infos + 1, handler_.MessagesOfType(kInfo));
  EXPECT_EQ(first_s + 1, Gauge("module_report_only"));
  EXPECT_EQ(first_s, Gauge("module_agent_optimize_off"));
}

// Each gap gauge holds the time a virtual host was last seen with the gap,
// in any process.  Only an engine that has the gap writes it; traffic
// re-stamps it at most every 30 seconds, also on an engine that never ticks;
// a fixed gap is no longer stamped and ages out; destroying an engine writes
// nothing, so no count can be left behind by a process that goes away.
TEST_F(DaemonHtmlEngineTest, TheGapGaugesStampTheLastTimeAGapWasSeen) {
  // One HTML response through the engine.
  auto Touch = [this](DaemonHtmlEngine* engine) {
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(MarkdownRequest(), nullptr);
    if (rec != nullptr) rec->Finish(/*aborted=*/true);
  };
  const int64 start_s = timer_.NowMs() / 1000;
  config_.agent_optimize = false;
  std::unique_ptr<DaemonHtmlEngine> off = NewEngine();
  config_.agent_optimize = true;
  std::unique_ptr<DaemonHtmlEngine> on = NewEngine();
  EXPECT_TRUE(on->serving());
  EXPECT_EQ(start_s, Gauge("module_agent_optimize_off"));
  // The vhost without the gap never clears it.
  timer_.AdvanceMs(60 * 1000);
  on->OnPurgePollTick();
  Touch(on.get());
  EXPECT_EQ(start_s, Gauge("module_agent_optimize_off"));
  // Traffic on the vhost with it re-stamps it, at most every 30 s.
  Touch(off.get());
  EXPECT_EQ(start_s + 60, Gauge("module_agent_optimize_off"));
  timer_.AdvanceMs(10 * 1000);
  Touch(off.get());
  EXPECT_EQ(start_s + 60, Gauge("module_agent_optimize_off"));
  timer_.AdvanceMs(25 * 1000);
  off->OnStatisticsTick();
  EXPECT_EQ(start_s + 95, Gauge("module_agent_optimize_off"));
  // Destroying the engine (a reload, a recycled process) writes nothing.
  off.reset();
  EXPECT_EQ(start_s + 95, Gauge("module_agent_optimize_off"));
  // A reader counts the gap as current only while the stamp is fresh.
  EXPECT_EQ(600, kDaemonHtmlServeGapFreshS);
}

// The real library answers 0, not -1, when pagespeed-shared.conf is missing
// (it reads a missing file as an empty configuration), so the module looks
// at the file itself, beside the volume, where the library reads it.
TEST_F(DaemonHtmlEngineTest, AMissingSharedConfigIsNamedAsSuch) {
  const std::filesystem::path dir =
      std::filesystem::path(GTestTempDir()) / "shared-config-check";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "volume");
  cache_path_ = (dir / "volume").string();
  abi_.mutable_injection()->agent_entitled = 0;  // what the library answers
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_FALSE(engine->serving());
  EXPECT_NE(
      0u, engine->serve_gaps() &
              DaemonHtmlServeGapBit(DaemonHtmlServeGap::kWorkerConfigMissing));
  EXPECT_EQ(0u, engine->serve_gaps() &
                    DaemonHtmlServeGapBit(
                        DaemonHtmlServeGap::kWorkerAgentOptimizeOff));
  // The optimizer starts, without agent optimization: now that is named.
  std::ofstream(dir / "pagespeed-shared.conf") << "version=1\n";
  engine->OnPurgePollTick();
  EXPECT_EQ(
      0u, engine->serve_gaps() &
              DaemonHtmlServeGapBit(DaemonHtmlServeGap::kWorkerConfigMissing));
  EXPECT_NE(0u, engine->serve_gaps() &
                    DaemonHtmlServeGapBit(
                        DaemonHtmlServeGap::kWorkerAgentOptimizeOff));
  // And with it on, serving; the file is not looked at then.
  abi_.mutable_injection()->agent_entitled = 1;
  std::filesystem::remove(dir / "pagespeed-shared.conf");
  engine->OnPurgePollTick();
  EXPECT_TRUE(engine->serving());
  std::filesystem::remove_all(dir);
}

#ifndef _WIN32
// A pagespeed-shared.conf this process may not read reads as agent
// optimization off too.  The log names the permission, not --agent-optimize.
TEST_F(DaemonHtmlEngineTest, ASharedConfigThatMayNotBeReadIsNamedAsSuch) {
  if (geteuid() == 0) {
    GTEST_SKIP() << "permission bits do not bind root";
  }
  const std::filesystem::path dir =
      std::filesystem::path(GTestTempDir()) / "shared-config-denied";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "volume");
  std::ofstream(dir / "pagespeed-shared.conf") << "version=1\n";
  std::filesystem::permissions(dir / "pagespeed-shared.conf",
                               std::filesystem::perms::none);
  cache_path_ = (dir / "volume").string();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_TRUE(engine->serving());
  abi_.mutable_injection()->agent_entitled = 0;  // what the library answers
  engine->OnPurgePollTick();
  EXPECT_FALSE(engine->serving());
  EXPECT_NE(
      0u, engine->serve_gaps() &
              DaemonHtmlServeGapBit(DaemonHtmlServeGap::kWorkerConfigMissing));
  EXPECT_EQ(0u, engine->serve_gaps() &
                    DaemonHtmlServeGapBit(
                        DaemonHtmlServeGap::kWorkerAgentOptimizeOff));
  GoogleString log;
  StringWriter writer(&log);
  handler_.Dump(&writer);
  EXPECT_NE(GoogleString::npos,
            log.find("pagespeed-shared.conf cannot be read (permission denied"))
      << log;
  EXPECT_EQ(GoogleString::npos, log.find("--agent-optimize")) << log;
  std::filesystem::remove_all(dir);
}
#endif  // !_WIN32

// A port engine for a correct serving configuration on a 1.15 library
// logs nothing: such an engine never applies the policy settings, and an
// unstamped policy matters only to a configuration that serves itself.
TEST_F(DaemonHtmlEngineTest, APortEngineForACorrectConfigurationLogsNothing) {
  for (const bool agent : {true, false}) {
    SCOPED_TRACE(agent ? "AgentOptimize on" : "AgentOptimize off");
    const int warnings = handler_.MessagesOfType(kWarning);
    const int infos = handler_.MessagesOfType(kInfo);
    std::unique_ptr<DaemonHtmlEngine> engine = NewDaemonHtmlEngineForPort(
        RewriteOptions::kDaemonHtmlCacheServeVariants, 5 << 20, "/tmp/logdir",
        &abi_, &stats_, &timer_, &handler_, agent);
    ASSERT_NE(nullptr, engine);
    engine->OnPurgePollTick();
    EXPECT_EQ(agent ? 0u
                    : DaemonHtmlServeGapBit(
                          DaemonHtmlServeGap::kModuleAgentOptimizeOff),
              engine->serve_gaps());
    // AgentOptimize off names that piece, and nothing else.
    EXPECT_EQ(warnings + (agent ? 0 : 1), handler_.MessagesOfType(kWarning));
    EXPECT_EQ(infos, handler_.MessagesOfType(kInfo));
    EXPECT_EQ(GoogleString::npos, Logged().find("no stamp")) << Logged();
  }
}

TEST_F(DaemonHtmlEngineTest, TheCommitRunsOnThePortAndReleasesTheBudget) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  class DeferringPort : public InlinePort {
   public:
    void RunBlocking(DaemonHtmlCommit commit) override {
      held = std::move(commit);
    }
    DaemonHtmlCommit held;
  } port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.capture_start_ms = kNowMs;
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(facts, &port);
  ASSERT_NE(nullptr, rec);
  rec->set_status(200);
  rec->SetOriginHeaders({{"Content-Type", "text/html"}});
  rec->AddBody("<html>hello</html>", 18);
  EXPECT_EQ(18, budget_.in_use());
  rec->Finish(false);
  rec.reset();
  // The library refuses by default here (no store verdict is bound in the
  // plain injected fake), so nothing is held; a stored response would hold
  // its bytes until the commit ran.
  EXPECT_EQ(0, budget_.in_use());
  EXPECT_TRUE(port.held.empty());
}

// Holds every commit it is given, so a test can drop it unrun.
class DeferringPort : public InlinePort {
 public:
  void RunBlocking(DaemonHtmlCommit commit) override {
    held.push_back(std::move(commit));
  }
  std::vector<DaemonHtmlCommit> held;
};

TEST_F(DaemonHtmlEngineTest, ACommitDroppedUnrunReleasesItsBudget) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DeferringPort port;
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  ASSERT_EQ(1u, port.held.size());
  // Held by the pending commit.
  EXPECT_EQ(static_cast<int64>(sizeof(kBody) - 1), budget_.in_use());
  port.held.clear();  // Dropped by a port that is shutting down.
  EXPECT_EQ(0, budget_.in_use());
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// AgentOptimize off for the request's location or directory, under a server
// that has it on: the page is reported but never stored, and the Markdown
// request is never looked up, so the store and the serve gate agree.
TEST_F(DaemonHtmlEngineTest, AgentOptimizeOffForThePathStoresAndServesNothing) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->serving());
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.agent_optimize = false;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DeferringPort port;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  EXPECT_TRUE(port.held.empty());
  EXPECT_EQ(0, budget_.in_use());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_evaluated")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_serve_unavailable")->Get());
  const DaemonHtmlServeResult result = engine->Serve(facts, &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_EQ(0, CallsOf("ps_headers_sidecar_read"));
  EXPECT_EQ(0, CallsOf("ps_html_serve_classify"));
}

// The same request with AgentOptimize on for its path: stored and looked up.
TEST_F(DaemonHtmlEngineTest, AgentOptimizeOnForThePathStoresAndLooksUp) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->serving());
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  ASSERT_TRUE(facts.agent_optimize);  // A port that does not narrow it.
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DeferringPort port;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  EXPECT_EQ(1u, port.held.size());
  port.held.clear();
  engine->Serve(facts, &port);
  EXPECT_EQ(1u, abi_.serve_requests().size());
}

// A path cannot turn serving on where the server has AgentOptimize off.
TEST_F(DaemonHtmlEngineTest, AgentOptimizeOnForThePathNeedsTheServersValue) {
  config_.agent_optimize = false;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.agent_optimize = true;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DeferringPort port;
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(facts, &port);
  if (rec != nullptr) {
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
  }
  EXPECT_TRUE(port.held.empty());
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(facts, &port).kind);
  EXPECT_TRUE(abi_.serve_requests().empty());
}

TEST_F(DaemonHtmlEngineTest, AnAjaxRequestIsNeitherStoredNorServed) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.ajax_marker = "X-Requested-With";
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  const DaemonHtmlServeResult result = engine->Serve(facts, &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  EXPECT_EQ("request_header", result.reason);
  // Nothing read from the volume, nothing classified.
  EXPECT_EQ(0, CallsOf("ps_headers_sidecar_read"));
  EXPECT_EQ(0, CallsOf("ps_html_stored_facts_from_reads"));
  EXPECT_EQ(0, CallsOf("ps_html_serve_classify"));
  // Refused at the store and, by the request policy, at the lookup.
  EXPECT_EQ(2, stats_.GetVariable("daemon_html_refused_request_header")->Get());
  EXPECT_EQ(
      1,
      stats_.GetVariable("daemon_markdown_fallthrough_request_header")->Get());
  EXPECT_EQ(0, budget_.in_use());
}

TEST_F(DaemonHtmlEngineTest, NoLibraryMeansNoRecordingAndNoCall) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine(/*with_abi=*/false);
  InlinePort port;
  EXPECT_EQ(nullptr, engine->StartRecording(MarkdownRequest(), &port));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(MarkdownRequest(), &port).kind);
  engine->OnPurgePollTick();
  engine->OnStatisticsTick();
  bool ok = false;
  engine->OnAdminPurge("https://www.example.test/page", false, kNowMs,
                       [&ok](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                         ok = o != DaemonHtmlPurgeOutcome::kFailed;
                       });
  EXPECT_TRUE(ok);
  EXPECT_TRUE(abi_.html_calls().empty());
}

TEST_F(DaemonHtmlEngineTest, NoCacheHandleStoresNothing) {
  std::unique_ptr<DaemonHtmlEngine> engine =
      NewEngine(/*with_abi=*/true, /*with_cache=*/false);
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  InlinePort port;
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(MarkdownRequest(), &port);
  if (rec != nullptr) {
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
  }
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, CallsOf("ps_html_store_write_params"));
}

// Serving conditions that hold without a volume handle are reported with
// that reason, once, never with an empty one.
TEST_F(DaemonHtmlEngineTest, NoCacheHandleIsTheLoggedReason) {
  std::unique_ptr<DaemonHtmlEngine> engine =
      NewEngine(/*with_abi=*/true, /*with_cache=*/false);
  ASSERT_TRUE(engine->serving());
  InlinePort port;
  for (int i = 0; i < 2; ++i) {
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(MarkdownRequest(), &port);
    if (rec != nullptr) rec->Finish(false);
  }
  const GoogleString logged = Logged();
  const size_t first = logged.find("serving is unavailable (");
  ASSERT_NE(GoogleString::npos, first) << logged;
  EXPECT_EQ(first,
            logged.find("serving is unavailable (no cache volume is open)"))
      << logged;
  EXPECT_EQ(GoogleString::npos,
            logged.find("serving is unavailable", first + 1))
      << logged;
}

// A handle source is asked at each use: while it has no handle nothing is
// read, written or removed, and once it has one the engine uses it, without
// being created again.
TEST_F(DaemonHtmlEngineTest, AHandleSourceIsAskedAtEachUse) {
  void* handle = nullptr;
  int asked = 0;
  DaemonHtmlEngine::Deps deps;
  deps.substrate.abi = &abi_;
  deps.substrate.cache = &volume_;  // Ignored when a source is set.
  deps.substrate.cache_source = [&handle, &asked]() {
    ++asked;
    return handle;
  };
  deps.purge_source = &source_;
  deps.statistics = &stats_;
  deps.timer = &timer_;
  deps.handler = &handler_;
  deps.limiter = &limiter_;
  deps.budget = &budget_;
  DaemonHtmlEngine::Config config = config_;
  config.policy_stamp = abi_.mutable_injection()->policy_stamp;
  DaemonHtmlEngine engine(config, deps);
  InlinePort port;

  // No handle: the store and the serve make no volume call.
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine.StartRecording(MarkdownRequest(), &port);
  if (rec != nullptr) {  // Report-only, then.
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
  }
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine.Serve(MarkdownRequest(), &port).kind);
  EXPECT_TRUE(abi_.serve_facts().empty());
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_LT(0, asked);

  // A handle now: the next store writes through it.
  handle = &volume_;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(&engine, &port, kOrigin, kOrigin, MarkdownRequest());
  EXPECT_EQ(1, CallsOf("ps_cache_write_headers_sidecar_site"));
  engine.Serve(MarkdownRequest(), &port);
  EXPECT_EQ(1u, abi_.serve_facts().size());
}

// An admin URL purge fences this process at once: the purge set it reads
// purges from learns of the purge only at its next poll, and a commit whose
// capture predates the purge must not survive until then.
// The table of files named with a hash does not know the files of a page from
// before it was made.
TEST_F(DaemonHtmlEngineTest, APageFromBeforeTheIntegrityPinsIsNotStored) {
  integrity_pins_created_ms_ = kNowMs;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  for (const int64 start_ms : {kNowMs - 2000, kNowMs + 2000}) {
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    facts.capture_start_ms = start_ms;
    Capture(engine.get(), &port, kOrigin, kOrigin, facts);
    EXPECT_EQ(start_ms > kNowMs ? 1 : 0,
              stats_.GetVariable("daemon_html_stored")->Get());
    timer_.AdvanceMs(2000);
  }
}

// The optimizer emptied its whole cache while a response was on its way:
// the page is from before, so it is not stored into the new cache.  A
// response that starts afterwards is stored.
TEST_F(DaemonHtmlEngineTest, AResponseFromBeforeTheCacheWasEmptiedIsNotStored) {
  int64 replaced_ms = 0;
  volume_replaced_ms_ = [&replaced_ms]() { return replaced_ms; };
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  class DeferringPort : public InlinePort {
   public:
    void RunBlocking(DaemonHtmlCommit commit) override {
      held = std::move(commit);
    }
    DaemonHtmlCommit held;
  } port;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.capture_start_ms = kNowMs - 2000;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  ASSERT_FALSE(port.held.empty());
  // The cache is emptied, and this process is on the new one.
  replaced_ms = kNowMs - 1000;
  port.held.Run();
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_purge_race_refused")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_stored")->Get());
  // An entry of that second or earlier counts as purged, a later one not.
  EXPECT_TRUE(engine->oracle()->Purged(
      "https://www.example.test/page",
      static_cast<uint32>((kNowMs - 1000) / 1000)));
  EXPECT_FALSE(engine->oracle()->Purged(
      "https://www.example.test/page", static_cast<uint32>(kNowMs / 1000)));
  // A capture that starts after the cache was emptied stores.
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  facts.capture_start_ms = kNowMs;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  port.held.Run();
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_stored")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_purge_race_refused")->Get());
}

TEST_F(DaemonHtmlEngineTest, AnAdminUrlPurgeFencesThisProcessAtOnce) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  class DeferringPort : public InlinePort {
   public:
    void RunBlocking(DaemonHtmlCommit commit) override {
      held = std::move(commit);
    }
    DaemonHtmlCommit held;
  } port;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.capture_start_ms = kNowMs - 2000;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  ASSERT_FALSE(port.held.empty());
  bool ok = false;
  engine->OnAdminPurge("https://WWW.example.test:443/page", false, kNowMs,
                       [&ok](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                         ok = o != DaemonHtmlPurgeOutcome::kFailed;
                       });
  EXPECT_TRUE(ok);
  // The source (the purge set) has not seen the purge yet.
  EXPECT_TRUE(source_.IsUrlValidIgnoringGlobal("https://www.example.test/page",
                                               kNowMs - 2000));
  port.held.Run();
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_purge_race_refused")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_stored")->Get());
  // A capture after the purge stores.
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  timer_.AdvanceMs(2000);
  facts.capture_start_ms = kNowMs + 2000;
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  port.held.Run();
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_stored")->Get());
}

TEST_F(DaemonHtmlEngineTest, TheInsertTimeTakesTheOriginsAge) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  InlinePort port;
  DaemonHtmlHeaderLines origin = kOrigin;
  origin.emplace_back("Age", "20");
  // A server stage dropped the Age line before the store snapshot.
  Capture(engine.get(), &port, origin, kOrigin, MarkdownRequest());
  bool found = false;
  for (const InjectedHtmlCall& c : abi_.html_calls()) {
    if (c.fn != "ps_html_store_write_params") continue;
    found = true;
    EXPECT_NE(c.args.end(), std::find(c.args.begin(), c.args.end(), "age=20"));
  }
  EXPECT_TRUE(found);
}

TEST_F(DaemonHtmlEngineTest, ARequestWithoutASiteIsNeitherStoredNorServed) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.site.clear();
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(facts, &port).kind);
  EXPECT_TRUE(abi_.serve_requests().empty());
}

TEST_F(DaemonHtmlEngineTest, ANullPortNeverStores) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->serving());
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(MarkdownRequest(), /*port=*/nullptr);
  ASSERT_NE(nullptr, rec);  // Reported, as report-only would.
  rec->set_status(200);
  rec->SetOriginHeaders(kOrigin);
  rec->AddBody(kBody, sizeof(kBody) - 1);
  rec->Finish(false);
  EXPECT_EQ(0, budget_.in_use());
  EXPECT_EQ(0, CallsOf("ps_html_store_write_params"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_serve_unavailable")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_evaluated")->Get());
}

TEST_F(DaemonHtmlEngineTest, AnOversizedBodyIsReportedRefusedForItsSize) {
  config_.max_bytes = 8;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  InlinePort port;
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_would_store")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_refused_size")->Get());
  EXPECT_EQ(0, budget_.in_use());
}

// Report-only keeps only the body's prefix.  A listed cookie's value that
// the page repeats past that, across two pieces, is still found: the report
// refuses the page as a store would.
TEST_F(DaemonHtmlEngineTest, ReportOnlyRefusesAnEchoPastTheKeptPrefix) {
  config_.mode = DaemonHtmlMode::kReportOnly;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesIgnorableOnly;
  abi_.ignorable_value = "GA1.2.1234567890";
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  for (const bool echoed : {false, true}) {
    abi_.Queue(kPsHtmlStoreActionWouldStore, "none");
    abi_.Queue(kPsHtmlStoreActionWouldStore, "none");
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.has_cookie = true;
    facts.cookie_lines = {"_ga=GA1.2.1234567890"};
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    const GoogleString value = echoed ? "GA1.2.1234567890" : "GA1.2.0000000000";
    const GoogleString body =
        StrCat("<html><body>", GoogleString(1100 * 1024, 'x'), "<p>", value,
               "</p></body></html>");
    const size_t split = body.find(value) + 5;
    rec->AddBody(body.data(), split);
    rec->AddBody(body.data() + split, body.size() - split);
    rec->set_body_ended();
    rec->Finish(false);
  }
  EXPECT_EQ(2, stats_.GetVariable("daemon_html_evaluated")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_would_store")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_refused")->Get());
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_refused_cookie_echo")->Get());
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
}

// The library refuses a page whose head does not end in the bytes it is
// given, so it is given a head of more than 64 KiB whole: the page is stored,
// and the report says it would be.
TEST_F(DaemonHtmlEngineTest, APageWithALongHeadIsStored) {
  abi_.reads_head = true;
  const GoogleString body =
      StrCat("<html><head><style>", GoogleString(70 * 1024, 'x'),
             "</style></head><body>hello</body></html>");
  for (const bool report_only : {false, true}) {
    config_.mode = report_only ? DaemonHtmlMode::kReportOnly
                               : DaemonHtmlMode::kServeVariants;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    const int action =
        report_only ? kPsHtmlStoreActionWouldStore : kPsHtmlStoreActionStore;
    abi_.Queue(action, "none");
    abi_.Queue(action, "none");
    InlinePort port;
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(MarkdownRequest(), &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    for (size_t i = 0; i < body.size(); i += 16000) {
      const StringPiece piece = StringPiece(body).substr(i, 16000);
      rec->AddBody(piece.data(), piece.size());
    }
    rec->set_body_ended();
    rec->Finish(false);
  }
  EXPECT_EQ(1, CallsOf("ps_html_store_write_params"));
  // Counted for the stored page and for the reported one.
  EXPECT_EQ(2, stats_.GetVariable("daemon_html_would_store")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_refused")->Get());
  EXPECT_EQ(0, budget_.in_use());
}

// A report keeps more than the first 64 KiB of a page only within half of
// the budget, gives it back, and keeps nothing after a piece that did not
// fit: the page's start is never passed with a hole in it.
TEST_F(DaemonHtmlEngineTest, AReportOfALongHeadStaysWithinHalfTheBudget) {
  config_.mode = DaemonHtmlMode::kReportOnly;
  abi_.reads_head = true;
  budget_.set_capacity(64 * 1024);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  const GoogleString free_part =
      StrCat("<html><head><style>", GoogleString(64 * 1024 - 19, 'x'));
  ASSERT_EQ(64u * 1024, free_part.size());
  const GoogleString more(30 * 1024, 'x');
  const GoogleString end = "</style></head><body></body></html>";
  InlinePort port;
  for (const bool finish : {true, false}) {
    abi_.Queue(kPsHtmlStoreActionWouldStore, "none");
    abi_.Queue(kPsHtmlStoreActionWouldStore, "none");
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(MarkdownRequest(), &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    rec->AddBody(free_part.data(), free_part.size());
    EXPECT_EQ(0, budget_.in_use());
    rec->AddBody(more.data(), more.size());
    EXPECT_EQ(30 * 1024, budget_.in_use());
    rec->AddBody(more.data(), more.size());  // more than half: not kept
    EXPECT_EQ(30 * 1024, budget_.in_use());
    rec->AddBody(end.data(), end.size());  // would fit, but not in its place
    EXPECT_EQ(30 * 1024, budget_.in_use());
    if (finish) {
      rec->set_body_ended();
      rec->Finish(false);
    }
    rec.reset();
    EXPECT_EQ(0, budget_.in_use());
  }
  EXPECT_EQ(1, stats_.GetVariable("daemon_html_refused")->Get());
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_would_store")->Get());
}

// The echo check of a body fed in pieces finds what one whole body shows,
// wherever the pieces meet, also percent-encoded, and finds nothing else.
TEST(DaemonHtmlCookieEchoScanTest, FindsAValueWhereverThePiecesMeet) {
  const std::vector<std::pair<GoogleString, GoogleString>> cookies = {
      {"_ga", "GA1.2.1234567890"}};
  for (const GoogleString& shown :
       {GoogleString("GA1.2.1234567890"), GoogleString("GA1%2E2%2E1234567890"),
        GoogleString("%47%41%31%2E%32%2E%31%32%33%34%35%36%37%38%39%30")}) {
    const GoogleString body = StrCat("<p>", shown, "</p>");
    for (size_t piece = 1; piece <= body.size(); ++piece) {
      DaemonHtmlCookieEchoScan scan;
      scan.Init(cookies);
      for (size_t i = 0; i < body.size(); i += piece) {
        scan.Add(StringPiece(body).substr(i, piece));
      }
      GoogleString name;
      EXPECT_TRUE(scan.Echoed({}, &name)) << shown << " in pieces of " << piece;
      EXPECT_EQ("_ga", name);
    }
  }
  DaemonHtmlCookieEchoScan scan;
  scan.Init(cookies);
  scan.Add("<p>GA1.2.123456789</p>");
  scan.Add("0");
  GoogleString name;
  EXPECT_FALSE(scan.Echoed({}, &name));
  EXPECT_TRUE(scan.Echoed({{"X-Visitor", "GA1.2.1234567890"}}, &name));
}

// The automaton finds exactly what a search of the text and of its
// percent-decoded form finds, for values that overlap each other and
// texts that hold escapes, fed in pieces of every size.  Most rounds
// plant a value form in the text, as it is or partly %XX-encoded, so both
// outcomes are seen.
TEST(DaemonHtmlCookieEchoScanTest, MatchesASearchOfTheTextAndItsDecodedForm) {
  auto hex = [](char c) {
    return (c >= '0' && c <= '9')   ? c - '0'
           : (c >= 'a' && c <= 'f') ? c - 'a' + 10
           : (c >= 'A' && c <= 'F') ? c - 'A' + 10
                                    : -1;
  };
  // PercentDecoded's reading: %XX with two hex digits is one byte.
  auto decoded = [&hex](const GoogleString& in) {
    GoogleString out;
    for (size_t i = 0; i < in.size(); ++i) {
      if (in[i] == '%' && i + 2 < in.size() && hex(in[i + 1]) >= 0 &&
          hex(in[i + 2]) >= 0) {
        out.push_back(static_cast<char>(hex(in[i + 1]) * 16 + hex(in[i + 2])));
        i += 2;
      } else {
        out.push_back(in[i]);
      }
    }
    return out;
  };
  const char kAlphabet[] = "ab%41";
  const char kHex[] = "0123456789ABCDEF";
  uint32_t seed = 12345;
  auto next = [&seed]() {
    seed = seed * 1103515245u + 12345u;
    return (seed >> 16) & 0x7fff;
  };
  auto random_text = [&](size_t n) {
    GoogleString t;
    for (size_t i = 0; i < n; ++i) t.push_back(kAlphabet[next() % 5]);
    return t;
  };
  int positives = 0;
  int negatives = 0;
  for (int round = 0; round < 400; ++round) {
    std::vector<std::pair<GoogleString, GoogleString>> cookies;
    const int count = 1 + next() % 3;
    for (int c = 0; c < count; ++c) {
      cookies.emplace_back(StrCat("c", c), random_text(8 + next() % 5));
    }
    GoogleString text = random_text(next() % 200);
    if (next() % 4 != 0) {
      // A value form, some of its bytes written as %XX, put somewhere in
      // the text (it may still not be found: a decoded form under the
      // minimum, or an escape the text around it completes).
      const GoogleString& value = cookies[next() % cookies.size()].second;
      const GoogleString form = next() % 2 == 0 ? value : decoded(value);
      GoogleString planted;
      for (const char c : form) {
        if (next() % 3 == 0) {
          const unsigned char u = static_cast<unsigned char>(c);
          planted.push_back('%');
          planted.push_back(kHex[u >> 4]);
          planted.push_back(kHex[u & 15]);
        } else {
          planted.push_back(c);
        }
      }
      text.insert(next() % (text.size() + 1), planted);
    }
    bool want = false;
    for (const auto& [name, value] : cookies) {
      for (const GoogleString& form : {value, decoded(value)}) {
        if (form.size() < 8) continue;
        want = want || text.find(form) != GoogleString::npos ||
               decoded(text).find(form) != GoogleString::npos;
      }
    }
    ++(want ? positives : negatives);
    for (const size_t piece :
         {size_t{1}, size_t{2}, size_t{3}, size_t{7}, size_t{1000}}) {
      DaemonHtmlCookieEchoScan scan;
      scan.Init(cookies);
      for (size_t i = 0; i < text.size(); i += piece) {
        scan.Add(StringPiece(text).substr(i, piece));
      }
      GoogleString name;
      EXPECT_EQ(want, scan.Echoed({}, &name))
          << "round " << round << " piece " << piece << " text " << text;
      // The same through a header value.
      DaemonHtmlCookieEchoScan headers;
      headers.Init(cookies);
      EXPECT_EQ(want, headers.Echoed({{"X-Visitor", text}}, &name)) << text;
    }
  }
  // Both outcomes are exercised.
  EXPECT_GT(positives, 100);
  EXPECT_GT(negatives, 100);
}

// A value that ends inside a longer value's beginning is found where the
// longer one breaks off, and a value inside a longer one where the longer
// one is complete.
TEST(DaemonHtmlCookieEchoScanTest, FindsAValueInsideAnother) {
  const std::vector<std::pair<GoogleString, GoogleString>> cookies = {
      {"long", "zabcdefghij"}, {"short", "abcdefgh"}};
  for (const GoogleString& text :
       {GoogleString("<p>zabcdefghX</p>"), GoogleString("<p>zabcdefgh</p>"),
        GoogleString("<p>zab%63defghX</p>")}) {
    for (size_t piece = 1; piece <= text.size(); ++piece) {
      DaemonHtmlCookieEchoScan scan;
      scan.Init(cookies);
      for (size_t i = 0; i < text.size(); i += piece) {
        scan.Add(StringPiece(text).substr(i, piece));
      }
      GoogleString name;
      EXPECT_TRUE(scan.Echoed({}, &name)) << text << " in pieces of " << piece;
      EXPECT_EQ("short", name) << text;
    }
    DaemonHtmlCookieEchoScan headers;
    headers.Init(cookies);
    GoogleString name;
    EXPECT_TRUE(headers.Echoed({{"X-Visitor", text}}, &name)) << text;
  }
}

// Listed cookie values longer together than the echo check reads make the
// request one with a blocking cookie: nothing is stored for it, and its
// lookup is refused too.  A value's percent-decoded form counts toward the
// total.
TEST_F(DaemonHtmlEngineTest, ListedValuesOverTheEchoCapacityBlock) {
  const size_t kMax = DaemonHtmlCookieEchoScan::kMaxNeedleBytes;
  EXPECT_EQ(kMax, DaemonHtmlCookieEchoScan::NeedleBytes(
                      {{"_ga", GoogleString(kMax, 'v')}}));
  // 2503 bytes as sent, 2501 decoded: under the cap alone, over it together.
  const GoogleString encoded = StrCat(GoogleString(2500, 'v'), "%41");
  EXPECT_EQ(2503u + 2501u,
            DaemonHtmlCookieEchoScan::NeedleBytes({{"_ga", encoded}}));
  for (const GoogleString& value : {GoogleString(kMax + 1, 'v'), encoded}) {
    SCOPED_TRACE(value.size());
    abi_.mutable_injection()->cookies.cookie_class =
        kPsHtmlCookiesIgnorableOnly;
    abi_.ignorable_value = value;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.has_cookie = true;
    facts.cookie_lines = {StrCat("_ga=", value)};
    const int64 before =
        stats_.GetVariable("daemon_html_refused_cookie_request")->Get();
    const int64 refused_before =
        stats_.GetVariable("daemon_html_refused")->Get();
    EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
    const DaemonHtmlServeResult served = engine->Serve(facts, &port);
    EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, served.kind);
    EXPECT_EQ("cookie_request", served.reason);
    // Once at the store and once at the lookup; only the store's count is
    // in daemon_html_refused.
    EXPECT_EQ(before + 2,
              stats_.GetVariable("daemon_html_refused_cookie_request")->Get());
    EXPECT_EQ(refused_before + 1,
              stats_.GetVariable("daemon_html_refused")->Get());
  }
  // Just under the cap together: listed, and stored as an anonymous request.
  abi_.ignorable_value = StrCat(GoogleString(2046, 'v'), "%41");
  EXPECT_EQ(kMax, DaemonHtmlCookieEchoScan::NeedleBytes(
                      {{"_ga", abi_.ignorable_value}}));
}

TEST_F(DaemonHtmlEngineTest, AnEntryStoredAgainIsRemovedOnTheNextRefusal) {
  // An entry this process removed, stored again by a peer process (the
  // injected removal leaves the volume as it is), then refused again.
  FakeVolumeEntry entry;
  entry.alternate_id = kPsSentinelOriginal;
  entry.body = kBody;
  entry.inserted_at = static_cast<uint32_t>(kNowMs / 1000 - 10);
  entry.max_age = 300;
  entry.origin_ct = "text/html";
  // Recorded under the credentialed policy, for a request the library did
  // not call anonymous (the store verdicts below carry no flag).
  entry.flags |= kPsFlagHtmlStoreV2;
  entry.has_hash = true;
  SHA256(reinterpret_cast<const uint8_t*>(kBody), sizeof(kBody) - 1,
         entry.hash);
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = entry;
  // An empty block, under this vhost's stamp.
  abi_.mutable_injection()->sidecar_read_rc = kPsOk;
  abi_.mutable_injection()->block_stamp =
      abi_.mutable_injection()->policy_stamp;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();

  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));

  // The same page, fresh and paired: the re-store is skipped.
  timer_.AdvanceMs(1000);
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));

  timer_.AdvanceMs(1000);
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
}

// One entry is shared by every port of a site: a store through one port
// clears what a refusal through another remembered, so the next refusal
// removes again.
TEST_F(DaemonHtmlEngineTest, TheRemovedSetIsKeyedWithoutThePort) {
  FakeVolumeEntry entry;
  entry.alternate_id = kPsSentinelOriginal;
  entry.body = kBody;
  entry.inserted_at = static_cast<uint32_t>(kNowMs / 1000 - 10);
  entry.max_age = 300;
  entry.origin_ct = "text/html";
  entry.has_hash = true;
  SHA256(reinterpret_cast<const uint8_t*>(kBody), sizeof(kBody) - 1,
         entry.hash);
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = entry;
  abi_.mutable_injection()->sidecar_read_rc = kPsOk;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts plain = MarkdownRequest();
  plain.accept_lines.clear();
  DaemonHtmlRequestFacts other_port = plain;
  other_port.host = "www.example.test:8443";

  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  Capture(engine.get(), &port, kOrigin, kOrigin, plain);
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));

  timer_.AdvanceMs(1000);
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, other_port);

  timer_.AdvanceMs(1000);
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  Capture(engine.get(), &port, kOrigin, kOrigin, plain);
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
}

// A path that does not start with "/" names no volume entry: nothing is
// read for it, and nothing is stored.
TEST_F(DaemonHtmlEngineTest, APathWithoutALeadingSlashNamesNoEntry) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.path = "page";
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(facts, &port).kind);
  EXPECT_TRUE(abi_.serve_facts().empty());
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
}

// The unsafe-method fence outlives any servable answer: it is kept twice
// the cap plus the longest grace window (an entry is servable until its age
// reaches the cap, grace included); without the 1.18 set, or in a mode
// without grace, the cap alone.
TEST_F(DaemonHtmlEngineTest, TheUnsafeFenceIsKeptForTheCapPlusGrace) {
  struct Case {
    const char* what;
    DaemonHtmlMode mode;
    bool markdown_grace_when_serving;
    bool set_18;
    int64 grace_s;
    int64 retention_s;
  };
  const Case kCases[] = {
      {"explicit grace", DaemonHtmlMode::kServeCachedHtml, false, true, 3600,
       2 * (600 + 3600)},
      {"auto grace, scope all", DaemonHtmlMode::kServeCachedHtml, false, true,
       -1, 2 * 600},
      {"no 1.18 set", DaemonHtmlMode::kServeCachedHtml, false, false, 3600,
       2 * 600},
      {"serve-variants", DaemonHtmlMode::kServeVariants, false, true, 3600,
       2 * 600},
      {"serve-variants, IIS", DaemonHtmlMode::kServeVariants, true, true, 3600,
       2 * (600 + 3600)},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.what);
    abi_.mutable_injection()->has_set_16 = true;
    abi_.mutable_injection()->has_set_17 = true;
    abi_.mutable_injection()->has_set_18 = c.set_18;
    config_.mode = c.mode;
    config_.markdown_grace_when_serving = c.markdown_grace_when_serving;
    config_.serve_scope = kPsHtmlServeScopeAll;
    config_.max_age_s = 600;
    config_.grace_s = c.grace_s;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    const int64 start_ms = timer_.NowMs();
    engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/page",
                                             start_ms);
    const uint32 stored_s = static_cast<uint32>(start_ms / 1000 - 1);
    timer_.AdvanceMs(c.retention_s * 1000 - 1);
    // Another fence's eviction pass leaves this one while it lasts.
    engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/q",
                                             timer_.NowMs());
    EXPECT_TRUE(engine->oracle()->UnsafeFenced("https://www.example.test/page",
                                               stored_s));
    timer_.AdvanceMs(1);
    EXPECT_FALSE(engine->oracle()->UnsafeFenced("https://www.example.test/page",
                                                stored_s));
  }
}

// The grace window is for serve-cached-html: in every other serving mode a
// lookup sends grace_s 0, even with an explicit DaemonHtmlCacheGrace.  IIS
// (markdown_grace_when_serving) keeps it for its Markdown copies in either
// serving mode.
TEST_F(DaemonHtmlEngineTest, GraceIsSentOnlyUnderServeCachedHtmlOrOnIis) {
  struct Case {
    const char* what;
    DaemonHtmlMode mode;
    bool markdown_grace_when_serving;
    uint32_t sent;
  };
  const Case kCases[] = {
      {"serve-variants", DaemonHtmlMode::kServeVariants, false, 0},
      {"serve-cached-html", DaemonHtmlMode::kServeCachedHtml, false, 600},
      {"serve-variants, IIS", DaemonHtmlMode::kServeVariants, true, 600},
      {"serve-cached-html, IIS", DaemonHtmlMode::kServeCachedHtml, true, 600},
  };
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.what);
    config_.mode = c.mode;
    config_.markdown_grace_when_serving = c.markdown_grace_when_serving;
    config_.grace_s = 600;
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.agent_class = 3;
    engine->Serve(facts, &port);
    ASSERT_FALSE(abi_.serve_requests().empty());
    EXPECT_EQ(c.sent, abi_.serve_requests()[0].grace_s);
  }
}

// IgnoreClientDirectives: with reload-html on the list the library is not
// told what the client said about caching, and the store decision still is.
TEST_F(DaemonHtmlEngineTest, AnIgnoredReloadDoesNotReachTheServeDecision) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.has_cache_control = true;
  facts.cache_control = "no-cache, no-store";
  facts.has_pragma = true;
  facts.pragma = "no-cache";
  for (const int ignored :
       {0, kIgnoreReloadFiles | kIgnoreNoTransform, +kIgnoreReloadHtml}) {
    SCOPED_TRACE(ignored);
    facts.ignored_client_directives = ignored;
    const bool honoured = (ignored & kIgnoreReloadHtml) == 0;
    abi_.ResetHtmlCalls();
    engine->Serve(facts, &port);
    ASSERT_FALSE(abi_.serve_requests().empty());
    const RecordedServeRequest& sent = abi_.serve_requests()[0];
    EXPECT_EQ(honoured, !sent.cache_control_null);
    EXPECT_EQ(honoured, !sent.pragma_null);

    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    Capture(engine.get(), &port, kOrigin, kOrigin, facts);
    ASSERT_FALSE(abi_.store_request_flags.empty());
    // The no-store bit of the library's store request flags.
    EXPECT_NE(0u, abi_.store_request_flags[0] & 8u);
  }
}

// A redirect for the URL of an entry past its lifetime removes it only
// where grace applies (serve-cached-html, or IIS in either serving mode);
// in serve-variants and report-only it is left, as a fresh entry is.
TEST_F(DaemonHtmlEngineTest, StaleRevocationOnlyWhereGraceApplies) {
  struct Case {
    const char* what;
    DaemonHtmlMode mode;
    bool markdown_grace_when_serving;
    int removed;
  };
  const Case kCases[] = {
      {"serve-variants", DaemonHtmlMode::kServeVariants, false, 0},
      {"serve-cached-html", DaemonHtmlMode::kServeCachedHtml, false, 1},
      {"serve-variants, IIS", DaemonHtmlMode::kServeVariants, true, 1},
      // Last: report-only may leave the queued store verdicts unread.
      {"report-only", DaemonHtmlMode::kReportOnly, false, 0},
  };
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  // Stored 10 seconds ago with a 5 second lifetime: past it.
  abi_.mutable_injection()->facts.stored_at =
      static_cast<uint32_t>(kNowMs / 1000 - 10);
  abi_.mutable_injection()->facts.lifetime_s = 5;
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.what);
    FakeVolumeEntry entry;
    entry.alternate_id = kPsSentinelOriginal;
    entry.body = kBody;
    entry.inserted_at = static_cast<uint32_t>(kNowMs / 1000 - 10);
    entry.max_age = 5;
    entry.origin_ct = "text/html";
    volume_.entries()[{
        FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
        kPsSentinelOriginal}] = entry;
    config_.mode = c.mode;
    config_.markdown_grace_when_serving = c.markdown_grace_when_serving;
    config_.grace_s = 600;
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.accept_lines.clear();
    Variable* stale = stats_.GetVariable("daemon_html_removed_stale_status");
    const int64 stale_before = stale->Get();
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionRefuse, "status");
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(302);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
    EXPECT_EQ(c.removed, CallsOf("ps_cache_remove_site"));
    EXPECT_EQ(stale_before + c.removed, stale->Get());
  }
}

// A URL purge is fenced even while no volume handle can be had.
TEST_F(DaemonHtmlEngineTest, AUrlPurgeWithoutAHandleIsStillFenced) {
  DaemonHtmlEngine::Deps deps;
  deps.substrate.abi = &abi_;
  deps.substrate.cache_source = []() -> void* { return nullptr; };
  deps.purge_source = &source_;
  deps.statistics = &stats_;
  deps.timer = &timer_;
  deps.handler = &handler_;
  deps.limiter = &limiter_;
  deps.budget = &budget_;
  DaemonHtmlEngine engine(config_, deps);
  bool ok = false;
  engine.OnAdminPurge("https://www.example.test/page", false, kNowMs,
                      [&ok](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                        ok = o != DaemonHtmlPurgeOutcome::kFailed;
                      });
  EXPECT_TRUE(ok);
  EXPECT_TRUE(engine.oracle()->Purged("https://www.example.test/page",
                                      static_cast<uint32>(kNowMs / 1000)));
  EXPECT_FALSE(engine.oracle()->Purged("https://www.example.test/other",
                                       static_cast<uint32>(kNowMs / 1000)));
}

// What an engine reports for one admin purge.
DaemonHtmlPurgeOutcome PurgeOutcome(DaemonHtmlEngine* engine, StringPiece url,
                                    bool global = false,
                                    GoogleString* reason = nullptr) {
  bool done = false;
  DaemonHtmlPurgeOutcome outcome = DaemonHtmlPurgeOutcome::kNotCleared;
  engine->OnAdminPurge(url, global, kNowMs,
                       [&](DaemonHtmlPurgeOutcome o, const GoogleString& r) {
                         done = true;
                         outcome = o;
                         if (reason != nullptr) *reason = r;
                       });
  EXPECT_TRUE(done) << url;
  return outcome;
}

// The file purge fence of the same server beside the engine: exactly one
// removal per key.
class DaemonHtmlEngineFileFenceTest : public DaemonHtmlEngineTest {
 protected:
  std::unique_ptr<DaemonFilePurgeFence> NewFence(
      DaemonHtmlEngine* engine, std::vector<GoogleString> sites = {kSite},
      std::unique_ptr<Source> source = std::make_unique<Source>()) {
    DaemonFilePurgeFence::Deps deps;
    deps.abi = &abi_;
    deps.cache_source = [this]() -> void* { return &volume_; };
    deps.sites = std::move(sites);
    deps.timer = &timer_;
    auto fence = std::make_unique<DaemonFilePurgeFence>(std::move(deps),
                                                        std::move(source));
    fence->set_engine(engine);
    return fence;
  }

  // Both observers asked, as the admin purge asks every observer of the
  // cache path; returns the removals made, as "host url".
  std::vector<GoogleString> PurgeBoth(DaemonHtmlEngine* engine,
                                      DaemonFilePurgeFence* fence,
                                      StringPiece url,
                                      DaemonHtmlPurgeOutcome* reply) {
    abi_.ResetHtmlCalls();
    // In this order: the arguments of a call have none.
    const DaemonHtmlPurgeOutcome by_engine = PurgeOutcome(engine, url);
    const DaemonHtmlPurgeOutcome by_fence = Purge(fence, url);
    *reply = CombineDaemonHtmlPurgeOutcomes(by_engine, by_fence);
    std::vector<GoogleString> removals;
    for (const InjectedHtmlCall& c : abi_.html_calls()) {
      if (c.fn == "ps_cache_remove_site" && c.args.size() == 4) {
        removals.push_back(StrCat(c.args[1], " ", c.args[0]));
      }
    }
    return removals;
  }

  static DaemonHtmlPurgeOutcome Purge(DaemonFilePurgeFence* fence,
                                      StringPiece url, bool global = false) {
    DaemonHtmlPurgeOutcome outcome = DaemonHtmlPurgeOutcome::kNotCleared;
    fence->OnAdminPurge(
        url, global, kNowMs,
        [&](DaemonHtmlPurgeOutcome o, const GoogleString&) { outcome = o; });
    return outcome;
  }

  // A request for the site, and the refresh it asks for: the fence has
  // read the site's purge time.
  static void ReadEpoch(DaemonFilePurgeFence* fence) {
    fence->Covers(kSite, "https", "warm.test", "/", 0);
    fence->Refresh();
  }
};

TEST_F(DaemonHtmlEngineFileFenceTest, TheEngineReportsWhetherItRemoves) {
  EXPECT_TRUE(NewEngine()->RemovesOnAdminPurge());
  config_.mode = DaemonHtmlMode::kReportOnly;
  EXPECT_FALSE(NewEngine()->RemovesOnAdminPurge());
}

TEST_F(DaemonHtmlEngineFileFenceTest, OnTheDefaultPortTheEngineRemovesOnce) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->RemovesOnAdminPurge());
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  DaemonHtmlPurgeOutcome reply;
  EXPECT_EQ(std::vector<GoogleString>({"www.example.test /a.css"}),
            PurgeBoth(engine.get(), fence.get(),
                      "https://www.example.test/a.css", &reply));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared, reply);
  // The fence still fences the URL in this process, and only that URL.
  ReadEpoch(fence.get());
  EXPECT_TRUE(fence->Covers(kSite, "https", "www.example.test", "/a.css",
                            static_cast<uint32>(kNowMs / 1000)));
  EXPECT_FALSE(fence->Covers(kSite, "https", "www.example.test", "/b.css",
                             static_cast<uint32>(kNowMs / 1000)));
}

// A purge of everything: the engine at serve-variants writes the purge time
// for the site, and the fence of the same server writes nothing, then or
// on its refresh.
TEST_F(DaemonHtmlEngineFileFenceTest,
       WhereTheEngineActsOnlyItWritesThePurgeTime) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->RemovesOnAdminPurge());
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  const int writes = CallsOf("ps_cache_write_site_purge_epoch");
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            PurgeOutcome(engine.get(), "https://www.example.test/*", true));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            Purge(fence.get(), "https://www.example.test/*", true));
  ReadEpoch(fence.get());
  EXPECT_EQ(writes + 1, CallsOf("ps_cache_write_site_purge_epoch"));
  // Covered in this process all the same.
  EXPECT_TRUE(fence->Covers(kSite, "https", "www.example.test", "/a.css",
                            static_cast<uint32>(kNowMs / 1000)));
}

// A purge of everything is on record when a serving process starts.  The
// read it asks for at start, run once the engine is set, leaves the purge
// time to the engine; run before, the fence writes the same time itself.
TEST_F(DaemonHtmlEngineFileFenceTest,
       TheReadAskedForAtStartLeavesThePurgeTimeToTheEngine) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_TRUE(engine->RemovesOnAdminPurge());
  for (const bool engine_set : {true, false}) {
    SCOPED_TRACE(engine_set ? "engine set" : "engine not set yet");
    auto source = std::make_unique<Source>();
    source->purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 5000);
    std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(
        engine_set ? engine.get() : nullptr, {kSite}, std::move(source));
    const int writes = CallsOf("ps_cache_write_site_purge_epoch");
    fence->RequestRead();
    fence->Refresh();
    EXPECT_EQ(writes + (engine_set ? 0 : 1),
              CallsOf("ps_cache_write_site_purge_epoch"));
    // Read either way: a later file is not covered.
    EXPECT_FALSE(fence->Covers(kSite, "https", "www.example.test", "/a.css",
                               static_cast<uint32>(kNowMs / 1000) + 1));
  }
}

TEST_F(DaemonHtmlEngineFileFenceTest, BelowServeVariantsTheFenceWritesIt) {
  config_.mode = DaemonHtmlMode::kReportOnly;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  const int writes = CallsOf("ps_cache_write_site_purge_epoch");
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(engine.get(), "https://www.example.test/*", true));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            Purge(fence.get(), "https://www.example.test/*", true));
  EXPECT_EQ(writes + 1, CallsOf("ps_cache_write_site_purge_epoch"));
}

// A host that is not one of the engine's configured names, with nothing
// stored: the engine reports not cleared for a host it does not own, and
// the fence, which left the removal to it, says nothing was stored.
TEST_F(DaemonHtmlEngineFileFenceTest, AnUnlistedHostWithNothingIsNoneStored) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  abi_.mutable_injection()->remove_rc = kPsErrNotFound;
  DaemonHtmlPurgeOutcome reply;
  EXPECT_EQ(
      std::vector<GoogleString>({"other.test /a.css"}),
      PurgeBoth(engine.get(), fence.get(), "https://other.test/a.css", &reply));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNoneStored, reply);
}

// Server records that share a configuration: the key under the engine's
// own site is left to the engine wherever that site is in the list.
TEST_F(DaemonHtmlEngineFileFenceTest, TheEnginesSiteIsLeftToItInAnyPlace) {
  const char kOther[] =
      "aa0942729434a062e91650377ed9ccf92bd3d92dc590bbb9b3ee5210ddcd4542";
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  std::unique_ptr<DaemonFilePurgeFence> fence =
      NewFence(engine.get(), {kOther, kSite});
  DaemonHtmlPurgeOutcome reply;
  PurgeBoth(engine.get(), fence.get(), "https://www.example.test/a.css",
            &reply);
  int under_other = 0;
  int under_engine_site = 0;
  for (const InjectedHtmlCall& c : abi_.html_calls()) {
    if (c.fn != "ps_cache_remove_site" || c.args.size() != 4) continue;
    if (c.args[3] == kOther) ++under_other;
    if (c.args[3] == kSite) ++under_engine_site;
  }
  EXPECT_EQ(1, under_other);
  EXPECT_EQ(1, under_engine_site);
}

TEST_F(DaemonHtmlEngineFileFenceTest, OnAnotherPortEachRemovesItsOwnKey) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  DaemonHtmlPurgeOutcome reply;
  EXPECT_EQ(std::vector<GoogleString>(
                {"www.example.test /a.css", "www.example.test:8080 /a.css"}),
            PurgeBoth(engine.get(), fence.get(),
                      "https://www.example.test:8080/a.css", &reply));
}

TEST_F(DaemonHtmlEngineFileFenceTest, BelowServeVariantsTheFenceRemoves) {
  config_.mode = DaemonHtmlMode::kReportOnly;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  std::unique_ptr<DaemonFilePurgeFence> fence = NewFence(engine.get());
  DaemonHtmlPurgeOutcome reply;
  EXPECT_EQ(std::vector<GoogleString>({"www.example.test /a.css"}),
            PurgeBoth(engine.get(), fence.get(),
                      "https://www.example.test/a.css", &reply));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared, reply);
}

TEST(DaemonHtmlPurgeOutcomeTest, NamesAndTheStrongestWins) {
  using O = DaemonHtmlPurgeOutcome;
  EXPECT_STREQ("not_cleared", DaemonHtmlPurgeOutcomeName(O::kNotCleared));
  EXPECT_STREQ("none_stored", DaemonHtmlPurgeOutcomeName(O::kNoneStored));
  EXPECT_STREQ("cleared", DaemonHtmlPurgeOutcomeName(O::kCleared));
  EXPECT_STREQ("failed", DaemonHtmlPurgeOutcomeName(O::kFailed));
  const O kOrder[] = {O::kNotCleared, O::kNoneStored, O::kCleared, O::kFailed};
  for (size_t i = 0; i < 4; ++i) {
    for (size_t j = 0; j < 4; ++j) {
      EXPECT_EQ(kOrder[std::max(i, j)],
                CombineDaemonHtmlPurgeOutcomes(kOrder[i], kOrder[j]))
          << i << " " << j;
    }
  }
}

// A URL purge: removed, nothing stored for one of the site's own names,
// nothing this engine can vouch for, or a failed removal.
TEST_F(DaemonHtmlEngineTest, AUrlPurgeReportsWhatTheRemovalDid) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            PurgeOutcome(engine.get(), "https://www.example.test/page"));

  abi_.mutable_injection()->remove_rc = kPsErrNotFound;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNoneStored,
            PurgeOutcome(engine.get(), "https://www.example.test/page"));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNoneStored,
            PurgeOutcome(engine.get(), "https://WWW.example.test:443/page"));
  // Another host's "not found" says nothing about that host.
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(engine.get(), "https://other.example.test/page"));

  abi_.mutable_injection()->remove_rc = kPsErrInvalidArg;
  GoogleString reason;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kFailed,
            PurgeOutcome(engine.get(), "https://www.example.test/page", false,
                         &reason));
  EXPECT_FALSE(reason.empty());

  // The removal does not run: no scheme, or a target naming no entry.
  const int removals = CallsOf("ps_cache_remove_site");
  abi_.mutable_injection()->remove_rc = kPsOk;
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(engine.get(), "www.example.test/page"));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(engine.get(), "https://www.example.test?q=1"));
  EXPECT_EQ(removals, CallsOf("ps_cache_remove_site"));
}

TEST_F(DaemonHtmlEngineTest, APurgeThatDoesNotRunIsNotCleared) {
  std::unique_ptr<DaemonHtmlEngine> no_handle =
      NewEngine(/*with_abi=*/true, /*with_cache=*/false);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(no_handle.get(), "https://www.example.test/page"));
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(no_handle.get(), "https://www.example.test/*", true));
  std::unique_ptr<DaemonHtmlEngine> no_library = NewEngine(/*with_abi=*/false);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(no_library.get(), "https://www.example.test/page"));
  config_.mode = DaemonHtmlMode::kReportOnly;
  std::unique_ptr<DaemonHtmlEngine> report_only = NewEngine();
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kNotCleared,
            PurgeOutcome(report_only.get(), "https://www.example.test/page"));
  EXPECT_EQ(
      DaemonHtmlPurgeOutcome::kNotCleared,
      PurgeOutcome(report_only.get(), "https://www.example.test/*", true));
}

// A purge of everything: cleared when the purge time was written, failed
// when the write failed.
TEST_F(DaemonHtmlEngineTest, APurgeOfEverythingReportsTheEpochWrite) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            PurgeOutcome(engine.get(), "https://www.example.test/*", true));
  abi_.mutable_injection()->epoch_write_rc = kPsErrInvalidArg;
  GoogleString reason;
  EXPECT_EQ(
      DaemonHtmlPurgeOutcome::kFailed,
      PurgeOutcome(engine.get(), "https://www.example.test/*", true, &reason));
  EXPECT_FALSE(reason.empty());
}

// Two engines on one cache path, sites A and B: each purge reaches both,
// each removes under its own site, and the answer is the strongest report.
TEST_F(DaemonHtmlEngineTest, TwoEnginesOnOnePathCombineTheirReports) {
  config_.host_names.primary = "a.example.test";
  config_.site = "site-a";
  std::unique_ptr<DaemonHtmlEngine> a = NewEngine();
  config_.host_names.primary = "b.example.test";
  config_.site = "site-b";
  std::unique_ptr<DaemonHtmlEngine> b = NewEngine();
  // The removal's answer for each engine, in turn.
  auto purge = [&](StringPiece url, int rc_a, int rc_b) {
    abi_.mutable_injection()->remove_rc = rc_a;
    const DaemonHtmlPurgeOutcome from_a = PurgeOutcome(a.get(), url);
    abi_.mutable_injection()->remove_rc = rc_b;
    const DaemonHtmlPurgeOutcome from_b = PurgeOutcome(b.get(), url);
    return CombineDaemonHtmlPurgeOutcomes(
        CombineDaemonHtmlPurgeOutcomes(DaemonHtmlPurgeOutcome::kNotCleared,
                                       from_a),
        from_b);
  };
  // A host of the path that has no engine: neither "not found" vouches.
  EXPECT_EQ(
      DaemonHtmlPurgeOutcome::kNotCleared,
      purge("https://c.example.test/page", kPsErrNotFound, kPsErrNotFound));
  // B with an entry under B's site.
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            purge("https://b.example.test/page", kPsErrNotFound, kPsOk));
  // B with no entry: B says nothing was stored.
  EXPECT_EQ(
      DaemonHtmlPurgeOutcome::kNoneStored,
      purge("https://b.example.test/page", kPsErrNotFound, kPsErrNotFound));
  // One fails, one clears.
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kFailed,
            purge("https://b.example.test/page", kPsErrInvalidArg, kPsOk));
  // Each engine removed under its own site.
  std::vector<GoogleString> sites;
  for (const InjectedHtmlCall& c : abi_.html_calls()) {
    if (c.fn == "ps_cache_remove_site" && c.args.size() == 4) {
      sites.push_back(c.args[3]);
    }
  }
  ASSERT_EQ(8u, sites.size());
  for (size_t i = 0; i < sites.size(); ++i) {
    EXPECT_EQ(i % 2 == 0 ? "site-a" : "site-b", sites[i]) << i;
  }
}

// A purge of a URL with no path purges the root: it is removed and fenced
// as "/".
TEST_F(DaemonHtmlEngineTest, APurgeWithoutAPathPurgesTheRoot) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  bool ok = false;
  engine->OnAdminPurge("https://www.example.test", false, kNowMs,
                       [&ok](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                         ok = o != DaemonHtmlPurgeOutcome::kFailed;
                       });
  EXPECT_TRUE(ok);
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_TRUE(engine->oracle()->Purged("https://www.example.test/",
                                       static_cast<uint32>(kNowMs / 1000)));
}

// The epoch is written again to a volume that replaced the one it was
// written to.
TEST_F(DaemonHtmlEngineTest, AReplacedVolumeGetsTheEpochAgain) {
  source_.purge_set.UpdateGlobalInvalidationTimestampMs(kNowMs - 5000);
  FakeDaemonVolume replacement;
  void* handle = &volume_;
  DaemonHtmlEngine::Deps deps;
  deps.substrate.abi = &abi_;
  deps.substrate.cache_source = [&handle]() { return handle; };
  deps.purge_source = &source_;
  deps.statistics = &stats_;
  deps.timer = &timer_;
  deps.handler = &handler_;
  deps.limiter = &limiter_;
  deps.budget = &budget_;
  DaemonHtmlEngine engine(config_, deps);
  EXPECT_EQ(1, CallsOf("ps_cache_write_site_purge_epoch"));
  engine.OnPurgePollTick();
  EXPECT_EQ(1, CallsOf("ps_cache_write_site_purge_epoch"));
  handle = &replacement;
  engine.OnPurgePollTick();
  EXPECT_EQ(2, CallsOf("ps_cache_write_site_purge_epoch"));
}

// --- serve-cached-html and the 1.15 set -------------------------------

// The 1.15 fields of a sidecar write, by the struct size the engine stamped
// (the first argument the fake records).
GoogleString SidecarWriteSize(const InjectedVerdictDaemonAbi& abi) {
  for (const InjectedHtmlCall& c : abi.html_calls()) {
    if (c.fn == "ps_cache_write_headers_sidecar_site" && !c.args.empty()) {
      return c.args[0];
    }
  }
  return "";
}

// Without the 1.15 set, serve-cached-html runs report-only on every server:
// the library is never asked to serve, nothing is stored, each lookup and
// each HTML response counts daemon_html_serve_cached_html_unavailable, and
// one warning says why.
TEST_F(DaemonHtmlEngineTest, ServeCachedHtmlRunsReportOnlyBelowFifteen) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->has_set_15 = false;
  abi_.mutable_injection()->unavailable_reason_15 =
      "the optimizer library reports C API 1.14";
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_NE(DaemonHtmlMode::kServeCachedHtml, engine->effective_mode());
  // Not serving, and the admin status names the mode the vhost runs.
  EXPECT_FALSE(engine->serving());
  EXPECT_STREQ("report-only", engine->BreakerModeName());
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.agent_class = 3;
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(facts, &port).kind);
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_TRUE(abi_.serve_facts().empty());
  EXPECT_EQ(0, CallsOf("ps_cache_read_alternate_site"));

  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  // The lookup and the response.
  EXPECT_EQ(
      2,
      stats_.GetVariable("daemon_html_serve_cached_html_unavailable")->Get());
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, stats_.GetVariable("daemon_html_stored")->Get());
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_NE(GoogleString::npos, Logged().find("agent serving is off"));
  EXPECT_NE(GoogleString::npos, Logged().find("C API 1.14"));
  // Once per state: the next response counts, and logs nothing more.
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  engine->OnPurgePollTick();
  EXPECT_EQ(
      3,
      stats_.GetVariable("daemon_html_serve_cached_html_unavailable")->Get());
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));

  // The set is read on every tick.  A real binding is fixed when the library
  // is loaded, so in a server only a restart changes it; the fake flips.
  // The tick that reads the state logs only the 1.15 warning: never that
  // the library and worker allow serving.
  EXPECT_EQ(GoogleString::npos, Logged().find("allow serving"));

  abi_.mutable_injection()->has_set_15 = true;
  engine->OnPurgePollTick();
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, engine->effective_mode());
  EXPECT_STREQ("serve-cached-html", engine->BreakerModeName());
}

// With the 1.15 set, serve-cached-html sends mode 3 with the 1.15 request:
// the scope, the agent class, the cap, the stamp, always fresh-only, the
// conditional bit for a request that arrived with a validator, and the
// explicit-public bit; the structs at their 1.15 sizes.  A Markdown
// fall-through is classified once more for the page, with html_fallback.
TEST_F(DaemonHtmlEngineTest, ServeCachedHtmlSendsTheFifteenRequest) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.max_age_s = 120;
  config_.credentialed = kPsHtmlCredentialedExplicitPublic;
  config_.policy_stamp = 0x77;
  abi_.mutable_injection()->has_set_15 = true;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, engine->effective_mode());
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.agent_class = 3;
  facts.has_if_modified_since = true;
  facts.if_modified_since = "Mon, 01 Jan 2024 00:00:00 GMT";
  engine->Serve(facts, &port);
  // The Markdown classification, then the page's.
  ASSERT_EQ(2u, abi_.serve_requests().size());
  EXPECT_NE(0u, abi_.serve_requests()[1].request_flags &
                    kPsHtmlServeRequestHtmlFallback);
  const RecordedServeRequest& r = abi_.serve_requests()[0];
  EXPECT_EQ(kPsHtmlCacheServeCachedHtml, r.mode);
  EXPECT_EQ(kPsHtmlServeRequestSize17, r.struct_size);
  EXPECT_EQ(kPsHtmlServeRequestFreshOnly | kPsHtmlServeRequestConditional |
                kPsHtmlServeRequestExplicitPublic,
            r.request_flags &
                (kPsHtmlServeRequestFreshOnly | kPsHtmlServeRequestConditional |
                 kPsHtmlServeRequestExplicitPublic |
                 kPsHtmlServeRequestHtmlFallback));
  EXPECT_EQ(kPsHtmlServeScopeAll, r.serve_scope);
  EXPECT_EQ(3, r.agent_class);
  EXPECT_EQ(120u, r.html_max_lifetime_s);
  EXPECT_EQ(0x77u, r.policy_stamp);
  ASSERT_FALSE(abi_.serve_facts().empty());
  EXPECT_EQ(kPsHtmlStoredFactsSize17, abi_.serve_facts()[0].struct_size);

  // No validator: no conditional bit; fresh-only stays.
  engine->Serve(MarkdownRequest(), &port);
  ASSERT_EQ(4u, abi_.serve_requests().size());
  EXPECT_EQ(0u, abi_.serve_requests()[2].request_flags &
                    kPsHtmlServeRequestConditional);
  EXPECT_NE(0u, abi_.serve_requests()[2].request_flags &
                    kPsHtmlServeRequestFreshOnly);

  // A verdict to serve the stored page on the Markdown classification (no
  // html_fallback) is a library defect: it falls through.
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough,
            engine->Serve(MarkdownRequest(), &port).kind);

  // The store side: mode 3, the explicit-public bit, the 1.15 sidecar size.
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  ASSERT_FALSE(abi_.store_modes.empty());
  EXPECT_EQ(kPsHtmlCacheServeCachedHtml, abi_.store_modes[0]);
  EXPECT_NE(0u,
            abi_.store_request_flags[0] & kPsHtmlStoreRequestExplicitPublic);
  EXPECT_EQ(IntegerToString(static_cast<int>(sizeof(PsSidecarWriteParams))),
            SidecarWriteSize(abi_));
  EXPECT_EQ(
      0,
      stats_.GetVariable("daemon_html_serve_cached_html_unavailable")->Get());
  EXPECT_EQ(0, handler_.MessagesOfType(kWarning));
}

// The split serve (a server that must not block its event thread): the
// reads may run on another thread between PrepareServe and FinishServe, and
// the purge fence and the clock are read when FinishServe runs, so a purge
// or the passing of time in between is seen.
TEST_F(DaemonHtmlEngineTest, FinishServeJudgesFenceAndFreshnessWhenItRuns) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAll;
  abi_.mutable_injection()->has_set_15 = true;
  abi_.mutable_injection()->wants_markdown = 0;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines = {"text/html"};
  facts.agent_class = 3;
  DaemonHtmlEngine::PendingServe pending = engine->PrepareServe(facts, &port);
  ASSERT_TRUE(pending.needs_read());
  std::thread reader([&pending] { pending.Read(); });
  reader.join();
  EXPECT_FALSE(pending.needs_read());
  EXPECT_TRUE(abi_.serve_requests().empty());
  timer_.AdvanceMs(5000);
  engine->oracle()->NoteUrlPurge("https://www.example.test/page",
                                 timer_.NowMs());
  const DaemonHtmlServeResult result = engine->FinishServe(std::move(pending));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, result.kind);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  EXPECT_EQ(static_cast<uint32_t>(kNowMs / 1000 + 5),
            abi_.serve_requests()[0].now_seconds);
  ASSERT_EQ(1u, abi_.serve_facts().size());
  EXPECT_NE(0u, abi_.serve_facts()[0].flags & kPsHtmlFactsPurged);

  // Dropped before it is finished (a client that went away): its reads are
  // freed, and nothing is classified.
  {
    DaemonHtmlEngine::PendingServe dropped = engine->PrepareServe(facts, &port);
    dropped.Read();
  }
  EXPECT_EQ(1u, abi_.serve_requests().size());

  // Decided at once: nothing to read.  Under scope agents an unknown agent
  // is pre-gated.
  config_.serve_scope = kPsHtmlServeScopeAgents;
  std::unique_ptr<DaemonHtmlEngine> agents = NewEngine();
  facts.agent_class = 0;
  DaemonHtmlEngine::PendingServe gated = agents->PrepareServe(facts, &port);
  EXPECT_FALSE(gated.needs_read());
  EXPECT_EQ("scope", agents->FinishServe(std::move(gated)).reason);
}

// serve-variants on a 1.15 library: mode 2 at the full size, never
// fresh-only, and the explicit-public bit only when configured.
TEST_F(DaemonHtmlEngineTest, ServeVariantsOnAFifteenLibrarySendsModeTwo) {
  abi_.mutable_injection()->has_set_15 = true;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, engine->effective_mode());
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.has_if_none_match = true;
  facts.if_none_match = "\"x\"";
  engine->Serve(facts, &port);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  const RecordedServeRequest& r = abi_.serve_requests()[0];
  EXPECT_EQ(kPsHtmlCacheServeVariants, r.mode);
  EXPECT_EQ(kPsHtmlServeRequestSize17, r.struct_size);
  EXPECT_EQ(0u, r.request_flags & (kPsHtmlServeRequestFreshOnly |
                                   kPsHtmlServeRequestConditional |
                                   kPsHtmlServeRequestExplicitPublic));
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  ASSERT_FALSE(abi_.store_modes.empty());
  EXPECT_EQ(kPsHtmlCacheServeVariants, abi_.store_modes[0]);
  EXPECT_EQ(0u,
            abi_.store_request_flags[0] & kPsHtmlStoreRequestExplicitPublic);
}

// serve-variants on a 1.14 library runs report-only too, whatever the
// credentialed-policy settings: one warning, nothing stored or served, each
// HTML response counted as daemon_html_serve_unavailable, and the library
// never told explicit-public.
TEST_F(DaemonHtmlEngineTest, ServeVariantsRunsReportOnlyBelowFifteen) {
  abi_.mutable_injection()->has_set_15 = false;
  for (const int credentialed :
       {kPsHtmlCredentialedAnonymousOnly, kPsHtmlCredentialedExplicitPublic}) {
    const int warnings = handler_.MessagesOfType(kWarning);
    const int64 unavailable =
        stats_.GetVariable("daemon_html_serve_unavailable")->Get();
    config_.credentialed = credentialed;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    engine->Serve(MarkdownRequest(), &port);
    EXPECT_TRUE(abi_.serve_requests().empty());
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
    engine->OnPurgePollTick();
    EXPECT_EQ(warnings + 1, handler_.MessagesOfType(kWarning));
    // The lookup and the response.
    EXPECT_EQ(unavailable + 2,
              stats_.GetVariable("daemon_html_serve_unavailable")->Get());
    EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  }
  EXPECT_NE(GoogleString::npos, Logged().find("agent serving is off"));
  // The 1.14 library is never told explicit-public.
  ASSERT_FALSE(abi_.store_request_flags.empty());
  for (uint32_t flags : abi_.store_request_flags) {
    EXPECT_EQ(0u, flags & kPsHtmlStoreRequestExplicitPublic);
  }
  EXPECT_EQ(
      0,
      stats_.GetVariable("daemon_html_serve_cached_html_unavailable")->Get());
}

// A request whose only cookie is an analytics one (Cookie: _ga=GA1.2.3).
// Below 1.15 nothing is served, and the report-only judgement of the
// response gets the port's has_cookie, as the earlier rule has it; no
// cookie is classified.
TEST_F(DaemonHtmlEngineTest, AnAnalyticsCookieAloneStillCountsBelowFifteen) {
  abi_.mutable_injection()->has_set_15 = false;
  config_.ignore_cookies = true;  // the default: the built-in list
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  ASSERT_FALSE(abi_.HasHtmlServe15Set());
  InlinePort port;
  const DaemonHtmlRequestFacts facts = AnalyticsCookieRequest();
  engine->Serve(facts, &port);
  EXPECT_TRUE(abi_.serve_requests().empty());
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  Capture(engine.get(), &port, kOrigin, kOrigin, facts);
  ASSERT_FALSE(abi_.store_request_flags.empty());
  for (uint32_t flags : abi_.store_request_flags) {
    EXPECT_NE(0u, flags & kStoreRequestHasCookieBit);
  }
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, CallsOf("ps_html_classify_cookies"));
  EXPECT_EQ(0, CallsOf("ps_html_request_guard"));
}

// With 1.15, in serve-variants: the library sorts the Cookie lines, and an
// ignorable-only request is anonymous on both sides.
TEST_F(DaemonHtmlEngineTest, AnAnalyticsCookieAloneIsAnonymousOnFifteen) {
  abi_.mutable_injection()->has_set_15 = true;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesIgnorableOnly;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, engine->effective_mode());
  ExpectAnalyticsCookieFlag(engine.get(), /*cookie_flag=*/false);
  EXPECT_EQ(kPsHtmlServeRequestSize17, abi_.serve_requests()[0].struct_size);
  // Once for the serve, once for the capture, each with the Cookie line.
  EXPECT_EQ(2, CallsOf("ps_html_classify_cookies"));
  EXPECT_EQ(2, CallsOf("ps_html_request_guard"));
}

// With 1.15, a blocking cookie under anonymous-only: nothing is read,
// classified or stored, and the refusal is counted.
TEST_F(DaemonHtmlEngineTest, ABlockingCookieReadsAndStoresNothingOnFifteen) {
  abi_.mutable_injection()->has_set_15 = true;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesBlocking;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlRequestFacts facts = AnalyticsCookieRequest();
  const DaemonHtmlServeResult served = engine->Serve(facts, &port);
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, served.kind);
  EXPECT_EQ("cookie_request", served.reason);
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_EQ(0, CallsOf("ps_cache_read_alternate_site"));
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_TRUE(abi_.store_request_flags.empty());
  EXPECT_EQ(2, stats_.GetVariable("daemon_html_refused_cookie_request")->Get());
}

// A Cookie line the port could not show (a Cookie2 line only) is blocking.
TEST_F(DaemonHtmlEngineTest, ACookieWithoutLinesIsBlockingOnFifteen) {
  abi_.mutable_injection()->has_set_15 = true;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.has_cookie = true;
  EXPECT_EQ("cookie_request", engine->Serve(facts, &port).reason);
  EXPECT_EQ(0, CallsOf("ps_html_classify_cookies"));
}

// Either ignore-cookie setting away from its default needs 1.15: below it
// nothing is stored or served at all, and the engine says so once.  With
// 1.15 it is applied and nothing is logged.
TEST_F(DaemonHtmlEngineTest, ANonDefaultIgnoreCookieSettingAppliedOnlyOn15) {
  abi_.mutable_injection()->has_set_15 = false;
  for (int which = 0; which < 2; ++which) {
    const int before = handler_.MessagesOfType(kWarning);
    const size_t mark = Logged().size();
    config_.ignore_cookies = which != 0;
    config_.ignore_cookie.clear();
    if (which != 0) config_.ignore_cookie.push_back("_my_ab");
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
    Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
    engine->OnPurgePollTick();
    EXPECT_EQ(before + 1, handler_.MessagesOfType(kWarning)) << which;
    const GoogleString logged = Logged().substr(mark);
    EXPECT_NE(GoogleString::npos,
              logged.find("agent serving is off: the optimizer library is "
                          "older than C API 1.15"))
        << which;
  }
  abi_.mutable_injection()->has_set_15 = true;
  const int before = handler_.MessagesOfType(kWarning);
  config_.ignore_cookies = false;
  config_.ignore_cookie = {"_my_ab"};
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  engine->OnPurgePollTick();
  EXPECT_EQ(before, handler_.MessagesOfType(kWarning));
}

// With the 1.15 set, an engine whose configuration has no policy stamp
// (its settings were never applied) stores and serves nothing.
TEST_F(DaemonHtmlEngineTest, NoPolicyStampStoresAndServesNothingOnFifteen) {
  abi_.mutable_injection()->has_set_15 = true;
  apply_stamp_ = false;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_FALSE(engine->serving());
  InlinePort port;
  engine->Serve(MarkdownRequest(), &port);
  EXPECT_TRUE(abi_.serve_requests().empty());
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// Configuration load: each addition through the library's guard, the list
// kept as a sorted set, the stamp computed; a refused addition is named.
TEST_F(DaemonHtmlEngineTest, ApplyPolicySettingsGuardsAndStamps) {
  DaemonHtmlEngine::Config config;
  config.ignore_cookie = {"utm_src", "abtest_*", "utm_src"};
  GoogleString error;
  // Below 1.15: no effect, no call, no stamp.
  abi_.mutable_injection()->has_set_15 = false;
  EXPECT_TRUE(DaemonHtmlEngine::ApplyPolicySettings(abi_, &config, &error));
  EXPECT_EQ(0u, config.policy_stamp);
  EXPECT_EQ(0, CallsOf("ps_html_ignore_cookie_guard"));
  EXPECT_EQ(0, CallsOf("ps_html_policy_stamp"));
  EXPECT_EQ((std::vector<GoogleString>{"abtest_*", "utm_src"}),
            config.ignore_cookie);

  abi_.mutable_injection()->has_set_15 = true;
  EXPECT_TRUE(DaemonHtmlEngine::ApplyPolicySettings(abi_, &config, &error))
      << error;
  EXPECT_EQ(0x5A5Au, config.policy_stamp);
  EXPECT_EQ(2, CallsOf("ps_html_ignore_cookie_guard"));
  EXPECT_EQ(1, CallsOf("ps_html_policy_stamp"));

  abi_.mutable_injection()->ignore_cookie_guard = 0;
  config.ignore_cookie = {"PHPSESSID"};
  EXPECT_FALSE(DaemonHtmlEngine::ApplyPolicySettings(abi_, &config, &error));
  EXPECT_NE(GoogleString::npos, error.find("PHPSESSID")) << error;

  // A stamp the library cannot compute fails closed too.
  abi_.mutable_injection()->ignore_cookie_guard = 1;
  abi_.mutable_injection()->policy_stamp_rc = -1;
  EXPECT_FALSE(DaemonHtmlEngine::ApplyPolicySettings(abi_, &config, &error));

  // The port's form drops the engine to report-only.
  config.mode = DaemonHtmlMode::kServeVariants;
  EXPECT_FALSE(ApplyDaemonHtmlPolicySettingsForPort(&abi_, &config, &handler_));
  EXPECT_EQ(DaemonHtmlMode::kReportOnly, config.mode);
  EXPECT_EQ(1, handler_.MessagesOfType(kError));
  EXPECT_EQ(0, handler_.MessagesOfType(kWarning));
}

// An addition the library accepts with a warning: the port's configuration
// load logs a warning naming a session-shaped name (it has no effect) and a
// note naming a prefix (the library flags every prefix), and the
// configuration still applies.  An addition accepted without a warning logs
// nothing.
TEST_F(DaemonHtmlEngineTest, ApplyPolicySettingsForPortLogsGuardWarnings) {
  abi_.mutable_injection()->has_set_15 = true;
  abi_.mutable_injection()->ignore_cookie_warning = 1;
  DaemonHtmlEngine::Config config;
  config.mode = DaemonHtmlMode::kServeVariants;
  config.ignore_cookie = {"token_*", "sid", "wordpress.logged_in*", "sid"};
  EXPECT_TRUE(ApplyDaemonHtmlPolicySettingsForPort(&abi_, &config, &handler_));
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, config.mode);
  EXPECT_EQ(0x5A5Au, config.policy_stamp);
  EXPECT_EQ(3, CallsOf("ps_html_ignore_cookie_guard"));
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(2, handler_.MessagesOfType(kInfo));
  EXPECT_EQ(0, handler_.MessagesOfType(kError));
  const GoogleString logged = Logged();
  EXPECT_NE(GoogleString::npos,
            logged.find("DaemonHtmlCacheIgnoreCookie sid is accepted but has "
                        "no effect"))
      << logged;
  EXPECT_NE(GoogleString::npos,
            logged.find("DaemonHtmlCacheIgnoreCookie wordpress.logged_in* is "
                        "accepted"))
      << logged;
  EXPECT_NE(GoogleString::npos,
            logged.find("DaemonHtmlCacheIgnoreCookie token_* is accepted"))
      << logged;

  abi_.mutable_injection()->ignore_cookie_warning = 0;
  config.ignore_cookie = {"utm_src"};
  EXPECT_TRUE(ApplyDaemonHtmlPolicySettingsForPort(&abi_, &config, &handler_));
  EXPECT_EQ(1, handler_.MessagesOfType(kWarning));
  EXPECT_EQ(2, handler_.MessagesOfType(kInfo));
}

// --- the no_lifetime split and DaemonHtmlCacheAgentDefaultMaxAge --------

class DaemonHtmlNoLifetimeTest : public DaemonHtmlEngineTest {
 protected:
  DaemonHtmlNoLifetimeTest() { abi_.by_lifetime = true; }

  // One captured 200: the origin's lines, the set the rewriter wrote back
  // (the baseline; the origin's when null), the set at the final view (the
  // baseline when null) and the set at the store snapshot (the baseline
  // when null).  `hidden_caching_line` is the port's word that the origin
  // sent a caching line the server hid (set_origin_sent_caching_line).
  void Record(DaemonHtmlEngine* engine, DaemonHtmlPort* port,
              const DaemonHtmlHeaderLines& origin,
              const DaemonHtmlHeaderLines* baseline = nullptr,
              const DaemonHtmlHeaderLines* final_lines = nullptr,
              const DaemonHtmlRequestFacts* facts = nullptr,
              const DaemonHtmlHeaderLines* store_lines = nullptr,
              bool hidden_caching_line = false) {
    std::unique_ptr<DaemonHtmlRecording> rec = engine->StartRecording(
        facts == nullptr ? MarkdownRequest() : *facts, port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(origin);
    rec->set_origin_sent_caching_line(hidden_caching_line);
    const DaemonHtmlHeaderLines& base =
        baseline == nullptr ? origin : *baseline;
    rec->SetBaselineHeaders(base);
    rec->NoteStoreHeaders(store_lines == nullptr ? base : *store_lines);
    rec->NoteFinalHeaders(final_lines == nullptr ? base : *final_lines);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->set_body_ended();
    rec->Finish(false);
  }

  int64 Count(const char* name) { return stats_.GetVariable(name)->Get(); }

  // Whether `view` holds the line exactly.
  static bool HasLine(const DaemonHtmlHeaderLines& view, const char* name,
                      const char* value) {
    for (const auto& line : view) {
      if (StringCaseEqual(line.first, name) && line.second == value) {
        return true;
      }
    }
    return false;
  }

  // The arguments of the first ps_html_store_write_params call.
  std::vector<GoogleString> WriteParamsArgs() const {
    for (const InjectedHtmlCall& c : abi_.html_calls()) {
      if (c.fn == "ps_html_store_write_params") return c.args;
    }
    return {};
  }

  // An agent-default store: serve-variants under the agents scope, with the
  // default lifetime set.
  void ConfigureAgentDefault(uint32_t seconds) {
    config_.serve_scope = kPsHtmlServeScopeAgents;
    config_.agent_default_max_age_s = seconds;
  }

  const DaemonHtmlHeaderLines kHtmlOnly = {{"Content-Type", "text/html"}};
};

// Every no_lifetime refusal is counted in one of its two parts, which sum to
// it, in report-only and when storing: no caching line at all, or one that
// gives no usable lifetime.  The lines are read as the origin sent them and
// as the server sends them, never the module's own: its max-age=0, no-cache
// on rewritten HTML leaves a page with no caching header absent.
TEST_F(DaemonHtmlNoLifetimeTest, NoLifetimeSplitsByWhatTheOriginSent) {
  const DaemonHtmlHeaderLines kModuleRewrote = {
      {"Content-Type", "text/html"}, {"Cache-Control", "max-age=0, no-cache"}};
  const DaemonHtmlHeaderLines kNoCache = {{"Content-Type", "text/html"},
                                          {"Cache-Control", "no-cache"}};
  // mod_expires on Apache: a line the server added before the store
  // snapshot, gone again from the final view the case states.
  const DaemonHtmlHeaderLines kStoreExpires = {
      {"Content-Type", "text/html"},
      {"Expires", "Thu, 01 Jan 2099 00:00:00 GMT"}};
  struct Case {
    const char* what;
    DaemonHtmlHeaderLines origin;
    const DaemonHtmlHeaderLines* baseline;
    const DaemonHtmlHeaderLines* final_lines;
    bool absent;
    const DaemonHtmlHeaderLines* store_lines = nullptr;
    bool hidden = false;
  };
  // The fake library reads a lifetime from Cache-Control max-age alone (an
  // Expires is a lifetime of 0 to it), and none of the cases carries a
  // validator, so every case below is refused for no_lifetime; only which
  // part counts it is under test (a valid Expires is a lifetime to the real
  // library, and still never a page without a caching header).
  auto with = [](const char* name, const char* value) {
    return DaemonHtmlHeaderLines{{"Content-Type", "text/html"}, {name, value}};
  };
  const Case kCases[] = {
      {"no caching header", kHtmlOnly, nullptr, nullptr, true},
      {"the module's own no-cache", kHtmlOnly, &kModuleRewrote, &kModuleRewrote,
       true},
      {"no-cache", kNoCache, nullptr, nullptr, false},
      {"max-age=0", with("Cache-Control", "max-age=0"), nullptr, nullptr,
       false},
      {"Cache-Control without a lifetime", with("Cache-Control", "public"),
       nullptr, nullptr, false},
      {"an Expires in the past",
       with("Expires", "Thu, 01 Jan 1970 00:00:00 GMT"), nullptr, nullptr,
       false},
      {"a valid Expires", with("Expires", "Thu, 01 Jan 2099 00:00:00 GMT"),
       nullptr, nullptr, false},
      {"Pragma", with("Pragma", "no-cache"), nullptr, nullptr, false},
      {"Surrogate-Control", with("Surrogate-Control", "max-age=60"), nullptr,
       nullptr, false},
      {"CDN-Cache-Control", with("CDN-Cache-Control", "max-age=60"), nullptr,
       nullptr, false},
      {"X-Accel-Expires", with("X-Accel-Expires", "0"), nullptr, nullptr,
       false},
      {"Edge-Control", with("Edge-Control", "cache-maxage=60"), nullptr,
       nullptr, false},
      // The server removed the origin's line: the origin still sent it.
      {"the origin's no-cache, removed", kNoCache, nullptr, &kHtmlOnly, false},
      // The server's configuration added one: the response carries it.
      {"a no-cache the server added", kHtmlOnly, nullptr, &kNoCache, false},
      // Added before the store snapshot only (mod_expires): one view of the
      // response has it, so the response is not one without.
      {"an Expires in the store view only", kHtmlOnly, nullptr, &kHtmlOnly,
       false, &kStoreExpires},
      // nginx: the upstream sent it, proxy_hide_header (or nginx's default
      // for X-Accel-Expires) took it off before any view.
      {"a caching line the server hid", kHtmlOnly, nullptr, nullptr, false,
       nullptr, true},
  };
  for (const DaemonHtmlMode mode :
       {DaemonHtmlMode::kReportOnly, DaemonHtmlMode::kServeVariants}) {
    config_.mode = mode;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    for (const Case& c : kCases) {
      const int64 absent = Count("daemon_html_refused_no_lifetime_absent");
      const int64 no_cache = Count("daemon_html_refused_no_lifetime_no_cache");
      const int64 total = Count("daemon_html_refused_no_lifetime");
      Record(engine.get(), &port, c.origin, c.baseline, c.final_lines, nullptr,
             c.store_lines, c.hidden);
      EXPECT_EQ(total + 1, Count("daemon_html_refused_no_lifetime")) << c.what;
      EXPECT_EQ(absent + (c.absent ? 1 : 0),
                Count("daemon_html_refused_no_lifetime_absent"))
          << c.what;
      EXPECT_EQ(no_cache + (c.absent ? 0 : 1),
                Count("daemon_html_refused_no_lifetime_no_cache"))
          << c.what;
    }
    EXPECT_EQ(Count("daemon_html_refused_no_lifetime"),
              Count("daemon_html_refused_no_lifetime_absent") +
                  Count("daemon_html_refused_no_lifetime_no_cache"));
  }
  // Two modes, every case in each; nothing was stored or lifted.
  const int64 kResponses = 2 * static_cast<int64>(std::size(kCases));
  EXPECT_EQ(kResponses, Count("daemon_html_refused"));
  EXPECT_EQ(kResponses, Count("daemon_html_refused_no_lifetime"));
  EXPECT_EQ(0, Count("daemon_html_would_store"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// With DaemonHtmlCacheAgentDefaultMaxAge, a page with no caching header, for
// an anonymous request, is stored with that lifetime: classified again with
// it stated, recorded with the lifetime but no directive the origin did not
// send, its header block the origin's lines, under the agent-default stamp.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultStoresAnAbsentPageForAgents) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(0, handler_.MessagesOfType(kWarning));
  InlinePort port;
  Record(engine.get(), &port, kHtmlOnly);
  // Both views plain, then both with the default stated.
  ASSERT_EQ(4u, abi_.store_views.size());
  EXPECT_FALSE(HasLine(abi_.store_views[0], "Cache-Control", "max-age=300"));
  EXPECT_FALSE(HasLine(abi_.store_views[1], "Cache-Control", "max-age=300"));
  EXPECT_TRUE(HasLine(abi_.store_views[2], "Cache-Control", "max-age=300"));
  EXPECT_TRUE(HasLine(abi_.store_views[3], "Cache-Control", "max-age=300"));
  const std::vector<GoogleString> args = WriteParamsArgs();
  ASSERT_GE(args.size(), 4u);
  EXPECT_EQ("300", args[1]);  // lifetime_s
  // store_flags: anonymous, without the explicit-lifetime bit (1) the
  // stated line set.
  EXPECT_EQ(IntegerToString(kPsHtmlStoreFlagRequestAnonymous), args[2]);
  EXPECT_EQ("0", args[3]);  // cc_flags: the origin sent no Cache-Control
  ASSERT_EQ(1u, abi_.sidecar_writes().size());
  for (const auto& line : abi_.sidecar_writes()[0]) {
    EXPECT_FALSE(StringCaseEqual(line.first, "Cache-Control")) << line.second;
  }
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(DaemonHtmlAgentDefaultStamp(0x5A5A, 300), abi_.sidecar_stamps()[0]);
  EXPECT_NE(0x5A5Au, abi_.sidecar_stamps()[0]);
  EXPECT_EQ(1, Count("daemon_html_stored"));
  EXPECT_EQ(1, Count("daemon_html_would_store"));
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime_absent"));

  // A page the origin gave a lifetime is stored as before: its own
  // lifetime, the request's own stamp, no second classification.
  abi_.ResetHtmlCalls();
  abi_.store_views.clear();
  Record(engine.get(), &port, kOrigin);
  EXPECT_EQ(2u, abi_.store_views.size());
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(0x5A5Au, abi_.sidecar_stamps()[0]);
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));
}

// DaemonHtmlCacheMaxAge caps the default lifetime, and the stamp records the
// capped value.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultIsCappedByMaxAge) {
  ConfigureAgentDefault(300);
  config_.max_age_s = 60;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  Record(engine.get(), &port, kHtmlOnly);
  ASSERT_EQ(4u, abi_.store_views.size());
  EXPECT_TRUE(HasLine(abi_.store_views[2], "Cache-Control", "max-age=60"));
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(DaemonHtmlAgentDefaultStamp(0x5A5A, 60), abi_.sidecar_stamps()[0]);
  const std::vector<GoogleString> args = WriteParamsArgs();
  ASSERT_GE(args.size(), 2u);
  EXPECT_EQ("60", args[1]);
}

// A page stored as brotli whose Content-Encoding only a header rule states
// is refused: by its bytes, or by its name.
TEST_F(DaemonHtmlNoLifetimeTest, ACompressedPageIsNotStored) {
  const DaemonHtmlHeaderLines kOrigin = {{"Content-Type", "text/html"},
                                         {"Cache-Control", "max-age=600"}};
  DaemonHtmlHeaderLines with_rule = kOrigin;
  with_rule.emplace_back("Content-Encoding", "br");
  // brotli of "<p>hi</p>".
  const StringPiece kBrotliPage("\x0f" "\x04" "\x80" "\x3c" "\x70" "\x3e" "\x68" "\x69" "\x3c" "\x2f" "\x70" "\x3e" "\x03", 13);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  int refused = 0;
  for (const bool by_name : {false, true}) {
    SCOPED_TRACE(by_name ? "name" : "bytes");
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    if (by_name) facts.path = "/page.html.br";
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(200);
    rec->SetOriginHeaders(kOrigin);
    rec->SetBaselineHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    rec->NoteFinalHeaders(with_rule);
    const StringPiece body = by_name ? StringPiece("<p>hi</p>") : kBrotliPage;
    rec->AddBody(body.data(), body.size());
    rec->set_body_ended();
    rec->Finish(false);
    EXPECT_EQ(++refused, Count("daemon_html_refused_encoding"));
    EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  }
  // The server's own compressor does not stop a store.
  Record(engine.get(), &port, kOrigin, nullptr, &with_rule);
  EXPECT_EQ(1, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// Never for a page that sent a caching line (no-cache, or one the module's
// own rewrite does not explain), and every other refusal still applies to a
// page the default would lift.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultNeverLiftsAnotherRefusal) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  Record(engine.get(), &port,
         {{"Content-Type", "text/html"}, {"Cache-Control", "no-cache"}});
  EXPECT_EQ(2u, abi_.store_views.size());
  EXPECT_EQ(1, Count("daemon_html_refused_no_lifetime_no_cache"));
  // The origin's no-cache that the server removed still counts.
  const DaemonHtmlHeaderLines kRemoved = kHtmlOnly;
  Record(engine.get(), &port,
         {{"Content-Type", "text/html"}, {"Cache-Control", "no-cache"}},
         nullptr, &kRemoved);
  EXPECT_EQ(4u, abi_.store_views.size());
  EXPECT_EQ(2, Count("daemon_html_refused_no_lifetime_no_cache"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));

  // A later rule refuses the page the default would lift: that refusal is
  // the reason, and nothing is stored.
  abi_.refuse_with_lifetime = "size";
  Record(engine.get(), &port, kHtmlOnly);
  EXPECT_EQ(8u, abi_.store_views.size());
  EXPECT_EQ(1, Count("daemon_html_refused_size"));
  EXPECT_EQ(2, Count("daemon_html_refused_no_lifetime"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// Only for an anonymous request: a request with a blocking cookie that the
// explicit-public policy lets reach the library is not lifted.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultNeverForACredentialedRequest) {
  ConfigureAgentDefault(300);
  config_.credentialed = kPsHtmlCredentialedExplicitPublic;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesBlocking;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlRequestFacts facts = AnalyticsCookieRequest();
  Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, &facts);
  ASSERT_EQ(2u, abi_.store_views.size());
  EXPECT_NE(0u, abi_.store_request_flags[0] & kStoreRequestHasCookieBit);
  EXPECT_EQ(1, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
}

// nginx reads every caching line but the refusal class after
// proxy_hide_header, and hides X-Accel-Expires by default: an upstream's
// X-Accel-Expires: 0 or Expires: 0 that no view carries still makes the
// page one with a caching header, so the default never lifts it.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultNeverLiftsAHiddenCachingLine) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlHeaderLines kUpstreams[] = {
      {{"Content-Type", "text/html"}, {"X-Accel-Expires", "0"}},
      {{"Content-Type", "text/html"}, {"Expires", "0"}},
  };
  size_t views = 0;
  for (const DaemonHtmlHeaderLines& upstream : kUpstreams) {
    // What the nginx port passes: the views without the hidden line, and
    // the upstream's own lines read for any caching line.
    ASSERT_TRUE(DaemonHtmlHasCachingLine(upstream));
    Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, nullptr, nullptr,
           DaemonHtmlHasCachingLine(upstream));
    views += 2;
    // Never classified again with the default stated.
    EXPECT_EQ(views, abi_.store_views.size());
  }
  EXPECT_EQ(2, Count("daemon_html_refused_no_lifetime_no_cache"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_stored"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
  // Without the port's word the same views are a page without one.
  Record(engine.get(), &port, kHtmlOnly);
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));
}

// A caching line the server's configuration adds after the store snapshot
// (an Edge-Control in the final lines only; the store lines unchanged) makes
// the response one with a caching header: the default never lifts it, and
// nothing is stored.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultNeverLiftsALineAddedAfterStore) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlHeaderLines kStoreLines = kHtmlOnly;
  const DaemonHtmlHeaderLines kFinalLines = {
      {"Content-Type", "text/html"}, {"Edge-Control", "cache-maxage=60"}};
  Record(engine.get(), &port, kHtmlOnly, nullptr, &kFinalLines, nullptr,
         &kStoreLines);
  // Both views plain; never classified again with the default stated.
  EXPECT_EQ(2u, abi_.store_views.size());
  EXPECT_EQ(1, Count("daemon_html_refused_no_lifetime_no_cache"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_stored"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_write_original_site"));
}

// A page whose only caching-related lines are validators (an ETag, a
// Last-Modified, or both) is one the library stores with a lifetime of 0
// that every use must validate, which no fresh-only lookup ever serves.
// With DaemonHtmlCacheAgentDefaultMaxAge it is lifted as a page with no
// caching line is: classified again with the default stated, stored with
// that lifetime under the agent-default stamp, its validators kept (the
// store flags and the store view the header block is written from), never
// presented as a lifetime the origin chose.  The same when only one view
// carries the validator (the server removed it after the store view).
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultStoresAValidatorOnlyPage) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlHeaderLines kNoValidator = kHtmlOnly;
  struct Case {
    const char* what;
    const char* path;
    DaemonHtmlHeaderLines origin;
    const DaemonHtmlHeaderLines* final_lines;
    // The validator the store view, and so the header block, carries.
    const char* name;
    const char* value;
  };
  const Case kCases[] = {
      {"ETag",
       "/etag",
       {{"Content-Type", "text/html"}, {"ETag", "\"v1\""}},
       nullptr,
       "ETag",
       "\"v1\""},
      {"Last-Modified",
       "/last-modified",
       {{"Content-Type", "text/html"},
        {"Last-Modified", "Thu, 01 Jan 2026 00:00:00 GMT"}},
       nullptr,
       "Last-Modified",
       "Thu, 01 Jan 2026 00:00:00 GMT"},
      {"both",
       "/both",
       {{"Content-Type", "text/html"},
        {"ETag", "W/\"v2\""},
        {"Last-Modified", "Thu, 01 Jan 2026 00:00:00 GMT"}},
       nullptr,
       "ETag",
       "W/\"v2\""},
      {"an ETag the server removes after the store view",
       "/removed",
       {{"Content-Type", "text/html"}, {"ETag", "\"v3\""}},
       &kNoValidator,
       "ETag",
       "\"v3\""},
  };
  int64 lifted = 0;
  for (const Case& c : kCases) {
    abi_.ResetHtmlCalls();
    abi_.store_views.clear();
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.path = c.path;
    Record(engine.get(), &port, c.origin, nullptr, c.final_lines, &facts);
    ++lifted;
    // Both views plain, then both with the default stated.
    ASSERT_EQ(4u, abi_.store_views.size()) << c.what;
    EXPECT_FALSE(HasLine(abi_.store_views[0], "Cache-Control", "max-age=300"))
        << c.what;
    EXPECT_TRUE(HasLine(abi_.store_views[2], "Cache-Control", "max-age=300"))
        << c.what;
    EXPECT_TRUE(HasLine(abi_.store_views[3], "Cache-Control", "max-age=300"))
        << c.what;
    const std::vector<GoogleString> args = WriteParamsArgs();
    ASSERT_GE(args.size(), 4u) << c.what;
    EXPECT_EQ("300", args[1]) << c.what;  // lifetime_s
    // store_flags: anonymous, with the validators, without needs-validation
    // (the default lifetime is fresh) and without the explicit-lifetime bit.
    EXPECT_EQ(IntegerToString(kPsHtmlStoreFlagRequestAnonymous |
                              StoreAbi::kHasValidatorsBit),
              args[2])
        << c.what;
    EXPECT_EQ("0", args[3]) << c.what;  // cc_flags: no Cache-Control sent
    ASSERT_EQ(1u, abi_.sidecar_writes().size()) << c.what;
    EXPECT_TRUE(HasLine(abi_.sidecar_writes()[0], c.name, c.value)) << c.what;
    for (const auto& line : abi_.sidecar_writes()[0]) {
      EXPECT_FALSE(StringCaseEqual(line.first, "Cache-Control"))
          << c.what << ": " << line.second;
    }
    ASSERT_EQ(1u, abi_.sidecar_stamps().size()) << c.what;
    EXPECT_EQ(DaemonHtmlAgentDefaultStamp(0x5A5A, 300),
              abi_.sidecar_stamps()[0])
        << c.what;
    EXPECT_EQ(lifted, Count("daemon_html_stored")) << c.what;
    EXPECT_EQ(lifted, Count("daemon_html_would_store_agent_default")) << c.what;
  }
  EXPECT_EQ(lifted, Count("daemon_html_would_store"));
  EXPECT_EQ(0, Count("daemon_html_would_store_validators_only"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime"));
}

// A validator beside a caching line that gives no usable lifetime
// (Cache-Control: no-cache, Expires: 0) is a page the library stores with a
// lifetime of 0, as without the setting: never lifted, never classified
// again, stored under the request's own stamp, and not counted as a page
// kept for its validators alone.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultNeverLiftsValidatorsWithALine) {
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  struct Case {
    const char* what;
    const char* path;
    DaemonHtmlHeaderLines origin;
  };
  const Case kCases[] = {
      {"no-cache",
       "/no-cache",
       {{"Content-Type", "text/html"},
        {"ETag", "\"v1\""},
        {"Cache-Control", "no-cache"}}},
      {"Expires: 0",
       "/expires",
       {{"Content-Type", "text/html"},
        {"Last-Modified", "Thu, 01 Jan 2026 00:00:00 GMT"},
        {"Expires", "0"}}},
  };
  int64 stored = 0;
  for (const Case& c : kCases) {
    abi_.ResetHtmlCalls();
    abi_.store_views.clear();
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.path = c.path;
    Record(engine.get(), &port, c.origin, nullptr, nullptr, &facts);
    ++stored;
    // Both views plain; never classified again with the default stated.
    ASSERT_EQ(2u, abi_.store_views.size()) << c.what;
    const std::vector<GoogleString> args = WriteParamsArgs();
    ASSERT_GE(args.size(), 3u) << c.what;
    EXPECT_EQ("0", args[1]) << c.what;  // the library's lifetime
    EXPECT_NE(0u, static_cast<uint32_t>(atoi(args[2].c_str())) &
                      StoreAbi::kNeedsValidationBit)
        << c.what;
    ASSERT_EQ(1u, abi_.sidecar_stamps().size()) << c.what;
    EXPECT_EQ(0x5A5Au, abi_.sidecar_stamps()[0]) << c.what;
    EXPECT_EQ(stored, Count("daemon_html_would_store")) << c.what;
  }
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_would_store_validators_only"));
}

// Without the default lifetime in force (the setting off, in report-only
// and when storing, or under the scope all) a validator-only page is what
// it has always been: judged storable with a lifetime of 0 under the
// request's own stamp, counted inside would_store as a page kept for its
// validators alone, never as a no_lifetime refusal.  Under the scope all
// it is never classified again.
TEST_F(DaemonHtmlNoLifetimeTest, ValidatorOnlyPageWithoutTheDefault) {
  const DaemonHtmlHeaderLines kValidatorOnly = {{"Content-Type", "text/html"},
                                                {"ETag", "\"v1\""}};
  struct Case {
    const char* what;
    DaemonHtmlMode mode;
    uint32_t seconds;
    int scope;
  };
  const Case kCases[] = {
      {"off, report-only", DaemonHtmlMode::kReportOnly, 0,
       kPsHtmlServeScopeAgents},
      {"off, serve-variants", DaemonHtmlMode::kServeVariants, 0,
       kPsHtmlServeScopeAgents},
      {"scope all", DaemonHtmlMode::kServeVariants, 300, kPsHtmlServeScopeAll},
  };
  int64 counted = 0;
  for (const Case& c : kCases) {
    config_.mode = c.mode;
    ConfigureAgentDefault(c.seconds);
    config_.serve_scope = c.scope;
    abi_.ResetHtmlCalls();
    abi_.store_views.clear();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    Record(engine.get(), &port, kValidatorOnly);
    ++counted;
    ASSERT_EQ(2u, abi_.store_views.size()) << c.what;
    EXPECT_EQ(counted, Count("daemon_html_would_store")) << c.what;
    EXPECT_EQ(counted, Count("daemon_html_would_store_validators_only"))
        << c.what;
    if (c.mode == DaemonHtmlMode::kReportOnly) {
      EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site")) << c.what;
      continue;
    }
    const std::vector<GoogleString> args = WriteParamsArgs();
    ASSERT_GE(args.size(), 2u) << c.what;
    EXPECT_EQ("0", args[1]) << c.what;
    ASSERT_EQ(1u, abi_.sidecar_stamps().size()) << c.what;
    EXPECT_EQ(0x5A5Au, abi_.sidecar_stamps()[0]) << c.what;
  }
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime"));
}

// Every refusal still applies to a validator-only page: a later rule (the
// size) refuses it for itself, and a credentialed request is never lifted.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultValidatorOnlyKeepsEveryRefusal) {
  ConfigureAgentDefault(300);
  const DaemonHtmlHeaderLines kValidatorOnly = {{"Content-Type", "text/html"},
                                                {"ETag", "\"v1\""}};
  {
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    abi_.refuse_with_lifetime = "size";
    Record(engine.get(), &port, kValidatorOnly);
    abi_.refuse_with_lifetime = nullptr;
    EXPECT_EQ(2u, abi_.store_views.size());
    EXPECT_EQ(1, Count("daemon_html_refused_size"));
    EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime"));
    EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  }
  {
    // An Authorization request.  The request policy refuses one before any
    // read; with that skip turned off the request reaches the library, which
    // reads it as not anonymous, so the only thing that can keep the default
    // from lifting it is its credential (a blocking cookie under the
    // explicit-public policy would leave the library's later rules, not the
    // credential, as the reason).
    abi_.store_views.clear();
    abi_.store_request_flags.clear();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    engine->set_credential_skip_disabled_for_testing(true);
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.has_authorization = true;
    Record(engine.get(), &port, kValidatorOnly, nullptr, nullptr, &facts);
    ASSERT_EQ(2u, abi_.store_views.size());
    for (const uint32_t flags : abi_.store_request_flags) {
      EXPECT_NE(0u, flags & kStoreRequestHasAuthorizationBit);
    }
    for (const uint64 stamp : abi_.sidecar_stamps()) {
      EXPECT_NE(DaemonHtmlAgentDefaultStamp(0x5A5A, 300), stamp);
    }
  }
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
}

// The two views' Cache-Control flags merge to the more restrictive reading.
TEST(DaemonHtmlMergeCcFlagsTest, KeepsTheMoreRestrictiveReading) {
  constexpr uint16_t kHeader = kPsCcOriginHeaderPresent;
  constexpr uint16_t kNoCache = kPsCcOriginNoCache;
  constexpr uint16_t kQualified = kPsCcOriginNoCacheQualified;
  constexpr uint16_t kVerified = kPsCcOriginNoCacheVerified;
  constexpr uint16_t kBare = kPsCcOriginNoCacheBare;
  // A widening bit only when both views carry it; a restricting one when
  // either does.
  EXPECT_EQ(kHeader | kPsCcOriginPrivate,
            DaemonHtmlMergeCcFlags(kHeader | kPsCcOriginPublic,
                                   kHeader | kPsCcOriginPrivate));
  EXPECT_EQ(kHeader | kPsCcOriginPublic,
            DaemonHtmlMergeCcFlags(kHeader | kPsCcOriginPublic,
                                   kHeader | kPsCcOriginPublic));
  // no-cache="Set-Cookie" in both views stays reusable while fresh.
  const uint16_t verified = kHeader | kNoCache | kQualified | kVerified;
  EXPECT_EQ(verified, DaemonHtmlMergeCcFlags(verified, verified));
  // A view with no no-cache at all does not take the verification away.
  EXPECT_EQ(verified, DaemonHtmlMergeCcFlags(verified, kHeader));
  EXPECT_EQ(verified, DaemonHtmlMergeCcFlags(0, verified));
  // A view whose qualified no-cache is not verified (an entry written
  // before the flag existed) does.
  const uint16_t unverified = kHeader | kNoCache | kQualified;
  EXPECT_EQ(unverified, DaemonHtmlMergeCcFlags(verified, unverified));
  EXPECT_EQ(unverified, DaemonHtmlMergeCcFlags(unverified, verified));
  // A blanket no-cache in either view keeps Bare and drops Verified.
  const uint16_t bare = kHeader | kNoCache | kBare;
  EXPECT_EQ(kHeader | kNoCache | kQualified | kBare,
            DaemonHtmlMergeCcFlags(verified, bare));
  EXPECT_EQ(kHeader | kNoCache | kQualified | kBare,
            DaemonHtmlMergeCcFlags(bare, verified));
  // The base no-cache bit alone (neither form recorded) is not verified.
  const uint16_t base_only = kHeader | kNoCache;
  EXPECT_EQ(unverified, DaemonHtmlMergeCcFlags(base_only, verified));
  EXPECT_EQ(unverified, DaemonHtmlMergeCcFlags(verified, base_only));
  // no-cache="Link": qualified, but read as blanket.
  const uint16_t other_field = kHeader | kNoCache | kQualified | kBare;
  EXPECT_EQ(other_field, DaemonHtmlMergeCcFlags(other_field, verified));
  EXPECT_EQ(other_field, DaemonHtmlMergeCcFlags(verified, other_field));
  // Verified alone, with no qualified no-cache, is never kept.
  EXPECT_EQ(kHeader, DaemonHtmlMergeCcFlags(kHeader | kVerified, kHeader));
}

// Every name that states or denies a lifetime, in any case; nothing else.
TEST(DaemonHtmlCachingLineTest, NamesEveryCachingLine) {
  for (const char* name :
       {"Cache-Control", "cache-control", "CDN-Cache-Control",
        "Cloudflare-CDN-Cache-Control", "Expires", "Pragma",
        "Surrogate-Control", "X-Accel-Expires", "x-accel-expires",
        "Edge-Control"}) {
    EXPECT_TRUE(DaemonHtmlIsCachingLine(name)) << name;
  }
  for (const char* name : {"Content-Type", "Age", "ETag", "Last-Modified",
                           "Vary", "Control", "X-Cache", "Expires-Not"}) {
    EXPECT_FALSE(DaemonHtmlIsCachingLine(name)) << name;
  }
  EXPECT_FALSE(DaemonHtmlHasCachingLine({}));
  EXPECT_TRUE(DaemonHtmlHasCachingLine(
      {{"Content-Type", "text/html"}, {"edge-control", "no-store"}}));
}

// An agent-default entry on the lookups of serve-cached-html: the HTML
// lookup (FinishHtmlServe) of an agent and the Markdown lookup's
// html_fallback classification send the entry's stamp under the agents
// scope, and the credentialed check that guards every emitted answer
// (CredentialedForbids) accepts it there.  The shadow sample asks what the
// scope all would answer, so it sends the request's own stamp.  Under the
// scope all every lookup sends the own stamp, and a library that served
// such an entry anyway is refused by the credentialed check.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultEntryOnTheCachedHtmlLookups) {
  const uint64 kOwn = 0x5A5A;
  const uint64 kAgent300 = DaemonHtmlAgentDefaultStamp(kOwn, 300);
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->facts.flags =
      kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
  abi_.mutable_injection()->facts.entry_policy_stamp = kAgent300;
  DaemonHtmlRequestFacts html = MarkdownRequest();
  html.accept_lines = {"text/html"};
  html.agent_class = 3;
  const int64 credentialed_refused_at_start =
      Count("daemon_html_served_credentialed_refused");

  for (const int scope : {kPsHtmlServeScopeAgents, kPsHtmlServeScopeAll}) {
    const bool agents = scope == kPsHtmlServeScopeAgents;
    const uint64 sent = agents ? kAgent300 : kOwn;
    const char* what = agents ? "agents" : "all";
    ConfigureAgentDefault(300);
    config_.serve_scope = scope;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;

    // The HTML lookup, the library saying serve.
    abi_.ResetHtmlCalls();
    abi_.mutable_injection()->wants_markdown = 0;
    abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
    const int64 refused_before =
        Count("daemon_html_served_credentialed_refused");
    const DaemonHtmlServeResult page = engine->Serve(html, &port);
    ASSERT_EQ(1u, abi_.serve_requests().size()) << what;
    EXPECT_EQ(sent, abi_.serve_requests()[0].policy_stamp) << what;
    EXPECT_EQ(scope, abi_.serve_requests()[0].serve_scope) << what;
    // Under agents the credentialed check passes the entry; under all it
    // is the one that refuses what the library should not have served.
    EXPECT_EQ(refused_before + (agents ? 0 : 1),
              Count("daemon_html_served_credentialed_refused"))
        << what;
    EXPECT_EQ(!agents, page.reason == "credentialed") << what;
    if (agents) {
      EXPECT_EQ(DaemonHtmlBreakerState::kArmed, engine->BreakerStatus().state);
    } else {
      // The refusal is an invariant move: the content breaker trips at
      // once, and the site serves nothing more (no lookup is even sent).
      EXPECT_EQ(DaemonHtmlBreakerState::kContent,
                engine->BreakerStatus().state);
      EXPECT_STREQ("report-only", engine->BreakerModeName());
      abi_.ResetHtmlCalls();
      engine->Serve(html, &port);
      EXPECT_TRUE(abi_.serve_requests().empty());
      // The breaker's record is in memory here, so a new engine is a
      // process that never tripped: the lookups below run on it.
      engine = NewEngine();
    }

    // The Markdown lookup falls through, and the page is classified once
    // more with html_fallback under the same stamp.
    abi_.ResetHtmlCalls();
    abi_.mutable_injection()->wants_markdown = 1;
    abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
    engine->Serve(MarkdownRequest(), &port);
    ASSERT_EQ(2u, abi_.serve_requests().size()) << what;
    EXPECT_EQ(0u, abi_.serve_requests()[0].request_flags &
                      kPsHtmlServeRequestHtmlFallback)
        << what;
    EXPECT_NE(0u, abi_.serve_requests()[1].request_flags &
                      kPsHtmlServeRequestHtmlFallback)
        << what;
    EXPECT_EQ(sent, abi_.serve_requests()[0].policy_stamp) << what;
    EXPECT_EQ(sent, abi_.serve_requests()[1].policy_stamp) << what;

    // The library saying serve the Markdown copy: the credentialed check
    // of the Markdown path judges the entry the same way.
    abi_.ResetHtmlCalls();
    abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeMarkdown;
    const int64 md_refused_before =
        Count("daemon_html_served_credentialed_refused");
    engine->Serve(MarkdownRequest(), &port);
    ASSERT_FALSE(abi_.serve_requests().empty()) << what;
    EXPECT_EQ(sent, abi_.serve_requests()[0].policy_stamp) << what;
    EXPECT_EQ(md_refused_before + (agents ? 0 : 1),
              Count("daemon_html_served_credentialed_refused"))
        << what;
  }
  EXPECT_EQ(credentialed_refused_at_start + 2,
            Count("daemon_html_served_credentialed_refused"));

  // The shadow sample: an HTML request from no known agent under the
  // agents scope is pre-gated, and one in kShadowSampleEvery is classified
  // as the scope all would: with the request's own stamp.
  ConfigureAgentDefault(300);
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  abi_.ResetHtmlCalls();
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  DaemonHtmlRequestFacts unknown = html;
  unknown.agent_class = 0;
  const int64 sampled = Count("daemon_html_shadow_sampled");
  for (uint64 i = 0; i < DaemonHtmlEngine::kShadowSampleEvery; ++i) {
    EXPECT_EQ("scope", engine->Serve(unknown, &port).reason);
  }
  ASSERT_EQ(1u, abi_.serve_requests().size());
  EXPECT_EQ(kPsHtmlServeScopeAll, abi_.serve_requests()[0].serve_scope);
  EXPECT_EQ(kOwn, abi_.serve_requests()[0].policy_stamp);
  EXPECT_EQ(sampled + 1, Count("daemon_html_shadow_sampled"));
}

// The setting has no effect, and says so once, under the scope all, with a
// library older than C API 1.15, and in report-only (where the absent count
// is what it would store).
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultIgnoredLogsOnce) {
  struct Case {
    const char* what;
    int scope;
    bool set_15;
    DaemonHtmlMode mode;
    const char* logged;
  };
  const Case kCases[] = {
      {"scope all", kPsHtmlServeScopeAll, true, DaemonHtmlMode::kServeVariants,
       "only where the resolved scope is agents"},
      {"below 1.15", kPsHtmlServeScopeAgents, false,
       DaemonHtmlMode::kServeVariants, "older than C API 1.15"},
      {"report-only", kPsHtmlServeScopeAgents, true,
       DaemonHtmlMode::kReportOnly, "only when DaemonHtmlCache serves"},
  };
  for (const Case& c : kCases) {
    abi_.mutable_injection()->has_set_15 = c.set_15;
    config_.mode = c.mode;
    ConfigureAgentDefault(300);
    config_.serve_scope = c.scope;
    const size_t mark = Logged().size();
    const size_t views = abi_.store_views.size();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    Record(engine.get(), &port, kHtmlOnly);
    Record(engine.get(), &port, kHtmlOnly);
    const GoogleString logged = Logged().substr(mark);
    EXPECT_NE(GoogleString::npos,
              logged.find("DaemonHtmlCacheAgentDefaultMaxAge 300 has no "
                          "effect"))
        << c.what << ": " << logged;
    EXPECT_NE(GoogleString::npos, logged.find(c.logged)) << c.what;
    // Once, not per response.
    EXPECT_EQ(logged.find("has no effect"), logged.rfind("has no effect"))
        << c.what;
    // Never classified again: two views per response.
    EXPECT_EQ(views + 4, abi_.store_views.size()) << c.what;
    EXPECT_EQ(0, Count("daemon_html_stored")) << c.what;
  }
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
}

// A lookup sends the agent-default stamp only for an entry that records it,
// and only while the same default applies under the agents scope; any other
// lookup sends the request's own stamp, which the entry does not match
// (policy_mismatch): never served under the scope all, nor once the setting
// changed.
TEST_F(DaemonHtmlNoLifetimeTest, OnlyAnAgentsLookupSendsTheAgentDefaultStamp) {
  const uint64 kOwn = 0x5A5A;
  const uint64 kAgent300 = DaemonHtmlAgentDefaultStamp(kOwn, 300);
  abi_.mutable_injection()->facts.flags =
      kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
  struct Case {
    const char* what;
    int scope;
    uint32_t seconds;
    uint64 entry_stamp;
    uint64 sent;
  };
  const Case kCases[] = {
      {"agent-default entry, agents", kPsHtmlServeScopeAgents, 300, kAgent300,
       kAgent300},
      {"ordinary entry, agents", kPsHtmlServeScopeAgents, 300, kOwn, kOwn},
      {"agent-default entry, all", kPsHtmlServeScopeAll, 300, kAgent300, kOwn},
      {"agent-default entry, setting changed", kPsHtmlServeScopeAgents, 600,
       kAgent300, kOwn},
      {"agent-default entry, setting off", kPsHtmlServeScopeAgents, 0,
       kAgent300, kOwn},
  };
  for (const Case& c : kCases) {
    ConfigureAgentDefault(c.seconds);
    config_.serve_scope = c.scope;
    abi_.mutable_injection()->facts.entry_policy_stamp = c.entry_stamp;
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    engine->Serve(MarkdownRequest(), &port);
    ASSERT_EQ(1u, abi_.serve_requests().size()) << c.what;
    EXPECT_EQ(c.sent, abi_.serve_requests()[0].policy_stamp) << c.what;
  }
}

// Auto grace gives an agent-default entry none (its lifetime is this
// module's guess), counted as an agent_default veto; an ordinary entry gets
// the auto window, and an explicit setting applies to both.
TEST_F(DaemonHtmlNoLifetimeTest, AutoGraceIsZeroForAnAgentDefaultEntry) {
  const uint64 kOwn = 0x5A5A;
  const uint64 kAgent300 = DaemonHtmlAgentDefaultStamp(kOwn, 300);
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  abi_.mutable_injection()->facts.flags =
      kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
  struct Case {
    const char* what;
    int64 grace_s;
    uint64 entry_stamp;
    uint32_t sent;
    int64 vetoed;
  };
  const Case kCases[] = {
      {"auto, agent-default entry", -1, kAgent300, 0, 1},
      {"auto, ordinary entry", -1, kOwn, 3600, 0},
      {"explicit, agent-default entry", 120, kAgent300, 120, 0},
  };
  // An HTML lookup the library answers "stale": the veto is counted there.
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  abi_.mutable_injection()->verdict.reason = 6;  // stale
  DaemonHtmlRequestFacts html = MarkdownRequest();
  html.accept_lines = {"text/html"};
  html.agent_class = 3;
  for (const Case& c : kCases) {
    ConfigureAgentDefault(300);
    config_.grace_s = c.grace_s;
    abi_.mutable_injection()->facts.entry_policy_stamp = c.entry_stamp;
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    const int64 vetoed_before = Count("daemon_html_grace_vetoed_agent_default");
    EXPECT_EQ("stale", engine->Serve(html, &port).reason) << c.what;
    ASSERT_EQ(1u, abi_.serve_requests().size()) << c.what;
    EXPECT_EQ(c.sent, abi_.serve_requests()[0].grace_s) << c.what;
    EXPECT_EQ(vetoed_before + c.vetoed,
              Count("daemon_html_grace_vetoed_agent_default"))
        << c.what;
  }
}

// The agent-default stamp: a function of the request's stamp and the
// lifetime, domain-separated, never 0 and never the request's own.
// The last step of the agent-default stamp: the derived value unless it is
// the request's own, and then neither the own value nor 0 (1 ^ 1 would be
// 0, "no stamp" to the library).
TEST(DaemonHtmlAgentDefaultStampTest, NeverTheOwnStampNorZero) {
  EXPECT_EQ(5u, DaemonHtmlStampOtherThan(5, 7));
  EXPECT_EQ(1u, DaemonHtmlStampOtherThan(1, 7));
  for (const uint64 v :
       {uint64{1}, uint64{2}, uint64{3}, uint64{0x5A5A}, ~uint64{0}}) {
    const uint64 other = DaemonHtmlStampOtherThan(v, v);
    EXPECT_NE(v, other) << v;
    EXPECT_NE(0u, other) << v;
  }
  EXPECT_EQ(2u, DaemonHtmlStampOtherThan(1, 1));
}

TEST(DaemonHtmlAgentDefaultStampTest, DerivedFromTheStampAndTheLifetime) {
  const uint64 stamp = 0x5a17c0de00000001ULL;
  const uint64 a = DaemonHtmlAgentDefaultStamp(stamp, 300);
  EXPECT_EQ(a, DaemonHtmlAgentDefaultStamp(stamp, 300));
  EXPECT_NE(stamp, a);
  EXPECT_NE(0u, a);
  EXPECT_NE(a, DaemonHtmlAgentDefaultStamp(stamp, 301));
  EXPECT_NE(a, DaemonHtmlAgentDefaultStamp(stamp + 1, 300));
  // Not the target binding's value for any spelling of the same input.
  EXPECT_NE(a, DaemonHtmlBoundPolicyStamp(stamp, "300"));
  GoogleString input("mod_pagespeed html agent default v1", 36);
  for (int shift = 56; shift >= 0; shift -= 8) {
    input.push_back(static_cast<char>((stamp >> shift) & 0xff));
  }
  for (int shift = 24; shift >= 0; shift -= 8) {
    input.push_back(static_cast<char>((300u >> shift) & 0xff));
  }
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const uint8_t*>(input.data()), input.size(), digest);
  EXPECT_EQ(DaemonHtmlStampFromDigest(digest), a);
}

// The scheme nginx and IIS key a page on: the connection's, or with
// RespectXForwardedProto the first X-Forwarded-Proto line naming http or
// https, as the URL this module builds reads it.
TEST(DaemonHtmlKeyedSchemeTest, FollowsRespectXForwardedProto) {
  const DaemonHtmlHeaderLines https = {{"x-forwarded-proto", "HTTPS"}};
  EXPECT_EQ("http", DaemonHtmlKeyedScheme("http", https, false));
  EXPECT_EQ("https", DaemonHtmlKeyedScheme("http", https, true));
  EXPECT_EQ("http", DaemonHtmlKeyedScheme(
                        "https", {{"X-Forwarded-Proto", "http"}}, true));
  // Only the first line counts, and only http or https.
  EXPECT_EQ("http", DaemonHtmlKeyedScheme("http",
                                          {{"X-Forwarded-Proto", "ftp"},
                                           {"X-Forwarded-Proto", "https"}},
                                          true));
  EXPECT_EQ("http", DaemonHtmlKeyedScheme("http", {}, true));
}

TEST(DaemonHtmlModeTest, EveryOptionModeMapsAndOnlyLaterModesServe) {
  EXPECT_EQ(DaemonHtmlMode::kOff,
            DaemonHtmlModeFor(RewriteOptions::kDaemonHtmlCacheOff));
  EXPECT_EQ(DaemonHtmlMode::kReportOnly,
            DaemonHtmlModeFor(RewriteOptions::kDaemonHtmlCacheReportOnly));
  EXPECT_EQ(DaemonHtmlMode::kServeVariants,
            DaemonHtmlModeFor(RewriteOptions::kDaemonHtmlCacheServeVariants));
  EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml,
            DaemonHtmlModeFor(RewriteOptions::kDaemonHtmlCacheServeCachedHtml));
  EXPECT_FALSE(DaemonHtmlCacheServes(RewriteOptions::kDaemonHtmlCacheOff));
  EXPECT_FALSE(
      DaemonHtmlCacheServes(RewriteOptions::kDaemonHtmlCacheReportOnly));
  EXPECT_TRUE(
      DaemonHtmlCacheServes(RewriteOptions::kDaemonHtmlCacheServeVariants));
  EXPECT_TRUE(
      DaemonHtmlCacheServes(RewriteOptions::kDaemonHtmlCacheServeCachedHtml));
}

TEST(DaemonHtmlModeTest, TheServeSettingsReachTheEngineConfig) {
  RewriteOptions::Initialize();
  {
    std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
    RewriteOptions options(threads.get());
    DaemonHtmlEngine::Config config;
    FillDaemonHtmlServeSettings(options, &config);
    EXPECT_EQ(kPsHtmlServeScopeAgents, config.serve_scope);
    EXPECT_EQ(3600u, config.max_age_s);
    EXPECT_EQ(0u, config.agent_default_max_age_s);
    EXPECT_EQ(kPsHtmlCredentialedAnonymousOnly, config.credentialed);
    EXPECT_TRUE(config.ignore_cookies);
    EXPECT_TRUE(config.ignore_cookie.empty());

    GoogleString msg;
    NullMessageHandler handler;
    for (const auto& [name, value] :
         std::vector<std::pair<const char*, const char*>>{
             {"DaemonHtmlCacheServeScope", "all"},
             {"DaemonHtmlCacheMaxAge", "0"},
             {"DaemonHtmlCacheAgentDefaultMaxAge", "300"},
             {"DaemonHtmlCacheCredentialed", "explicit-public"},
             {"DaemonHtmlCacheIgnoreCookies", "off"},
             {"DaemonHtmlCacheIgnoreCookie", "_my_ab"},
             {"DaemonHtmlCacheIgnoreCookie", "_my_pref*"}}) {
      ASSERT_EQ(RewriteOptions::kOptionOk,
                options.ParseAndSetOptionFromName1(name, value, &msg, &handler))
          << name;
    }
    FillDaemonHtmlServeSettings(options, &config);
    EXPECT_EQ(kPsHtmlServeScopeAll, config.serve_scope);
    EXPECT_EQ(0u, config.max_age_s);
    EXPECT_EQ(300u, config.agent_default_max_age_s);
    EXPECT_EQ(kPsHtmlCredentialedExplicitPublic, config.credentialed);
    EXPECT_FALSE(config.ignore_cookies);
    EXPECT_EQ(std::vector<GoogleString>({"_my_ab", "_my_pref*"}),
              config.ignore_cookie);
  }
  RewriteOptions::Terminate();
}

// The per-request stamp: the vhost's own when unbound; otherwise derived,
// domain-separated, and never 0 ("no stamp" to the library).
TEST(DaemonHtmlBoundPolicyStampTest, UnboundKeepsTheVhostStamp) {
  EXPECT_EQ(0x5a17c0de00000001ULL,
            DaemonHtmlBoundPolicyStamp(0x5a17c0de00000001ULL, ""));
}

TEST(DaemonHtmlBoundPolicyStampTest, BindDomainSeparated) {
  const uint64 stamp = 0x5a17c0de00000001ULL;
  const uint64 a = DaemonHtmlBoundPolicyStamp(stamp, "/fc/index.php");
  // The construction exactly: SHA-256 over the domain string with its NUL,
  // the stamp big-endian, then the target; the first 8 bytes big-endian.
  GoogleString input("mod_pagespeed html target v1", 29);
  for (int shift = 56; shift >= 0; shift -= 8) {
    input.push_back(static_cast<char>((stamp >> shift) & 0xff));
  }
  input += "/fc/index.php";
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const uint8_t*>(input.data()), input.size(), digest);
  EXPECT_EQ(DaemonHtmlStampFromDigest(digest), a);
  EXPECT_EQ(0x1c0ab11d26ed43b3ULL, a);
  // Without the domain string the value differs.
  GoogleString plain = input.substr(29);
  SHA256(reinterpret_cast<const uint8_t*>(plain.data()), plain.size(), digest);
  EXPECT_NE(DaemonHtmlStampFromDigest(digest), a);
  // Another target, another vhost stamp: another value.
  EXPECT_NE(a, DaemonHtmlBoundPolicyStamp(stamp, "/fc/alt.php"));
  EXPECT_NE(a, DaemonHtmlBoundPolicyStamp(stamp + 1, "/fc/index.php"));
}

TEST(DaemonHtmlBoundPolicyStampTest, StampNeverZero) {
  const uint8_t zero[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  EXPECT_EQ(1u, DaemonHtmlStampFromDigest(zero));
  const uint8_t one[8] = {0, 0, 0, 0, 0, 0, 0, 2};
  EXPECT_EQ(2u, DaemonHtmlStampFromDigest(one));
  const uint8_t high[8] = {0x80, 0, 0, 0, 0, 0, 0, 0};
  EXPECT_EQ(0x8000000000000000ULL, DaemonHtmlStampFromDigest(high));
}

// AgentClassCounters: a Markdown answer counts as an agent page only for a
// request PageSpeed is on for that is not a HEAD, and only as a 200 kFinal.
TEST(DaemonHtmlAgentAnswerTest, MayCountOnlyWithPageSpeedOnAndNoHead) {
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  EXPECT_FALSE(DaemonHtmlAgentAnswerMayCount(facts));  // Off or disallowed.
  facts.options_enabled_and_allowed = true;
  EXPECT_TRUE(DaemonHtmlAgentAnswerMayCount(facts));
  facts.method = "HEAD";
  EXPECT_FALSE(DaemonHtmlAgentAnswerMayCount(facts));
  facts.method = "head";
  EXPECT_FALSE(DaemonHtmlAgentAnswerMayCount(facts));
}

TEST(DaemonHtmlAgentAnswerTest, CountsOnlyAMarkdownAnswerWithA200) {
  DaemonHtmlServeResult result;
  EXPECT_FALSE(DaemonHtmlAgentAnswerCounts(result));  // Fall-through.
  result.kind = DaemonHtmlServeResult::kFinal;
  result.status = 304;
  EXPECT_FALSE(DaemonHtmlAgentAnswerCounts(result));
  result.status = 200;
  EXPECT_TRUE(DaemonHtmlAgentAnswerCounts(result));
  // A stored page goes to the rewriter: its HTML response counts there.
  result.kind = DaemonHtmlServeResult::kAsOrigin;
  EXPECT_FALSE(DaemonHtmlAgentAnswerCounts(result));
}

// ---- DaemonHtmlCachePolicy.

std::vector<DaemonHtmlPathRule> PolicyRules(StringPiece stored) {
  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  CHECK(ParseDaemonHtmlPathRules(stored, &rules, &error)) << error;
  return rules;
}

// A port that keeps what the engine tells its access log.
class RulePort : public InlinePort {
 public:
  void NoteHtmlCacheRule(const GoogleString& rule) override {
    rules.push_back(rule);
  }
  std::vector<GoogleString> rules;
};

int64 Counter(SimpleStats* stats, const char* name) {
  return stats->GetVariable(name)->Get();
}

FakeVolumeEntry PolicyEntry() {
  FakeVolumeEntry entry;
  entry.alternate_id = kPsSentinelOriginal;
  entry.body = "<html><body>hello</body></html>";
  entry.inserted_at = static_cast<uint32_t>(kNowMs / 1000 - 10);
  entry.max_age = 300;
  entry.origin_ct = "text/html";
  entry.flags |= kPsFlagHtmlStoreV2;
  return entry;
}

TEST_F(DaemonHtmlEngineTest, PolicyOffKeepsALookupFromReading) {
  config_.path_rules = PolicyRules("/cart* off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RulePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.path = "/Cart/items?x=1";
  EXPECT_EQ("rule_off", engine->Serve(facts, &port).reason);
  EXPECT_EQ(0, CallsOf("ps_cache_read_alternate_site"));
  EXPECT_TRUE(abi_.serve_requests().empty());
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_fallthrough_rule_off"));
  ASSERT_EQ(1u, port.rules.size());
  EXPECT_EQ(DaemonHtmlRuleLogValue(0, config_.path_rules[0].id), port.rules[0]);
  EXPECT_EQ(8u + 2u, port.rules[0].size());
  // A path no rule matches is looked up as before, and named to no log.
  port.rules.clear();
  facts.path = "/page";
  engine->Serve(facts, &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
  EXPECT_TRUE(port.rules.empty());
}

TEST_F(DaemonHtmlEngineTest, PolicyOffKeepsAnHtmlLookupFromReading) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.path_rules = PolicyRules("/cart* off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  for (const char* method : {"GET", "HEAD"}) {
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.accept_lines.clear();
    facts.method = method;
    facts.path = "/cart";
    EXPECT_EQ("rule_off", engine->Serve(facts, &port).reason) << method;
  }
  EXPECT_EQ(0, CallsOf("ps_cache_read_alternate_site"));
  EXPECT_EQ(2, Counter(&stats_, "daemon_html_fallthrough_rule_off"));
}

TEST_F(DaemonHtmlEngineTest, PolicyOffRefusesTheStoreAndRemovesOnce) {
  config_.path_rules = PolicyRules("/page off");
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = PolicyEntry();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RulePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_evaluated"));
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed_rule_off"));
  EXPECT_EQ(1u, port.rules.size());
  // Within the minute: refused and counted, but neither read nor removed.
  const int reads = CallsOf("ps_cache_read_alternate_site");
  timer_.AdvanceMs(30 * 1000);
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(2, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(reads, CallsOf("ps_cache_read_alternate_site"));
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  // A minute on, read again (the injected removal left the entry).
  timer_.AdvanceMs(31 * 1000);
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
}

// A page whose entry cannot be read at that moment is removed too; one that
// is not stored is not.  A removal that did not succeed is tried again at the
// next such request, not a minute later.
TEST_F(DaemonHtmlEngineTest, PolicyOffRemovesAPageThatCannotBeRead) {
  config_.path_rules = PolicyRules("/page off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RulePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();

  volume_.held_ids().insert(kPsSentinelOriginal);
  abi_.mutable_injection()->remove_rc = kPsErrBusy;
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_removed_rule_off"));

  abi_.mutable_injection()->remove_rc = kPsOk;
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed_rule_off"));

  // Not stored: nothing to remove.
  volume_.held_ids().clear();
  timer_.AdvanceMs(61 * 1000);
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
}

// The same for an answer of the origin that removes the stored page.
TEST_F(DaemonHtmlEngineTest, AGonePageThatCannotBeReadIsRemoved) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  auto answer = [&](int status) {
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionRefuse, "status");
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(status);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
  };

  volume_.held_ids().insert(kPsSentinelOriginal);
  abi_.mutable_injection()->remove_rc = kPsErrBusy;
  answer(404);
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_removed_on_refusal"));

  abi_.mutable_injection()->remove_rc = kPsOk;
  answer(404);
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed_on_refusal"));

  // The removal found nothing: not counted as one.
  timer_.AdvanceMs(61 * 1000);
  abi_.mutable_injection()->remove_rc = kPsErrNotFound;
  answer(410);
  EXPECT_EQ(3, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed_on_refusal"));

  // Not stored: no removal.
  volume_.held_ids().clear();
  timer_.AdvanceMs(61 * 1000);
  answer(404);
  EXPECT_EQ(3, CallsOf("ps_cache_remove_site"));
}

// An answer that removes only a page past its lifetime leaves one whose age
// cannot be read, and the next such answer looks again.
TEST_F(DaemonHtmlEngineTest, AStaleRemovalNeedsThePagesAge) {
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  abi_.mutable_injection()->facts.stored_at =
      static_cast<uint32_t>(kNowMs / 1000 - 10);
  abi_.mutable_injection()->facts.lifetime_s = 5;
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = PolicyEntry();
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.grace_s = 600;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  for (const bool held : {true, false}) {
    SCOPED_TRACE(held);
    volume_.held_ids().clear();
    if (held) volume_.held_ids().insert(kPsSentinelOriginal);
    abi_.Queue(kPsHtmlStoreActionStore, "none");
    abi_.Queue(kPsHtmlStoreActionRefuse, "status");
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    ASSERT_NE(nullptr, rec);
    rec->set_status(302);
    rec->SetOriginHeaders(kOrigin);
    rec->NoteStoreHeaders(kOrigin);
    rec->AddBody(kBody, sizeof(kBody) - 1);
    rec->Finish(false);
    EXPECT_EQ(held ? 0 : 1, CallsOf("ps_cache_remove_site"));
  }
}

TEST_F(DaemonHtmlEngineTest, PolicyOffRemovesOnlyOnACleanGet) {
  config_.path_rules = PolicyRules("/page off");
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = PolicyEntry();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts cookie = MarkdownRequest();
  cookie.has_cookie = true;
  cookie.cookie_lines = {"session=1"};
  DaemonHtmlRequestFacts head = MarkdownRequest();
  head.method = "HEAD";
  DaemonHtmlRequestFacts conditional = MarkdownRequest();
  conditional.has_if_none_match = true;
  conditional.if_none_match = "\"x\"";
  for (const DaemonHtmlRequestFacts& facts : {cookie, head, conditional}) {
    EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  }
  EXPECT_EQ(3, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(0, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_removed_rule_off"));
}

TEST_F(DaemonHtmlEngineTest, PolicyOffShapesTheReport) {
  config_.mode = DaemonHtmlMode::kReportOnly;
  config_.path_rules = PolicyRules("/page off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  EXPECT_EQ(nullptr, engine->StartRecording(MarkdownRequest(), &port));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_evaluated"));
  // Report-only never writes.
  EXPECT_EQ(0, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(0, CallsOf("ps_cache_read_alternate_site"));
}

TEST_F(DaemonHtmlEngineTest, PolicyOffShapesTheReportBelowFifteen) {
  abi_.mutable_injection()->has_set_15 = false;
  config_.path_rules = PolicyRules("/page off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  EXPECT_EQ(nullptr, engine->StartRecording(MarkdownRequest(), &port));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(0, CallsOf("ps_cache_remove_site"));
}

TEST_F(DaemonHtmlEngineTest, PolicyNoncanonicalPathOnlyWithRules) {
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  facts.path = "/a//page";
  {
    // No rules: as before (the library's verdict decides).
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    EXPECT_NE(nullptr, engine->StartRecording(facts, &port));
    EXPECT_EQ(0, Counter(&stats_, "daemon_html_refused_rule_noncanonical"));
  }
  config_.path_rules = PolicyRules("/cart* off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RulePort port;
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_noncanonical"));
  facts.accept_lines = {"text/markdown"};
  EXPECT_EQ("rule_noncanonical", engine->Serve(facts, &port).reason);
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_fallthrough_rule_noncanonical"));
  // No rule matched: nothing for the access log.
  EXPECT_TRUE(port.rules.empty());
}

// A page stored under a path not in canonical form is removed once rules
// are set, counted as removed but not as removed by an off rule.
TEST_F(DaemonHtmlEngineTest, PolicyNoncanonicalRemovalCountsItsOwnReason) {
  config_.path_rules = PolicyRules("/cart* off");
  volume_.entries()[{
      FakeDaemonVolume::Key(kSite, "https://www.example.test/a//page"),
      kPsSentinelOriginal}] = PolicyEntry();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  facts.path = "/a//page";
  EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_removed_rule_off"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_noncanonical"));
}

// The resolved rule is remembered per engine: two engines with different
// rules, on one thread, each answer the same path with their own rule.
TEST_F(DaemonHtmlEngineTest, PolicyMemoIsPerEngine) {
  config_.path_rules = PolicyRules("/page off");
  std::unique_ptr<DaemonHtmlEngine> off = NewEngine();
  config_.path_rules = PolicyRules("/other* off /p* off");
  std::unique_ptr<DaemonHtmlEngine> second = NewEngine();
  RulePort port;
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ("rule_off", off->Serve(MarkdownRequest(), &port).reason);
    EXPECT_EQ("rule_off", second->Serve(MarkdownRequest(), &port).reason);
  }
  ASSERT_EQ(4u, port.rules.size());
  EXPECT_EQ(0u, port.rules[0].find("0:"));
  EXPECT_EQ(0u, port.rules[1].find("1:"));
  EXPECT_EQ(port.rules[0], port.rules[2]);
  EXPECT_EQ(port.rules[1], port.rules[3]);
}

TEST_F(DaemonHtmlEngineTest, PolicyOffLiftedDoesNotResurrect) {
  // While the rule is in force the entry is removed; once it is lifted the
  // page is looked up again and the library decides (here: absent).
  config_.path_rules = PolicyRules("/page off");
  volume_
      .entries()[{FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
                  kPsSentinelOriginal}] = PolicyEntry();
  {
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    EXPECT_EQ(nullptr, engine->StartRecording(facts, &port));
    EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  }
  config_.path_rules.clear();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  engine->Serve(MarkdownRequest(), &port);
  EXPECT_FALSE(abi_.serve_requests().empty());
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_fallthrough_rule_off"));
}

TEST_F(DaemonHtmlEngineTest, PolicyRefusedRunsReportOnlyWithItsGap) {
  config_.policy_rule_refused = "/cart* of: unknown key of";
  config_.path_rules.clear();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_LT(engine->effective_mode(), DaemonHtmlMode::kServeVariants);
  EXPECT_NE(0, Gauge("policy_rule_refused"));
  EXPECT_NE(GoogleString::npos, Logged().find("DaemonHtmlCachePolicy line"));
  EXPECT_FALSE(engine->serving());
  // Nothing is stored: the response is only reported.
  InlinePort port;
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  abi_.Queue(kPsHtmlStoreActionStore, "none");
  Capture(engine.get(), &port, kOrigin, kOrigin, MarkdownRequest());
  EXPECT_EQ(0, CallsOf("ps_cache_write_headers_sidecar_site"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_stored"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_evaluated"));
}

TEST_F(DaemonHtmlEngineTest, PolicyWithoutRefusalNamesNoGap) {
  config_.path_rules = PolicyRules("/cart* off");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(0, Gauge("policy_rule_refused"));
  EXPECT_EQ(DaemonHtmlMode::kServeVariants, engine->effective_mode());
}

TEST(DaemonHtmlPolicySettingsTest, ARefusalRunsTheConfigurationReportOnly) {
  RewriteOptions::Initialize();
  {
    std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
    RewriteOptions options(threads.get());
    NullMessageHandler null_handler;
    GoogleString msg;
    ASSERT_EQ(RewriteOptions::kOptionOk, options.ParseAndSetOptionFromName2(
                                             "DaemonHtmlCachePolicy", "/cart*",
                                             "off", &msg, &null_handler));
    DaemonHtmlEngine::Config config;
    config.mode = DaemonHtmlMode::kServeCachedHtml;
    config.agent_optimize = true;
    FillDaemonHtmlServeSettings(options, &config);
    ASSERT_EQ(1u, config.path_rules.size());
    EXPECT_TRUE(config.policy_rule_refused.empty());
    EXPECT_TRUE(
        ApplyDaemonHtmlPolicySettingsForPort(nullptr, &config, &null_handler));
    EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, config.mode);

    options.RefuseDaemonHtmlCachePolicy("/x of", "unknown key of");
    FillDaemonHtmlServeSettings(options, &config);
    EXPECT_TRUE(config.path_rules.empty());
    GoogleString error;
    EXPECT_FALSE(ApplyDaemonHtmlPolicySettingsForPort(nullptr, &config,
                                                      &null_handler, &error));
    EXPECT_EQ("DaemonHtmlCachePolicy /x of: unknown key of", error);
    EXPECT_EQ(DaemonHtmlMode::kReportOnly, config.mode);
    EXPECT_EQ(DaemonHtmlMode::kServeCachedHtml, config.configured_mode);
  }
  RewriteOptions::Terminate();
}

// The decision log's grammar is the library's: a library older than the
// one that knows the `rule` key and the two reasons is never handed them,
// so no line is dropped for rules.  This fake formats like the library:
// it refuses a line whose key or reason it does not know.
class RuleGrammarAbi : public StoreAbi {
 public:
  RuleGrammarAbi(const DaemonAbi* inner, int minor)
      : StoreAbi(inner), minor_(minor) {}
  int VersionMinor() const override { return minor_; }
  int HtmlDecisionFormat(const char* const* keys, const char* const* values,
                         size_t count, char* buf, size_t capacity,
                         size_t* out_len) const override {
    GoogleString line;
    for (size_t i = 0; i < count; ++i) {
      const StringPiece key(keys[i]);
      const StringPiece value(values[i]);
      if (minor_ < 19 && (key == "rule" || (key == "reason" &&
                                            (value == "rule_off" ||
                                             value == "rule_noncanonical")))) {
        ++refused;
        return -2;
      }
      StrAppend(&line, line.empty() ? "" : " ", key, "=", value);
    }
    lines.push_back(line);
    *out_len = line.size();
    if (line.size() + 1 > capacity) return -3;
    memcpy(buf, line.c_str(), line.size() + 1);
    return 0;
  }
  mutable std::vector<GoogleString> lines;
  mutable int refused = 0;

 private:
  const int minor_;
};

class DaemonHtmlPolicyLogTest : public DaemonHtmlEngineTest {
 protected:
  // An off refusal and its removal, then a non-canonical path, on a
  // library of `minor`; the lines the library was handed.
  std::vector<GoogleString> Run(int minor) {
    RuleGrammarAbi abi(&volume_, minor);
    *abi.mutable_injection() = *abi_.mutable_injection();
    volume_.entries()[{
        FakeDaemonVolume::Key(kSite, "https://www.example.test/page"),
        kPsSentinelOriginal}] = PolicyEntry();
    volume_.entries()[{
        FakeDaemonVolume::Key(kSite, "https://www.example.test/a//b"),
        kPsSentinelOriginal}] = PolicyEntry();
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = &abi;
    deps.substrate.cache = &volume_;
    deps.purge_source = &source_;
    deps.statistics = &stats_;
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.limiter = &limiter_;
    deps.budget = &budget_;
    deps.log_dir =
        StrCat(GTestTempDir(), "/policy_log_", IntegerToString(minor));
    DaemonHtmlEngine::Config config = config_;
    config.policy_stamp = 0x5A5A;
    config.path_rules = PolicyRules("/page off");
    DaemonHtmlEngine engine(config, deps);
    InlinePort port;
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.accept_lines.clear();
    EXPECT_EQ(nullptr, engine.StartRecording(facts, &port));
    facts.path = "/a//b";
    EXPECT_EQ(nullptr, engine.StartRecording(facts, &port));
    EXPECT_EQ(0, abi.refused) << minor;
    EXPECT_EQ(0, Counter(&stats_, "daemon_html_log_dropped")) << minor;
    EXPECT_EQ(1, Counter(&stats_, "daemon_html_removed_rule_off")) << minor;
    EXPECT_EQ(2, Counter(&stats_, "daemon_html_removed")) << minor;
    return abi.lines;
  }
};

TEST_F(DaemonHtmlPolicyLogTest, BelowNineteenNoRuleLineIsWritten) {
  for (const GoogleString& line : Run(18)) {
    EXPECT_EQ(GoogleString::npos, line.find("rule")) << line;
  }
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_off"));
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_refused_rule_noncanonical"));
}

TEST_F(DaemonHtmlPolicyLogTest, AnOldLibraryIsNeverSentTheRuleKey) {
  for (const GoogleString& line : Run(14)) {
    EXPECT_EQ(GoogleString::npos, line.find("rule")) << line;
  }
}

TEST_F(DaemonHtmlPolicyLogTest, FromNineteenTheLinesNameTheRule) {
  const std::vector<GoogleString> lines = Run(19);
  const GoogleString rule = StrCat(
      "rule=", DaemonHtmlRuleLogValue(0, PolicyRules("/page off")[0].id));
  int refuse = 0;
  int invalidated = 0;
  int noncanonical = 0;
  int noncanonical_invalidated = 0;
  for (const GoogleString& line : lines) {
    if (line.find("action=refuse") != GoogleString::npos &&
        line.find("reason=rule_off") != GoogleString::npos) {
      ++refuse;
      EXPECT_NE(GoogleString::npos, line.find(rule)) << line;
    }
    if (line.find("action=invalidated") != GoogleString::npos &&
        line.find("reason=rule_off") != GoogleString::npos) {
      ++invalidated;
      EXPECT_NE(GoogleString::npos, line.find(rule)) << line;
    }
    if (line.find("reason=rule_noncanonical") != GoogleString::npos) {
      ++noncanonical;
      if (line.find("action=invalidated") != GoogleString::npos) {
        ++noncanonical_invalidated;
      }
      // No rule matched a path that is not in canonical form.
      EXPECT_EQ(GoogleString::npos, line.find("rule=")) << line;
    }
  }
  EXPECT_EQ(1, refuse);
  EXPECT_EQ(1, invalidated);
  // The refusal and the removal, each under the reason that decided.
  EXPECT_EQ(2, noncanonical);
  EXPECT_EQ(1, noncanonical_invalidated);
}

// A path whose log spelling is cut at ";" (DaemonHtmlLogPath) is still
// named by the rule its whole path matched, never by one its cut prefix
// would match.
TEST_F(DaemonHtmlPolicyLogTest, ACutPathNamesTheRuleOfTheWholePath) {
  RuleGrammarAbi abi(&volume_, 19);
  *abi.mutable_injection() = *abi_.mutable_injection();
  DaemonHtmlEngine::Deps deps;
  deps.substrate.abi = &abi;
  deps.substrate.cache = &volume_;
  deps.purge_source = &source_;
  deps.statistics = &stats_;
  deps.timer = &timer_;
  deps.handler = &handler_;
  deps.limiter = &limiter_;
  deps.budget = &budget_;
  deps.log_dir = StrCat(GTestTempDir(), "/policy_log_cut");
  DaemonHtmlEngine::Config config = config_;
  config.policy_stamp = 0x5A5A;
  config.path_rules = PolicyRules("/blog off /blog;* off");
  const uint32_t second_id = config.path_rules[1].id;
  DaemonHtmlEngine engine(config, deps);
  InlinePort port;
  DaemonHtmlRequestFacts facts = MarkdownRequest();
  facts.accept_lines.clear();
  facts.path = "/blog;jsessionid=1";
  EXPECT_EQ(nullptr, engine.StartRecording(facts, &port));
  int refuse = 0;
  for (const GoogleString& line : abi.lines) {
    if (line.find("action=refuse") == GoogleString::npos) continue;
    ++refuse;
    EXPECT_NE(GoogleString::npos, line.find("path=/blog ")) << line;
    EXPECT_NE(GoogleString::npos,
              line.find(StrCat("rule=", DaemonHtmlRuleLogValue(1, second_id))))
        << line;
  }
  EXPECT_EQ(1, refuse);
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_log_dropped"));
}

// ---- DaemonHtmlCachePolicy: grace= and scope=.

// An unsafe request to a path an off rule covers still fences the key and
// removes the stored page, and an admin purge of it still removes it: the
// rules never stand between a purge and the volume.
TEST_F(DaemonHtmlEngineTest, PolicyOffPathIsStillFencedAndPurged) {
  config_.path_rules = PolicyRules("/page off");
  abi_.mutable_injection()->unsafe_invalidates = 1;
  const auto key =
      FakeDaemonVolume::Key(kSite, "https://www.example.test/page");
  volume_.entries()[{key, kPsSentinelOriginal}] = PolicyEntry();
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts post = MarkdownRequest();
  post.method = "POST";
  post.accept_lines.clear();
  engine->OnUnsafeRequest(post, 200, {}, {}, &port);
  EXPECT_TRUE(engine->oracle()->UnsafeFenced(
      "https://www.example.test/page", static_cast<uint32>(kNowMs / 1000 - 1)));
  EXPECT_EQ(1, CallsOf("ps_cache_remove_site"));
  EXPECT_EQ(0, Counter(&stats_, "daemon_html_removed_rule_off"));
  // The admin purge.
  volume_.entries()[{key, kPsSentinelOriginal}] = PolicyEntry();
  bool ok = false;
  engine->OnAdminPurge("https://www.example.test/page", false, kNowMs,
                       [&ok](DaemonHtmlPurgeOutcome o, const GoogleString&) {
                         ok = o != DaemonHtmlPurgeOutcome::kFailed;
                       });
  EXPECT_TRUE(ok);
  EXPECT_EQ(2, CallsOf("ps_cache_remove_site"));
}

// A serve-cached-html configuration with the 1.18 set, and an HTML request.
class DaemonHtmlPolicyScopeTest : public DaemonHtmlEngineTest {
 protected:
  DaemonHtmlPolicyScopeTest() {
    abi_.mutable_injection()->has_set_16 = true;
    abi_.mutable_injection()->has_set_17 = true;
    abi_.mutable_injection()->has_set_18 = true;
    abi_.mutable_injection()->wants_markdown = 0;
    config_.mode = DaemonHtmlMode::kServeCachedHtml;
    config_.max_age_s = 600;
  }

  DaemonHtmlRequestFacts Html(const char* path, int agent_class) {
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.accept_lines = {"text/html"};
    facts.path = path;
    facts.agent_class = agent_class;
    return facts;
  }

  // The serve request one lookup sent, on a new engine; false when none.
  bool Sent(const DaemonHtmlRequestFacts& facts, RecordedServeRequest* out,
            GoogleString* reason = nullptr) {
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    const DaemonHtmlServeResult result = engine->Serve(facts, &port);
    if (reason != nullptr) *reason = result.reason;
    if (abi_.serve_requests().empty()) return false;
    *out = abi_.serve_requests()[0];
    return true;
  }
};

// The pre-gate reads the path's resolved scope: a rule's scope=all on an
// agents virtual host reads a request from no known agent, and sends the
// scope all; another path is still pre-gated.  A rule's scope=agents on an
// all virtual host sends agents.
TEST_F(DaemonHtmlPolicyScopeTest, ThePreGateAndTheRequestReadTheRuleScope) {
  config_.serve_scope = kPsHtmlServeScopeAgents;
  config_.path_rules = PolicyRules("/docs/* scope=all");
  RecordedServeRequest sent;
  ASSERT_TRUE(Sent(Html("/docs/a", 0), &sent));
  EXPECT_EQ(kPsHtmlServeScopeAll, sent.serve_scope);
  GoogleString reason;
  EXPECT_FALSE(Sent(Html("/page", 0), &sent, &reason));
  EXPECT_EQ("scope", reason);

  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.path_rules = PolicyRules("/agents/* scope=agents");
  ASSERT_TRUE(Sent(Html("/agents/a", 3), &sent));
  EXPECT_EQ(kPsHtmlServeScopeAgents, sent.serve_scope);
  EXPECT_FALSE(Sent(Html("/agents/a", 0), &sent, &reason));
  EXPECT_EQ("scope", reason);
  ASSERT_TRUE(Sent(Html("/page", 0), &sent));
  EXPECT_EQ(kPsHtmlServeScopeAll, sent.serve_scope);
}

// The grace a lookup sends, in all four combinations of the virtual host's
// scope and a rule's, with auto and an explicit virtual host grace, and a
// rule's own grace=.  A rule that opens an agents virtual host's path to all
// does not inherit its explicit grace; on an all virtual host scope=all
// changes nothing.
TEST_F(DaemonHtmlPolicyScopeTest, GraceInEveryScopeCombination) {
  struct Case {
    const char* what;
    int vhost_scope;
    int64 vhost_grace;
    const char* rule;
    uint32_t sent;
  };
  const int kAgents = kPsHtmlServeScopeAgents;
  const int kAll = kPsHtmlServeScopeAll;
  const Case kCases[] = {
      {"agents/agents, auto", kAgents, -1, "/p* scope=agents", 3600},
      {"agents/all, auto", kAgents, -1, "/p* scope=all", 0},
      {"all/agents, auto", kAll, -1, "/p* scope=agents", 3600},
      {"all/all, auto", kAll, -1, "/p* scope=all", 0},
      {"agents/agents, explicit", kAgents, 600, "/p* scope=agents", 600},
      {"agents/all, explicit: not inherited", kAgents, 600, "/p* scope=all", 0},
      {"all/agents, explicit", kAll, 600, "/p* scope=agents", 600},
      {"all/all, explicit: inherited", kAll, 600, "/p* scope=all", 600},
      {"rule grace, widening", kAgents, 600, "/p* grace=120,scope=all", 120},
      {"rule grace, no scope", kAll, -1, "/p* grace=120", 120},
      {"rule grace 0", kAgents, -1, "/p* grace=0", 0},
      {"rule grace past the cap", kAgents, -1, "/p* grace=86400", 86400},
      {"no rule matches", kAgents, 600, "/q* scope=all,grace=5", 600},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.what);
    config_.serve_scope = c.vhost_scope;
    config_.grace_s = c.vhost_grace;
    config_.path_rules = PolicyRules(StrCat(c.rule));
    RecordedServeRequest sent;
    ASSERT_TRUE(Sent(Html("/page", 3), &sent));
    EXPECT_EQ(c.sent, sent.grace_s);
    // The cap is always the virtual host's: no rule raises it.
    EXPECT_EQ(600u, sent.html_max_lifetime_s);
  }
  // No cap: still the virtual host's (none).
  config_.max_age_s = 0;
  config_.path_rules = PolicyRules("/p* grace=86400");
  RecordedServeRequest sent;
  ASSERT_TRUE(Sent(Html("/page", 3), &sent));
  EXPECT_EQ(86400u, sent.grace_s);
  EXPECT_EQ(0u, sent.html_max_lifetime_s);
}

// A rule's grace is sent only where grace applies: never under
// serve-variants on Apache and nginx, on IIS for Markdown copies in either
// serving mode, and never by a library without the C API 1.18 set.
TEST_F(DaemonHtmlPolicyScopeTest, RuleGraceOnlyWhereGraceApplies) {
  config_.path_rules = PolicyRules("/page grace=120");
  config_.grace_s = 600;
  DaemonHtmlRequestFacts markdown = MarkdownRequest();
  markdown.agent_class = 3;
  abi_.mutable_injection()->wants_markdown = 1;
  RecordedServeRequest sent;
  config_.mode = DaemonHtmlMode::kServeVariants;
  ASSERT_TRUE(Sent(markdown, &sent));
  EXPECT_EQ(0u, sent.grace_s);
  config_.markdown_grace_when_serving = true;
  ASSERT_TRUE(Sent(markdown, &sent));
  EXPECT_EQ(120u, sent.grace_s);
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  ASSERT_TRUE(Sent(markdown, &sent));
  EXPECT_EQ(120u, sent.grace_s);
  // A 1.17 library: inert.
  abi_.mutable_injection()->has_set_18 = false;
  ASSERT_TRUE(Sent(markdown, &sent));
  EXPECT_EQ(0u, sent.grace_s);
}

// The unsafe-method fence is kept the cap plus the longest grace any path
// may be sent: a rule's grace longer than the virtual host's, and auto
// under a rule's own scope (an all virtual host with one scope=agents rule
// keeps 3600, not 0).  An off rule adds nothing.
TEST_F(DaemonHtmlPolicyScopeTest, TheFenceKeepsTheLongestRuleGrace) {
  struct Case {
    const char* what;
    int vhost_scope;
    int64 vhost_grace;
    const char* rules;
    int64 grace;
  };
  const Case kCases[] = {
      {"no rules, all, auto", kPsHtmlServeScopeAll, -1, "", 0},
      {"all, auto, one scope=agents rule", kPsHtmlServeScopeAll, -1,
       "/a* scope=agents", 3600},
      {"rule grace past the vhost's", kPsHtmlServeScopeAgents, 600,
       "/cart* off /b* grace=7200", 7200},
      {"vhost grace past the rules'", kPsHtmlServeScopeAgents, 900,
       "/b* grace=60,scope=all", 900},
      {"off rules only", kPsHtmlServeScopeAll, -1, "/a* off", 0},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.what);
    config_.serve_scope = c.vhost_scope;
    config_.grace_s = c.vhost_grace;
    config_.path_rules.clear();
    if (*c.rules != '\0') config_.path_rules = PolicyRules(c.rules);
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    const int64 retention_s = 2 * (600 + c.grace);
    const int64 start_ms = timer_.NowMs();
    engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/page",
                                             start_ms);
    const uint32 stored_s = static_cast<uint32>(start_ms / 1000 - 1);
    timer_.AdvanceMs(retention_s * 1000 - 1);
    engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/q",
                                             timer_.NowMs());
    EXPECT_TRUE(engine->oracle()->UnsafeFenced("https://www.example.test/page",
                                               stored_s));
    timer_.AdvanceMs(1);
    EXPECT_FALSE(engine->oracle()->UnsafeFenced("https://www.example.test/page",
                                                stored_s));
  }
}

// Breaker-capped modes with a rule's grace: under a hit-path trip (Markdown
// copies only) the rule's grace still bounds a Markdown answer (IIS, where
// grace applies to them), and the fence keeps the longest grace.  (Under a
// content trip the engine runs report-only and looks nothing up, before
// any rule is read.)
TEST_F(DaemonHtmlPolicyScopeTest, RuleGraceUnderABreakerTrip) {
  config_.markdown_grace_when_serving = true;
  config_.grace_s = 3600;
  config_.path_rules = PolicyRules("/page grace=120 /long* grace=7200");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  // An HTML lookup the library answers with a validation: a hit-path trip.
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionValidate;
  engine->Serve(Html("/page", 3), &port);
  EXPECT_EQ(DaemonHtmlBreakerState::kHitPath, engine->BreakerStatus().state);
  abi_.ResetHtmlCalls();
  abi_.mutable_injection()->wants_markdown = 1;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  DaemonHtmlRequestFacts markdown = MarkdownRequest();
  markdown.agent_class = 3;
  engine->Serve(markdown, &port);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  EXPECT_EQ(120u, abi_.serve_requests()[0].grace_s);
  const int64 start_ms = timer_.NowMs();
  engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/page",
                                           start_ms);
  const uint32 stored_s = static_cast<uint32>(start_ms / 1000 - 1);
  timer_.AdvanceMs(int64{2} * (600 + 7200) * 1000 - 1);
  engine->oracle()->NoteUnsafeInvalidation("https://www.example.test/q",
                                           timer_.NowMs());
  EXPECT_TRUE(engine->oracle()->UnsafeFenced("https://www.example.test/page",
                                             stored_s));
}

// The shared vectors pagespeed-doctor's resolver reads: for each set that
// states its virtual host, the scope and grace a lookup sends for each path
// that no rule keeps out.
TEST_F(DaemonHtmlPolicyScopeTest, SharedVectorsResolveScopeAndGrace) {
  std::ifstream in(
      StrCat(GTestSrcDir(), "/test/system/daemon_html/policy_rule_vectors.json")
          .c_str(),
      std::ios::binary);
  ASSERT_TRUE(in.good());
  Json::Value root;
  Json::CharReaderBuilder builder;
  std::string errors;
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  int cases = 0;
  for (const Json::Value& set : root["sets"]) {
    if (!set.isMember("vhost")) continue;
    const Json::Value& vhost = set["vhost"];
    config_.serve_scope = vhost["scope"].asString() == "all"
                              ? kPsHtmlServeScopeAll
                              : kPsHtmlServeScopeAgents;
    const GoogleString grace = vhost["grace"].asString();
    int64 grace_s = -1;
    if (grace != "auto") ASSERT_TRUE(StringToInt64(grace, &grace_s)) << grace;
    config_.grace_s = grace_s;
    GoogleString stored;
    for (const Json::Value& rule : set["rules"]) {
      StrAppend(&stored, stored.empty() ? "" : " ", rule[0].asString(), " ",
                rule[1].asString());
    }
    config_.path_rules = PolicyRules(stored);
    for (const Json::Value& c : set["cases"]) {
      if (!c["off"].isNull()) continue;
      ++cases;
      const GoogleString path = c["path"].asString();
      RecordedServeRequest sent;
      ASSERT_TRUE(Sent(Html(path.c_str(), 3), &sent)) << stored << " " << path;
      EXPECT_EQ(c["scope"].asString() == "all" ? kPsHtmlServeScopeAll
                                               : kPsHtmlServeScopeAgents,
                sent.serve_scope)
          << stored << " " << path;
      EXPECT_EQ(c["grace"].asUInt(), sent.grace_s) << stored << " " << path;
    }
  }
  EXPECT_GT(cases, 10);
}

// Scope and grace are read live: an origin-lifetime entry's lookups send the
// same stamp whatever a rule says, so a scope or grace edit, either way,
// empties nothing.
TEST_F(DaemonHtmlPolicyScopeTest, ScopeAndGraceEditsKeepTheStamp) {
  config_.serve_scope = kPsHtmlServeScopeAgents;
  RecordedServeRequest none;
  ASSERT_TRUE(Sent(Html("/page", 3), &none));
  for (const char* rules : {"/page scope=all", "/page scope=agents",
                            "/page grace=5", "/page grace=5,scope=all"}) {
    SCOPED_TRACE(rules);
    config_.path_rules = PolicyRules(rules);
    RecordedServeRequest sent;
    ASSERT_TRUE(Sent(Html("/page", 3), &sent));
    EXPECT_EQ(none.policy_stamp, sent.policy_stamp);
    EXPECT_NE(0u, sent.policy_stamp);
  }
}

// Rules that do not match the path change nothing a lookup sends.
TEST_F(DaemonHtmlPolicyScopeTest, RulesThatDoNotMatchChangeNothing) {
  for (const int scope : {kPsHtmlServeScopeAgents, kPsHtmlServeScopeAll}) {
    config_.serve_scope = scope;
    config_.path_rules.clear();
    RecordedServeRequest none;
    ASSERT_TRUE(Sent(Html("/page", 3), &none));
    config_.path_rules =
        PolicyRules("/blog/* grace=60,scope=all /docs/* scope=agents /x off");
    RecordedServeRequest sent;
    ASSERT_TRUE(Sent(Html("/page", 3), &sent));
    EXPECT_EQ(none.serve_scope, sent.serve_scope) << scope;
    EXPECT_EQ(none.grace_s, sent.grace_s) << scope;
    EXPECT_EQ(none.policy_stamp, sent.policy_stamp) << scope;
    EXPECT_EQ(none.html_max_lifetime_s, sent.html_max_lifetime_s) << scope;
    EXPECT_EQ(none.request_flags, sent.request_flags) << scope;
  }
}

// A path holding ";" or a backslash gets the virtual host's scope and grace
// even where a rule with grace= or scope= matches it (counted once per
// response, at the store); an off rule still keeps it out.
TEST_F(DaemonHtmlPolicyScopeTest, SemicolonAndBackslashPathsGetNoPositiveRule) {
  config_.serve_scope = kPsHtmlServeScopeAgents;
  config_.path_rules = PolicyRules("/cart* off /blog/* grace=60,scope=all");
  for (const char* path : {"/blog/..;/cart", "/blog/a\\b"}) {
    SCOPED_TRACE(path);
    RecordedServeRequest sent;
    ASSERT_TRUE(Sent(Html(path, 3), &sent));
    EXPECT_EQ(kPsHtmlServeScopeAgents, sent.serve_scope);
    EXPECT_EQ(3600u, sent.grace_s);
    // A request from no known agent is pre-gated, as on the virtual host.
    GoogleString reason;
    EXPECT_FALSE(Sent(Html(path, 0), &sent, &reason));
    EXPECT_EQ("scope", reason);
  }
  RecordedServeRequest sent;
  ASSERT_TRUE(Sent(Html("/blog/a", 0), &sent));
  EXPECT_EQ(kPsHtmlServeScopeAll, sent.serve_scope);
  EXPECT_EQ(60u, sent.grace_s);
  GoogleString reason;
  EXPECT_FALSE(Sent(Html("/cart;jsessionid=1", 3), &sent, &reason));
  EXPECT_EQ("rule_off", reason);
  // The store side counts the ignored keys.
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  DaemonHtmlRequestFacts facts = Html("/blog/a;x=1", 3);
  engine->StartRecording(facts, &port);
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_rule_positive_ignored"));
  facts.path = "/blog/a";
  engine->StartRecording(facts, &port);
  facts.path = "/other;x=1";
  engine->StartRecording(facts, &port);
  EXPECT_EQ(1, Counter(&stats_, "daemon_html_rule_positive_ignored"));
}

// A path whose own resolved grace is 0 is not counted as an agent-default
// veto because another rule has a grace (the veto reads the path's ceiling,
// not the virtual host's longest).
TEST_F(DaemonHtmlNoLifetimeTest, GraceVetoReadsThePathsOwnCeiling) {
  const uint64 kOwn = 0x5A5A;
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  abi_.mutable_injection()->facts.flags =
      kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
  abi_.mutable_injection()->facts.entry_policy_stamp =
      DaemonHtmlAgentDefaultStamp(kOwn, 300);
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  abi_.mutable_injection()->verdict.reason = 6;  // stale
  DaemonHtmlRequestFacts html = MarkdownRequest();
  html.accept_lines = {"text/html"};
  html.agent_class = 3;
  ConfigureAgentDefault(300);
  config_.grace_s = 0;
  config_.path_rules = PolicyRules("/blog/* grace=600");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  EXPECT_EQ("stale", engine->Serve(html, &port).reason);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  EXPECT_EQ(0u, abi_.serve_requests()[0].grace_s);
  EXPECT_EQ(0, Count("daemon_html_grace_vetoed_agent_default"));
  // Where auto gives the path a window, the veto is counted as before.
  config_.grace_s = -1;
  engine = NewEngine();
  EXPECT_EQ("stale", engine->Serve(html, &port).reason);
  EXPECT_EQ(1, Count("daemon_html_grace_vetoed_agent_default"));
}

// On an agents virtual host with DaemonHtmlCacheAgentDefaultMaxAge, a
// rule's scope=all (with no fill of its own) keeps the agent default off
// that path: nothing is stored under it there, and an agent-default entry
// stored there earlier is never answered under the scope all (its stamp is
// not offered, and the scope sent for it is agents).
TEST_F(DaemonHtmlNoLifetimeTest, AScopeAllRuleKeepsTheAgentDefaultOff) {
  ConfigureAgentDefault(300);
  config_.path_rules = PolicyRules("/docs/* scope=all");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  // The virtual host's own paths still get it: no warning that it is unused.
  EXPECT_EQ(GoogleString::npos, Logged().find("has no effect"));
  InlinePort port;
  DaemonHtmlRequestFacts docs = MarkdownRequest();
  docs.accept_lines.clear();
  docs.path = "/docs/a";
  Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, &docs);
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(1, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_TRUE(abi_.sidecar_stamps().empty());
  // Another path of the virtual host: stored under the default.
  Record(engine.get(), &port, kHtmlOnly);
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));

  // The lookup of an agent-default entry on the scope=all path.
  const uint64 kOwn = 0x5A5A;
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->facts.flags =
      kPsHtmlFactsPresent | kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
  abi_.mutable_injection()->facts.entry_policy_stamp =
      DaemonHtmlAgentDefaultStamp(kOwn, 300);
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  engine = NewEngine();
  for (const int agent_class : {0, 3}) {
    abi_.ResetHtmlCalls();
    DaemonHtmlRequestFacts html = docs;
    html.accept_lines = {"text/html"};
    html.agent_class = agent_class;
    engine->Serve(html, &port);
    ASSERT_EQ(1u, abi_.serve_requests().size()) << agent_class;
    EXPECT_EQ(kOwn, abi_.serve_requests()[0].policy_stamp) << agent_class;
    EXPECT_EQ(kPsHtmlServeScopeAgents, abi_.serve_requests()[0].serve_scope)
        << agent_class;
  }
  // An entry the origin gave a lifetime is answered under the rule's scope.
  abi_.ResetHtmlCalls();
  abi_.mutable_injection()->facts.entry_policy_stamp = kOwn;
  DaemonHtmlRequestFacts html = docs;
  html.accept_lines = {"text/html"};
  engine->Serve(html, &port);
  ASSERT_EQ(1u, abi_.serve_requests().size());
  EXPECT_EQ(kPsHtmlServeScopeAll, abi_.serve_requests()[0].serve_scope);
}

// The agent default is said to have no effect only where no path resolves
// to the scope agents: an all virtual host with a rule's scope=agents uses
// it there.
TEST_F(DaemonHtmlNoLifetimeTest, AgentDefaultIgnoredReadsTheRuleScopes) {
  ConfigureAgentDefault(300);
  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.path_rules = PolicyRules("/docs/* scope=agents");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(GoogleString::npos, Logged().find("has no effect"));
  InlinePort port;
  DaemonHtmlRequestFacts docs = MarkdownRequest();
  docs.accept_lines.clear();
  docs.path = "/docs/a";
  Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, &docs);
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));
  // Elsewhere on the all virtual host: not stored under the default.
  Record(engine.get(), &port, kHtmlOnly);
  EXPECT_EQ(1, Count("daemon_html_would_store_agent_default"));

  config_.path_rules = PolicyRules("/docs/* scope=all");
  engine = NewEngine();
  EXPECT_NE(GoogleString::npos,
            Logged().find("applies only where the resolved scope is agents"));
}

// ---------------------------------------------------------------------------
// DaemonHtmlCachePolicy default-max-age: the fill, the stamp an entry stored
// with it records, and the scope a lookup sends for such an entry.

// The rule-fill stamp: a function of the request's stamp and the lifetime,
// under its own domain string, never 0, never the request's own stamp and
// never the agent-default stamp of the same lifetime.
TEST(DaemonHtmlRuleFillStampTest, DerivedAndDistinct) {
  const uint64 stamp = 0x5a17c0de00000001ULL;
  const uint64 a = DaemonHtmlRuleFillStamp(stamp, 300);
  EXPECT_EQ(a, DaemonHtmlRuleFillStamp(stamp, 300));
  EXPECT_NE(a, DaemonHtmlRuleFillStamp(stamp, 301));
  EXPECT_NE(a, DaemonHtmlRuleFillStamp(stamp + 1, 300));
  for (const uint64 own :
       {uint64{1}, uint64{2}, uint64{0x5A5A}, stamp, ~uint64{0}}) {
    for (const uint32_t lifetime : {0u, 1u, 300u, 86400u}) {
      const uint64 v = DaemonHtmlRuleFillStamp(own, lifetime);
      EXPECT_NE(0u, v) << own << " " << lifetime;
      EXPECT_NE(own, v) << own << " " << lifetime;
      EXPECT_NE(DaemonHtmlAgentDefaultStamp(own, lifetime), v)
          << own << " " << lifetime;
    }
  }
}

// The stamps persist in stored header blocks, so their derivation is
// pinned: these values were computed from the documented construction
// (SHA-256 of the domain string, its NUL, the stamp and the lifetime, big-
// endian) outside this code.  A change here leaves every page stored with a
// fill lifetime unanswered after an upgrade.
TEST(DaemonHtmlRuleFillStampTest, GoldenVectors) {
  struct Vector {
    uint64 stamp;
    uint32_t lifetime_s;
    uint64 rule_fill;
    uint64 agent_default;
  };
  const Vector kVectors[] = {
      {0x0123456789abcdefULL, 600, 0xef79537313b1aaedULL,
       0x1603e3830f820a0dULL},
      {1, 0, 0x8e0e6c54a9de84c4ULL, 0x6db8a1169de4d587ULL},
      {0x5A5A, 300, 0xbb5fbab0e544361dULL, 0xcc5647a6b6bded26ULL},
      {0xffffffffffffffffULL, 86400, 0x32eaaf5ac0e288faULL,
       0x89ec0d410de38fe9ULL},
  };
  for (const Vector& v : kVectors) {
    EXPECT_EQ(v.rule_fill, DaemonHtmlRuleFillStamp(v.stamp, v.lifetime_s))
        << v.stamp << " " << v.lifetime_s;
    EXPECT_EQ(v.agent_default,
              DaemonHtmlAgentDefaultStamp(v.stamp, v.lifetime_s))
        << v.stamp << " " << v.lifetime_s;
  }
}

// The rule-fill stamp's last step: a derived value that is 0, the
// request's stamp or the agent-default stamp becomes one that is none of
// them, also where avoiding one lands on another and where stepping on
// wraps through 0.
TEST(DaemonHtmlRuleFillStampTest, OtherThanBothSkipsAllThree) {
  const uint64 kMax = ~uint64{0};
  // Nothing to avoid: unchanged.
  EXPECT_EQ(7u, DaemonHtmlStampOtherThanBoth(7, 3, 5));
  // 0 passes the first step (stamp not 0) and is stepped past.
  EXPECT_EQ(1u, DaemonHtmlStampOtherThanBoth(0, 3, 5));
  // 0, then 1 the stamp, then 2 the other: 3.
  EXPECT_EQ(3u, DaemonHtmlStampOtherThanBoth(0, 1, 2));
  // The stamp: flipped to its neighbour.
  EXPECT_EQ(9u, DaemonHtmlStampOtherThanBoth(8, 8, 5));
  // The other: flipped to its neighbour.
  EXPECT_EQ(4u, DaemonHtmlStampOtherThanBoth(5, 3, 5));
  // Neighbours: the stamp flips onto the other, which flips back onto the
  // stamp; stepped past both.
  EXPECT_EQ(6u, DaemonHtmlStampOtherThanBoth(4, 4, 5));
  // The same at the top of the range: past both, through 0, to 1.
  EXPECT_EQ(1u, DaemonHtmlStampOtherThanBoth(kMax - 1, kMax - 1, kMax));
  // Stamp 1 is flipped to 2 (never 0), which is the other: past it, to 3.
  EXPECT_EQ(3u, DaemonHtmlStampOtherThanBoth(1, 1, 2));
  // Every result is none of the three.
  for (const uint64 derived :
       {uint64{0}, uint64{1}, uint64{2}, kMax - 1, kMax}) {
    for (const uint64 stamp : {uint64{1}, uint64{2}, kMax - 1, kMax}) {
      for (const uint64 other : {uint64{0}, uint64{1}, uint64{2}, kMax}) {
        const uint64 v = DaemonHtmlStampOtherThanBoth(derived, stamp, other);
        EXPECT_NE(0u, v);
        EXPECT_NE(stamp, v);
        EXPECT_NE(other, v);
      }
    }
  }
}

class DaemonHtmlRuleFillTest : public DaemonHtmlNoLifetimeTest {
 protected:
  static constexpr uint64 kOwn = 0x5A5A;

  DaemonHtmlRuleFillTest() {
    // The stored facts every lookup below reads: a current entry, recorded
    // for an anonymous request; each test says which stamp it records.
    abi_.mutable_injection()->facts.flags = kPsHtmlFactsPresent |
                                            kPsHtmlFactsStoreV2 |
                                            kPsHtmlFactsAnonymousRecorded;
  }

  DaemonHtmlRequestFacts Page(const char* path) {
    DaemonHtmlRequestFacts facts = MarkdownRequest();
    facts.path = path;
    return facts;
  }
  DaemonHtmlRequestFacts Html(const char* path, int agent_class) {
    DaemonHtmlRequestFacts facts = Page(path);
    facts.accept_lines = {"text/html"};
    facts.agent_class = agent_class;
    return facts;
  }

  // What one response with the origin's `lines` for `path` is stored as by
  // a new engine on config_: the stamp the entry records, or 0 when nothing
  // is written, with its lifetime in *lifetime.  Read from the write
  // parameters and the counters, not from the volume, so an entry an
  // earlier store left there does not matter; checked against the stamp of
  // the header block whenever one is written.
  uint64 StoredStamp(const char* path, const DaemonHtmlHeaderLines& lines,
                     uint32_t* lifetime = nullptr) {
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    abi_.ResetHtmlCalls();
    const int64 rule_fill = Count("daemon_html_would_store_rule_fill");
    const int64 agent_default = Count("daemon_html_would_store_agent_default");
    const DaemonHtmlRequestFacts facts = Page(path);
    Record(engine.get(), &port, lines, nullptr, nullptr, &facts);
    const std::vector<GoogleString> args = WriteParamsArgs();
    if (args.size() < 2) return 0;
    int64 parsed = 0;
    EXPECT_TRUE(StringToInt64(args[1], &parsed)) << args[1];
    const uint32_t seconds = static_cast<uint32_t>(parsed);
    if (lifetime != nullptr) *lifetime = seconds;
    const bool by_rule = Count("daemon_html_would_store_rule_fill") > rule_fill;
    const bool by_default =
        Count("daemon_html_would_store_agent_default") > agent_default;
    EXPECT_FALSE(by_rule && by_default);
    const uint64 stamp = by_rule ? DaemonHtmlRuleFillStamp(kOwn, seconds)
                         : by_default
                             ? DaemonHtmlAgentDefaultStamp(kOwn, seconds)
                             : kOwn;
    for (const uint64 written : abi_.sidecar_stamps()) {
      EXPECT_EQ(stamp, written) << path;
    }
    return stamp;
  }

  // One lookup by a new engine on config_ of an entry that records `entry`:
  // false when none is sent (with the result's reason in *reason).
  bool Lookup(const DaemonHtmlRequestFacts& facts, uint64 entry,
              RecordedServeRequest* out, GoogleString* reason = nullptr) {
    abi_.mutable_injection()->facts.entry_policy_stamp = entry;
    abi_.ResetHtmlCalls();
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    const DaemonHtmlServeResult result = engine->Serve(facts, &port);
    if (reason != nullptr) *reason = result.reason;
    if (abi_.serve_requests().empty()) return false;
    *out = abi_.serve_requests()[0];
    return true;
  }

  DaemonHtmlHeaderLines WithMaxAge(uint32_t seconds) {
    return {{"Content-Type", "text/html"},
            {"Cache-Control",
             StrCat("max-age=", IntegerToString(static_cast<int>(seconds)))}};
  }
};

// A rule's default-max-age stores a page with no caching line, for an
// anonymous request, with that lifetime: classified again with it stated,
// recorded with no directive the origin did not send, under the rule-fill
// stamp; whatever the virtual host's scope (the scope is decided per entry
// at the lookup).  A page with any caching line keeps its own answer.
TEST_F(DaemonHtmlRuleFillTest, FillStoresOnlyAPageWithNoCachingLine) {
  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.path_rules = PolicyRules("/blog/* default-max-age=600");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  const DaemonHtmlRequestFacts blog = Page("/blog/a");
  Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, &blog);
  ASSERT_EQ(4u, abi_.store_views.size());
  EXPECT_FALSE(HasLine(abi_.store_views[0], "Cache-Control", "max-age=600"));
  EXPECT_TRUE(HasLine(abi_.store_views[2], "Cache-Control", "max-age=600"));
  EXPECT_TRUE(HasLine(abi_.store_views[3], "Cache-Control", "max-age=600"));
  std::vector<GoogleString> args = WriteParamsArgs();
  ASSERT_GE(args.size(), 4u);
  EXPECT_EQ("600", args[1]);
  EXPECT_EQ(IntegerToString(kPsHtmlStoreFlagRequestAnonymous), args[2]);
  EXPECT_EQ("0", args[3]);
  ASSERT_EQ(1u, abi_.sidecar_writes().size());
  for (const auto& line : abi_.sidecar_writes()[0]) {
    EXPECT_FALSE(StringCaseEqual(line.first, "Cache-Control")) << line.second;
  }
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 600), abi_.sidecar_stamps()[0]);
  EXPECT_EQ(1, Count("daemon_html_would_store_rule_fill"));
  EXPECT_EQ(0, Count("daemon_html_would_store_agent_default"));
  EXPECT_EQ(0, Count("daemon_html_refused_no_lifetime"));

  // The origin's own lifetime stands, under the request's own stamp, and
  // is never classified again.
  EXPECT_EQ(kOwn, StoredStamp("/blog/a", WithMaxAge(60)));
  EXPECT_EQ(2u, abi_.store_views.size() - 4);
  // Any caching line, a directive that refuses included: never filled.
  const DaemonHtmlHeaderLines kRefusing[] = {
      {{"Content-Type", "text/html"}, {"Cache-Control", "no-store"}},
      {{"Content-Type", "text/html"}, {"Cache-Control", "private"}},
      {{"Content-Type", "text/html"}, {"Cache-Control", "no-cache"}},
      {{"Content-Type", "text/html"}, {"Cache-Control", "max-age=0"}},
      {{"Content-Type", "text/html"}, {"Expires", "0"}},
  };
  for (const DaemonHtmlHeaderLines& lines : kRefusing) {
    const size_t views = abi_.store_views.size();
    EXPECT_EQ(0u, StoredStamp("/blog/a", lines)) << lines[1].second;
    EXPECT_EQ(views + 2, abi_.store_views.size()) << lines[1].second;
  }
  // A refusal before the lifetime (Set-Cookie, say) is never lifted.
  abi_.by_lifetime = false;
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  abi_.Queue(kPsHtmlStoreActionRefuse, "private");
  {
    const size_t views = abi_.store_views.size();
    EXPECT_EQ(0u, StoredStamp("/blog/a", {{"Content-Type", "text/html"},
                                          {"Set-Cookie", "session=1"}}));
    EXPECT_EQ(views + 2, abi_.store_views.size());
  }
  abi_.by_lifetime = true;
  // A request with a blocking cookie, which explicit-public lets reach the
  // library: not anonymous, never filled.
  config_.credentialed = kPsHtmlCredentialedExplicitPublic;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesBlocking;
  engine = NewEngine();
  DaemonHtmlRequestFacts cookie = AnalyticsCookieRequest();
  cookie.path = "/blog/a";
  abi_.ResetHtmlCalls();
  const size_t views = abi_.store_views.size();
  Record(engine.get(), &port, kHtmlOnly, nullptr, nullptr, &cookie);
  EXPECT_EQ(views + 2, abi_.store_views.size());
  EXPECT_TRUE(abi_.sidecar_stamps().empty());
  EXPECT_EQ(1, Count("daemon_html_would_store_rule_fill"));
}

// A request with credentials is never filled: an Authorization header or
// an authenticated user, with either credentialed policy.  And a lookup
// for such a request is never answered from a rule-filled entry, even
// under the rule's own scope=all and a library that says serve: it is
// refused (auth_request) before the entry is read.
TEST_F(DaemonHtmlRuleFillTest, NeverForARequestWithCredentials) {
  config_.path_rules = PolicyRules("/blog/* default-max-age=600,scope=all");
  for (const int credentialed :
       {kPsHtmlCredentialedAnonymousOnly, kPsHtmlCredentialedExplicitPublic}) {
    config_.credentialed = credentialed;
    for (const bool header : {true, false}) {
      SCOPED_TRACE(StrCat(header ? "Authorization" : "authenticated user", " ",
                          IntegerToString(credentialed)));
      std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
      InlinePort port;
      abi_.ResetHtmlCalls();
      DaemonHtmlRequestFacts facts = Page("/blog/a");
      facts.has_authorization = header;
      facts.authenticated_user = !header;
      std::unique_ptr<DaemonHtmlRecording> rec =
          engine->StartRecording(facts, &port);
      if (rec != nullptr) {
        rec->set_status(200);
        rec->SetOriginHeaders(kHtmlOnly);
        rec->SetBaselineHeaders(kHtmlOnly);
        rec->NoteStoreHeaders(kHtmlOnly);
        rec->NoteFinalHeaders(kHtmlOnly);
        rec->AddBody(kBody, sizeof(kBody) - 1);
        rec->set_body_ended();
        rec->Finish(false);
      }
      EXPECT_TRUE(abi_.sidecar_stamps().empty());
      EXPECT_EQ(0, Count("daemon_html_would_store_rule_fill"));

      config_.mode = DaemonHtmlMode::kServeCachedHtml;
      abi_.mutable_injection()->wants_markdown = 0;
      abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
      DaemonHtmlRequestFacts html = facts;
      html.accept_lines = {"text/html"};
      html.agent_class = 3;
      abi_.mutable_injection()->facts.entry_policy_stamp =
          DaemonHtmlRuleFillStamp(kOwn, 600);
      engine = NewEngine();
      abi_.ResetHtmlCalls();
      const DaemonHtmlServeResult served = engine->Serve(html, &port);
      // Refused before the entry is read, for the credentials: the library
      // is never asked, so nothing it says can reach the client.
      EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, served.kind);
      EXPECT_EQ("auth_request", served.reason);
      EXPECT_TRUE(abi_.serve_requests().empty());
      config_.mode = DaemonHtmlMode::kServeVariants;
      abi_.mutable_injection()->wants_markdown = 1;
      abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
    }
  }
}

// A page with validators and no caching header, which would be stored with
// no lifetime (and never answered), is stored with the rule's lifetime
// instead, validators kept, under the rule-fill stamp; with
// default-max-age=0 it is stored as before, with no lifetime.
TEST_F(DaemonHtmlRuleFillTest, StoresAValidatorOnlyPage) {
  config_.path_rules =
      PolicyRules("/blog/* default-max-age=600 /news/* default-max-age=0");
  const DaemonHtmlHeaderLines kValidated = {
      {"Content-Type", "text/html"},
      {"ETag", "\"v1\""},
      {"Last-Modified", "Thu, 01 Jan 2026 00:00:00 GMT"}};
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  abi_.ResetHtmlCalls();
  abi_.store_views.clear();
  const DaemonHtmlRequestFacts blog = Page("/blog/a");
  Record(engine.get(), &port, kValidated, nullptr, nullptr, &blog);
  ASSERT_EQ(4u, abi_.store_views.size());
  EXPECT_TRUE(HasLine(abi_.store_views[2], "Cache-Control", "max-age=600"));
  std::vector<GoogleString> args = WriteParamsArgs();
  ASSERT_GE(args.size(), 4u);
  EXPECT_EQ("600", args[1]);
  EXPECT_EQ(IntegerToString(kPsHtmlStoreFlagRequestAnonymous |
                            StoreAbi::kHasValidatorsBit),
            args[2]);
  EXPECT_EQ("0", args[3]);
  ASSERT_EQ(1u, abi_.sidecar_writes().size());
  EXPECT_TRUE(HasLine(abi_.sidecar_writes()[0], "ETag", "\"v1\""));
  for (const auto& line : abi_.sidecar_writes()[0]) {
    EXPECT_FALSE(StringCaseEqual(line.first, "Cache-Control")) << line.second;
  }
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 600), abi_.sidecar_stamps()[0]);
  EXPECT_EQ(1, Count("daemon_html_would_store_rule_fill"));
  EXPECT_EQ(0, Count("daemon_html_would_store_validators_only"));

  // default-max-age=0: kept for its validators alone, with no lifetime,
  // under the request's own stamp.
  abi_.ResetHtmlCalls();
  abi_.store_views.clear();
  const DaemonHtmlRequestFacts news = Page("/news/a");
  Record(engine.get(), &port, kValidated, nullptr, nullptr, &news);
  EXPECT_EQ(2u, abi_.store_views.size());
  args = WriteParamsArgs();
  ASSERT_GE(args.size(), 2u);
  EXPECT_EQ("0", args[1]);
  ASSERT_EQ(1u, abi_.sidecar_stamps().size());
  EXPECT_EQ(kOwn, abi_.sidecar_stamps()[0]);
  EXPECT_EQ(1, Count("daemon_html_would_store_rule_fill"));
  EXPECT_EQ(1, Count("daemon_html_would_store_validators_only"));
}

// default-max-age=0 gives the path no fill, the agent default's included,
// and does not turn caching off: an origin lifetime is still stored.
TEST_F(DaemonHtmlRuleFillTest, DefaultMaxAgeZeroTurnsTheAgentDefaultOff) {
  ConfigureAgentDefault(300);
  config_.path_rules = PolicyRules("/news/* default-max-age=0");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_EQ(GoogleString::npos, Logged().find("has no effect"));
  const int64 absent = Count("daemon_html_refused_no_lifetime_absent");
  EXPECT_EQ(0u, StoredStamp("/news/a", kHtmlOnly));
  EXPECT_EQ(absent + 1, Count("daemon_html_refused_no_lifetime_absent"));
  EXPECT_EQ(DaemonHtmlAgentDefaultStamp(kOwn, 300),
            StoredStamp("/page", kHtmlOnly));
  uint32_t lifetime = 0;
  EXPECT_EQ(kOwn, StoredStamp("/news/a", WithMaxAge(60), &lifetime));
  EXPECT_EQ(60u, lifetime);
  // An agent-default entry stored there earlier is no longer matched.
  RecordedServeRequest sent;
  ASSERT_TRUE(
      Lookup(Page("/news/a"), DaemonHtmlAgentDefaultStamp(kOwn, 300), &sent));
  EXPECT_EQ(kOwn, sent.policy_stamp);
}

// DaemonHtmlCacheMaxAge caps the fill, and the stamp records the capped
// lifetime; with no cap the rule's own value applies, up to 86400.
TEST_F(DaemonHtmlRuleFillTest, FillIsCappedByMaxAge) {
  config_.path_rules =
      PolicyRules("/blog/* default-max-age=600 /long/* default-max-age=86400");
  config_.max_age_s = 60;
  uint32_t lifetime = 0;
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 60),
            StoredStamp("/blog/a", kHtmlOnly, &lifetime));
  EXPECT_EQ(60u, lifetime);
  EXPECT_TRUE(HasLine(abi_.store_views.back(), "Cache-Control", "max-age=60"));
  config_.max_age_s = 0;
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 600),
            StoredStamp("/blog/a", kHtmlOnly, &lifetime));
  EXPECT_EQ(600u, lifetime);
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 86400),
            StoredStamp("/long/a", kHtmlOnly, &lifetime));
  EXPECT_EQ(86400u, lifetime);
}

// No fill where the configuration does not store: below C API 1.15, in
// report-only (counted as an absent refusal, what it would store), with
// AgentOptimize off; and none for a path holding ";" or a backslash, which
// takes the virtual host's values.
TEST_F(DaemonHtmlRuleFillTest, FillOnlyWhereItCanApply) {
  config_.path_rules = PolicyRules("/blog/* default-max-age=600");
  struct Case {
    const char* what;
    bool set_15;
    DaemonHtmlMode mode;
    bool agent_optimize;
    const char* path;
  };
  const Case kCases[] = {
      {"below 1.15", false, DaemonHtmlMode::kServeVariants, true, "/blog/a"},
      {"report-only", true, DaemonHtmlMode::kReportOnly, true, "/blog/a"},
      {"AgentOptimize off", true, DaemonHtmlMode::kServeVariants, false,
       "/blog/a"},
      {"a ; path", true, DaemonHtmlMode::kServeVariants, true, "/blog/a;x=1"},
      {"a \\ path", true, DaemonHtmlMode::kServeVariants, true, "/blog/a\\b"},
  };
  for (const Case& c : kCases) {
    abi_.mutable_injection()->has_set_15 = c.set_15;
    config_.mode = c.mode;
    config_.agent_optimize = c.agent_optimize;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    InlinePort port;
    abi_.ResetHtmlCalls();
    const size_t views = abi_.store_views.size();
    const DaemonHtmlRequestFacts facts = Page(c.path);
    std::unique_ptr<DaemonHtmlRecording> rec =
        engine->StartRecording(facts, &port);
    if (rec != nullptr) {
      rec->set_status(200);
      rec->SetOriginHeaders(kHtmlOnly);
      rec->SetBaselineHeaders(kHtmlOnly);
      rec->NoteStoreHeaders(kHtmlOnly);
      rec->NoteFinalHeaders(kHtmlOnly);
      rec->AddBody(kBody, sizeof(kBody) - 1);
      rec->set_body_ended();
      rec->Finish(false);
    }
    EXPECT_LE(abi_.store_views.size(), views + 2) << c.what;
    EXPECT_TRUE(abi_.sidecar_stamps().empty()) << c.what;
  }
  EXPECT_EQ(0, Count("daemon_html_would_store_rule_fill"));
  EXPECT_LE(2, Count("daemon_html_rule_positive_ignored"));
}

// The scope a lookup sends for a rule-filled entry is the control: all only
// when the path's rule itself says scope=all; agents under an inherited all
// and under agents.  An entry the origin gave a lifetime takes the path's
// resolved scope, as before.  Scope edits never change the stamp sent.
TEST_F(DaemonHtmlRuleFillTest, ARuleFilledEntryReachesAllOnlyUnderItsRule) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->wants_markdown = 0;
  const uint64 kFill = DaemonHtmlRuleFillStamp(kOwn, 300);
  struct Case {
    const char* what;
    int vhost_scope;
    const char* rules;
    uint64 entry;
    // The scope sent to an agent and to another visitor (-1: pre-gated).
    int agent_scope;
    int other_scope;
  };
  const int kAgents = kPsHtmlServeScopeAgents;
  const int kAll = kPsHtmlServeScopeAll;
  const Case kCases[] = {
      {"inherited all", kAll, "/docs/* default-max-age=300", kFill, kAgents,
       kAgents},
      {"rule all on an all vhost", kAll,
       "/docs/* default-max-age=300,scope=all", kFill, kAll, kAll},
      {"rule all on an agents vhost", kAgents,
       "/docs/* default-max-age=300,scope=all", kFill, kAll, kAll},
      {"agents vhost", kAgents, "/docs/* default-max-age=300", kFill, kAgents,
       -1},
      {"rule agents on an all vhost", kAll,
       "/docs/* default-max-age=300,scope=agents", kFill, kAgents, -1},
      {"an origin entry, inherited all", kAll, "/docs/* default-max-age=300",
       kOwn, kAll, kAll},
      {"an origin entry, agents vhost", kAgents, "/docs/* default-max-age=300",
       kOwn, kAgents, -1},
  };
  for (const Case& c : kCases) {
    config_.serve_scope = c.vhost_scope;
    config_.path_rules = PolicyRules(c.rules);
    for (const int agent_class : {3, 0}) {
      const int want = agent_class == 3 ? c.agent_scope : c.other_scope;
      RecordedServeRequest sent;
      GoogleString reason;
      const bool looked_up =
          Lookup(Html("/docs/a", agent_class), c.entry, &sent, &reason);
      if (want < 0) {
        EXPECT_FALSE(looked_up) << c.what;
        EXPECT_EQ("scope", reason) << c.what;
        continue;
      }
      ASSERT_TRUE(looked_up) << c.what << " " << agent_class;
      EXPECT_EQ(c.entry, sent.policy_stamp) << c.what << " " << agent_class;
      EXPECT_EQ(want, sent.serve_scope) << c.what << " " << agent_class;
    }
  }
  // The Markdown lookup of a rule-filled entry follows the same rule.
  config_.mode = DaemonHtmlMode::kServeVariants;
  abi_.mutable_injection()->wants_markdown = 1;
  config_.serve_scope = kAll;
  config_.path_rules = PolicyRules("/docs/* default-max-age=300");
  RecordedServeRequest sent;
  ASSERT_TRUE(Lookup(Page("/docs/a"), kFill, &sent));
  EXPECT_EQ(kFill, sent.policy_stamp);
  EXPECT_EQ(kAgents, sent.serve_scope);
}

// An agent-default entry on a path whose rule has its own default-max-age
// (with or without scope=all) is never matched there, and never sent the
// scope all.
TEST_F(DaemonHtmlRuleFillTest, AnAgentDefaultEntryUnderAFillRule) {
  ConfigureAgentDefault(300);
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  abi_.mutable_injection()->wants_markdown = 0;
  for (const char* rules : {"/docs/* default-max-age=300",
                            "/docs/* default-max-age=300,scope=all"}) {
    config_.path_rules = PolicyRules(rules);
    RecordedServeRequest sent;
    ASSERT_TRUE(Lookup(Html("/docs/a", 3),
                       DaemonHtmlAgentDefaultStamp(kOwn, 300), &sent))
        << rules;
    EXPECT_EQ(kOwn, sent.policy_stamp) << rules;
    EXPECT_EQ(kPsHtmlServeScopeAgents, sent.serve_scope) << rules;
  }
}

// DaemonHtmlCacheCredentialed explicit-public: a request with a blocking
// cookie is never answered from a rule-filled entry, even under the rule's
// own scope=all and even if the library said serve (the engine refuses it,
// as an invariant); an entry the origin gave a lifetime is the library's to
// judge, as before.
TEST_F(DaemonHtmlRuleFillTest, ACookieRequestNeverGetsARuleFilledEntry) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.credentialed = kPsHtmlCredentialedExplicitPublic;
  config_.path_rules = PolicyRules("/docs/* default-max-age=300,scope=all");
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesBlocking;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
  DaemonHtmlRequestFacts cookie = AnalyticsCookieRequest();
  cookie.path = "/docs/a";
  cookie.accept_lines = {"text/html"};
  const int64 refused = Count("daemon_html_served_credentialed_refused");
  RecordedServeRequest sent;
  GoogleString reason;
  ASSERT_TRUE(
      Lookup(cookie, DaemonHtmlRuleFillStamp(kOwn, 300), &sent, &reason));
  EXPECT_NE(0u, sent.request_flags & kPsHtmlServeRequestHasCookie);
  EXPECT_EQ("credentialed", reason);
  EXPECT_EQ(refused + 1, Count("daemon_html_served_credentialed_refused"));
  // Without the cookie the same entry is answered under the rule's scope.
  DaemonHtmlRequestFacts plain = Html("/docs/a", 0);
  ASSERT_TRUE(
      Lookup(plain, DaemonHtmlRuleFillStamp(kOwn, 300), &sent, &reason));
  EXPECT_EQ(kPsHtmlServeScopeAll, sent.serve_scope);
  EXPECT_NE("credentialed", reason);
  // An origin entry with the cookie: the engine leaves it to the library.
  ASSERT_TRUE(Lookup(cookie, kOwn, &sent, &reason));
  EXPECT_NE("credentialed", reason);
  EXPECT_EQ(refused + 1, Count("daemon_html_served_credentialed_refused"));
}

// Under explicit-public a cookie request reaches the library for an origin
// entry; the library's cookie_request refusal is counted as an HTML
// fall-through, not as a refused answer.
TEST_F(DaemonHtmlRuleFillTest, ALibraryCookieRefusalIsCounted) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.credentialed = kPsHtmlCredentialedExplicitPublic;
  config_.path_rules = PolicyRules("/docs/* default-max-age=300,scope=all");
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->cookies.cookie_class = kPsHtmlCookiesBlocking;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  abi_.mutable_injection()->verdict.reason = 3;  // cookie_request
  DaemonHtmlRequestFacts cookie = AnalyticsCookieRequest();
  cookie.path = "/docs/a";
  cookie.accept_lines = {"text/html"};
  const int64 counted = Count("daemon_html_fallthrough_cookie_request");
  const int64 refused = Count("daemon_html_served_credentialed_refused");
  RecordedServeRequest sent;
  GoogleString reason;
  ASSERT_TRUE(Lookup(cookie, kOwn, &sent, &reason));
  EXPECT_NE(0u, sent.request_flags & kPsHtmlServeRequestHasCookie);
  EXPECT_EQ("cookie_request", reason);
  EXPECT_EQ(counted + 1, Count("daemon_html_fallthrough_cookie_request"));
  EXPECT_EQ(refused, Count("daemon_html_served_credentialed_refused"));
  EXPECT_EQ(0, Count("daemon_html_fallthrough_other"));
}

// Every fall-through the library gives for a stored page is counted exactly
// once under daemon_html_fallthrough_: its own counter, or "other" for a
// reason with none (a name this module does not know, or no name at all).
TEST_F(DaemonHtmlRuleFillTest, EveryLibraryFallThroughIsCounted) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAll;
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  auto total = [this] {
    int64 sum = 0;
    for (const char* const* r = RewriteStats::kDaemonHtmlFallthroughReasons;
         *r != nullptr; ++r) {
      sum += Count(StrCat("daemon_html_fallthrough_", *r).c_str());
    }
    return sum;
  };
  std::vector<GoogleString> library;
  for (const char* name : abi_.mutable_injection()->reason_names) {
    library.push_back(name);
  }
  const int kNoName = static_cast<int>(library.size());
  for (int code = 0; code <= kNoName; ++code) {
    abi_.mutable_injection()->verdict.reason = code;
    const GoogleString name = code < kNoName ? library[code] : "other";
    GoogleString counter = StrCat("daemon_html_fallthrough_", name);
    if (stats_.FindVariable(counter) == nullptr) {
      counter = "daemon_html_fallthrough_other";
    }
    const int64 before = Count(counter.c_str());
    const int64 sum = total();
    RecordedServeRequest sent;
    GoogleString reason;
    ASSERT_TRUE(Lookup(Html("/docs/a", 3), kOwn, &sent, &reason)) << name;
    EXPECT_EQ(name, reason) << name;
    EXPECT_EQ(before + 1, Count(counter.c_str())) << name;
    EXPECT_EQ(sum + 1, total()) << name;
  }
  // Each reason the library gives on the HTML path has its own counter.
  const char* const kHtmlPath[] = {"mode",
                                   "auth_request",
                                   "cookie_request",
                                   "client_no_cache",
                                   "needs_validation",
                                   "stale",
                                   "headers_not_reproducible",
                                   "sidecar_missing",
                                   "purged",
                                   "absent",
                                   "method",
                                   "range",
                                   "cors",
                                   "no_transform",
                                   "skew",
                                   "scope",
                                   "capped",
                                   "conditional",
                                   "credentialed",
                                   "legacy_entry",
                                   "policy_mismatch"};
  for (const char* name : kHtmlPath) {
    EXPECT_NE(nullptr,
              stats_.FindVariable(StrCat("daemon_html_fallthrough_", name)))
        << name;
  }
}

// Auto grace gives a rule-filled entry none (its lifetime is the
// configuration's guess), counted as a rule_fill veto; an explicit grace,
// the rule's or the virtual host's, applies to it.
TEST_F(DaemonHtmlRuleFillTest, AutoGraceIsZeroForARuleFilledEntry) {
  abi_.mutable_injection()->has_set_16 = true;
  abi_.mutable_injection()->has_set_17 = true;
  abi_.mutable_injection()->has_set_18 = true;
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAgents;
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  abi_.mutable_injection()->verdict.reason = 6;  // stale
  const uint64 kFill = DaemonHtmlRuleFillStamp(kOwn, 300);
  struct Case {
    const char* what;
    const char* rules;
    int64 vhost_grace;
    uint64 entry;
    uint32_t sent;
    int64 vetoed;
  };
  const Case kCases[] = {
      {"auto, filled", "/docs/* default-max-age=300", -1, kFill, 0, 1},
      {"auto, origin", "/docs/* default-max-age=300", -1, kOwn, 3600, 0},
      {"rule grace, filled", "/docs/* default-max-age=300,grace=120", -1, kFill,
       120, 0},
      {"vhost grace, filled", "/docs/* default-max-age=300", 90, kFill, 90, 0},
  };
  for (const Case& c : kCases) {
    config_.path_rules = PolicyRules(c.rules);
    config_.grace_s = c.vhost_grace;
    const int64 vetoed = Count("daemon_html_grace_vetoed_rule_fill");
    RecordedServeRequest sent;
    GoogleString reason;
    ASSERT_TRUE(Lookup(Html("/docs/a", 3), c.entry, &sent, &reason)) << c.what;
    EXPECT_EQ("stale", reason) << c.what;
    EXPECT_EQ(c.entry, sent.policy_stamp) << c.what;
    EXPECT_EQ(c.sent, sent.grace_s) << c.what;
    EXPECT_EQ(vetoed + c.vetoed, Count("daemon_html_grace_vetoed_rule_fill"))
        << c.what;
  }
  EXPECT_EQ(0, Count("daemon_html_grace_vetoed_agent_default"));
}

// Monotonicity: a response stored through a fill is also stored, with the
// same lifetime, when the origin itself sends Cache-Control: max-age with
// that lifetime, for any fill, cap, scope and later refusal.
TEST_F(DaemonHtmlRuleFillTest, AFilledPageIsOneTheOriginLifetimeStores) {
  int filled = 0;
  for (const uint32_t fill : {1u, 60u, 600u, 86400u}) {
    for (const uint32_t cap : {0u, 300u}) {
      for (const char* scope : {"", ",scope=all", ",scope=agents"}) {
        for (const char* refusal :
             {static_cast<const char*>(nullptr), "size"}) {
          const GoogleString rules = StrCat(
              "/p default-max-age=", IntegerToString(static_cast<int>(fill)),
              scope);
          SCOPED_TRACE(StrCat(rules, " cap ",
                              IntegerToString(static_cast<int>(cap)), " ",
                              refusal == nullptr ? "-" : refusal));
          config_.path_rules = PolicyRules(rules);
          config_.max_age_s = cap;
          abi_.refuse_with_lifetime = refusal;
          uint32_t lifetime = 0;
          const uint64 stamp = StoredStamp("/p", kHtmlOnly, &lifetime);
          EXPECT_EQ(refusal == nullptr, stamp != 0);
          if (stamp == 0) continue;
          ++filled;
          EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, lifetime), stamp);
          uint32_t origin_lifetime = 0;
          EXPECT_EQ(kOwn,
                    StoredStamp("/p", WithMaxAge(lifetime), &origin_lifetime));
          EXPECT_EQ(lifetime, origin_lifetime);
        }
      }
    }
  }
  abi_.refuse_with_lifetime = nullptr;
  EXPECT_EQ(24, filled);
}

// What a configuration change invalidates: two engines on one volume, an
// old and a new configuration, in both directions.  An entry one stored is
// matched by the other's lookup exactly when the other would store it with
// the same stamp (neither serves an entry it would not store), and the rows
// of the table say which entries are kept.
TEST_F(DaemonHtmlRuleFillTest, ConfigurationChangesInvalidateOnlyTheFill) {
  struct Setup {
    const char* rules;
    uint32_t agent_default;
    int scope;
    uint32_t max_age;
    int64 grace;
  };
  const int kAgents = kPsHtmlServeScopeAgents;
  const int kAll = kPsHtmlServeScopeAll;
  struct Row {
    const char* what;
    Setup a;
    Setup b;
    // The entry stored for a page with no caching line is kept.
    bool fill_kept;
  };
  const Row kRows[] = {
      {"reorder",
       {"/x off /blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* default-max-age=600 /x off", 0, kAgents, 3600, -1},
       true},
      {"pattern edit, same fill",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/b* default-max-age=600", 0, kAgents, 3600, -1},
       true},
      {"rule grace and scope",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* default-max-age=600,grace=60,scope=all", 0, kAgents, 3600, -1},
       true},
      {"vhost scope and grace",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* default-max-age=600", 0, kAll, 3600, 120},
       true},
      {"fill changed",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* default-max-age=300", 0, kAgents, 3600, -1},
       false},
      {"MaxAge changes the effective fill",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* default-max-age=600", 0, kAgents, 300, -1},
       false},
      {"rule removed",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"", 0, kAgents, 3600, -1},
       false},
      {"rule without a fill",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* grace=60", 0, kAgents, 3600, -1},
       false},
      {"default-max-age=0 added",
       {"", 300, kAgents, 3600, -1},
       {"/blog/* default-max-age=0", 300, kAgents, 3600, -1},
       false},
      {"scope=all added on an agents vhost",
       {"", 300, kAgents, 3600, -1},
       {"/blog/* scope=all", 300, kAgents, 3600, -1},
       false},
      {"a rule fill where the agent default was",
       {"", 600, kAgents, 3600, -1},
       {"/blog/* default-max-age=600", 600, kAgents, 3600, -1},
       false},
      {"agent default kept beside an unrelated rule",
       {"", 300, kAgents, 3600, -1},
       {"/other/* default-max-age=60", 300, kAgents, 3600, -1},
       true},
      {"off added",
       {"/blog/* default-max-age=600", 0, kAgents, 3600, -1},
       {"/blog/* off", 0, kAgents, 3600, -1},
       false},
  };
  auto apply = [this](const Setup& setup) {
    config_.path_rules = PolicyRules(setup.rules);
    config_.agent_default_max_age_s = setup.agent_default;
    config_.serve_scope = setup.scope;
    config_.max_age_s = setup.max_age;
    config_.grace_s = setup.grace;
  };
  for (const Row& row : kRows) {
    for (const bool forward : {true, false}) {
      const Setup& from = forward ? row.a : row.b;
      const Setup& to = forward ? row.b : row.a;
      const GoogleString what =
          StrCat(row.what, forward ? " (old to new)" : " (new to old)");
      for (const bool with_line : {false, true}) {
        const DaemonHtmlHeaderLines lines =
            with_line ? WithMaxAge(60) : kHtmlOnly;
        // A page under an off rule is never stored.
        if (StringPiece(from.rules) == "/blog/* off") continue;
        apply(from);
        const uint64 stored = StoredStamp("/blog/a", lines);
        if (stored == 0) continue;
        apply(to);
        // An off rule on the page records nothing and looks nothing up.
        const bool off = StringPiece(to.rules) == "/blog/* off";
        const uint64 would_store = off ? 0 : StoredStamp("/blog/a", lines);
        RecordedServeRequest sent;
        GoogleString reason;
        const bool served = Lookup(Page("/blog/a"), stored, &sent, &reason) &&
                            sent.policy_stamp == stored;
        const char* entry = with_line ? ", origin entry" : ", filled entry";
        EXPECT_EQ(would_store == stored, served) << what << entry;
        EXPECT_EQ(with_line ? !off : row.fill_kept, served) << what << entry;
      }
    }
  }
}

// Breaker-capped modes with a fill: a content trip while a page is being
// recorded stores nothing (the page is only reported); after a hit-path
// trip only the Markdown copy of a filled page is answered.
// A tripped breaker caps what is served, not what a purge removes: the
// removal reads the configured mode, so a purge still clears.
TEST_F(DaemonHtmlRuleFillTest, APurgeUnderABreakerTripStillClears) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
  abi_.mutable_injection()->facts.entry_policy_stamp = 0x1234;
  engine->Serve(Html("/other", 3), &port);
  ASSERT_EQ(DaemonHtmlBreakerState::kContent, engine->BreakerStatus().state);
  ASSERT_LT(engine->effective_mode(), DaemonHtmlMode::kServeVariants);
  EXPECT_EQ(DaemonHtmlPurgeOutcome::kCleared,
            PurgeOutcome(engine.get(), "https://www.example.test/page"));
}

TEST_F(DaemonHtmlRuleFillTest, FillUnderABreakerTrip) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.path_rules = PolicyRules("/page default-max-age=300");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  InlinePort port;
  abi_.ResetHtmlCalls();
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine->StartRecording(Page("/page"), &port);
  ASSERT_NE(nullptr, rec);
  rec->set_status(200);
  rec->SetOriginHeaders(kHtmlOnly);
  rec->SetBaselineHeaders(kHtmlOnly);
  rec->NoteStoreHeaders(kHtmlOnly);
  rec->NoteFinalHeaders(kHtmlOnly);
  rec->AddBody(kBody, sizeof(kBody) - 1);
  rec->set_body_ended();
  // The content breaker trips: the library served an entry the credentialed
  // check refuses (one recorded under another stamp).
  abi_.mutable_injection()->wants_markdown = 0;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionServeHtml;
  abi_.mutable_injection()->facts.entry_policy_stamp = 0x1234;
  engine->Serve(Html("/other", 3), &port);
  ASSERT_EQ(DaemonHtmlBreakerState::kContent, engine->BreakerStatus().state);
  rec->Finish(false);
  EXPECT_TRUE(WriteParamsArgs().empty());
  EXPECT_TRUE(abi_.sidecar_stamps().empty());
  EXPECT_EQ(1, Count("daemon_html_would_store_rule_fill"));

  // A hit-path trip: the HTML lookup answered with a validation.
  const uint64 kFill = DaemonHtmlRuleFillStamp(kOwn, 300);
  engine = NewEngine();
  abi_.mutable_injection()->facts.entry_policy_stamp = kFill;
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionValidate;
  engine->Serve(Html("/page", 3), &port);
  ASSERT_EQ(DaemonHtmlBreakerState::kHitPath, engine->BreakerStatus().state);
  abi_.ResetHtmlCalls();
  abi_.mutable_injection()->verdict.action = kPsHtmlServeActionFallThrough;
  engine->Serve(Html("/page", 3), &port);
  EXPECT_TRUE(abi_.serve_requests().empty());
  abi_.mutable_injection()->wants_markdown = 1;
  DaemonHtmlRequestFacts markdown = Page("/page");
  markdown.agent_class = 3;
  engine->Serve(markdown, &port);
  ASSERT_FALSE(abi_.serve_requests().empty());
  EXPECT_EQ(kFill, abi_.serve_requests()[0].policy_stamp);
  EXPECT_EQ(kPsHtmlServeScopeAgents, abi_.serve_requests()[0].serve_scope);
}

// The shared vectors pagespeed-doctor's resolver reads: for each case that
// states a fill, what a page with no caching line is stored with (the
// virtual host has no agent default, so -1 stores nothing).
TEST_F(DaemonHtmlRuleFillTest, SharedVectorsFill) {
  std::ifstream in(
      StrCat(GTestSrcDir(), "/test/system/daemon_html/policy_rule_vectors.json")
          .c_str(),
      std::ios::binary);
  ASSERT_TRUE(in.good());
  Json::Value root;
  Json::CharReaderBuilder builder;
  std::string errors;
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  config_.max_age_s = 0;
  int cases = 0;
  for (const Json::Value& set : root["sets"]) {
    if (!set.isMember("vhost")) continue;
    config_.serve_scope = set["vhost"]["scope"].asString() == "all"
                              ? kPsHtmlServeScopeAll
                              : kPsHtmlServeScopeAgents;
    GoogleString stored;
    for (const Json::Value& rule : set["rules"]) {
      StrAppend(&stored, stored.empty() ? "" : " ", rule[0].asString(), " ",
                rule[1].asString());
    }
    config_.path_rules = PolicyRules(stored);
    for (const Json::Value& c : set["cases"]) {
      if (!c.isMember("fill")) continue;
      ++cases;
      const GoogleString path = c["path"].asString();
      const int64 fill = c["fill"].asInt64();
      uint32_t lifetime = 0;
      const uint64 stamp = StoredStamp(path.c_str(), kHtmlOnly, &lifetime);
      if (fill <= 0) {
        EXPECT_EQ(0u, stamp) << stored << " " << path;
        continue;
      }
      EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, static_cast<uint32_t>(fill)),
                stamp)
          << stored << " " << path;
      EXPECT_EQ(static_cast<uint32_t>(fill), lifetime) << stored << " " << path;
    }
  }
  EXPECT_GE(cases, 6);
}

// The agent default is said to have no effect where no path can use it: a
// rule's own default-max-age replaces it on that rule's paths.
TEST_F(DaemonHtmlRuleFillTest, AgentDefaultIgnoredWhereEveryRuleFills) {
  ConfigureAgentDefault(300);
  config_.serve_scope = kPsHtmlServeScopeAll;
  config_.path_rules = PolicyRules("/docs/* scope=agents,default-max-age=60");
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  EXPECT_NE(GoogleString::npos,
            Logged().find("applies only where the resolved scope is agents"));
  // On an agents virtual host it still applies to the other paths.
  config_.serve_scope = kPsHtmlServeScopeAgents;
  const size_t mark = Logged().size();
  engine = NewEngine();
  EXPECT_EQ(GoogleString::npos, Logged().substr(mark).find("has no effect"));
  EXPECT_EQ(DaemonHtmlRuleFillStamp(kOwn, 60),
            StoredStamp("/docs/a", kHtmlOnly));
  EXPECT_EQ(DaemonHtmlAgentDefaultStamp(kOwn, 300),
            StoredStamp("/page", kHtmlOnly));
}

TEST(DaemonHtmlRuleLogValueTest, IndexDecimalIdZeroPadded) {
  EXPECT_EQ("0:00000000", DaemonHtmlRuleLogValue(0, 0));
  EXPECT_EQ("12:0000abcd", DaemonHtmlRuleLogValue(12, 0xabcd));
  EXPECT_EQ("63:ffffffff", DaemonHtmlRuleLogValue(63, 0xffffffffu));
}

}  // namespace
}  // namespace net_instaweb

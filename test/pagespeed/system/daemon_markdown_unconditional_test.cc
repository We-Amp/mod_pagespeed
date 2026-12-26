// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The unconditional Markdown request counters, on the real engine over the
// injected-verdict library: each bucket counted once for its reason, the
// parent_stale split by what the engine read, a conditional or HEAD request
// counted in none, and a reason with no row counted as unmapped.  Every
// verdict is injected; the answer the engine sends is not changed by any of
// this, and the existing serve tests cover it.

#include <map>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_breaker.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_markdown_reasons.h"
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
const char kUrl[] = "https://www.example.test/page";
const char kPlain[] = "# Page\n\nThe plain Markdown copy.\n";
const char kPlainTag[] = "W/\"psm-0123456789abcdef\"";

// The fake library's reason indexes (InjectedVerdictDaemonAbi).
constexpr int kCookieRequest = 3;
constexpr int kSidecarMissing = 8;
constexpr int kPurged = 9;
constexpr int kAbsent = 10;
constexpr int kBindingStale = 11;
constexpr int kParentStale = 12;
constexpr int kCredentialed = 22;

// The buckets, in DaemonMarkdownBucket order.
using Buckets = std::vector<int64>;
const Buckets kNone = {0, 0, 0, 0, 0, 0};
const Buckets kHit = {1, 0, 0, 0, 0, 0};
const Buckets kMissNoCopy = {0, 1, 0, 0, 0, 0};
const Buckets kMissNoPage = {0, 0, 1, 0, 0, 0};
const Buckets kMissStalePage = {0, 0, 0, 1, 0, 0};
const Buckets kExcluded = {0, 0, 0, 0, 1, 0};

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

class RecordingPort : public DaemonHtmlPort {
 public:
  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& result,
                               bool /*head*/) override {
    emitted.push_back(result);
    return true;
  }
  bool ServesAsOrigin() const override { return serves_as_origin; }
  void MarkNoCompress() override {}
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override { commit.Run(); }

  bool serves_as_origin = false;
  std::vector<DaemonHtmlServeResult> emitted;
};

class DaemonMarkdownUnconditionalTest : public testing::Test {
 protected:
  DaemonMarkdownUnconditionalTest()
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
    config_.policy_stamp = kStamp;
    HtmlServeInjection* in = abi_.mutable_injection();
    in->has_set_15 = true;
    in->has_set_16 = true;
    in->wants_markdown = 1;
    in->facts.flags = kPsHtmlFactsPresent | kPsHtmlFactsBindingLive |
                      kPsHtmlFactsStoreV2 | kPsHtmlFactsAnonymousRecorded;
    in->facts.entry_policy_stamp = kStamp;
    in->facts.stored_at = 1789999990;
    in->facts.lifetime_s = 300;
    memset(in->facts.binding_hash, 0x11, sizeof(in->facts.binding_hash));
    memset(in->facts.markdown_hash, 0x22, sizeof(in->facts.markdown_hash));
    in->etag = kPlainTag;
    in->inm_compare = true;
    Put(kPsSentinelOriginal, "<html><body>page</body></html>");
    Put(kPsSentinelAgentMarkdown, kPlain);
  }

  void Put(uint8_t id, const char* body) {
    FakeVolumeEntry e;
    e.body = body;
    e.alternate_id = id;
    e.inserted_at = 1789999990;
    e.max_age = 300;
    volume_.entries()[{FakeDaemonVolume::Key(kSite, kUrl), id}] = e;
  }

  // No stored page at all.
  void RemovePage() {
    volume_.entries().clear();
    abi_.mutable_injection()->facts.flags = 0;
  }

  std::unique_ptr<DaemonHtmlEngine> NewEngine() {
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = &abi_;
    deps.substrate.cache = &volume_;
    deps.substrate.cache_path = "/cache";
    // Without this a trip is written beside "/cache", where the user may
    // write on Windows, and every later test starts tripped.
    deps.trip_store_factory = [](const GoogleString&) {
      return NewDaemonHtmlTripMemoryStore();
    };
    deps.purge_source = &source_;
    deps.statistics = &stats_;
    deps.timer = &timer_;
    deps.handler = &handler_;
    deps.limiter = &limiter_;
    deps.budget = &budget_;
    deps.compress_demands = &demands_;
    return std::make_unique<DaemonHtmlEngine>(config_, deps);
  }

  static DaemonHtmlRequestFacts Request() {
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

  static PsHtmlServeVerdict Serve() {
    PsHtmlServeVerdict v = {};
    v.struct_size = sizeof(v);
    v.action = kPsHtmlServeActionServeMarkdown;
    v.wants_markdown = 1;
    v.age_s = 7;
    v.markdown_encoding = kPsMarkdownEncodingIdentity;
    return v;
  }
  static PsHtmlServeVerdict FallThrough(int index) {
    PsHtmlServeVerdict v = {};
    v.struct_size = sizeof(v);
    v.action = kPsHtmlServeActionFallThrough;
    v.reason = index;
    v.wants_markdown = 1;
    return v;
  }
  static constexpr uint64_t kStamp = 0x5A5A;

  // Runs one request against a fresh engine with `verdict` injected.
  DaemonHtmlServeResult Run(const PsHtmlServeVerdict& verdict,
                            const DaemonHtmlRequestFacts& facts = Request()) {
    // Every classification answers `verdict`, however many requests ran.
    abi_.mutable_injection()->verdicts.clear();
    abi_.mutable_injection()->verdict = verdict;
    std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
    RecordingPort port;
    port.serves_as_origin = config_.mode == DaemonHtmlMode::kServeCachedHtml;
    return engine->Serve(facts, &port);
  }

  // The fall-through counters that are not 0, without their prefix.
  std::map<GoogleString, int64> FellThrough(const char* prefix) {
    std::map<GoogleString, int64> out;
    for (const char* const* names :
         {RewriteStats::kDaemonMarkdownFallthroughReasons,
          RewriteStats::kDaemonHtmlFallthroughReasons}) {
      for (; *names != nullptr; ++names) {
        const Variable* v = stats_.FindVariable(StrCat(prefix, *names));
        if (v != nullptr && v->Get() != 0) out[*names] = v->Get();
      }
    }
    return out;
  }
  using Reasons = std::map<GoogleString, int64>;
  static constexpr char kMarkdownPrefix[] = "daemon_markdown_fallthrough_";
  static constexpr char kHtmlPrefix[] = "daemon_html_fallthrough_";

  Buckets Counted() {
    Buckets out;
    for (const char* name : kDaemonMarkdownUnconditionalCounters) {
      out.push_back(stats_.GetVariable(name)->Get());
    }
    return out;
  }

  int64 Counter(const char* name) { return stats_.GetVariable(name)->Get(); }

  std::unique_ptr<ThreadSystem> thread_system_;
  MockTimer timer_;
  SimpleStats stats_;
  MockMessageHandler handler_{new NullMutex};
  DaemonHealNotifyLimiter limiter_;
  DaemonHtmlByteBudget budget_;
  DaemonMarkdownCompressDemands demands_;
  Source source_;
  FakeDaemonVolume volume_;
  InjectedVerdictDaemonAbi abi_;
  DaemonHtmlEngine::Config config_;
};

TEST_F(DaemonMarkdownUnconditionalTest, AServedCopyIsAHit) {
  const DaemonHtmlServeResult r = Run(Serve());
  ASSERT_EQ(DaemonHtmlServeResult::kFinal, r.kind);
  EXPECT_EQ(200, r.status);
  EXPECT_EQ(kPlain, r.body);
  EXPECT_EQ(kHit, Counted());
  EXPECT_EQ(1, Counter("daemon_markdown_served"));
}

TEST_F(DaemonMarkdownUnconditionalTest, AbsentWithThePageStoredIsMissNoCopy) {
  const DaemonHtmlServeResult r = Run(FallThrough(kAbsent));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, r.kind);
  EXPECT_EQ(kMissNoCopy, Counted());
  EXPECT_EQ(1, Counter("daemon_markdown_fallthrough_absent"));
}

TEST_F(DaemonMarkdownUnconditionalTest, AbsentWithNoPageIsMissNoPage) {
  RemovePage();
  Run(FallThrough(kAbsent));
  EXPECT_EQ(kMissNoPage, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AStaleBindingIsMissNoCopy) {
  Run(FallThrough(kBindingStale));
  EXPECT_EQ(kMissNoCopy, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, APurgedPageIsMissNoPage) {
  Run(FallThrough(kPurged));
  EXPECT_EQ(kMissNoPage, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, ACredentialedEntryIsMissNoPage) {
  Run(FallThrough(kCredentialed));
  EXPECT_EQ(kMissNoPage, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AStalePageIsMissStalePage) {
  Run(FallThrough(kParentStale));
  EXPECT_EQ(kMissStalePage, Counted());
  EXPECT_EQ(1, Counter("daemon_markdown_fallthrough_parent_stale"));
}

// parent_stale for a page that must always be validated: no grace period
// or re-record makes it servable, so it is excluded.
TEST_F(DaemonMarkdownUnconditionalTest, AnAlwaysValidatedPageIsExcluded) {
  abi_.mutable_injection()->facts.flags |= kPsHtmlFactsNeedsValidation;
  Run(FallThrough(kParentStale));
  EXPECT_EQ(kExcluded, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AZeroLifetimePageIsExcluded) {
  abi_.mutable_injection()->facts.lifetime_s = 0;
  Run(FallThrough(kParentStale));
  EXPECT_EQ(kExcluded, Counted());
}

// parent_stale for a request whose Cache-Control (max-age=0 here) ruled a
// fresh page out: the client's choice, so excluded.
TEST_F(DaemonMarkdownUnconditionalTest, ARequestCacheControlIsExcluded) {
  DaemonHtmlRequestFacts f = Request();
  f.cache_control = "max-age=0";
  f.has_cache_control = true;
  Run(FallThrough(kParentStale), f);
  EXPECT_EQ(kExcluded, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, ARequestRuleIsExcluded) {
  Run(FallThrough(kCookieRequest));
  EXPECT_EQ(kExcluded, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AnEngineRefusalIsExcluded) {
  DaemonHtmlRequestFacts f = Request();
  f.url_agreed = false;
  Run(Serve(), f);
  EXPECT_EQ(kExcluded, Counted());
  EXPECT_EQ(1, Counter("daemon_markdown_fallthrough_url_disagree"));
}

TEST_F(DaemonMarkdownUnconditionalTest, AConditionalRequestCountsInNone) {
  DaemonHtmlRequestFacts inm = Request();
  inm.if_none_match = kPlainTag;
  inm.has_if_none_match = true;
  Run(Serve(), inm);
  EXPECT_EQ(1, Counter("daemon_markdown_not_modified"));
  DaemonHtmlRequestFacts ims = Request();
  ims.if_modified_since = "Thu, 01 Jan 2026 00:00:00 GMT";
  ims.has_if_modified_since = true;
  Run(FallThrough(kAbsent), ims);
  EXPECT_EQ(1, Counter("daemon_markdown_fallthrough_absent"));
  EXPECT_EQ(kNone, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AHeadRequestCountsInNone) {
  DaemonHtmlRequestFacts f = Request();
  f.method = "HEAD";
  Run(Serve(), f);
  EXPECT_EQ(1, Counter("daemon_markdown_served"));
  Run(FallThrough(kAbsent), f);
  EXPECT_EQ(kNone, Counted());
}

// A request that does not prefer Markdown is not in the population.
TEST_F(DaemonMarkdownUnconditionalTest, AnHtmlRequestCountsInNone) {
  abi_.mutable_injection()->wants_markdown = 0;
  DaemonHtmlRequestFacts f = Request();
  f.accept_lines = {"text/html"};
  Run(FallThrough(kAbsent), f);
  EXPECT_EQ(kNone, Counted());
}

// A port that could not queue the serve's reads: excluded, counted once.
TEST_F(DaemonMarkdownUnconditionalTest, AFullServeQueueIsExcluded) {
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RecordingPort port;
  DaemonHtmlPendingServe pending = engine->PrepareServe(Request(), &port);
  ASSERT_TRUE(pending.needs_read());
  engine->NoteServeQueueFull(std::move(pending));
  EXPECT_EQ(kExcluded, Counted());
  EXPECT_EQ(1, Counter("daemon_html_fallthrough_serve_queue_full"));
}

// A reason name with no row is counted, never dropped, and logged once.
TEST_F(DaemonMarkdownUnconditionalTest, AReasonWithNoRowIsUnmapped) {
  std::vector<const char*>& names = abi_.mutable_injection()->reason_names;
  const int index = static_cast<int>(names.size());
  names.push_back("a_reason_without_a_row");
  abi_.mutable_injection()->verdicts = {FallThrough(index), FallThrough(index)};
  std::unique_ptr<DaemonHtmlEngine> engine = NewEngine();
  RecordingPort port;
  const int warnings = handler_.MessagesOfType(kWarning);
  engine->Serve(Request(), &port);
  engine->Serve(Request(), &port);
  EXPECT_EQ(Buckets({0, 0, 0, 0, 0, 2}), Counted());
  EXPECT_EQ(warnings + 1, handler_.MessagesOfType(kWarning));
}

// A read that failed because another process held the entry: the request is
// answered, and its result says, what they do for a missing entry.  Only the
// counter differs; the bucket does not.
TEST_F(DaemonMarkdownUnconditionalTest, AHeldCopyIsCountedAsBusy) {
  volume_.held_ids().insert(kPsSentinelAgentMarkdown);
  const DaemonHtmlServeResult held = Run(FallThrough(kAbsent));
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, held.kind);
  EXPECT_EQ("absent", held.reason);
  EXPECT_EQ(Reasons({{"busy", 1}}), FellThrough(kMarkdownPrefix));
  EXPECT_EQ(kMissNoCopy, Counted());

  // Released: served again, and nothing more is counted.
  volume_.held_ids().clear();
  EXPECT_EQ(200, Run(Serve()).status);
  EXPECT_EQ(Reasons({{"busy", 1}}), FellThrough(kMarkdownPrefix));

  // The copy is not there: absent, as before.
  volume_.entries().erase(
      {FakeDaemonVolume::Key(kSite, kUrl), kPsSentinelAgentMarkdown});
  EXPECT_EQ("absent", Run(FallThrough(kAbsent)).reason);
  EXPECT_EQ(Reasons({{"absent", 1}, {"busy", 1}}),
            FellThrough(kMarkdownPrefix));
}

// Whether the copy was withheld cannot be read: it is not used for this
// request, whatever the library answers, and is again once it can be.
TEST_F(DaemonMarkdownUnconditionalTest, AnUnreadableMarkerKeepsTheCopyBack) {
  volume_.held_ids().insert(kPsSentinelMarkdownWithheld);
  const DaemonHtmlServeResult held = Run(Serve());
  EXPECT_EQ(DaemonHtmlServeResult::kFallThrough, held.kind);
  EXPECT_EQ("absent", held.reason);
  EXPECT_EQ(Reasons({{"busy", 1}}), FellThrough(kMarkdownPrefix));

  volume_.held_ids().clear();
  EXPECT_EQ(200, Run(Serve()).status);
}

TEST_F(DaemonMarkdownUnconditionalTest, AHeldPageIsCountedAsBusy) {
  volume_.held_ids().insert(kPsSentinelOriginal);
  abi_.mutable_injection()->facts.flags = 0;
  EXPECT_EQ("absent", Run(FallThrough(kAbsent)).reason);
  EXPECT_EQ(Reasons({{"busy", 1}}), FellThrough(kMarkdownPrefix));
  EXPECT_EQ(kMissNoPage, Counted());
}

TEST_F(DaemonMarkdownUnconditionalTest, AHeldHeaderBlockIsCountedAsBusy) {
  abi_.mutable_injection()->sidecar_read_rc = kPsErrBusy;
  EXPECT_EQ("sidecar_missing", Run(FallThrough(kSidecarMissing)).reason);
  EXPECT_EQ(Reasons({{"busy", 1}}), FellThrough(kMarkdownPrefix));
  EXPECT_EQ(kMissNoPage, Counted());
}

// With no page stored, a held copy changes nothing: the page is missing.
TEST_F(DaemonMarkdownUnconditionalTest, AHeldCopyOfNoPageIsAbsent) {
  RemovePage();
  volume_.held_ids().insert(kPsSentinelAgentMarkdown);
  Run(FallThrough(kAbsent));
  EXPECT_EQ(Reasons({{"absent", 1}}), FellThrough(kMarkdownPrefix));
}

// A held entry is not the cause of any other reason.
TEST_F(DaemonMarkdownUnconditionalTest, AnotherReasonKeepsItsCounter) {
  volume_.held_ids().insert(kPsSentinelAgentMarkdown);
  abi_.mutable_injection()->sidecar_read_rc = kPsErrBusy;
  Run(FallThrough(kPurged));
  Run(FallThrough(kParentStale));
  Run(FallThrough(kCookieRequest));
  EXPECT_EQ(
      Reasons({{"purged", 1}, {"parent_stale", 1}, {"cookie_request", 1}}),
      FellThrough(kMarkdownPrefix));
}

// serve-cached-html, a request for the page itself.
TEST_F(DaemonMarkdownUnconditionalTest, AHeldPageIsCountedAsBusyForHtml) {
  config_.mode = DaemonHtmlMode::kServeCachedHtml;
  config_.serve_scope = kPsHtmlServeScopeAll;
  abi_.mutable_injection()->wants_markdown = 0;
  DaemonHtmlRequestFacts f = Request();
  f.accept_lines = {"text/html"};

  Run(FallThrough(kAbsent), f);
  EXPECT_EQ(Reasons({{"absent", 1}}), FellThrough(kHtmlPrefix));
  volume_.held_ids().insert(kPsSentinelOriginal);
  EXPECT_EQ("absent", Run(FallThrough(kAbsent), f).reason);
  EXPECT_EQ(Reasons({{"absent", 1}, {"busy", 1}}), FellThrough(kHtmlPrefix));
  volume_.held_ids().clear();
  abi_.mutable_injection()->sidecar_read_rc = kPsErrBusy;
  EXPECT_EQ("sidecar_missing", Run(FallThrough(kSidecarMissing), f).reason);
  EXPECT_EQ(Reasons({{"absent", 1}, {"busy", 2}}), FellThrough(kHtmlPrefix));
  EXPECT_EQ(Reasons(), FellThrough(kMarkdownPrefix));
  EXPECT_EQ(kNone, Counted());
}

// Each request is counted in exactly one bucket.
TEST_F(DaemonMarkdownUnconditionalTest, EveryRequestCountsOnce) {
  Run(Serve());
  Run(FallThrough(kAbsent));
  Run(FallThrough(kParentStale));
  Run(FallThrough(kCookieRequest));
  int64 sum = 0;
  for (int64 n : Counted()) sum += n;
  EXPECT_EQ(4, sum);
  EXPECT_EQ(Buckets({1, 1, 0, 1, 1, 0}), Counted());
}

}  // namespace
}  // namespace net_instaweb

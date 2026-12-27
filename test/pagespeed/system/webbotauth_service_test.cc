// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// WebBotAuthService through a plain header view: the conformance vectors,
// the one counter writer, the label and the agent-class mapping.

#include "pagespeed/system/webbotauth_service.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <utility>
#include <vector>

#include "json/json.h"
#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"
#include "test/pagespeed/system/webbotauth_conformance.h"
#include "test/pagespeed/system/webbotauth_test_signer.h"

namespace net_instaweb {
namespace {

using webbotauth::Verdict;
using webbotauth::WbaOutcome;
using webbotauth::WbaRequest;

// Header lines held as (name, value) pairs, in order. Counts the calls, so a
// test can see that an unsigned request asks for nothing but the probes.
class LinesHeaderView : public webbotauth::HeaderView {
 public:
  explicit LinesHeaderView(
      const std::vector<std::pair<GoogleString, GoogleString>>* lines)
      : lines_(lines) {}

  bool HasNonEmpty(StringPiece name) const override {
    ++probes_;
    for (const auto& [n, v] : *lines_) {
      if (StringCaseEqual(n, name) && !v.empty()) return true;
    }
    return false;
  }

  void Collect(StringPiece name, std::vector<StringPiece>* out) const override {
    ++collects_;
    for (const auto& [n, v] : *lines_) {
      if (StringCaseEqual(n, name)) out->push_back(v);
    }
  }

  int probes() const { return probes_; }
  int collects() const { return collects_; }

 private:
  const std::vector<std::pair<GoogleString, GoogleString>>* lines_;
  mutable int probes_ = 0;
  mutable int collects_ = 0;
};

WbaOutcome Classify(const WebBotAuthService& service,
                    const WbaConformanceVector& v) {
  LinesHeaderView headers(&v.headers);
  WbaRequest request;
  request.method = v.method;
  request.authority = v.authority;
  request.wire_path = v.wire_path;
  request.headers = &headers;
  return service.Classify(request);
}

class WebBotAuthServiceTest : public testing::Test {
 protected:
  void SetUp() override {
    GoogleString error;
    ASSERT_TRUE(LoadWbaConformanceSuite(&suite_, &error)) << error;
  }

  const WbaConformanceVector& Vector(StringPiece name) const {
    for (const WbaConformanceVector& v : suite_.vectors) {
      if (v.name == name) return v;
    }
    ADD_FAILURE() << "no vector " << name;
    return suite_.vectors.front();
  }

  WbaConformanceSuite suite_;
};

TEST_F(WebBotAuthServiceTest, ConformanceVectors) {
  WbaConformanceHarness harness(suite_);
  EXPECT_GE(suite_.vectors.size(), 10u);
  for (const WbaConformanceVector& v : suite_.vectors) {
    ExpectWbaConformance(v, Classify(harness.service(), v));
  }
}

// The common path: no signature material, so the two probes and nothing
// else -- no header collected, no file read.
TEST_F(WebBotAuthServiceTest, UnsignedRequestOnlyProbes) {
  WbaConformanceHarness harness(suite_);
  const WbaConformanceVector& v = Vector("unsigned-bot-user-agent");
  LinesHeaderView headers(&v.headers);
  WbaRequest request;
  request.method = v.method;
  request.authority = v.authority;
  request.wire_path = v.wire_path;
  request.headers = &headers;
  const WbaOutcome outcome = harness.service().Classify(request);
  EXPECT_EQ(Verdict::kHuman, outcome.verdict);
  EXPECT_EQ(2, headers.probes());
  EXPECT_EQ(0, headers.collects());
  EXPECT_EQ(0u, outcome.verify_us);
}

TEST_F(WebBotAuthServiceTest, NoHeaderViewIsHuman) {
  WbaConformanceHarness harness(suite_);
  EXPECT_EQ(Verdict::kHuman, harness.service().Classify(WbaRequest()).verdict);
}

TEST_F(WebBotAuthServiceTest, VerifiedOutcomeCarriesTheCounterKey) {
  WbaConformanceHarness harness(suite_);
  const WbaOutcome outcome = Classify(harness.service(), Vector("valid"));
  EXPECT_EQ(Verdict::kVerifiedBot, outcome.verdict);
  EXPECT_EQ("testbot", outcome.bot_name);
  EXPECT_FALSE(outcome.counter_key.empty());
}

TEST(WebBotAuthServiceLabelTest, Labels) {
  WbaOutcome outcome;
  EXPECT_EQ("human", WebBotAuthService::Label(outcome));
  outcome.verdict = Verdict::kSignedAgent;
  EXPECT_EQ("signed-agent", WebBotAuthService::Label(outcome));
  outcome.verdict = Verdict::kUnknown;
  EXPECT_EQ("unknown", WebBotAuthService::Label(outcome));
  outcome.verdict = Verdict::kVerifiedBot;
  outcome.bot_name = "Lane Bot";
  EXPECT_EQ("Lane Bot, ed25519-verified", WebBotAuthService::Label(outcome));
}

TEST(WebBotAuthServiceAgentSignatureTest, Mapping) {
  const Verdict human = Verdict::kHuman;
  const Verdict signed_agent = Verdict::kSignedAgent;
  const Verdict verified = Verdict::kVerifiedBot;
  const Verdict unknown = Verdict::kUnknown;
  EXPECT_EQ(DaemonHtmlAgentSignature::kNone,
            WebBotAuthService::AgentSignature(false, &verified));
  EXPECT_EQ(DaemonHtmlAgentSignature::kNone,
            WebBotAuthService::AgentSignature(false, nullptr));
  EXPECT_EQ(DaemonHtmlAgentSignature::kNotReady,
            WebBotAuthService::AgentSignature(true, nullptr));
  EXPECT_EQ(DaemonHtmlAgentSignature::kNone,
            WebBotAuthService::AgentSignature(true, &human));
  EXPECT_EQ(DaemonHtmlAgentSignature::kVerified,
            WebBotAuthService::AgentSignature(true, &signed_agent));
  EXPECT_EQ(DaemonHtmlAgentSignature::kVerified,
            WebBotAuthService::AgentSignature(true, &verified));
  EXPECT_EQ(DaemonHtmlAgentSignature::kFailed,
            WebBotAuthService::AgentSignature(true, &unknown));
}

TEST(WebBotAuthServiceAgentSignatureTest, UnknownSignerOutcomes) {
  const Verdict unverified = Verdict::kUnknownSigner;
  const Verdict not_ready = Verdict::kKeyNotReady;
  EXPECT_EQ(DaemonHtmlAgentSignature::kUnverified,
            WebBotAuthService::AgentSignature(true, &unverified));
  EXPECT_EQ(DaemonHtmlAgentSignature::kNotReady,
            WebBotAuthService::AgentSignature(true, &not_ready));
  EXPECT_EQ(DaemonHtmlAgentSignature::kNone,
            WebBotAuthService::AgentSignature(false, &unverified));
  WbaOutcome outcome;
  outcome.verdict = Verdict::kUnknownSigner;
  outcome.bot_name = "Never Shown";
  EXPECT_EQ("unverified", WebBotAuthService::Label(outcome));
  outcome.verdict = Verdict::kKeyNotReady;
  EXPECT_EQ("key-not-ready", WebBotAuthService::Label(outcome));
}

// The one test for a proven identity.
TEST(WebBotAuthServiceSignatureVerifiedTest, OnlyAVerifiedSignature) {
  EXPECT_TRUE(WebBotAuthService::SignatureVerified(Verdict::kSignedAgent));
  EXPECT_TRUE(WebBotAuthService::SignatureVerified(Verdict::kVerifiedBot));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(Verdict::kHuman));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(Verdict::kUnknown));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(Verdict::kUnknownSigner));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(Verdict::kKeyNotReady));
}

TEST(WebBotAuthServiceKeySourcesTest, ConfiguredKeySources) {
  EXPECT_TRUE(WebBotAuthService::ConfiguredKeySources("", "", "", "").empty());
  EXPECT_EQ(std::vector<GoogleString>({"file"}),
            WebBotAuthService::ConfiguredKeySources("/k.json", "", "", ""));
  // A fetched directory counts only with an allowlist.
  EXPECT_EQ(std::vector<GoogleString>({"file"}),
            WebBotAuthService::ConfiguredKeySources("/k.json", "https://h/", "",
                                                    "h"));
  EXPECT_EQ(std::vector<GoogleString>({"file", "h"}),
            WebBotAuthService::ConfiguredKeySources("/k.json", "https://h/",
                                                    "https://h", "h"));
  // Without a host override a directory is named by its URL's host.
  EXPECT_EQ(std::vector<GoogleString>({"file", "keys.test"}),
            WebBotAuthService::ConfiguredKeySources(
                "/k.json", "https://Keys.test/jwks", "https://keys.test", ""));
}

TEST(WebBotAuthServiceKeySourcesTest, AListOfDirectories) {
  EXPECT_EQ(std::vector<GoogleString>({"a.test", "b.test"}),
            WebBotAuthService::ConfiguredKeySources(
                "", "https://a.test/d, https://b.test:8443/d",
                "https://a.test,https://b.test:8443", ""));
  EXPECT_EQ(std::vector<GoogleString>({"a.test", "b.test"}),
            WebBotAuthService::FetchedKeySources(
                "https://a.test/d,https://b.test/d",
                "https://a.test,https://b.test", ""));
  // A list that does not parse adds no source: a host override with two
  // directories, two directories on one host.
  EXPECT_EQ(std::vector<GoogleString>({"file"}),
            WebBotAuthService::ConfiguredKeySources(
                "/k.json", "https://a.test/d,https://b.test/d",
                "https://a.test", "a.test"));
  EXPECT_TRUE(WebBotAuthService::FetchedKeySources(
                  "https://a.test/d,https://a.test/e", "https://a.test", "")
                  .empty());
}

// Keys from several fetched directories, read cache-only from the metadata
// cache the warmers fill: each directory under its own source name, merged
// for lookup.
class WebBotAuthServiceFetchedTest : public testing::Test {
 protected:
  static constexpr int64_t kNow = 1765000000;
  static constexpr char kAuthority[] = "site.test";

  WebBotAuthServiceFetchedTest()
      : timer_(thread_system_.NewMutex(), kNow * Timer::kSecondMs),
        file_system_(&thread_system_, &timer_),
        cache_(1 << 16),
        signer_a_(0x11),
        signer_b_(0x22) {}

  // Directory a.test publishes signer A under kid "ka"; b.test publishes
  // signer B without a kid.
  void Warm() {
    webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "a.test",
                                      signer_a_.Jwks("ka"), kNow, 3600);
    webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "b.test",
                                      signer_b_.Jwks(""), kNow, 3600);
  }

  std::unique_ptr<WebBotAuthService> NewService(StringPiece verified_bots,
                                                CacheInterface* cache) {
    WebBotAuthServiceConfig config;
    config.verified_bots = GoogleString(verified_bots);
    config.key_directory_url = "https://a.test/d,https://b.test/d";
    config.key_directory_allowlist = "https://a.test,https://b.test";
    return std::make_unique<WebBotAuthService>(config, &file_system_, &timer_,
                                               &handler_, cache, nullptr);
  }

  WbaOutcome Classify(const WebBotAuthService& service,
                      const WbaTestSigner& signer, StringPiece keyid) {
    GoogleString signature_input;
    GoogleString signature;
    signer.Sign(kAuthority, keyid, timer_.NowMs() / Timer::kSecondMs - 5,
                &signature_input, &signature);
    lines_ = {{"Host", kAuthority},
              {"Signature-Input", signature_input},
              {"Signature", signature}};
    LinesHeaderView headers(&lines_);
    WbaRequest request;
    request.method = "GET";
    request.authority = kAuthority;
    request.wire_path = "/";
    request.headers = &headers;
    return service.Classify(request);
  }

  NullThreadSystem thread_system_;
  MockTimer timer_;
  MemFileSystem file_system_;
  NullMessageHandler handler_;
  LRUCache cache_;
  WbaTestSigner signer_a_;
  WbaTestSigner signer_b_;
  std::vector<std::pair<GoogleString, GoogleString>> lines_;
};

TEST_F(WebBotAuthServiceFetchedTest, VerifiesKeysFromEveryDirectory) {
  Warm();
  std::unique_ptr<WebBotAuthService> service = NewService(
      StrCat("ka@a.test=BotA,", signer_b_.Thumbprint(), "=BotB"), &cache_);
  WbaOutcome a = Classify(*service, signer_a_, "ka");
  EXPECT_EQ(Verdict::kVerifiedBot, a.verdict) << a.reason;
  EXPECT_EQ("BotA", a.bot_name);
  // A kid-less key, named by its thumbprint.
  WbaOutcome b = Classify(*service, signer_b_, signer_b_.Thumbprint());
  EXPECT_EQ(Verdict::kVerifiedBot, b.verdict) << b.reason;
  EXPECT_EQ("BotB", b.bot_name);
  // Signer A's key under its thumbprint verifies too, but no entry names it.
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(*service, signer_a_, signer_a_.Thumbprint()).verdict);
  // A keyid no directory has.
  WbaOutcome missing = Classify(*service, signer_b_, "kb");
  EXPECT_EQ(Verdict::kUnknown, missing.verdict);
  EXPECT_EQ("key-not-found", missing.reason);
}

TEST_F(WebBotAuthServiceFetchedTest, VerifiedBotsPerSource) {
  Warm();
  // With two directories a kid-only entry names no key; an entry that names
  // the other directory does not apply; one that names the key's own does.
  std::unique_ptr<WebBotAuthService> kid_only = NewService("ka=BotA", &cache_);
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(*kid_only, signer_a_, "ka").verdict);
  std::unique_ptr<WebBotAuthService> other =
      NewService("ka@b.test=BotA", &cache_);
  EXPECT_EQ(Verdict::kSignedAgent, Classify(*other, signer_a_, "ka").verdict);
  std::unique_ptr<WebBotAuthService> own =
      NewService("ka@A.TEST=BotA", &cache_);
  WbaOutcome outcome = Classify(*own, signer_a_, "ka");
  EXPECT_EQ(Verdict::kVerifiedBot, outcome.verdict);
  EXPECT_EQ("BotA", outcome.bot_name);
  // The thumbprint form also works qualified with the source.
  std::unique_ptr<WebBotAuthService> thumb =
      NewService(StrCat(signer_b_.Thumbprint(), "@b.test=BotB"), &cache_);
  EXPECT_EQ(Verdict::kVerifiedBot,
            Classify(*thumb, signer_b_, signer_b_.Thumbprint()).verdict);
}

// A listed directory that is off the allowlist is never fetched here, so it
// names no key source, and keys another server warmed under its name in a
// shared cache are not read.
TEST_F(WebBotAuthServiceFetchedTest, OffAllowlistDirectoryIsNotASource) {
  EXPECT_EQ(std::vector<GoogleString>({"a.test"}),
            WebBotAuthService::FetchedKeySources(
                "https://a.test/d,https://b.test/d", "https://a.test", ""));
  EXPECT_EQ(std::vector<GoogleString>({"b.test"}),
            WebBotAuthService::FetchedKeySources(
                "https://a.test:8443/d,https://b.test/d",
                "https://a.test,https://b.test:443", ""));
  EXPECT_TRUE(WebBotAuthService::FetchedKeySources("http://a.test/d",
                                                   "http://a.test", "")
                  .empty());

  Warm();
  WebBotAuthServiceConfig config;
  config.verified_bots = StrCat(signer_b_.Thumbprint(), "=BotB");
  config.key_directory_url = "https://a.test/d,https://b.test/d";
  config.key_directory_allowlist = "https://a.test";
  WebBotAuthService service(config, &file_system_, &timer_, &handler_, &cache_,
                            nullptr);
  WbaOutcome b = Classify(service, signer_b_, signer_b_.Thumbprint());
  EXPECT_EQ(Verdict::kUnknown, b.verdict);
  EXPECT_EQ("key-not-found", b.reason);
  EXPECT_EQ(Verdict::kSignedAgent, Classify(service, signer_a_, "ka").verdict);
}

// Two directories publish one keyid with different keys: the key of the
// first listed is used, whichever order they were warmed in.
TEST_F(WebBotAuthServiceFetchedTest, FirstListedDirectoryWinsAKeyid) {
  webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "b.test",
                                    signer_b_.Jwks("shared"), kNow, 3600);
  webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "a.test",
                                    signer_a_.Jwks("shared"), kNow, 3600);
  std::unique_ptr<WebBotAuthService> service =
      NewService("shared@a.test=BotA,shared@b.test=BotB", &cache_);
  WbaOutcome a = Classify(*service, signer_a_, "shared");
  EXPECT_EQ(Verdict::kVerifiedBot, a.verdict) << a.reason;
  EXPECT_EQ("BotA", a.bot_name);
  // Signer B's signature is checked against directory A's key.
  EXPECT_EQ(Verdict::kUnknown, Classify(*service, signer_b_, "shared").verdict);
  // By its thumbprint, signer B's key is found in its own directory.
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(*service, signer_b_, signer_b_.Thumbprint()).verdict);
}

// Counts the reads of the cache it passes everything to.
class ReadCountingCache : public CacheInterface {
 public:
  explicit ReadCountingCache(CacheInterface* cache) : cache_(cache) {}
  void Get(const GoogleString& key, Callback* callback) override {
    ++gets_;
    cache_->Get(key, callback);
  }
  void Put(const GoogleString& key, const SharedString& value) override {
    cache_->Put(key, value);
  }
  void Delete(const GoogleString& key) override { cache_->Delete(key); }
  GoogleString Name() const override { return "ReadCountingCache"; }
  bool IsBlocking() const override { return cache_->IsBlocking(); }
  bool IsHealthy() const override { return true; }
  void ShutDown() override {}
  int gets() const { return gets_; }
  void ResetGets() { gets_ = 0; }

 private:
  CacheInterface* cache_;
  int gets_ = 0;
};

// A signed request reads no cache entry to find its key, whether a
// directory has its keyid or not: the service reads each directory's
// manifest once when it starts and again every KeyDirectoryIndex::kRereadSec.
TEST_F(WebBotAuthServiceFetchedTest, ClassifyReadsNoCacheEntry) {
  Warm();
  ReadCountingCache counting(&cache_);
  std::unique_ptr<WebBotAuthService> service =
      NewService("ka@a.test=BotA", &counting);
  EXPECT_EQ(2, counting.gets());  // the two manifests
  counting.ResetGets();
  for (int i = 0; i < 20; ++i) {
    WbaOutcome unknown =
        Classify(*service, signer_b_, StrCat("kid-", IntegerToString(i)));
    EXPECT_EQ(Verdict::kUnknown, unknown.verdict);
    EXPECT_EQ("key-not-found", unknown.reason);
  }
  EXPECT_EQ(Verdict::kVerifiedBot, Classify(*service, signer_a_, "ka").verdict);
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(*service, signer_b_, signer_b_.Thumbprint()).verdict);
  EXPECT_EQ(0, counting.gets());
  timer_.AdvanceMs(webbotauth::KeyDirectoryIndex::kRereadSec *
                   Timer::kSecondMs);
  for (int i = 0; i < 5; ++i) Classify(*service, signer_b_, "nope");
  EXPECT_EQ(2, counting.gets());
}

// A directory warmed after the service started is found once the service
// reads the manifests again.
TEST_F(WebBotAuthServiceFetchedTest, FindsKeysWarmedAfterStart) {
  std::unique_ptr<WebBotAuthService> service =
      NewService("ka@a.test=BotA", &cache_);
  EXPECT_EQ(Verdict::kUnknown, Classify(*service, signer_a_, "ka").verdict);
  Warm();
  timer_.AdvanceMs(webbotauth::KeyDirectoryIndex::kRereadSec *
                   Timer::kSecondMs);
  EXPECT_EQ(Verdict::kVerifiedBot, Classify(*service, signer_a_, "ka").verdict);
}

TEST_F(WebBotAuthServiceFetchedTest, NothingWarmedOrNoCacheIsUnknown) {
  std::unique_ptr<WebBotAuthService> cold = NewService("ka@a.test=A", &cache_);
  EXPECT_EQ(Verdict::kUnknown, Classify(*cold, signer_a_, "ka").verdict);
  Warm();
  std::unique_ptr<WebBotAuthService> no_cache =
      NewService("ka@a.test=A", nullptr);
  EXPECT_EQ(Verdict::kUnknown, Classify(*no_cache, signer_a_, "ka").verdict);
  // Keys expire on their own lifetime: the warmers' refresh keeps them.
  timer_.SetTimeMs((kNow + 3601) * Timer::kSecondMs);
  std::unique_ptr<WebBotAuthService> later = NewService("ka@a.test=A", &cache_);
  WbaOutcome expired = Classify(*later, signer_a_, "ka");
  EXPECT_EQ(Verdict::kUnknown, expired.verdict);
  EXPECT_EQ("key-not-found", expired.reason);
}

// The admin console's breakdown of the counter by signer.
class WebBotAuthServiceSignerBreakdownTest
    : public WebBotAuthServiceFetchedTest {
 protected:
  void SetUp() override {
    counter_path_ = StrCat(GTestTempDir(), "/wba_signer_breakdown_counter");
    std::remove(counter_path_.c_str());
    store_ = webbotauth::OpenOrCreateWebBotAuthCounter(counter_path_);
    ASSERT_NE(nullptr, store_);
    // A fixed start day, so the answers can be compared whole.
    store_->counting_since_unix_day = kSinceDay;
    WebBotAuthService::SetCounterStore(store_);
  }

  static constexpr uint64_t kSinceDay = 20000;  // 2024-10-04

  void TearDown() override {
    WebBotAuthService::SetCounterStore(nullptr);
    webbotauth::CloseWebBotAuthCounter(store_);
  }

  // Signer A verifies as the registered BotA (key "ka" from a.test) twice;
  // signer B, whose key b.test publishes without a kid, verifies once under
  // its thumbprint and has no registered name; one unknown signer claims
  // stranger.example.
  void CountTraffic(const WebBotAuthService& service) {
    for (int i = 0; i < 2; ++i) {
      WbaOutcome a = Classify(service, signer_a_, "ka");
      ASSERT_EQ(Verdict::kVerifiedBot, a.verdict) << a.reason;
      service.Record(a);
    }
    WbaOutcome b = Classify(service, signer_b_, signer_b_.Thumbprint());
    ASSERT_EQ(Verdict::kSignedAgent, b.verdict) << b.reason;
    service.Record(b);
    WbaOutcome stranger;
    stranger.verdict = Verdict::kUnknown;
    stranger.unknown_signer = true;
    stranger.claimed_host = "stranger.example";
    stranger.claimed_host_ok = true;
    service.Record(stranger);
  }

  GoogleString counter_path_;
  webbotauth::WebBotAuthCounterStats* store_ = nullptr;
};

TEST_F(WebBotAuthServiceSignerBreakdownTest, ExactNamesEverySigner) {
  Warm();
  std::unique_ptr<WebBotAuthService> service =
      NewService("ka@a.test=BotA", &cache_);
  CountTraffic(*service);
  const GoogleString json =
      WebBotAuthService::SignerBreakdownJson(true, service.get());
  EXPECT_EQ(
      StrCat("{\"counting\":true,\"exact\":true,\"scope\":\"server\",\"since\":"
             "\"2024-10-04\",\"verified_total\":3,"
             "\"signers\":["
             "{\"signer\":\"BotA\",\"name\":\"BotA\",\"directory\":"
             "\"a.test\",\"key\":\"ka\",\"count\":2},"
             "{\"signer\":\"b.test\",\"directory\":\"b.test\",\"key\":\"",
             signer_b_.Thumbprint(),
             "\",\"count\":1}],"
             "\"other_verified\":0,\"unknown_signer_total\":1,"
             "\"unknown_signers\":[{\"claimed_host\":\"stranger.example\","
             "\"count\":1}],\"unknown_signer_other_hosts\":0,"
             "\"unknown_signer_no_claimed_host\":0}"),
      json);
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, CoarseGivesNamesAndTiersOnly) {
  Warm();
  std::unique_ptr<WebBotAuthService> service =
      NewService("ka@a.test=BotA", &cache_);
  CountTraffic(*service);
  const GoogleString json =
      WebBotAuthService::SignerBreakdownJson(false, service.get());
  EXPECT_EQ(
      "{\"counting\":true,\"exact\":false,\"scope\":\"server\","
      "\"verified_total\":\"1-99\","
      "\"signers\":["
      "{\"signer\":\"BotA\",\"name\":\"BotA\",\"directory\":\"a.test\","
      "\"count\":\"1-99\"},"
      "{\"signer\":\"b.test\",\"directory\":\"b.test\",\"count\":\"1-99\"}],"
      "\"other_verified\":\"0\",\"unknown_signer_total\":\"1-99\"}",
      json);
  // No keyid, and no host a requester chose.
  EXPECT_EQ(GoogleString::npos, json.find(signer_b_.Thumbprint()));
  EXPECT_EQ(GoogleString::npos, json.find("stranger"));
}

// Counts `n` verified requests under `counter_key`, as Record() does for a
// signer the classifier gave that key.
void CountVerified(const WebBotAuthService& service, StringPiece counter_key,
                   int n) {
  WbaOutcome outcome;
  outcome.verdict = Verdict::kSignedAgent;
  counter_key.CopyToString(&outcome.counter_key);
  for (int i = 0; i < n; ++i) service.Record(outcome);
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, CoarseIsOneRowPerDirectory) {
  // b.test publishes two keys: signer B's without a kid and signer C's as
  // "kc". Each is counted on its own slot.
  WbaTestSigner signer_c(0x33);
  webbotauth::WarmKeyDirectoryCache(
      &cache_, "wba", "b.test",
      StrCat("{\"keys\":[", signer_b_.Jwk(""), ",", signer_c.Jwk("kc"), "]}"),
      kNow, 3600);
  std::unique_ptr<WebBotAuthService> service = NewService("", &cache_);
  CountVerified(*service, signer_b_.Thumbprint(), 60);
  CountVerified(*service, "kc", 60);
  // One row, and the tier of the sum, not of either key.
  EXPECT_EQ(
      "{\"counting\":true,\"exact\":false,\"scope\":\"server\","
      "\"verified_total\":\"100-999\","
      "\"signers\":[{\"signer\":\"b.test\",\"directory\":\"b.test\","
      "\"count\":\"100-999\"}],\"other_verified\":\"0\","
      "\"unknown_signer_total\":\"0\"}",
      WebBotAuthService::SignerBreakdownJson(false, service.get()));
  // The exact breakdown keeps one row per key.
  const GoogleString exact =
      WebBotAuthService::SignerBreakdownJson(true, service.get());
  EXPECT_NE(GoogleString::npos, exact.find("\"key\":\"kc\",\"count\":60}"))
      << exact;
  EXPECT_NE(GoogleString::npos,
            exact.find(StrCat("\"key\":\"", signer_b_.Thumbprint(),
                              "\",\"count\":60}")))
      << exact;
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, CoarseIsOneRowPerName) {
  // Two keys registered under one name, from two directories.
  Warm();
  std::unique_ptr<WebBotAuthService> service = NewService(
      StrCat("ka@a.test=BotA,", signer_b_.Thumbprint(), "@b.test=BotA"),
      &cache_);
  CountVerified(*service, "ka@a.test", 60);
  CountVerified(*service, StrCat(signer_b_.Thumbprint(), "@b.test"), 60);
  // One row; a name whose keys come from two directories names neither.
  EXPECT_EQ(
      "{\"counting\":true,\"exact\":false,\"scope\":\"server\","
      "\"verified_total\":\"100-999\","
      "\"signers\":[{\"signer\":\"BotA\",\"name\":\"BotA\","
      "\"count\":\"100-999\"}],\"other_verified\":\"0\","
      "\"unknown_signer_total\":\"0\"}",
      WebBotAuthService::SignerBreakdownJson(false, service.get()));
  const GoogleString exact =
      WebBotAuthService::SignerBreakdownJson(true, service.get());
  EXPECT_NE(GoogleString::npos,
            exact.find("\"directory\":\"a.test\",\"key\":\"ka\",\"count\":60}"))
      << exact;
  EXPECT_NE(GoogleString::npos, exact.find("\"directory\":\"b.test\""))
      << exact;
}

// Rows are merged on the label as the page shows it: two names that differ
// only past the shown length, or only by a control character (which is
// dropped), are one row with one tier.
TEST_F(WebBotAuthServiceSignerBreakdownTest, CoarseRowsMergeOnTheShownLabel) {
  Warm();
  const GoogleString prefix(64, 'x');
  std::unique_ptr<WebBotAuthService> service = NewService(
      StrCat("ka@a.test=", prefix, "A,", signer_b_.Thumbprint(), "@b.test=",
             prefix, "B"),
      &cache_);
  CountVerified(*service, "ka@a.test", 60);
  CountVerified(*service, StrCat(signer_b_.Thumbprint(), "@b.test"), 60);
  EXPECT_EQ(StrCat("{\"counting\":true,\"exact\":false,\"scope\":\"server\","
                   "\"verified_total\":\"100-999\","
                   "\"signers\":[{\"signer\":\"",
                   prefix, "\",\"name\":\"", prefix,
                   "\",\"count\":\"100-999\"}],\"other_verified\":\"0\","
                   "\"unknown_signer_total\":\"0\"}"),
            WebBotAuthService::SignerBreakdownJson(false, service.get()));
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, DirectoriesAreLowerCased) {
  // A directory renamed by its configured host keeps the operator's
  // spelling as its source name; the breakdown shows it lower-cased, as it
  // shows a directory a registry entry names.
  webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "Crawler.Example",
                                    signer_a_.Jwks("ka"), kNow, 3600);
  WebBotAuthServiceConfig config;
  config.key_directory_url = "https://a.test/d";
  config.key_directory_allowlist = "https://a.test";
  config.directory_host = "Crawler.Example";
  WebBotAuthService service(config, &file_system_, &timer_, &handler_, &cache_,
                            nullptr);
  CountVerified(service, "ka", 1);
  const GoogleString exact = WebBotAuthService::SignerBreakdownJson(true, &service);
  EXPECT_NE(GoogleString::npos,
            exact.find("{\"signer\":\"crawler.example\",\"directory\":"
                       "\"crawler.example\",\"key\":\"ka\""))
      << exact;
}

// Names and keyids are operator and third-party text: every one is escaped
// for JSON and for an HTML page (quote, backslash, < and >), loses its
// control characters, and is cut to its field's length; both answers stay
// valid JSON.
TEST_F(WebBotAuthServiceSignerBreakdownTest, HostileTextIsEscaped) {
  // A kid with a quote, <, a backslash and >, as a directory may publish
  // it (JSON-encoded in the JWKS), and a name with the same plus a control
  // character and more than the name field's 64 bytes.
  const GoogleString kid = "k\"<\\/script>&'";
  const GoogleString kid_in_jwks = "k\\\"<\\\\/script>&'";
  const GoogleString unnamed_kid = "<b>\"\\";
  const GoogleString unnamed_in_jwks = "<b>\\\"\\\\";
  const GoogleString name = StrCat("Bot\"\\<b>\x01", GoogleString(100, 'n'));
  WbaTestSigner signer_c(0x33);
  auto with_kid = [](const GoogleString& jwk, const GoogleString& encoded) {
    return StrCat("{\"kid\":\"", encoded, "\",", jwk.substr(1));
  };
  webbotauth::WarmKeyDirectoryCache(
      &cache_, "wba", "a.test",
      StrCat("{\"keys\":[", with_kid(signer_a_.Jwk(""), kid_in_jwks), "]}"),
      kNow, 3600);
  webbotauth::WarmKeyDirectoryCache(
      &cache_, "wba", "b.test",
      StrCat("{\"keys\":[", with_kid(signer_c.Jwk(""), unnamed_in_jwks), "]}"),
      kNow, 3600);
  std::unique_ptr<WebBotAuthService> service =
      NewService(StrCat(kid, "@a.test=", name), &cache_);
  CountVerified(*service, StrCat(kid, "@a.test"), 5);
  CountVerified(*service, unnamed_kid, 3);

  // What the page shows: the name cut to 64 bytes, its control character
  // dropped.
  const GoogleString shown_name =
      StrCat("Bot\"\\<b>", GoogleString(64 - 9, 'n'));
  auto parse = [](const GoogleString& text, Json::Value* root) {
    Json::CharReaderBuilder builder;
    std::string errors;
    std::istringstream in(text);
    return Json::parseFromStream(builder, in, root, &errors);
  };
  for (bool exact : {true, false}) {
    const GoogleString text =
        WebBotAuthService::SignerBreakdownJson(exact, service.get());
    SCOPED_TRACE(text);
    // Nothing that could open a tag or break out of a string.
    EXPECT_EQ(GoogleString::npos, text.find('<'));
    EXPECT_EQ(GoogleString::npos, text.find('>'));
    EXPECT_EQ(GoogleString::npos, text.find('\x01'));
    EXPECT_NE(GoogleString::npos,
              text.find(StrCat("\"name\":\"Bot\\\"\\\\\\u003cb\\u003e",
                               GoogleString(64 - 9, 'n'), "\"")));
    Json::Value root;
    ASSERT_TRUE(parse(text, &root)) << exact;
    const Json::Value& signers = root["signers"];
    if (exact) {
      ASSERT_EQ(2u, signers.size());
      EXPECT_EQ(shown_name, signers[0]["signer"].asString());
      EXPECT_EQ(shown_name, signers[0]["name"].asString());
      EXPECT_EQ("a.test", signers[0]["directory"].asString());
      EXPECT_EQ(kid, signers[0]["key"].asString());
      EXPECT_EQ(5, signers[0]["count"].asInt());
      EXPECT_NE(GoogleString::npos,
                text.find("\"key\":\"k\\\"\\u003c\\\\/script\\u003e&'\""));
      EXPECT_EQ("b.test", signers[1]["signer"].asString());
      EXPECT_EQ(unnamed_kid, signers[1]["key"].asString());
      EXPECT_EQ(3, signers[1]["count"].asInt());
    } else {
      // The coarse answer names the registered signer and the directory,
      // never a keyid.
      ASSERT_EQ(2u, signers.size());
      EXPECT_EQ(shown_name, signers[0]["signer"].asString());
      EXPECT_EQ("1-99", signers[0]["count"].asString());
      EXPECT_EQ("b.test", signers[1]["signer"].asString());
      EXPECT_EQ(GoogleString::npos, text.find("script"));
      EXPECT_FALSE(signers[0].isMember("key"));
    }
  }
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, UnresolvedSignersByHash) {
  Warm();
  {
    std::unique_ptr<WebBotAuthService> service =
        NewService("ka@a.test=BotA", &cache_);
    CountTraffic(*service);
  }
  // Without a service (Web Bot Auth off for the server) nothing names the
  // counted signers: the exact breakdown lists them by keyid hash, the
  // coarse one counts them with the overflow.
  const GoogleString exact = WebBotAuthService::SignerBreakdownJson(true, nullptr);
  char hash[17];
  std::snprintf(hash, sizeof(hash), "%016llx",
                static_cast<unsigned long long>(
                    webbotauth::HashWebBotAuthKeyid("ka@a.test")));
  EXPECT_NE(GoogleString::npos,
            exact.find(StrCat("{\"signer\":\"hash:", hash,
                              "\",\"key\":\"hash:", hash, "\",\"count\":2}")))
      << exact;
  EXPECT_EQ(GoogleString::npos, exact.find("BotA"));
  EXPECT_EQ(
      "{\"counting\":true,\"exact\":false,\"scope\":\"server\","
      "\"verified_total\":\"1-99\","
      "\"signers\":[],\"other_verified\":\"1-99\","
      "\"unknown_signer_total\":\"1-99\"}",
      WebBotAuthService::SignerBreakdownJson(false, nullptr));
}

// The exact breakdown says on which day the counter file started counting,
// in the counter document's format; the coarse one, like the counter's
// coarse document, leaves the instance's age out.
TEST_F(WebBotAuthServiceSignerBreakdownTest, SinceOnTheExactAnswerOnly) {
  Warm();
  std::unique_ptr<WebBotAuthService> service =
      NewService("ka@a.test=BotA", &cache_);
  CountTraffic(*service);
  // kSinceDay as the counter's exact document writes it (CounterFormatSince).
  EXPECT_NE(GoogleString::npos,
            WebBotAuthService::SignerBreakdownJson(true, service.get())
                .find(",\"since\":\"2024-10-04\","));
  EXPECT_NE(GoogleString::npos,
            WebBotAuthService::SignerBreakdownJson(true, nullptr)
                .find(",\"since\":\"2024-10-04\","));
  for (const WebBotAuthService* named :
       {static_cast<const WebBotAuthService*>(service.get()),
        static_cast<const WebBotAuthService*>(nullptr)}) {
    const GoogleString coarse =
        WebBotAuthService::SignerBreakdownJson(false, named);
    EXPECT_EQ(GoogleString::npos, coarse.find("since")) << coarse;
    EXPECT_EQ(GoogleString::npos, coarse.find("2024")) << coarse;
  }
}

TEST_F(WebBotAuthServiceSignerBreakdownTest, NoCounterSaysSo) {
  WebBotAuthService::SetCounterStore(nullptr);
  EXPECT_EQ("{\"counting\":false,\"exact\":true,\"scope\":\"server\"}",
            WebBotAuthService::SignerBreakdownJson(true, nullptr));
}

// Record() is the one writer: the opt-in counter store always, the
// statistics only with WebBotAuthTelemetry on.
class WebBotAuthServiceRecordTest : public testing::Test {
 protected:
  WebBotAuthServiceRecordTest()
      : timer_(thread_system_.NewMutex(), 0),
        file_system_(&thread_system_, &timer_),
        stats_(&thread_system_) {
    WebBotAuthService::InitStats(&stats_);
  }

  void SetUp() override {
    counter_path_ = StrCat(GTestTempDir(), "/wba_service_counter");
    std::remove(counter_path_.c_str());
    store_ = webbotauth::OpenOrCreateWebBotAuthCounter(counter_path_);
    ASSERT_NE(nullptr, store_);
    WebBotAuthService::SetCounterStore(store_);
  }

  void TearDown() override {
    WebBotAuthService::SetCounterStore(nullptr);
    webbotauth::CloseWebBotAuthCounter(store_);
  }

  std::unique_ptr<WebBotAuthService> NewService(bool telemetry) {
    WebBotAuthServiceConfig config;
    config.telemetry = telemetry;
    return std::make_unique<WebBotAuthService>(config, &file_system_, &timer_,
                                               &handler_, nullptr, &stats_);
  }

  int64 Stat(const char* name) { return stats_.GetVariable(name)->Get(); }

  NullThreadSystem thread_system_;
  MockTimer timer_;
  MemFileSystem file_system_;
  NullMessageHandler handler_;
  SimpleStats stats_;
  GoogleString counter_path_;
  webbotauth::WebBotAuthCounterStats* store_ = nullptr;
};

TEST_F(WebBotAuthServiceRecordTest, CountsEachOutcomeOnce) {
  std::unique_ptr<WebBotAuthService> service = NewService(true);
  WbaOutcome outcome;
  service->Record(outcome);  // human: nothing
  outcome.verdict = Verdict::kVerifiedBot;
  outcome.counter_key = "test-key-1";
  service->Record(outcome);
  outcome.verdict = Verdict::kSignedAgent;
  outcome.counter_key = "unreg-kid";
  service->Record(outcome);
  outcome = WbaOutcome();
  outcome.verdict = Verdict::kUnknown;
  service->Record(outcome);
  outcome = WbaOutcome();
  outcome.other_signature = true;
  service->Record(outcome);

  EXPECT_EQ(2u, store_->verified_total);
  EXPECT_EQ(1u, store_->invalid_total);
  EXPECT_EQ(1u, store_->other_total);
  EXPECT_EQ(2, Stat(WebBotAuthService::kVerifiedSignedRequests));
  EXPECT_EQ(1, Stat(WebBotAuthService::kOtherSignatureRequests));
}

TEST_F(WebBotAuthServiceRecordTest, StatisticsOnlyWithTelemetry) {
  std::unique_ptr<WebBotAuthService> service = NewService(false);
  WbaOutcome outcome;
  outcome.verdict = Verdict::kSignedAgent;
  outcome.counter_key = "k";
  service->Record(outcome);
  EXPECT_EQ(1u, store_->verified_total);
  EXPECT_EQ(0, Stat(WebBotAuthService::kVerifiedSignedRequests));
}

TEST_F(WebBotAuthServiceRecordTest, NoStoreNoCount) {
  WebBotAuthService::SetCounterStore(nullptr);
  std::unique_ptr<WebBotAuthService> service = NewService(true);
  WbaOutcome outcome;
  outcome.verdict = Verdict::kUnknown;
  service->Record(outcome);
  EXPECT_EQ(0u, store_->invalid_total);
}

// Signers whose keyid names no key in any configured key source: the local
// key file holds the "known" key, the fetched directory a.test holds "ka".
// Nothing is ever fetched to find a key.
class WebBotAuthServiceUnknownSignerTest : public testing::Test {
 protected:
  static constexpr int64_t kNow = 1765000000;
  static constexpr char kAuthority[] = "site.test";
  static constexpr char kKeyFile[] = "/keys.json";
  static constexpr char kStrangerAgent[] =
      "\"https://Stranger.Example/.well-known/"
      "http-message-signatures-directory\"";
  static constexpr char kOwnDirectoryAgent[] =
      "\"https://a.test/.well-known/http-message-signatures-directory\"";

  WebBotAuthServiceUnknownSignerTest()
      : timer_(thread_system_.NewMutex(), kNow * Timer::kSecondMs),
        file_system_(&thread_system_, &timer_),
        cache_(1 << 16),
        stats_(&thread_system_),
        known_(0x41),
        dir_a_(0x42),
        stranger_(0x43) {
    WebBotAuthService::InitStats(&stats_);
  }

  void SetUp() override {
    ASSERT_TRUE(
        file_system_.WriteFile(kKeyFile, known_.Jwks("known"), &handler_));
    webbotauth::WarmKeyDirectoryCache(&cache_, "wba", "a.test",
                                      dir_a_.Jwks("ka"), kNow, 3600);
    counter_path_ = StrCat(GTestTempDir(), "/wba_unknown_signer_counter");
    std::remove(counter_path_.c_str());
    store_ = webbotauth::OpenOrCreateWebBotAuthCounter(counter_path_);
    ASSERT_NE(nullptr, store_);
    WebBotAuthService::SetCounterStore(store_);
  }

  void TearDown() override {
    WebBotAuthService::SetCounterStore(nullptr);
    webbotauth::CloseWebBotAuthCounter(store_);
  }

  // `verified_bots` names the stranger's keyid too: a name never applies to
  // a key no source holds.
  std::unique_ptr<WebBotAuthService> NewService(
      bool accept, CacheInterface* cache = nullptr) {
    WebBotAuthServiceConfig config;
    config.telemetry = true;
    config.accept_unknown_signers = accept;
    config.verified_bots = "known@file=KnownBot,stranger=StrangerBot";
    config.key_directory_file = kKeyFile;
    config.key_directory_url = "https://a.test/d";
    config.key_directory_allowlist = "https://a.test";
    return std::make_unique<WebBotAuthService>(
        config, &file_system_, &timer_, &handler_,
        cache == nullptr ? &cache_ : cache, &stats_);
  }

  // A request signed by `signer` with `keyid`, `age` seconds ago. With an
  // `agent`, the signature covers it and the request sends it, unless
  // `drop_agent`.
  WbaOutcome Classify(const WebBotAuthService& service,
                      const WbaTestSigner& signer, StringPiece keyid,
                      StringPiece agent = StringPiece(), int64_t age = 5,
                      bool drop_agent = false) {
    GoogleString signature_input;
    GoogleString signature;
    const int64_t created = kNow - age;
    if (agent.empty()) {
      signer.Sign(kAuthority, keyid, created, &signature_input, &signature);
    } else {
      signer.SignWithAgent(kAuthority, agent, keyid, created, &signature_input,
                           &signature);
    }
    lines_ = {{"Host", kAuthority},
              {"User-Agent", kBrowserUa},
              {"Signature-Input", signature_input},
              {"Signature", signature}};
    if (!agent.empty() && !drop_agent) {
      lines_.emplace_back("Signature-Agent", GoogleString(agent));
    }
    return ClassifyLines(service);
  }

  WbaOutcome ClassifyLines(const WebBotAuthService& service) {
    LinesHeaderView headers(&lines_);
    WbaRequest request;
    request.method = "GET";
    request.authority = kAuthority;
    request.wire_path = "/";
    request.headers = &headers;
    return service.Classify(request);
  }

  // The agent class a port would compute for the outcome.
  static int AgentClass(const WbaOutcome& outcome) {
    return ClassifyDaemonHtmlAgent(
               kBrowserUa,
               WebBotAuthService::AgentSignature(true, &outcome.verdict))
        .agent_class;
  }

  int64 Stat(const char* name) { return stats_.GetVariable(name)->Get(); }

  static constexpr char kBrowserUa[] =
      "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like "
      "Gecko) Chrome/131.0.0.0 Safari/537.36";

  NullThreadSystem thread_system_;
  MockTimer timer_;
  MemFileSystem file_system_;
  NullMessageHandler handler_;
  LRUCache cache_;
  SimpleStats stats_;
  WbaTestSigner known_;
  WbaTestSigner dir_a_;
  WbaTestSigner stranger_;
  std::vector<std::pair<GoogleString, GoogleString>> lines_;
  GoogleString counter_path_;
  webbotauth::WebBotAuthCounterStats* store_ = nullptr;
};

// An unknown keyid: with the option off, exactly today's unknown; with it on,
// "unverified", served as a known agent by claim (class 3). Counted either
// way, under the host its Signature-Agent claims.
TEST_F(WebBotAuthServiceUnknownSignerTest, UnknownKid) {
  std::unique_ptr<WebBotAuthService> off = NewService(false);
  WbaOutcome o = Classify(*off, stranger_, "stranger", kStrangerAgent);
  EXPECT_EQ(Verdict::kUnknown, o.verdict);
  EXPECT_EQ("key-not-found", o.reason);
  EXPECT_EQ("unknown", WebBotAuthService::Label(o));
  EXPECT_EQ(DaemonHtmlAgentSignature::kFailed,
            WebBotAuthService::AgentSignature(true, &o.verdict));
  EXPECT_TRUE(o.unknown_signer);
  EXPECT_EQ("stranger.example", o.claimed_host);

  std::unique_ptr<WebBotAuthService> on = NewService(true);
  WbaOutcome a = Classify(*on, stranger_, "stranger", kStrangerAgent);
  EXPECT_EQ(Verdict::kUnknownSigner, a.verdict);
  EXPECT_EQ("signed-unknown-signer", a.reason);
  EXPECT_EQ("unverified", WebBotAuthService::Label(a));
  EXPECT_TRUE(a.bot_name.empty());
  EXPECT_TRUE(a.counter_key.empty());
  EXPECT_TRUE(a.unknown_signer);
  EXPECT_EQ("stranger.example", a.claimed_host);
  EXPECT_EQ(DaemonHtmlAgentSignature::kUnverified,
            WebBotAuthService::AgentSignature(true, &a.verdict));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(a.verdict));

  // Without a Signature-Agent: still an unknown signer, with no host.
  WbaOutcome bare = Classify(*on, stranger_, "stranger");
  EXPECT_EQ(Verdict::kUnknownSigner, bare.verdict);
  EXPECT_TRUE(bare.unknown_signer);
  EXPECT_TRUE(bare.claimed_host.empty());
  EXPECT_TRUE(bare.claimed_host_ok);
}

// Nothing cached yet (a process that started before the first refresh): a
// request whose Signature-Agent names our own directory is not ready, any
// other is an unknown signer, as with keys that are not cached.
TEST_F(WebBotAuthServiceUnknownSignerTest, ColdCache) {
  LRUCache cold(1 << 16);
  std::unique_ptr<WebBotAuthService> on = NewService(true, &cold);
  WbaOutcome own = Classify(*on, dir_a_, "ka", kOwnDirectoryAgent);
  EXPECT_EQ(Verdict::kKeyNotReady, own.verdict);
  EXPECT_FALSE(own.unknown_signer);
  WbaOutcome stranger = Classify(*on, stranger_, "stranger", kStrangerAgent);
  EXPECT_EQ(Verdict::kUnknownSigner, stranger.verdict);
  EXPECT_TRUE(stranger.unknown_signer);
  // The local file needs no cache.
  EXPECT_EQ(Verdict::kVerifiedBot, Classify(*on, known_, "known").verdict);
}

// Signature-Agent names one of the configured directories but the kid is not
// cached (rotation, a cold cache): not an unknown signer. With the option on
// it is the not-ready outcome; off, today's unknown.
TEST_F(WebBotAuthServiceUnknownSignerTest, ConfiguredHostWithAMissingKid) {
  std::unique_ptr<WebBotAuthService> on = NewService(true);
  WbaOutcome a = Classify(*on, dir_a_, "rotated", kOwnDirectoryAgent);
  EXPECT_EQ(Verdict::kKeyNotReady, a.verdict);
  EXPECT_EQ("key-not-ready", WebBotAuthService::Label(a));
  EXPECT_FALSE(a.unknown_signer);
  EXPECT_EQ(DaemonHtmlAgentSignature::kNotReady,
            WebBotAuthService::AgentSignature(true, &a.verdict));
  const DaemonHtmlAgentClass klass = ClassifyDaemonHtmlAgent(
      kBrowserUa, WebBotAuthService::AgentSignature(true, &a.verdict));
  EXPECT_TRUE(klass.c1_not_ready);
  EXPECT_EQ(kDaemonHtmlAgentClassUnknown, klass.agent_class);

  std::unique_ptr<WebBotAuthService> off = NewService(false);
  WbaOutcome o = Classify(*off, dir_a_, "rotated", kOwnDirectoryAgent);
  EXPECT_EQ(Verdict::kUnknown, o.verdict);
  EXPECT_EQ("key-not-found", o.reason);
  EXPECT_FALSE(o.unknown_signer);

  // The cached kid itself verifies as before.
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(*on, dir_a_, "ka", kOwnDirectoryAgent).verdict);
}

// A signature that fails against a key we hold, malformed material, an
// expired signature and a missing covered component stay unknown, are never
// accepted and are not unknown signers.
TEST_F(WebBotAuthServiceUnknownSignerTest, FailuresStayUnknown) {
  for (bool accept : {false, true}) {
    SCOPED_TRACE(accept);
    std::unique_ptr<WebBotAuthService> service = NewService(accept);
    // The stranger signs with the keyid of the key in the local file.
    WbaOutcome bad = Classify(*service, stranger_, "known", kStrangerAgent);
    EXPECT_EQ(Verdict::kUnknown, bad.verdict);
    EXPECT_EQ("signature-verify-failed", bad.reason);
    EXPECT_FALSE(bad.unknown_signer);
    // And with the keyid of a fetched one.
    WbaOutcome bad_fetched = Classify(*service, stranger_, "ka");
    EXPECT_EQ(Verdict::kUnknown, bad_fetched.verdict);
    EXPECT_FALSE(bad_fetched.unknown_signer);

    WbaOutcome expired =
        Classify(*service, stranger_, "stranger", kStrangerAgent, 36000);
    EXPECT_EQ(Verdict::kUnknown, expired.verdict);
    EXPECT_EQ("stale-or-future-signature", expired.reason);
    EXPECT_FALSE(expired.unknown_signer);

    WbaOutcome future =
        Classify(*service, stranger_, "stranger", kStrangerAgent, -36000);
    EXPECT_EQ(Verdict::kUnknown, future.verdict);
    EXPECT_FALSE(future.unknown_signer);

    WbaOutcome missing = Classify(*service, stranger_, "stranger",
                                  kStrangerAgent, 5, /*drop_agent=*/true);
    EXPECT_EQ(Verdict::kUnknown, missing.verdict);
    EXPECT_FALSE(missing.unknown_signer);

    lines_ = {{"Host", kAuthority},
              {"Signature-Input", "sig1=(((("},
              {"Signature", "sig1=:!!!!:"}};
    WbaOutcome malformed = ClassifyLines(*service);
    EXPECT_EQ(Verdict::kUnknown, malformed.verdict);
    EXPECT_FALSE(malformed.unknown_signer);

    for (const WbaOutcome* o :
         {&bad, &bad_fetched, &expired, &future, &missing, &malformed}) {
      EXPECT_EQ(DaemonHtmlAgentSignature::kFailed,
                WebBotAuthService::AgentSignature(true, &o->verdict));
      EXPECT_EQ("unknown", WebBotAuthService::Label(*o));
    }
  }
}

// With the option off every request classifies exactly as without it: the
// verdict, label, reason and agent signature of an off service are the ones
// a service never configured for it gives.
TEST_F(WebBotAuthServiceUnknownSignerTest, OptionOffIsUnchanged) {
  std::unique_ptr<WebBotAuthService> off = NewService(false);
  WebBotAuthServiceConfig plain_config;
  plain_config.verified_bots = "known@file=KnownBot,stranger=StrangerBot";
  plain_config.key_directory_file = kKeyFile;
  plain_config.key_directory_url = "https://a.test/d";
  plain_config.key_directory_allowlist = "https://a.test";
  WebBotAuthService plain(plain_config, &file_system_, &timer_, &handler_,
                          &cache_, nullptr);
  struct Case {
    const WbaTestSigner* signer;
    const char* keyid;
    const char* agent;
  };
  const Case cases[] = {
      {&known_, "known", ""},
      {&dir_a_, "ka", kOwnDirectoryAgent},
      {&stranger_, "stranger", ""},
      {&stranger_, "stranger", kStrangerAgent},
      {&dir_a_, "rotated", kOwnDirectoryAgent},
      {&stranger_, "known", ""},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.keyid);
    const WbaOutcome a = Classify(*off, *c.signer, c.keyid, c.agent);
    const WbaOutcome b = Classify(plain, *c.signer, c.keyid, c.agent);
    EXPECT_EQ(b.verdict, a.verdict);
    EXPECT_EQ(b.reason, a.reason);
    EXPECT_EQ(b.bot_name, a.bot_name);
    EXPECT_EQ(WebBotAuthService::Label(b), WebBotAuthService::Label(a));
    EXPECT_EQ(WebBotAuthService::AgentSignature(true, &b.verdict),
              WebBotAuthService::AgentSignature(true, &a.verdict));
    EXPECT_NE(Verdict::kUnknownSigner, a.verdict);
    EXPECT_NE(Verdict::kKeyNotReady, a.verdict);
  }
}

// With the option on, an unknown signer is served as an agent the way a
// known agent is: the HTML cache serve scope takes classes 1 to 3 alike.
// It is the claim-based class of a known User-Agent, never the signed 1.
TEST_F(WebBotAuthServiceUnknownSignerTest, OptionOnServesLikeAKnownAgent) {
  std::unique_ptr<WebBotAuthService> on = NewService(true);
  const WbaOutcome known = Classify(*on, known_, "known");
  ASSERT_EQ(Verdict::kVerifiedBot, known.verdict);
  const WbaOutcome stranger = Classify(*on, stranger_, "stranger");
  ASSERT_EQ(Verdict::kUnknownSigner, stranger.verdict);
  EXPECT_EQ(kDaemonHtmlAgentClassSigned, AgentClass(known));
  EXPECT_EQ(kDaemonHtmlAgentClassToken, AgentClass(stranger));
  // The same class a request whose User-Agent names a known agent gets.
  EXPECT_EQ(ClassifyDaemonHtmlAgent("Mozilla/5.0 (compatible; GPTBot/1.2; "
                                    "+https://openai.com/gptbot)",
                                    DaemonHtmlAgentSignature::kNone)
                .agent_class,
            AgentClass(stranger));
  // Off, the same request keeps the User-Agent's own class.
  std::unique_ptr<WebBotAuthService> off = NewService(false);
  EXPECT_EQ(kDaemonHtmlAgentClassUnknown,
            AgentClass(Classify(*off, stranger_, "stranger")));
}

// Anyone can attach signature headers, so acceptance grants nothing that
// needs a proven identity: no verified count, no per-signer slot, no
// registered name, no WebBotAuthBotDetection, whatever the registry says
// about the keyid.
TEST_F(WebBotAuthServiceUnknownSignerTest, OptionOnGrantsNoProvenIdentity) {
  std::unique_ptr<WebBotAuthService> on = NewService(true);
  const WbaOutcome a = Classify(*on, stranger_, "stranger", kStrangerAgent);
  ASSERT_EQ(Verdict::kUnknownSigner, a.verdict);
  EXPECT_TRUE(on->registry().HasKeyid("stranger"));
  EXPECT_TRUE(a.bot_name.empty());
  EXPECT_EQ(StringPiece::npos, WebBotAuthService::Label(a).find(
                                   WebBotAuthService::kVerifiedBotSuffix));
  EXPECT_FALSE(WebBotAuthService::SignatureVerified(a.verdict));
  EXPECT_NE(DaemonHtmlAgentSignature::kVerified,
            WebBotAuthService::AgentSignature(true, &a.verdict));
  EXPECT_NE(kDaemonHtmlAgentClassSigned, AgentClass(a));
  on->Record(a);
  EXPECT_EQ(0u, store_->verified_total);
  EXPECT_EQ(0u, store_->other_verified_bots);
  for (const auto& slot : store_->signers) EXPECT_EQ(0u, slot.kid_hash);
  EXPECT_EQ(0, Stat(WebBotAuthService::kVerifiedSignedRequests));
  EXPECT_EQ(1u, store_->invalid_total);
  EXPECT_EQ(1u, store_->unknown_signer_total);
  EXPECT_EQ(1, Stat(WebBotAuthService::kUnknownSignerRequests));
}

// Counting does not depend on the option: the global count, the statistic
// and the claimed-host table. A configured directory's missing kid is not
// counted as an unknown signer.
TEST_F(WebBotAuthServiceUnknownSignerTest, CountedWithTheOptionOffOrOn) {
  for (bool accept : {false, true}) {
    std::unique_ptr<WebBotAuthService> service = NewService(accept);
    service->Record(Classify(*service, stranger_, "stranger", kStrangerAgent));
    service->Record(Classify(*service, stranger_, "stranger"));
    service->Record(Classify(*service, dir_a_, "rotated", kOwnDirectoryAgent));
    service->Record(Classify(*service, stranger_, "known"));
  }
  EXPECT_EQ(4u, store_->unknown_signer_total);
  EXPECT_EQ(2u, store_->unknown_signer_no_claimed_host);
  EXPECT_EQ(0u, store_->unknown_signer_other_hosts);
  EXPECT_EQ(8u, store_->invalid_total);
  EXPECT_EQ(4, Stat(WebBotAuthService::kUnknownSignerRequests));
  EXPECT_EQ(2u, store_->claimed_hosts[0].count);
  EXPECT_EQ("stranger.example",
            GoogleString(store_->claimed_hosts[0].host,
                         store_->claimed_hosts[0].host_len));
  EXPECT_EQ(0u, store_->claimed_hosts[1].host_hash);
}

// The counter document lists the claimed hosts, named as claims, in the
// exact document only; the coarse one has the total's tier and no host.
TEST_F(WebBotAuthServiceUnknownSignerTest, CounterDocumentClaimedHosts) {
  setenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN", "unknown-signer-token", 1);
  WebBotAuthService::ReadCounterToken();
  std::unique_ptr<WebBotAuthService> service = NewService(false);
  service->Record(Classify(*service, stranger_, "stranger", kStrangerAgent));
  lines_ = {{"Host", kAuthority},
            {"Signature-Agent", "\"https://user@elsewhere.example/\""}};
  GoogleString signature_input;
  GoogleString signature;
  stranger_.SignWithAgent(kAuthority, "\"https://user@elsewhere.example/\"",
                          "stranger", kNow - 5, &signature_input, &signature);
  lines_.emplace_back("Signature-Input", signature_input);
  lines_.emplace_back("Signature", signature);
  service->Record(ClassifyLines(*service));

  ResponseHeaders headers;
  GoogleString exact;
  ASSERT_TRUE(WebBotAuthService::CounterResponse(
      "private", "Bearer unknown-signer-token", service->registry(),
      int64_t{1} << 40, &headers, &exact));
  EXPECT_NE(GoogleString::npos, exact.find("\"unknown_signer_total\":2"))
      << exact;
  EXPECT_NE(GoogleString::npos,
            exact.find("\"unknown_signer_claimed_hosts\":[{\"claimed_host\":"
                       "\"stranger.example\",\"count\":1}]"))
      << exact;
  EXPECT_NE(GoogleString::npos, exact.find("\"unknown_signer_other_hosts\":1"))
      << exact;
  EXPECT_NE(GoogleString::npos,
            exact.find("\"unknown_signer_no_claimed_host\":0"))
      << exact;
  EXPECT_NE(GoogleString::npos, exact.find("\"verified_total\":0")) << exact;

  ResponseHeaders coarse_headers;
  GoogleString coarse;
  ASSERT_TRUE(WebBotAuthService::CounterResponse(
      "public", "", service->registry(), int64_t{1} << 41, &coarse_headers,
      &coarse));
  EXPECT_NE(GoogleString::npos,
            coarse.find("\"unknown_signer_total\":\"1-99\""))
      << coarse;
  EXPECT_EQ(GoogleString::npos, coarse.find("claimed_host")) << coarse;
  EXPECT_EQ(GoogleString::npos, coarse.find("stranger")) << coarse;
}

// Two virtual hosts can name the same signer differently, and one may not
// name it at all. Each gets the document of its own list, also when they are
// asked within the same second.
TEST_F(WebBotAuthServiceUnknownSignerTest, CounterDocumentIsPerRegistry) {
  setenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN", "per-registry-token", 1);
  WebBotAuthService::ReadCounterToken();
  std::unique_ptr<WebBotAuthService> service = NewService(false);
  service->Record(Classify(*service, known_, "known"));

  webbotauth::VerifiedBotRegistry one;
  one.RegisterForSource("known", "file", "FirstName");
  webbotauth::VerifiedBotRegistry two;
  two.RegisterForSource("known", "file", "SecondName");
  const webbotauth::VerifiedBotRegistry none;
  const auto document = [](const webbotauth::VerifiedBotRegistry& registry,
                           StringPiece authorization) {
    ResponseHeaders headers;
    GoogleString body;
    EXPECT_TRUE(WebBotAuthService::CounterResponse(
        "public", authorization, registry, int64_t{1} << 42, &headers, &body));
    return body;
  };
  for (StringPiece authorization : {"", "Bearer per-registry-token"}) {
    const GoogleString first = document(one, authorization);
    EXPECT_NE(GoogleString::npos, first.find("FirstName")) << first;
    const GoogleString second = document(two, authorization);
    EXPECT_NE(GoogleString::npos, second.find("SecondName")) << second;
    EXPECT_EQ(GoogleString::npos, second.find("FirstName")) << second;
    const GoogleString third = document(none, authorization);
    EXPECT_EQ(GoogleString::npos, third.find("Name")) << third;
    EXPECT_EQ(first, document(one, authorization));
  }
}

// A configuration pass with the same counter path keeps the mapping; one
// with another path maps the new file instead, so the counter follows the
// configured path.
TEST(WebBotAuthCounterMappingTest, CounterMappingFollowsThePath) {
  const auto kUnmap = WebBotAuthService::ReplacedCounterMapping::kUnmap;
  const GoogleString a = StrCat(GTestTempDir(), "/wba_service_map_a");
  const GoogleString b = StrCat(GTestTempDir(), "/wba_service_map_b");
  std::remove(a.c_str());
  std::remove(b.c_str());
  ASSERT_EQ(nullptr, WebBotAuthService::counter_store());
  // No path: nothing to map, and nothing wrong.
  EXPECT_TRUE(WebBotAuthService::MapCounterFile("", kUnmap));
  EXPECT_EQ(nullptr, WebBotAuthService::counter_store());

  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kUnmap));
  webbotauth::WebBotAuthCounterStats* first =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, first);
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kUnmap));
  EXPECT_EQ(first, WebBotAuthService::counter_store());
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(b, kUnmap));
  webbotauth::WebBotAuthCounterStats* second =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, second);
  webbotauth::RecordWebBotAuthOtherSignature(second);
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kUnmap));
  webbotauth::WebBotAuthCounterStats* third =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, third);
  // The file at `a`, not `b`: its count did not move.
  EXPECT_EQ(0u, third->other_total);
  // And the count went to the file at `b`.
  webbotauth::WebBotAuthCounterStats* b_again =
      webbotauth::OpenWebBotAuthCounter(b);
  ASSERT_NE(nullptr, b_again);
  EXPECT_EQ(1u, b_again->other_total);
  webbotauth::CloseWebBotAuthCounter(b_again);
  WebBotAuthService::SetCounterStore(nullptr);
  webbotauth::CloseWebBotAuthCounter(third);
}

// A process that may be serving keeps the replaced mapping: a request that
// is being counted through it still writes to mapped memory, and its count
// lands in the old file.
TEST(WebBotAuthCounterMappingTest, ReplacedMappingCanStayMapped) {
  const auto kLeaveMapped =
      WebBotAuthService::ReplacedCounterMapping::kLeaveMapped;
  const GoogleString a = StrCat(GTestTempDir(), "/wba_service_keep_a");
  const GoogleString b = StrCat(GTestTempDir(), "/wba_service_keep_b");
  std::remove(a.c_str());
  std::remove(b.c_str());
  ASSERT_EQ(nullptr, WebBotAuthService::counter_store());
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kLeaveMapped));
  webbotauth::WebBotAuthCounterStats* first =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, first);
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(b, kLeaveMapped));
  webbotauth::WebBotAuthCounterStats* second =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, second);
  EXPECT_NE(first, second);
  // New requests count in the new file; one still holding the old store
  // counts in the old file.
  webbotauth::RecordWebBotAuthOtherSignature(first);
  EXPECT_EQ(1u, first->other_total);
  EXPECT_EQ(0u, second->other_total);
  webbotauth::WebBotAuthCounterStats* a_again =
      webbotauth::OpenWebBotAuthCounter(a);
  ASSERT_NE(nullptr, a_again);
  EXPECT_EQ(1u, a_again->other_total);
  webbotauth::CloseWebBotAuthCounter(a_again);
  WebBotAuthService::SetCounterStore(nullptr);
  webbotauth::CloseWebBotAuthCounter(first);
  webbotauth::CloseWebBotAuthCounter(second);
}

// A file that cannot be mapped leaves no store: nothing is counted, rather
// than counts going on in the file of the earlier configuration.
TEST(WebBotAuthCounterMappingTest, UnmappableFileLeavesNoStore) {
  const auto kUnmap = WebBotAuthService::ReplacedCounterMapping::kUnmap;
  const GoogleString a = StrCat(GTestTempDir(), "/wba_service_fail_a");
  std::remove(a.c_str());
  ASSERT_EQ(nullptr, WebBotAuthService::counter_store());
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kUnmap));
  ASSERT_NE(nullptr, WebBotAuthService::counter_store());
  const GoogleString missing =
      StrCat(GTestTempDir(), "/wba_service_no_such_dir/counter");
  EXPECT_FALSE(WebBotAuthService::MapCounterFile(missing, kUnmap));
  EXPECT_EQ(nullptr, WebBotAuthService::counter_store());
  // The earlier path maps again afterwards.
  ASSERT_TRUE(WebBotAuthService::MapCounterFile(a, kUnmap));
  webbotauth::WebBotAuthCounterStats* store =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, store);
  WebBotAuthService::SetCounterStore(nullptr);
  webbotauth::CloseWebBotAuthCounter(store);
}

}  // namespace
}  // namespace net_instaweb

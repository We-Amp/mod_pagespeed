// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// WebBotAuthService through a plain header view: the conformance vectors,
// the one counter writer, the label and the agent-class mapping.

#include "pagespeed/system/webbotauth_service.h"

#include <cstdio>
#include <memory>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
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

}  // namespace
}  // namespace net_instaweb

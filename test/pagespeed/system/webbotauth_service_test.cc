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
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"
#include "test/pagespeed/system/webbotauth_conformance.h"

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
  // A fetched directory counts only when fully configured.
  EXPECT_EQ(std::vector<GoogleString>({"file"}),
            WebBotAuthService::ConfiguredKeySources("/k.json", "https://h/", "",
                                                    "h"));
  EXPECT_EQ(std::vector<GoogleString>({"file", "h"}),
            WebBotAuthService::ConfiguredKeySources("/k.json", "https://h/",
                                                    "h", "h"));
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

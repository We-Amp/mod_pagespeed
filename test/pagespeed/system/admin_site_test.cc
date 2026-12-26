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

// Unit tests for AdminSite.

#include "pagespeed/system/admin_site.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/null_statistics.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/null_shared_mem.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/delay_cache.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/packs/signature_format.h"
#include "pagespeed/kernel/util/copy_on_write.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/admin_daemon_handler.h"
#include "pagespeed/system/daemon_html_breaker.h"
#include "pagespeed/system/daemon_reader.h"
#include "pagespeed/system/prometheus_metrics.h"
#include "pagespeed/system/rule_pack_decision_log.h"
#include "pagespeed/system/rule_pack_store.h"
#include "pagespeed/system/system_caches.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "pagespeed/system/system_server_context.h"
#include "test/net/instaweb/rewriter/custom_rewrite_test_base.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"

namespace net_instaweb {

namespace {

class SystemServerContextNoProxyHtml : public SystemServerContext {
 public:
  explicit SystemServerContextNoProxyHtml(
      RewriteDriverFactory* factory, int port = 80 /* fake port */,
      StringPiece hostname = "fake_hostname")
      : SystemServerContext(factory, hostname, port) {}

  bool ProxiesHtml() const override { return false; }

  DaemonHtmlBreakerControl* daemon_html_breaker_control() override {
    return breaker_control_;
  }
  void set_breaker_control(DaemonHtmlBreakerControl* c) {
    breaker_control_ = c;
  }

  // "" (the base's answer) unless a test names a port.
  StringPiece server_type() const override {
    return server_type_.empty() ? SystemServerContext::server_type()
                                : StringPiece(server_type_);
  }
  void set_server_type(StringPiece type) { type.CopyToString(&server_type_); }

  // Named by host, as on Apache, unless a test models a port that is not.
  bool NamesHosts() const override { return names_hosts_; }
  void set_names_hosts(bool x) { names_hosts_ = x; }

 private:
  DaemonHtmlBreakerControl* breaker_control_ = nullptr;
  bool names_hosts_ = true;
  GoogleString server_type_;
  SystemServerContextNoProxyHtml(const SystemServerContextNoProxyHtml&) =
      delete;
  SystemServerContextNoProxyHtml& operator=(
      const SystemServerContextNoProxyHtml&) = delete;
};

// A SimpleStats that records whether anyone asked it for its console logger.
// SimpleStats has none (Statistics::console_logger() returns NULL), so the
// spy keeps that answer and only notes the question.
class SpyStatistics : public SimpleStats {
 public:
  explicit SpyStatistics(ThreadSystem* thread_system)
      : SimpleStats(thread_system) {}

  StatisticsLogger* console_logger() override {
    asked_console_logger_ = true;
    return nullptr;
  }

  bool asked_console_logger() const { return asked_console_logger_; }

 private:
  bool asked_console_logger_ = false;
};

// CountHistogram -- what SimpleStats::NewHistogram creates -- is a trivial
// stand-in whose NumBuckets() is hardcoded to 0 (see statistics.h): it never
// carries real per-bucket data, in test or in production (real deployments
// get their bucket data from the shared-memory Histogram implementation).
// To exercise PrintHistograms' per-bucket JSON against real, non-empty
// buckets below, this small histogram tracks fixed-width buckets over
// [0, 100) in addition to CountHistogram's count-only bookkeeping.
class FixedBucketHistogram : public CountHistogram {
 public:
  explicit FixedBucketHistogram(AbstractMutex* mutex) : CountHistogram(mutex) {
    std::fill(std::begin(bucket_counts_), std::end(bucket_counts_), 0.0);
  }

  void Add(double value) override {
    CountHistogram::Add(value);
    ScopedMutex hold(lock());
    int index = static_cast<int>(value / kBucketWidth);
    index = std::max(0, std::min(kNumBuckets - 1, index));
    ++bucket_counts_[index];
  }

  int NumBuckets() override { return kNumBuckets; }
  double BucketStart(int index) override { return index * kBucketWidth; }
  double BucketCount(int index) override {
    ScopedMutex hold(lock());
    return bucket_counts_[index];
  }

 private:
  static constexpr int kNumBuckets = 10;
  static constexpr double kBucketWidth = 10;
  double bucket_counts_[kNumBuckets];
};

// A SimpleStats whose histograms are FixedBucketHistogram instead of the
// bucket-less CountHistogram, so a test can assert on a real, exact
// per-bucket count instead of just the array's opening bracket.
class BucketedStatistics : public SimpleStats {
 public:
  explicit BucketedStatistics(ThreadSystem* thread_system)
      : SimpleStats(thread_system), thread_system_(thread_system) {}

  CountHistogram* NewHistogram(StringPiece /*name*/) override {
    return new FixedBucketHistogram(thread_system_->NewMutex());
  }

 private:
  ThreadSystem* thread_system_;
};

class AdminSiteTest : public CustomRewriteTestBase<SystemRewriteOptions> {
 protected:
  AdminSiteTest()
      : thread_system_(Platform::CreateThreadSystem()),
        options_(new SystemRewriteOptions(thread_system_.get())) {}

  void SetUp() override {
    CustomRewriteTestBase<SystemRewriteOptions>::SetUp();
    SystemServerContext::InitStats(factory()->statistics());
    server_context_.reset(SetupServerContext(options_.release()));
    admin_site_ = std::make_unique<AdminSite>(timer(), message_handler(),
                                              nullptr /* daemon_reader */);
  }

  void TearDown() override { RewriteTestBase::TearDown(); }

  SystemServerContext* SetupServerContext(SystemRewriteOptions* config) {
    std::unique_ptr<SystemServerContext> server_context(
        new SystemServerContextNoProxyHtml(factory()));
    server_context->reset_global_options(config);
    server_context->set_statistics(factory()->statistics());
    server_context->set_message_handler(message_handler());
    server_context->set_timer(timer());
    return server_context.release();
  }

  // A server context with the caches and the rewrite drivers that a lookup of
  // a cache entry needs, as a port has it.  The factory owns it.
  SystemServerContext* WiredServerContext() {
    if (wired_server_context_ == nullptr) {
      SystemServerContext* context =
          new SystemServerContextNoProxyHtml(factory());
      SystemRewriteOptions* options =
          new SystemRewriteOptions("wired", thread_system_.get());
      // The file system of the tests has a time, 0, for a file that is not
      // there.
      options->set_cache_flush_poll_interval_sec(0);
      context->reset_global_options(options);
      context->set_statistics(factory()->statistics());
      factory()->InitServerContext(context);
      wired_server_context_ = context;
    }
    return wired_server_context_;
  }

  // The metadata cache key that the JSON answer to a lookup names.
  static GoogleString MetadataCacheKeyIn(const GoogleString& answer) {
    const GoogleString marker = "Metadata cache key:";
    const size_t begin = answer.find(marker);
    const size_t end = answer.find("\\u000a", begin);
    if (begin == GoogleString::npos || end == GoogleString::npos) return "";
    const GoogleString key =
        answer.substr(begin + marker.size(), end - begin - marker.size());
    GoogleString unescaped;
    for (size_t i = 0; i < key.size(); ++i) {
      if (key[i] == '\\' && i + 1 < key.size() && key[i + 1] == '/') continue;
      unescaped.push_back(key[i]);
    }
    return unescaped;
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  // Without caches and rewrite drivers; see WiredServerContext().
  std::unique_ptr<SystemServerContext> server_context_;
  SystemServerContext* wired_server_context_ = nullptr;
  std::unique_ptr<SystemRewriteOptions> options_;
  std::unique_ptr<AdminSite> admin_site_;
};

TEST_F(AdminSiteTest, MessageHistoryReturnsJson) {
  EXPECT_EQ(message_handler(), admin_site_->MessageHandlerForTesting());
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kError, "Test for %s", "Errors");
  message_handler()->Message(kWarning, "Test for %s", "Warnings");
  message_handler()->Message(kInfo, "Test for %s", "Infos");
  GoogleString buffer;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &buffer);
  QueryParams none;
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, none, &fetch,
                                     false /* public_admin_access */);
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"severity\":\"error\""));
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"severity\":\"warning\""));
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"severity\":\"info\""));
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"messages\":["));
  EXPECT_THAT(buffer, ::testing::HasSubstr("Test for Errors"));
  EXPECT_THAT(buffer, ::testing::HasSubstr("Test for Warnings"));
  EXPECT_THAT(buffer, ::testing::HasSubstr("Test for Infos"));
}

// Parses the "next":N cursor out of a MessageHistoryHandler JSON response.
bool ExtractNext(const GoogleString& json, int64* next) {
  size_t pos = json.find("\"next\":");
  if (pos == GoogleString::npos) return false;
  return StringToInt64(
      json.substr(pos + 7,
                  json.find_first_not_of("0123456789", pos + 7) - (pos + 7)),
      next);
}

TEST_F(AdminSiteTest, MessageHistoryCarriesScopeAndCursor) {
  message_handler()->Message(kInfo, "one");
  message_handler()->Message(kInfo, "two");
  message_handler()->Message(kInfo, "three");
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  QueryParams none;
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, none, &fetch,
                                     false /* public_admin_access */);
  EXPECT_THAT(body, ::testing::HasSubstr("\"scope\":\"process\""));
  // Three single-line messages: exactly 3 lines written, not a mere digit.
  EXPECT_THAT(body, ::testing::HasSubstr("\"next\":3"));
}

TEST_F(AdminSiteTest, MessageHistorySinceReturnsOnlyNewerMessages) {
  message_handler()->Message(kInfo, "old-1");
  message_handler()->Message(kInfo, "old-2");
  GoogleString first;
  StringAsyncFetch f1(rewrite_driver()->request_context(), &first);
  QueryParams none;
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, none, &f1,
                                     false /* public_admin_access */);
  int64 next = 0;
  ASSERT_TRUE(ExtractNext(first, &next));  // helper: parses "next":N
  message_handler()->Message(kInfo, "new-1");
  GoogleString second;
  StringAsyncFetch f2(rewrite_driver()->request_context(), &second);
  QueryParams since;
  since.AddEscaped("since", Integer64ToString(next));
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, since, &f2,
                                     false /* public_admin_access */);
  EXPECT_THAT(second, ::testing::HasSubstr("new-1"));
  EXPECT_THAT(second, ::testing::Not(::testing::HasSubstr("old-2")));
  // since == next: nothing new.
  GoogleString third;
  StringAsyncFetch f3(rewrite_driver()->request_context(), &third);
  int64 next2 = 0;
  ASSERT_TRUE(ExtractNext(second, &next2));
  QueryParams since2;
  since2.AddEscaped("since", Integer64ToString(next2));
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, since2, &f3,
                                     false /* public_admin_access */);
  EXPECT_THAT(third, ::testing::HasSubstr("\"messages\":[]"));
}

TEST_F(AdminSiteTest, SinceOlderThanRetainedReturnsAll) {
  // MessageHandler::ParseMessageDumpIntoMessages always discards the first
  // (possibly partial) line of the dump, so the very first message ever
  // logged is never visible on its own -- a leading throwaway message (as
  // MessageHistoryReturnsJson also does above) is required to see "kept".
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kInfo, "kept");
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  QueryParams since;
  since.AddEscaped("since", "0");
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, since, &fetch,
                                     false /* public_admin_access */);
  EXPECT_THAT(body, ::testing::HasSubstr("kept"));
}

TEST_F(AdminSiteTest, SinceAcrossMultiLineMessageReturnsAllItsLines) {
  // One Write() can carry a multi-line message (SystemMessageHandler's
  // AddMessageToBuffer joins one); the cursor counts lines, not Write()
  // calls/messages, so none of a multi-line message's lines are dropped.
  message_handler()->Message(kInfo, "Ignore the first line.");
  GoogleString before;
  StringAsyncFetch f0(rewrite_driver()->request_context(), &before);
  QueryParams none;
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, none, &f0,
                                     false /* public_admin_access */);
  int64 since = 0;
  ASSERT_TRUE(
      ExtractNext(before, &since));  // the count before the 3-line message

  message_handler()->Message(kInfo, "multi-line-1\nmulti-line-2\nmulti-line-3");
  message_handler()->Message(kInfo, "single-after");

  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  QueryParams since_params;
  since_params.AddEscaped("since", Integer64ToString(since));
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, since_params,
                                     &fetch, false /* public_admin_access */);
  EXPECT_THAT(body, ::testing::HasSubstr("multi-line-1"));
  EXPECT_THAT(body, ::testing::HasSubstr("multi-line-2"));
  EXPECT_THAT(body, ::testing::HasSubstr("multi-line-3"));
  EXPECT_THAT(body, ::testing::HasSubstr("single-after"));
}

// The console's logger-consuming leaves (console, graphs,
// statistics?json) follow the console's scope. The global console must ask
// the global statistics object for its logger, never the vhost-local one;
// the per-vhost console asks the local one.
TEST_F(AdminSiteTest, GlobalConsoleDoesNotConsultLocalStatistics) {
  SpyStatistics local_spy(thread_system_.get());
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->set_statistics(&local_spy);
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  GoogleUrl gurl("http://example.com/pagespeed_global_admin/console?json");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  ssc->AdminPage(true /* global */, gurl, query_params,
                 rewrite_driver()->options(), &fetch, "");
  EXPECT_TRUE(fetch.done());
  EXPECT_FALSE(local_spy.asked_console_logger())
      << "the global console consulted the vhost-local statistics object for "
         "its logger";
}

TEST_F(AdminSiteTest, VhostConsoleConsultsLocalStatistics) {
  SpyStatistics local_spy(thread_system_.get());
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->set_statistics(&local_spy);
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  GoogleUrl gurl("http://example.com/pagespeed_admin/console?json");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  ssc->AdminPage(false /* global */, gurl, query_params,
                 rewrite_driver()->options(), &fetch, "");
  EXPECT_TRUE(fetch.done());
  EXPECT_TRUE(local_spy.asked_console_logger())
      << "the per-vhost console did not consult its own statistics object";
}

TEST_F(AdminSiteTest, RulePacksPageIsReadOnlyHtml) {
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleUrl gurl("http://example.com/pagespeed_admin/rule_packs?limit=5");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    ssc->AdminPage(false /* global */, gurl, query_params,
                   rewrite_driver()->options(), &fetch, "");
    EXPECT_TRUE(fetch.done());
    EXPECT_EQ(200, fetch.response_headers()->status_code());
    EXPECT_THAT(fetch.response_headers()->Lookup1(HttpAttributes::kContentType),
                ::testing::StartsWith("text/html"));
    EXPECT_NE(GoogleString::npos, body.find("<h1>Rule packs</h1>"));
    EXPECT_NE(GoogleString::npos, body.find("RulePackMode"));
    EXPECT_NE(GoogleString::npos,
              body.find("href=\"https://modpagespeed.com/packs/\""));
    EXPECT_NE(GoogleString::npos, body.find("LogDir is not set"));
  }
  {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    ssc->AdminPage(false /* global */, gurl, query_params,
                   rewrite_driver()->options(), &fetch, "");
    EXPECT_EQ(405, fetch.response_headers()->status_code());
  }
}

TEST_F(AdminSiteTest, RulePacksPageAnswersHead) {
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleUrl gurl("http://example.com/pagespeed_admin/rule_packs");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kHead);
  ssc->AdminPage(false /* global */, gurl, query_params,
                 rewrite_driver()->options(), &fetch, "");
  EXPECT_TRUE(fetch.done());
  EXPECT_EQ(200, fetch.response_headers()->status_code());
}

// The decision log is shared by all server processes: a process that has not
// loaded the pack yet still shows today's rows.
TEST_F(AdminSiteTest, RulePacksPageShowsTheSharedLogBeforeThePackIsLoaded) {
  const std::filesystem::path log_dir =
      std::filesystem::path(GTestTempDir()) / "rule_packs_admin_log";
  const std::string date = RulePackDecisionLog::UtcDate(timer()->NowMs());
  const std::filesystem::path day_dir = log_dir / "packs" / "edge-seo";
  std::filesystem::remove_all(log_dir);
  std::filesystem::create_directories(day_dir);
  {
    std::ofstream out(day_dir / RulePackDecisionLog::FileName(date));
    out << "{\"ts\":" << timer()->NowMs()
        << ",\"pack\":\"edge-seo@0.1.0\",\"sha256\":\"0123456789abcdef\","
           "\"host\":\"example.com\",\"path\":\"/p?run=1\","
           "\"rule\":\"canonical-keep\",\"kind\":\"canonical\","
           "\"mode\":\"report\",\"action\":\"insert\","
           "\"reason\":\"missing\",\"defect\":\"\",\"before\":\"\","
           "\"after\":\"https://example.com/p\"}\n"
        << "{\"ts\":" << timer()->NowMs()
        << ",\"host\":\"other.test\",\"path\":\"/q\","
           "\"rule\":\"canonical-keep\",\"action\":\"insert\"}\n";
  }
  SystemRewriteOptions options("t", thread_system_.get());
  options.set_log_dir(log_dir.string());
  options.set_rule_pack_file("/nonexistent/pack.json");

  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  // A trailing dot and upper case still name the logged (normalized) host.
  GoogleUrl gurl("http://EXAMPLE.com./pagespeed_admin/rule_packs");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  ssc->AdminPage(false /* global */, gurl, query_params, &options, &fetch, "");
  EXPECT_EQ(200, fetch.response_headers()->status_code());
  EXPECT_NE(GoogleString::npos, body.find("not yet loaded in this process"));
  EXPECT_NE(GoogleString::npos, body.find("/p?run=1"));
  EXPECT_NE(GoogleString::npos, body.find("edge-seo@0.1.0"));
  // The vhost shows only its own host's rows.
  EXPECT_EQ(GoogleString::npos, body.find("other.test</td>"));
  EXPECT_NE(GoogleString::npos, body.find("1 matching, newest first"));
}

// Without a loaded pack the page lists at most 8 pack log directories, in
// sorted order.
TEST_F(AdminSiteTest, RulePacksPageCapsTheListedLogDirectories) {
  const std::filesystem::path log_dir =
      std::filesystem::path(GTestTempDir()) / "rule_packs_admin_log_cap";
  const std::string date = RulePackDecisionLog::UtcDate(timer()->NowMs());
  std::filesystem::remove_all(log_dir);
  for (int i = 0; i < 10; ++i) {
    const std::string id = "fixture-" + std::to_string(i);
    const std::filesystem::path day_dir = log_dir / "packs" / id;
    std::filesystem::create_directories(day_dir);
    std::ofstream out(day_dir / RulePackDecisionLog::FileName(date));
    out << "{\"ts\":" << timer()->NowMs() << ",\"pack\":\"" << id
        << "@0.1.0\",\"host\":\"example.com\",\"path\":\"/row-" << id
        << "\",\"rule\":\"r\",\"action\":\"insert\"}\n";
  }
  SystemRewriteOptions options("t", thread_system_.get());
  options.set_log_dir(log_dir.string());
  options.set_rule_pack_file("/nonexistent/pack.json");

  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleUrl gurl("http://example.com/pagespeed_admin/rule_packs");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  ssc->AdminPage(false /* global */, gurl, query_params, &options, &fetch, "");
  EXPECT_EQ(200, fetch.response_headers()->status_code());
  for (int i = 0; i < 8; ++i) {
    EXPECT_NE(GoogleString::npos,
              body.find("/row-fixture-" + std::to_string(i) + "<"))
        << i;
  }
  EXPECT_EQ(GoogleString::npos, body.find("/row-fixture-8<"));
  EXPECT_EQ(GoogleString::npos, body.find("/row-fixture-9<"));
}

namespace {

std::string TestPackJson(const std::string& id, const std::string& site_mode,
                         const std::string& extra_info) {
  return absl::StrCat(R"({"pack":{"id":")", id, R"(","version":"0.1.0")",
                      extra_info,
                      R"(},"sites":[{"host":"example.com","mode":")", site_mode,
                      R"("}],"rules":[{"id":"t","kind":"title",)",
                      R"("enforce":true,"value":{"template":"T"}}]})");
}

}  // namespace

// Several packs on one vhost: the page and the JSON list them in load order
// with state and licence text, ?pack= picks the log tail.
class RulePacksSeveralTest : public AdminSiteTest {
 protected:
  void SetUp() override {
    AdminSiteTest::SetUp();
    dir_ = std::filesystem::path(GTestTempDir()) / "rule_packs_admin_several";
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
    log_dir_ = dir_ / "log";
    store_ = std::make_unique<RulePackStore>(timer(), "1.18.0");
    factory()->set_rule_pack_provider(store_.get());
    ssc_ = static_cast<SystemServerContext*>(server_context_.get());
    ssc_->SetAdminSiteForTesting(std::make_unique<AdminSite>(
        timer(), message_handler(), nullptr /* daemon_reader */));
  }
  void TearDown() override {
    factory()->set_rule_pack_provider(nullptr);
    AdminSiteTest::TearDown();
  }

  std::string WriteFile(const std::string& name, const std::string& text) {
    const std::string path = (dir_ / name).string();
    std::ofstream(path) << text;
    return path;
  }

  void Load(const std::string& path) {
    RulePackProvider::LoadEvent event;
    RulePackProvider::SignatureEvent signature;
    store_->Get(path, pagespeed::packs::PackTrust(), message_handler(), &event,
                &signature);
  }

  void WriteLog(const std::string& id, const std::string& path) {
    const std::filesystem::path day_dir = log_dir_ / "packs" / id;
    std::filesystem::create_directories(day_dir);
    // Binary, as the log itself is written: a line ends in "\n" on Windows too.
    std::ofstream out(
        day_dir / RulePackDecisionLog::FileName(
                      RulePackDecisionLog::UtcDate(timer()->NowMs())),
        std::ios::app | std::ios::binary);
    out << "{\"ts\":" << timer()->NowMs() << ",\"pack\":\"" << id
        << "@0.1.0\",\"host\":\"example.com\",\"path\":\"" << path
        << "\",\"rule\":\"t\",\"action\":\"insert\"}\n";
  }

  // The body of the page at `query` for a vhost with `files`.
  std::string Get(const std::vector<std::string>& files,
                  const std::string& query, std::string* content_type) {
    SystemRewriteOptions options("t", thread_system_.get());
    options.set_log_dir(log_dir_.string());
    options.set_rule_pack_mode(RewriteOptions::kRulePackModeEnforce);
    GoogleString msg;
    for (const std::string& file : files) {
      EXPECT_TRUE(options.AddRulePackFile(file, &msg)) << msg;
    }
    GoogleUrl gurl("http://example.com/pagespeed_admin/rule_packs?" + query);
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    ssc_->AdminPage(false /* global */, gurl, query_params, &options, &fetch,
                    "");
    EXPECT_EQ(200, fetch.response_headers()->status_code());
    if (content_type != nullptr) {
      *content_type = std::string(
          fetch.response_headers()->Lookup1(HttpAttributes::kContentType));
    }
    return body;
  }

  std::filesystem::path dir_, log_dir_;
  std::unique_ptr<RulePackStore> store_;
  SystemServerContext* ssc_ = nullptr;
};

TEST_F(RulePacksSeveralTest, TwoPacksAreListedInOrderWithStateAndLicenseText) {
  const std::string a =
      WriteFile("a.json", TestPackJson("edge-seo", "enforce", ""));
  const std::string b = WriteFile(
      "b.json",
      TestPackJson("fixture-second", "report",
                   R"(,"license":{"entitlement":"second-pack",)"
                   R"("expires":"2027-10-31","terms":"https://e.example/t"})"));
  Load(a);
  Load(b);
  WriteLog("edge-seo", "/from-a");
  WriteLog("fixture-second", "/from-b");

  std::string type;
  const std::string json = Get({a, b}, "json=1", &type);
  EXPECT_EQ("application/json; charset=utf-8", type);
  Json::Value root;
  Json::CharReaderBuilder builder;
  std::string errors;
  std::istringstream in(json);
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  EXPECT_EQ(1, root["schema"].asInt());
  EXPECT_EQ("vhost", root["scope"].asString());
  EXPECT_TRUE(root["configuration"]["filter_enabled"].isBool());
  EXPECT_EQ("enforce", root["configuration"]["rule_pack_mode"].asString());
  EXPECT_FALSE(root["configuration"]["rule_pack_require_signed"].asBool());
  ASSERT_EQ(2u, root["configuration"]["rule_pack_files"].size());
  EXPECT_EQ(a, root["configuration"]["rule_pack_files"][0].asString());
  ASSERT_EQ(2u, root["packs"].size());
  EXPECT_EQ(0, root["packs"][0]["position"].asInt());
  EXPECT_EQ("edge-seo", root["packs"][0]["id"].asString());
  EXPECT_EQ("loaded", root["packs"][0]["state"].asString());
  EXPECT_TRUE(root["packs"][0]["license"].isNull());
  EXPECT_EQ(64u, root["packs"][0]["sha256"].asString().size());
  EXPECT_EQ(1, root["packs"][1]["position"].asInt());
  EXPECT_EQ("fixture-second", root["packs"][1]["id"].asString());
  EXPECT_EQ("second-pack", root["packs"][1]["license"]["label"].asString());
  EXPECT_EQ("2027-10-31", root["packs"][1]["license"]["expires"].asString());
  EXPECT_EQ(b, root["packs"][1]["file"].asString());
  // The title kind runs enforce in the first and report in the second.
  ASSERT_EQ(1u, root["overlap_warnings"].size());
  EXPECT_NE(std::string::npos,
            root["overlap_warnings"][0].asString().find("title owned by "
                                                        "edge-seo (enforce)"));
  EXPECT_TRUE(root["counters"].isObject());
  EXPECT_TRUE(root["counters"].isMember("rule_pack_decisions_claimed"));
  // The default tail is the first pack's.
  EXPECT_EQ("edge-seo", root["decisions"]["pack"].asString());
  ASSERT_EQ(1u, root["decisions"]["rows"].size());
  EXPECT_EQ("/from-a", root["decisions"]["rows"][0]["path"].asString());

  const std::string second = Get({a, b}, "json=1&pack=fixture-second", nullptr);
  EXPECT_NE(std::string::npos, second.find("\"path\":\"/from-b\""));
  EXPECT_EQ(std::string::npos, second.find("/from-a"));

  const std::string html = Get({a, b}, "", &type);
  EXPECT_EQ("text/html; charset=utf-8", type);
  EXPECT_LT(html.find(">edge-seo<"), html.find(">fixture-second<"));
  EXPECT_NE(std::string::npos,
            html.find("second-pack, expires 2027-10-31, https://e.example/t"));
  EXPECT_NE(std::string::npos, html.find("/from-a"));
  EXPECT_EQ(std::string::npos, html.find(">/from-b<"));
  const std::string html_b = Get({a, b}, "pack=fixture-second", nullptr);
  EXPECT_NE(std::string::npos, html_b.find(">/from-b<"));
}

TEST_F(RulePacksSeveralTest, ADuplicateIdAndAMissingFileAreStates) {
  const std::string a =
      WriteFile("a.json", TestPackJson("edge-seo", "enforce", ""));
  const std::string dup =
      WriteFile("dup.json", TestPackJson("edge-seo", "report", ""));
  const std::string gone = (dir_ / "gone.json").string();
  Load(a);
  Load(dup);
  const std::string json = Get({a, dup, gone}, "json=1", nullptr);
  Json::Value root;
  std::istringstream in(json);
  Json::CharReaderBuilder builder;
  std::string errors;
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  ASSERT_EQ(3u, root["packs"].size());
  EXPECT_EQ("loaded", root["packs"][0]["state"].asString());
  // dup.json holds a pack with the id of the first: it is not used, and so
  // takes no part in the overlap check. A file not looked at yet in this
  // process has the state none.
  EXPECT_EQ("duplicate-id", root["packs"][1]["state"].asString());
  EXPECT_EQ("edge-seo", root["packs"][1]["id"].asString());
  EXPECT_EQ("none", root["packs"][2]["state"].asString());
  EXPECT_TRUE(root["packs"][2]["id"].isNull());
  EXPECT_EQ(0u, root["overlap_warnings"].size());
}

TEST_F(RulePacksSeveralTest, TheRawFormOfOnePackIsTheLoggedLinesOnly) {
  const std::string a =
      WriteFile("a.json", TestPackJson("edge-seo", "enforce", ""));
  Load(a);
  WriteLog("edge-seo", "/one");
  WriteLog("edge-seo", "/two");
  std::string type;
  const std::string raw = Get({a}, "raw=1", &type);
  EXPECT_EQ("text/plain; charset=utf-8", type);
  const std::string now = std::to_string(timer()->NowMs());
  const std::string line = "{\"ts\":" + now +
                           ",\"pack\":\"edge-seo@0.1.0\",\"host\":"
                           "\"example.com\",\"path\":\"/";
  EXPECT_EQ(line + "two\",\"rule\":\"t\",\"action\":\"insert\"}\n" + line +
                "one\",\"rule\":\"t\",\"action\":\"insert\"}\n",
            raw);
  // ?raw=1 wins over ?json=1.
  EXPECT_EQ(raw, Get({a}, "raw=1&json=1", nullptr));
}

// The whole-server page lists the packs of every virtual host and reads their
// decision logs, though the server-wide scope configures no pack itself.
TEST_F(RulePacksSeveralTest, TheWholeServerPageListsThePacksOfEveryVhost) {
  const std::string a =
      WriteFile("a.json", TestPackJson("edge-seo", "enforce", ""));
  Load(a);
  WriteLog("edge-seo", "/from-vhost");

  auto vhost_options =
      std::make_unique<SystemRewriteOptions>("vhost", thread_system_.get());
  vhost_options->set_log_dir(log_dir_.string());
  GoogleString msg;
  ASSERT_TRUE(vhost_options->AddRulePackFile(a, &msg)) << msg;
  // The factory owns the context once registered and deletes it with itself.
  SystemServerContext* vhost = new SystemServerContextNoProxyHtml(factory());
  vhost->reset_global_options(vhost_options.release());
  vhost->set_statistics(factory()->statistics());
  factory()->InitServerContext(vhost);

  // The server-wide scope: no pack file of its own, the log directory unset.
  SystemRewriteOptions global_options("global", thread_system_.get());
  GoogleUrl gurl("http://example.com/pagespeed_global_admin/rule_packs?json=1");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  ssc_->AdminPage(true /* global */, gurl, query_params, &global_options,
                  &fetch, "");

  Json::Value root;
  Json::CharReaderBuilder builder;
  std::string errors;
  std::istringstream in(body);
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  EXPECT_EQ("global", root["scope"].asString());
  EXPECT_EQ(0u, root["packs"].size());
  ASSERT_EQ(1u, root["vhosts"].size());
  EXPECT_EQ("fake_hostname:80", root["vhosts"][0]["host"].asString());
  ASSERT_EQ(1u, root["vhosts"][0]["packs"].size());
  EXPECT_EQ("loaded", root["vhosts"][0]["packs"][0]["state"].asString());
  EXPECT_EQ("edge-seo", root["vhosts"][0]["packs"][0]["id"].asString());
  EXPECT_EQ("ok", root["decisions"]["status"].asString());
  ASSERT_EQ(1u, root["decisions"]["rows"].size());
  EXPECT_EQ("/from-vhost", root["decisions"]["rows"][0]["path"].asString());
}

// =============================================================================
// savings_by_host: the module's served-bytes counters per virtual host.
// =============================================================================

class SavingsByHostTest : public AdminSiteTest {
 protected:
  void SetUp() override {
    AdminSiteTest::SetUp();
    ssc_ = static_cast<SystemServerContext*>(server_context_.get());
    ssc_->set_use_per_vhost_statistics_for_testing(true);
    ssc_->SetAdminSiteForTesting(std::make_unique<AdminSite>(
        timer(), message_handler(), nullptr /* daemon_reader */));
  }

  // Registers a virtual host with statistics of its own; the factory owns
  // the context, the fixture its statistics. `counts` follow the answer's
  // order: image, css, javascript, original before optimized.
  SystemServerContext* AddHost(StringPiece hostname, int port,
                               const std::vector<int64>& counts) {
    auto stats = std::make_unique<SimpleStats>(thread_system_.get());
    for (const char* name : kNames) stats->AddVariable(name);
    for (size_t i = 0; i < counts.size(); ++i) {
      stats->GetVariable(kNames[i])->Add(counts[i]);
    }
    SystemServerContext* vhost =
        new SystemServerContextNoProxyHtml(factory(), port, hostname);
    vhost->reset_global_options(
        new SystemRewriteOptions(StrCat(hostname), thread_system_.get()));
    vhost->set_statistics(stats.get());
    factory()->InitServerContext(vhost);
    host_stats_.push_back(std::move(stats));
    return vhost;
  }

  Json::Value Fetch(bool is_global, bool public_admin_access) {
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk,
              ssc_->global_system_rewrite_options()->ParseAndSetOptionFromName1(
                  "PublicAdminAccess", public_admin_access ? "on" : "off", &msg,
                  message_handler()));
    SystemRewriteOptions global_options("global", thread_system_.get());
    GoogleUrl gurl(is_global
                       ? "http://example.com/pagespeed_global_admin/"
                         "savings_by_host"
                       : "http://example.com/pagespeed_admin/savings_by_host");
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    ssc_->AdminPage(is_global, gurl, query_params, &global_options, &fetch, "");
    EXPECT_TRUE(fetch.done());
    EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code());
    Json::Value root;
    Json::CharReaderBuilder builder;
    std::string errors;
    std::istringstream in(body);
    EXPECT_TRUE(Json::parseFromStream(builder, in, &root, &errors))
        << errors << ": " << body;
    return root;
  }

  static constexpr const char* kNames[] = {
      "image_served_original_bytes",      "image_served_optimized_bytes",
      "css_served_original_bytes",        "css_served_optimized_bytes",
      "javascript_served_original_bytes", "javascript_served_optimized_bytes",
  };

  SystemServerContext* ssc_ = nullptr;
  std::vector<std::unique_ptr<SimpleStats>> host_stats_;
};

// The cache entry lookup of a server with several hosts.
class LookupByHostTest : public AdminSiteTest {
 protected:
  void SetUp() override {
    AdminSiteTest::SetUp();
    serving_ = AddHost("a.example.com", {80}, false /* combine_css */);
  }

  SystemServerContext* AddHost(StringPiece name, const std::vector<int>& ports,
                               bool combine_css, bool is_main_server = false) {
    SystemServerContext* context =
        new SystemServerContextNoProxyHtml(factory(), 80, "vhost");
    SystemRewriteOptions* options =
        new SystemRewriteOptions("vhost", thread_system_.get());
    options->EnableFilter(RewriteOptions::kRewriteCss);
    if (combine_css) options->EnableFilter(RewriteOptions::kCombineCss);
    // The file system of the tests has a time, 0, for a file that is not there.
    options->set_cache_flush_poll_interval_sec(0);
    context->reset_global_options(options);
    context->set_statistics(factory()->statistics());
    factory()->InitServerContext(context);  // Takes ownership.
    if (!name.empty()) {
      SystemServerContext::ConfiguredSite site;
      site.names.primary = GoogleString(name.data(), name.size());
      site.ports = ports;
      site.is_main_server = is_main_server;
      context->AddConfiguredSite(site);
    }
    return context;
  }

  // The answer of `serving_`'s console, opened on http://a.example.com/.
  GoogleString Lookup(StringPiece url, bool is_global,
                      StringPiece more_params = "", bool is_public = false,
                      bool is_local = false) {
    GoogleUrl gurl("http://a.example.com/pagespeed_global_admin/cache");
    GoogleUrl with_query(StrCat(gurl.Spec(), "?url=",
                                GoogleUrl::EscapeQueryParam(url), more_params));
    QueryParams params;
    params.ParseFromUrl(with_query);
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    admin_site_->PrintCaches(
        is_global, AdminSite::kPageSpeedAdmin, gurl, params,
        serving_->global_system_rewrite_options(), nullptr /* cache_path */,
        &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, http_cache(), lru_cache(),
        page_property_cache(), serving_, is_public, is_local);
    mock_scheduler()->AwaitQuiescence();
    EXPECT_TRUE(fetch.done());
    status_ = fetch.response_headers()->status_code();
    return body;
  }

  // What `context` answers for the URL with its own options.
  GoogleString OwnAnswer(SystemServerContext* context, StringPiece url,
                         StringPiece fragment = "") {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    RewriteOptions* options = context->global_options()->Clone();
    if (!fragment.empty()) {
      options->set_cache_fragment(GoogleString(fragment.data(),
                                               fragment.size()));
    }
    context->ShowCacheHandler(ServerContext::kFormatAsJson, url, "", false,
                              &fetch, options);
    mock_scheduler()->AwaitQuiescence();
    return body;
  }

  // An answer without the site it names.
  static GoogleString WithoutSite(GoogleString body, StringPiece site) {
    EXPECT_EQ(1, GlobalReplaceSubstring(
                     StrCat("\"site\":\"", site, "\","), "", &body))
        << body;
    return body;
  }

  SystemServerContext* serving_ = nullptr;
  int status_ = 0;
};

TEST_F(LookupByHostTest, TheWholeServerUsesTheSettingsOfTheUrlsHost) {
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  const GoogleString url = "http://b.example.com/a.css";
  const GoogleString expected = OwnAnswer(other, url);
  ASSERT_THAT(expected, ::testing::HasSubstr("Metadata cache key:"));
  ASSERT_NE(expected, OwnAnswer(serving_, url)) << "the hosts must differ";

  const GoogleString answer = Lookup(url, true /* is_global */);
  EXPECT_EQ(HttpStatus::kOK, status_);
  EXPECT_EQ(expected, WithoutSite(answer, "b.example.com"));
  EXPECT_EQ(expected,
            WithoutSite(Lookup("http://B.Example.com/a.css", true),
                        "b.example.com"));
  // The serving host, and no request to any site.
  const GoogleString own_url = "http://a.example.com/a.css";
  EXPECT_EQ(OwnAnswer(serving_, own_url),
            WithoutSite(Lookup(own_url, true), "a.example.com"));
  EXPECT_EQ(0, counting_url_async_fetcher()->fetch_start_count());
}

// The keys hold the time of the last flush, and a process reads that for a site
// when the site gets a request.  Here only the console gets one.
TEST_F(LookupByHostTest, ALookupKnowsOfAFlushBeforeTheSiteHasARequest) {
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  SystemRewriteOptions* options = other->global_system_rewrite_options();
  options->ClearSignatureForTesting();
  options->set_file_cache_path("/b_cache");
  options->set_cache_flush_poll_interval_sec(5);
  server_context()->ComputeSignature(options);
  const GoogleString url = "http://b.example.com/a.css";
  const GoogleString before = OwnAnswer(other, url);
  ASSERT_TRUE(file_system()->WriteFile("/b_cache/cache.flush", "",
                                       message_handler()));

  const GoogleString answer =
      WithoutSite(Lookup(url, true /* is_global */), "b.example.com");
  other->FlushCacheIfNecessary();  // As a request of the site does.
  const GoogleString own = OwnAnswer(other, url);
  ASSERT_NE(before, own) << "the flush must change the key";
  EXPECT_EQ(own, answer);
}

// The dump of an entry names the URLs of its inputs, with their queries.
TEST_F(LookupByHostTest, APublicReaderGetsNoDumpOfTheEntry) {
  const GoogleString url = "http://a.example.com/a.css";
  for (const char* more : {"", "&Delete="}) {
    for (const bool is_public : {false, true}) {
      for (const bool is_local : {false, true}) {
        const GoogleString answer =
            Lookup(url, true, more, is_public, is_local);
        if (status_ != HttpStatus::kOK) continue;  // A refused delete.
        EXPECT_THAT(answer, ::testing::HasSubstr("can_revalidate:"));
        EXPECT_EQ(!is_public || is_local,
                  answer.find("partitions") != GoogleString::npos)
            << answer;
      }
    }
  }
}

TEST_F(LookupByHostTest, ASiteOfASharedContextUsesItsOwnFragment) {
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  SystemServerContext::ConfiguredSite site;
  site.names.primary = "shared.example.com";
  site.cache_fragment = "site-of-its-own";
  other->AddConfiguredSite(site);
  const GoogleString url = "http://shared.example.com/a.css";
  EXPECT_EQ(OwnAnswer(other, url, "site-of-its-own"),
            WithoutSite(Lookup(url, true), "shared.example.com"));
}

TEST_F(LookupByHostTest, OfSeveralSitesWithOneNameThePortDecides) {
  AddHost("b.example.com", {80}, false);
  SystemServerContext* second = AddHost("b.example.com", {8080}, true);
  const GoogleString url = "http://b.example.com:8080/a.css";
  const GoogleString expected = OwnAnswer(second, url);
  ASSERT_NE(expected, OwnAnswer(serving_, url));
  EXPECT_EQ(expected, WithoutSite(Lookup(url, true), "b.example.com"));
}

// Apache's main server comes first and has port 0, but it only serves what no
// virtual host does.
TEST_F(LookupByHostTest, AVirtualHostGoesBeforeTheMainServer) {
  SystemServerContext* main_server = AddHost("b.example.com", {0}, false, true);
  SystemServerContext* port80 = AddHost("b.example.com", {80}, true);
  const GoogleString url = "http://b.example.com/a.css";
  const GoogleString other_port = "http://b.example.com:8080/a.css";
  ASSERT_NE(OwnAnswer(port80, url), OwnAnswer(main_server, url));
  EXPECT_EQ(OwnAnswer(port80, url),
            WithoutSite(Lookup(url, true), "b.example.com"));
  // No virtual host listens there, so the main server answers.
  EXPECT_EQ(OwnAnswer(main_server, other_port),
            WithoutSite(Lookup(other_port, true), "b.example.com"));

  // A virtual host on every port goes before the main server, too.
  SystemServerContext* every_port = AddHost("b.example.com", {0}, true);
  EXPECT_EQ(OwnAnswer(every_port, other_port),
            WithoutSite(Lookup(other_port, true), "b.example.com"));
}

TEST_F(LookupByHostTest, AStatedPortGoesBeforeEveryPort) {
  AddHost("b.example.com", {0}, false);
  SystemServerContext* second = AddHost("b.example.com", {80}, true);
  const GoogleString url = "http://b.example.com/a.css";
  EXPECT_EQ(OwnAnswer(second, url),
            WithoutSite(Lookup(url, true), "b.example.com"));
}

TEST_F(LookupByHostTest, ADeleteAsksTheVirtualHostNotTheMainServer) {
  SystemServerContext* main_server = AddHost("b.example.com", {0}, false, true);
  AddHost("b.example.com", {80}, true);
  for (SystemServerContext* context : {serving_, main_server}) {
    context->global_options()->ClearSignatureForTesting();
    context->global_system_rewrite_options()->set_enable_cache_purge(true);
    server_context()->ComputeSignature(context->global_options());
  }
  Lookup("http://b.example.com/a.css", true, "&Delete");
  EXPECT_EQ(HttpStatus::kForbidden, status_);
}

// Two sites with one name and port, on different addresses: only the web server
// knows which of them a request is for.
TEST_F(LookupByHostTest, TheOwnHostStaysWithTheSiteOfTheRequest) {
  SystemServerContext* first = serving_;
  serving_ = AddHost("a.example.com", {80}, true);
  const GoogleString url = "http://a.example.com/a.css";
  ASSERT_NE(OwnAnswer(first, url), OwnAnswer(serving_, url));
  EXPECT_EQ(OwnAnswer(serving_, url),
            WithoutSite(Lookup(url, true), "a.example.com"));

  // Only the site of the request allows this.
  serving_->global_options()->ClearSignatureForTesting();
  serving_->global_system_rewrite_options()->set_enable_cache_purge(true);
  server_context()->ComputeSignature(serving_->global_options());
  Lookup(url, true, "&Delete");
  EXPECT_NE(HttpStatus::kForbidden, status_);
}

// The proxy speaks https, the virtual host only listens on port 80.
TEST_F(LookupByHostTest, TheOwnHostBehindATlsProxyIsNotTheMainServer) {
  mock_url_fetcher()->set_fetcher_supports_https(true);
  SystemServerContext* main_server = AddHost("a.example.com", {0}, false, true);
  serving_ = AddHost("a.example.com", {80}, true);
  const GoogleString url = "https://a.example.com/a.css";
  ASSERT_THAT(OwnAnswer(serving_, url),
              ::testing::HasSubstr("Metadata cache key:"));
  ASSERT_NE(OwnAnswer(main_server, url), OwnAnswer(serving_, url));
  EXPECT_EQ(OwnAnswer(serving_, url),
            WithoutSite(Lookup(url, true), "a.example.com"));

  serving_->global_options()->ClearSignatureForTesting();
  serving_->global_system_rewrite_options()->set_enable_cache_purge(true);
  server_context()->ComputeSignature(serving_->global_options());
  Lookup(url, true, "&Delete");
  EXPECT_NE(HttpStatus::kForbidden, status_);
}

// The Host header alone makes no site the owner of a name.
TEST_F(LookupByHostTest, ASiteThatDoesNotStateTheNameIsNotItsOwner) {
  SystemServerContext* owner = serving_;
  serving_ = AddHost("other.example.com", {80}, true);
  const GoogleString url = "http://a.example.com/a.css";
  ASSERT_NE(OwnAnswer(owner, url), OwnAnswer(serving_, url));
  EXPECT_EQ(OwnAnswer(owner, url),
            WithoutSite(Lookup(url, true), "a.example.com"));
}

TEST_F(LookupByHostTest, AHostThatIsNotConfiguredIsRefused) {
  AddHost("b.example.com", {80}, true);
  AddHost("*.wild.example.com", {80}, true);
  AddHost("_", {80}, true);
  for (const char* url :
       {"http://c.example.com/a.css", "http://sub.b.example.com/a.css",
        "http://www.wild.example.com/a.css", "http://127.0.0.1/a.css",
        "http://b.example.com./a.css"}) {
    const GoogleString body = Lookup(url, true);
    EXPECT_EQ(HttpStatus::kNotFound, status_) << url;
    EXPECT_THAT(body, ::testing::HasSubstr(
                          "\"reason\":\"host_not_configured\""));
    EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("cache key")));
  }
  EXPECT_EQ(0, counting_url_async_fetcher()->fetch_start_count());
}

TEST_F(LookupByHostTest, APerHostConsoleStaysWithItsOwnHost) {
  AddHost("b.example.com", {80}, true);
  const GoogleString body =
      Lookup("http://b.example.com/a.css", false /* is_global */);
  EXPECT_EQ(HttpStatus::kForbidden, status_);
  EXPECT_THAT(body, ::testing::HasSubstr("URL belongs to another host"));
  // Not even whether a host is configured.
  EXPECT_EQ(body, Lookup("http://c.example.com/a.css", false));
  EXPECT_EQ(HttpStatus::kForbidden, status_);
  const GoogleString own = Lookup("http://a.example.com/a.css", false);
  EXPECT_EQ(HttpStatus::kOK, status_);
  EXPECT_THAT(own, ::testing::Not(::testing::HasSubstr("\"site\"")));
}

TEST_F(LookupByHostTest, AnUnpluggedSiteIsNotLookedUp) {
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  other->global_options()->ClearSignatureForTesting();
  other->global_options()->set_enabled(RewriteOptions::kEnabledUnplugged);
  server_context()->ComputeSignature(other->global_options());
  EXPECT_THAT(Lookup("http://b.example.com/a.css", true),
              ::testing::HasSubstr("\"reason\":\"site_not_active\""));
  EXPECT_EQ(HttpStatus::kNotFound, status_);
}

TEST_F(LookupByHostTest, ADeleteNeedsThePermissionOfTheUrlsSite) {
  serving_->global_options()->ClearSignatureForTesting();
  serving_->global_system_rewrite_options()->set_enable_cache_purge(true);
  server_context()->ComputeSignature(serving_->global_options());
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  const GoogleString url = "http://b.example.com/a.css";
  Lookup(url, true, "&Delete");
  EXPECT_EQ(HttpStatus::kForbidden, status_);
  other->global_options()->ClearSignatureForTesting();
  other->global_system_rewrite_options()->set_enable_cache_purge(true);
  server_context()->ComputeSignature(other->global_options());
  Lookup(url, true, "&Delete");
  EXPECT_EQ(HttpStatus::kOK, status_);
}

TEST_F(LookupByHostTest, APublicConsoleNamesTheSiteToo) {
  AddHost("b.example.com", {80}, true);
  EXPECT_THAT(Lookup("http://b.example.com/a.css", true, "", true),
              ::testing::HasSubstr("\"site\":\"b.example.com\""));
}

// The only site of a server, without an exact name: every host is its own.
class LookupOnAnUnnamedServerTest : public LookupByHostTest {
 protected:
  void SetUp() override {
    AdminSiteTest::SetUp();
    serving_ = AddHost("_", {80}, false);
  }
};

TEST_F(LookupOnAnUnnamedServerTest, TheOnlySiteAnswersForEveryHost) {
  const GoogleString url = "http://any.example.com/a.css";
  EXPECT_EQ(OwnAnswer(serving_, url), WithoutSite(Lookup(url, true), ""));
  EXPECT_EQ(HttpStatus::kOK, status_);
  // With a second site the URL could be of either.
  AddHost("", {}, true);
  Lookup(url, true);
  EXPECT_EQ(HttpStatus::kNotFound, status_);
}

TEST_F(SavingsByHostTest, WithoutPerHostStatisticsTheAnswerSaysSo) {
  ssc_->set_use_per_vhost_statistics_for_testing(false);
  AddHost("a.example.com", 80, {100, 10});
  Json::Value root = Fetch(true /* global */, false);
  EXPECT_FALSE(root["per_host"].asBool());
  EXPECT_EQ(1u, root.size()) << "no empty data beside per_host:false";
}

TEST_F(SavingsByHostTest, APortWithoutHostNamesAnswersNotPerHost) {
  // nginx: one context per server block, each named "dummy_hostname" with a
  // negative counter for a port; Envoy: one context named ("", -1).
  static_cast<SystemServerContextNoProxyHtml*>(ssc_)->set_names_hosts(false);
  AddHost("dummy_hostname", -1, {100, 10});
  AddHost("dummy_hostname", -2, {50, 5});
  AddHost("", -1, {20, 2});
  for (bool public_admin_access : {false, true}) {
    Json::Value root = Fetch(true /* global */, public_admin_access);
    EXPECT_FALSE(root["per_host"].asBool());
    EXPECT_EQ(1u, root.size()) << "no placeholder rows beside per_host:false";
  }
}

TEST_F(SavingsByHostTest, TheWholeServerListsEveryHostLargestFirst) {
  AddHost("small.example.com", 80, {0, 0, 300, 200, 50, 40});
  AddHost("big.example.com", 0, {1000, 100, 10, 5, 20, 15});
  Json::Value root = Fetch(true /* global */, false);
  EXPECT_TRUE(root["per_host"].asBool());
  EXPECT_EQ("global", root["scope"].asString());
  EXPECT_EQ(AdminSite::kSavingsByHostLimit, root["limit"].asInt());
  ASSERT_EQ(2u, root["hosts"].size());
  const Json::Value& big = root["hosts"][0];
  EXPECT_EQ("big.example.com", big["host"].asString()) << "port 0 not shown";
  EXPECT_EQ(1000, big["image_served_original_bytes"].asInt64());
  EXPECT_EQ(100, big["image_served_optimized_bytes"].asInt64());
  EXPECT_EQ(10, big["css_served_original_bytes"].asInt64());
  EXPECT_EQ(5, big["css_served_optimized_bytes"].asInt64());
  EXPECT_EQ(20, big["javascript_served_original_bytes"].asInt64());
  EXPECT_EQ(15, big["javascript_served_optimized_bytes"].asInt64());
  const Json::Value& small = root["hosts"][1];
  EXPECT_EQ("small.example.com:80", small["host"].asString());
  EXPECT_EQ(300, small["css_served_original_bytes"].asInt64());
  EXPECT_EQ(40, small["javascript_served_optimized_bytes"].asInt64());
  EXPECT_EQ(0, root["other"]["hosts"].asInt());
  EXPECT_EQ(0, root["other"]["image_served_original_bytes"].asInt64());
}

TEST_F(SavingsByHostTest, PastTheLimitTheSmallestHostsAreFoldedIntoOther) {
  const int hosts = AdminSite::kSavingsByHostLimit + 3;
  for (int i = 0; i < hosts; ++i) {
    // Host i has i+1 original image bytes, so host 0, 1 and 2 are smallest.
    AddHost(StrCat("h", IntegerToString(i), ".example.com"), 80,
            {i + 1, 1, 0, 0, 2, 1});
  }
  Json::Value root = Fetch(true /* global */, false);
  ASSERT_EQ(static_cast<Json::ArrayIndex>(AdminSite::kSavingsByHostLimit),
            root["hosts"].size());
  EXPECT_EQ(StrCat("h", IntegerToString(hosts - 1), ".example.com:80"),
            root["hosts"][0]["host"].asString());
  const Json::Value& other = root["other"];
  EXPECT_EQ(3, other["hosts"].asInt());
  EXPECT_EQ(1 + 2 + 3, other["image_served_original_bytes"].asInt64());
  EXPECT_EQ(3, other["image_served_optimized_bytes"].asInt64());
  EXPECT_EQ(6, other["javascript_served_original_bytes"].asInt64());
  EXPECT_EQ(3, other["javascript_served_optimized_bytes"].asInt64());
}

TEST_F(SavingsByHostTest, APublicConsoleMasksAnInternalHost) {
  AddHost("fake_hostname", 8080, {10, 5});
  AddHost("www.example.com", 80, {5, 1});
  Json::Value open = Fetch(true /* global */, true /* public */);
  ASSERT_EQ(2u, open["hosts"].size());
  EXPECT_EQ("[internal address]", open["hosts"][0]["host"].asString());
  EXPECT_EQ("www.example.com:80", open["hosts"][1]["host"].asString());
  Json::Value restricted = Fetch(true /* global */, false);
  EXPECT_EQ("fake_hostname:8080", restricted["hosts"][0]["host"].asString());
}

TEST_F(SavingsByHostTest, HostsMaskedToOneNameAreAddedTogether) {
  AddHost("cache-a", 80, {10, 5});
  AddHost("cache-b", 80, {7, 2});
  Json::Value root = Fetch(true /* global */, true /* public */);
  ASSERT_EQ(1u, root["hosts"].size());
  EXPECT_EQ(17, root["hosts"][0]["image_served_original_bytes"].asInt64());
  EXPECT_EQ(7, root["hosts"][0]["image_served_optimized_bytes"].asInt64());
}

TEST_F(SavingsByHostTest, AHostOnTheWholeServerStatisticsAndARepeatAreLeftOut) {
  AddHost("a.example.com", 80, {10, 5});
  // The same host:port again: one statistics segment, read once.
  AddHost("a.example.com", 80, {10, 5});
  // A host without statistics of its own reads the whole server's.
  SystemServerContext* shared = AddHost("b.example.com", 80, {});
  shared->set_statistics(factory()->statistics());
  Json::Value root = Fetch(true /* global */, false);
  ASSERT_EQ(1u, root["hosts"].size());
  EXPECT_EQ("a.example.com:80", root["hosts"][0]["host"].asString());
  EXPECT_EQ(10, root["hosts"][0]["image_served_original_bytes"].asInt64());
}

TEST_F(SavingsByHostTest, AHostThatSentNothingIsNotListed) {
  AddHost("served.example.com", 80, {10, 5});
  AddHost("idle.example.com", 80, {0, 0, 0, 0, 0, 0});
  AddHost("staging.example.com", 80, {});
  for (bool public_admin_access : {false, true}) {
    Json::Value root = Fetch(true /* global */, public_admin_access);
    ASSERT_EQ(1u, root["hosts"].size());
    EXPECT_EQ("served.example.com:80", root["hosts"][0]["host"].asString());
    EXPECT_EQ(0, root["other"]["hosts"].asInt());
  }
}

TEST_F(SavingsByHostTest, APerHostConsoleGetsOnlyItsOwnRow) {
  AddHost("other.example.com", 80, {999, 1});
  auto own = std::make_unique<SimpleStats>(thread_system_.get());
  for (const char* name : kNames) own->AddVariable(name);
  own->GetVariable("css_served_original_bytes")->Add(42);
  ssc_->set_statistics(own.get());
  Json::Value root = Fetch(false /* global */, false);
  EXPECT_EQ("vhost", root["scope"].asString());
  ASSERT_EQ(1u, root["hosts"].size());
  EXPECT_EQ("fake_hostname:80", root["hosts"][0]["host"].asString());
  EXPECT_EQ(42, root["hosts"][0]["css_served_original_bytes"].asInt64());
  ssc_->set_statistics(factory()->statistics());
}

// =============================================================================
// ?format=prometheus on the statistics pages.
// =============================================================================

class PrometheusPageTest : public SavingsByHostTest {
 protected:
  struct Answer {
    int status = 0;
    GoogleString content_type;
    GoogleString body;
  };

  void SetOption(StringPiece name, StringPiece value) {
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk,
              ssc_->global_system_rewrite_options()->ParseAndSetOptionFromName1(
                  name, value, &msg, message_handler()));
  }

  // The statistics page below the admin path, or the statistics handler.
  Answer Get(bool is_global, bool admin, StringPiece query) {
    SystemRewriteOptions options("global", thread_system_.get());
    GoogleUrl gurl(StrCat("http://example.com/",
                          admin ? "pagespeed_admin/statistics"
                                : "pagespeed_statistics",
                          query));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    if (admin) {
      ssc_->AdminPage(is_global, gurl, query_params, &options, &fetch, "");
    } else {
      ssc_->StatisticsPage(is_global, query_params, &options, &fetch);
    }
    EXPECT_TRUE(fetch.done());
    answer.status = fetch.response_headers()->status_code();
    const char* type =
        fetch.response_headers()->Lookup1(HttpAttributes::kContentType);
    answer.content_type = type == nullptr ? "" : type;
    EXPECT_TRUE(fetch.response_headers()->HasValue(
        HttpAttributes::kCacheControl, "no-store"));
    EXPECT_TRUE(fetch.response_headers()->HasValue(
        HttpAttributes::kCacheControl, "private"));
    return answer;
  }

  GoogleString Metrics() {
    return Get(true /* global */, false, "?format=prometheus").body;
  }

  static GoogleString HostLine(StringPiece host, int64 original_bytes) {
    return StrCat("pagespeed_module_host_original_bytes_served_total{host=\"",
                  host, "\"} ", Integer64ToString(original_bytes), "\n");
  }
};

TEST_F(PrometheusPageTest, BothStatisticsPagesAnswerInTheTextFormat) {
  for (bool admin : {false, true}) {
    Answer answer = Get(true /* global */, admin, "?format=prometheus");
    EXPECT_EQ(HttpStatus::kOK, answer.status);
    EXPECT_EQ("text/plain; version=0.0.4; charset=utf-8", answer.content_type);
    EXPECT_THAT(answer.body, ::testing::StartsWith("# HELP pagespeed_module_"));
    EXPECT_THAT(answer.body, ::testing::HasSubstr("scope=\"server\"} 1\n"));
  }
}

TEST_F(PrometheusPageTest, AnyOtherFormatIsTheJsonOfBefore) {
  for (bool admin : {false, true}) {
    for (const char* query : {"", "?format=json", "?format=", "?format"}) {
      Answer answer = Get(true /* global */, admin, query);
      EXPECT_EQ(HttpStatus::kOK, answer.status);
      EXPECT_EQ("application/json", answer.content_type) << query;
      EXPECT_THAT(answer.body, ::testing::StartsWith("{\"variables\"")) << query;
    }
  }
}

TEST_F(PrometheusPageTest, NotFoundWhileTheSitesStatisticsAreOff) {
  SetOption("Statistics", "off");
  for (bool admin : {false, true}) {
    Answer answer = Get(false /* site */, admin, "?format=prometheus");
    EXPECT_EQ(HttpStatus::kNotFound, answer.status);
    EXPECT_EQ("text/plain; charset=utf-8", answer.content_type);
    EXPECT_THAT(answer.body, ::testing::Not(::testing::HasSubstr("# TYPE")));
  }
}

// Statistics on for the server and off in the virtual host that a scrape
// reaches: the global page shows the whole server, as its JSON does.
TEST_F(PrometheusPageTest, TheGlobalPageDoesNotAskTheSiteThatAnswers) {
  SetOption("Statistics", "off");
  for (bool admin : {false, true}) {
    EXPECT_EQ(HttpStatus::kOK, Get(true /* global */, admin, "").status);
    Answer answer = Get(true /* global */, admin, "?format=prometheus");
    EXPECT_EQ(HttpStatus::kOK, answer.status);
    EXPECT_THAT(answer.body, ::testing::HasSubstr("# TYPE"));
  }
  // Without statistics per site a site's page shows the whole server too.
  ssc_->set_use_per_vhost_statistics_for_testing(false);
  EXPECT_EQ(HttpStatus::kOK,
            Get(false /* site */, false, "?format=prometheus").status);
}

TEST_F(PrometheusPageTest, NotFoundWhenNoSiteHasStatistics) {
  Statistics* statistics = factory()->statistics();
  NullStatistics none;
  factory()->SetStatistics(&none);
  const int global = Get(true, false, "?format=prometheus").status;
  const int site = Get(false, false, "?format=prometheus").status;
  factory()->SetStatistics(statistics);
  EXPECT_EQ(HttpStatus::kNotFound, global);
  EXPECT_EQ(HttpStatus::kNotFound, site);
}

TEST_F(PrometheusPageTest, ASitePageShowsTheSitesOwnCountersAndHostOnly) {
  AddHost("other.example.com", 80, {999, 1});
  auto own = std::make_unique<SimpleStats>(thread_system_.get());
  for (const char* name : kNames) own->AddVariable(name);
  own->GetVariable("css_served_original_bytes")->Add(42);
  ssc_->set_statistics(own.get());
  const GoogleString body =
      Get(false /* site */, false, "?format=prometheus").body;
  ssc_->set_statistics(factory()->statistics());
  EXPECT_THAT(body, ::testing::HasSubstr("scope=\"site\"} 1\n"));
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "original_bytes_served_total{type=\"css\"} 42\n"));
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("fake_hostname", 42)));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("other.example.com")));
}

TEST_F(PrometheusPageTest, PortsOfOneHostAreOneRow) {
  AddHost("WWW.example.com", 80, {100, 10});
  AddHost("www.example.com", 443, {50, 5, 7, 6});
  const GoogleString body = Metrics();
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("www.example.com", 157)));
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "pagespeed_module_host_optimized_bytes_served_total"
                        "{host=\"www.example.com\"} 21\n"));
}

TEST_F(PrometheusPageTest, TheNamedHostsFollowTheConfigurationNotTraffic) {
  const int hosts = kPrometheusHostLimit + 2;
  for (int i = 0; i < hosts; ++i) {
    AddHost(StrCat("h", IntegerToString(i), ".example.com"), 80, {1, 1});
  }
  const GoogleString last =
      StrCat("h", IntegerToString(hosts - 1), ".example.com");
  GoogleString body = Metrics();
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("h0.example.com", 1)));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr(last)));
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("(other)", 2)));
  // The last host becomes the busiest: it stays where it was, so that no
  // series goes down.
  host_stats_.back()->GetVariable(kNames[0])->Add(1000000);
  body = Metrics();
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("h0.example.com", 1)));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr(last)));
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("(other)", 1000002)));
}

TEST_F(PrometheusPageTest, NoHostNamesWithoutThemOrWithoutTraffic) {
  AddHost("idle.example.com", 80, {});
  EXPECT_THAT(Metrics(), ::testing::Not(::testing::HasSubstr("host=")));
  AddHost("a.example.com", 80, {10, 5});
  EXPECT_THAT(Metrics(), ::testing::HasSubstr("host=\"a.example.com\""));
  static_cast<SystemServerContextNoProxyHtml*>(ssc_)->set_names_hosts(false);
  EXPECT_THAT(Metrics(), ::testing::Not(::testing::HasSubstr("host=")));
}

// Also on a public console, whose page anyone can read.  No URL of a request
// is on the page.
TEST_F(PrometheusPageTest, RefusedPurgesAreCountedWithoutTheirUrl) {
  SetOption("PublicAdminAccess", "on");
  SetOption("BlockPurges", "all");
  EXPECT_THAT(Metrics(), ::testing::HasSubstr(
                             "pagespeed_module_purges_refused_total 0\n"));

  GoogleString refusal;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &refusal);
  ssc_->PurgeMethodRequest("http://example.com/x.css?token=secret", nullptr,
                           &fetch);
  EXPECT_EQ(HttpStatus::kForbidden, fetch.response_headers()->status_code());

  const GoogleString body = Metrics();
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "pagespeed_module_purges_refused_total 1\n"));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("x.css")));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("token")));
}

TEST_F(PrometheusPageTest, APublicPageMasksInternalHosts) {
  AddHost("cache-a", 80, {10, 5});
  AddHost("cache-b", 8080, {7, 2});
  SetOption("PublicAdminAccess", "on");
  const GoogleString body = Metrics();
  EXPECT_THAT(body, ::testing::HasSubstr(HostLine("[internal address]", 17)));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("cache-a")));
}

// =============================================================================
// Message templates.  The admin console implements the same rules in
// TypeScript; both test suites read testdata/message_templates.tsv.
// =============================================================================

// "Wed Jan 01 00:00:00 2014" -- the time MockMessageHandler writes -- in ms.
constexpr int64 kMockMessageTimeMs = 1388534400000LL;

struct TemplateCase {
  GoogleString line;
  GoogleString expected;
};

// Rows of the shared fixture: '#' lines and blank lines are skipped; a row is
// split at its first TAB; a trailing CR (a CRLF checkout) is dropped.
std::vector<TemplateCase> ReadTemplateFixture() {
  std::vector<TemplateCase> cases;
  std::ifstream in(StrCat(GTestSrcDir(),
                          "/test/pagespeed/system/testdata/"
                          "message_templates.tsv"),
                   std::ios::binary);
  std::string row;
  while (std::getline(in, row)) {
    if (!row.empty() && row.back() == '\r') row.pop_back();
    if (row.empty() || row[0] == '#') continue;
    const size_t tab = row.find('\t');
    if (tab == std::string::npos) {
      ADD_FAILURE() << "fixture row without a TAB: " << row;
      continue;
    }
    cases.push_back({row.substr(0, tab), row.substr(tab + 1)});
  }
  return cases;
}

TEST(MessageTemplateTest, SharedFixture) {
  const std::vector<TemplateCase> cases = ReadTemplateFixture();
  ASSERT_EQ(17u, cases.size()) << "fixture missing or changed size";
  for (const TemplateCase& c : cases) {
    EXPECT_EQ(c.expected, MessageTemplate(MessageLineBody(c.line)))
        << "line: " << c.line;
  }
}

TEST(MessageTemplateTest, NumbersUrlsAndIds) {
  EXPECT_EQ("took N ms", MessageTemplate("took 250 ms"));
  EXPECT_EQ("vN.N.N", MessageTemplate("v1.16.0"));
  EXPECT_EQ("Nms", MessageTemplate("250ms"));
  EXPECT_EQ("see URL", MessageTemplate("see https://a.test/x?y=1"));
  EXPECT_EQ("see URL", MessageTemplate("see HTTP://A.TEST/"));
  EXPECT_EQ("'URL'", MessageTemplate("'http://a.test/b'"));
  EXPECT_EQ("<URL>", MessageTemplate("<http://a.test/b>"));
  EXPECT_EQ("id ID", MessageTemplate("id ecb2343a75c6a0b7"));
  EXPECT_EQ("id ID", MessageTemplate("id 0x1F"));
  // Digits only: a number, not an identifier.
  EXPECT_EQ("id N", MessageTemplate("id 12345678"));
  // Hex letters only: an ordinary word.
  EXPECT_EQ("deadbeef", MessageTemplate("deadbeef"));
  // Seven characters: too short for an identifier.
  EXPECT_EQ("abcNdef", MessageTemplate("abc1def"));
  // "0x" without hex digits after it is not an identifier.
  EXPECT_EQ("Nx", MessageTemplate("0x"));
  EXPECT_EQ("NXNG", MessageTemplate("0X1G"));
  // A scheme inside a word is not a URL; other schemes are not URLs.
  EXPECT_EQ("xhttp://a", MessageTemplate("xhttp://a"));
  EXPECT_EQ("ftp://host/N", MessageTemplate("ftp://host/7"));
}

TEST(MessageTemplateTest, WhitespaceAndNonAsciiBytes) {
  EXPECT_EQ("done", MessageTemplate("done  \t\r"));
  EXPECT_EQ("", MessageTemplate(""));
  EXPECT_EQ("  lead", MessageTemplate("  lead"));
  // Non-ASCII bytes are copied; only ASCII digits count as digits.
  EXPECT_EQ(
      "Gr\xC3\xB6\xC3\x9F"
      "e N",
      MessageTemplate("Gr\xC3\xB6\xC3\x9F"
                      "e 42"));
}

TEST(MessageTemplateTest, MessageLineBodyStripsTheHeader) {
  EXPECT_EQ(
      "hello",
      MessageLineBody("[Fri, 02 Oct 2026 10:25:51 GMT] [Warning] [531] hello"));
  EXPECT_EQ("hello",
            MessageLineBody("[Wed Jan 01 00:00:00 2014] [Info] [00000] hello"));
  EXPECT_EQ("parse", MessageLineBody("[Fri, 02 Oct 2026 10:25:51 GMT] [Error] "
                                     "[7] [a/b.cc:12] parse"));
  // Without a pid group only the time and the level go.
  EXPECT_EQ("x", MessageLineBody("[Fri, 02 Oct 2026 10:25:51 GMT] [Info] x"));
  // A pid group that is not digits stays, and so does what follows it.
  EXPECT_EQ("[abc] [a.cc:1] x", MessageLineBody("[t] [Info] [abc] [a.cc:1] x"));
  // A continuation line, or an unknown level, is not a header.
  EXPECT_EQ("  at frame 2", MessageLineBody("  at frame 2"));
  EXPECT_EQ("[t] [Notice] [1] x", MessageLineBody("[t] [Notice] [1] x"));
  // A group must be followed by a space to count.
  EXPECT_EQ("[t][Info] x", MessageLineBody("[t][Info] x"));
}

TEST(MessageTemplateTest, MessageLineTimeMsParsesTheHeaderOnly) {
  EXPECT_EQ(1790936751000LL,
            MessageLineTimeMs(
                "[Fri, 02 Oct 2026 10:25:51 GMT] [Warning] [531] hello"));
  EXPECT_EQ(kMockMessageTimeMs,
            MessageLineTimeMs("[Wed Jan 01 00:00:00 2014] [Info] [00000] hi"));
  EXPECT_EQ(-1, MessageLineTimeMs("  at frame 2"));
  EXPECT_EQ(-1, MessageLineTimeMs("[not a time] [Info] [1] x"));
  EXPECT_EQ(-1, MessageLineTimeMs(""));
}

// =============================================================================
// message_history?grouped=1
// =============================================================================

class AdminSiteGroupedMessagesTest : public AdminSiteTest {
 protected:
  struct Answer {
    int status = 0;
    GoogleString body;
    GoogleString allow;
    GoogleString cache_control;
    GoogleString content_type;
  };

  // Calls the message-history handler with `query` (e.g. "grouped=1").
  Answer Ask(StringPiece query,
             RequestHeaders::Method method = RequestHeaders::kGet) {
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    fetch.request_headers()->set_method(method);
    GoogleUrl gurl(
        StrCat("http://example.com/pagespeed_admin/message_history?", query));
    QueryParams params;
    params.ParseFromUrl(gurl);
    admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                       AdminSite::kPageSpeedAdmin, params,
                                       &fetch, false /* public_admin_access */);
    const ResponseHeaders* headers = fetch.response_headers();
    answer.status = headers->status_code();
    const char* v = headers->Lookup1(HttpAttributes::kAllow);
    if (v != nullptr) answer.allow = v;
    // Cache-Control is one of Headers' comma-separated fields, so a
    // multi-directive value is stored as separate directives and Lookup1
    // cannot return it; LookupJoined re-joins it with ", " (the precedent in
    // AdminSiteDaemonTest.JsonLeavesAreNoStoreAndNosniff).
    answer.cache_control = headers->LookupJoined(HttpAttributes::kCacheControl);
    v = headers->Lookup1(HttpAttributes::kContentType);
    if (v != nullptr) answer.content_type = v;
    return answer;
  }

  // Four letters from g..z (never hex digits) naming `i`, so generated
  // messages have distinct templates.
  static GoogleString LettersFor(int i) {
    GoogleString s;
    for (int k = 0; k < 4; ++k) {
      s.push_back(static_cast<char>('g' + i % 20));
      i /= 20;
    }
    return s;
  }
};

TEST_F(AdminSiteGroupedMessagesTest, GroupsByLevelAndTemplate) {
  SetTimeMs(kMockMessageTimeMs + 60 * 1000);
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(
      kWarning, "Fetch of https://a.test/x.css failed after 12 ms");
  message_handler()->Message(
      kWarning, "Fetch of https://b.test/y.css failed after 900 ms");
  message_handler()->Message(kError, "boom 1");
  message_handler()->Message(kInfo, "hello");
  const Answer a = Ask("grouped=1");
  EXPECT_EQ(HttpStatus::kOK, a.status);
  EXPECT_EQ("no-store, private", a.cache_control);
  EXPECT_EQ("application/json", a.content_type);
  EXPECT_EQ(
      "{\"scope\":\"process\",\"next\":5,\"now_ms\":1388534460000,"
      "\"first_ms\":1388534400000,\"truncated\":false,\"groups\":["
      "{\"level\":\"warning\",\"template\":\"Fetch of URL failed after N ms\","
      "\"count\":2,\"last_ms\":1388534400000},"
      "{\"level\":\"error\",\"template\":\"boom N\",\"count\":1,"
      "\"last_ms\":1388534400000},"
      "{\"level\":\"info\",\"template\":\"hello\",\"count\":1,"
      "\"last_ms\":1388534400000}]}",
      a.body);
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedWindowUsesTheServerClock) {
  SetTimeMs(kMockMessageTimeMs + 60 * 1000);
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "slow 1");
  message_handler()->Message(kWarning, "slow 2");
  const Answer within = Ask("grouped=1&window_s=900");
  EXPECT_THAT(within.body, ::testing::HasSubstr("\"window_s\":900,"));
  EXPECT_THAT(within.body,
              ::testing::HasSubstr("{\"level\":\"warning\",\"template\":\"slow "
                                   "N\",\"count\":2,\"last_ms\":1388534400000,"
                                   "\"recent\":2}"));
  // An hour later the same lines are outside a 15-minute window.
  SetTimeMs(kMockMessageTimeMs + 3600 * 1000);
  const Answer later = Ask("grouped=1&window_s=900");
  EXPECT_THAT(later.body,
              ::testing::HasSubstr("\"count\":2,\"last_ms\":1388534400000,"
                                   "\"recent\":0}"));
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedIgnoresAnInvalidWindow) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "slow 1");
  for (const char* w : {"0", "86401", "-5", "abc", "1.5", ""}) {
    const Answer a = Ask(StrCat("grouped=1&window_s=", w));
    EXPECT_EQ(HttpStatus::kOK, a.status) << w;
    EXPECT_THAT(a.body, ::testing::Not(::testing::HasSubstr("window_s"))) << w;
    EXPECT_THAT(a.body, ::testing::Not(::testing::HasSubstr("recent"))) << w;
    EXPECT_THAT(a.body, ::testing::HasSubstr("\"template\":\"slow N\"")) << w;
  }
  EXPECT_THAT(Ask("grouped=1&window_s=86400").body,
              ::testing::HasSubstr("\"window_s\":86400,"));
}

TEST_F(AdminSiteGroupedMessagesTest,
       GroupedCountsRepeatedAnnotationsInTheirGroup) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kInfo, "X");
  message_handler()->Message(kInfo, "X (repeated 5 times)");
  message_handler()->Message(kInfo, "Y (repeated 1 time)");
  const Answer a = Ask("grouped=1&window_s=900");
  EXPECT_THAT(a.body,
              ::testing::HasSubstr("{\"level\":\"info\",\"template\":\"X\","
                                   "\"count\":7,\"last_ms\":1388534400000,"
                                   "\"recent\":7}"));
  EXPECT_THAT(a.body, ::testing::HasSubstr("\"template\":\"Y\",\"count\":2,"));
  // Only the one group of X.
  EXPECT_EQ(a.body.find("\"template\":\"X\""),
            a.body.rfind("\"template\":\"X\""));
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedKeepsTheSuffixOfNonInfoLevels) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "W (repeated 5 times)");
  const Answer a = Ask("grouped=1&window_s=900");
  EXPECT_THAT(a.body, ::testing::HasSubstr(
                          "{\"level\":\"warning\",\"template\":\"W (repeated "
                          "N times)\",\"count\":1,\"last_ms\":1388534400000,"
                          "\"recent\":1}"));
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedHonorsTheSinceCursor) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "old 1");
  int64 next = 0;
  ASSERT_TRUE(ExtractNext(Ask("").body, &next));
  message_handler()->Message(kWarning, "new 1");
  message_handler()->Message(kWarning, "new 2");
  const Answer a = Ask(StrCat("grouped=1&since=", Integer64ToString(next)));
  EXPECT_THAT(a.body,
              ::testing::HasSubstr("\"template\":\"new N\",\"count\":2"));
  EXPECT_THAT(a.body, ::testing::Not(::testing::HasSubstr("old N")));
  EXPECT_THAT(a.body, ::testing::HasSubstr("\"next\":4,"));
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedContinuationLinesInheritTheStamp) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "head 1\n  at frame 2");
  const Answer a = Ask("grouped=1");
  EXPECT_THAT(a.body, ::testing::HasSubstr(
                          "{\"level\":\"warning\",\"template\":\"  at frame "
                          "N\",\"count\":1,\"last_ms\":1388534400000}"));
  EXPECT_THAT(a.body, ::testing::HasSubstr(
                          "{\"level\":\"warning\",\"template\":\"head N\","
                          "\"count\":1,\"last_ms\":1388534400000}"));
}

TEST_F(AdminSiteGroupedMessagesTest, PlainModeIsUnchanged) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "slow 1");
  for (const char* query : {"", "grouped=0", "grouped=yes", "window_s=900"}) {
    const Answer a = Ask(query);
    EXPECT_EQ(HttpStatus::kOK, a.status) << query;
    EXPECT_THAT(a.body, ::testing::HasSubstr("\"messages\":[")) << query;
    EXPECT_THAT(a.body, ::testing::Not(::testing::HasSubstr("\"groups\"")))
        << query;
  }
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedIsGetOrHeadOnly) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  const Answer post = Ask("grouped=1", RequestHeaders::kPost);
  EXPECT_EQ(HttpStatus::kMethodNotAllowed, post.status);
  EXPECT_EQ("GET, HEAD", post.allow);
  EXPECT_THAT(post.body, ::testing::HasSubstr("method not allowed"));
  EXPECT_EQ(HttpStatus::kOK, Ask("grouped=1", RequestHeaders::kHead).status);
  // The plain mode keeps answering every method, as before.
  EXPECT_EQ(HttpStatus::kOK, Ask("", RequestHeaders::kPost).status);
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedAdmitsOneReadAtATime) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "slow 1");
  admin_site_->SetGroupedSlotBusyForTesting(true);
  const Answer busy = Ask("grouped=1");
  EXPECT_EQ(429, busy.status);
  EXPECT_EQ("{\"success\":false,\"error\":\"busy\"}", busy.body);
  EXPECT_EQ("no-store, private", busy.cache_control);
  // The plain mode is never refused.
  EXPECT_EQ(HttpStatus::kOK, Ask("").status);
  admin_site_->SetGroupedSlotBusyForTesting(false);
  // A finished grouped read frees the slot for the next one.
  EXPECT_EQ(HttpStatus::kOK, Ask("grouped=1").status);
  EXPECT_EQ(HttpStatus::kOK, Ask("grouped=1").status);
}

TEST_F(AdminSiteGroupedMessagesTest, GroupedStaysUnderTheResponseCap) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  const GoogleString filler(480, 'q');
  for (int i = 0; i < 2600; ++i) {
    message_handler()->Message(kWarning, "%s %s", LettersFor(i).c_str(),
                               filler.c_str());
  }
  const Answer a = Ask("grouped=1&window_s=900");
  EXPECT_EQ(HttpStatus::kOK, a.status);
  EXPECT_LE(a.body.size(), kMaxGroupedMessageBytes);
  EXPECT_GT(a.body.size(), kMaxGroupedMessageBytes / 2);
  EXPECT_THAT(a.body, ::testing::HasSubstr("\"truncated\":true,"));
  ASSERT_GE(a.body.size(), 3u);
  EXPECT_EQ("}]}", a.body.substr(a.body.size() - 3));
}

// =============================================================================
// Expensive reads: one at a time per leaf, with a short wait, then 429; and
// bounds on the statistics-log query of the graphs/console JSON leaves.
// =============================================================================

class AdminSiteExpensiveReadsTest : public AdminSiteTest {
 protected:
  struct Answer {
    int status = 0;
    GoogleString body;
  };

  static constexpr const char* kBusyBody =
      "{\"success\":false,\"error\":\"busy\"}";

  Answer Config() {
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    admin_site_->PrintConfig(
        AdminSite::kPageSpeedAdmin, &fetch, *(rewrite_driver()->options()),
        *(rewrite_driver()->options()), true, "host",
        false /* per_host_statistics */, "" /* server_type */,
        false /* public_admin_access */);
    answer.status = fetch.response_headers()->status_code();
    return answer;
  }

  Answer History() {
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    QueryParams none;
    admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                       AdminSite::kPageSpeedAdmin, none, &fetch,
                                       false /* public_admin_access */);
    answer.status = fetch.response_headers()->status_code();
    return answer;
  }

  Answer Graphs() {
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    QueryParams none;
    admin_site_->ConsoleJsonHandler(none, &fetch, factory()->statistics());
    answer.status = fetch.response_headers()->status_code();
    return answer;
  }

  // The cache page: `query` is the part after '?'.
  Answer Caches(StringPiece query, bool is_global) {
    Answer answer;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &answer.body);
    GoogleUrl gurl("http://example.com/pagespeed_global_admin/cache");
    GoogleUrl with_query(StrCat(gurl.Spec(), "?", query));
    QueryParams params;
    params.ParseFromUrl(with_query);
    admin_site_->PrintCaches(
        is_global, AdminSite::kPageSpeedAdmin, gurl, params,
        rewrite_driver()->options(), nullptr /* cache_path */, &fetch,
        nullptr /* system_caches */, nullptr /* filesystem_metadata_cache */,
        http_cache(), lru_cache(), page_property_cache(), server_context_.get(),
        false /* public_admin_access */, false /* request_is_local */);
    answer.status = fetch.response_headers()->status_code();
    return answer;
  }

  // Starts a cache lookup (is_global, on the wired server context) into a
  // fetch the caller owns, which can complete after this returns.
  void LookupInto(StringPiece query, AsyncFetch* fetch) {
    GoogleUrl gurl("http://example.com/pagespeed_global_admin/cache");
    GoogleUrl with_query(StrCat(gurl.Spec(), "?", query));
    QueryParams params;
    params.ParseFromUrl(with_query);
    admin_site_->PrintCaches(
        true, AdminSite::kPageSpeedAdmin, gurl, params,
        rewrite_driver()->options(), nullptr /* cache_path */, fetch,
        nullptr /* system_caches */, nullptr /* filesystem_metadata_cache */,
        http_cache(), lru_cache(), page_property_cache(), WiredServerContext(),
        false /* public_admin_access */, false /* request_is_local */);
  }

  void ExpectBusy(const Answer& answer) {
    EXPECT_EQ(429, answer.status);
    EXPECT_EQ(kBusyBody, answer.body);
  }
};

TEST_F(AdminSiteExpensiveReadsTest, ConfigAdmitsOneReadAtATime) {
  EXPECT_EQ(HttpStatus::kOK, Config().status);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, true);
  ExpectBusy(Config());
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, false);
  // A finished read frees the slot for the next one.
  EXPECT_EQ(HttpStatus::kOK, Config().status);
  EXPECT_EQ(HttpStatus::kOK, Config().status);
}

TEST_F(AdminSiteExpensiveReadsTest, PlainMessageHistoryAdmitsOneReadAtATime) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  message_handler()->Message(kWarning, "something");
  EXPECT_EQ(HttpStatus::kOK, History().status);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kMessages, true);
  ExpectBusy(History());
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kMessages, false);
  EXPECT_EQ(HttpStatus::kOK, History().status);
  EXPECT_EQ(HttpStatus::kOK, History().status);
}

TEST_F(AdminSiteExpensiveReadsTest, GraphsJsonAdmitsOneReadAtATime) {
  // The test statistics have no console logger: the answer is the 404 of a
  // disabled logger, which is not a refusal for load.
  EXPECT_EQ(HttpStatus::kNotFound, Graphs().status);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kGraphs, true);
  ExpectBusy(Graphs());
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kGraphs, false);
  EXPECT_EQ(HttpStatus::kNotFound, Graphs().status);
  EXPECT_EQ(HttpStatus::kNotFound, Graphs().status);
}

TEST_F(AdminSiteExpensiveReadsTest, CacheLookupAdmitsOneReadAtATime) {
  // An unusable URL is answered at once; the answer completes the fetch,
  // which frees the slot.
  const Answer first = Caches("url=not-a-url", true);
  EXPECT_NE(429, first.status);
  EXPECT_THAT(first.body, ::testing::HasSubstr("Invalid URL"));
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheLookup,
                                              true);
  ExpectBusy(Caches("url=not-a-url", true));
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheLookup,
                                              false);
  EXPECT_NE(429, Caches("url=not-a-url", true).status);
  EXPECT_NE(429, Caches("url=not-a-url", true).status);
}

TEST_F(AdminSiteExpensiveReadsTest, ABusyCacheLookupIsRefusedWithoutWaiting) {
  // The lookup runs on the server's event loop in some servers: it must not
  // sleep waiting for a slot that only that loop can free.
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheLookup,
                                              true);
  const auto begin = std::chrono::steady_clock::now();
  ExpectBusy(Caches("url=not-a-url", true));
  const auto waited_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - begin)
                             .count();
  EXPECT_LT(waited_ms, kExpensiveSlotWaitMs / 2);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheLookup,
                                              false);
}

// A cache lookup of a well-formed URL goes through the metadata cache; its
// answer completes the fetch, possibly after the call has returned.
TEST_F(AdminSiteExpensiveReadsTest, ACompletedCacheLookupFreesItsSlot) {
  const GoogleString query = "url=http%3A%2F%2Fexample.com%2Fa.css";
  GoogleString body;
  StringAsyncFetch first(rewrite_driver()->request_context(), &body);
  LookupInto(query, &first);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_TRUE(first.done());
  EXPECT_THAT(body, ::testing::HasSubstr("Metadata cache key:"));
  // Finished, so the next lookup is not refused.
  GoogleString body2;
  StringAsyncFetch second(rewrite_driver()->request_context(), &body2);
  LookupInto(query, &second);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_TRUE(second.done());
  EXPECT_NE(429, second.response_headers()->status_code());
  EXPECT_THAT(body2, ::testing::HasSubstr("Metadata cache key:"));
}

TEST_F(AdminSiteExpensiveReadsTest, APendingCacheLookupHoldsItsSlot) {
  const GoogleString query = "url=http%3A%2F%2Fexample.com%2Fa.css";
  // Learn the metadata cache key from one lookup, then delay the cache's
  // answer for that key.
  GoogleString probe;
  StringAsyncFetch probe_fetch(rewrite_driver()->request_context(), &probe);
  LookupInto(query, &probe_fetch);
  mock_scheduler()->AwaitQuiescence();
  const GoogleString key = MetadataCacheKeyIn(probe);
  ASSERT_FALSE(key.empty()) << probe;
  delay_cache()->DelayKey(key);

  GoogleString body1;
  StringAsyncFetch pending(rewrite_driver()->request_context(), &body1);
  LookupInto(query, &pending);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_FALSE(pending.done());
  // While the first lookup waits for the cache, a second one is refused,
  // immediately.
  GoogleString body2;
  StringAsyncFetch refused(rewrite_driver()->request_context(), &body2);
  LookupInto(query, &refused);
  EXPECT_EQ(429, refused.response_headers()->status_code());
  EXPECT_EQ(kBusyBody, body2);
  EXPECT_FALSE(pending.done());
  // The cache answers: the first lookup completes and frees the slot.
  delay_cache()->ReleaseKey(key);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_TRUE(pending.done());
  EXPECT_THAT(body1, ::testing::HasSubstr("Metadata cache key:"));
  GoogleString body3;
  StringAsyncFetch after(rewrite_driver()->request_context(), &body3);
  LookupInto(query, &after);
  mock_scheduler()->AwaitQuiescence();
  EXPECT_NE(429, after.response_headers()->status_code());
  EXPECT_THAT(body3, ::testing::HasSubstr("Metadata cache key:"));
}

TEST_F(AdminSiteExpensiveReadsTest, CacheStatusAdmitsOneReadAtATime) {
  EXPECT_EQ(HttpStatus::kOK, Caches("", true).status);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheStatus,
                                              true);
  ExpectBusy(Caches("", true));
  // The per-vhost listing never asks the external servers: not limited.
  EXPECT_EQ(HttpStatus::kOK, Caches("", false).status);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kCacheStatus,
                                              false);
  EXPECT_EQ(HttpStatus::kOK, Caches("", true).status);
  EXPECT_EQ(HttpStatus::kOK, Caches("", true).status);
}

TEST_F(AdminSiteExpensiveReadsTest, LeavesDoNotBlockEachOther) {
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, true);
  EXPECT_EQ(HttpStatus::kOK, History().status);
  EXPECT_NE(429, Graphs().status);
  EXPECT_EQ(HttpStatus::kOK, Caches("", true).status);
  ExpectBusy(Config());
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, false);
}

TEST_F(AdminSiteExpensiveReadsTest, ABusySlotIsWaitedForBriefly) {
  // Freed within the wait: the read goes through.
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, true);
  std::thread releaser([this]() {
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, false);
  });
  const Answer waited = Config();
  releaser.join();
  EXPECT_EQ(HttpStatus::kOK, waited.status);
  // Not freed: refused only after waiting for about kExpensiveSlotWaitMs.
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, true);
  const auto begin = std::chrono::steady_clock::now();
  ExpectBusy(Config());
  const auto waited_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - begin)
                             .count();
  EXPECT_GE(waited_ms, kExpensiveSlotWaitMs - 10);
  EXPECT_LT(waited_ms, 20 * kExpensiveSlotWaitMs);
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kConfig, false);
}

TEST_F(AdminSiteExpensiveReadsTest, TheGroupedHistorySlotIsItsOwn) {
  message_handler()->Message(kInfo, "Ignore the first line.");
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kMessages, true);
  QueryParams grouped;
  grouped.AddEscaped("grouped", "1");
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  admin_site_->MessageHistoryHandler(*(rewrite_driver()->options()),
                                     AdminSite::kPageSpeedAdmin, grouped,
                                     &fetch, false /* public_admin_access */);
  EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code());
  admin_site_->SetExpensiveSlotBusyForTesting(ExpensiveLeaf::kMessages, false);
}

class GraphQueryTest : public ::testing::Test {
 protected:
  static constexpr int64 kNowMs = 1700000000000;

  GraphQuery Parse(StringPiece query) {
    GoogleUrl gurl(
        StrCat("http://example.com/pagespeed_admin/console?", query));
    QueryParams params;
    params.ParseFromUrl(gurl);
    return ParseGraphQuery(params, kNowMs);
  }
};

TEST_F(GraphQueryTest, DefaultsAskForTheGraphsOverTheWholeLog) {
  const GraphQuery q = Parse("json=1");
  EXPECT_EQ(0, q.start_time);
  EXPECT_EQ(kNowMs, q.end_time);
  EXPECT_EQ(3000, q.granularity_ms);
  EXPECT_TRUE(q.dump_for_graphs);
  EXPECT_TRUE(q.var_titles.empty());
}

TEST_F(GraphQueryTest, GranularityIsHeldToTheBounds) {
  EXPECT_EQ(kMinGraphGranularityMs, Parse("granularity=0").granularity_ms);
  EXPECT_EQ(kMinGraphGranularityMs, Parse("granularity=1").granularity_ms);
  EXPECT_EQ(kMinGraphGranularityMs, Parse("granularity=-5").granularity_ms);
  EXPECT_EQ(kMinGraphGranularityMs, Parse("granularity=999").granularity_ms);
  EXPECT_EQ(1000, Parse("granularity=1000").granularity_ms);
  EXPECT_EQ(60000, Parse("granularity=60000").granularity_ms);
  EXPECT_EQ(kMaxGraphGranularityMs,
            Parse("granularity=999999999999999").granularity_ms);
  // Not a number reads as 0, which is held to the lower bound.
  EXPECT_EQ(kMinGraphGranularityMs, Parse("granularity=abc").granularity_ms);
}

TEST_F(GraphQueryTest, TimesAreNonNegativeAndNotFarInTheFuture) {
  EXPECT_EQ(0, Parse("start_time=-100").start_time);
  EXPECT_EQ(0, Parse("end_time=-100").end_time);
  EXPECT_EQ(12345, Parse("start_time=12345").start_time);
  EXPECT_EQ(kNowMs + 86400000, Parse("end_time=99999999999999999").end_time);
  EXPECT_EQ(kNowMs + 86400000,
            Parse("start_time=99999999999999999").start_time);
  EXPECT_EQ(kNowMs - 1000, Parse("end_time=1699999999000").end_time);
}

TEST_F(GraphQueryTest, VariableNamesAreListedAndBounded) {
  const GraphQuery named = Parse("var_titles=a,b,,c");
  EXPECT_FALSE(named.dump_for_graphs);
  EXPECT_EQ(3u, named.var_titles.size());
  GoogleString many = "var_titles=";
  for (size_t i = 0; i < 3 * kMaxGraphVarTitles; ++i) {
    StrAppend(&many, i == 0 ? "" : ",", "v", IntegerToString(i));
  }
  const GraphQuery capped = Parse(many);
  EXPECT_FALSE(capped.dump_for_graphs);
  EXPECT_EQ(kMaxGraphVarTitles, capped.var_titles.size());
  // Several var_titles parameters share the same bound.
  GoogleString repeated;
  for (size_t i = 0; i < 3 * kMaxGraphVarTitles; ++i) {
    StrAppend(&repeated, i == 0 ? "" : "&", "var_titles=w", IntegerToString(i));
  }
  EXPECT_EQ(kMaxGraphVarTitles, Parse(repeated).var_titles.size());
}

// =============================================================================
// Defense-in-depth admin-exposure warning tests.
// =============================================================================

// IsLoopbackClientIp predicate — no MessageHandler, no atomic state.
class IsLoopbackClientIpTest : public ::testing::Test {};

TEST_F(IsLoopbackClientIpTest, AcceptsIpv4Loopback) {
  EXPECT_TRUE(IsLoopbackClientIp("127.0.0.1"));
  EXPECT_TRUE(IsLoopbackClientIp("127.0.0.255"));
  EXPECT_TRUE(IsLoopbackClientIp("127.1.2.3"));
  EXPECT_TRUE(IsLoopbackClientIp("127.255.255.255"));
}

TEST_F(IsLoopbackClientIpTest, AcceptsIpv6Loopback) {
  EXPECT_TRUE(IsLoopbackClientIp("::1"));
}

TEST_F(IsLoopbackClientIpTest, AcceptsIpv4MappedIpv6Loopback) {
  // ::ffff:127.0.0.1 form (IPv4-mapped).
  EXPECT_TRUE(IsLoopbackClientIp("::ffff:127.0.0.1"));
  EXPECT_TRUE(IsLoopbackClientIp("::FFFF:127.0.0.1"));
  EXPECT_TRUE(IsLoopbackClientIp("::ffff:127.255.255.255"));
}

TEST_F(IsLoopbackClientIpTest, AcceptsOtherNotationsOfLoopback) {
  // Hex, uncompressed and mixed notation of the same addresses.
  EXPECT_TRUE(IsLoopbackClientIp("::ffff:7f00:1"));
  EXPECT_TRUE(IsLoopbackClientIp("::FFFF:7F00:0001"));
  EXPECT_TRUE(IsLoopbackClientIp("0:0:0:0:0:ffff:127.0.0.1"));
  EXPECT_TRUE(IsLoopbackClientIp("0:0:0:0:0:ffff:7f12:3456"));
  EXPECT_TRUE(IsLoopbackClientIp("0:0:0:0:0:0:0:1"));
  EXPECT_TRUE(
      IsLoopbackClientIp("0000:0000:0000:0000:0000:0000:0000:0001"));
  EXPECT_TRUE(IsLoopbackClientIp("::0.0.0.1"));
}

TEST_F(IsLoopbackClientIpTest, RejectsOtherAddressesThatCarryLoopback) {
  // Only the IPv4-mapped form stands for the IPv4 address.
  EXPECT_FALSE(IsLoopbackClientIp("::127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::7f00:1"));
  EXPECT_FALSE(IsLoopbackClientIp("0:0:0:0:0:0:127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:0:127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("ffff::127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("f::127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::f:127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("64:ff9b::127.0.0.1"));
}

TEST_F(IsLoopbackClientIpTest, RejectsMappedNonLoopback) {
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:10.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:128.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:126.255.255.255"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:a00:1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:0.0.0.1"));
}

TEST_F(IsLoopbackClientIpTest, RejectsMalformed) {
  EXPECT_FALSE(IsLoopbackClientIp("127."));
  EXPECT_FALSE(IsLoopbackClientIp("127.1"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.1."));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.1.1"));
  EXPECT_FALSE(IsLoopbackClientIp("127...1"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.256"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.1:80"));
  EXPECT_FALSE(IsLoopbackClientIp(" 127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.1 "));
  EXPECT_FALSE(IsLoopbackClientIp("2130706433"));
  EXPECT_FALSE(IsLoopbackClientIp("0x7f.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("[::1]"));
  EXPECT_FALSE(IsLoopbackClientIp(":127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:127.0.0"));
  EXPECT_FALSE(IsLoopbackClientIp("0:127.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp(StringPiece("127.0.0.1\0x", 11)));
  EXPECT_FALSE(IsLoopbackClientIp(StringPiece("::1\0", 4)));
}

TEST_F(IsLoopbackClientIpTest, RejectsZoneIds) {
  // No server passes a zone id for a loopback peer.
  EXPECT_FALSE(IsLoopbackClientIp("::1%lo"));
  EXPECT_FALSE(IsLoopbackClientIp("::1%1"));
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:127.0.0.1%lo"));
  EXPECT_FALSE(IsLoopbackClientIp("fe80::1%lo"));
}

TEST_F(IsLoopbackClientIpTest, ReadsAViewThatIsNotTerminated) {
  EXPECT_TRUE(IsLoopbackClientIp(StringPiece("127.0.0.1x", 9)));
  EXPECT_FALSE(IsLoopbackClientIp(StringPiece("127.0.0.1", 6)));
}

TEST_F(IsLoopbackClientIpTest, AcceptsLocalhostLiteral) {
  EXPECT_TRUE(IsLoopbackClientIp("localhost"));
  EXPECT_FALSE(IsLoopbackClientIp("localhost."));
  EXPECT_FALSE(IsLoopbackClientIp("LOCALHOST"));
  EXPECT_FALSE(IsLoopbackClientIp("localhost.example.com"));
}

TEST_F(IsLoopbackClientIpTest, RejectsNonLoopbackIpv4) {
  EXPECT_FALSE(IsLoopbackClientIp("10.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("192.168.1.1"));
  EXPECT_FALSE(IsLoopbackClientIp("8.8.8.8"));
  // Spoofy near-loopback addresses must NOT be accepted.
  EXPECT_FALSE(IsLoopbackClientIp("128.0.0.1"));
  EXPECT_FALSE(IsLoopbackClientIp("1.2.7.0.0.1"));
}

TEST_F(IsLoopbackClientIpTest, RejectsNonLoopbackIpv6) {
  EXPECT_FALSE(IsLoopbackClientIp("::2"));
  EXPECT_FALSE(IsLoopbackClientIp("2001:db8::1"));
  EXPECT_FALSE(IsLoopbackClientIp("fe80::1"));
  // ::ffff:128.x.y.z is NOT loopback.
  EXPECT_FALSE(IsLoopbackClientIp("::ffff:8.8.8.8"));
}

TEST_F(IsLoopbackClientIpTest, RejectsEmpty) {
  // Caller couldn't determine the IP — treat as non-loopback so the warning
  // fires (loud failure mode is the safer default for a security signal).
  EXPECT_FALSE(IsLoopbackClientIp(""));
}

TEST_F(IsLoopbackClientIpTest, RejectsGarbage) {
  EXPECT_FALSE(IsLoopbackClientIp("not-an-ip"));
  EXPECT_FALSE(IsLoopbackClientIp("127.0.0.1 ; rm -rf /"));
}

// WarnIfNonLoopbackAdminAccess — uses MessageHandler + per-family atomic.
class AdminExposureWarningTest : public ::testing::Test {
 protected:
  void SetUp() override {
    thread_system_.reset(Platform::CreateThreadSystem());
    handler_ = std::make_unique<MockMessageHandler>(new NullMutex);
    ResetAdminExposureWarningsForTesting();
  }

  void TearDown() override { ResetAdminExposureWarningsForTesting(); }

  int WarningCount() const { return handler_->MessagesOfType(kWarning); }

  std::unique_ptr<ThreadSystem> thread_system_;
  std::unique_ptr<MockMessageHandler> handler_;
};

TEST_F(AdminExposureWarningTest, FiresForNonLoopbackClient) {
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(1, WarningCount());
}

TEST_F(AdminExposureWarningTest, SilentForLoopback) {
  WarnIfNonLoopbackAdminAccess("127.0.0.1", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  WarnIfNonLoopbackAdminAccess("::1", AdminHandlerFamily::kStatistics,
                               "mod_pagespeed_statistics", handler_.get());
  WarnIfNonLoopbackAdminAccess("localhost", AdminHandlerFamily::kConsole,
                               "pagespeed_console", handler_.get());
  WarnIfNonLoopbackAdminAccess("::ffff:127.0.0.1",
                               AdminHandlerFamily::kMessages,
                               "mod_pagespeed_message", handler_.get());
  EXPECT_EQ(0, WarningCount());
}

TEST_F(AdminExposureWarningTest, IdempotentPerFamily) {
  // Three calls to the same family from non-loopback IPs → exactly one
  // warning.
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  WarnIfNonLoopbackAdminAccess("10.0.0.7", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  WarnIfNonLoopbackAdminAccess("8.8.8.8", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(1, WarningCount());
}

TEST_F(AdminExposureWarningTest,
       ARepeatingClientLogsOncePerFamilyForTheProcess) {
  // Many requests from many non-loopback clients, over every family: one
  // line per family and no more, however many hits arrive.  The latch is
  // per process, so a server that starts several processes logs the line once
  // in each of them.
  const AdminHandlerFamily families[] = {
      AdminHandlerFamily::kAdmin,      AdminHandlerFamily::kGlobalAdmin,
      AdminHandlerFamily::kStatistics, AdminHandlerFamily::kGlobalStatistics,
      AdminHandlerFamily::kConsole,    AdminHandlerFamily::kMessages};
  for (int hit = 0; hit < 200; ++hit) {
    for (AdminHandlerFamily family : families) {
      WarnIfNonLoopbackAdminAccess(StrCat("10.0.0.", IntegerToString(hit)),
                                   family, "pagespeed_admin", handler_.get());
    }
  }
  EXPECT_EQ(static_cast<int>(sizeof(families) / sizeof(families[0])),
            WarningCount());
}

TEST_F(AdminExposureWarningTest, IndependentAcrossFamilies) {
  // Distinct families get their own one-shot.
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kGlobalAdmin,
                               "pagespeed_global_admin", handler_.get());
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kStatistics,
                               "mod_pagespeed_statistics", handler_.get());
  WarnIfNonLoopbackAdminAccess(
      "192.168.1.5", AdminHandlerFamily::kGlobalStatistics,
      "mod_pagespeed_global_statistics", handler_.get());
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kConsole,
                               "pagespeed_console", handler_.get());
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kMessages,
                               "mod_pagespeed_message", handler_.get());
  EXPECT_EQ(6, WarningCount());
}

TEST_F(AdminExposureWarningTest, ResetReArmsAllFamilies) {
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(1, WarningCount());
  ResetAdminExposureWarningsForTesting();
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(2, WarningCount());
}

TEST_F(AdminExposureWarningTest, EmptyIpStillFires) {
  // Empty client IP = caller couldn't determine. Treat as non-loopback so the
  // operator at least sees that the handler ran.
  WarnIfNonLoopbackAdminAccess("", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(1, WarningCount());
}

TEST_F(AdminExposureWarningTest, WarningMentionsHandlerAndIp) {
  WarnIfNonLoopbackAdminAccess("10.20.30.40", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  GoogleString dump;
  StringWriter writer(&dump);
  handler_->Dump(&writer);
  EXPECT_THAT(dump, ::testing::HasSubstr("pagespeed_admin"));
  EXPECT_THAT(dump, ::testing::HasSubstr("10.20.30.40"));
  EXPECT_THAT(dump, ::testing::HasSubstr("loopback"));
}

// The warning links the documentation page's section on web-server access
// rules at its current address.
TEST_F(AdminExposureWarningTest, WarningLinksTheAccessRulesSection) {
  WarnIfNonLoopbackAdminAccess("10.20.30.40", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  GoogleString dump;
  StringWriter writer(&dump);
  handler_->Dump(&writer);
  EXPECT_THAT(dump,
              ::testing::HasSubstr("See https://modpagespeed.com/docs/"
                                   "admin-console/#url-path-acls-are-brittle"));
  EXPECT_THAT(dump, ::testing::Not(::testing::HasSubstr("/1.1/docs/")));
}

TEST_F(AdminExposureWarningTest, ConsolePublicOffStillWarns) {
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(),
                               /*console_public=*/false);
  EXPECT_EQ(1, WarningCount());
  EXPECT_EQ(0, handler_->MessagesOfType(kInfo));
}

TEST_F(AdminExposureWarningTest, ConsolePublicOnLogsInfoInsteadOfWarning) {
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(),
                               /*console_public=*/true);
  EXPECT_EQ(0, WarningCount());
  EXPECT_EQ(1, handler_->MessagesOfType(kInfo));
  GoogleString dump;
  StringWriter writer(&dump);
  handler_->Dump(&writer);
  EXPECT_THAT(dump,
              ::testing::HasSubstr("This console is public by configuration"));
  EXPECT_THAT(dump, ::testing::Not(::testing::HasSubstr("192.168.1.5")));
  // Once per family, like the warning.
  WarnIfNonLoopbackAdminAccess("192.168.1.6", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(), true);
  EXPECT_EQ(1, handler_->MessagesOfType(kInfo));
}

// The latch is process-wide, which is why the option is process scope: the
// first non-loopback request of a family decides what is logged for it.
TEST_F(AdminExposureWarningTest, ConsolePublicFollowsTheProcessWideLatch) {
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(), true);
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(), false);
  EXPECT_EQ(1, handler_->MessagesOfType(kInfo));
  EXPECT_EQ(0, WarningCount());
}

TEST_F(AdminExposureWarningTest, ConsolePublicOnLoopbackLogsNothing) {
  WarnIfNonLoopbackAdminAccess("127.0.0.1", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get(), true);
  EXPECT_EQ(0, WarningCount());
  EXPECT_EQ(0, handler_->MessagesOfType(kInfo));
}

TEST_F(AdminExposureWarningTest, NullHandlerIsSafe) {
  // Don't crash if the caller can't supply a handler (unusual but harmless).
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", nullptr);
  // But: the atomic still flips, so a subsequent call with a real handler
  // is suppressed. This is fine — the warning is best-effort.
  WarnIfNonLoopbackAdminAccess("192.168.1.5", AdminHandlerFamily::kAdmin,
                               "pagespeed_admin", handler_.get());
  EXPECT_EQ(0, WarningCount());
}

// =============================================================================
// PostInitHook: AdminSite construction and the absence of license state,
// and drop-in compatibility with releases that had it.
// =============================================================================

// Builds a serving (non-stub) SystemServerContext whose FileCachePath is
// |file_cache_path| and runs its PostInitHook, as every port does at startup.
std::unique_ptr<SystemServerContext> ServingContextOn(
    RewriteDriverFactory* factory, ThreadSystem* thread_system,
    MessageHandler* handler, const GoogleString& file_cache_path) {
  std::unique_ptr<SystemServerContext> sc(
      new SystemServerContextNoProxyHtml(factory));
  SystemRewriteOptions* opts = new SystemRewriteOptions(thread_system);
  opts->set_file_cache_path(file_cache_path);
  sc->reset_global_options(opts);
  sc->set_statistics(factory->statistics());
  sc->set_message_handler(handler);
  sc->PostInitHook();
  return sc;
}

// The admin JSON names the host without an unset port ("host:0"), while the
// statistics segment name keeps the port.
TEST_F(AdminSiteTest, DisplayHostOmitsAnUnsetPort) {
  SystemServerContextNoProxyHtml unset(factory(), 0);
  EXPECT_EQ("fake_hostname", unset.display_host());
  EXPECT_EQ("fake_hostname:0", unset.hostname_identifier());
  SystemServerContextNoProxyHtml explicit_port(factory(), 8080);
  EXPECT_EQ("fake_hostname:8080", explicit_port.display_host());
  EXPECT_EQ("fake_hostname:8080", explicit_port.hostname_identifier());
}

// A decoding stub context must skip AdminSite setup in PostInitHook(): it
// runs on default options (no FileCachePath) and never serves requests.
TEST_F(AdminSiteTest, DecodingStubSkipsAdminSiteInit) {
  std::unique_ptr<SystemServerContext> stub(
      new SystemServerContextNoProxyHtml(factory()));
  stub->reset_global_options(new SystemRewriteOptions(thread_system_.get()));
  stub->set_statistics(factory()->statistics());
  stub->set_message_handler(message_handler());
  stub->set_is_decoding_stub(true);
  stub->PostInitHook();
  EXPECT_EQ(nullptr, stub->admin_site());
}

// There is no license state. A serving context with no license
// file anywhere builds its AdminSite and logs nothing about licensing -- the
// old startup UNLICENSED warning is gone.
TEST_F(AdminSiteTest, ServingContextLogsNoLicenseMessage) {
  ResetStaleLicenseFileNoticeForTesting();
  std::unique_ptr<SystemServerContext> sc =
      ServingContextOn(factory(), thread_system_.get(), message_handler(),
                       StrCat(GTestTempDir(), "/no-such-dir/cache"));
  EXPECT_NE(nullptr, sc->admin_site());
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(messages, ::testing::Not(::testing::HasSubstr("UNLICENSED")));
  EXPECT_THAT(messages, ::testing::Not(::testing::HasSubstr("icense")));
}

// Drop-in compatibility: a pagespeed.license left behind by an
// earlier release -- next to FileCachePath, where those releases kept it -- is
// ignored: never read, never deleted, and mentioned exactly once per process
// at INFO so the operator knows it can go. Two serving contexts (Apache: one
// per vhost) share the one notice; a trailing separator on the cache path is
// stripped, as the old reader did, so the sibling file is still found.
TEST_F(AdminSiteTest, StaleLicenseFileNoticedOnceAtInfoAndLeftAlone) {
  ResetStaleLicenseFileNoticeForTesting();
  namespace fs = std::filesystem;
  const fs::path root = fs::path(GTestTempDir()) / "stale-license-notice";
  fs::remove_all(root);
  const fs::path cache_dir = root / "cache";
  ASSERT_TRUE(fs::create_directories(cache_dir));
  const fs::path license_file = root / "pagespeed.license";
  const char kStaleToken[] = "stale-token-from-a-previous-release";
  {
    std::ofstream out(license_file);
    out << kStaleToken;
  }
  ASSERT_TRUE(fs::exists(license_file));

  const GoogleString cache_path = StrCat(cache_dir.string(), "/");
  std::unique_ptr<SystemServerContext> first = ServingContextOn(
      factory(), thread_system_.get(), message_handler(), cache_path);
  std::unique_ptr<SystemServerContext> second = ServingContextOn(
      factory(), thread_system_.get(), message_handler(), cache_path);
  EXPECT_NE(nullptr, first->admin_site());
  EXPECT_NE(nullptr, second->admin_site());

  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  const GoogleString notice =
      StrCat(license_file.string(),
             ": this file is no longer read since 2.1 and can be removed");
  EXPECT_EQ(1, CountSubstring(messages, notice)) << messages;
  // INFO, not a warning: MockMessageHandler prefixes each line with its type.
  EXPECT_THAT(messages,
              ::testing::HasSubstr(StrCat("[Info] [00000] ", notice)));
  EXPECT_THAT(messages, ::testing::Not(::testing::HasSubstr("UNLICENSED")));

  // Left alone: still there, byte-identical.
  ASSERT_TRUE(fs::exists(license_file));
  std::ifstream in(license_file);
  const std::string contents((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
  EXPECT_EQ(kStaleToken, contents);
  in.close();  // Windows does not remove an open file.
  fs::remove_all(root);
}

// With no stale file next to the cache directory nothing is logged, and the
// process-wide latch stays unset for a later context that does have one.
TEST_F(AdminSiteTest, NoStaleLicenseFileMeansNoNotice) {
  ResetStaleLicenseFileNoticeForTesting();
  namespace fs = std::filesystem;
  const fs::path root = fs::path(GTestTempDir()) / "no-stale-license";
  fs::remove_all(root);
  ASSERT_TRUE(fs::create_directories(root / "cache"));
  std::unique_ptr<SystemServerContext> sc =
      ServingContextOn(factory(), thread_system_.get(), message_handler(),
                       (root / "cache").string());
  EXPECT_NE(nullptr, sc->admin_site());
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(
      messages,
      ::testing::Not(::testing::HasSubstr("is no longer read since 2.1")));
  fs::remove_all(root);
}

// The factory marks the context it builds through
// InitStubDecodingServerContext() as a decoding stub.
TEST_F(AdminSiteTest, FactoryDecodingContextIsMarkedAsStub) {
  std::unique_ptr<ServerContext> stub(factory()->NewDecodingServerContext());
  EXPECT_TRUE(stub->is_decoding_stub());
}

// =============================================================================
// /v1/daemon/* read-only proxy tests.
// =============================================================================

// Test double for the DaemonReader seam: completes synchronously with a
// canned response, records the requested daemon path, and can hold one
// request in flight (to exercise the per-endpoint slot).
class FakeDaemonReader : public DaemonReader {
 public:
  explicit FakeDaemonReader(MessageHandler* handler) : handler_(handler) {}

  void Get(StringPiece daemon_path, size_t max_response_bytes,
           AsyncFetch* fetch, DaemonReadFailure* failure) override {
    ++call_count_;
    daemon_path.CopyToString(&last_daemon_path_);
    last_method_ = fetch->request_headers()->method();
    last_max_bytes_ = max_response_bytes;
    last_public_reader_ = fetch->request_headers()->LookupJoined(
        AdminDaemonHandler::kPublicReaderHeader);
    if (daemon_path == hold_path_) {
      held_fetch_ = fetch;
      held_failure_ = failure;
      held_all_.emplace_back(fetch, failure);
      return;
    }
    Complete(fetch, failure);
  }

  void Complete(AsyncFetch* fetch, DaemonReadFailure* failure) {
    if (fail_) {
      *failure = fail_reason_;
      fetch->Done(false);
      return;
    }
    *failure = DaemonReadFailure::kNone;
    fetch->response_headers()->set_status_code(status_);
    if (!omit_content_type_) {
      fetch->response_headers()->Add(HttpAttributes::kContentType,
                                     content_type_);
    }
    if (!second_content_type_.empty()) {
      fetch->response_headers()->Add(HttpAttributes::kContentType,
                                     second_content_type_);
    }
    // An upstream-only header that must never leak to the client response.
    fetch->response_headers()->Add("X-Upstream-Only", "secret");
    fetch->Write(body_, handler_);
    fetch->Done(true);
  }

  // Completes the captured `held_fetch_` with the canned response.
  void CompleteHeld() { Complete(held_fetch_, held_failure_); }

  // Completes every held request, in arrival order, with the canned
  // response.
  void CompleteAllHeld() {
    std::vector<std::pair<AsyncFetch*, DaemonReadFailure*>> held;
    held.swap(held_all_);
    for (const auto& h : held) {
      Complete(h.first, h.second);
    }
    held_fetch_ = nullptr;
    held_failure_ = nullptr;
  }

  // Completes the captured `held_fetch_` as a transport failure with the
  // given reason (the fetch was pending because its path matched
  // `hold_path_`).
  void Fail(DaemonReadFailure reason = DaemonReadFailure::kDisconnected) {
    *held_failure_ = reason;
    held_fetch_->Done(false);
  }

  // Completes the captured `held_fetch_` with an explicit upstream
  // status/body, as if the daemon had actually answered.
  void CompleteWithStatus(int status, StringPiece body) {
    *held_failure_ = DaemonReadFailure::kNone;
    held_fetch_->response_headers()->set_status_code(status);
    held_fetch_->response_headers()->Add(HttpAttributes::kContentType,
                                         content_type_);
    held_fetch_->Write(body, handler_);
    held_fetch_->Done(true);
  }

  MessageHandler* handler_;
  int call_count_ = 0;
  GoogleString last_daemon_path_;
  size_t last_max_bytes_ = 0;
  GoogleString last_public_reader_;  // "" without the header
  int status_ = HttpStatus::kOK;
  GoogleString content_type_ = "application/json";
  // When non-empty, Complete() adds a second Content-Type header.
  GoogleString second_content_type_;
  // When true, Complete() sends no Content-Type header at all.
  bool omit_content_type_ = false;
  GoogleString body_ = "{\"status\":\"ok\"}";
  RequestHeaders::Method last_method_ = RequestHeaders::kError;
  bool fail_ = false;
  DaemonReadFailure fail_reason_ = DaemonReadFailure::kDisconnected;
  // Requests for this daemon path are held in flight until completed
  // through CompleteHeld()/Fail()/CompleteWithStatus().
  GoogleString hold_path_;
  AsyncFetch* held_fetch_ = nullptr;
  DaemonReadFailure* held_failure_ = nullptr;
  // Every held request, in arrival order (held_fetch_ is the latest).
  std::vector<std::pair<AsyncFetch*, DaemonReadFailure*>> held_all_;
};

class AdminSiteDaemonTest : public AdminSiteTest {
 protected:
  void SetUp() override {
    AdminSiteTest::SetUp();
    // daemon_site_ takes ownership of the reader.
    fake_reader_ = new FakeDaemonReader(message_handler());
    daemon_site_ =
        std::make_unique<AdminSite>(timer(), message_handler(), fake_reader_);
  }

  void TearDown() override {
    // Content reads are admitted process-wide: a read a test leaves held
    // would leak its slot into every later test in this binary.  Every
    // test must complete what it holds.
    EXPECT_EQ(0, AdminDaemonHandler::ContentReadsInFlightForTesting());
    AdminSiteTest::TearDown();
  }

  // Issues a request for `url` against `site`'s AdminPage and returns the
  // client fetch.  `url` includes the admin path prefix and may carry a
  // query string.
  std::unique_ptr<StringAsyncFetch> FetchAdminPage(
      AdminSite* site, const GoogleString& url, RequestHeaders::Method method,
      GoogleString* buffer, bool is_global = true,
      const char* x_requested_with = nullptr,
      const char* sec_fetch_site = nullptr,
      StringPiece own_serve_host = StringPiece()) {
    std::unique_ptr<StringAsyncFetch> fetch(
        new StringAsyncFetch(rewrite_driver()->request_context(), buffer));
    fetch->request_headers()->set_method(method);
    if (x_requested_with != nullptr) {
      fetch->request_headers()->Add("X-Requested-With", x_requested_with);
    }
    if (sec_fetch_site != nullptr) {
      fetch->request_headers()->Add("Sec-Fetch-Site", sec_fetch_site);
    }
    GoogleUrl gurl(url);
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* system_server_context =
        static_cast<SystemServerContext*>(server_context_.get());
    site->AdminPage(
        is_global, gurl, query_params, rewrite_driver()->options(),
        nullptr /* cache_path */, fetch.get(), nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, nullptr /* http_cache */,
        nullptr /* metadata_cache */, nullptr /* page_property_cache */,
        system_server_context, factory()->statistics(), factory()->statistics(),
        system_server_context->global_system_rewrite_options(),
        "" /* request_body */, own_serve_host);
    return fetch;
  }

  FakeDaemonReader* fake_reader_ = nullptr;  // owned by daemon_site_
  std::unique_ptr<AdminSite> daemon_site_;
};

TEST_F(AdminSiteDaemonTest, HappyPathForwardsStatusContentTypeAndBody) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(1, fake_reader_->call_count_);
  EXPECT_EQ("/v1/health", fake_reader_->last_daemon_path_);
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"status\":\"ok\"}", buffer);
  const char* content_type =
      fetch->response_headers()->Lookup1(HttpAttributes::kContentType);
  ASSERT_TRUE(content_type != nullptr);
  EXPECT_STREQ("application/json", content_type);
  // Cache-Control: no-store, private + nosniff on every daemon response.
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
  // No upstream response headers are forwarded.
  EXPECT_FALSE(fetch->response_headers()->Has("X-Upstream-Only"));
}

TEST_F(AdminSiteDaemonTest, EndpointTableMapping) {
  struct {
    const char* url_suffix;
    const char* upstream_path;
  } cases[] = {
      {"health", "/v1/health"},
      {"stats", "/v1/stats"},
      {"cooldowns", "/v1/cache/cooldowns"},
      {"cache/urls", "/v1/cache/urls"},
      {"logs", "/v1/logs"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_admin/v1/daemon/", c.url_suffix),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.url_suffix;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
    EXPECT_EQ(c.upstream_path, fake_reader_->last_daemon_path_);
  }
}

TEST_F(AdminSiteDaemonTest, UnknownLeafIs404AndNotProxied) {
  // "config" is a real module admin leaf; routing through the daemon branch
  // must not fall through to it.
  for (const char* suffix : {"config", "HEALTH", "Stats"}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_admin/v1/daemon/", suffix),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << suffix;
    EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code())
        << suffix;
    EXPECT_THAT(buffer, ::testing::HasSubstr("Unknown optimizer endpoint"));
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

// The shared dispatch cannot know how deep the admin path is mounted (Apache
// does not expose the <Location> prefix), so it is anchored on the tail of
// the path: a trailing slash is the SPA root, "v1/daemon/<leaf>" as the last
// three segments is the daemon proxy, and otherwise the last segment is the
// admin leaf.
TEST_F(AdminSiteDaemonTest, NestedMountServesLeaf) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/alt/admin/path/config",
                              RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"config\":\""));
}
TEST_F(AdminSiteDaemonTest, NestedMountServesSpaRoot) {
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(), "http://example.com/alt/admin/path/",
                     RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_STREQ("text/html; charset=utf-8", fetch->response_headers()->Lookup1(
                                               HttpAttributes::kContentType));
  EXPECT_THAT(body, ::testing::HasSubstr("<title>"));
}
TEST_F(AdminSiteDaemonTest, NestedMountReachesDaemonProxy) {
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/alt/admin/path/v1/daemon/health",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_EQ(1, fake_reader_->call_count_);
  EXPECT_EQ("/v1/health", fake_reader_->last_daemon_path_);
}
TEST_F(AdminSiteDaemonTest, SegmentBeforeDaemonPrefixMayBePartOfTheMount) {
  // "pagespeed_admin/x" could be the mount, so this is proxied like any other
  // nested mount.
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_admin/x/v1/daemon/health",
                     RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_EQ(1, fake_reader_->call_count_);
  EXPECT_EQ("/v1/health", fake_reader_->last_daemon_path_);
}
TEST_F(AdminSiteDaemonTest, DaemonConfigNeverServesModuleConfig) {
  // "config" is a module admin leaf, but under v1/daemon/ it is a daemon leaf:
  // unknown to the daemon table, so 404 -- never the module's config dump.
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_admin/v1/daemon/config",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(404, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("Unknown optimizer endpoint"));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("\"config\":\"")));
  EXPECT_EQ(0, fake_reader_->call_count_);
}
TEST_F(AdminSiteDaemonTest, DaemonLeafWithExtraSegmentIs404) {
  for (const char* url :
       {"http://example.com/pagespeed_admin/v1/daemon/health/extra",
        "http://example.com/pagespeed_admin/v1/daemon/stats/extra"}) {
    GoogleString body;
    auto fetch =
        FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kGet, &body);
    EXPECT_EQ(404, fetch->response_headers()->status_code()) << url;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, NonGetMethodsAre405) {
  for (RequestHeaders::Method method :
       {RequestHeaders::kPost, RequestHeaders::kPut, RequestHeaders::kDelete,
        RequestHeaders::kPatch}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/health",
        method, &buffer);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kMethodNotAllowed,
              fetch->response_headers()->status_code());
    // WriteError's response carries the same hygiene headers as every other
    // admin JSON path.
    EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                       HttpAttributes::kCacheControl));
    EXPECT_STREQ("nosniff",
                 fetch->response_headers()->Lookup1("X-Content-Type-Options"));
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, HeadRequestSendsNoBody) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kHead, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ(1, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, QueryParamOnLeafWithoutAllowListIsRejected) {
  // "cooldowns" allow-lists no parameters: a query on it is not ignored
  // (which would pretend a filter ran) but rejected -- and so is a
  // monitor's cache-buster on "health".
  struct {
    const char* url;
    const char* code;
    const char* param;
  } cases[] = {
      {"http://localhost/pagespeed_admin/v1/daemon/cooldowns?hostname=evil",
       "parameter_not_allowed", "hostname"},
      {"http://localhost/pagespeed_admin/v1/daemon/health?_=1790000000",
       "unknown_parameter", "_"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), c.url, RequestHeaders::kGet,
                                &buffer);
    ASSERT_TRUE(fetch->done()) << c.url;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.url;
    EXPECT_THAT(buffer,
                ::testing::HasSubstr(StrCat("\"error\":\"", c.code, "\"")))
        << c.url;
    EXPECT_THAT(buffer,
                ::testing::HasSubstr(StrCat("\"parameter\":\"", c.param, "\"")))
        << c.url;
    EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                       HttpAttributes::kCacheControl));
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UnknownQueryParamIsRejected) {
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_admin/v1/daemon/health?evil=1",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"unknown_parameter\""));
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"parameter\":\"evil\""));
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, ParameterNamesAreExactAndCaseSensitive) {
  // Names match on their exact, escaped, case-sensitive form: a case
  // variant or an escaped spelling of a known name is an UNKNOWN name,
  // never a decoded alias of it.
  struct {
    const char* query;
    const char* code;
    const char* echoed;
  } cases[] = {
      {"url=x", "parameter_not_allowed", "url"},
      {"URL=x", "unknown_parameter", "URL"},
      {"%75rl=x", "unknown_parameter", "%75rl"},
      {"Offset=1", "unknown_parameter", "Offset"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_admin/v1/daemon/health?", c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_THAT(buffer,
                ::testing::HasSubstr(StrCat("\"error\":\"", c.code, "\"")))
        << c.query;
    EXPECT_THAT(buffer, ::testing::HasSubstr(
                            StrCat("\"parameter\":\"", c.echoed, "\"")))
        << c.query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, ParamErrorEchoIsSanitisedAndBounded) {
  // The offending name is client input: it is echoed at most 64 bytes
  // long, with every byte outside [A-Za-z0-9_%.-] replaced by '_'.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_admin/v1/daemon/health?",
             GoogleString(100, 'a'), "=1"),
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_THAT(buffer, ::testing::HasSubstr(StrCat(
                          "\"parameter\":\"", GoogleString(64, 'a'), "\"")));
  EXPECT_THAT(buffer,
              ::testing::Not(::testing::HasSubstr(GoogleString(65, 'a'))));

  GoogleString buffer2;
  auto fetch2 = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_admin/v1/daemon/health?a!b*c=1",
      RequestHeaders::kGet, &buffer2);
  ASSERT_TRUE(fetch2->done());
  EXPECT_THAT(buffer2, ::testing::HasSubstr("\"parameter\":\"a_b_c\""));
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, MultiSegmentDaemonLeafReachesTheTable) {
  // "cache/select" is a real daemon route this proxy deliberately never
  // exposes (D17): a two-segment leaf that is never in the table, so it
  // must 404 as an unknown DAEMON endpoint and never fall through to the
  // module's leaf dispatch.
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_admin/v1/daemon/cache/select",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer,
              ::testing::HasSubstr("Unknown optimizer endpoint: cache/select"));
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, NestedMountReachesMultiSegmentDaemonLeaf) {
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/alt/admin/path/v1/daemon/cache/select",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer,
              ::testing::HasSubstr("Unknown optimizer endpoint: cache/select"));
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, DaemonMultiSegmentLeafConfusionIs404NeverProxied) {
  // Only a table leaf is ever proxied.  The daemon's write routes, an
  // upstream path used as a leaf, a bare "cache" (a module leaf name!),
  // case and escape variants, an empty segment and remainders deeper than
  // two segments are all 404, on every method.  A HEAD response never
  // carries a body (AsyncFetch::Write drops it on a HEAD request, pinned
  // by HeadRequestSendsNoBody above), so a HEAD row asserts an empty body
  // instead of the reason-code substring the GET/POST rows carry.
  struct {
    const char* suffix;
    const char* body;  // expected body substring on GET/POST
  } cases[] = {
      {"cache/purge", "Unknown optimizer endpoint: cache/purge"},
      {"cache/reprocess", "Unknown optimizer endpoint: cache/reprocess"},
      {"cache/cooldowns", "Unknown optimizer endpoint: cache/cooldowns"},
      // A real daemon route this proxy deliberately does not expose.
      {"cache/select", "Unknown optimizer endpoint: cache/select"},
      {"cache", "Unknown optimizer endpoint: cache"},
      {"Cache/urls", "Unknown optimizer endpoint: Cache/urls"},
      {"cache%2Furls", "Unknown optimizer endpoint: cache%2Furls"},
      {"cache//urls", "Unknown admin page: urls"},
      {"cache/urls/extra", "Unknown admin page: extra"},
      {"cache/urls/extra/more", "Unknown admin page: more"},
  };
  for (const auto& c : cases) {
    for (RequestHeaders::Method method :
         {RequestHeaders::kGet, RequestHeaders::kHead, RequestHeaders::kPost}) {
      GoogleString buffer;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          StrCat("http://localhost/pagespeed_global_admin/v1/daemon/",
                 c.suffix),
          method, &buffer);
      ASSERT_TRUE(fetch->done()) << c.suffix;
      EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code())
          << c.suffix << " method=" << static_cast<int>(method);
      if (method == RequestHeaders::kHead) {
        EXPECT_TRUE(buffer.empty()) << c.suffix;
      } else {
        EXPECT_THAT(buffer, ::testing::HasSubstr(c.body)) << c.suffix;
        EXPECT_THAT(buffer,
                    ::testing::Not(::testing::HasSubstr("\"config\":\"")))
            << c.suffix;
      }
    }
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, DaemonTrailingSlashServesTheShellNotTheProxy) {
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/cache/",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_STREQ("text/html; charset=utf-8", fetch->response_headers()->Lookup1(
                                               HttpAttributes::kContentType));
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, DaemonResponsesAreSameOriginOnly) {
  // A cross-origin page must not load daemon data, nor learn from
  // onload/onerror whether it exists: every daemon-proxy response, success
  // or error, carries Cross-Origin-Resource-Policy: same-origin.
  struct {
    const char* url;
    RequestHeaders::Method method;
    int status;
  } cases[] = {
      {"http://localhost/pagespeed_admin/v1/daemon/health",
       RequestHeaders::kGet, HttpStatus::kOK},
      {"http://localhost/pagespeed_admin/v1/daemon/health",
       RequestHeaders::kPost, HttpStatus::kMethodNotAllowed},
      {"http://localhost/pagespeed_admin/v1/daemon/cooldowns?hostname=x",
       RequestHeaders::kGet, HttpStatus::kBadRequest},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), c.url, c.method, &buffer);
    ASSERT_TRUE(fetch->done()) << c.url;
    EXPECT_EQ(c.status, fetch->response_headers()->status_code()) << c.url;
    EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                    "Cross-Origin-Resource-Policy"))
        << c.url;
  }
  AdminSite no_reader(timer(), message_handler(), nullptr);
  GoogleString body;
  auto fetch = FetchAdminPage(
      &no_reader, "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(HttpStatus::kUnavailable, fetch->response_headers()->status_code());
  EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                  "Cross-Origin-Resource-Policy"));
}

TEST_F(AdminSiteDaemonTest, UnknownDaemonLeafCarriesProxyResponseHeaders) {
  // The 404 admin_site.cc itself writes when a leaf never reaches
  // HandleRequest() (it is not in the endpoint table at all) must carry
  // the same three hygiene headers as every response AdminDaemonHandler
  // composes itself -- otherwise a cross-origin page could still probe
  // which leaf names exist via this one path.
  const char* leaves[] = {
      "config",        // single-segment, a real module admin leaf
      "cache/select",  // multi-segment, a real daemon route never exposed
  };
  for (const char* leaf : leaves) {
    for (RequestHeaders::Method method :
         {RequestHeaders::kGet, RequestHeaders::kHead}) {
      GoogleString buffer;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          StrCat("http://localhost/pagespeed_admin/v1/daemon/", leaf), method,
          &buffer);
      ASSERT_TRUE(fetch->done()) << leaf;
      EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code())
          << leaf;
      EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                         HttpAttributes::kCacheControl))
          << leaf;
      EXPECT_STREQ("nosniff",
                   fetch->response_headers()->Lookup1("X-Content-Type-Options"))
          << leaf;
      EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                      "Cross-Origin-Resource-Policy"))
          << leaf;
      if (method == RequestHeaders::kHead) {
        // AsyncFetch::Write drops the body on a HEAD request by design
        // (pinned by HeadRequestSendsNoBody above); there is no reason-code
        // substring to assert here.
        EXPECT_TRUE(buffer.empty()) << leaf;
      } else {
        EXPECT_THAT(buffer, ::testing::HasSubstr(
                                StrCat("Unknown optimizer endpoint: ", leaf)))
            << leaf;
      }
    }
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UrlsRebuildsTheQueryInCanonicalOrder) {
  // The client sends limit first; the module rebuilds the query in its own
  // fixed order from the validated values.  The exact upstream path string
  // is the proof that no raw client bytes pass through.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls"
      "?limit=50&offset=100",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("/v1/cache/urls?offset=100&limit=50",
            fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, UrlsWithoutParamsForwardsNoQuery) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("/v1/cache/urls", fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, UrlsHostnameIsValidatedAndReEncoded) {
  struct {
    const char* query;
    const char* upstream;
  } cases[] = {
      // ':' is valid input; the module's own escaping writes it as %3a.
      {"hostname=example.com:8080",
       "/v1/cache/urls?hostname=example.com%3a8080"},
      // An IPv6 literal, as GoogleUrl::Host() records it.
      {"hostname=%5B%3A%3A1%5D", "/v1/cache/urls?hostname=%5b%3a%3a1%5d"},
      // A decoded-once value: %2D is '-', a plain host character.
      {"hostname=a%2Db.test", "/v1/cache/urls?hostname=a-b.test"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_EQ(c.upstream, fake_reader_->last_daemon_path_) << c.query;
  }
}

TEST_F(AdminSiteDaemonTest, UrlsRejectsBadHostname) {
  for (const GoogleString& query : std::vector<GoogleString>{
           "hostname=ex%20ample", "hostname=ex+ample", "hostname=ex%0aample",
           "hostname=ex%00ample", "hostname=ex%7Fample",
           "hostname=ex%C0%AEample", "hostname=ex%26a%3Db",
           "hostname=example.com*",
           "hostname=", StrCat("hostname=", GoogleString(254, 'a'))}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?",
               query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << query;
    EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"invalid_parameter\""))
        << query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UrlsOffsetAndLimitBounds) {
  struct {
    const char* query;
    int expected_status;
  } cases[] = {
      {"offset=0", 200},
      {"offset=1000000000", 200},
      {"offset=%31", 200},  // decoded once: "1"
      {"offset=1000000001", 400},
      {"offset=-1", 400},
      {"offset=+1", 400},
      {"offset=1x", 400},
      {"offset=1%00", 400},
      {"offset=12345678901", 400},
      {"offset=", 400},
      {"offset", 400},  // no '=': a name without a value
      {"limit=1", 200},
      {"limit=500", 200},
      {"limit=501", 400},
      {"limit=0", 400},
      {"limit=-1", 400},
      {"limit=5.5", 400},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(c.expected_status, fetch->response_headers()->status_code())
        << c.query;
  }
}

TEST_F(AdminSiteDaemonTest, UrlsRejectsDuplicateAndUnlistedParams) {
  struct {
    const char* query;
    const char* code;
  } cases[] = {
      {"offset=1&offset=2", "invalid_parameter"},
      {"url=%2Fx", "parameter_not_allowed"},
      {"scheme=https", "parameter_not_allowed"},
      {"since=1", "parameter_not_allowed"},
      // Not a proxy parameter at all.
      {"mask=1", "unknown_parameter"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_THAT(buffer,
                ::testing::HasSubstr(StrCat("\"error\":\"", c.code, "\"")))
        << c.query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, EmptyParameterNameIsRejected) {
  // "?=x" is a single query segment with an empty name and a value "x" --
  // distinct from "?&url=", whose leading empty segment the parser drops
  // entirely before a name/value pair is ever formed, so "?=x" is the only
  // way to land an empty name in the allow-list check below.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?=x",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"unknown_parameter\",\"parameter\":\"\"}", buffer);
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UrlsIsWholeServerConsoleOnly) {
  for (RequestHeaders::Method method :
       {RequestHeaders::kGet, RequestHeaders::kHead}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        "http://example.com/pagespeed_admin/v1/daemon/cache/urls", method,
        &buffer, false /* vhost */);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code())
        << static_cast<int>(method);
    if (method == RequestHeaders::kGet) {
      EXPECT_THAT(buffer, ::testing::HasSubstr(
                              "\"error\":\"whole_server_console_only\""));
    } else {
      // A HEAD request never carries a body, even for an error response,
      // and (like the GET case above) triggers no upstream call.
      EXPECT_TRUE(buffer.empty());
    }
    EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                       HttpAttributes::kCacheControl));
    EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                    "Cross-Origin-Resource-Policy"));
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UrlsScopeGatePrecedesParamValidation) {
  // A per-vhost request gets the 403 regardless of its parameters: the gate
  // runs before validation, so nothing about the validation rules is
  // exercised cross-scope.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/v1/daemon/cache/urls?offset=abc",
      RequestHeaders::kGet, &buffer, false /* vhost */);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code());
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, UrlsHeadRequestSendsNoBody) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls?limit=5",
      RequestHeaders::kHead, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ("/v1/cache/urls?limit=5", fake_reader_->last_daemon_path_);
}

// A real /v1/logs page: the optimizer's committed golden capture
// (pagespeed-optimizer, test/src/worker/testdata/logs_page.golden.json,
// without its trailing newline), byte for byte.
constexpr char kLogsGoldenPage[] =
    R"JSON({"entries":[{"level":"info","message":"cache flush complete","module":"worker","seq":0,"source":"worker","timestamp":1759230000000,"type":"log"},{"level":"warning","message":"origin fetch slow","module":"cache","seq":1,"source":"cache","timestamp":1759230000500,"type":"log"}],"gap":false,"more":false,"newest_seq":1,"next_since":1,"oldest_seq":0,"shed_total":0,"stream_id":"9f2c4e1a7b3d5c80"})JSON";

TEST_F(AdminSiteDaemonTest, LogsHappyPathPassthrough) {
  fake_reader_->body_ = kLogsGoldenPage;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  // On a restricted console the body passes through byte-for-byte: log
  // lines are data for the console to render (as plain text there).
  EXPECT_EQ(kLogsGoldenPage, buffer);
  EXPECT_EQ("/v1/logs", fake_reader_->last_daemon_path_);
  EXPECT_EQ(kMaxJsonResponseBytes, fake_reader_->last_max_bytes_);
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                  "Cross-Origin-Resource-Policy"));
  EXPECT_FALSE(fetch->response_headers()->Has("X-Upstream-Only"));
}

TEST_F(AdminSiteDaemonTest, LogsWithoutParamsForwardsNoQuery) {
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("/v1/logs", fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, LogsRebuildsTheQueryInCanonicalOrder) {
  // The client sends limit first; the module rebuilds the query in its own
  // fixed order from the validated values.  The exact upstream path string
  // is the proof that no raw client bytes pass through.
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs"
                     "?limit=50&since=123",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("/v1/logs?since=123&limit=50", fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, LogsSinceAndLimitBounds) {
  struct {
    const char* query;
    int expected_status;
  } cases[] = {
      {"since=0", 200},
      {"since=9223372036854775807", 200},   // INT64_MAX
      {"since=%31", 200},                   // decoded once: "1"
      {"since=9223372036854775808", 400},   // INT64_MAX + 1
      {"since=9999999999999999999", 400},   // 19 digits, above int64
      {"since=12345678901234567890", 400},  // 20 digits
      {"since=-1", 400},
      {"since=+1", 400},
      {"since=1x", 400},
      {"since=1%00", 400},
      {"since=", 400},
      {"since", 400},  // no '=': a name without a value
      {"limit=1", 200},
      {"limit=500", 200},
      {"limit=501", 400},
      {"limit=0", 400},
      {"limit=-1", 400},
      {"limit=5.5", 400},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/logs?",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(c.expected_status, fetch->response_headers()->status_code())
        << c.query;
  }
  // Exactly the five 200 cases reached the daemon; every rejection
  // happened before any upstream read.
  EXPECT_EQ(5, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsRejectsUnknownDuplicateAndUnlistedParams) {
  struct {
    const char* query;
    const char* code;
  } cases[] = {
      {"since=1&since=2", "invalid_parameter"},
      {"url=%2Fx", "parameter_not_allowed"},
      {"offset=1", "parameter_not_allowed"},
      // The design's draft name is not an alias for the shipped one.
      {"cursor=1", "unknown_parameter"},
      {"mask=1", "unknown_parameter"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/logs?",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_THAT(buffer,
                ::testing::HasSubstr(StrCat("\"error\":\"", c.code, "\"")))
        << c.query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsPostIs405) {
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kPost, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kMethodNotAllowed,
            fetch->response_headers()->status_code());
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsIsWholeServerConsoleOnly) {
  for (RequestHeaders::Method method :
       {RequestHeaders::kGet, RequestHeaders::kHead}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(), "http://example.com/pagespeed_admin/v1/daemon/logs",
        method, &buffer, false /* vhost */);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code())
        << static_cast<int>(method);
    if (method == RequestHeaders::kGet) {
      EXPECT_THAT(buffer, ::testing::HasSubstr(
                              "\"error\":\"whole_server_console_only\""));
    } else {
      // A HEAD request never carries a body, even for an error response,
      // and (like the GET case above) triggers no upstream call.
      EXPECT_TRUE(buffer.empty());
    }
    EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                       HttpAttributes::kCacheControl));
    EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                    "Cross-Origin-Resource-Policy"));
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsScopeGatePrecedesParamValidation) {
  // A per-vhost request gets the 403 regardless of its parameters: the gate
  // runs before validation, so nothing about the validation rules is
  // exercised cross-scope.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/v1/daemon/logs?since=abc",
      RequestHeaders::kGet, &buffer, false /* vhost */);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code());
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsCrossSiteRequestIsRefused) {
  // Whole-server leaves refuse a cross-site browser request outright; a
  // request without the header (monitoring) or a same-origin one is fine.
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &buffer, true /* global */,
                     nullptr /* x_requested_with */, "cross-site");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"cross_site_request\""));
  EXPECT_EQ(0, fake_reader_->call_count_);

  GoogleString ok_buffer;
  auto ok =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &ok_buffer, true /* global */,
                     nullptr /* x_requested_with */, "same-origin");
  ASSERT_TRUE(ok->done());
  EXPECT_EQ(HttpStatus::kOK, ok->response_headers()->status_code());
  EXPECT_EQ(1, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, LogsUpstream404BecomesEndpointUnsupported) {
  // The endpoint table only names paths this module knows about; a 404
  // upstream means the running optimizer predates the route.
  fake_reader_->hold_path_ = "/v1/logs";
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &buffer);
  ASSERT_FALSE(fetch->done());  // held upstream
  ASSERT_TRUE(fake_reader_->held_fetch_ != nullptr);
  fake_reader_->CompleteWithStatus(404, "{\"error\":\"not found\"}");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kNotImplemented,
            fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"endpoint_unsupported_by_daemon\"}", buffer);
}

TEST_F(AdminSiteDaemonTest, LogsOverCapReadIsResponseTooLarge) {
  // An answer over the JSON cap is not an unreachable optimizer: this leaf
  // names it, so the console does not suggest restarting a healthy daemon.
  fake_reader_->fail_ = true;
  fake_reader_->fail_reason_ = DaemonReadFailure::kTooLarge;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"response_too_large\"}", buffer);
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));

  // Every other failure is still "unreachable" on this leaf.
  for (DaemonReadFailure reason :
       {DaemonReadFailure::kDisabled, DaemonReadFailure::kTimeout,
        DaemonReadFailure::kDisconnected}) {
    fake_reader_->fail_reason_ = reason;
    GoogleString other;
    auto f =
        FetchAdminPage(daemon_site_.get(),
                       "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                       RequestHeaders::kGet, &other);
    ASSERT_TRUE(f->done());
    EXPECT_EQ(HttpStatus::kBadGateway, f->response_headers()->status_code())
        << static_cast<int>(reason);
    EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", other)
        << static_cast<int>(reason);
  }
}

TEST_F(AdminSiteDaemonTest, LogsHeadRequestSendsNoBody) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/logs?limit=5",
      RequestHeaders::kHead, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_TRUE(buffer.empty());
  EXPECT_EQ("/v1/logs?limit=5", fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, LogsAdmitsOneConcurrentReadSecondIs429) {
  fake_reader_->hold_path_ = "/v1/logs";
  GoogleString b1, b2;
  auto first =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &b1);
  ASSERT_FALSE(first->done());  // held upstream
  auto second =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &b2);
  ASSERT_TRUE(second->done());
  EXPECT_EQ(429, second->response_headers()->status_code());
  EXPECT_EQ(1, fake_reader_->call_count_);

  // Completing the held read frees the slot for the next one.
  fake_reader_->CompleteHeld();
  ASSERT_TRUE(first->done());
  EXPECT_EQ(HttpStatus::kOK, first->response_headers()->status_code());
  fake_reader_->hold_path_.clear();
  GoogleString b3;
  auto third =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &b3);
  ASSERT_TRUE(third->done());
  EXPECT_EQ(HttpStatus::kOK, third->response_headers()->status_code());
}

TEST_F(AdminSiteDaemonTest, LogsTransportFailureReleasesTheSlot) {
  // A read that fails in transport must free its slot exactly once, or
  // every later poll would be a 429.
  fake_reader_->hold_path_ = "/v1/logs";
  GoogleString b1;
  auto first =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &b1);
  ASSERT_FALSE(first->done());  // held upstream
  fake_reader_->Fail(DaemonReadFailure::kDisconnected);
  ASSERT_TRUE(first->done());
  EXPECT_EQ(HttpStatus::kBadGateway, first->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", b1);

  fake_reader_->hold_path_.clear();
  GoogleString b2;
  auto second =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/logs",
                     RequestHeaders::kGet, &b2);
  ASSERT_TRUE(second->done());
  EXPECT_EQ(HttpStatus::kOK, second->response_headers()->status_code());
  EXPECT_EQ(2, fake_reader_->call_count_);
}

// The query suffix naming the realistic entry every test below uses:
// https://www.example.test/hero.png, as the module records it.
constexpr char kHeroEntry[] = "&hostname=www.example.test&scheme=https";

TEST_F(AdminSiteDaemonTest, AlternatesUrlIsOriginFormPathReEncoded) {
  // The url is the recorded path + query.  Characters that are structure
  // in a query string ('?', '&', '=') must reach the daemon ESCAPED: the
  // module's own escaping writes lowercase %xx, whatever the client sent.
  struct {
    const char* url_param;  // as the client sends it
    const char* upstream;   // exact upstream request path
  } cases[] = {
      {"%2Fhero.png",
       "/v1/cache/alternates?url=%2fhero.png"
       "&hostname=www.example.test&scheme=https"},
      {"%2Fa%2Fb.png%3Fx%3D1%26y%3D2",
       "/v1/cache/alternates?url=%2fa%2fb.png%3fx%3d1%26y%3d2"
       "&hostname=www.example.test&scheme=https"},
      {"/a.png",  // an unescaped '/' in a query value is legal
       "/v1/cache/alternates?url=%2fa.png"
       "&hostname=www.example.test&scheme=https"},
      {"%2Fa%25zz",  // a literal '%' stays a literal '%'
       "/v1/cache/alternates?url=%2fa%25zz"
       "&hostname=www.example.test&scheme=https"},
      {"%2Fa%2Bb",  // a literal '+' is not a space
       "/v1/cache/alternates?url=%2fa%2bb"
       "&hostname=www.example.test&scheme=https"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates?url=",
               c.url_param, kHeroEntry),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.url_param;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
        << c.url_param;
    EXPECT_EQ(c.upstream, fake_reader_->last_daemon_path_) << c.url_param;
  }
}

TEST_F(AdminSiteDaemonTest, AlternatesCanonicalOrderWithAllParams) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/alternates"
      "?scheme=http&hostname=cdn.example.test&url=%2Fapp.js%3Fv%3D2",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(
      "/v1/cache/alternates?url=%2fapp.js%3fv%3d2"
      "&hostname=cdn.example.test&scheme=http",
      fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, AlternatesRequiresUrlHostnameAndScheme) {
  // The daemon keys an entry on scheme + hostname + url; upstream, a
  // missing hostname would look up a host-less key and a missing scheme
  // would silently default to https.  The module requires all three.
  struct {
    const char* query;
    const char* missing;
  } cases[] = {
      {"", "url"},
      {"?hostname=www.example.test&scheme=https", "url"},
      {"?url=%2Fhero.png&scheme=https", "hostname"},
      {"?url=%2Fhero.png&hostname=www.example.test", "scheme"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"missing_parameter\""))
        << c.query;
    EXPECT_THAT(buffer, ::testing::HasSubstr(
                            StrCat("\"parameter\":\"", c.missing, "\"")))
        << c.query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, AlternatesRejectsSmuggledUrlValues) {
  const GoogleString cases[] = {
      "https%3A%2F%2Fwww.example.test%2Fhero.png",  // absolute, not a path
      "hero.png",                                   // no leading '/'
      "%2Fa%20b",                                   // space
      "%2Fa+b",                                     // '+' decodes to space
      "%2Fa%00",                                    // NUL
      "%2Fa%0Ab",                                   // control byte
      "%2Fa%7F",                                    // DEL
      "%2Fa%C0%AE",                                 // overlong UTF-8
      "%2Fa%E2%80%8B",                              // non-ASCII
      "%2Fa%23f",                                   // '#'
      "",                                           // empty
      StrCat("%2F", GoogleString(2048, 'a')),       // 2049 bytes decoded
  };
  for (const GoogleString& url_param : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates?url=",
               url_param, kHeroEntry),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << url_param;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << url_param;
    EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"invalid_parameter\""))
        << url_param;
    EXPECT_THAT(buffer, ::testing::HasSubstr("\"parameter\":\"url\""))
        << url_param;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);

  // The boundary: exactly 2048 decoded bytes pass.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
             "alternates?url=%2F",
             GoogleString(2047, 'a'), kHeroEntry),
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
}

TEST_F(AdminSiteDaemonTest, AlternatesRejectsValuelessAndDuplicateUrl) {
  for (const char* query :
       {"?url&hostname=www.example.test&scheme=https",
        "?url=%2Fa.png&url=%2Fb.png&hostname=www.example.test&scheme=https",
        "?url=%2Fa.png&hostname=www.example.test&hostname=evil.test"
        "&scheme=https"}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates",
               query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << query;
    EXPECT_THAT(buffer, ::testing::HasSubstr("\"error\":\"invalid_parameter\""))
        << query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, AlternatesSchemeMustBeHttpOrHttps) {
  for (const char* scheme : {"ftp", "HTTP", "https%00", ""}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates?url=%2Fhero.png&hostname=www.example.test"
               "&scheme=",
               scheme),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << scheme;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << scheme;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

// The optimizer stores entries per site: a 64-lowercase-hex `site` is
// forwarded upstream (after scheme, before the numeric parameters).
constexpr char kSiteHex[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

TEST_F(AdminSiteDaemonTest, AlternatesForwardsSite) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
             "alternates?site=",
             kSiteHex,
             "&scheme=https&hostname=www.example.test"
             "&url=%2Fhero.png"),
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(StrCat("/v1/cache/alternates?url=%2fhero.png"
                   "&hostname=www.example.test&scheme=https&site=",
                   kSiteHex),
            fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, AlternatesWithoutSiteIsUnchangedUpstream) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/alternates"
      "?url=%2Fhero.png&hostname=www.example.test&scheme=https",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(
      "/v1/cache/alternates?url=%2fhero.png&hostname=www.example.test"
      "&scheme=https",
      fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, SiteMustBe64LowercaseHex) {
  const GoogleString upper = [] {
    GoogleString s(kSiteHex);
    s[10] = 'A';
    return s;
  }();
  const GoogleString short_site(kSiteHex, 63);
  const GoogleString long_site = StrCat(kSiteHex, "0");
  const GoogleString non_hex = [] {
    GoogleString s(kSiteHex);
    s[0] = 'g';
    return s;
  }();
  // Each leaf gets only the parameters it allows, so the 400 can only come
  // from the site check.
  struct {
    const char* leaf;
    const char* params;
  } leaves[] = {
      {"cache/alternates",
       "?url=%2Fhero.png&hostname=www.example.test&scheme=https&site="},
      {"cache/content",
       "?url=%2Fhero.png&hostname=www.example.test&scheme=https"
       "&alternate_id=3&site="},
      {"cache/urls", "?limit=50&site="},
  };
  for (const auto& l : leaves) {
    for (const GoogleString& site :
         {upper, short_site, long_site, non_hex, GoogleString(),
          GoogleString("..%2f..%2f")}) {
      GoogleString buffer;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          StrCat("http://localhost/pagespeed_global_admin/v1/daemon/", l.leaf,
                 l.params, site),
          RequestHeaders::kGet, &buffer);
      ASSERT_TRUE(fetch->done()) << l.leaf << " " << site;
      EXPECT_EQ(HttpStatus::kBadRequest,
                fetch->response_headers()->status_code())
          << l.leaf << " " << site;
      EXPECT_THAT(buffer,
                  ::testing::HasSubstr("\"error\":\"invalid_parameter\""))
          << l.leaf << " " << site;
      EXPECT_THAT(buffer, ::testing::HasSubstr("\"parameter\":\"site\""))
          << l.leaf << " " << site;
    }
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, ContentForwardsSite) {
  fake_reader_->content_type_ = "image/png";
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
             "content?alternate_id=3&site=",
             kSiteHex,
             "&scheme=https&hostname=www.example.test"
             "&url=%2Fhero.png"),
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(StrCat("/v1/cache/content?url=%2fhero.png"
                   "&hostname=www.example.test&scheme=https&site=",
                   kSiteHex, "&alternate_id=3"),
            fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, UrlsListingForwardsSiteFilter) {
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/urls"
             "?limit=50&site=",
             kSiteHex),
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(StrCat("/v1/cache/urls?site=", kSiteHex, "&limit=50"),
            fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, AlternatesIsWholeServerConsoleOnly) {
  const GoogleString url = StrCat(
      "http://example.com/pagespeed_admin/v1/daemon/cache/"
      "alternates?url=%2Fhero.png",
      kHeroEntry);
  for (RequestHeaders::Method method :
       {RequestHeaders::kGet, RequestHeaders::kHead}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), url, method, &buffer,
                                false /* vhost */);
    ASSERT_TRUE(fetch->done()) << url;
    EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code())
        << url << " method=" << static_cast<int>(method);
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, AlternatesUpstream404BecomesNoRecordReturned) {
  // "No alternates found for URL" is the per-URL answer (every supported
  // optimizer serves the route): the optimizer returned no record.  The
  // module answers with its OWN reason code, which does not claim the URL
  // was never stored, and drops the daemon's body: the console never
  // decides a state from text an untrusted socket peer controls.
  fake_reader_->hold_path_ =
      "/v1/cache/alternates?url=%2fnone.png"
      "&hostname=www.example.test&scheme=https";
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
             "alternates?url=%2Fnone.png",
             kHeroEntry),
      RequestHeaders::kGet, &buffer);
  ASSERT_FALSE(fetch->done());  // held upstream
  ASSERT_TRUE(fake_reader_->held_fetch_ != nullptr);
  fake_reader_->CompleteWithStatus(
      404, "{\"error\":\"No alternates found for URL Unknown\"}");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"no_record_returned\"}", buffer);
  EXPECT_THAT(buffer, ::testing::Not(::testing::HasSubstr("No alternates")));
  EXPECT_STREQ("application/json", fetch->response_headers()->Lookup1(
                                       HttpAttributes::kContentType));
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_FALSE(fetch->response_headers()->Has("X-Upstream-Only"));
}

TEST_F(AdminSiteDaemonTest, PerUrlUpstream404AnswerIgnoresTheDaemonBody) {
  // Whatever the optimizer's 404 body says on a per-URL leaf -- its
  // "not found" for a missing entry, a lookup that failed another way, or
  // no body at all -- the module's answer is the same reason code: the
  // optimizer returned no record.  Nothing of the body reaches the client,
  // and no answer says the URL is absent from the index.
  for (const char* body :
       {"{\"error\":\"No alternates found for URL\"}",
        "{\"error\":\"not_in_index\"}", "{\"error\":\"Not found\"}",
        ""}) {
    fake_reader_->held_fetch_ = nullptr;
    fake_reader_->hold_path_ =
        "/v1/cache/alternates?url=%2fnone.png"
        "&hostname=www.example.test&scheme=https";
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "alternates?url=%2Fnone.png",
               kHeroEntry),
        RequestHeaders::kGet, &buffer);
    ASSERT_FALSE(fetch->done()) << body;
    ASSERT_TRUE(fake_reader_->held_fetch_ != nullptr) << body;
    fake_reader_->CompleteWithStatus(404, body);
    ASSERT_TRUE(fetch->done()) << body;
    EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code())
        << body;
    EXPECT_EQ("{\"error\":\"no_record_returned\"}", buffer) << body;
  }
}

TEST_F(AdminSiteDaemonTest, JsonLeavesStateTheJsonCap) {
  for (const char* url :
       {"http://localhost/pagespeed_global_admin/v1/daemon/health",
        "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls"}) {
    GoogleString buffer;
    auto fetch =
        FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << url;
    EXPECT_EQ(kMaxJsonResponseBytes, fake_reader_->last_max_bytes_) << url;
  }
}

TEST_F(AdminSiteDaemonTest, EveryReadFailureIsDaemonUnreachableOnJsonLeaves) {
  // A JSON answer over its cap is as unusable as no answer: the JSON
  // leaves keep one failure state, whatever the reason.
  fake_reader_->fail_ = true;
  for (DaemonReadFailure reason :
       {DaemonReadFailure::kDisabled, DaemonReadFailure::kTimeout,
        DaemonReadFailure::kDisconnected, DaemonReadFailure::kTooLarge}) {
    fake_reader_->fail_reason_ = reason;
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/stats",
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code())
        << static_cast<int>(reason);
    EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer)
        << static_cast<int>(reason);
  }
}

// The content leaf's request for alternate 3 of the realistic entry.
constexpr char kHeroContent[] =
    "http://localhost/pagespeed_global_admin/v1/daemon/cache/content"
    "?url=%2Fhero.png&hostname=www.example.test&scheme=https&alternate_id=3";
constexpr char kHeroContentUpstream[] =
    "/v1/cache/content?url=%2fhero.png&hostname=www.example.test"
    "&scheme=https&alternate_id=3";
constexpr char kContentCsp[] =
    "sandbox; default-src 'none'; frame-ancestors 'none'";

// Every cache/content response, success or error, is inert and
// same-origin only.
void ExpectContentHardening(StringAsyncFetch& fetch,
                            const GoogleString& label) {
  ResponseHeaders* h = fetch.response_headers();
  EXPECT_STREQ(kContentCsp, h->Lookup1("Content-Security-Policy")) << label;
  EXPECT_STREQ("nosniff", h->Lookup1("X-Content-Type-Options")) << label;
  EXPECT_STREQ("same-origin", h->Lookup1("Cross-Origin-Resource-Policy"))
      << label;
  EXPECT_EQ("no-store, private", h->LookupJoined(HttpAttributes::kCacheControl))
      << label;
}

TEST_F(AdminSiteDaemonTest, ContentRebuildsTheQuery) {
  fake_reader_->content_type_ = "image/png";
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/content"
      "?alternate_id=3&scheme=https&hostname=www.example.test"
      "&url=%2Fhero.png%3Fv%3D2",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(
      "/v1/cache/content?url=%2fhero.png%3fv%3d2"
      "&hostname=www.example.test&scheme=https&alternate_id=3",
      fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, ContentRequiresUrlHostnameSchemeAndAlternateId) {
  struct {
    const char* query;
    const char* missing;
  } cases[] = {
      {"", "url"},
      {"?url=%2Fhero.png&hostname=www.example.test&scheme=https",
       "alternate_id"},
      {"?alternate_id=3&url=%2Fhero.png&hostname=www.example.test", "scheme"},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "content",
               c.query),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.query;
    EXPECT_EQ(HttpStatus::kBadRequest, fetch->response_headers()->status_code())
        << c.query;
    EXPECT_THAT(buffer, ::testing::HasSubstr(
                            StrCat("\"parameter\":\"", c.missing, "\"")))
        << c.query;
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, ContentAlternateIdBounds) {
  fake_reader_->content_type_ = "image/png";
  struct {
    const char* id;
    int expected_status;
  } cases[] = {
      {"0", 200},  {"255", 200}, {"256", 400},
      {"-1", 400}, {"abc", 400}, {"", 400},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/cache/"
               "content?url=%2Fhero.png&hostname=www.example.test"
               "&scheme=https&alternate_id=",
               c.id),
        RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.id;
    EXPECT_EQ(c.expected_status, fetch->response_headers()->status_code())
        << c.id;
  }
}

TEST_F(AdminSiteDaemonTest, ContentIsWholeServerConsoleOnly) {
  for (RequestHeaders::Method method :
       {RequestHeaders::kGet, RequestHeaders::kHead}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        "http://example.com/pagespeed_admin/v1/daemon/cache/content"
        "?url=%2Fhero.png&hostname=www.example.test&scheme=https"
        "&alternate_id=3",
        method, &buffer, false /* vhost */);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kForbidden, fetch->response_headers()->status_code())
        << static_cast<int>(method);
    ExpectContentHardening(*fetch, "per-vhost");
  }
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest, ContentServesAllowedImageTypes) {
  struct {
    const char* media_type;
    const char* ext;
  } cases[] = {
      {"image/png", "png"},   {"image/jpeg", "jpg"},  {"image/gif", "gif"},
      {"image/webp", "webp"}, {"image/avif", "avif"},
  };
  for (const auto& c : cases) {
    fake_reader_->content_type_ = c.media_type;
    fake_reader_->body_ = "IMAGE-BYTES";
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << c.media_type;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
        << c.media_type;
    EXPECT_EQ("IMAGE-BYTES", buffer) << c.media_type;
    EXPECT_STREQ(c.media_type, fetch->response_headers()->Lookup1(
                                   HttpAttributes::kContentType))
        << c.media_type;
    const char* disposition =
        fetch->response_headers()->Lookup1("Content-Disposition");
    ASSERT_TRUE(disposition != nullptr) << c.media_type;
    EXPECT_EQ(StrCat("inline; filename=\"variant-3.", c.ext, "\""),
              GoogleString(disposition));
    ExpectContentHardening(*fetch, c.media_type);
    EXPECT_FALSE(fetch->response_headers()->Has("X-Upstream-Only"));
  }
  EXPECT_EQ(kHeroContentUpstream, fake_reader_->last_daemon_path_);
}

TEST_F(AdminSiteDaemonTest, ContentDropsMediaTypeParameters) {
  for (const char* upstream_type :
       {"image/png; charset=binary", " IMAGE/PNG ;x=y", "Image/Png"}) {
    fake_reader_->content_type_ = upstream_type;
    fake_reader_->body_ = "PNG-BYTES";
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << upstream_type;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
        << upstream_type;
    EXPECT_STREQ("image/png", fetch->response_headers()->Lookup1(
                                  HttpAttributes::kContentType))
        << upstream_type;
    EXPECT_EQ("PNG-BYTES", buffer) << upstream_type;
  }
}

TEST_F(AdminSiteDaemonTest, ContentRejectsActiveContentTypes) {
  // text/html and SVG are active content; octet-stream is the daemon's own
  // fallback; a missing, empty or duplicated Content-Type is no media type
  // at all -- none may render in the admin origin.
  struct {
    const char* first;
    const char* second;
  } cases[] = {
      {"text/html", ""},
      {"image/svg+xml", ""},
      {"application/octet-stream", ""},
      {"", ""},
      {"image/pngx", ""},
      {"image/png", "text/html"},
  };
  for (const auto& c : cases) {
    fake_reader_->content_type_ = c.first;
    fake_reader_->second_content_type_ = c.second;
    fake_reader_->body_ = "ACTIVE-BYTES";
    const GoogleString label = StrCat(c.first, " / ", c.second);
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << label;
    EXPECT_EQ(HttpStatus::kUnsupportedMediaType,
              fetch->response_headers()->status_code())
        << label;
    EXPECT_EQ("{\"error\":\"unsupported_content_type\"}", buffer) << label;
    EXPECT_STREQ("application/json", fetch->response_headers()->Lookup1(
                                         HttpAttributes::kContentType))
        << label;
    ExpectContentHardening(*fetch, label);
  }

  // No Content-Type header at all: the daemon named no media type.
  fake_reader_->content_type_ = "image/png";
  fake_reader_->second_content_type_.clear();
  fake_reader_->omit_content_type_ = true;
  GoogleString buffer;
  auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kUnsupportedMediaType,
            fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"unsupported_content_type\"}", buffer);
  ExpectContentHardening(*fetch, "absent");
}

TEST_F(AdminSiteDaemonTest, ContentNon200NeverPassesUpstreamBytes) {
  // Only a gated 200 serves upstream bytes.  Any other upstream status is
  // answered by the module itself -- the daemon's body never reaches the
  // client, whatever its type.
  fake_reader_->content_type_ = "image/png";
  fake_reader_->body_ = "<script>alert(1)</script>";
  for (int status : {500, 206, 302, 503}) {
    fake_reader_->status_ = status;
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                RequestHeaders::kGet, &buffer);
    ASSERT_TRUE(fetch->done()) << status;
    EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code())
        << status;
    EXPECT_EQ("{\"error\":\"daemon_error\"}", buffer) << status;
    EXPECT_THAT(buffer, ::testing::Not(::testing::HasSubstr("script")))
        << status;
    ExpectContentHardening(*fetch, IntegerToString(status));
  }
}

TEST_F(AdminSiteDaemonTest, ContentErrorResponsesCarryHardeningHeaders) {
  struct {
    const char* label;
    const char* url;
    RequestHeaders::Method method;
    int status;
  } cases[] = {
      {"bad id",
       "http://localhost/pagespeed_global_admin/v1/daemon/cache/content"
       "?url=%2Fhero.png&hostname=www.example.test&scheme=https"
       "&alternate_id=999",
       RequestHeaders::kGet, HttpStatus::kBadRequest},
      {"missing param",
       "http://localhost/pagespeed_global_admin/v1/daemon/cache/content"
       "?url=%2Fhero.png",
       RequestHeaders::kGet, HttpStatus::kBadRequest},
      {"unknown param",
       "http://localhost/pagespeed_global_admin/v1/daemon/cache/content"
       "?evil=1",
       RequestHeaders::kGet, HttpStatus::kBadRequest},
      {"post", kHeroContent, RequestHeaders::kPost,
       HttpStatus::kMethodNotAllowed},
  };
  for (const auto& c : cases) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), c.url, c.method, &buffer);
    ASSERT_TRUE(fetch->done()) << c.label;
    EXPECT_EQ(c.status, fetch->response_headers()->status_code()) << c.label;
    ExpectContentHardening(*fetch, c.label);
  }
  EXPECT_EQ(0, fake_reader_->call_count_);

  // The daemon's per-URL 404 and a transport failure, synchronously.
  fake_reader_->status_ = 404;
  GoogleString buffer404;
  auto not_found = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                  RequestHeaders::kGet, &buffer404);
  EXPECT_EQ(HttpStatus::kNotFound,
            not_found->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"no_record_returned\"}", buffer404);
  ExpectContentHardening(*not_found, "404");

  fake_reader_->fail_ = true;
  GoogleString buffer502;
  auto failed = FetchAdminPage(daemon_site_.get(), kHeroContent,
                               RequestHeaders::kGet, &buffer502);
  EXPECT_EQ(HttpStatus::kBadGateway, failed->response_headers()->status_code());
  ExpectContentHardening(*failed, "502");

  // No transport at all.
  AdminSite no_reader(timer(), message_handler(), nullptr);
  GoogleString buffer503;
  auto unconfigured = FetchAdminPage(&no_reader, kHeroContent,
                                     RequestHeaders::kGet, &buffer503);
  EXPECT_EQ(HttpStatus::kUnavailable,
            unconfigured->response_headers()->status_code());
  ExpectContentHardening(*unconfigured, "503");
}

TEST_F(AdminSiteDaemonTest, ContentOverTheCapIsContentTooLarge) {
  // The reader observed a body over the content cap: a JSON error, never
  // the bytes that arrived before it.
  fake_reader_->hold_path_ = kHeroContentUpstream;
  GoogleString buffer;
  auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &buffer);
  ASSERT_FALSE(fetch->done());  // held upstream
  ASSERT_TRUE(fake_reader_->held_fetch_ != nullptr);
  fake_reader_->held_fetch_->response_headers()->set_status_code(
      HttpStatus::kOK);
  fake_reader_->held_fetch_->response_headers()->Add(
      HttpAttributes::kContentType, "image/png");
  fake_reader_->held_fetch_->Write("partial-bytes", message_handler());
  fake_reader_->Fail(DaemonReadFailure::kTooLarge);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"content_too_large\"}", buffer);
  ExpectContentHardening(*fetch, "too large");
}

TEST_F(AdminSiteDaemonTest, ContentOrdinaryFailuresStayDaemonUnreachable) {
  // A status (and even some bytes) can precede an ordinary failure: only
  // the reader's observed kTooLarge means "too large".
  struct {
    DaemonReadFailure reason;
    int status;         // set before the failure (0: none)
    const char* bytes;  // written before the failure
  } cases[] = {
      {DaemonReadFailure::kTimeout, HttpStatus::kOK, "partial-bytes"},
      {DaemonReadFailure::kDisconnected, HttpStatus::kOK, "partial-bytes"},
      {DaemonReadFailure::kDisconnected, 0, ""},
      {DaemonReadFailure::kDisabled, HttpStatus::kBadGateway, ""},
  };
  fake_reader_->hold_path_ = kHeroContentUpstream;
  for (const auto& c : cases) {
    const GoogleString label = IntegerToString(static_cast<int>(c.reason));
    GoogleString buffer;
    auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                                RequestHeaders::kGet, &buffer);
    ASSERT_FALSE(fetch->done()) << label;
    if (c.status != 0) {
      fake_reader_->held_fetch_->response_headers()->set_status_code(c.status);
    }
    if (*c.bytes != '\0') {
      fake_reader_->held_fetch_->Write(c.bytes, message_handler());
    }
    fake_reader_->Fail(c.reason);
    ASSERT_TRUE(fetch->done()) << label;
    EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code())
        << label;
    EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer) << label;
  }
}

TEST_F(AdminSiteDaemonTest, ContentHeadForwardsHeadersNoBody) {
  fake_reader_->content_type_ = "image/webp";
  fake_reader_->body_ = "WEBP-BYTES";
  GoogleString buffer;
  auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kHead, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_TRUE(buffer.empty());
  EXPECT_STREQ("image/webp", fetch->response_headers()->Lookup1(
                                 HttpAttributes::kContentType));
  ExpectContentHardening(*fetch, "head");
}

TEST_F(AdminSiteDaemonTest, ContentUsesTheContentCapJsonLeavesTheJsonCap) {
  fake_reader_->content_type_ = "image/png";
  GoogleString buffer;
  auto fetch = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(kMaxContentResponseBytes, fake_reader_->last_max_bytes_);
  GoogleString buffer2;
  auto fetch2 = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/alternates"
      "?url=%2Fhero.png&hostname=www.example.test&scheme=https",
      RequestHeaders::kGet, &buffer2);
  ASSERT_TRUE(fetch2->done());
  EXPECT_EQ(kMaxJsonResponseBytes, fake_reader_->last_max_bytes_);
}

TEST_F(AdminSiteDaemonTest, ContentAdmitsTwoConcurrentReadsThirdIs429) {
  // The console loads variant previews in parallel: the content leaf
  // admits two concurrent reads (bounding the buffered bytes to 2 x the
  // content cap per process); a JSON leaf keeps its single slot.
  fake_reader_->hold_path_ = kHeroContentUpstream;
  fake_reader_->content_type_ = "image/png";
  fake_reader_->body_ = "PNG-BYTES";
  GoogleString b1, b2, b3;
  auto first = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &b1);
  auto second = FetchAdminPage(daemon_site_.get(), kHeroContent,
                               RequestHeaders::kGet, &b2);
  ASSERT_FALSE(first->done());
  ASSERT_FALSE(second->done());
  auto third = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &b3);
  ASSERT_TRUE(third->done());
  EXPECT_EQ(429, third->response_headers()->status_code());
  ExpectContentHardening(*third, "429");
  EXPECT_EQ(2, fake_reader_->call_count_);

  const char kAlternates[] =
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/alternates"
      "?url=%2Fhero.png&hostname=www.example.test&scheme=https";
  fake_reader_->hold_path_ =
      "/v1/cache/alternates?url=%2fhero.png&hostname=www.example.test"
      "&scheme=https";
  GoogleString a1, a2;
  auto json_first = FetchAdminPage(daemon_site_.get(), kAlternates,
                                   RequestHeaders::kGet, &a1);
  ASSERT_FALSE(json_first->done());
  auto json_second = FetchAdminPage(daemon_site_.get(), kAlternates,
                                    RequestHeaders::kGet, &a2);
  ASSERT_TRUE(json_second->done());
  EXPECT_EQ(429, json_second->response_headers()->status_code());

  // Every held read completes and frees its slot.
  fake_reader_->CompleteAllHeld();
  ASSERT_TRUE(first->done());
  ASSERT_TRUE(second->done());
  ASSERT_TRUE(json_first->done());
  EXPECT_EQ(HttpStatus::kOK, first->response_headers()->status_code());
  EXPECT_EQ("PNG-BYTES", b1);
  EXPECT_EQ("PNG-BYTES", b2);
  fake_reader_->hold_path_.clear();
  GoogleString b4;
  auto fourth = FetchAdminPage(daemon_site_.get(), kHeroContent,
                               RequestHeaders::kGet, &b4);
  ASSERT_TRUE(fourth->done());
  EXPECT_EQ(HttpStatus::kOK, fourth->response_headers()->status_code());
}

TEST_F(AdminSiteDaemonTest, ContentSlotsAreSharedAcrossAdminSites) {
  // There is one AdminSite (and daemon handler) per server context, i.e.
  // per virtual host.  The two content slots bound the buffered bytes per
  // PROCESS, so a second site cannot open two more while the first holds
  // both.
  auto* other_reader = new FakeDaemonReader(message_handler());
  AdminSite other_site(timer(), message_handler(), other_reader);  // owns it
  other_reader->content_type_ = "image/png";
  other_reader->body_ = "OTHER-BYTES";

  fake_reader_->hold_path_ = kHeroContentUpstream;
  fake_reader_->content_type_ = "image/png";
  fake_reader_->body_ = "PNG-BYTES";
  GoogleString b1, b2;
  auto first = FetchAdminPage(daemon_site_.get(), kHeroContent,
                              RequestHeaders::kGet, &b1);
  auto second = FetchAdminPage(daemon_site_.get(), kHeroContent,
                               RequestHeaders::kGet, &b2);
  ASSERT_FALSE(first->done());
  ASSERT_FALSE(second->done());
  EXPECT_EQ(2, AdminDaemonHandler::ContentReadsInFlightForTesting());

  // The other site's own handler has no read in flight, yet the process
  // has no content slot left.
  GoogleString b3;
  auto other =
      FetchAdminPage(&other_site, kHeroContent, RequestHeaders::kGet, &b3);
  ASSERT_TRUE(other->done());
  EXPECT_EQ(429, other->response_headers()->status_code());
  ExpectContentHardening(*other, "429 other site");
  EXPECT_EQ(0, other_reader->call_count_);

  // The JSON leaves keep per-handler slots: unaffected.
  GoogleString a1;
  auto json = FetchAdminPage(
      &other_site,
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/alternates"
      "?url=%2Fhero.png&hostname=www.example.test&scheme=https",
      RequestHeaders::kGet, &a1);
  ASSERT_TRUE(json->done());
  EXPECT_EQ(HttpStatus::kOK, json->response_headers()->status_code());

  // Completing the held reads frees the process-wide slots.
  fake_reader_->CompleteAllHeld();
  other_reader->CompleteAllHeld();
  ASSERT_TRUE(first->done());
  ASSERT_TRUE(second->done());
  EXPECT_EQ(0, AdminDaemonHandler::ContentReadsInFlightForTesting());

  // The earlier 429 on other_site must have rolled back the per-handler
  // slot it took before the process-wide slot refused it -- not leaked
  // it.  Prove that by having other_site take BOTH of its own slots at
  // once: if the per-vhost rollback were lost, the earlier 429 would
  // have left other_site's per-handler counter at 1 (of 2), and only
  // one of these two reads would be admitted.
  other_reader->hold_path_ = kHeroContentUpstream;
  GoogleString b4, b5;
  auto again =
      FetchAdminPage(&other_site, kHeroContent, RequestHeaders::kGet, &b4);
  auto again2 =
      FetchAdminPage(&other_site, kHeroContent, RequestHeaders::kGet, &b5);
  // EXPECT, not ASSERT: even if a slot leaked and one of these came back
  // 429 immediately, CompleteAllHeld() below must still run so the held
  // one (if any) does not linger into later tests' leak checks.
  EXPECT_FALSE(again->done());
  EXPECT_FALSE(again2->done());
  other_reader->CompleteAllHeld();
  ASSERT_TRUE(again->done());
  ASSERT_TRUE(again2->done());
  EXPECT_EQ(HttpStatus::kOK, again->response_headers()->status_code());
  EXPECT_EQ(HttpStatus::kOK, again2->response_headers()->status_code());
  EXPECT_EQ("OTHER-BYTES", b4);
  EXPECT_EQ("OTHER-BYTES", b5);
  EXPECT_EQ(0, AdminDaemonHandler::ContentReadsInFlightForTesting());
}

TEST_F(AdminSiteDaemonTest, CrossSiteSecFetchSiteIsRefusedOnWholeServerLeaves) {
  // The three leaves whose data spans every virtual host also refuse a
  // cross-site browser request outright, before any parameter is looked
  // at or the daemon is contacted.
  const GoogleString alternates_url = StrCat(
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/"
      "alternates?url=%2Fhero.png",
      kHeroEntry);
  struct {
    const char* label;
    const char* url;
    bool content_leaf;
  } leaves[] = {
      {"urls", "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls",
       false},
      {"alternates", alternates_url.c_str(), false},
      {"content", kHeroContent, true},
  };
  for (const auto& leaf : leaves) {
    for (const char* site : {"cross-site", "same-site"}) {
      for (RequestHeaders::Method method :
           {RequestHeaders::kGet, RequestHeaders::kHead}) {
        const GoogleString label =
            StrCat(leaf.label, " ", site, " ",
                   IntegerToString(static_cast<int>(method)));
        GoogleString buffer;
        auto fetch = FetchAdminPage(daemon_site_.get(), leaf.url, method,
                                    &buffer, true /* is_global */,
                                    nullptr /* x_requested_with */, site);
        ASSERT_TRUE(fetch->done()) << label;
        EXPECT_EQ(HttpStatus::kForbidden,
                  fetch->response_headers()->status_code())
            << label;
        if (method == RequestHeaders::kGet) {
          EXPECT_EQ("{\"error\":\"cross_site_request\"}", buffer) << label;
        } else {
          // A HEAD request never carries a body, even for an error
          // response.
          EXPECT_TRUE(buffer.empty()) << label;
        }
        if (leaf.content_leaf) {
          ExpectContentHardening(*fetch, label);
        } else {
          EXPECT_EQ("no-store, private",
                    fetch->response_headers()->LookupJoined(
                        HttpAttributes::kCacheControl))
              << label;
          EXPECT_STREQ("nosniff", fetch->response_headers()->Lookup1(
                                      "X-Content-Type-Options"))
              << label;
          EXPECT_STREQ("same-origin", fetch->response_headers()->Lookup1(
                                          "Cross-Origin-Resource-Policy"))
              << label;
        }
      }
    }
  }
  // No upstream call on refusal, for any of the leaves/values/methods above.
  EXPECT_EQ(0, fake_reader_->call_count_);
}

TEST_F(AdminSiteDaemonTest,
       SameOriginNoneOrAbsentSecFetchSiteIsAllowedOnWholeServerLeaves) {
  // Same-origin and top-level navigations (Sec-Fetch-Site: same-origin or
  // none) are allowed, and so is a request with no Sec-Fetch-Site header
  // at all (a non-browser client, e.g. monitoring).
  fake_reader_->content_type_ = "image/png";
  fake_reader_->body_ = "OK-BYTES";
  const GoogleString alternates_url = StrCat(
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/"
      "alternates?url=%2Fhero.png",
      kHeroEntry);
  const char* urls[] = {
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/urls",
      alternates_url.c_str(),
      kHeroContent,
  };
  for (const char* url : urls) {
    for (const char* site :
         {"same-origin", "none", static_cast<const char*>(nullptr)}) {
      for (RequestHeaders::Method method :
           {RequestHeaders::kGet, RequestHeaders::kHead}) {
        const GoogleString label =
            StrCat(url, " ", site == nullptr ? "absent" : site, " ",
                   IntegerToString(static_cast<int>(method)));
        GoogleString buffer;
        auto fetch = FetchAdminPage(daemon_site_.get(), url, method, &buffer,
                                    true /* is_global */,
                                    nullptr /* x_requested_with */, site);
        ASSERT_TRUE(fetch->done()) << label;
        EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
            << label;
      }
    }
  }
}

TEST_F(AdminSiteDaemonTest, SecFetchSiteGateDoesNotApplyToPerVhostLeaves) {
  // health/stats/cooldowns are unaffected: the cross-site gate only
  // applies to the three leaves whose data spans every virtual host.
  for (const char* suffix : {"health", "stats", "cooldowns"}) {
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://localhost/pagespeed_admin/v1/daemon/", suffix),
        RequestHeaders::kGet, &buffer, true /* is_global */,
        nullptr /* x_requested_with */, "cross-site");
    ASSERT_TRUE(fetch->done()) << suffix;
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
        << suffix;
  }
}

TEST_F(AdminSiteDaemonTest, DotSegmentsAreResolvedBeforeDispatch) {
  // GoogleUrl resolves "." and ".." before the dispatch sees the path, so
  // a dot segment can only ever land on a path a client could name
  // directly: "cache/./urls" IS the table leaf (proxied to its own
  // upstream path), and "cache/../../config" climbs out of v1/daemon to
  // the module's own config leaf -- never to the daemon.
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/./urls",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("/v1/cache/urls", fake_reader_->last_daemon_path_);
  EXPECT_EQ(1, fake_reader_->call_count_);

  GoogleString buffer2;
  auto fetch2 = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cache/../../config",
      RequestHeaders::kGet, &buffer2);
  ASSERT_TRUE(fetch2->done());
  EXPECT_THAT(buffer2, ::testing::HasSubstr("\"config\":\""));
  EXPECT_EQ(1, fake_reader_->call_count_);  // unchanged: not proxied
}

TEST_F(AdminSiteDaemonTest, NoReaderMeansDaemonUnreachable) {
  // The fixture's admin_site_ has a null DaemonReader (this port/context has
  // no daemon transport, or the socket path is empty): no transport to fail,
  // so this is "not configured" (503), not "unreachable" (502).
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      admin_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kUnavailable, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer, ::testing::HasSubstr("daemon_not_configured"));
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
}

TEST_F(AdminSiteDaemonTest, UpstreamFailureIs502) {
  fake_reader_->fail_ = true;
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/stats",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer, ::testing::HasSubstr("daemon_unreachable"));
}

TEST_F(AdminSiteDaemonTest, NoTransportIs503NotConfigured) {
  AdminSite no_reader(timer(), message_handler(), nullptr);
  GoogleString body;
  auto fetch = FetchAdminPage(
      &no_reader, "http://example.com/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(503, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("daemon_not_configured"));
}

TEST_F(AdminSiteDaemonTest, TransportFailureIs502Unreachable) {
  // Held (not auto-completed) so fake_reader_->Fail() below completes it as
  // a genuine transport failure, distinct from UpstreamFailureIs502 above
  // (which fails synchronously inside Get()).
  fake_reader_->hold_path_ = "/v1/health";
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &body);
  fake_reader_->Fail();  // completes the pending fetch with success=false
  EXPECT_EQ(502, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("daemon_unreachable"));
}

TEST_F(AdminSiteDaemonTest, Upstream404BecomesEndpointUnsupported) {
  fake_reader_->hold_path_ = "/v1/cache/cooldowns";
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_admin/v1/daemon/cooldowns",
                     RequestHeaders::kGet, &body);
  fake_reader_->CompleteWithStatus(404, "{\"error\":\"not found\"}");
  EXPECT_EQ(501, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("endpoint_unsupported_by_daemon"));
}

TEST_F(AdminSiteDaemonTest, UpstreamStatusAndBodyPassThroughContentTypePinned) {
  // Status and body pass through, but the Content-Type is pinned to
  // application/json: the socket peer is untrusted, and every daemon endpoint
  // serves JSON.  A spoofed text/html upstream must not render in the admin
  // origin.
  fake_reader_->status_ = 503;
  fake_reader_->content_type_ = "text/html";
  fake_reader_->body_ = "<script>alert(1)</script>";
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/stats",
      RequestHeaders::kGet, &buffer);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(503, fetch->response_headers()->status_code());
  EXPECT_EQ("<script>alert(1)</script>", buffer);
  const char* content_type =
      fetch->response_headers()->Lookup1(HttpAttributes::kContentType);
  ASSERT_TRUE(content_type != nullptr);
  EXPECT_STREQ("application/json", content_type);
}

TEST_F(AdminSiteDaemonTest, PerEndpointSlotsDoNotBlockEachOther) {
  fake_reader_->hold_path_ = "/v1/health";
  GoogleString buffer1, buffer2;
  auto first = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &buffer1);
  ASSERT_FALSE(first->done());  // held upstream
  // A different endpoint has its own slot and answers immediately.
  auto second = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_admin/v1/daemon/stats",
      RequestHeaders::kGet, &buffer2);
  ASSERT_TRUE(second->done());
  EXPECT_EQ(HttpStatus::kOK, second->response_headers()->status_code());
  ASSERT_TRUE(fake_reader_->held_fetch_ != nullptr);
  fake_reader_->CompleteHeld();
  ASSERT_TRUE(first->done());
}

// The /v1/license/* admin API is gone. Its former routes dispatch on their
// last segment, none of which is an admin leaf, so they answer 404 -- never a
// config dump, never a 5xx -- and a POST no longer meets a CSRF gate (403).
// The daemon proxy next to it is untouched.
TEST_F(AdminSiteDaemonTest, RetiredLicenseRoutesAnswer404) {
  for (const char* leaf : {"status", "apply", "activate", "consent"}) {
    for (RequestHeaders::Method method :
         {RequestHeaders::kGet, RequestHeaders::kPost}) {
      GoogleString buffer;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          StrCat("http://localhost/pagespeed_global_admin/v1/license/", leaf),
          method, &buffer);
      ASSERT_TRUE(fetch->done()) << leaf;
      EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code())
          << leaf << " method=" << static_cast<int>(method);
      EXPECT_THAT(buffer, ::testing::HasSubstr("\"success\":false")) << leaf;
      EXPECT_THAT(buffer, ::testing::Not(::testing::HasSubstr("CSRF"))) << leaf;
      EXPECT_EQ(0, fake_reader_->call_count_) << leaf;
    }
  }
}

TEST_F(AdminSiteDaemonTest, PurgeWithGetIs405) {
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_admin/cache?purge=*",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(405, fetch->response_headers()->status_code());
  EXPECT_STREQ("POST",
               fetch->response_headers()->Lookup1(HttpAttributes::kAllow));
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":false"));
}

TEST_F(AdminSiteDaemonTest, PurgeRefusesCrossOriginPost) {
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_admin/cache?purge=*",
      RequestHeaders::kPost, &body);
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("cross-origin"));
}

TEST_F(AdminSiteDaemonTest, DeleteWithGetIs405) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/"
                              "cache?url=http://example.com/x.css&Delete",
                              RequestHeaders::kGet, &body);
  EXPECT_EQ(405, fetch->response_headers()->status_code());
  EXPECT_STREQ("POST",
               fetch->response_headers()->Lookup1(HttpAttributes::kAllow));
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":false"));
}

TEST_F(AdminSiteDaemonTest, DeleteRefusesCrossOriginPost) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/"
                              "cache?url=http://example.com/x.css&Delete",
                              RequestHeaders::kPost, &body);
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("cross-origin"));
}

TEST_F(AdminSiteDaemonTest, RefusesDeleteWhenPurgeDisabled) {
  // Purge is disabled in the test options, so a cache-entry delete that
  // passes the method and origin gates is refused rather than performed.
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/"
                              "cache?url=http://example.com/x.css&Delete",
                              RequestHeaders::kPost, &body, false /* vhost */,
                              "XMLHttpRequest");
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(body, ::testing::HasSubstr("EnableCachePurge"));
  auto global = FetchAdminPage(daemon_site_.get(),
                               "http://example.com/pagespeed_global_admin/"
                               "cache?url=http://example.com/x.css&Delete",
                               RequestHeaders::kPost, &body, true /* global */,
                               "XMLHttpRequest");
  EXPECT_EQ(403, global->response_headers()->status_code());
}

TEST_F(AdminSiteDaemonTest, AllowsDeleteWhenPurgeEnabled) {
  EnableCachePurge();
  SystemServerContext* context = WiredServerContext();
  auto send = [&](StringPiece more_params) {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(
        StrCat("http://example.com/pagespeed_admin/"
               "cache?url=http://example.com/x.css",
               more_params));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    daemon_site_->AdminPage(
        false /* vhost */, gurl, query_params, rewrite_driver()->options(),
        nullptr /* cache_path */, &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, nullptr /* http_cache */,
        nullptr /* metadata_cache */, nullptr /* page_property_cache */,
        context, factory()->statistics(), factory()->statistics(),
        context->global_system_rewrite_options(), "" /* request_body */,
        StringPiece());
    mock_scheduler()->AwaitQuiescence();
    EXPECT_TRUE(fetch.done()) << more_params;
    EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code())
        << body;
    return body;
  };
  const GoogleString key = MetadataCacheKeyIn(send(""));
  ASSERT_FALSE(key.empty());
  lru_cache()->Put(key, SharedString("an entry"));

  // A lookup leaves the entry, a delete takes it out.
  const size_t deletes = lru_cache()->num_deletes();
  send("");
  EXPECT_EQ(deletes, lru_cache()->num_deletes());
  EXPECT_EQ(key, MetadataCacheKeyIn(send("&Delete")));
  EXPECT_EQ(deletes + 1, lru_cache()->num_deletes());
}

TEST_F(AdminSiteDaemonTest, VhostRefusesTargetsOnAnotherPort) {
  // A per-vhost console is scoped to the host and port it serves.
  for (const char* target :
       {"http://example.com:8081/x.css", "http://example.com:81/x.css"}) {
    GoogleString body;
    auto lookup = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://example.com/pagespeed_admin/cache?url=", target),
        RequestHeaders::kGet, &body, false /* vhost */);
    EXPECT_EQ(403, lookup->response_headers()->status_code()) << target;
    EXPECT_THAT(body, ::testing::HasSubstr("another host")) << target;
    body.clear();
    auto purge = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://example.com/pagespeed_admin/cache?purge=", target),
        RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
    EXPECT_EQ(403, purge->response_headers()->status_code()) << target;
    EXPECT_THAT(body, ::testing::HasSubstr("another host")) << target;
  }
  // The same port, spelled out or implied, stays in scope.
  GoogleString body;
  auto same = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com:8081/pagespeed_admin/cache?purge="
      "http://example.com:8081/x.css",
      RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
  EXPECT_EQ(200, same->response_headers()->status_code());
  body.clear();
  auto implied = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/cache?purge="
      "http://example.com:80/x.css",
      RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
  EXPECT_EQ(200, implied->response_headers()->status_code());
}

// Registry-driven: every option flagged secret must print as "***" in every
// admin output, so an option added later and flagged at registration is
// covered without touching this test.
TEST_F(AdminSiteDaemonTest, RedactsSecretOptions) {
  const char kMarker[] = "marker-value-8f3a";
  SystemRewriteOptions* global =
      static_cast<SystemServerContext*>(server_context_.get())
          ->global_system_rewrite_options();
  std::vector<GoogleString> secret_names;
  for (const RewriteOptions::OptionBase* option : global->all_options()) {
    if (option->is_secret()) {
      secret_names.push_back(GoogleString(option->option_name()));
    }
  }
  // The keys known today are flagged; the registry may hold more.
  for (const char* name :
       {RewriteOptions::kUrlSigningKey, RewriteOptions::kXPsaBlockingRewrite,
        RewriteOptions::kDownstreamCacheRebeaconingKey,
        RewriteOptions::kRequestOptionOverride,
        RewriteOptions::kStickyQueryParameters,
        RewriteOptions::kFetcherProxy}) {
    EXPECT_THAT(secret_names, ::testing::Contains(name));
  }
  for (const RewriteOptions::OptionBase* option : global->all_options()) {
    EXPECT_FALSE(option->is_secret() && option->property()->safe_to_print())
        << option->option_name();
  }
  for (const GoogleString& name : secret_names) {
    GoogleString msg;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              global->SetOptionFromName(name, kMarker, &msg))
        << name << ": " << msg;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              options()->SetOptionFromName(name, kMarker, &msg))
        << name << ": " << msg;
  }
  ASSERT_FALSE(secret_names.empty());
  EXPECT_THAT(global->OptionsToString(),
              ::testing::Not(::testing::HasSubstr(kMarker)));
  for (const GoogleString& name : secret_names) {
    EXPECT_THAT(
        global->OptionsToString(),
        ::testing::ContainsRegex(StrCat(name, " \\([a-z]+\\) +\\*\\*\\*")))
        << name;
  }
  struct {
    const char* url;
    bool is_global;
  } const kOutputs[] = {
      {"http://example.com/pagespeed_admin/config", false},
      {"http://example.com/pagespeed_global_admin/config", true},
  };
  for (const auto& output : kOutputs) {
    GoogleString body;
    auto fetch = FetchAdminPage(daemon_site_.get(), output.url,
                                RequestHeaders::kGet, &body, output.is_global);
    EXPECT_EQ(200, fetch->response_headers()->status_code()) << output.url;
    EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr(kMarker)))
        << output.url;
    EXPECT_THAT(body, ::testing::HasSubstr("***")) << output.url;
  }
  // The legacy statistics page serves the same configuration output.
  GoogleString body;
  StringAsyncFetch stats_fetch(rewrite_driver()->request_context(), &body);
  GoogleUrl stats_url("http://example.com/pagespeed_statistics?config");
  QueryParams stats_params;
  stats_params.ParseFromUrl(stats_url);
  SystemServerContext* system_context =
      static_cast<SystemServerContext*>(server_context_.get());
  daemon_site_->StatisticsPage(
      false /* vhost */, stats_params, rewrite_driver()->options(),
      &stats_fetch, nullptr /* system_caches */,
      nullptr /* filesystem_metadata_cache */, nullptr /* http_cache */,
      nullptr /* metadata_cache */, nullptr /* page_property_cache */,
      system_context, factory()->statistics(), factory()->statistics(),
      system_context->global_system_rewrite_options());
  EXPECT_THAT(body, ::testing::HasSubstr("\"config\""));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr(kMarker)));
  EXPECT_THAT(body, ::testing::HasSubstr("***"));
}

TEST_F(AdminSiteDaemonTest, GlobalPurgeOnlyFromGlobalAdmin) {
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_admin/cache?purge=*",
      RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("global admin"));
}

TEST_F(AdminSiteDaemonTest, GlobalPurgeAllAcceptedFromGlobalAdmin) {
  // A same-origin POST of purge=* on the global admin passes the method,
  // origin and scope gates.  Purge is disabled in the test options, so it
  // lands on the "not enabled" answer (200) -- never a 403 or 405.
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_global_admin/cache?purge=*",
      RequestHeaders::kPost, &body, true /* global */, "XMLHttpRequest");
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("Purging not enabled"));
}

TEST_F(AdminSiteDaemonTest, VhostPurgeWholeCacheSpellingsAreGlobalOnly) {
  // A per-vhost console refuses any target that would act as a whole-cache
  // purge, however spelled: a full URL on its own host, a path under it, a
  // relative reference, or a percent-encoded spelling.  The scope gates run
  // ahead of the purge-enabled check, so each one is a 403 (not the 200
  // "not enabled" answer) even though purging is off in the test options.
  for (const char* target :
       {"http://example.com/*", "http://example.com/x/*", "/x/*",
        "http%3A%2F%2Fexample.com%2Fy%2F%2A", "%2A"}) {
    GoogleString body;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://example.com/pagespeed_admin/cache?purge=", target),
        RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
    EXPECT_EQ(403, fetch->response_headers()->status_code()) << target;
    EXPECT_THAT(body, ::testing::HasSubstr("global admin")) << target;
  }
}

TEST_F(AdminSiteDaemonTest, VhostPurgeRefusesEveryTargetEndingInStar) {
  // Any target ending in '*' purges the whole cache, not a prefix of it:
  // the bare star, a host's root, and a path prefix alike.  A per-host
  // console refuses each of them and points at the global admin console.
  for (const char* target :
       {"*", "https://example.com/*", "https://example.com/a*"}) {
    GoogleString body;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://example.com/pagespeed_admin/cache?purge=", target),
        RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
    EXPECT_EQ(403, fetch->response_headers()->status_code()) << target;
    EXPECT_THAT(body, ::testing::HasSubstr("global admin")) << target;
  }
}

TEST_F(AdminSiteDaemonTest, VhostPurgeOwnHostSingleUrlStillReachesPurgeGate) {
  // An ordinary purge of a same-host URL still passes the scope gates, in
  // both spellings; with purging disabled it lands on the "not enabled"
  // answer (200), never a 403.
  for (const char* target : {"http://example.com/x.css", "/x.css"}) {
    GoogleString body;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        StrCat("http://example.com/pagespeed_admin/cache?purge=", target),
        RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
    EXPECT_EQ(200, fetch->response_headers()->status_code()) << target;
    EXPECT_THAT(body, ::testing::HasSubstr("Purging not enabled")) << target;
  }
}

TEST_F(AdminSiteDaemonTest, GlobalPurgeWildcardUrlAcceptedFromGlobalAdmin) {
  // The whole-server console's behaviour is unchanged: a URL spelling of the
  // whole-cache purge passes its gates and, with purging disabled in the
  // test options, lands on the "not enabled" answer (200).
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_global_admin/cache?purge="
      "http://example.com/x/*",
      RequestHeaders::kPost, &body, true /* global */, "XMLHttpRequest");
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("Purging not enabled"));
}

TEST_F(AdminSiteDaemonTest, VhostPurgeRejectsForeignHost) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/"
                              "cache?purge=http://other.example.org/x.css",
                              RequestHeaders::kPost, &body, false /* vhost */,
                              "XMLHttpRequest");
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("another host"));
}

TEST_F(AdminSiteDaemonTest, VhostPurgeSetListsOwnHostOnly) {
  // The purge set of a cache path holds every site's records.  A per-vhost
  // console lists its own host's records and the whole-cache line; the
  // global console lists them all.
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->UpdateCacheInvalidationTimestampMs(1000);
  CopyOnWrite<PurgeSet> purges(options->purge_set());
  purges.MakeWriteable()->Put("http://example.com/own.css", 2000);
  purges.MakeWriteable()->Put("http://EXAMPLE.com/upper.css", 2000);
  purges.MakeWriteable()->Put("http://example.com:8081/other-port.css", 2000);
  purges.MakeWriteable()->Put("http://other.example.org/theirs.css?k=v", 2000);
  ASSERT_TRUE(options->UpdateCachePurgeSet(purges));

  auto fetch_purge_set = [&](bool is_global, GoogleString* body,
                             const char* query = "purge_set") {
    StringAsyncFetch fetch(rewrite_driver()->request_context(), body);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    GoogleUrl gurl(
        StrCat("http://example.com/",
               is_global ? "pagespeed_global_admin" : "pagespeed_admin",
               "/cache?", query));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* system_server_context =
        static_cast<SystemServerContext*>(server_context_.get());
    daemon_site_->AdminPage(
        is_global, gurl, query_params, options.get(), nullptr /* cache_path */,
        &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, nullptr /* http_cache */,
        nullptr /* metadata_cache */, nullptr /* page_property_cache */,
        system_server_context, factory()->statistics(), factory()->statistics(),
        system_server_context->global_system_rewrite_options(),
        "" /* request_body */, StringPiece());
    ASSERT_TRUE(fetch.done());
    EXPECT_EQ(200, fetch.response_headers()->status_code());
  };

  GoogleString vhost_body;
  fetch_purge_set(false /* vhost */, &vhost_body);
  EXPECT_THAT(vhost_body, ::testing::HasSubstr("Global@"));
  EXPECT_THAT(vhost_body, ::testing::HasSubstr("http://example.com/own.css@"));
  EXPECT_THAT(vhost_body, ::testing::HasSubstr("upper.css@"));
  EXPECT_THAT(vhost_body, ::testing::Not(::testing::HasSubstr("other-port")));
  EXPECT_THAT(vhost_body, ::testing::Not(::testing::HasSubstr("theirs.css")));

  GoogleString global_body;
  fetch_purge_set(true /* global */, &global_body);
  EXPECT_THAT(global_body, ::testing::HasSubstr("Global@"));
  EXPECT_THAT(global_body, ::testing::HasSubstr("own.css@"));
  EXPECT_THAT(global_body, ::testing::HasSubstr("other-port.css@"));
  EXPECT_THAT(global_body, ::testing::HasSubstr("theirs.css"));

  // The older name of the read answers the same.
  for (bool is_global : {false, true}) {
    GoogleString old_name_body;
    fetch_purge_set(is_global, &old_name_body, "new_set=");
    EXPECT_EQ(is_global ? global_body : vhost_body, old_name_body);
  }
}

// Records how the console asked for a purge instead of making it.
class PurgeRecordingAdminSite : public AdminSite {
 public:
  PurgeRecordingAdminSite(Timer* timer, MessageHandler* handler)
      : AdminSite(timer, handler, nullptr /* daemon_reader */) {}

  void Purge(StringPiece url, SystemCachePath* cache_path, AsyncFetch* fetch,
             bool allow_eviction, HttpStatus::Code /* failed_status */,
             SystemCaches* system_caches) override {
    ++num_purges_;
    url.CopyToString(&last_url_);
    last_allow_eviction_ = allow_eviction;
    last_system_caches_ = system_caches;
    fetch->response_headers()->SetStatusAndReason(HttpStatus::kOK);
    fetch->Write("{}", nullptr);
    fetch->Done(true);
  }

  int num_purges_ = 0;
  GoogleString last_url_;
  bool last_allow_eviction_ = true;
  SystemCaches* last_system_caches_ = nullptr;
};

TEST_F(LookupByHostTest, APurgeAsksTheSiteOfTheUrlToo) {
  SystemServerContext* other = AddHost("b.example.com", {80}, true);
  auto options = [](SystemServerContext* context) {
    context->global_options()->ClearSignatureForTesting();
    return context->global_system_rewrite_options();
  };
  options(serving_)->set_enable_cache_purge(true);
  options(other)->set_enable_cache_purge(true);
  PurgeRecordingAdminSite site(timer(), message_handler());
  // The status of a purge or delete on the console of a.example.com.
  auto send = [&](StringPiece query, bool is_global) {
    GoogleUrl gurl("http://a.example.com/pagespeed_global_admin/cache");
    QueryParams params;
    params.ParseFromUrl(GoogleUrl(StrCat(gurl.Spec(), "?", query)));
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    site.PrintCaches(is_global, AdminSite::kPageSpeedAdmin, gurl, params,
                     serving_->global_system_rewrite_options(),
                     nullptr /* cache_path */, &fetch,
                     nullptr /* system_caches */,
                     nullptr /* filesystem_metadata_cache */, http_cache(),
                     lru_cache(), page_property_cache(), serving_,
                     false /* public_admin_access */,
                     true /* request_is_local */);
    mock_scheduler()->AwaitQuiescence();
    EXPECT_TRUE(fetch.done());
    return fetch.response_headers()->status_code();
  };
  const char kOfB[] = "purge=http://b.example.com/x.css";
  const char kOfA[] = "purge=http://a.example.com/x.css";
  const char kOfNone[] = "purge=http://c.example.com/x.css";
  const char kDeleteOfB[] = "url=http://b.example.com/x.css&Delete=";
  EXPECT_EQ(HttpStatus::kOK, send(kOfB, true));
  EXPECT_EQ(HttpStatus::kOK, send(kOfNone, true));
  EXPECT_EQ(2, site.num_purges_);

  options(other)->set_block_purges(kBlockPurgeConsole);
  EXPECT_EQ(HttpStatus::kForbidden, send(kOfB, true));
  EXPECT_EQ(HttpStatus::kForbidden, send(kDeleteOfB, true));
  // Not a host of the site that refuses.
  EXPECT_EQ(HttpStatus::kOK, send(kOfNone, true));
  EXPECT_EQ(3, site.num_purges_);
  EXPECT_EQ(HttpStatus::kOK, send(kOfA, true));
  EXPECT_EQ(HttpStatus::kOK, send(kOfA, false));
  EXPECT_EQ(HttpStatus::kOK, send("purge=*", true));
  EXPECT_EQ(6, site.num_purges_);

  options(other)->set_block_purges(0);
  EXPECT_EQ(HttpStatus::kOK, send(kOfB, true));
  options(serving_)->set_block_purges(kBlockPurgeConsole);
  serving_->set_server_wide_block_purges({0, true});
  EXPECT_EQ(HttpStatus::kForbidden, send(kOfB, true));
  options(serving_)->set_block_purges(0);
  options(other)->set_enable_cache_purge(false);
  EXPECT_EQ(HttpStatus::kForbidden, send(kOfB, true));
  EXPECT_EQ(7, site.num_purges_);
}

// Behind a TLS proxy: the virtual host only listens on port 80, and the main
// server of the same name does not allow purging.
TEST_F(LookupByHostTest, APurgeOfTheOwnHostAsksTheSiteOfTheRequest) {
  AddHost("a.example.com", {0}, false, true);
  serving_->global_options()->ClearSignatureForTesting();
  serving_->global_system_rewrite_options()->set_enable_cache_purge(true);
  PurgeRecordingAdminSite site(timer(), message_handler());
  GoogleUrl gurl("https://a.example.com/pagespeed_global_admin/cache");
  QueryParams params;
  params.ParseFromUrl(
      GoogleUrl(StrCat(gurl.Spec(), "?purge=https://a.example.com/x.css")));
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kPost);
  fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
  site.PrintCaches(true /* is_global */, AdminSite::kPageSpeedAdmin, gurl,
                   params, serving_->global_system_rewrite_options(),
                   nullptr /* cache_path */, &fetch,
                   nullptr /* system_caches */,
                   nullptr /* filesystem_metadata_cache */, http_cache(),
                   lru_cache(), page_property_cache(), serving_,
                   false /* public_admin_access */,
                   true /* request_is_local */);
  EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code()) << body;
  EXPECT_EQ(1, site.num_purges_);
}

TEST_F(AdminSiteDaemonTest, VhostConsolePurgeMayNotEvict) {
  // A single-URL purge from a per-vhost console must not evict another
  // site's purge record; the whole-server console may.
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_enable_cache_purge(true);
  PurgeRecordingAdminSite site(timer(), message_handler());
  auto purge = [&](bool is_global) {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(
        StrCat("http://example.com/",
               is_global ? "pagespeed_global_admin" : "pagespeed_admin",
               "/cache?purge=http://example.com/x.css"));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* system_server_context =
        static_cast<SystemServerContext*>(server_context_.get());
    site.AdminPage(
        is_global, gurl, query_params, options.get(), nullptr /* cache_path */,
        &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, nullptr /* http_cache */,
        nullptr /* metadata_cache */, nullptr /* page_property_cache */,
        system_server_context, factory()->statistics(), factory()->statistics(),
        system_server_context->global_system_rewrite_options(),
        "" /* request_body */, StringPiece());
    ASSERT_TRUE(fetch.done());
  };

  purge(false /* vhost */);
  ASSERT_EQ(1, site.num_purges_);
  EXPECT_EQ("http://example.com/x.css", site.last_url_);
  EXPECT_FALSE(site.last_allow_eviction_);

  purge(true /* global */);
  ASSERT_EQ(2, site.num_purges_);
  EXPECT_TRUE(site.last_allow_eviction_);
}

TEST_F(AdminSiteDaemonTest, VhostConsolePurgeAnswerKnowsNoOtherCachePath) {
  // The purge answer's "cache_path" says "other" only with the server's
  // caches in hand.  A per-host console's purge must go without them, so
  // its answer never says whether a host is a server on another cache path;
  // the whole-server console's purge gets them.
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_enable_cache_purge(true);
  NullSharedMem shm;
  SystemCaches caches(factory(), &shm, 1 /* thread_limit */);
  PurgeRecordingAdminSite site(timer(), message_handler());
  auto purge = [&](bool is_global) {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(
        StrCat("http://example.com/",
               is_global ? "pagespeed_global_admin" : "pagespeed_admin",
               "/cache?purge=http://example.com/x.css"));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* system_server_context =
        static_cast<SystemServerContext*>(server_context_.get());
    site.AdminPage(
        is_global, gurl, query_params, options.get(), nullptr /* cache_path */,
        &fetch, &caches, nullptr /* filesystem_metadata_cache */,
        nullptr /* http_cache */, nullptr /* metadata_cache */,
        nullptr /* page_property_cache */, system_server_context,
        factory()->statistics(), factory()->statistics(),
        system_server_context->global_system_rewrite_options(),
        "" /* request_body */, StringPiece());
    ASSERT_TRUE(fetch.done());
  };

  purge(false /* vhost */);
  ASSERT_EQ(1, site.num_purges_);
  EXPECT_EQ("http://example.com/x.css", site.last_url_);
  EXPECT_EQ(nullptr, site.last_system_caches_);

  purge(true /* global */);
  ASSERT_EQ(2, site.num_purges_);
  EXPECT_EQ(&caches, site.last_system_caches_);

  caches.ShutDown(message_handler());
}

// BlockPurges on the admin pages, and the rule for a public console.  The
// purge decision itself has its own table (operator_policy_test); here is
// what the pages do with it.
class AdminSiteBlockPurgesTest : public AdminSiteDaemonTest {
 protected:
  SystemServerContext* context() {
    return static_cast<SystemServerContext*>(server_context_.get());
  }
  SystemRewriteOptions* config() {
    return context()->global_system_rewrite_options();
  }

  // Sends `query` to the cache page; true when it was refused by BlockPurges.
  bool Refused(const GoogleString& query, bool is_global, bool is_local,
               RequestHeaders::Method method = RequestHeaders::kPost) {
    std::unique_ptr<RewriteOptions> options(
        rewrite_driver()->options()->Clone());
    options->set_enable_cache_purge(true);
    body_.clear();
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body_);
    fetch.request_headers()->set_method(method);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(
        StrCat("http://example.com/",
               is_global ? "pagespeed_global_admin" : "pagespeed_admin",
               "/cache?", query));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    site_.AdminPage(
        is_global, gurl, query_params, options.get(), nullptr /* cache_path */,
        &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, http_cache(),
        server_context()->metadata_cache(), page_property_cache(), context(), factory()->statistics(), factory()->statistics(), config(),
        "" /* request_body */, StringPiece(), is_local);
    EXPECT_TRUE(fetch.done());
    const bool blocked =
        body_.find("\"error\":\"purge_blocked\"") != GoogleString::npos;
    EXPECT_EQ(blocked ? 403 : 200, fetch.response_headers()->status_code());
    if (blocked) {
      EXPECT_TRUE(fetch.response_headers()->HasValue(
          HttpAttributes::kCacheControl, "no-store"));
    }
    return blocked;
  }

  PurgeRecordingAdminSite site_{timer(), message_handler()};
  GoogleString body_;
};

const char kPurgeOne[] = "purge=http://example.com/x.css";

TEST_F(AdminSiteBlockPurgesTest, TheListedKindsAreRefused) {
  EXPECT_FALSE(Refused(kPurgeOne, true, false));
  EXPECT_FALSE(Refused("purge=*", true, false));
  EXPECT_EQ(2, site_.num_purges_);

  config()->set_block_purges(kBlockPurgeWhole);
  EXPECT_FALSE(Refused(kPurgeOne, true, false));
  EXPECT_EQ(3, site_.num_purges_);
  for (const char* whole :
       {"purge=*", "purge=http://example.com/a*", "purge=/*%20",
        "purge=http://example.com/*%09"}) {
    EXPECT_TRUE(Refused(whole, true, true)) << whole;
    EXPECT_THAT(body_, ::testing::HasSubstr("\"kind\":\"whole\""));
  }

  config()->set_block_purges(kBlockPurgeConsole);
  EXPECT_TRUE(Refused(kPurgeOne, true, true));
  EXPECT_TRUE(Refused(kPurgeOne, false, true));
  EXPECT_THAT(body_, ::testing::HasSubstr("\"kind\":\"console\""));
  EXPECT_TRUE(Refused("url=http://example.com/x.css&Delete", false, true));
  EXPECT_EQ(3, site_.num_purges_);

  config()->set_block_purges(kBlockPurgeMethod);
  EXPECT_FALSE(Refused(kPurgeOne, false, false));
  EXPECT_EQ(4, site_.num_purges_);
}

// Evicting another record can empty the whole cache, so it takes the right to
// do that.
TEST_F(AdminSiteBlockPurgesTest, OneUrlEvictsOnlyWhereTheWholeCacheMayBePurged) {
  EXPECT_FALSE(Refused(kPurgeOne, true, false));
  EXPECT_TRUE(site_.last_allow_eviction_);

  PurgeFacts::Setting server_wide;
  server_wide.mask = kBlockPurgeWhole;
  server_wide.was_set = true;
  context()->set_server_wide_block_purges(server_wide);
  EXPECT_FALSE(Refused(kPurgeOne, true, true));
  EXPECT_EQ(2, site_.num_purges_);
  EXPECT_FALSE(site_.last_allow_eviction_);
}

TEST_F(AdminSiteBlockPurgesTest, TheServerWideConsoleUsesTheServerWideValue) {
  PurgeFacts::Setting server_wide;
  server_wide.mask = kBlockPurgeConsole;
  server_wide.was_set = true;
  context()->set_server_wide_block_purges(server_wide);
  config()->set_block_purges(0);
  EXPECT_TRUE(Refused(kPurgeOne, true, true));
  EXPECT_FALSE(Refused(kPurgeOne, false, true));
}

// One URL from the server-wide console of a.example.com, with other sites on
// the server.
class PurgeByHostTest : public LookupByHostTest {
 protected:
  void SetUp() override {
    LookupByHostTest::SetUp();
    OptionsOf(serving_)->set_enable_cache_purge(true);
  }

  static SystemRewriteOptions* OptionsOf(SystemServerContext* context) {
    context->global_options()->ClearSignatureForTesting();
    return context->global_system_rewrite_options();
  }

  SystemServerContext* AddBlockedSite(StringPiece name, int port) {
    SystemServerContext* site = AddHost("", {}, false);
    SystemServerContext::ConfiguredSite configured;
    configured.names.aliases.push_back(GoogleString(name));
    configured.ports.push_back(port);
    site->AddConfiguredSite(configured);
    OptionsOf(site)->set_enable_cache_purge(true);
    OptionsOf(site)->set_block_purges(BlockPurgesKeywords().all());
    return site;
  }

  bool Refused(StringPiece url, bool is_public = false, bool is_local = true) {
    GoogleUrl gurl(
        StrCat("http://a.example.com/pagespeed_global_admin/cache?purge=",
               GoogleUrl::EscapeQueryParam(url)));
    QueryParams params;
    params.ParseFromUrl(gurl);
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    const int purges = site_.num_purges_;
    site_.PrintCaches(
        true /* is_global */, AdminSite::kPageSpeedAdmin, gurl, params,
        serving_->global_system_rewrite_options(), nullptr /* cache_path */,
        &fetch, nullptr /* system_caches */,
        nullptr /* filesystem_metadata_cache */, http_cache(), lru_cache(),
        page_property_cache(), serving_, is_public, is_local);
    EXPECT_TRUE(fetch.done());
    const bool refused =
        fetch.response_headers()->status_code() == HttpStatus::kForbidden;
    EXPECT_EQ(refused ? purges : purges + 1, site_.num_purges_) << body;
    return refused;
  }

  PurgeRecordingAdminSite site_{timer(), message_handler()};
};

TEST_F(PurgeByHostTest, AnotherSiteHasNoSayInAHostThatIsNotItsOwn) {
  AddBlockedSite("blocked.example.com", 80);
  EXPECT_TRUE(Refused("http://blocked.example.com/x.css"));
  EXPECT_FALSE(Refused("http://unlisted.example.test/x.css"));
  EXPECT_FALSE(Refused("http://a.example.com/x.css"));

  // The server-wide value still counts for a host that no site names.
  PurgeFacts::Setting server_wide;
  server_wide.mask = kBlockPurgeConsole;
  server_wide.was_set = true;
  serving_->set_server_wide_block_purges(server_wide);
  EXPECT_TRUE(Refused("http://unlisted.example.test/x.css"));
}

// On a public console, a request from elsewhere needs the consent of every site
// for a host that no site names; one from the server itself does not.
TEST_F(PurgeByHostTest, APublicConsoleStaysClosedFromElsewhere) {
  SystemServerContext* other = AddBlockedSite("other.example.com", 80);
  GoogleString msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            OptionsOf(serving_)->ParseAndSetOptionFromName1(
                "PublicAdminAccess", "on", &msg, message_handler()));
  OptionsOf(serving_)->set_block_purges(0);
  const char kUnlisted[] = "http://unlisted.example.test/x.css";
  EXPECT_TRUE(Refused(kUnlisted, true, false));
  EXPECT_FALSE(Refused(kUnlisted, true, true));
  OptionsOf(other)->set_block_purges(0);
  EXPECT_FALSE(Refused(kUnlisted, true, false));
}

TEST_F(PurgeByHostTest, AWildcardNameMakesTheHostTheSitesOwn) {
  AddBlockedSite("*.wild.example.com", 80);
  AddBlockedSite(".dot.example.com", 80);
  AddBlockedSite("prefix.*", 80);
  EXPECT_TRUE(Refused("http://x.wild.example.com/x.css"));
  EXPECT_TRUE(Refused("http://X.Dot.example.com/x.css"));
  EXPECT_TRUE(Refused("http://dot.example.com/x.css"));
  EXPECT_FALSE(Refused("http://notdot.example.com/x.css"));
  EXPECT_TRUE(Refused("http://prefix.example.test/x.css"));
  EXPECT_FALSE(Refused("http://wild.example.test/x.css"));

  // An exact name goes before a wildcard, and the port decides between two.
  OptionsOf(AddHost("open.wild.example.com", {80}, false))
      ->set_enable_cache_purge(true);
  EXPECT_FALSE(Refused("http://open.wild.example.com/x.css"));
  OptionsOf(AddBlockedSite("*.wild.example.com", 8080))->set_block_purges(0);
  EXPECT_FALSE(Refused("http://x.wild.example.com:8080/x.css"));
  EXPECT_TRUE(Refused("http://x.wild.example.com/x.css"));
}

TEST_F(AdminSiteBlockPurgesTest, PublicConsole) {
  GoogleString msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            config()->ParseAndSetOptionFromName1("PublicAdminAccess", "on",
                                                 &msg, message_handler()));
  EXPECT_TRUE(Refused(kPurgeOne, false, false));
  EXPECT_THAT(body_, ::testing::HasSubstr("\"kind\":\"public_console\""));
  EXPECT_TRUE(Refused("url=http://example.com/x.css&Delete", false, false));
  EXPECT_TRUE(Refused("purge=*", true, false));
  EXPECT_FALSE(Refused(kPurgeOne, false, true));

  config()->set_block_purges(kBlockPurgeMethod);
  EXPECT_TRUE(Refused(kPurgeOne, false, false));
  EXPECT_FALSE(Refused(kPurgeOne, false, true));

  config()->set_block_purges(0);
  EXPECT_FALSE(Refused(kPurgeOne, false, false));

  config()->set_block_purges(BlockPurgesKeywords().all());
  EXPECT_TRUE(Refused(kPurgeOne, false, true));
}

// Every refusal is counted; the log gets one line per kind per minute, with
// the number of refusals and without the URL.
TEST_F(AdminSiteBlockPurgesTest, RefusalsAreCountedAndLoggedOncePerMinute) {
  Variable* blocked = factory()->statistics()->GetVariable("purges_blocked");
  const int warnings = message_handler()->MessagesOfType(kWarning);
  config()->set_block_purges(kBlockPurgeConsole | kBlockPurgeMethod);
  EXPECT_TRUE(Refused(kPurgeOne, false, true));
  EXPECT_TRUE(Refused(kPurgeOne, false, true));
  EXPECT_EQ(2, blocked->Get());
  EXPECT_EQ(warnings + 1, message_handler()->MessagesOfType(kWarning));

  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  context()->PurgeMethodRequest("http://example.com/x.css", nullptr, &fetch);
  EXPECT_EQ(3, blocked->Get());
  EXPECT_EQ(warnings + 2, message_handler()->MessagesOfType(kWarning));

  AdvanceTimeMs(Timer::kMinuteMs);
  EXPECT_TRUE(Refused(kPurgeOne, false, true));
  EXPECT_EQ(warnings + 3, message_handler()->MessagesOfType(kWarning));
  GoogleString log;
  StringWriter writer(&log);
  message_handler()->Dump(&writer);
  EXPECT_THAT(log, ::testing::HasSubstr("Refused 2 purges for "));
  EXPECT_THAT(log, ::testing::HasSubstr("BlockPurges (console)"));
  EXPECT_THAT(log, ::testing::HasSubstr("BlockPurges (method)"));
  EXPECT_THAT(log, ::testing::Not(::testing::HasSubstr("x.css")));

  // Looking at the page is not a refusal.
  EXPECT_FALSE(Refused("", false, true, RequestHeaders::kGet));
  EXPECT_EQ(4, blocked->Get());
}

TEST_F(AdminSiteBlockPurgesTest, ThePageSaysWhatWouldBeRefused) {
  auto listing = [&](bool is_global) {
    EXPECT_FALSE(Refused("", is_global, false, RequestHeaders::kGet));
    return body_;
  };
  EXPECT_THAT(listing(false), ::testing::Not(::testing::HasSubstr("_blocked")));
  config()->set_block_purges(kBlockPurgeWhole);
  EXPECT_THAT(listing(false), ::testing::Not(::testing::HasSubstr("_blocked")));
  EXPECT_THAT(listing(true),
              ::testing::HasSubstr("\"purge_all_blocked\":\"whole\""));
  config()->set_block_purges(kBlockPurgeConsole);
  EXPECT_THAT(listing(false),
              ::testing::HasSubstr("\"purge_blocked\":\"console\""));
}

TEST_F(AdminSiteBlockPurgesTest, ThePurgeMethod) {
  auto* site = new PurgeRecordingAdminSite(timer(), message_handler());
  context()->SetAdminSiteForTesting(std::unique_ptr<AdminSite>(site));
  auto status = [&](const char* url, const RewriteOptions* directory) {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    context()->PurgeMethodRequest(url, directory, &fetch);
    EXPECT_TRUE(fetch.done());
    if (fetch.response_headers()->status_code() == HttpStatus::kForbidden) {
      EXPECT_TRUE(fetch.response_headers()->HasValue(
          HttpAttributes::kCacheControl, "no-store"));
      EXPECT_THAT(body, ::testing::HasSubstr("BlockPurges"));
    }
    return fetch.response_headers()->status_code();
  };
  const char kOne[] = "http://example.com/dir/a.css";
  const char kWhole[] = "http://example.com/dir/*";

  config()->set_block_purges(kBlockPurgeMethod | kBlockPurgeWhole);
  EXPECT_EQ(403, status(kOne, nullptr));
  std::unique_ptr<RewriteOptions> directory(config()->Clone());
  EXPECT_EQ(403, status(kOne, directory.get()));
  SystemRewriteOptions::DynamicCast(directory.get())->set_block_purges(0);
  EXPECT_NE(403, status(kOne, directory.get()));
  EXPECT_EQ(1, site->num_purges_);
  EXPECT_EQ(403, status(kWhole, directory.get()));

  // A cache directory that may be another site's takes the server-wide
  // value's consent for a whole purge.
  config()->set_block_purges(0);
  PurgeFacts::Setting server_wide;
  server_wide.mask = kBlockPurgeWhole;
  server_wide.was_set = true;
  context()->set_server_wide_block_purges(server_wide);
  EXPECT_NE(403, status(kWhole, nullptr));
  context()->set_cache_path_may_be_shared(true);
  EXPECT_EQ(403, status(kWhole, nullptr));
  EXPECT_NE(403, status(kOne, nullptr));
  EXPECT_EQ(3, site->num_purges_);
}

TEST_F(AdminSiteDaemonTest, VhostLookupRejectsForeignHost) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/"
                              "cache?url=http://other.example.org/x.css",
                              RequestHeaders::kGet, &body, false /* vhost */);
  EXPECT_EQ(403, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("another host"));
}

TEST_F(AdminSiteDaemonTest, SameOriginPostReachesThePurgeGate) {
  // Purge is disabled in the test options, so a request that passes the
  // method, origin and scope gates lands on the "not enabled" answer (200).
  GoogleString body;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/cache?purge=http://example.com/x.css",
      RequestHeaders::kPost, &body, false /* vhost */, "XMLHttpRequest");
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("Purging not enabled"));
}

TEST_F(AdminSiteDaemonTest, ConfigLeafCarriesScopeHostAndEffectiveOptions) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/config",
                              RequestHeaders::kGet, &body, false /* vhost */);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"scope\":\"vhost\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"effective_config\":\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"config\":\""));
  auto global = FetchAdminPage(
      daemon_site_.get(), "http://example.com/pagespeed_global_admin/config",
      RequestHeaders::kGet, &body, true /* global */);
  EXPECT_THAT(body, ::testing::HasSubstr("\"scope\":\"global\""));
}

TEST_F(AdminSiteDaemonTest, ConfigLeafListsTheChangedDefaults) {
  SystemRewriteOptions* config =
      static_cast<SystemServerContext*>(server_context_.get())
          ->global_system_rewrite_options();
  auto listed = [&] {
    GoogleString body;
    FetchAdminPage(daemon_site_.get(),
                   "http://example.com/pagespeed_admin/config",
                   RequestHeaders::kGet, &body, false /* vhost */);
    const size_t start = body.find("\"changed_defaults\":");
    return start == GoogleString::npos ? GoogleString() : body.substr(start);
  };
  EXPECT_EQ("\"changed_defaults\":[]}", listed());
  config->set_block_purges(0);
  GoogleString msg;
  for (const auto& [name, value] :
       {std::pair("DaemonServeHonorRequestFreshness", "on"),
        std::pair("HonorCsp", "off")}) {
    ASSERT_EQ(RewriteOptions::kOptionOk,
              config->ParseAndSetOptionFromName1(name, value, &msg,
                                                 message_handler()));
  }
  EXPECT_EQ(
      "\"changed_defaults\":["
      "{\"name\":\"BlockPurges\",\"value\":\"none\",\"default\":\"not set\"},"
      "{\"name\":\"IgnoreClientDirectives\",\"value\":\"none\","
      "\"default\":\"reload-files\"},"
      "{\"name\":\"HonorCsp\",\"value\":\"off\",\"default\":\"on\"}]}",
      listed());
}

// As on IIS, whose server configuration has no thread system.
TEST_F(AdminSiteDaemonTest, ChangedDefaultsNeedNoThreadSystem) {
  SystemRewriteOptions config(nullptr);
  config.set_block_purges(kBlockPurgeWhole);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  daemon_site_->PrintConfig(AdminSite::kPageSpeedAdmin, &fetch, config, config,
                            true, "host", false /* per_host_statistics */,
                            "" /* server_type */,
                            false /* public_admin_access */);
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "\"changed_defaults\":[{\"name\":\"BlockPurges\","
                        "\"value\":\"whole\",\"default\":\"not set\"}]"));
}

TEST_F(AdminSiteDaemonTest, ConfigLeafSaysWhetherStatisticsArePerHost) {
  SystemServerContext* system_server_context =
      static_cast<SystemServerContext*>(server_context_.get());
  for (bool per_host : {true, false}) {
    system_server_context->set_use_per_vhost_statistics_for_testing(per_host);
    const GoogleString expected =
        StrCat("\"per_host_statistics\":", per_host ? "true" : "false", ",");
    for (bool is_global : {true, false}) {
      GoogleString body;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          is_global ? "http://example.com/pagespeed_global_admin/config"
                    : "http://example.com/pagespeed_admin/config",
          RequestHeaders::kGet, &body, is_global);
      EXPECT_EQ(200, fetch->response_headers()->status_code());
      EXPECT_THAT(body, ::testing::HasSubstr(expected))
          << "per_host=" << per_host << " global=" << is_global;
    }
  }
}

TEST_F(AdminSiteDaemonTest, ConfigLeafNamesTheServerType) {
  auto* context =
      static_cast<SystemServerContextNoProxyHtml*>(server_context_.get());
  // A port that does not say answers an empty string, never a guess.
  for (const char* type : {"", "apache", "nginx", "envoy", "iis"}) {
    context->set_server_type(type);
    for (bool is_global : {true, false}) {
      GoogleString body;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          is_global ? "http://example.com/pagespeed_global_admin/config"
                    : "http://example.com/pagespeed_admin/config",
          RequestHeaders::kGet, &body, is_global);
      EXPECT_EQ(200, fetch->response_headers()->status_code());
      EXPECT_THAT(body, ::testing::HasSubstr(
                            StrCat(",\"server_type\":\"", type,
                                   "\",\"changed_defaults\":[]}")))
          << "type=" << type << " global=" << is_global;
    }
  }
}

TEST_F(AdminSiteDaemonTest, StatisticsConfigQueryNamesTheServerType) {
  auto* context =
      static_cast<SystemServerContextNoProxyHtml*>(server_context_.get());
  context->set_server_type("nginx");
  context->SetAdminSiteForTesting(std::make_unique<AdminSite>(
      timer(), message_handler(), nullptr /* daemon_reader */));
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  GoogleUrl gurl("http://example.com/mod_pagespeed_statistics?config");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  context->StatisticsPage(false /* global */, query_params,
                          rewrite_driver()->options(), &fetch);
  EXPECT_EQ(200, fetch.response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"server_type\":\"nginx\""));
}

TEST_F(AdminSiteDaemonTest, StatsJsonCarriesScopeHostTimestampAndGauges) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/stats_json",
                              RequestHeaders::kGet, &body, false /* vhost */);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"scope\": \"vhost\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"host\": \""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"timestamp_ms\": "));
  // Kept for compatibility: scripts outside the console read this endpoint.
  EXPECT_THAT(body, ::testing::HasSubstr("\"maxlength\": "));
  EXPECT_THAT(body, ::testing::HasSubstr("\"gauges\": ["));

  body.clear();
  auto global =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_global_admin/stats_json",
                     RequestHeaders::kGet, &body, true /* global */);
  EXPECT_THAT(body, ::testing::HasSubstr("\"scope\": \"global\""));
}

TEST_F(AdminSiteDaemonTest, StatsJsonGaugesListsUpDownCounters) {
  factory()->statistics()->AddUpDownCounter("test_gauge_counter")->Add(1);
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/stats_json",
                              RequestHeaders::kGet, &body, false /* vhost */);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  const size_t gauges_at = body.find("\"gauges\": [");
  ASSERT_NE(gauges_at, GoogleString::npos);
  EXPECT_NE(body.find("\"test_gauge_counter\"", gauges_at), GoogleString::npos);
}

TEST_F(AdminSiteDaemonTest, DumpJsonWithOnlyUpDownCountersStaysValidJson) {
  // Regression: with no plain variables, the first up/down entry used to be
  // written with a leading comma ("variables": {,"x": ...}).
  SimpleStats stats(factory()->thread_system());
  stats.AddUpDownCounter("inflight")->Add(3);
  GoogleString out;
  StringWriter writer(&out);
  stats.DumpJson("vhost", "h:1", 1234, &writer, message_handler());
  EXPECT_THAT(out, ::testing::HasSubstr("\"variables\": {\"inflight\": 3"));
  EXPECT_THAT(out, ::testing::HasSubstr("\"gauges\": [\"inflight\"]"));
  EXPECT_THAT(out, ::testing::HasSubstr("\"maxlength\": "));
}

TEST_F(AdminSiteDaemonTest, DumpJsonWithNoCountersAtAllStaysValidJson) {
  SimpleStats stats(factory()->thread_system());
  GoogleString out;
  StringWriter writer(&out);
  stats.DumpJson("global", "h:1", 1234, &writer, message_handler());
  EXPECT_THAT(out, ::testing::HasSubstr("\"variables\": {}"));
  EXPECT_THAT(out, ::testing::HasSubstr("\"maxlength\": 0"));
  EXPECT_THAT(out, ::testing::HasSubstr("\"gauges\": []"));
}

TEST_F(AdminSiteDaemonTest, StatsJsonCarriesTimedVariables) {
  TimedVariable* timed = factory()->statistics()->AddTimedVariable(
      "test_timed_counter", Statistics::kDefaultGroup);
  timed->IncBy(7);
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/stats_json",
                              RequestHeaders::kGet, &body, false /* vhost */);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"timed_variables\": {"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"test_timed_counter\":"));
}

TEST_F(AdminSiteDaemonTest, HistogramsLeafIsStructuredJson) {
  Histogram* h = factory()->statistics()->AddHistogram("a1_latency_ms");
  h->Add(10);
  h->Add(20);
  h->Add(30);
  // A second histogram with enough samples to clear
  // Histogram::kMinSamplesForPercentiles: its percentile estimates are real
  // numbers rather than null.
  Histogram* h6 = factory()->statistics()->AddHistogram("a1_latency_ms_6");
  h6->Add(1);
  h6->Add(2);
  h6->Add(3);
  h6->Add(4);
  h6->Add(5);
  h6->Add(6);

  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_global_admin/histograms",
                     RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"name\":\"a1_latency_ms\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"count\":3"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"buckets\":["));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("<table")));

  // Too few samples (< Histogram::kMinSamplesForPercentiles) to estimate a
  // percentile: median/p90/p95/p99 come back JSON null rather than a
  // meaningless number (avg/stddev/min/max are unaffected).
  EXPECT_THAT(body, ::testing::HasSubstr("\"median\":null"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"p90\":null"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"p95\":null"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"p99\":null"));

  // The 6-sample histogram clears the threshold: its median/p90 are real
  // numbers, not null. (Substring-scoped so this doesn't depend on exact
  // double formatting -- only on "not the literal null".)
  size_t pos6 = body.find("\"name\":\"a1_latency_ms_6\"");
  ASSERT_NE(GoogleString::npos, pos6);
  size_t median_pos = body.find("\"median\":", pos6);
  ASSERT_NE(GoogleString::npos, median_pos);
  EXPECT_THAT(body.substr(median_pos, 20),
              ::testing::Not(::testing::HasSubstr("null")));
  size_t p90_pos = body.find("\"p90\":", pos6);
  ASSERT_NE(GoogleString::npos, p90_pos);
  EXPECT_THAT(body.substr(p90_pos, 20),
              ::testing::Not(::testing::HasSubstr("null")));

  // A real, populated bucket -- not just the array's opening bracket -- for
  // the 3-sample histogram's values (10, 20, 30). CountHistogram (what
  // factory()->statistics() creates) is bucket-less by design, so this uses
  // a small test-only histogram with real fixed-width buckets instead (see
  // FixedBucketHistogram above): 3 buckets 10 wide, one sample each.
  BucketedStatistics bucketed_stats(thread_system_.get());
  Histogram* bucketed_h = bucketed_stats.AddHistogram("a1_latency_ms");
  bucketed_h->Add(10);
  bucketed_h->Add(20);
  bucketed_h->Add(30);
  GoogleString bucket_body;
  StringAsyncFetch bucket_fetch(rewrite_driver()->request_context(),
                                &bucket_body);
  QueryParams no_params;
  daemon_site_->PrintHistograms(AdminSite::kPageSpeedAdmin, no_params,
                                &bucket_fetch, &bucketed_stats);
  EXPECT_THAT(bucket_body,
              ::testing::HasSubstr("{\"start\":10,\"limit\":20,\"count\":1}"));
  EXPECT_THAT(bucket_body,
              ::testing::HasSubstr("{\"start\":20,\"limit\":30,\"count\":1}"));
  EXPECT_THAT(bucket_body,
              ::testing::HasSubstr("{\"start\":30,\"limit\":40,\"count\":1}"));
}

// Statistics of a host that reads some histograms from the whole server.
class PartlyServerWideStatistics : public SimpleStats {
 public:
  using SimpleStats::SimpleStats;
  bool ReadsWholeServer(StringPiece name) const override {
    return name == "shared_us";
  }
};

TEST_F(AdminSiteTest, AHistogramOfTheWholeServerSaysSo) {
  PartlyServerWideStatistics stats(thread_system_.get());
  stats.AddHistogram("own_us")->Add(1);
  stats.AddHistogram("shared_us")->Add(1);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  QueryParams no_params;
  admin_site_->PrintHistograms(AdminSite::kPageSpeedAdmin, no_params, &fetch,
                               &stats);
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "{\"name\":\"own_us\",\"count\":1"));
  EXPECT_THAT(body, ::testing::HasSubstr("{\"name\":\"shared_us\","
                                         "\"server_wide\":true,\"count\":1"));
}

TEST(AppendCacheFilesJsonTest, OneObjectPerCacheFile) {
  GoogleString json = "{";
  AppendCacheFilesJson({}, &json);
  EXPECT_EQ("{,\"cache_files\":[]", json);

  std::vector<CycloneCacheFileStats> files(2);
  files[0].path = "/var/cache/a\"b/cyclone.dat";
  files[0].stats.configured_size_bytes = 104857600;
  files[0].stats.reported_size_bytes = 5242880;
  files[0].stats.write_buffer_wraps = 3;
  files[0].stats.current_entries = 42;
  files[1].path = "/var/cache/c/cyclone.dat";
  json.clear();
  AppendCacheFilesJson(files, &json);
  EXPECT_EQ(
      ",\"cache_files\":["
      "{\"path\":\"/var/cache/a\\\"b/cyclone.dat\","
      "\"configured_size_bytes\":104857600,"
      "\"reported_size_bytes\":5242880,\"write_buffer_wraps\":3,"
      "\"current_entries\":42},"
      "{\"path\":\"/var/cache/c/cyclone.dat\",\"configured_size_bytes\":0,"
      "\"reported_size_bytes\":0,\"write_buffer_wraps\":0,"
      "\"current_entries\":0}]",
      json);
}

TEST_F(AdminSiteDaemonTest, HistogramsLeafNamesParameterSelectsHistograms) {
  factory()->statistics()->AddHistogram("names_a_us")->Add(1);
  factory()->statistics()->AddHistogram("names_b_us")->Add(2);
  factory()->statistics()->AddHistogram("names_c_us")->Add(3);
  const char kLeaf[] = "http://example.com/pagespeed_global_admin/histograms";

  // A subset: only the histograms named, in the leaf's usual shape.
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              StrCat(kLeaf, "?names=names_a_us,names_c_us"),
                              RequestHeaders::kGet, &body);
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::StartsWith("{\"histograms\":[{\"name\":"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"name\":\"names_a_us\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"name\":\"names_c_us\""));
  EXPECT_THAT(body, ::testing::Not(::testing::HasSubstr("names_b_us")));
  EXPECT_THAT(body, ::testing::HasSubstr("\"buckets\":["));

  // An unknown name is skipped; the known one is still answered.
  GoogleString unknown_body;
  FetchAdminPage(daemon_site_.get(),
                 StrCat(kLeaf, "?names=no_such_histogram,names_b_us"),
                 RequestHeaders::kGet, &unknown_body);
  EXPECT_THAT(unknown_body, ::testing::HasSubstr("\"name\":\"names_b_us\""));
  EXPECT_THAT(unknown_body,
              ::testing::Not(::testing::HasSubstr("no_such_histogram")));
  EXPECT_THAT(unknown_body, ::testing::Not(::testing::HasSubstr("names_a_us")));

  // An empty value names no histogram, so none is answered.
  GoogleString empty_body;
  auto empty_fetch =
      FetchAdminPage(daemon_site_.get(), StrCat(kLeaf, "?names="),
                     RequestHeaders::kGet, &empty_body);
  EXPECT_EQ(200, empty_fetch->response_headers()->status_code());
  EXPECT_EQ("{\"histograms\":[]}", empty_body);

  // Without the parameter every histogram is answered, as before.
  GoogleString all_body;
  FetchAdminPage(daemon_site_.get(), kLeaf, RequestHeaders::kGet, &all_body);
  EXPECT_THAT(all_body, ::testing::HasSubstr("\"name\":\"names_a_us\""));
  EXPECT_THAT(all_body, ::testing::HasSubstr("\"name\":\"names_b_us\""));
  EXPECT_THAT(all_body, ::testing::HasSubstr("\"name\":\"names_c_us\""));
}

// =============================================================================
// Response hygiene: no-store JSON, SPA shell headers + ETag/304.
// =============================================================================

TEST_F(AdminSiteDaemonTest, JsonLeavesAreNoStoreAndNosniff) {
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/stats_json",
                              RequestHeaders::kGet, &body);
  // Cache-Control is one of Headers' comma-separated fields (see
  // IsCommaSeparatedField in pagespeed/kernel/http/headers.cc), so a
  // multi-directive value is indexed as separate directives and Lookup1
  // (which only succeeds for a single stored value) cannot return the
  // combined string. LookupJoined synthesizes the full serialized value
  // (joining with ", "), which pins the exact wire value instead of just
  // membership.
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
}

TEST_F(AdminSiteDaemonTest, SpaShellCarriesEtagAndFramingHeaders) {
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(), "http://example.com/pagespeed_admin/",
                     RequestHeaders::kGet, &body);
  const ResponseHeaders* h = fetch->response_headers();
  EXPECT_EQ(200, h->status_code());
  EXPECT_STREQ("text/html; charset=utf-8",
               h->Lookup1(HttpAttributes::kContentType));
  EXPECT_STREQ("DENY", h->Lookup1("X-Frame-Options"));
  EXPECT_THAT(h->Lookup1("Content-Security-Policy"),
              ::testing::HasSubstr("frame-ancestors 'none'"));
  ASSERT_NE(nullptr, h->Lookup1(HttpAttributes::kEtag));
  EXPECT_THAT(body, ::testing::HasSubstr("<title>"));
}

TEST_F(AdminSiteDaemonTest, MatchingEtagGets304) {
  GoogleString body;
  auto first =
      FetchAdminPage(daemon_site_.get(), "http://example.com/pagespeed_admin/",
                     RequestHeaders::kGet, &body);
  ASSERT_NE(nullptr, first->response_headers()->Lookup1(HttpAttributes::kEtag));
  GoogleString etag = first->response_headers()->Lookup1(HttpAttributes::kEtag);
  GoogleString body2;
  std::unique_ptr<StringAsyncFetch> fetch(
      new StringAsyncFetch(rewrite_driver()->request_context(), &body2));
  fetch->request_headers()->set_method(RequestHeaders::kGet);
  fetch->request_headers()->Add(HttpAttributes::kIfNoneMatch, etag);
  daemon_site_->ServeSpaConsole(fetch.get());
  EXPECT_EQ(304, fetch->response_headers()->status_code());
  EXPECT_TRUE(body2.empty());
  // RFC 7232 4.1: a 304 still carries the resource's current ETag.
  EXPECT_STREQ(etag.c_str(),
               fetch->response_headers()->Lookup1(HttpAttributes::kEtag));
}

TEST_F(AdminSiteDaemonTest, StaleEtagGetsFullBody) {
  GoogleString body;
  std::unique_ptr<StringAsyncFetch> fetch(
      new StringAsyncFetch(rewrite_driver()->request_context(), &body));
  fetch->request_headers()->set_method(RequestHeaders::kGet);
  fetch->request_headers()->Add(HttpAttributes::kIfNoneMatch, "\"stale\"");
  daemon_site_->ServeSpaConsole(fetch.get());
  EXPECT_EQ(200, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("<title>"));
}

// The tag a client sends back is often not the one the module wrote: a
// compressor on the way out marks it ("-gzip" from mod_deflate, W/ from
// nginx gzip), and a client may send a list.  Each of those still gets a 304.
TEST_F(AdminSiteDaemonTest, CompressedOrListedEtagGets304) {
  GoogleString body;
  auto first =
      FetchAdminPage(daemon_site_.get(), "http://example.com/pagespeed_admin/",
                     RequestHeaders::kGet, &body);
  const GoogleString etag =
      first->response_headers()->Lookup1(HttpAttributes::kEtag);
  const GoogleString opaque = etag.substr(1, etag.size() - 2);
  const std::vector<std::vector<GoogleString>> sent = {
      {StrCat("\"", opaque, "-gzip\"")},
      {StrCat("\"", opaque, "-br\"")},
      {StrCat("W/", etag)},
      {StrCat("W/\"", opaque, "-gzip\"")},
      {StrCat("\"other\", ", etag)},
      {"\"other\"", etag},  // two field lines
      {"*"},
  };
  for (const auto& lines : sent) {
    GoogleString body2;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body2);
    fetch.request_headers()->set_method(RequestHeaders::kGet);
    for (const GoogleString& line : lines) {
      fetch.request_headers()->Add(HttpAttributes::kIfNoneMatch, line);
    }
    daemon_site_->ServeSpaConsole(&fetch);
    EXPECT_EQ(304, fetch.response_headers()->status_code()) << lines[0];
    EXPECT_TRUE(body2.empty()) << lines[0];
  }
}

TEST(ConsoleEntityTagMatchesTest, WeakComparisonWithCompressorSuffixes) {
  const char kTag[] = "\"abc\"";
  EXPECT_TRUE(ConsoleEntityTagMatches("\"abc\"", kTag));
  EXPECT_TRUE(ConsoleEntityTagMatches("W/\"abc\"", kTag));
  EXPECT_TRUE(ConsoleEntityTagMatches(" \"x\" , W/\"abc-gzip\" ", kTag));
  EXPECT_TRUE(ConsoleEntityTagMatches("\"abc-br\"", kTag));
  EXPECT_TRUE(ConsoleEntityTagMatches("*", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("abc", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("\"abcd\"", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("\"abc-deflate\"", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("\"ab\"", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("\"", kTag));
  EXPECT_FALSE(ConsoleEntityTagMatches("\"abc\"", "abc"));
}

// "Every admin JSON response" means every one, not just the ones the
// original brief happened to touch: ConsoleJsonHandler's answers, the
// trailing-slash redirect, and the daemon-proxy paths (in
// admin_daemon_handler.cc) all needed the same treatment.

TEST_F(AdminSiteDaemonTest, ConsoleJsonNoLoggerCarriesNoStoreAndNosniff) {
  // factory()->statistics() is SimpleStats, whose console_logger() is always
  // NULL (see the comment near line 75), so '?json' always answers 404 here.
  GoogleString body;
  auto fetch = FetchAdminPage(daemon_site_.get(),
                              "http://example.com/pagespeed_admin/console?json",
                              RequestHeaders::kGet, &body);
  EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code());
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
}

TEST_F(AdminSiteDaemonTest, RedirectWithoutSlashCarriesNoStoreAndNosniff) {
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(), "http://example.com/pagespeed_admin",
                     RequestHeaders::kGet, &body);
  EXPECT_EQ(HttpStatus::kMovedPermanently,
            fetch->response_headers()->status_code());
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
}

TEST_F(AdminSiteDaemonTest, NoReaderDaemonResponseCarriesNoStoreAndNosniff) {
  // A dedicated AdminSite with a null DaemonReader, distinct from the
  // fixture's daemon_site_/admin_site_ members, per the review's ask.
  AdminSite no_reader(timer(), message_handler(), nullptr);
  GoogleString body;
  auto fetch = FetchAdminPage(
      &no_reader, "http://localhost/pagespeed_admin/v1/daemon/health",
      RequestHeaders::kGet, &body);
  EXPECT_EQ(HttpStatus::kUnavailable, fetch->response_headers()->status_code());
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
  EXPECT_STREQ("nosniff",
               fetch->response_headers()->Lookup1("X-Content-Type-Options"));
}

// =============================================================================
// A per-host console's view of the optimizer's statistics: only its own
// site's row of the serve savings per host.
// =============================================================================

// Two sites' rows, as the optimizer writes them.
constexpr char kTwoSiteStats[] =
    "{\"serve_savings_by_host\":{\"hosts\":["
    "{\"hits\":5,\"host\":\"www.example.test\",\"optimized_bytes\":500,"
    "\"original_bytes\":1000},"
    "{\"hits\":3,\"host\":\"static.example.test\",\"optimized_bytes\":300,"
    "\"original_bytes\":900}],"
    "\"limit\":32,"
    "\"other\":{\"hits\":1,\"optimized_bytes\":100,\"original_bytes\":200}},"
    "\"uptime_seconds\":3600}";

constexpr char kOwnRowOnly[] =
    "{\"serve_savings_by_host\":{\"hosts\":["
    "{\"hits\":5,\"host\":\"www.example.test\",\"optimized_bytes\":500,"
    "\"original_bytes\":1000}],"
    "\"limit\":32,"
    "\"other\":{\"hits\":4,\"optimized_bytes\":400,\"original_bytes\":1100},"
    "\"site\":\"www.example.test\"},"
    "\"uptime_seconds\":3600}";

TEST_F(AdminSiteDaemonTest, PerSiteStatsCarriesOnlyItsOwnHostRow) {
  fake_reader_->body_ = kTwoSiteStats;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &buffer, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ("/v1/stats", fake_reader_->last_daemon_path_);
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(kOwnRowOnly, buffer);
  EXPECT_STREQ("application/json", fetch->response_headers()->Lookup1(
                                       HttpAttributes::kContentType));
  EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                     HttpAttributes::kCacheControl));
}

// The status leaves every console page polls share the read in flight: a
// second viewer gets the same answer instead of a 429, and the optimizer
// still sees one read.
TEST_F(AdminSiteDaemonTest, ConcurrentRequestsOnAStatusLeafShareOneRead) {
  for (const char* leaf : {"health", "stats", "cooldowns"}) {
    fake_reader_->call_count_ = 0;
    fake_reader_->hold_path_ = (StrCat("/v1/", leaf) == "/v1/cooldowns")
                                   ? "/v1/cache/cooldowns"
                                   : StrCat("/v1/", leaf);
    const GoogleString url =
        StrCat("http://localhost/pagespeed_global_admin/v1/daemon/", leaf);
    GoogleString buffer1, buffer2, buffer3;
    auto first = FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kGet,
                                &buffer1);
    ASSERT_FALSE(first->done()) << leaf;  // held upstream
    auto second = FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kGet,
                                 &buffer2);
    auto third = FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kHead,
                                &buffer3);
    EXPECT_FALSE(second->done()) << leaf;  // waits on the same read
    EXPECT_FALSE(third->done()) << leaf;
    EXPECT_EQ(1, fake_reader_->call_count_) << leaf;
    fake_reader_->CompleteAllHeld();
    for (StringAsyncFetch* fetch : {first.get(), second.get(), third.get()}) {
      ASSERT_TRUE(fetch->done()) << leaf;
      EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code())
          << leaf;
      EXPECT_EQ("no-store, private", fetch->response_headers()->LookupJoined(
                                         HttpAttributes::kCacheControl))
          << leaf;
    }
    EXPECT_EQ("{\"status\":\"ok\"}", buffer1) << leaf;
    EXPECT_EQ("{\"status\":\"ok\"}", buffer2) << leaf;
    EXPECT_EQ("", buffer3) << leaf;  // HEAD: no body
    // The read is over: the next caller starts its own.
    GoogleString buffer4;
    fake_reader_->hold_path_.clear();
    auto fourth = FetchAdminPage(daemon_site_.get(), url, RequestHeaders::kGet,
                                 &buffer4);
    ASSERT_TRUE(fourth->done()) << leaf;
    EXPECT_EQ(2, fake_reader_->call_count_) << leaf;
  }
}

// Each caller sharing a read still gets its own console's view: the
// whole-server console the optimizer's bytes, a per-host console its own
// row only.
TEST_F(AdminSiteDaemonTest, ASharedReadIsNarrowedPerCaller) {
  fake_reader_->body_ = kTwoSiteStats;
  fake_reader_->hold_path_ = "/v1/stats";
  GoogleString whole, own;
  auto global = FetchAdminPage(
      daemon_site_.get(),
      "http://www.example.test/pagespeed_global_admin/v1/daemon/stats",
      RequestHeaders::kGet, &whole, true /* is_global */);
  auto vhost =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &own, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_FALSE(vhost->done());
  EXPECT_EQ(1, fake_reader_->call_count_);
  fake_reader_->CompleteAllHeld();
  ASSERT_TRUE(global->done());
  ASSERT_TRUE(vhost->done());
  EXPECT_EQ(kTwoSiteStats, whole);
  EXPECT_EQ(kOwnRowOnly, own);
}

// A failed read fails every caller that shared it, the same way.
TEST_F(AdminSiteDaemonTest, ASharedReadFailureReachesEveryCaller) {
  fake_reader_->hold_path_ = "/v1/health";
  const char kUrl[] = "http://localhost/pagespeed_admin/v1/daemon/health";
  GoogleString buffer1, buffer2;
  auto first =
      FetchAdminPage(daemon_site_.get(), kUrl, RequestHeaders::kGet, &buffer1);
  auto second =
      FetchAdminPage(daemon_site_.get(), kUrl, RequestHeaders::kGet, &buffer2);
  fake_reader_->Fail(DaemonReadFailure::kTimeout);
  for (StringAsyncFetch* fetch : {first.get(), second.get()}) {
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  }
  EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer1);
  EXPECT_EQ(buffer1, buffer2);
}

// A shared read is a GET even when a HEAD caller starts it, so a GET that
// arrives meanwhile shares it and gets the body; the HEAD caller gets none.
TEST_F(AdminSiteDaemonTest, AGetSharesAReadAHeadStarted) {
  fake_reader_->hold_path_ = "/v1/health";
  const char kUrl[] = "http://localhost/pagespeed_admin/v1/daemon/health";
  GoogleString head_buffer;
  auto head = FetchAdminPage(daemon_site_.get(), kUrl, RequestHeaders::kHead,
                             &head_buffer);
  ASSERT_FALSE(head->done());
  EXPECT_EQ(RequestHeaders::kGet, fake_reader_->last_method_);
  GoogleString get_buffer;
  auto get = FetchAdminPage(daemon_site_.get(), kUrl, RequestHeaders::kGet,
                            &get_buffer);
  EXPECT_FALSE(get->done());
  EXPECT_EQ(1, fake_reader_->call_count_);
  fake_reader_->CompleteAllHeld();
  ASSERT_TRUE(head->done());
  ASSERT_TRUE(get->done());
  EXPECT_EQ(HttpStatus::kOK, head->response_headers()->status_code());
  EXPECT_EQ(HttpStatus::kOK, get->response_headers()->status_code());
  EXPECT_EQ("", head_buffer);
  EXPECT_EQ("{\"status\":\"ok\"}", get_buffer);
  // A leaf that does not share its reads keeps the caller's method.
  GoogleString logs_buffer;
  auto logs = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_global_admin/v1/daemon/logs",
      RequestHeaders::kHead, &logs_buffer);
  ASSERT_TRUE(logs->done());
  EXPECT_EQ(RequestHeaders::kHead, fake_reader_->last_method_);
}

// The cap still holds: at most kMaxSharedReadClients callers wait; past
// that, 429 as before.  Leaves that cost the optimizer more keep one read
// and a 429.
TEST_F(AdminSiteDaemonTest, SharedReadsKeepTheirCap) {
  const char kUrl[] = "http://localhost/pagespeed_admin/v1/daemon/health";
  fake_reader_->hold_path_ = "/v1/health";

  std::vector<GoogleString> buffers(AdminDaemonHandler::kMaxSharedReadClients +
                                    2);
  std::vector<std::unique_ptr<StringAsyncFetch>> fetches;
  for (GoogleString& buffer : buffers) {
    fetches.push_back(FetchAdminPage(daemon_site_.get(), kUrl,
                                     RequestHeaders::kGet, &buffer));
  }
  // The read, kMaxSharedReadClients callers waiting on it, one refused.
  for (size_t i = 0; i + 1 < fetches.size(); ++i) {
    EXPECT_FALSE(fetches[i]->done()) << i;
  }
  ASSERT_TRUE(fetches.back()->done());
  EXPECT_EQ(429, fetches.back()->response_headers()->status_code());
  EXPECT_EQ(1, fake_reader_->call_count_);
  fake_reader_->CompleteAllHeld();
  for (size_t i = 0; i + 1 < fetches.size(); ++i) {
    ASSERT_TRUE(fetches[i]->done()) << i;
    EXPECT_EQ(HttpStatus::kOK, fetches[i]->response_headers()->status_code());
  }

  fake_reader_->hold_path_ = "/v1/logs";
  GoogleString logs1, logs2;
  auto first = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_global_admin/v1/daemon/logs",
      RequestHeaders::kGet, &logs1);
  auto second = FetchAdminPage(
      daemon_site_.get(), "http://localhost/pagespeed_global_admin/v1/daemon/logs",
      RequestHeaders::kGet, &logs2);
  ASSERT_TRUE(second->done());
  EXPECT_EQ(429, second->response_headers()->status_code());
  fake_reader_->CompleteAllHeld();
  ASSERT_TRUE(first->done());
  EXPECT_EQ(0, AdminDaemonHandler::SharedReadWaitersForTesting());
}

// The waiter cap is counted across every virtual host's handler in the
// process: with a hung optimizer the waiting requests do not grow with the
// number of hosts.
TEST_F(AdminSiteDaemonTest, SharedReadWaitersAreCappedAcrossHandlers) {
  ASSERT_EQ(8, AdminDaemonHandler::kMaxSharedReadClients);
  FakeDaemonReader* other_reader = new FakeDaemonReader(message_handler());
  auto other_site =
      std::make_unique<AdminSite>(timer(), message_handler(), other_reader);
  fake_reader_->hold_path_ = "/v1/health";
  other_reader->hold_path_ = "/v1/health";
  const char kUrl[] = "http://localhost/pagespeed_admin/v1/daemon/health";
  // One read on each host, then waiters split across the two hosts up to
  // the cap.
  std::vector<GoogleString> buffers(AdminDaemonHandler::kMaxSharedReadClients +
                                    3);
  std::vector<std::unique_ptr<StringAsyncFetch>> fetches;
  for (size_t i = 0; i < buffers.size(); ++i) {
    AdminSite* site = (i % 2 == 0) ? daemon_site_.get() : other_site.get();
    fetches.push_back(
        FetchAdminPage(site, kUrl, RequestHeaders::kGet, &buffers[i]));
  }
  EXPECT_EQ(1, fake_reader_->call_count_);
  EXPECT_EQ(1, other_reader->call_count_);
  EXPECT_EQ(AdminDaemonHandler::kMaxSharedReadClients,
            AdminDaemonHandler::SharedReadWaitersForTesting());
  // Two reads and kMaxSharedReadClients waiters held; the last one refused.
  for (size_t i = 0; i + 1 < fetches.size(); ++i) {
    EXPECT_FALSE(fetches[i]->done()) << i;
  }
  ASSERT_TRUE(fetches.back()->done());
  EXPECT_EQ(429, fetches.back()->response_headers()->status_code());
  fake_reader_->CompleteAllHeld();
  other_reader->CompleteAllHeld();
  for (size_t i = 0; i + 1 < fetches.size(); ++i) {
    ASSERT_TRUE(fetches[i]->done()) << i;
    EXPECT_EQ(HttpStatus::kOK, fetches[i]->response_headers()->status_code())
        << i;
  }
  EXPECT_EQ(0, AdminDaemonHandler::SharedReadWaitersForTesting());
  other_site.reset();
}

// A reader that answers on its own threads after a short delay, like the
// real transport, and records how many reads it had in flight at once.
class ThreadedDaemonReader : public DaemonReader {
 public:
  ~ThreadedDaemonReader() override { JoinAll(); }

  void Get(StringPiece daemon_path, size_t max_response_bytes,
           AsyncFetch* fetch, DaemonReadFailure* failure) override {
    const int now = in_flight_.fetch_add(1) + 1;
    int seen = max_in_flight_.load();
    while (now > seen && !max_in_flight_.compare_exchange_weak(seen, now)) {
    }
    reads_.fetch_add(1);
    std::lock_guard<std::mutex> lock(mutex_);
    threads_.emplace_back([this, fetch, failure] {
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
      *failure = DaemonReadFailure::kNone;
      fetch->response_headers()->set_status_code(HttpStatus::kOK);
      fetch->Write("{\"status\":\"ok\"}", nullptr);
      in_flight_.fetch_sub(1);
      fetch->Done(true);
    });
  }

  void JoinAll() {
    std::vector<std::thread> threads;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      threads.swap(threads_);
    }
    for (std::thread& t : threads) t.join();
  }

  std::atomic<int> in_flight_{0};
  std::atomic<int> max_in_flight_{0};
  std::atomic<int> reads_{0};

 private:
  std::mutex mutex_;
  std::vector<std::thread> threads_;
};

// A fetch another thread can wait on.
class WaitableFetch : public StringAsyncFetch {
 public:
  explicit WaitableFetch(const RequestContextPtr& context)
      : StringAsyncFetch(context) {}

  void HandleDone(bool success) override {
    std::lock_guard<std::mutex> lock(mutex_);
    StringAsyncFetch::HandleDone(success);
    finished_ = true;
    cv_.notify_all();
  }

  void Wait() {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return finished_; });
  }

 private:
  std::mutex mutex_;
  std::condition_variable cv_;
  bool finished_ = false;
};

// A console that is public by configuration tells the optimizer so for every
// reader who does not come from the server itself.
class PublicReaderTest : public AdminSiteDaemonTest {
 protected:
  void SetPublic(bool is_public) {
    SystemServerContext* context =
        static_cast<SystemServerContext*>(server_context_.get());
    context->global_options()->ClearSignatureForTesting();
    GoogleString message;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              context->global_system_rewrite_options()
                  ->ParseAndSetOptionFromName1("PublicAdminAccess",
                                               is_public ? "on" : "off",
                                               &message, message_handler()));
    server_context()->ComputeSignature(context->global_options());
  }

  std::unique_ptr<StringAsyncFetch> Read(StringPiece leaf, bool is_local,
                                         GoogleString* body,
                                         const char* own_marker = nullptr,
                                         bool is_global = true) {
    auto fetch = std::make_unique<StringAsyncFetch>(
        rewrite_driver()->request_context(), body);
    fetch->request_headers()->set_method(RequestHeaders::kGet);
    if (own_marker != nullptr) {
      fetch->request_headers()->Add(AdminDaemonHandler::kPublicReaderHeader,
                                    own_marker);
    }
    ReadPage(StrCat("v1/daemon/", leaf), is_local, is_global,
             rewrite_driver()->options(), fetch.get());
    return fetch;
  }

  void ReadPage(StringPiece page, bool is_local, bool is_global,
                const RewriteOptions* options, AsyncFetch* fetch) {
    const GoogleUrl gurl(
        StrCat("http://localhost/pagespeed_global_admin/", page));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* context =
        static_cast<SystemServerContext*>(server_context_.get());
    daemon_site_->AdminPage(
        is_global, gurl, query_params, options, nullptr, fetch, nullptr,
        nullptr, nullptr, nullptr, nullptr, context, factory()->statistics(),
        factory()->statistics(), context->global_system_rewrite_options(), "",
        "", is_local);
  }

  // Reads one of the module's own pages as every kind of reader.  The answer
  // must hold `shown` for all of them, and `secret` for all but the public one.
  void ExpectQueriesMasked(StringPiece page, bool is_global,
                           const RewriteOptions* options, const char* shown,
                           const char* secret, bool says_so = true) {
    for (const bool is_public : {false, true}) {
      for (const bool is_local : {false, true}) {
        SCOPED_TRACE(StrCat(page, is_public ? " public" : " restricted",
                            is_local ? " local" : " remote"));
        SetPublic(is_public);
        GoogleString body;
        StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
        fetch.request_headers()->set_method(RequestHeaders::kGet);
        ReadPage(page, is_local, is_global, options, &fetch);
        ASSERT_TRUE(fetch.done());
        EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code());
        EXPECT_THAT(body, ::testing::HasSubstr(shown));
        const bool hidden = is_public && !is_local;
        EXPECT_EQ(!hidden, body.find(secret) != GoogleString::npos) << body;
        EXPECT_EQ(hidden, body.find("***") != GoogleString::npos) << body;
        EXPECT_EQ(hidden && says_so,
                  body.find("\"query_values_hidden\":true") !=
                      GoogleString::npos)
            << body;
      }
    }
  }
};

constexpr char kOneUrl[] = "?url=%2Fa%3Fid%3D1&hostname=a.test&scheme=http";

TEST_F(PublicReaderTest, EveryReadOfAPublicReaderCarriesTheHeader) {
  const GoogleString leaves[] = {"health",
                                 "stats",
                                 "cooldowns",
                                 "cache/urls",
                                 "logs",
                                 StrCat("cache/alternates", kOneUrl),
                                 StrCat("cache/content", kOneUrl,
                                        "&alternate_id=1")};
  ASSERT_EQ(AdminDaemonHandler::kNumEndpoints,
            static_cast<int>(sizeof(leaves) / sizeof(leaves[0])));
  for (const GoogleString& leaf : leaves) {
    for (const bool is_public : {false, true}) {
      for (const bool is_local : {false, true}) {
        SetPublic(is_public);
        GoogleString body;
        const int calls = fake_reader_->call_count_;
        Read(leaf, is_local, &body);
        ASSERT_EQ(calls + 1, fake_reader_->call_count_) << leaf;
        EXPECT_EQ(is_public && !is_local ? "1" : "",
                  fake_reader_->last_public_reader_)
            << leaf << " public " << is_public << " local " << is_local;
      }
    }
  }
}

TEST_F(PublicReaderTest, TheVisitorsOwnHeaderIsNotCopied) {
  for (const char* own : {"0", "1", ""}) {
    GoogleString body;
    SetPublic(true);
    Read("health", false, &body, own);
    EXPECT_EQ("1", fake_reader_->last_public_reader_);
    Read("health", true, &body, own);
    EXPECT_EQ("", fake_reader_->last_public_reader_);
    SetPublic(false);
    Read("health", false, &body, own);
    EXPECT_EQ("", fake_reader_->last_public_reader_);
  }
}

TEST_F(PublicReaderTest, TheMessageHistoryHidesQueryValues) {
  // The log leaves out its oldest line.
  message_handler()->Message(kInfo, "started");
  message_handler()->Message(kWarning,
                             "Fetch of http://user:secret@a.test/x for "
                             "/page?token=secret failed");
  const RewriteOptions* options = rewrite_driver()->options();
  ExpectQueriesMasked("message_history", true, options, "/page?token=",
                      "secret");
  ExpectQueriesMasked("message_history?grouped=1", true, options,
                      "/page?token=", "secret");
}

TEST_F(PublicReaderTest, TheConfigurationHidesSecretsInUrls) {
  RewriteOptions* config =
      static_cast<SystemServerContext*>(server_context_.get())
          ->global_options();
  config->ClearSignatureForTesting();
  config->set_remote_configuration_url(
      "http://admin:secret@localhost/config?token=secret");
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_remote_configuration_url(
      "https://config.test/site?token=secret");
  for (const bool is_global : {false, true}) {
    ExpectQueriesMasked("config", is_global, options.get(),
                        "https://config.test/site?token=", "secret");
  }
  // The internal address is still hidden.
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  SetPublic(true);
  ReadPage("config", false, true, options.get(), &fetch);
  EXPECT_EQ(GoogleString::npos, body.find("localhost")) << body;
  EXPECT_THAT(body, ::testing::HasSubstr("/config?token=***"));
}

TEST_F(PublicReaderTest, ThePurgeSetHidesQueryValues) {
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  CopyOnWrite<PurgeSet> purges(options->purge_set());
  purges.MakeWriteable()->Put("http://localhost/own.css?id=secret", 2000);
  ASSERT_TRUE(options->UpdateCachePurgeSet(purges));
  for (const bool is_global : {false, true}) {
    ExpectQueriesMasked("cache?purge_set", is_global, options.get(),
                        "http://localhost/own.css?id=", "secret");
  }
  // The time of a record stays.
  SetPublic(true);
  GoogleString body;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  ReadPage("cache?purge_set", false, true, options.get(), &fetch);
  EXPECT_THAT(body, ::testing::HasSubstr("/own.css?id=***@Thu, 01 Jan 1970"));
}

TEST_F(PublicReaderTest, TheRulePackDecisionsHideQueryValues) {
  const std::filesystem::path log_dir =
      std::filesystem::path(GTestTempDir()) / "public_reader_rule_packs";
  const std::filesystem::path day_dir = log_dir / "packs" / "edge-seo";
  std::filesystem::remove_all(log_dir);
  std::filesystem::create_directories(day_dir);
  {
    std::ofstream out(day_dir / RulePackDecisionLog::FileName(
                                    RulePackDecisionLog::UtcDate(
                                        timer()->NowMs())));
    out << "{\"ts\":" << timer()->NowMs()
        << ",\"pack\":\"edge-seo@0.1.0\",\"host\":\"localhost\","
           "\"path\":\"/page?id=secret\",\"rule\":\"canonical-keep\","
           "\"action\":\"insert\",\"before\":\"\","
           "\"after\":\"https://localhost/page?id=secret\"}\n";
    // Not a row, and so shown as it is where the lines are.
    out << "/page?id=secret\n";
  }
  SystemRewriteOptions options("t", thread_system_.get());
  options.set_log_dir(log_dir.string());
  options.set_rule_pack_file("/nonexistent/pack.json");
  ExpectQueriesMasked("rule_packs?json=1", true, &options, "/page?id=",
                      "secret");
  ExpectQueriesMasked("rule_packs", true, &options, "/page?id=", "secret",
                      false /* says_so */);
  ExpectQueriesMasked("rule_packs?raw=1", true, &options, "/page?",
                      "secret", false /* says_so */);
}

// A read in flight is shared, but never between the two kinds of reader.
TEST_F(PublicReaderTest, ThePublicReaderSharesNoReadWithAnother) {
  SetPublic(true);
  fake_reader_->hold_path_ = "/v1/cache/cooldowns";
  GoogleString bodies[4];
  std::unique_ptr<StringAsyncFetch> fetches[4];
  for (int i = 0; i < 4; ++i) {
    fetches[i] = Read("cooldowns", i % 2 == 0 /* is_local */, &bodies[i]);
  }
  ASSERT_EQ(2, fake_reader_->call_count_);
  const auto held = fake_reader_->held_all_;
  fake_reader_->held_all_.clear();
  fake_reader_->body_ = "{\"for\":\"local\"}";
  fake_reader_->Complete(held[0].first, held[0].second);
  EXPECT_FALSE(fetches[1]->done());
  EXPECT_FALSE(fetches[3]->done());
  fake_reader_->body_ = "{\"for\":\"public\"}";
  fake_reader_->Complete(held[1].first, held[1].second);
  for (int i = 0; i < 4; ++i) {
    ASSERT_TRUE(fetches[i]->done()) << i;
    EXPECT_EQ(i % 2 == 0 ? "{\"for\":\"local\"}" : "{\"for\":\"public\"}",
              bodies[i]);
  }
}

TEST_F(PublicReaderTest, WhatTheOptimizerRefusesHasAReasonOfItsOwn) {
  fake_reader_->status_ = HttpStatus::kUnauthorized;
  fake_reader_->body_ = "{\"error\":{\"code\":\"UNAUTHORIZED\"}}";
  SetPublic(true);
  for (const GoogleString& leaf :
       {GoogleString("logs"), StrCat("cache/alternates", kOneUrl),
        StrCat("cache/content", kOneUrl, "&alternate_id=1")}) {
    GoogleString body;
    auto fetch = Read(leaf, false, &body);
    EXPECT_EQ(HttpStatus::kForbidden,
              fetch->response_headers()->status_code());
    EXPECT_EQ("{\"error\":\"hidden_from_public_reader\"}", body) << leaf;
  }
  // Any other reader gets the answer as before.
  GoogleString body;
  auto fetch = Read(StrCat("cache/alternates", kOneUrl), true, &body);
  EXPECT_EQ(HttpStatus::kUnauthorized,
            fetch->response_headers()->status_code());
}

// Several viewers polling the status leaves at the same time, on real
// threads: nobody is refused, every caller gets the answer, and the
// optimizer never sees more than one read per leaf at a time.
TEST_F(AdminSiteDaemonTest, ConcurrentViewersGetNo429s) {
  ThreadedDaemonReader* reader = new ThreadedDaemonReader;
  auto site = std::make_unique<AdminSite>(timer(), message_handler(), reader);
  constexpr int kViewers = 8;
  constexpr int kPolls = 25;
  const char* const kLeaves[] = {"health", "stats", "cooldowns"};
  std::vector<std::unique_ptr<WaitableFetch>> fetches;
  for (int i = 0; i < kViewers * kPolls; ++i) {
    fetches.push_back(
        std::make_unique<WaitableFetch>(rewrite_driver()->request_context()));
    fetches.back()->request_headers()->set_method(RequestHeaders::kGet);
  }
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  SystemRewriteOptions* global_options = ssc->global_system_rewrite_options();
  const RewriteOptions* options = rewrite_driver()->options();
  Statistics* stats = factory()->statistics();
  std::vector<std::thread> viewers;
  for (int v = 0; v < kViewers; ++v) {
    viewers.emplace_back([&, v] {
      for (int p = 0; p < kPolls; ++p) {
        WaitableFetch* fetch = fetches[v * kPolls + p].get();
        GoogleUrl gurl(StrCat("http://localhost/pagespeed_global_admin/",
                              "v1/daemon/", kLeaves[(v + p) % 3]));
        QueryParams query_params;
        site->AdminPage(true, gurl, query_params, options, nullptr, fetch,
                        nullptr, nullptr, nullptr, nullptr, nullptr, ssc,
                        stats, stats, global_options, "", "");
        fetch->Wait();
      }
    });
  }
  for (std::thread& t : viewers) t.join();
  reader->JoinAll();
  int ok = 0;
  for (const auto& fetch : fetches) {
    EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
    EXPECT_EQ("{\"status\":\"ok\"}", fetch->buffer());
    if (fetch->response_headers()->status_code() == HttpStatus::kOK) ++ok;
  }
  EXPECT_EQ(kViewers * kPolls, ok);
  // One read per leaf at a time: never more than the three leaves.
  EXPECT_LE(reader->max_in_flight_.load(), 3);
  // Callers shared reads: fewer reads than requests.  Eight viewers poll
  // three leaves whose reads take 3 ms, so viewers on one leaf overlap
  // (with no 429 above, an overlapping caller can only have shared a read).
  EXPECT_LT(reader->reads_.load(), kViewers * kPolls);
  // A viewer's polls come one after another, each answered by a read of
  // its own: never fewer reads than one viewer's polls.
  EXPECT_GE(reader->reads_.load(), kPolls);
  site.reset();
}

TEST_F(AdminSiteDaemonTest, PerSiteStatsWithoutAnOwnHostCarriesNoRow) {
  // A port that names no host for its site (IIS, Envoy, a site without a
  // usable name): every row is folded, none is shown.
  fake_reader_->body_ = kTwoSiteStats;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &buffer, false /* is_global */);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"hosts\":[]"));
  EXPECT_THAT(buffer, ::testing::HasSubstr("\"site\":\"\""));
  EXPECT_THAT(buffer, ::testing::Not(::testing::HasSubstr("example.test")));
}

TEST_F(AdminSiteDaemonTest, WholeServerStatsAnswerIsTheUpstreamBytes) {
  // Spacing and key order the module's own writer would never produce: the
  // whole-server console gets exactly what the optimizer sent.
  const char kOddlySpaced[] =
      "{ \"zeta\" : 1, \"serve_savings_by_host\" : {\"hosts\":[{\"host\":"
      "\"static.example.test\",\"hits\":3,\"original_bytes\":900,"
      "\"optimized_bytes\":300}], \"limit\":32, \"other\":{\"hits\":0,"
      "\"original_bytes\":0,\"optimized_bytes\":0}} , \"alpha\" :2 }";
  fake_reader_->body_ = kOddlySpaced;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://localhost/pagespeed_global_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &buffer, true /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(kOddlySpaced, buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteHealthIsTheUpstreamBytes) {
  // Only the leaves that name other sites are narrowed.
  fake_reader_->body_ = "{ \"status\" : \"ok\" }";
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/health",
                     RequestHeaders::kGet, &buffer, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ("{ \"status\" : \"ok\" }", buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteStatsAnswerThatIsNotAnObjectIsUnreachable) {
  for (const char* body :
       {"not json", "[]", "{\"a\":1} trailing",
        "{\"serve_savings_by_host\":{},\"serve_savings_by_host\":{\"hosts\":"
        "[{\"hits\":1,\"host\":\"static.example.test\",\"optimized_bytes\":1,"
        "\"original_bytes\":1}],\"limit\":32,\"other\":{\"hits\":0,"
        "\"optimized_bytes\":0,\"original_bytes\":0}}}"}) {
    fake_reader_->body_ = body;
    GoogleString buffer;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        "http://www.example.test/pagespeed_admin/v1/daemon/stats",
        RequestHeaders::kGet, &buffer, false /* is_global */, nullptr, nullptr,
        "www.example.test");
    ASSERT_TRUE(fetch->done()) << body;
    EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code())
        << body;
    EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer) << body;
  }
}

TEST_F(AdminSiteDaemonTest, PerSiteStatsErrorStatusCarriesNoUpstreamBody) {
  fake_reader_->status_ = 503;
  fake_reader_->body_ = "{\"error\":\"busy\",\"host\":\"static.example.test\"}";
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &buffer, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(503, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"daemon_error\"}", buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteStatsHeadSendsNoBody) {
  fake_reader_->body_ = kTwoSiteStats;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kHead, &buffer, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("", buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteStatsOverCapIsUnreachable) {
  fake_reader_->fail_ = true;
  fake_reader_->fail_reason_ = DaemonReadFailure::kTooLarge;
  GoogleString buffer;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://www.example.test/pagespeed_admin/v1/daemon/stats",
                     RequestHeaders::kGet, &buffer, false /* is_global */,
                     nullptr, nullptr, "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer);
}

TEST_F(AdminSiteDaemonTest, TheServerContextPassesTheOwnHostThrough) {
  // The ports call SystemServerContext::AdminPage; the own host must reach
  // the proxy from there.
  FakeDaemonReader* reader = new FakeDaemonReader(message_handler());
  reader->body_ = kTwoSiteStats;
  SystemServerContext* ssc =
      static_cast<SystemServerContext*>(server_context_.get());
  ssc->SetAdminSiteForTesting(
      std::make_unique<AdminSite>(timer(), message_handler(), reader));
  GoogleString buffer;
  StringAsyncFetch fetch(rewrite_driver()->request_context(), &buffer);
  fetch.request_headers()->set_method(RequestHeaders::kGet);
  GoogleUrl gurl("http://www.example.test/pagespeed_admin/v1/daemon/stats");
  QueryParams query_params;
  query_params.ParseFromUrl(gurl);
  ssc->AdminPage(false /* global */, gurl, query_params,
                 rewrite_driver()->options(), &fetch, "", "www.example.test");
  ASSERT_TRUE(fetch.done());
  EXPECT_EQ(kOwnRowOnly, buffer);
}

// Two sites' cooldown entries, as the optimizer writes them.
constexpr char kTwoSiteCooldowns[] =
    "{\"cooldowns\":["
    "{\"duration_seconds\":60,\"hostname\":\"www.example.test\","
    "\"reason\":\"processing\",\"remaining_seconds\":30,\"scheme\":\"https\","
    "\"url\":\"/a.css\"},"
    "{\"duration_seconds\":60,\"hostname\":\"static.example.test\","
    "\"reason\":\"processing\",\"remaining_seconds\":20,\"scheme\":\"https\","
    "\"url\":\"/b.js\"}],"
    "\"count\":2,\"enabled\":true}";

TEST_F(AdminSiteDaemonTest, PerSiteCooldownsListOnlyItsOwnHost) {
  fake_reader_->body_ = kTwoSiteCooldowns;
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://www.example.test/pagespeed_admin/v1/daemon/cooldowns",
      RequestHeaders::kGet, &buffer, false /* is_global */, nullptr, nullptr,
      "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ("/v1/cache/cooldowns", fake_reader_->last_daemon_path_);
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ(
      "{\"cooldowns\":[{\"duration_seconds\":60,\"hostname\":"
      "\"www.example.test\",\"reason\":\"processing\",\"remaining_seconds\":"
      "30,\"scheme\":\"https\",\"url\":\"/a.css\"}],\"count\":1,"
      "\"enabled\":true}",
      buffer);
}

TEST_F(AdminSiteDaemonTest, WholeServerCooldownsAreTheUpstreamBytes) {
  fake_reader_->body_ = kTwoSiteCooldowns;
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://localhost/pagespeed_global_admin/v1/daemon/cooldowns",
      RequestHeaders::kGet, &buffer, true /* is_global */, nullptr, nullptr,
      "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(kTwoSiteCooldowns, buffer);
}

TEST_F(AdminSiteDaemonTest,
       PerSiteCooldownsAnswerThatIsNotAnObjectIsUnreachable) {
  fake_reader_->body_ =
      "[{\"hostname\":\"static.example.test\",\"url\":\"/b.js\"}]";
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://www.example.test/pagespeed_admin/v1/daemon/cooldowns",
      RequestHeaders::kGet, &buffer, false /* is_global */, nullptr, nullptr,
      "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kBadGateway, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"daemon_unreachable\"}", buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteCooldownsErrorStatusCarriesNoUpstreamBody) {
  fake_reader_->status_ = 503;
  fake_reader_->body_ = kTwoSiteCooldowns;
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://www.example.test/pagespeed_admin/v1/daemon/cooldowns",
      RequestHeaders::kGet, &buffer, false /* is_global */, nullptr, nullptr,
      "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(503, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"error\":\"daemon_error\"}", buffer);
}

TEST_F(AdminSiteDaemonTest, PerSiteCooldownsHeadSendsNoBody) {
  fake_reader_->body_ = kTwoSiteCooldowns;
  GoogleString buffer;
  auto fetch = FetchAdminPage(
      daemon_site_.get(),
      "http://www.example.test/pagespeed_admin/v1/daemon/cooldowns",
      RequestHeaders::kHead, &buffer, false /* is_global */, nullptr, nullptr,
      "www.example.test");
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("", buffer);
}

// The HTML cache circuit breaker's admin seam, with a real breaker whose
// record is kept in memory.
class MemoryBreakerControl : public DaemonHtmlBreakerControl {
 public:
  MemoryBreakerControl(Timer* timer, MessageHandler* handler)
      : breaker_(MakeDeps(timer, handler)) {}
  DaemonHtmlBreakerStatus BreakerStatus() const override {
    return breaker_.Status();
  }
  const char* BreakerModeName() const override {
    return breaker_.state() == DaemonHtmlBreakerState::kContent ? "report-only"
           : breaker_.state() == DaemonHtmlBreakerState::kHitPath
               ? "serve-variants"
               : "serve-cached-html";
  }
  void RearmBreaker(uint64 generation, int64 trip_time_s,
                    RearmDone done) override {
    ++rearm_calls;
    done(breaker_.Rearm(generation, trip_time_s, [this] {
      ++purges;
      return true;
    }));
  }
  void Trip(DaemonHtmlInvariant counter) {
    breaker_.NoteInvariant(counter);
    breaker_.FlushPending();
  }
  // Trips this process without writing the record yet: the moment between
  // a trip and its write.
  void TripUnwritten(DaemonHtmlInvariant counter) {
    breaker_.NoteInvariant(counter);
  }
  DaemonHtmlBreaker breaker_;
  int rearm_calls = 0;
  int purges = 0;

 private:
  static DaemonHtmlBreaker::Deps MakeDeps(Timer* timer,
                                          MessageHandler* handler) {
    DaemonHtmlBreaker::Deps deps;
    deps.timer = timer;
    deps.handler = handler;
    deps.site_label = "example.com";
    return deps;
  }
};

class AdminSiteBreakerTest : public AdminSiteDaemonTest {
 protected:
  void SetUp() override {
    AdminSiteDaemonTest::SetUp();
    control_ =
        std::make_unique<MemoryBreakerControl>(timer(), message_handler());
  }
  void Attach() {
    static_cast<SystemServerContextNoProxyHtml*>(server_context_.get())
        ->set_breaker_control(control_.get());
  }
  void TearDown() override {
    static_cast<SystemServerContextNoProxyHtml*>(server_context_.get())
        ->set_breaker_control(nullptr);
    AdminSiteDaemonTest::TearDown();
  }
  // Declares the admin pages public (PublicAdminAccess on).
  void MakePublic() {
    GoogleString msg;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              static_cast<SystemServerContext*>(server_context_.get())
                  ->global_system_rewrite_options()
                  ->ParseAndSetOptionFromName1("PublicAdminAccess", "on", &msg,
                                               message_handler()));
  }
  // A console POST of `url` (with the console's header) through AdminPage,
  // as a port makes it after it judged whether the request is local.
  std::unique_ptr<StringAsyncFetch> PostAdmin(AdminSite* site,
                                              const GoogleString& url,
                                              const RewriteOptions* options,
                                              bool is_global,
                                              bool request_is_local,
                                              GoogleString* body) {
    std::unique_ptr<StringAsyncFetch> fetch(
        new StringAsyncFetch(rewrite_driver()->request_context(), body));
    fetch->request_headers()->set_method(RequestHeaders::kPost);
    fetch->request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(url);
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* ssc =
        static_cast<SystemServerContext*>(server_context_.get());
    site->AdminPage(is_global, gurl, query_params, options,
                    nullptr /* cache_path */, fetch.get(), nullptr, nullptr,
                    nullptr, nullptr, nullptr, ssc, factory()->statistics(),
                    factory()->statistics(),
                    ssc->global_system_rewrite_options(), "" /* request_body */,
                    StringPiece(), request_is_local);
    return fetch;
  }
  GoogleString RearmParam(const DaemonHtmlTripRecord& r) {
    return StrCat(absl::StrCat(r.generation), ":",
                  Integer64ToString(r.trip_time_s));
  }
  GoogleString RearmUrl(const DaemonHtmlTripRecord& r, int64 time_delta = 0) {
    return StrCat(
        "http://example.com/pagespeed_admin/html_cache_breaker?rearm=",
        absl::StrCat(r.generation), ":",
        Integer64ToString(r.trip_time_s + time_delta));
  }
  std::unique_ptr<MemoryBreakerControl> control_;
};

TEST_F(AdminSiteBreakerTest, WithoutAnEngineTheBreakerIsUnavailable) {
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_admin/html_cache_breaker",
                     RequestHeaders::kGet, &body, false /* vhost */);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_EQ("{\"available\":false}", body);
}

TEST_F(AdminSiteBreakerTest, ShowsTheTripAndReArmsByCompareAndClear) {
  Attach();
  control_->Trip(DaemonHtmlInvariant::kHitForbiddenHeader);
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_admin/html_cache_breaker",
                     RequestHeaders::kGet, &body, false /* vhost */);
  ASSERT_TRUE(fetch->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"available\":true"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"state\":\"content\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"mode\":\"report-only\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"generation\":\"0\""));
  EXPECT_THAT(body, ::testing::HasSubstr(
                        "\"counter\":\"daemon_html_hit_forbidden_header\""));
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  EXPECT_THAT(
      body, ::testing::HasSubstr(StrCat("\"trip_time_s\":",
                                        Integer64ToString(shown.trip_time_s))));

  // A state change: GET is refused, so is a POST without the console's
  // header; neither reaches the breaker.
  body.clear();
  auto get = FetchAdminPage(daemon_site_.get(), RearmUrl(shown),
                            RequestHeaders::kGet, &body, false);
  EXPECT_EQ(405, get->response_headers()->status_code());
  body.clear();
  auto cross = FetchAdminPage(daemon_site_.get(), RearmUrl(shown),
                              RequestHeaders::kPost, &body, false);
  EXPECT_EQ(403, cross->response_headers()->status_code());
  EXPECT_EQ(0, control_->rearm_calls);
  // Malformed.
  body.clear();
  auto bad = FetchAdminPage(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/html_cache_breaker?rearm=x:1",
      RequestHeaders::kPost, &body, false, "XMLHttpRequest");
  EXPECT_EQ(400, bad->response_headers()->status_code());
  EXPECT_EQ(0, control_->rearm_calls);

  // A stale view (another trip time) is refused.
  body.clear();
  auto stale =
      FetchAdminPage(daemon_site_.get(), RearmUrl(shown, 1),
                     RequestHeaders::kPost, &body, false, "XMLHttpRequest");
  ASSERT_TRUE(stale->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"refused\""));
  EXPECT_EQ(DaemonHtmlBreakerState::kContent, control_->breaker_.state());

  // The one shown: cleared, purged (a content trip), generation 1.
  body.clear();
  auto ok =
      FetchAdminPage(daemon_site_.get(), RearmUrl(shown), RequestHeaders::kPost,
                     &body, false, "XMLHttpRequest");
  ASSERT_TRUE(ok->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":true"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"rearmed\""));
  EXPECT_THAT(body, ::testing::HasSubstr("\"after\":{\"generation\":\"1\""));
  EXPECT_EQ(1, control_->purges);
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

// A re-arm that reaches a process holding a trip not yet in the record
// answers with the real outcome, never "not tripped" with success.
TEST_F(AdminSiteBreakerTest, AReArmInTheWindowBeforeTheTripIsWritten) {
  Attach();
  // Armed, no trip: nothing to re-arm, and that is a success.
  DaemonHtmlTripRecord armed;
  GoogleString body;
  auto none =
      FetchAdminPage(daemon_site_.get(), RearmUrl(armed), RequestHeaders::kPost,
                     &body, false, "XMLHttpRequest");
  ASSERT_TRUE(none->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":true"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"not_tripped\""));

  // Tripped, not written yet; the caller still names the armed record.
  control_->TripUnwritten(DaemonHtmlInvariant::kHitRecorded);
  ASSERT_TRUE(control_->BreakerStatus().write_pending);
  body.clear();
  auto stale =
      FetchAdminPage(daemon_site_.get(), RearmUrl(armed), RequestHeaders::kPost,
                     &body, false, "XMLHttpRequest");
  ASSERT_TRUE(stale->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":false"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"refused\""));
  EXPECT_EQ(DaemonHtmlBreakerState::kHitPath, control_->breaker_.state());

  // Naming the trip now in the record clears it.
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  ASSERT_EQ(DaemonHtmlBreakerState::kHitPath, shown.state);
  body.clear();
  auto ok =
      FetchAdminPage(daemon_site_.get(), RearmUrl(shown), RequestHeaders::kPost,
                     &body, false, "XMLHttpRequest");
  ASSERT_TRUE(ok->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"success\":true"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"rearmed\""));
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

// The purge request's re-arm parameter: re-armed first, the purge only when
// that cleared the trip.
TEST_F(AdminSiteBreakerTest, APurgeWithTheReArmParameterReArmsFirst) {
  Attach();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_enable_cache_purge(true);
  PurgeRecordingAdminSite site(timer(), message_handler());
  auto purge = [&](const GoogleString& rearm, GoogleString* body) {
    StringAsyncFetch fetch(rewrite_driver()->request_context(), body);
    fetch.request_headers()->set_method(RequestHeaders::kPost);
    fetch.request_headers()->Add("X-Requested-With", "XMLHttpRequest");
    GoogleUrl gurl(StrCat(
        "http://example.com/pagespeed_admin/cache?purge=http://example.com/"
        "x.css&rearm=",
        rearm));
    QueryParams query_params;
    query_params.ParseFromUrl(gurl);
    SystemServerContext* ssc =
        static_cast<SystemServerContext*>(server_context_.get());
    site.AdminPage(false /* vhost */, gurl, query_params, options.get(),
                   nullptr /* cache_path */, &fetch, nullptr, nullptr, nullptr,
                   nullptr, nullptr, ssc, factory()->statistics(),
                   factory()->statistics(),
                   ssc->global_system_rewrite_options(), "" /* request_body */,
                   StringPiece());
    EXPECT_TRUE(fetch.done());
  };
  GoogleString body;
  purge(StrCat(absl::StrCat(shown.generation), ":",
               Integer64ToString(shown.trip_time_s + 5)),
        &body);
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"refused\""));
  EXPECT_EQ(0, site.num_purges_);
  EXPECT_EQ(DaemonHtmlBreakerState::kHitPath, control_->breaker_.state());
  body.clear();
  purge(StrCat(absl::StrCat(shown.generation), ":",
               Integer64ToString(shown.trip_time_s)),
        &body);
  EXPECT_EQ(1, site.num_purges_);
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
  // A hit-path re-arm purges nothing of its own.
  EXPECT_EQ(0, control_->purges);
  body.clear();
  purge("nonsense", &body);
  EXPECT_EQ(1, site.num_purges_);
}


TEST_F(AdminSiteBreakerTest, ReArmFromARemoteClientOnAPublicAdminIsRefused) {
  Attach();
  MakePublic();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  GoogleString body;
  auto refused = PostAdmin(daemon_site_.get(), RearmUrl(shown),
                           rewrite_driver()->options(), false /* vhost */,
                           false /* request_is_local */, &body);
  ASSERT_TRUE(refused->done());
  EXPECT_EQ(HttpStatus::kForbidden, refused->response_headers()->status_code());
  EXPECT_EQ(
      "{\"success\":false,\"error\":\"Re-arm is accepted from the server "
      "itself only while PublicAdminAccess is on.\"}",
      body);
  EXPECT_EQ(0, control_->rearm_calls);
  EXPECT_EQ(DaemonHtmlBreakerState::kHitPath, control_->breaker_.state());

  // The method and header check still comes first.
  body.clear();
  auto get = FetchAdminPage(daemon_site_.get(), RearmUrl(shown),
                            RequestHeaders::kGet, &body, false);
  EXPECT_EQ(405, get->response_headers()->status_code());
  // So does nothing else: a malformed re-arm is refused the same way.
  body.clear();
  auto bad = PostAdmin(
      daemon_site_.get(),
      "http://example.com/pagespeed_admin/html_cache_breaker?rearm=x:1",
      rewrite_driver()->options(), false, false, &body);
  EXPECT_EQ(HttpStatus::kForbidden, bad->response_headers()->status_code());
  EXPECT_EQ(0, control_->rearm_calls);
}

TEST_F(AdminSiteBreakerTest, ReArmFromTheServerItselfOnAPublicAdminIsAccepted) {
  Attach();
  MakePublic();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  GoogleString body;
  auto ok = PostAdmin(daemon_site_.get(), RearmUrl(shown),
                      rewrite_driver()->options(), false /* vhost */,
                      true /* request_is_local */, &body);
  ASSERT_TRUE(ok->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"rearmed\""));
  EXPECT_EQ(1, control_->rearm_calls);
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

TEST_F(AdminSiteBreakerTest, ReArmFromARemoteClientIsAcceptedWhenNotPublic) {
  Attach();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  GoogleString body;
  auto ok = PostAdmin(daemon_site_.get(), RearmUrl(shown),
                      rewrite_driver()->options(), false /* vhost */,
                      false /* request_is_local */, &body);
  ASSERT_TRUE(ok->done());
  EXPECT_THAT(body, ::testing::HasSubstr("\"outcome\":\"rearmed\""));
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

// A caller that does not say whether the request is local is refused on a
// public admin.
TEST_F(AdminSiteBreakerTest, ReArmWithoutTheLocalFlagOnAPublicAdminIsRefused) {
  Attach();
  MakePublic();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  GoogleString body;
  auto refused =
      FetchAdminPage(daemon_site_.get(), RearmUrl(shown), RequestHeaders::kPost,
                     &body, false /* vhost */, "XMLHttpRequest");
  ASSERT_TRUE(refused->done());
  EXPECT_EQ(HttpStatus::kForbidden, refused->response_headers()->status_code());
  EXPECT_EQ(0, control_->rearm_calls);
}

TEST_F(AdminSiteBreakerTest, BreakerStateStaysReadableOnAPublicAdmin) {
  Attach();
  MakePublic();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  GoogleString body;
  auto fetch =
      FetchAdminPage(daemon_site_.get(),
                     "http://example.com/pagespeed_admin/html_cache_breaker",
                     RequestHeaders::kGet, &body, false /* vhost */);
  ASSERT_TRUE(fetch->done());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"available\":true"));
  EXPECT_THAT(body, ::testing::HasSubstr("\"state\":\"hit-path\""));
}

TEST_F(AdminSiteBreakerTest, PurgeWithReArmFromARemoteClientOnAPublicAdmin) {
  Attach();
  MakePublic();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_enable_cache_purge(true);
  const GoogleString purge_set_before = options->PurgeSetString();
  PurgeRecordingAdminSite site(timer(), message_handler());
  const GoogleString purge_url = StrCat(
      "http://example.com/pagespeed_admin/cache?purge=http://example.com/"
      "x.css&rearm=",
      RearmParam(shown));

  // Refused as a whole: nothing purged, nothing re-armed.
  GoogleString body;
  auto refused = PostAdmin(&site, purge_url, options.get(), false /* vhost */,
                           false /* request_is_local */, &body);
  ASSERT_TRUE(refused->done());
  EXPECT_EQ(HttpStatus::kForbidden, refused->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("server itself only"));
  EXPECT_EQ(0, site.num_purges_);
  EXPECT_EQ(0, control_->rearm_calls);
  EXPECT_EQ(purge_set_before, options->PurgeSetString());
  EXPECT_EQ(DaemonHtmlBreakerState::kHitPath, control_->breaker_.state());

  // Ahead of the per-host scope checks: the answer is the same for a URL of
  // another host.
  body.clear();
  auto other_host = PostAdmin(
      &site,
      StrCat("http://example.com/pagespeed_admin/cache?purge=http://other.test/"
             "x.css&rearm=",
             RearmParam(shown)),
      options.get(), false, false, &body);
  EXPECT_EQ(HttpStatus::kForbidden,
            other_host->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("server itself only"));
  EXPECT_EQ(0, site.num_purges_);

  // Without the re-arm parameter it is an ordinary purge, which a public
  // console refuses from elsewhere while BlockPurges is not set.
  body.clear();
  auto plain = PostAdmin(
      &site,
      "http://example.com/pagespeed_admin/cache?purge=http://example.com/x.css",
      options.get(), false, false, &body);
  ASSERT_TRUE(plain->done());
  EXPECT_EQ(HttpStatus::kForbidden, plain->response_headers()->status_code());
  EXPECT_THAT(body, ::testing::HasSubstr("\"kind\":\"public_console\""));
  EXPECT_EQ(0, site.num_purges_);

  // From the server itself: re-armed, then purged.
  body.clear();
  auto local = PostAdmin(&site, purge_url, options.get(), false,
                         true /* request_is_local */, &body);
  ASSERT_TRUE(local->done());
  EXPECT_EQ(1, site.num_purges_);
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

// The Web Bot Auth signer breakdown counts for the whole server: exact only
// on the whole-server console where admin access is restricted, coarse on a
// per-host console and on a public admin.
TEST_F(AdminSiteBreakerTest, WebBotAuthSignersAreExactOnlyWhenNotPublic) {
  for (bool make_public : {false, true}) {
    if (make_public) MakePublic();
    for (bool is_global : {true, false}) {
      GoogleString body;
      auto fetch = FetchAdminPage(
          daemon_site_.get(),
          is_global
              ? "http://example.com/pagespeed_global_admin/web_bot_auth_signers"
              : "http://example.com/pagespeed_admin/web_bot_auth_signers",
          RequestHeaders::kGet, &body, is_global);
      ASSERT_TRUE(fetch->done());
      EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
      EXPECT_EQ(StrCat("{\"counting\":false,\"exact\":",
                       !make_public && is_global ? "true" : "false",
                       ",\"scope\":\"server\"}"),
                body)
          << "public=" << make_public << " global=" << is_global;
    }
  }
}

// A public console (PublicAdminAccess on) sees the configuration and the
// logs with every server path shortened to its last component and internal
// addresses masked; a restricted console sees the full text.  Every path
// here is under a "hidden-layout" directory, so one search finds any full
// path that survives.
class AdminSitePublicPathsTest : public AdminSiteDaemonTest {
 protected:
  static constexpr const char kHidden[] = "hidden-layout";

  void SetUp() override {
    AdminSiteDaemonTest::SetUp();
    global_ = static_cast<SystemServerContext*>(server_context_.get())
                  ->global_system_rewrite_options();
    for (RewriteOptions* options : {static_cast<RewriteOptions*>(global_),
                                    static_cast<RewriteOptions*>(options())}) {
      Set(options, "FileCachePath", "/var/hidden-layout/cache/pagespeed");
      Set(options, "LogDir", "/var/hidden-layout/my logs/pagespeed");
      Set(options, "SslCertFile", "/etc/hidden-layout/tls/cert.pem");
      Set(options, "RulePackFile", "/etc/hidden-layout/my packs/site.json");
      Set(options, "RedisServer", "10.20.30.40:6379");
      Set(options, "DownstreamCachePurgeLocationPrefix",
          "http://127.0.0.1:8020/purge");
    }
  }

  void Set(RewriteOptions* options, StringPiece name, StringPiece value) {
    GoogleString msg;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              options->ParseAndSetOptionFromName1(name, value, &msg,
                                                  message_handler()))
        << name << ": " << msg;
  }

  void MakePublic() { Set(global_, "PublicAdminAccess", "on"); }

  // The module's own log, holding paths in each shape a message has them.
  void LogPaths() {
    message_handler()->Message(kInfo, "Ignore the first line.");
    message_handler()->Message(
        kError, "Failed to open /var/hidden-layout/cache/pagespeed/x.lock: %s",
        "Permission denied");
    message_handler()->Message(
        kWarning, "Cannot read '/srv/hidden-layout/my site/a $b.css'");
    message_handler()->Message(kInfo,
                               "Redis at unix:/run/hidden-layout/r.sock");
    message_handler()->Message(
        kError, "Redis AUTH rejected by redis-hidden.example.com:6379: denied");
    message_handler()->Message(kWarning, "memcached 192.168.7.7:11211 down");
    message_handler()->Message(
        kInfo,
        "Fetch of https://example.com/hidden-layout-ok/a.css with "
        "Chrome/127.0.0.0 matched Disallow */wp-content/plugins/*");
  }

  GoogleString Get(StringPiece url, bool is_global = true,
                   int status = HttpStatus::kOK) {
    GoogleString body;
    auto fetch = FetchAdminPage(daemon_site_.get(), url.as_string(),
                                RequestHeaders::kGet, &body, is_global);
    EXPECT_TRUE(fetch->done()) << url;
    EXPECT_EQ(status, fetch->response_headers()->status_code())
        << url << ": " << body;
    return body;
  }

  GoogleString StatisticsConfig() {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    GoogleUrl url("http://example.com/pagespeed_statistics?config");
    QueryParams params;
    params.ParseFromUrl(url);
    SystemServerContext* system_context =
        static_cast<SystemServerContext*>(server_context_.get());
    daemon_site_->StatisticsPage(
        false /* vhost */, params, rewrite_driver()->options(), &fetch,
        nullptr /* system_caches */, nullptr /* filesystem_metadata_cache */,
        nullptr /* http_cache */, nullptr /* metadata_cache */,
        nullptr /* page_property_cache */, system_context,
        factory()->statistics(), factory()->statistics(), global_);
    return body;
  }

  // A page of the optimizer's log, as it writes one (compact, keys sorted).
  static constexpr const char kLogsPage[] =
      R"JSON({"entries":[{"details":{"path":"/opt/hidden-layout/w/x.bin"},)JSON"
      R"JSON("level":"warning","message":"spill to /tmp/hidden-layout/spill/7 )JSON"
      R"JSON(for https://example.com/hidden-layout-ok/b.png",)JSON"
      R"JSON("module":"cache","seq":4,"source":"cache",)JSON"
      R"JSON("timestamp":1759230000500,"type":"log"}],"gap":false,)JSON"
      R"JSON("more":false,"newest_seq":4,"next_since":4,"oldest_seq":4,)JSON"
      R"JSON("shed_total":0,"stream_id":"9f2c4e1a7b3d5c80"})JSON";

  // An optimizer cooldowns answer: its URLs are request paths.
  static constexpr const char kCooldownsPage[] =
      R"JSON({"cooldowns":[{"hostname":"example.com",)JSON"
      R"JSON("url":"/wp-content/uploads/2024/a.jpg"}]})JSON";

  // The cache page, as the admin dispatch calls it, with the test's caches.
  GoogleString Cache(StringPiece query) {
    GoogleString body;
    StringAsyncFetch fetch(rewrite_driver()->request_context(), &body);
    GoogleUrl gurl("http://example.com/pagespeed_global_admin/cache");
    GoogleUrl with_query(StrCat(gurl.Spec(), "?", query));
    QueryParams params;
    params.ParseFromUrl(with_query);
    daemon_site_->PrintCaches(
        true /* global */, AdminSite::kPageSpeedAdmin, gurl, params,
        rewrite_driver()->options(), nullptr /* cache_path */, &fetch,
        nullptr /* system_caches */, nullptr /* filesystem_metadata_cache */,
        http_cache(), lru_cache(), page_property_cache(), WiredServerContext(),
        global_->public_admin_access(), false /* request_is_local */);
    mock_scheduler()->AwaitQuiescence();
    EXPECT_TRUE(fetch.done()) << query;
    EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code())
        << query << ": " << body;
    return body;
  }

  // The optimizer leaf `leaf` of the whole-server console, answering `page`.
  GoogleString Daemon(StringPiece leaf, StringPiece page) {
    fake_reader_->body_ = page.as_string();
    return Get(
        StrCat("http://example.com/pagespeed_global_admin/v1/daemon/", leaf));
  }

  struct Answer {
    GoogleString name;
    GoogleString body;
    bool names_paths;  // a restricted console sees full paths in it
  };

  // savings_by_host with per-host statistics on and the serving host, an
  // internal name, counting with statistics of its own.
  GoogleString SavingsByHost() {
    SystemServerContext* ssc =
        static_cast<SystemServerContext*>(server_context_.get());
    SimpleStats own(thread_system_.get());
    own.AddVariable("image_served_original_bytes")->Add(10);
    Statistics* before = ssc->statistics();
    ssc->set_use_per_vhost_statistics_for_testing(true);
    ssc->set_statistics(&own);
    GoogleString body =
        Get("http://example.com/pagespeed_global_admin/savings_by_host");
    ssc->set_statistics(before);
    ssc->set_use_per_vhost_statistics_for_testing(false);
    EXPECT_THAT(body,
                ::testing::HasSubstr("\"image_served_original_bytes\":10"));
    return body;
  }

  // Every answer the console reads, on every page.
  std::vector<Answer> Answers() {
    const char kGlobal[] = "http://example.com/pagespeed_global_admin/";
    return {
        {"global config", Get(StrCat(kGlobal, "config")), true},
        {"vhost config",
         Get("http://example.com/pagespeed_admin/config", false /* vhost */),
         true},
        {"statistics?config", StatisticsConfig(), true},
        {"messages", Get(StrCat(kGlobal, "message_history")), true},
        {"grouped messages", Get(StrCat(kGlobal, "message_history?grouped=1")),
         true},
        {"stats_json", Get(StrCat(kGlobal, "stats_json")), false},
        {"statistics", Get(StrCat(kGlobal, "statistics")), false},
        {"histograms", Get(StrCat(kGlobal, "histograms")), false},
        // The test's statistics keep no history, so these two answer that
        // they cannot; with history they hold names and numbers only.
        {"console",
         Get(StrCat(kGlobal, "console?json"), true, HttpStatus::kNotFound),
         false},
        {"graphs",
         Get(StrCat(kGlobal, "graphs?json"), true, HttpStatus::kNotFound),
         false},
        {"rule packs", Get(StrCat(kGlobal, "rule_packs?json=1")), true},
        {"html cache breaker", Get(StrCat(kGlobal, "html_cache_breaker")),
         false},
        {"web bot auth signers", Get(StrCat(kGlobal, "web_bot_auth_signers")),
         false},
        {"savings by host", SavingsByHost(), false},
        {"cache", Cache(""), false},
        {"physical caches", Cache("physical_caches"), false},
        {"purge set", Cache("purge_set"), false},
        {"cache entry", Cache("url=http%3A%2F%2Fexample.com%2Fa.css"), false},
        {"optimizer health", Daemon("health", R"JSON({"status":"ok"})JSON"),
         false},
        {"optimizer stats", Daemon("stats", R"JSON({"requests":1})JSON"),
         false},
        {"optimizer cooldowns", Daemon("cooldowns", kCooldownsPage), false},
        {"optimizer cache urls",
         Daemon("cache/urls", R"JSON({"urls":[{"url":"https://example.com/)JSON"
                              R"JSON(hidden-layout-ok/a.css"}]})JSON"),
         false},
        {"optimizer log", Daemon("logs", kLogsPage), true},
    };
  }

  SystemRewriteOptions* global_ = nullptr;
};

TEST_F(AdminSitePublicPathsTest, RestrictedConsoleGetsTheFullText) {
  LogPaths();
  int hosts = 0;
  for (const Answer& answer : Answers()) {
    if (answer.names_paths) {
      EXPECT_THAT(answer.body, ::testing::HasSubstr(kHidden)) << answer.name;
    }
    EXPECT_THAT(answer.body,
                ::testing::Not(::testing::HasSubstr("\xE2\x80\xA6")))
        << answer.name;
    EXPECT_THAT(answer.body, ::testing::Not(::testing::HasSubstr("\\u2026")))
        << answer.name;
    hosts += answer.body.find("fake_hostname") != GoogleString::npos;
  }
  // The server's own (internal) host name is in the configuration, the
  // statistics and the rule pack answers.
  EXPECT_LE(4, hosts);
}

// Every admin answer the console reads, on every page: no full server path,
// internal address or internal host name of the server survives.
TEST_F(AdminSitePublicPathsTest, NoFullPathSurvivesOnAPublicConsole) {
  MakePublic();
  LogPaths();
  const std::vector<Answer> answers = Answers();
  EXPECT_EQ(23u, answers.size());
  for (const Answer& answer : answers) {
    // A URL keeps its request path; nothing else under the hidden
    // directories is left.
    GoogleString rest = answer.body;
    GlobalReplaceSubstring("/hidden-layout-ok/", "", &rest);
    for (const char* leak : {kHidden, "10.20.30.40", "127.0.0.1",
                             "fake_hostname", "192.168.7.7", "redis-hidden"}) {
      EXPECT_THAT(rest, ::testing::Not(::testing::HasSubstr(leak)))
          << answer.name << ": " << answer.body;
    }
  }
}

// The optimizer's cache index keeps its URLs, request paths and all.
TEST_F(AdminSitePublicPathsTest, PublicCacheIndexKeepsItsUrls) {
  MakePublic();
  const GoogleString body =
      Daemon("cache/urls",
             R"JSON({"urls":[{"url":"https://example.com/a/b/c.css"}]})JSON");
  EXPECT_EQ(R"JSON({"urls":[{"url":"https://example.com/a/b/c.css"}]})JSON",
            body);
}

// The optimizer's cooldowns hold request paths, which the console joins to
// the cache index: a public console gets them byte for byte.
TEST_F(AdminSitePublicPathsTest, PublicCooldownUrlsComeThroughUnchanged) {
  MakePublic();
  EXPECT_EQ(kCooldownsPage, Daemon("cooldowns", kCooldownsPage));
}

TEST_F(AdminSitePublicPathsTest, PublicConfigText) {
  MakePublic();
  const GoogleString body =
      Get("http://example.com/pagespeed_global_admin/config");
  // JSON-escaped: the ellipsis passes through as UTF-8.
  for (const char* line : {
           "FileCachePath (afcp)",
           "\xE2\x80\xA6/pagespeed\\n",
           "\xE2\x80\xA6/cert.pem\\n",
           "[internal address]\\n",
           // The purge location's origin, which the Domain Lawyer lists.
           "Domain Lawyer\\n  http://[internal address]/\\n",
       }) {
    EXPECT_THAT(body, ::testing::HasSubstr(line)) << body;
  }
}

TEST_F(AdminSitePublicPathsTest, PublicMessages) {
  MakePublic();
  LogPaths();
  const GoogleString plain =
      Get("http://example.com/pagespeed_global_admin/message_history");
  for (const char* text : {
           "Failed to open \xE2\x80\xA6/x.lock: Permission denied",
           "Cannot read '\xE2\x80\xA6/a $b.css'",
           "Redis at unix:\xE2\x80\xA6/r.sock",
           // A URL, a user agent and a wildcard stay as they are.
           "Fetch of https://example.com/hidden-layout-ok/a.css with "
           "Chrome/127.0.0.0 matched Disallow */wp-content/plugins/*",
           "Redis AUTH rejected by [internal address]: denied",
           "memcached [internal address] down",
       }) {
    EXPECT_THAT(plain, ::testing::HasSubstr(text)) << plain;
  }
  const GoogleString grouped = Get(
      "http://example.com/pagespeed_global_admin/message_history?grouped=1");
  EXPECT_THAT(grouped, ::testing::HasSubstr(
                           "Failed to open \xE2\x80\xA6/x.lock: Permission"))
      << grouped;
}

TEST_F(AdminSitePublicPathsTest, PublicOptimizerLog) {
  MakePublic();
  fake_reader_->body_ = kLogsPage;
  const GoogleString body =
      Get("http://example.com/pagespeed_global_admin/v1/daemon/logs");
  EXPECT_EQ(
      R"JSON({"entries":[{"details":{"path":"\u2026/x.bin"},)JSON"
      R"JSON("level":"warning","message":"spill to \u2026/7 )JSON"
      R"JSON(for https://example.com/hidden-layout-ok/b.png",)JSON"
      R"JSON("module":"cache","seq":4,"source":"cache",)JSON"
      R"JSON("timestamp":1759230000500,"type":"log"}],"gap":false,)JSON"
      R"JSON("more":false,"newest_seq":4,"next_since":4,"oldest_seq":4,)JSON"
      R"JSON("shed_total":0,"stream_id":"9f2c4e1a7b3d5c80"})JSON",
      body);
}

TEST_F(AdminSitePublicPathsTest, PublicOptimizerLogFailsClosed) {
  MakePublic();
  struct {
    const char* body;
    int upstream_status;
    int status;
    const char* answer;
  } const kCases[] = {
      {"not json /var/hidden-layout/x/y", 200, 502,
       "{\"error\":\"daemon_unreachable\"}"},
      {"{\"error\":\"/var/hidden-layout/x/y\"}", 500, 500,
       "{\"error\":\"daemon_error\"}"},
  };
  for (const auto& c : kCases) {
    fake_reader_->body_ = c.body;
    fake_reader_->status_ = c.upstream_status;
    GoogleString body;
    auto fetch = FetchAdminPage(
        daemon_site_.get(),
        "http://example.com/pagespeed_global_admin/v1/daemon/logs",
        RequestHeaders::kGet, &body);
    ASSERT_TRUE(fetch->done());
    EXPECT_EQ(c.status, fetch->response_headers()->status_code()) << c.body;
    EXPECT_EQ(c.answer, body);
  }
}

TEST_F(AdminSiteBreakerTest, PurgeWithReArmFromARemoteClientWhenNotPublic) {
  Attach();
  control_->Trip(DaemonHtmlInvariant::kHitRecorded);
  const DaemonHtmlTripRecord shown = control_->BreakerStatus().record;
  std::unique_ptr<RewriteOptions> options(rewrite_driver()->options()->Clone());
  options->set_enable_cache_purge(true);
  PurgeRecordingAdminSite site(timer(), message_handler());
  GoogleString body;
  auto ok = PostAdmin(
      &site,
      StrCat("http://example.com/pagespeed_admin/cache?purge=http://"
             "example.com/x.css&rearm=",
             RearmParam(shown)),
      options.get(), false /* vhost */, false /* request_is_local */, &body);
  ASSERT_TRUE(ok->done());
  EXPECT_EQ(1, site.num_purges_);
  EXPECT_EQ(DaemonHtmlBreakerState::kArmed, control_->breaker_.state());
}

}  // namespace

}  // namespace net_instaweb

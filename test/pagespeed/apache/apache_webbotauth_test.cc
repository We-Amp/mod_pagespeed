// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Web Bot Auth on Apache (pagespeed/apache/apache_webbotauth.h): the
// conformance vectors through the Apache request view, built the way httpd
// builds a request (header lines merged per field, the authority from the
// Host header or an absolute-form target), and the once-per-client-request
// rule across internal redirects and subrequests.

#include "pagespeed/apache/apache_webbotauth.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

#include "apr_pools.h"    // NOLINT
#include "apr_strings.h"  // NOLINT
#include "apr_tables.h"   // NOLINT
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/webbotauth/authority.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/webbotauth_service.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/webbotauth_conformance.h"
#include "test/pagespeed/system/webbotauth_test_signer.h"
// httpd after the module's own headers (see apache_httpd_includes.h).
#include "httpd.h"  // NOLINT

namespace net_instaweb {
namespace {

class ApacheWebBotAuthTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();
    GoogleString error;
    ASSERT_TRUE(LoadWbaConformanceSuite(&suite_, &error)) << error;
    harness_ = std::make_unique<WbaConformanceHarness>(suite_);
  }

  void TearDown() override {
    harness_.reset();
    MockApache::Terminate();
  }

  // A request built as httpd builds one for `v`: the HTTP/2 ":authority"
  // as a Host line (httpd has no HTTP/3; the vector's authority reaches it
  // the same way), every line added in wire order and then lines of one
  // field merged with ", " (ap_get_mime_headers_core), and the target
  // as sent.
  void Prepare(const WbaConformanceVector& v, request_rec* r) {
    memset(r, 0, sizeof(*r));
    MockApache::PrepareRequest(r);
    if (v.authority_source == "h2-authority" ||
        v.authority_source == "h3-authority") {
      apr_table_add(r->headers_in, "Host", v.authority.c_str());
    }
    for (const auto& [name, value] : v.headers) {
      apr_table_add(r->headers_in, name.c_str(), value.c_str());
    }
    apr_table_compress(r->headers_in, APR_OVERLAP_TABLES_MERGE);
    r->method = apr_pstrdup(r->pool, v.method.c_str());
    const GoogleString target =
        v.authority_source == "absolute-form"
            ? StrCat("http://", v.authority, v.wire_path)
            : v.wire_path;
    r->unparsed_uri = apr_pstrdup(r->pool, target.c_str());
  }

  const WbaConformanceVector* Find(StringPiece name) const {
    for (const WbaConformanceVector& v : suite_.vectors) {
      if (v.name == name) return &v;
    }
    return nullptr;
  }

  // The first vector that verifies, for the counting tests.
  const WbaConformanceVector* Verified() const {
    for (const WbaConformanceVector& v : suite_.vectors) {
      if (v.verdict == "verified-bot" || v.verdict == "signed-agent") {
        return &v;
      }
    }
    return nullptr;
  }

  static const char* Env(const request_rec& r) {
    return apr_table_get(r.subprocess_env, kApacheVerifiedBotEnv);
  }

  WbaConformanceSuite suite_;
  std::unique_ptr<WbaConformanceHarness> harness_;
};

TEST_F(ApacheWebBotAuthTest, VectorsThroughTheApacheView) {
  for (const WbaConformanceVector& v : suite_.vectors) {
    SCOPED_TRACE(v.name);
    request_rec r;
    Prepare(v, &r);
    const char* host = apr_table_get(r.headers_in, "Host");
    EXPECT_EQ(v.authority,
              webbotauth::RawRequestAuthority(
                  r.unparsed_uri, host == nullptr ? StringPiece() : host));
    ApacheWebBotAuthClassify(&r, &harness_->service());
    const webbotauth::WbaOutcome* outcome = ApacheWebBotAuthOutcome(&r);
    ASSERT_NE(nullptr, outcome);
    ExpectWbaConformance(v, *outcome);
    ASSERT_NE(nullptr, Env(r));
    EXPECT_STREQ(v.label.c_str(), Env(r));
    EXPECT_EQ(WebBotAuthService::AgentSignature(true, &outcome->verdict),
              ApacheWebBotAuthAgentSignature(&r, true));
    MockApache::CleanupRequest(&r);
  }
}

// Keys from fetched directories, read from the metadata cache the warmers
// fill, through the Apache request view: a key from either directory
// verifies, a kid-less one by its thumbprint, and nothing is fetched on the
// request path (the service has no fetcher at all).
TEST_F(ApacheWebBotAuthTest, ClassifiesWithWarmedKeys) {
  const int64_t now = 1765000000;
  std::unique_ptr<ThreadSystem> thread_system(Platform::CreateThreadSystem());
  MockTimer timer(thread_system->NewMutex(), now * Timer::kSecondMs);
  MemFileSystem file_system(thread_system.get(), &timer);
  NullMessageHandler handler;
  LRUCache cache(1 << 16);
  const WbaTestSigner signer_a(0x31);
  const WbaTestSigner signer_b(0x32);
  webbotauth::WarmKeyDirectoryCache(&cache, "wba", "dir-a.test",
                                    signer_a.Jwks("a-key"), now, 3600);
  webbotauth::WarmKeyDirectoryCache(&cache, "wba", "dir-b.test",
                                    signer_b.Jwks(""), now, 3600);
  WebBotAuthServiceConfig config;
  config.key_directory_url =
      "https://dir-a.test/.well-known/http-message-signatures-directory,"
      "https://dir-b.test/.well-known/http-message-signatures-directory";
  config.key_directory_allowlist = "https://dir-a.test,https://dir-b.test";
  config.verified_bots =
      StrCat("a-key@dir-a.test=BotA,", signer_b.Thumbprint(), "=BotB");
  WebBotAuthService service(config, &file_system, &timer, &handler, &cache,
                            nullptr);

  struct Case {
    const WbaTestSigner* signer;
    GoogleString keyid;
    const char* label;
  };
  const Case cases[] = {
      {&signer_a, "a-key", "BotA, ed25519-verified"},
      {&signer_b, signer_b.Thumbprint(), "BotB, ed25519-verified"},
      {&signer_a, signer_a.Thumbprint(), "signed-agent"},
      {&signer_b, "a-key", "unknown"},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.keyid);
    GoogleString signature_input;
    GoogleString signature;
    c.signer->Sign("www.site.test", c.keyid, now - 5, &signature_input,
                   &signature);
    request_rec r;
    memset(&r, 0, sizeof(r));
    MockApache::PrepareRequest(&r);
    apr_table_add(r.headers_in, "Host", "www.site.test");
    apr_table_add(r.headers_in, "Signature-Input", signature_input.c_str());
    apr_table_add(r.headers_in, "Signature", signature.c_str());
    r.method = "GET";
    r.unparsed_uri = apr_pstrdup(r.pool, "/page.html");
    ApacheWebBotAuthClassify(&r, &service);
    ASSERT_NE(nullptr, Env(r));
    EXPECT_STREQ(c.label, Env(r));
    MockApache::CleanupRequest(&r);
  }
}

// A child with no server that fetches key directories starts no warmer.
TEST_F(ApacheWebBotAuthTest, NoWarmersWithoutFetchedDirectories) {
  ApacheWebBotAuthStartWarmers(nullptr, {}, nullptr);
  EXPECT_EQ(0u, ApacheWebBotAuthWarmerCount());
}

// The view reads what the service's join reads on nginx: empty leading
// lines are skipped, every later separator stays.
TEST_F(ApacheWebBotAuthTest, HeaderViewReadsLikeTheJoinOnNginx) {
  request_rec r;
  memset(&r, 0, sizeof(r));
  MockApache::PrepareRequest(&r);
  apr_table_add(r.headers_in, "Signature-Input", "");
  apr_table_add(r.headers_in, "signature-input", "sig1=()");
  apr_table_add(r.headers_in, "Signature", "");
  apr_table_add(r.headers_in, "Signature", "");
  apr_table_add(r.headers_in, "Signature-Agent", "\"a\"");
  apr_table_add(r.headers_in, "Signature-Agent", "");
  apr_table_add(r.headers_in, "X-One", ",x,");
  apr_table_compress(r.headers_in, APR_OVERLAP_TABLES_MERGE);
  ApacheWebBotAuthHeaderView view(r.headers_in);
  EXPECT_TRUE(view.HasNonEmpty("SIGNATURE-INPUT"));
  EXPECT_FALSE(view.HasNonEmpty("Signature"));
  EXPECT_FALSE(view.HasNonEmpty("Absent"));
  std::vector<StringPiece> lines;
  view.Collect("Signature-Input", &lines);
  ASSERT_EQ(1u, lines.size());
  EXPECT_EQ("sig1=()", lines[0]);
  // A trailing empty line keeps its separator, as the join does on nginx
  // ("\"a\"" then "" joins to "\"a\", ").
  lines.clear();
  view.Collect("Signature-Agent", &lines);
  ASSERT_EQ(1u, lines.size());
  EXPECT_EQ("\"a\", ", lines[0]);
  // A single line is passed as sent.
  lines.clear();
  view.Collect("X-One", &lines);
  ASSERT_EQ(1u, lines.size());
  EXPECT_EQ(",x,", lines[0]);
  MockApache::CleanupRequest(&r);
}

// A configuration pass with the same counter path keeps the mapping; one
// with another path maps the new file instead.
TEST_F(ApacheWebBotAuthTest, CounterMappingFollowsThePath) {
  NullMessageHandler handler;
  const GoogleString a = StrCat(GTestTempDir(), "/apache_wba_counter_a");
  const GoogleString b = StrCat(GTestTempDir(), "/apache_wba_counter_b");
  std::remove(a.c_str());
  std::remove(b.c_str());
  ASSERT_TRUE(ApacheWebBotAuthMapCounter(a, &handler));
  webbotauth::WebBotAuthCounterStats* first =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, first);
  ASSERT_TRUE(ApacheWebBotAuthMapCounter(a, &handler));
  EXPECT_EQ(first, WebBotAuthService::counter_store());
  ASSERT_TRUE(ApacheWebBotAuthMapCounter(b, &handler));
  webbotauth::WebBotAuthCounterStats* second =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, second);
  webbotauth::RecordWebBotAuthOtherSignature(second);
  ASSERT_TRUE(ApacheWebBotAuthMapCounter(a, &handler));
  webbotauth::WebBotAuthCounterStats* third =
      WebBotAuthService::counter_store();
  ASSERT_NE(nullptr, third);
  // The file at `a`, not `b`: its count did not move.
  EXPECT_EQ(0u, third->other_total);
  WebBotAuthService::SetCounterStore(nullptr);
  webbotauth::CloseWebBotAuthCounter(third);
}

// The client request is classified and counted once. An internal redirect
// shares its pool and only gets X_VERIFIED_BOT; a subrequest gets nothing of
// its own (httpd copies the main request's environment into it); a second
// pass over the client request counts nothing.
class ApacheWebBotAuthCountTest : public ApacheWebBotAuthTest {
 protected:
  void SetUp() override {
    ApacheWebBotAuthTest::SetUp();
    counter_path_ = StrCat(GTestTempDir(), "/apache_wba_counter");
    std::remove(counter_path_.c_str());
    store_ = webbotauth::OpenOrCreateWebBotAuthCounter(counter_path_);
    ASSERT_NE(nullptr, store_);
    WebBotAuthService::SetCounterStore(store_);
  }

  void TearDown() override {
    WebBotAuthService::SetCounterStore(nullptr);
    webbotauth::CloseWebBotAuthCounter(store_);
    ApacheWebBotAuthTest::TearDown();
  }

  GoogleString counter_path_;
  webbotauth::WebBotAuthCounterStats* store_ = nullptr;
};

TEST_F(ApacheWebBotAuthCountTest, OncePerClientRequest) {
  const WbaConformanceVector* v = Verified();
  ASSERT_NE(nullptr, v);
  request_rec client;
  Prepare(*v, &client);
  ApacheWebBotAuthClassify(&client, &harness_->service());
  const webbotauth::WbaOutcome* outcome = ApacheWebBotAuthOutcome(&client);
  ASSERT_NE(nullptr, outcome);
  EXPECT_EQ(1u, store_->verified_total);

  // The hook again on the same request: nothing new.
  ApacheWebBotAuthClassify(&client, &harness_->service());
  EXPECT_EQ(outcome, ApacheWebBotAuthOutcome(&client));
  EXPECT_EQ(1u, store_->verified_total);

  // An internal redirect: httpd gives it the client request's pool and a
  // fresh environment. Its own request target and headers are not looked
  // at.
  request_rec redirect;
  memset(&redirect, 0, sizeof(redirect));
  redirect.pool = client.pool;
  redirect.prev = &client;
  redirect.headers_in = apr_table_make(client.pool, 4);
  redirect.subprocess_env = apr_table_make(client.pool, 4);
  redirect.method = client.method;
  redirect.unparsed_uri = apr_pstrdup(client.pool, "/index.html");
  ApacheWebBotAuthClassify(&redirect, &harness_->service());
  EXPECT_EQ(outcome, ApacheWebBotAuthOutcome(&redirect));
  ASSERT_NE(nullptr, Env(redirect));
  EXPECT_STREQ(v->label.c_str(), Env(redirect));
  EXPECT_EQ(1u, store_->verified_total);

  // A subrequest of the redirect reads the same outcome and is not
  // classified.
  request_rec sub;
  memset(&sub, 0, sizeof(sub));
  apr_pool_create(&sub.pool, client.pool);
  sub.main = &redirect;
  sub.headers_in = apr_table_make(sub.pool, 4);
  sub.subprocess_env = apr_table_make(sub.pool, 4);
  ApacheWebBotAuthClassify(&sub, &harness_->service());
  EXPECT_EQ(outcome, ApacheWebBotAuthOutcome(&sub));
  EXPECT_EQ(nullptr, Env(sub));
  EXPECT_EQ(1u, store_->verified_total);
  EXPECT_EQ(WebBotAuthService::AgentSignature(true, &outcome->verdict),
            ApacheWebBotAuthAgentSignature(&sub, true));

  MockApache::CleanupRequest(&client);
}

// An internal redirect whose client request was never classified (Web Bot
// Auth was off for the server that read it) is not classified either.
TEST_F(ApacheWebBotAuthCountTest, AnUnclassifiedChainStaysUnclassified) {
  const WbaConformanceVector* v = Verified();
  ASSERT_NE(nullptr, v);
  request_rec client;
  Prepare(*v, &client);
  request_rec redirect;
  memset(&redirect, 0, sizeof(redirect));
  redirect.pool = client.pool;
  redirect.prev = &client;
  redirect.headers_in = client.headers_in;
  redirect.subprocess_env = apr_table_make(client.pool, 4);
  redirect.method = client.method;
  redirect.unparsed_uri = client.unparsed_uri;
  ApacheWebBotAuthClassify(&redirect, &harness_->service());
  EXPECT_EQ(nullptr, ApacheWebBotAuthOutcome(&redirect));
  EXPECT_EQ(nullptr, Env(redirect));
  EXPECT_EQ(0u, store_->verified_total);
  EXPECT_EQ(DaemonHtmlAgentSignature::kNotReady,
            ApacheWebBotAuthAgentSignature(&redirect, true));
  MockApache::CleanupRequest(&client);
}

// Off: no service, so nothing is classified, counted or set, and the agent
// class gets no signature.
TEST_F(ApacheWebBotAuthCountTest, OffDoesNothing) {
  const WbaConformanceVector* v = Verified();
  ASSERT_NE(nullptr, v);
  request_rec r;
  Prepare(*v, &r);
  ApacheWebBotAuthClassify(&r, nullptr);
  EXPECT_EQ(nullptr, ApacheWebBotAuthOutcome(&r));
  EXPECT_EQ(nullptr, Env(r));
  EXPECT_EQ(0u, store_->verified_total);
  EXPECT_EQ(0u, store_->invalid_total);
  EXPECT_EQ(DaemonHtmlAgentSignature::kNone,
            ApacheWebBotAuthAgentSignature(&r, false));
  MockApache::CleanupRequest(&r);
}

}  // namespace
}  // namespace net_instaweb

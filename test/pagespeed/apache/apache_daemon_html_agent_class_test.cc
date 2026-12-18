// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The agent class on Apache: computed once per client request, in the pool
// an internal redirect shares, and counted once for its HTML page response.

#include <cctype>
#include <cstring>
#include <memory>

#include "apr_pools.h"   // NOLINT
#include "apr_tables.h"  // NOLINT
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/apache/apache_daemon_html.h"
#include "base/logging.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/agent_vectors.h"

namespace net_instaweb {
namespace {

const char kGptBot[] = "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)";

class ApacheDaemonHtmlAgentClassTest : public testing::Test {
 protected:
  ApacheDaemonHtmlAgentClassTest()
      : thread_system_(Platform::CreateThreadSystem()),
        stats_(thread_system_.get()) {
    RewriteStats::InitStats(&stats_);
    counters_ = std::make_unique<DaemonHtmlAgentClassCounters>(&stats_);
  }

  void SetUp() override {
    MockApache::Initialize();
    memset(&request_, 0, sizeof(request_));
    MockApache::PrepareRequest(&request_);
  }

  void TearDown() override {
    MockApache::CleanupRequest(&request_);
    MockApache::Terminate();
  }

  int64 Count(const char* name) { return stats_.GetVariable(name)->Get(); }

  int64 Classified() {
    return Count(kDaemonHtmlAgentClassC1) + Count(kDaemonHtmlAgentClassC3) +
           Count(kDaemonHtmlAgentClassC4);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  SimpleStats stats_;
  std::unique_ptr<DaemonHtmlAgentClassCounters> counters_;
  request_rec request_;
};

// Every shared vector, each as a request of its own.
TEST_F(ApacheDaemonHtmlAgentClassTest, EverySharedVector) {
  for (const AgentVector& v : LoadAgentVectors().vectors) {
    request_rec r;
    memset(&r, 0, sizeof(r));
    MockApache::PrepareRequest(&r);
    if (!v.user_agent.empty()) {
      apr_table_set(r.headers_in, HttpAttributes::kUserAgent,
                    v.user_agent.c_str());
    }
    EXPECT_EQ(v.expected_class, ApacheDaemonHtmlAgentClass(&r, true))
        << "agent_vectors.txt:" << v.line << ": " << v.user_agent;
    MockApache::CleanupRequest(&r);
  }
}

// The first User-Agent line is the one classified.
TEST_F(ApacheDaemonHtmlAgentClassTest, TheFirstUserAgentLine) {
  apr_table_add(request_.headers_in, "User-Agent", "Mozilla/5.0");
  apr_table_add(request_.headers_in, "user-agent", kGptBot);
  EXPECT_EQ(0, ApacheDaemonHtmlAgentClass(&request_, true));
}

TEST_F(ApacheDaemonHtmlAgentClassTest, NoUserAgentIsUnknown) {
  EXPECT_EQ(0, ApacheDaemonHtmlAgentClass(&request_, true));
  // Computing the class counts nothing; the page response does.
  EXPECT_EQ(0, Classified());
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC4));
}

// Without an HTML cache engine the request hook computes and keeps
// nothing; counting off (null counters) neither.
TEST_F(ApacheDaemonHtmlAgentClassTest, OffKeepsNothing) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  EXPECT_EQ(0, ApacheDaemonHtmlAgentClass(&request_, false));
  ApacheCountDaemonHtmlAgentPage(&request_, nullptr);
  EXPECT_EQ(0, Classified());
  void* data = nullptr;
  apr_pool_userdata_get(&data, "mod_pagespeed_daemon_html_agent_class",
                        request_.pool);
  EXPECT_EQ(nullptr, data);
  // A later pass with the engine on is the first computation.
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&request_, true));
  EXPECT_EQ(0, Classified());
}

// Counting needs no engine and no request-time pass: the HTML page response
// computes the class and counts it once.
TEST_F(ApacheDaemonHtmlAgentClassTest, ThePageCountsWithoutAnEngine) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC3));
  EXPECT_EQ(1, Classified());
  // The engine's reader, later, finds the same class.
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&request_, true));
}

// A Markdown answer from the HTML cache counts once, as a page response:
// a 200 kFinal to anything but a HEAD, with PageSpeed on; and never a
// second time for the same client request.
TEST_F(ApacheDaemonHtmlAgentClassTest, AMarkdownAnswerCountsOnce) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  facts.options_enabled_and_allowed = true;
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kFinal;
  result.status = 200;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC3));
  EXPECT_EQ(1, Classified());
}

TEST_F(ApacheDaemonHtmlAgentClassTest, AMarkdownAnswerOnlyUnderTheGates) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  facts.options_enabled_and_allowed = true;
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kFinal;
  result.status = 304;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  result.status = 200;
  result.kind = DaemonHtmlServeResult::kFallThrough;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  result.kind = DaemonHtmlServeResult::kFinal;
  facts.method = "HEAD";
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  facts.method = "GET";
  facts.options_enabled_and_allowed = false;  // PageSpeed off.
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  facts.options_enabled_and_allowed = true;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, nullptr);
  EXPECT_EQ(0, Classified());
}

// An internal redirect (ErrorDocument, a rewrite's internal redirect) is a
// new request on the same pool that runs post_read_request again: it reads
// the first pass's class, which is counted once, even when the redirect's
// own headers would say otherwise.
TEST_F(ApacheDaemonHtmlAgentClassTest, AnInternalRedirectClassifiesOnce) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&request_, true));

  request_rec redirected;
  memset(&redirected, 0, sizeof(redirected));
  redirected.pool = request_.pool;
  redirected.headers_in = apr_table_make(request_.pool, 4);
  apr_table_set(redirected.headers_in, "User-Agent", "Mozilla/5.0");
  redirected.prev = &request_;
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&redirected, true));
  ApacheCountDaemonHtmlAgentPage(&redirected, counters_.get());

  request_rec again;
  memset(&again, 0, sizeof(again));
  again.pool = request_.pool;
  again.headers_in = redirected.headers_in;
  again.prev = &redirected;
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&again, true));
  ApacheCountDaemonHtmlAgentPage(&again, counters_.get());

  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC3));
  EXPECT_EQ(1, Classified());
}

// A subrequest has a pool of its own; it reads the main request's class.
TEST_F(ApacheDaemonHtmlAgentClassTest, ASubrequestReadsTheMainRequests) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&request_, true));
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  apr_pool_t* sub_pool = nullptr;
  ASSERT_EQ(APR_SUCCESS, apr_pool_create(&sub_pool, request_.pool));
  request_rec sub;
  memset(&sub, 0, sizeof(sub));
  sub.pool = sub_pool;
  sub.headers_in = apr_table_make(sub_pool, 4);
  sub.main = &request_;
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&sub, true));
  ApacheCountDaemonHtmlAgentPage(&sub, counters_.get());
  EXPECT_EQ(1, Classified());
}

// A subrequest seen first computes for the client request, from its
// headers, in its pool.
TEST_F(ApacheDaemonHtmlAgentClassTest, ASubrequestFirstKeepsItForTheMain) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  apr_pool_t* sub_pool = nullptr;
  ASSERT_EQ(APR_SUCCESS, apr_pool_create(&sub_pool, request_.pool));
  request_rec sub;
  memset(&sub, 0, sizeof(sub));
  sub.pool = sub_pool;
  sub.headers_in = apr_table_make(sub_pool, 4);
  sub.main = &request_;
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&sub, true));
  EXPECT_EQ(3, ApacheDaemonHtmlAgentClass(&request_, true));
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  EXPECT_EQ(1, Classified());
}

// The HTML cache latency histograms: the request hook's start, what the
// cache did, and one sample at the page's end of stream, only for a page the
// counters counted.
class ApacheDaemonHtmlLatencyTest : public ApacheDaemonHtmlAgentClassTest {
 protected:
  ApacheDaemonHtmlLatencyTest() {
    histograms_ = std::make_unique<DaemonHtmlLatencyHistograms>(&stats_);
  }

  double Samples(const char* name) {
    return stats_.GetHistogram(name)->Count();
  }

  double AllSamples() {
    double total = 0;
    for (const char* const* name = kDaemonHtmlLatencyHistogramNames;
         *name != nullptr; ++name) {
      total += Samples(*name);
    }
    return total;
  }

  // The request hook, as pagespeed_modify_request runs it.
  void RequestHook(request_rec* r) {
    const int64 start_us = DaemonHtmlLatencyNowUs() - 100;
    ApacheDaemonHtmlAgentClass(r, true);
    ApacheDaemonHtmlStampLatencyStart(r, start_us);
  }

  std::unique_ptr<DaemonHtmlLatencyHistograms> histograms_;
};

TEST_F(ApacheDaemonHtmlLatencyTest, AMissIsSampledOnceAtTheEndOfStream) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  RequestHook(&request_);
  DaemonHtmlServeResult result;
  result.reason = "absent";
  ApacheDaemonHtmlLatencyAfterServe(&request_, result, 0, histograms_.get());
  EXPECT_EQ(0, AllSamples());
  // The output filter counts the page, then its end of stream samples it.
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyMissAgentUs));
  EXPECT_EQ(1, AllSamples());
  EXPECT_EQ(Classified(), AllSamples());
}

TEST_F(ApacheDaemonHtmlLatencyTest, ABrowserNeverLookedUpIsTheBaseline) {
  apr_table_set(request_.headers_in, "User-Agent", "Mozilla/5.0");
  RequestHook(&request_);
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyUncachedUs));
  EXPECT_EQ(Classified(), AllSamples());
}

TEST_F(ApacheDaemonHtmlLatencyTest, AMarkdownAnswerIsSampledWhenItCounts) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  RequestHook(&request_);
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  facts.options_enabled_and_allowed = true;
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kFinal;
  result.status = 200;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  ApacheDaemonHtmlLatencyAfterServe(&request_, result,
                                    DaemonHtmlLatencyNowUs(),
                                    histograms_.get());
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyMarkdownServedUs));
  EXPECT_EQ(Classified(), AllSamples());
}

TEST_F(ApacheDaemonHtmlLatencyTest, A304AnswerIsNeitherCountedNorSampled) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  RequestHook(&request_);
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  facts.options_enabled_and_allowed = true;
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kFinal;
  result.status = 304;
  ApacheCountDaemonHtmlAgentAnswer(&request_, facts, result, counters_.get());
  ApacheDaemonHtmlLatencyAfterServe(&request_, result,
                                    DaemonHtmlLatencyNowUs(),
                                    histograms_.get());
  EXPECT_EQ(0, Classified());
  EXPECT_EQ(0, AllSamples());
}

// Without a start (the hook did not stamp: no engine reads the class), or
// for a page the counters did not count, nothing is sampled.
TEST_F(ApacheDaemonHtmlLatencyTest, NoStartOrNoCountSamplesNothing) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  EXPECT_EQ(1, Classified());
  EXPECT_EQ(0, AllSamples());
}

// An internal redirect runs the hook again: the client request's start is
// kept, and the redirect's end of stream samples the page once.
TEST_F(ApacheDaemonHtmlLatencyTest, AnInternalRedirectKeepsTheFirstStart) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  ApacheDaemonHtmlAgentClass(&request_, true);
  ApacheDaemonHtmlStampLatencyStart(&request_, 1);
  request_rec redirected;
  memset(&redirected, 0, sizeof(redirected));
  redirected.pool = request_.pool;
  redirected.headers_in = request_.headers_in;
  redirected.prev = &request_;
  ApacheDaemonHtmlStampLatencyStart(&redirected, DaemonHtmlLatencyNowUs());
  ApacheCountDaemonHtmlAgentPage(&redirected, counters_.get());
  ApacheRecordDaemonHtmlLatencyPage(&redirected, histograms_.get());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyUncachedUs));
  EXPECT_EQ(1, AllSamples());
}

// A subrequest's end of stream samples nothing.
TEST_F(ApacheDaemonHtmlLatencyTest, ASubrequestSamplesNothing) {
  apr_table_set(request_.headers_in, "User-Agent", kGptBot);
  RequestHook(&request_);
  ApacheCountDaemonHtmlAgentPage(&request_, counters_.get());
  apr_pool_t* sub_pool = nullptr;
  ASSERT_EQ(APR_SUCCESS, apr_pool_create(&sub_pool, request_.pool));
  request_rec sub;
  memset(&sub, 0, sizeof(sub));
  sub.pool = sub_pool;
  sub.headers_in = apr_table_make(sub_pool, 4);
  sub.main = &request_;
  ApacheRecordDaemonHtmlLatencyPage(&sub, histograms_.get());
  EXPECT_EQ(0, AllSamples());
  ApacheRecordDaemonHtmlLatencyPage(&request_, histograms_.get());
  EXPECT_EQ(1, AllSamples());
}

GoogleString StrippedSource(const char* file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/", file_name);
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString src;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) src.push_back(c);
  }
  return src;
}

GoogleString StrippedModInstaweb() { return StrippedSource("mod_instaweb.cc"); }

// The post_read_request hook (it runs for the client request and again
// for each internal redirect) computes the class first, for a server whose
// HTML cache engine reads it, and counts nothing.  The hook needs a live
// httpd, so the call is pinned by reading mod_instaweb.cc.
TEST(ApacheDaemonHtmlAgentClassPinTest, ThePostReadRequestHookComputesIt) {
  const GoogleString src = StrippedModInstaweb();
  const size_t hook = src.find("intpagespeed_modify_request(request_rec*r){");
  ASSERT_NE(GoogleString::npos, hook);
  const size_t end = src.find("voidmod_pagespeed_register_hooks(", hook);
  const size_t unplugged = src.find("unplugged()", hook);
  const size_t call = src.find(
      "ApacheDaemonHtmlAgentClass(r,ApacheDaemonHtmlAgentClassAtRequest("
      "server_context));",
      hook);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_LT(unplugged, call);
  EXPECT_LT(call, end);
  EXPECT_EQ(
      GoogleString::npos,
      src.substr(hook, end - hook).find("ApacheCountDaemonHtmlAgentPage"));
  EXPECT_NE(GoogleString::npos,
            src.find("ap_hook_post_read_request(pagespeed_modify_request,"));
}

// The output filter counts once per filter (not per brigade), only after
// build_context_for_request gave a context (PageSpeed on: `ModPagespeed off`,
// unplugged and disallowed URLs count nothing), through the one helper, which
// takes only a main request's 200 of an HTML type that is not a HEAD, with
// the server context's counters.
TEST(ApacheDaemonHtmlAgentClassPinTest, TheOutputFilterCountsThePage) {
  const GoogleString src = StrippedModInstaweb();
  const size_t helper = src.find(
      "voidcount_agent_class_page(request_rec*request,"
      "ApacheServerContext*server_context){");
  ASSERT_NE(GoogleString::npos, helper);
  const size_t helper_end = src.find(
      "ApacheCountDaemonHtmlAgentPage(request,"
      "server_context->agent_class_counters());",
      helper);
  ASSERT_NE(GoogleString::npos, helper_end);
  const GoogleString body = src.substr(helper, helper_end - helper);
  for (const char* gate :
       {"request->main!=nullptr", "request->header_only",
        "request->status!=HTTP_OK", "unplugged()", "!is_html_like(request)"}) {
    EXPECT_NE(GoogleString::npos, body.find(gate)) << gate;
  }
  const size_t filter = src.find(
      "apr_status_tinstaweb_out_filter(ap_filter_t*filter,"
      "apr_bucket_brigade*bb){");
  ASSERT_NE(GoogleString::npos, filter);
  const size_t first = src.find("if(context==nullptr){", filter);
  const size_t built = src.find(
      "context=build_context_for_request(request,report?&facts:nullptr);"
      "if(context==nullptr){",
      filter);
  const size_t kept = src.find("filter->ctx=context;", built);
  const size_t call =
      src.find("count_agent_class_page(request,report_context);", filter);
  ASSERT_NE(GoogleString::npos, first);
  ASSERT_NE(GoogleString::npos, built);
  ASSERT_NE(GoogleString::npos, kept);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_LT(first, built);
  EXPECT_LT(kept, call);
  EXPECT_LT(call - kept, 300u);
  // The only counting calls in the module: the output filter's and, for a
  // Markdown answer, the handler's (instaweb_handler.cc).
  size_t n = 0;
  for (size_t at = src.find("ApacheCountDaemonHtmlAgentPage(");
       at != GoogleString::npos;
       at = src.find("ApacheCountDaemonHtmlAgentPage(", at + 1)) {
    ++n;
  }
  EXPECT_EQ(1u, n);
}

// The HTML cache's serve point counts a Markdown answer through the one
// helper, with the server context's counters, right after the engine
// answered.
// The latency sample's three touch points, which need a live httpd: the
// request hook stamps the start before anything else it does, after the
// unplugged check; the output filter samples the page at its end of stream,
// before passing it on; and the serve point keeps what the cache did right
// after counting a Markdown answer.
TEST(ApacheDaemonHtmlAgentClassPinTest, TheLatencyTouchPoints) {
  const GoogleString src = StrippedModInstaweb();
  const size_t hook = src.find("intpagespeed_modify_request(request_rec*r){");
  ASSERT_NE(GoogleString::npos, hook);
  const size_t unplugged = src.find("unplugged()", hook);
  const size_t stamp = src.find("DaemonHtmlLatencyNowUs()", hook);
  const size_t self_fetch = src.find("ApacheTreatSelfFetchAsRemote(r);", hook);
  const size_t keep = src.find(
      "if(start_us!=0)ApacheDaemonHtmlStampLatencyStart(r,start_us);", hook);
  ASSERT_NE(GoogleString::npos, stamp);
  ASSERT_NE(GoogleString::npos, keep);
  EXPECT_LT(unplugged, stamp);
  EXPECT_LT(stamp, self_fetch);
  EXPECT_LT(self_fetch, keep);

  const size_t eos = src.find("}elseif(APR_BUCKET_IS_EOS(bucket)){");
  ASSERT_NE(GoogleString::npos, eos);
  const size_t record = src.find(
      "ApacheRecordDaemonHtmlLatencyPage(request,context->apache_server_"
      "context()->daemon_html_latency_histograms());",
      eos);
  const size_t pass = src.find(
      "*return_code=ap_pass_brigade(filter->next,context_bucket_brigade);",
      eos);
  ASSERT_NE(GoogleString::npos, record);
  ASSERT_NE(GoogleString::npos, pass);
  EXPECT_LT(record, pass);

  const GoogleString handler = StrippedSource("instaweb_handler.cc");
  const size_t count = handler.find(
      "ApacheCountDaemonHtmlAgentAnswer(request_,facts,result,"
      "server_context_->agent_class_counters());");
  const size_t after = handler.find(
      "ApacheDaemonHtmlLatencyAfterServe(request_,result,port.answer_end_us(),"
      "server_context_->daemon_html_latency_histograms());");
  ASSERT_NE(GoogleString::npos, count);
  ASSERT_NE(GoogleString::npos, after);
  EXPECT_LT(count, after);
}

TEST(ApacheDaemonHtmlAgentClassPinTest, TheServePointCountsAMarkdownAnswer) {
  const GoogleString src = StrippedSource("instaweb_handler.cc");
  const size_t serve = src.find(
      "constDaemonHtmlServeResultresult=engine->Serve(facts,&port);"
      "in_flight->Leave();");
  const size_t call = src.find(
      "ApacheCountDaemonHtmlAgentAnswer(request_,facts,result,"
      "server_context_->agent_class_counters());");
  ASSERT_NE(GoogleString::npos, serve);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_LT(serve, call);
  EXPECT_LT(call - serve, 300u);
}

// Apache does not verify Web Bot Auth signatures yet: the WebBotAuth*
// options parse on Apache (apache_config_test.cc), but nothing on the
// request path reads them, and the class takes no option. A request that
// carries a web-bot-auth signature is classed and counted exactly as the
// same request without one, never as a signed agent, and no signature
// counter moves.
TEST_F(ApacheDaemonHtmlAgentClassTest, ASignedRequestIsClassedAsUnsigned) {
  const char* const kAgents[] = {
      kGptBot, "Mozilla/5.0 (X11; Linux x86_64) Firefox/133.0"};
  for (const char* user_agent : kAgents) {
    request_rec plain;
    memset(&plain, 0, sizeof(plain));
    MockApache::PrepareRequest(&plain);
    apr_table_set(plain.headers_in, HttpAttributes::kUserAgent, user_agent);
    request_rec signed_request;
    memset(&signed_request, 0, sizeof(signed_request));
    MockApache::PrepareRequest(&signed_request);
    apr_table_set(signed_request.headers_in, HttpAttributes::kUserAgent,
                  user_agent);
    apr_table_set(signed_request.headers_in, "Signature-Agent",
                  "\"https://agent.example.com\"");
    apr_table_set(signed_request.headers_in, "Signature-Input",
                  "sig1=(\"@authority\" \"signature-agent\");"
                  "created=1700000000;expires=4102444800;keyid=\"k1\";"
                  "tag=\"web-bot-auth\"");
    apr_table_set(signed_request.headers_in, "Signature",
                  "sig1=:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=:");

    EXPECT_EQ(ApacheDaemonHtmlAgentClass(&plain, true),
              ApacheDaemonHtmlAgentClass(&signed_request, true))
        << user_agent;
    EXPECT_NE(1, ApacheDaemonHtmlAgentClass(&signed_request, true))
        << user_agent;
    ApacheCountDaemonHtmlAgentPage(&signed_request, counters_.get());
    MockApache::CleanupRequest(&signed_request);
    MockApache::CleanupRequest(&plain);
  }
  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC3));
  EXPECT_EQ(1, Count(kDaemonHtmlAgentClassC4));
  EXPECT_EQ(0, Count(kDaemonHtmlAgentClassC1));
  EXPECT_EQ(0, Count(kDaemonHtmlAgentClassC1NotReady));
  EXPECT_EQ(0, Count(kDaemonHtmlAgentClassSignatureFailed));
}

}  // namespace
}  // namespace net_instaweb

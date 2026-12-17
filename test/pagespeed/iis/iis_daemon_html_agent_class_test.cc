// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The agent class on IIS: classified from the User-Agent (IIS has no
// signature verifier here) once per request and kept on the request context
// (a child request finds it): where that one context is created for a site
// whose HTML cache engine reads it, otherwise when the response is an HTML
// page.  Counted once, for the HTML page response, on every site where
// AgentClassCounters is on.  The notifications sit behind the IIS runtime
// headers, so where it happens is pinned by reading the port source as data;
// the classes come from the shared vectors.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/agent_vectors.h"

namespace net_instaweb {
namespace {

GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) out.push_back(c);
  }
  return out;
}

size_t Occurrences(const GoogleString& src, const char* what) {
  size_t n = 0;
  for (size_t at = src.find(what); at != GoogleString::npos;
       at = src.find(what, at + 1)) {
    ++n;
  }
  return n;
}

GoogleString Body(const GoogleString& src, const char* signature) {
  const size_t at = src.find(signature);
  if (at == GoogleString::npos) return "";
  const size_t open = src.find('{', at);
  int depth = 0;
  for (size_t i = open; i < src.size(); ++i) {
    if (src[i] == '{') {
      ++depth;
    } else if (src[i] == '}' && --depth == 0) {
      return src.substr(open, i + 1 - open);
    }
  }
  return "";
}

// Every shared vector, classified as the port does.
TEST(IisDaemonHtmlAgentClassTest, EverySharedVector) {
  for (const AgentVector& v : LoadAgentVectors().vectors) {
    EXPECT_EQ(v.expected_class,
              ClassifyDaemonHtmlAgent(v.user_agent,
                                      DaemonHtmlAgentSignature::kNone)
                  .agent_class)
        << "agent_vectors.txt:" << v.line << ": " << v.user_agent;
  }
}

// Classified (a token scan) where the request's one context is created only
// for a site whose HTML cache engine reads it, and counted nowhere there.  A
// child request finds its parent's context and creates none.
TEST(IisDaemonHtmlAgentClassTest, ClassifiedAtTheContextOnlyWithAnEngine) {
  const GoogleString src = ReadStrippedSource("iis_http_module.cpp");
  const size_t keep =
      src.find("ctx->GetInnerContext()->set_client_conditionals("
               "client_conditionals_);");
  ASSERT_NE(GoogleString::npos, keep);
  const size_t gate = src.find(
      "DaemonHtmlEngine*engine=sc==nullptr?nullptr:"
      "sc->daemon_html_engine(inner->process_context()->site_id());"
      "if(engine!=nullptr){inner->agent_class_slot()->StampLatencyStart("
      "DaemonHtmlLatencyNowUs());ResolveIisAgentClass(pHttpContext,inner);",
      keep);
  ASSERT_NE(GoogleString::npos, gate);
  EXPECT_LT(gate - keep, 800u);
  // One User-Agent read and one scan in the module, in the one resolver.
  const GoogleString resolver =
      Body(src, "staticvoidResolveIisAgentClass(IHttpContext*http_context,");
  ASSERT_FALSE(resolver.empty());
  EXPECT_NE(GoogleString::npos, resolver.find("if(slot->resolved())return;"));
  EXPECT_NE(GoogleString::npos,
            resolver.find("GetHeader(HttpHeaderUserAgent,&ua_length);"));
  EXPECT_NE(GoogleString::npos,
            resolver.find("DaemonHtmlAgentSignature::kNone"));
  for (const char* once : {"HttpHeaderUserAgent", "->Resolve("}) {
    EXPECT_EQ(1u, Occurrences(src, once)) << once;
  }
  // Two counting calls: the HTML page response's and the Markdown answer's,
  // on the one slot, so a request counts once.
  EXPECT_EQ(2u, Occurrences(src, "CountOnce("));
  EXPECT_EQ(GoogleString::npos, src.find("CountDaemonHtmlAgentClass("));
}

// Counted in one helper, for a 200 of an HTML type to anything but a HEAD,
// with the server context's counters (null when AgentClassCounters is off),
// whatever DaemonHtmlCache says; OnSendResponse calls it only once the
// request's options say PageSpeed is on, so `pagespeed off` counts nothing.
TEST(IisDaemonHtmlAgentClassTest, CountedForTheHtmlPageResponse) {
  const GoogleString src = ReadStrippedSource("iis_http_module.cpp");
  const GoogleString helper =
      Body(src, "staticvoidCountIisAgentClassPage(IHttpContext*http_context,");
  ASSERT_FALSE(helper.empty());
  for (const char* part :
       {"sc->agent_class_counters()",
        "if(counters==nullptr||inner->agent_class_slot()->counted())return;",
        "StringCaseEqual(method,\"HEAD\")", "if(status!=200)return;",
        "!type->IsHtmlLike()", "ResolveIisAgentClass(http_context,inner);",
        "inner->agent_class_slot()->CountOnce(counters);"}) {
    EXPECT_NE(GoogleString::npos, helper.find(part)) << part;
  }
  EXPECT_EQ(GoogleString::npos, helper.find("daemon_html_engine"));
  const size_t send_at =
      src.find("IisHttpModule::OnSendResponse(INIHttpContext*pHttpContext,");
  ASSERT_NE(GoogleString::npos, send_at);
  const GoogleString send = src.substr(send_at);
  const size_t gate = send.find(
      "if(!options->enabled()||!options->IsAllowed(innerContext->gurl()->"
      "spec_c_str())){");
  const size_t call =
      send.find("CountIisAgentClassPage(pHttpContext,innerContext);");
  ASSERT_NE(GoogleString::npos, gate);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_LT(gate, call);
  EXPECT_NE(
      GoogleString::npos,
      send.find("else{CountIisAgentClassPage(pHttpContext,innerContext);"));
  // The one call.
  EXPECT_EQ(
      GoogleString::npos,
      src.find(
          "CountIisAgentClassPage(pHttpContext,innerContext);",
          src.find("CountIisAgentClassPage(pHttpContext,innerContext);") + 1));
}

// A Markdown answer counts as the page response does: right after the
// engine answered, through the one helper, under the shared gates.
TEST(IisDaemonHtmlAgentClassTest, AMarkdownAnswerCounts) {
  const GoogleString src = ReadStrippedSource("iis_http_module.cpp");
  const GoogleString helper = Body(
      src, "staticvoidCountIisAgentClassAnswer(IHttpContext*http_context,");
  ASSERT_FALSE(helper.empty());
  for (const char* part :
       {"sc->agent_class_counters()", "!DaemonHtmlAgentAnswerMayCount(facts)",
        "!DaemonHtmlAgentAnswerCounts(result)",
        "ResolveIisAgentClass(http_context,inner);",
        "inner->agent_class_slot()->CountOnce(counters);"}) {
    EXPECT_NE(GoogleString::npos, helper.find(part)) << part;
  }
  const GoogleString serve =
      Body(src, "staticboolServeIisMarkdownAnswer(IHttpContext*http_context,");
  ASSERT_FALSE(serve.empty());
  const size_t answered = serve.find(
      "constDaemonHtmlServeResultresult=engine->Serve(facts,&port);");
  const size_t call =
      serve.find("CountIisAgentClassAnswer(http_context,inner,facts,result);");
  ASSERT_NE(GoogleString::npos, answered);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_LT(answered, call);
}

TEST(IisDaemonHtmlAgentClassTest, TheFactsReadTheKeptClass) {
  const GoogleString body =
      Body(ReadStrippedSource("iis_http_module.cpp"),
           "staticvoidBuildIisDaemonHtmlFacts(IHttpContext*http_context,");
  ASSERT_FALSE(body.empty());
  EXPECT_NE(GoogleString::npos,
            body.find("facts->agent_class=inner->agent_class();"));
}

// The HTML cache latency histograms' three touch points: the start is
// stamped where the context is created for a site with an engine (pinned
// above, before the class is resolved); what the cache did is kept right
// after the Markdown answer is counted, a request that asks for no Markdown
// keeping kUncached; and the sample is taken at the final-view
// registration's send, after a pending answer is finalised and before the
// capture reads the response, through the one helper.
TEST(IisDaemonHtmlAgentClassTest, TheLatencyTouchPoints) {
  const GoogleString src = ReadStrippedSource("iis_http_module.cpp");
  EXPECT_EQ(1u, Occurrences(src, "StampLatencyStart("));
  const GoogleString serve =
      Body(src, "staticboolServeIisMarkdownAnswer(IHttpContext*http_context,");
  ASSERT_FALSE(serve.empty());
  const size_t count =
      serve.find("CountIisAgentClassAnswer(http_context,inner,facts,result);");
  const size_t outcome = serve.find(
      "inner->agent_class_slot()->set_latency_outcome("
      "DaemonHtmlLatencyLookedUp(facts,/*serves_page=*/false)?"
      "DaemonHtmlLatencyOutcomeOf(result):"
      "DaemonHtmlLatencyOutcome::kUncached);");
  const size_t kept = serve.find(
      "if(result.kind!=DaemonHtmlServeResult::kFinal){returnfalse;}");
  ASSERT_NE(GoogleString::npos, count);
  ASSERT_NE(GoogleString::npos, outcome);
  ASSERT_NE(GoogleString::npos, kept);
  EXPECT_LT(count, outcome);
  EXPECT_LT(outcome, kept);
  // Nothing in the main registration samples.
  EXPECT_EQ(0u, Occurrences(src, "RecordLatencyOnce("));
  EXPECT_EQ(0u, Occurrences(src, "IisRecordDaemonHtmlLatencyAtSend("));

  const GoogleString view = ReadStrippedSource("iis_final_view_module.cpp");
  const GoogleString helper =
      Body(view, "voidRecordIisDaemonHtmlLatency(IHttpContext*http_context,");
  ASSERT_FALSE(helper.empty());
  for (const char* part :
       {"inner->agent_class_slot()",
        "server_context->daemon_html_latency_histograms()",
        "http_context->GetParentContext()==nullptr",
        "(provider->GetFlags()&HTTP_SEND_RESPONSE_FLAG_MORE_DATA)!=0",
        "connection!=nullptr&&connection->IsConnected()"}) {
    EXPECT_NE(GoogleString::npos, helper.find(part)) << part;
  }
  const GoogleString send = Body(view, "IisFinalViewModule::OnSendResponse(");
  ASSERT_FALSE(send.empty());
  const char kRecord[] =
      "RecordIisDaemonHtmlLatency(pHttpContext,pProvider,inner);";
  EXPECT_EQ(2u, Occurrences(send, kRecord));
  const size_t finalize = send.find("FinalizeIisMarkdownAnswer(");
  const size_t first = send.find(kRecord);
  const size_t second = send.find(kRecord, first + 1);
  const size_t capture = send.find("inner->daemon_html_capture();");
  ASSERT_NE(GoogleString::npos, finalize);
  ASSERT_NE(GoogleString::npos, capture);
  EXPECT_LT(finalize, first);
  EXPECT_LT(second, capture);
}

}  // namespace
}  // namespace net_instaweb

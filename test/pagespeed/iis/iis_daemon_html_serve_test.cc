// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/iis/iis_daemon_html_serve.h"

#include <algorithm>
#include <map>
#include <memory>

#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// ---- the one spelling of a path the HTML cache keeps on IIS

// IIS holds one value per request header name, repeated lines joined with
// commas.
TEST(IisDaemonHtmlAjaxMarkerTest, TheThreeHeadersAreRead) {
  std::map<GoogleString, GoogleString> headers;
  auto lookup = [&headers](const char* name, StringPiece* value) {
    auto it = headers.find(name);
    if (it == headers.end()) return false;
    *value = it->second;
    return true;
  };
  EXPECT_EQ("", IisDaemonHtmlAjaxMarker(lookup));
  headers["X-Requested-With"] = "com.example.app";
  headers["X-MicrosoftAjax"] = "";
  EXPECT_EQ("", IisDaemonHtmlAjaxMarker(lookup));
  headers["X-Requested-With"] = "com.example.app,XMLHttpRequest";
  EXPECT_EQ("X-Requested-With", IisDaemonHtmlAjaxMarker(lookup));
  headers.erase("X-Requested-With");
  headers["X-MicrosoftAjax"] = "Delta=true";
  EXPECT_EQ("X-MicrosoftAjax", IisDaemonHtmlAjaxMarker(lookup));
  headers.erase("X-MicrosoftAjax");
  headers["X-Prototype-Version"] = "1.7.3";
  EXPECT_EQ("X-Prototype-Version", IisDaemonHtmlAjaxMarker(lookup));
}

TEST(IisHtmlCachePathTest, PlainLowercasePathsAreCanonical) {
  for (const char* path :
       {"/", "/page.html", "/sub/page.html", "/sub/", "/a-b_c.d/e.aspx",
        "/page.html?x=1", "/page.html?Q=%2F..//", "/.well-known/x",
        "/a+b.html"}) {
    EXPECT_TRUE(IisHtmlCachePathIsCanonical(path)) << path;
  }
}

TEST(IisHtmlCachePathTest, SpellingsIisReadsAsAnotherPathAreNot) {
  // Each names a file IIS also reaches under another spelling, or a form
  // IIS reads differently from this module: never the cache's key.
  for (const char* path : {
           "",                   // no path
           "page.html",          // not absolute
           "/PAGE.HTML",         // IIS matches files without regard to case
           "/Page.html",         //
           "/sub%2Fpage.html",   // an encoded slash IIS decodes
           "/sub%5Cpage.html",   // an encoded backslash
           "/sub\\page.html",    // a backslash
           "/page%2Ehtml",       // an encoded unreserved byte
           "/%70age.html",       //
           "/caf%c3%a9.html",    // lowercase hex: not the one spelling
           "/%u0070age.html",    // IIS's %u form
           "/page%252Ehtml",     // double escaping
           "/page%",             // a cut escape
           "/page%2",            //
           "//page.html",        // IIS merges slashes
           "/sub//page.html",    //
           "/sub/./page.html",   // dot segments
           "/sub/../page.html",  //
           "/.",                 //
           "/page.html.",        // a trailing dot
           "/sub./page.html",    //
           "/page.html ",        // a space
           "/page.html;x=1",     // a path parameter
           "/page.html::$DATA",  // an NTFS stream
           "/PAGE~1.HTM",        // an 8.3 short name
           "/page~1.htm",        //
           "/page*.html",        // characters IIS refuses in a path
           "/page<.html",        //
           "/page\".html",       //
       }) {
    EXPECT_FALSE(IisHtmlCachePathIsCanonical(path)) << path;
  }
  EXPECT_FALSE(IisHtmlCachePathIsCanonical(StringPiece("/a\0b", 4)));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/caf\xc3\xa9.html"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/a\x7f"));
}

TEST(IisHtmlCachePathTest, ARawByteOutsidePrintableAsciiIsRefusedAnywhere) {
  // Not a valid request target in the query either.
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/page?x=\xe9"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/page?x=\x7f"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/page?x=a b"));
  EXPECT_TRUE(IisHtmlCachePathIsCanonical("/page?x=%E9"));
}

TEST(IisHtmlCachePathTest, NoPercentEscapeIsAllowed) {
  // A non-ASCII path has more than one spelling IIS reads as the same
  // file: its letters fold case (%C3%A9 and %C3%89), and a byte that is not
  // UTF-8 is read in the system code page (%E9).
  for (const char* path : {"/caf%C3%A9.html", "/caf%C3%89.html",
                           "/caf%E9.html", "/%80", "/%FF"}) {
    EXPECT_FALSE(IisHtmlCachePathIsCanonical(path)) << path;
  }
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/%7F"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/%20"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/%2F"));
  EXPECT_FALSE(IisHtmlCachePathIsCanonical("/%G0"));
}

// ---- the request target before any rewrite

TEST(IisPristineTargetTest, TheTargetIsReadBackByteForByte) {
  GoogleString out;
  const std::wstring plain = L"/blog/post-1?x=%2F";
  ASSERT_TRUE(IisPristineTarget(plain.data(), plain.size(), &out));
  EXPECT_EQ("/blog/post-1?x=%2F", out);
  const std::wstring absolute = L"http://www.example.test/a/b";
  ASSERT_TRUE(IisPristineTarget(absolute.data(), absolute.size(), &out));
  EXPECT_EQ("/a/b", out);
  const std::wstring high = L"/caf\x00e9";
  ASSERT_TRUE(IisPristineTarget(high.data(), high.size(), &out));
  EXPECT_EQ("/caf\xe9", out);
}

TEST(IisPristineTargetTest, TheHookKeepsEveryByteAsItsOwnCharacter) {
  // A byte at or above 0x80 is one character of the same value, never a
  // sign-extended one, so the target reads back whole.
  const char raw[] = "/blog-a?x=\xe9\xff\x80";
  const std::wstring wide = IisWidenRawTarget(raw, sizeof(raw) - 1);
  ASSERT_EQ(sizeof(raw) - 1, wide.size());
  EXPECT_EQ(static_cast<wchar_t>(0xE9), wide[10]);
  EXPECT_EQ(static_cast<wchar_t>(0xFF), wide[11]);
  EXPECT_EQ(static_cast<wchar_t>(0x80), wide[12]);
  GoogleString out;
  ASSERT_TRUE(IisPristineTarget(wide.data(), wide.size(), &out));
  EXPECT_EQ(GoogleString(raw, sizeof(raw) - 1), out);
  EXPECT_TRUE(IisWidenRawTarget(nullptr, 0).empty());
}

TEST(IisPristineTargetTest, AnythingButBytesIsRefused) {
  GoogleString out = "x";
  EXPECT_FALSE(IisPristineTarget(nullptr, 0, &out));
  EXPECT_TRUE(out.empty());
  const std::wstring wide = L"/\x0100";
  EXPECT_FALSE(IisPristineTarget(wide.data(), wide.size(), &out));
  const std::wstring nul(L"/a\0b", 4);
  EXPECT_FALSE(IisPristineTarget(nul.data(), nul.size(), &out));
  // An absolute-form target with no path after its authority.
  const std::wstring bare = L"http://www.example.test";
  EXPECT_FALSE(IisPristineTarget(bare.data(), bare.size(), &out));
  const std::wstring query = L"http://www.example.test?x=/a";
  EXPECT_FALSE(IisPristineTarget(query.data(), query.size(), &out));
}

// ---- finalising the Markdown answer at the final-view send

IisMarkdownAnswer Answer200() {
  IisMarkdownAnswer answer;
  answer.status = 200;
  answer.headers = {
      {"Content-Type", "text/markdown; charset=utf-8"},
      {"Content-Length", "5"},
      {"Cache-Control", "private"},
      {"Vary", "Accept"},
      {"X-Robots-Tag", "noindex"},
      {"Age", "0"},
      {"ETag", "W/\"psm-x\""},
  };
  answer.body = "# x\n\n";
  return answer;
}

bool Removes(const IisMarkdownFinalPlan& plan, const char* name) {
  return std::find(plan.remove.begin(), plan.remove.end(), name) !=
         plan.remove.end();
}

TEST(IisMarkdownFinalTest, ThePendingAnswerIsFinalisedWithEverythingElseRemoved) {
  const DaemonHtmlHeaderLines current = {
      {"Server", "Microsoft-IIS/10.0"},
      {"Date", "x"},
      {"X-Powered-By", "ASP.NET"},
      {"Strict-Transport-Security", "max-age=60"},
      {"X-Content-Type-Options", "nosniff"},
      {"Cache-Control", "no-store"},
      {"Set-Cookie", "a=1"},
      {"Set-Cookie", "b=2"},
      {"Vary", "Accept-Encoding"},
      {"Connection", "keep-alive"},
  };
  const IisMarkdownFinalPlan plan = PlanIisMarkdownFinal(
      kIisMarkdownPendingStatus, kIisMarkdownPendingSubStatus, 0, current,
      Answer200());
  ASSERT_TRUE(plan.finalize);
  EXPECT_FALSE(plan.transport_conflict);
  for (const char* name :
       {"X-Powered-By", "Strict-Transport-Security", "X-Content-Type-Options",
        "Cache-Control", "Set-Cookie", "Vary"}) {
    EXPECT_TRUE(Removes(plan, name)) << name;
  }
  // Each name once, however many lines it has.
  EXPECT_EQ(1, std::count(plan.remove.begin(), plan.remove.end(),
                          GoogleString("Set-Cookie")));
  // The server core's transport lines stay.
  for (const char* name : {"Server", "Date", "Connection"}) {
    EXPECT_FALSE(Removes(plan, name)) << name;
  }
}

TEST(IisMarkdownFinalTest, AnEncodingOrRangeLineMeansNoAnswer) {
  // The answer's body is written after every stage that could encode it,
  // so a line that describes an encoding or a range would not describe it:
  // the answer is not sent, and the conflict is counted.
  for (const char* name : {"Content-Encoding", "Content-Range"}) {
    const IisMarkdownFinalPlan plan = PlanIisMarkdownFinal(
        kIisMarkdownPendingStatus, kIisMarkdownPendingSubStatus, 0,
        {{name, "gzip"}, {"X-Custom", "v"}}, Answer200());
    EXPECT_FALSE(plan.finalize) << name;
    EXPECT_TRUE(plan.transport_conflict) << name;
  }
}

TEST(IisMarkdownFinalTest, ChunkingNeverGoesOutBesideALength) {
  IisMarkdownFinalPlan plan = PlanIisMarkdownFinal(
      kIisMarkdownPendingStatus, kIisMarkdownPendingSubStatus, 0,
      {{"Transfer-Encoding", "chunked"}}, Answer200());
  ASSERT_TRUE(plan.finalize);
  EXPECT_TRUE(Removes(plan, "Transfer-Encoding"));

  IisMarkdownAnswer not_modified;
  not_modified.status = 304;
  not_modified.headers = {{"ETag", "W/\"psm-x\""},
                          {"Cache-Control", "private"},
                          {"Vary", "Accept"}};
  plan = PlanIisMarkdownFinal(kIisMarkdownPendingStatus,
                              kIisMarkdownPendingSubStatus, 0,
                              {{"Transfer-Encoding", "chunked"}}, not_modified);
  ASSERT_TRUE(plan.finalize);
  EXPECT_FALSE(Removes(plan, "Transfer-Encoding"));
}

TEST(IisMarkdownFinalTest, AResponseAnotherModuleReplacedIsNotFinalised) {
  // A custom error page, another module's own status, or a body: what goes
  // out is no longer the main registration's pending answer.
  const IisMarkdownAnswer answer = Answer200();
  EXPECT_FALSE(PlanIisMarkdownFinal(kIisMarkdownPendingStatus,
                                    kIisMarkdownPendingSubStatus, 0,
                                    {{"Content-Type", "text/html"}}, answer)
                   .finalize);
  EXPECT_FALSE(PlanIisMarkdownFinal(kIisMarkdownPendingStatus,
                                    kIisMarkdownPendingSubStatus, 1, {}, answer)
                   .finalize);
  EXPECT_FALSE(
      PlanIisMarkdownFinal(kIisMarkdownPendingStatus, 0, 0, {}, answer)
          .finalize);
  EXPECT_FALSE(PlanIisMarkdownFinal(404, kIisMarkdownPendingSubStatus, 0, {},
                                    answer)
                   .finalize);
  EXPECT_FALSE(PlanIisMarkdownFinal(200, kIisMarkdownPendingSubStatus, 0, {},
                                    answer)
                   .finalize);
  // Never anything but a 200 or a 304.
  IisMarkdownAnswer odd = answer;
  odd.status = 302;
  EXPECT_FALSE(PlanIisMarkdownFinal(kIisMarkdownPendingStatus,
                                    kIisMarkdownPendingSubStatus, 0, {}, odd)
                   .finalize);
}

TEST(IisMarkdownFinalTest, ThePendingStatusIsAnError) {
  // What goes out when nothing finalises the answer.
  EXPECT_EQ(500, kIisMarkdownPendingStatus);
}

// ---- the Vary: Accept line of an HTML response that has a Markdown copy

TEST(IisVaryWithAcceptTest, AcceptIsAddedOnceToTheExistingLine) {
  EXPECT_EQ("Accept", IisVaryWithAccept(""));
  EXPECT_EQ("Accept-Encoding, Accept", IisVaryWithAccept("Accept-Encoding"));
  EXPECT_EQ("Accept-Encoding,Cookie, Accept",
            IisVaryWithAccept("Accept-Encoding,Cookie"));
}

// ---- the repeated Accept-Encoding token dynamic compression leaves behind

TEST(IisVaryWithoutDuplicatesTest, ARepeatedTokenIsDropped) {
  EXPECT_EQ("Accept-Encoding",
            IisVaryWithoutDuplicates("Accept-Encoding,Accept-Encoding"));
  EXPECT_EQ("Accept-Encoding",
            IisVaryWithoutDuplicates("Accept-Encoding, Accept-Encoding"));
  EXPECT_EQ("Accept-Encoding",
            IisVaryWithoutDuplicates(" Accept-Encoding ,\tAccept-Encoding "));
  EXPECT_EQ("Accept-Encoding",
            IisVaryWithoutDuplicates("Accept-Encoding,accept-encoding"));
}

TEST(IisVaryWithoutDuplicatesTest, OrderAndOtherTokensAreKept) {
  EXPECT_EQ("Accept-Encoding, Accept, Cookie",
            IisVaryWithoutDuplicates(
                "Accept-Encoding, Accept, Cookie,ACCEPT-ENCODING, Accept"));
  EXPECT_EQ("Cookie, Accept-Encoding",
            IisVaryWithoutDuplicates("Cookie,Accept-Encoding,Cookie,"
                                     "Accept-Encoding"));
}

TEST(IisVaryWithoutDuplicatesTest, AValueWithoutARepeatIsUntouched) {
  EXPECT_EQ("", IisVaryWithoutDuplicates(""));
  EXPECT_EQ("Accept-Encoding", IisVaryWithoutDuplicates("Accept-Encoding"));
  EXPECT_EQ("Accept-Encoding,Cookie , Accept",
            IisVaryWithoutDuplicates("Accept-Encoding,Cookie , Accept"));
  EXPECT_EQ("*", IisVaryWithoutDuplicates("*"));
  // Accept-Encoding and Accept are different tokens.
  EXPECT_EQ("Accept, Accept-Encoding",
            IisVaryWithoutDuplicates("Accept, Accept-Encoding"));
}

TEST(IisVaryWithAcceptTest, AnExistingAcceptTokenIsKept) {
  EXPECT_EQ("Accept", IisVaryWithAccept("Accept"));
  EXPECT_EQ("accept, Cookie", IisVaryWithAccept("accept, Cookie"));
  EXPECT_EQ("Cookie , ACCEPT ", IisVaryWithAccept("Cookie , ACCEPT "));
  // Accept-Encoding is another token.
  EXPECT_EQ("Accept-Encoding, Accept", IisVaryWithAccept("Accept-Encoding"));
  // "*" already varies on everything.
  EXPECT_EQ("*", IisVaryWithAccept("*"));
}

// ---- the HTML cache latency sample at the final-view registration's send

class IisDaemonHtmlLatencyTest : public testing::Test {
 protected:
  IisDaemonHtmlLatencyTest()
      : threads_(Platform::CreateThreadSystem()), stats_(threads_.get()) {
    for (const char* name : {kDaemonHtmlAgentClassC1, kDaemonHtmlAgentClassC3,
                             kDaemonHtmlAgentClassC4}) {
      stats_.AddVariable(name);
    }
    for (const char* const* name = kDaemonHtmlLatencyHistogramNames;
         *name != nullptr; ++name) {
      stats_.AddHistogram(*name);
    }
    counters_ = std::make_unique<DaemonHtmlAgentClassCounters>(&stats_);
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

  // A request as the context's creation leaves it for a site whose HTML
  // cache engine reads the class: classified, its start stamped.
  void Created(const char* user_agent) {
    slot_.StampLatencyStart(DaemonHtmlLatencyNowUs() - 100);
    slot_.Resolve(user_agent, DaemonHtmlAgentSignature::kNone);
  }

  bool AtSend(bool main_request, bool more_data, bool connected) {
    return IisRecordDaemonHtmlLatencyAtSend(&slot_, histograms_.get(),
                                            main_request, more_data, connected);
  }

  std::unique_ptr<ThreadSystem> threads_;
  SimpleStats stats_;
  std::unique_ptr<DaemonHtmlAgentClassCounters> counters_;
  std::unique_ptr<DaemonHtmlLatencyHistograms> histograms_;
  DaemonHtmlAgentClassSlot slot_;
};

// An HTML page never looked up: sampled once, at the send that ends it,
// under the outcome kept (kUncached by default), as the counters counted it.
TEST_F(IisDaemonHtmlLatencyTest, ThePageIsSampledAtItsLastSend) {
  Created("Mozilla/5.0");
  slot_.CountOnce(counters_.get());
  EXPECT_FALSE(AtSend(true, /*more_data=*/true, true));
  EXPECT_EQ(0, AllSamples());
  EXPECT_TRUE(AtSend(true, false, true));
  EXPECT_FALSE(AtSend(true, false, true));
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyUncachedUs));
  EXPECT_EQ(1, AllSamples());
}

TEST_F(IisDaemonHtmlLatencyTest, AMarkdownAnswerIsSampledUnderItsOwnRow) {
  Created("Mozilla/5.0 (compatible; GPTBot/1.2)");
  slot_.CountOnce(counters_.get());
  slot_.set_latency_outcome(DaemonHtmlLatencyOutcome::kMarkdownServed);
  EXPECT_TRUE(AtSend(true, false, true));
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyMarkdownServedUs));
  EXPECT_EQ(1, AllSamples());
}

// A child request's send (it finds its parent's context), a client that went
// away, a response the counters did not count, or a request with no start
// (no engine reads the class) samples nothing.
TEST_F(IisDaemonHtmlLatencyTest, OnlyACountedMainRequestStillConnected) {
  Created("Mozilla/5.0 (compatible; GPTBot/1.2)");
  slot_.set_latency_outcome(DaemonHtmlLatencyOutcome::kMiss);
  EXPECT_FALSE(AtSend(true, false, true));
  slot_.CountOnce(counters_.get());
  EXPECT_FALSE(AtSend(/*main_request=*/false, false, true));
  EXPECT_FALSE(AtSend(true, false, /*connected=*/false));
  EXPECT_EQ(0, AllSamples());
  EXPECT_TRUE(AtSend(true, false, true));
  EXPECT_EQ(1, Samples(kDaemonHtmlLatencyMissAgentUs));

  DaemonHtmlAgentClassSlot unstamped;
  unstamped.Resolve("Mozilla/5.0", DaemonHtmlAgentSignature::kNone);
  unstamped.CountOnce(counters_.get());
  EXPECT_FALSE(IisRecordDaemonHtmlLatencyAtSend(&unstamped, histograms_.get(),
                                                true, false, true));
  EXPECT_FALSE(
      IisRecordDaemonHtmlLatencyAtSend(&slot_, nullptr, true, false, true));
  EXPECT_EQ(1, AllSamples());
}

}  // namespace
}  // namespace net_instaweb

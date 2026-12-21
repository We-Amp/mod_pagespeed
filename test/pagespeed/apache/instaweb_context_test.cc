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

// Which device class a page view's property-cache lookup is keyed by.
//
// The nonce handed out with an instrumented page is stored in the entry the
// page view looked up, and a browser's report is accepted only when its nonce
// is found in the entry for the REPORTING browser's device class.  So the
// page view and the report have to classify one browser the same way, or the
// report is dropped and that device class is never optimized from its own
// reports.
//
// The page view's context needs a live httpd request to construct, so the
// decision is tested through the helper that makes it, and the call site is
// pinned by reading the source (the idiom daemon_seam_test.cc uses).

#include "pagespeed/apache/instaweb_context.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <vector>

#include "apr_tables.h"  // NOLINT
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/apache/html_flush_window.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

// User agents the matcher's own tests classify as phone, tablet and desktop.
const char kPhoneUserAgent[] =
    "Mozilla/5.0 (iPhone; CPU iPhone OS 5_0_1 like Mac OS X) AppleWebKit/534.46"
    " (KHTML, like Gecko) Version/5.1 Mobile/9A405 Safari/7534.48.3";
const char kTabletUserAgent[] =
    "Mozilla/5.0 (iPad; U; CPU OS 3_2 like Mac OS X; en-us) "
    "AppleWebKit/531.21.10 (KHTML, like Gecko) Version/4.0.4 "
    "Mobile/7B334b Safari/531.21.10";
const char kDesktopUserAgent[] =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/137.0.0.0 Safari/537.36";

class InstawebContextDeviceTypeTest : public RewriteTestBase {
 protected:
  // Classifies a request the way the page view's lookup does: with a driver
  // that has not been given the request headers yet, which is the state the
  // driver is in when the lookup runs.
  UserAgentMatcher::DeviceType LookupDeviceType(const char* user_agent) {
    EXPECT_TRUE(rewrite_driver()->user_agent().empty())
        << "the lookup runs before the driver has the request headers";
    RequestHeaders request_headers;
    if (user_agent != nullptr) {
      request_headers.Add(HttpAttributes::kUserAgent, user_agent);
    }
    return InstawebContext::DeviceTypeForPropertyCacheLookup(request_headers,
                                                             rewrite_driver());
  }

  // The class the shared beacon handler files a report under: it classifies
  // the posting browser's User-Agent header with the server's matcher.
  UserAgentMatcher::DeviceType ReportDeviceType(const char* user_agent) {
    return server_context()->user_agent_matcher()->GetDeviceTypeForUA(
        user_agent);
  }
};

TEST_F(InstawebContextDeviceTypeTest, APhoneIsLookedUpAsAPhone) {
  EXPECT_EQ(UserAgentMatcher::kMobile, LookupDeviceType(kPhoneUserAgent));
  EXPECT_EQ(UserAgentMatcher::kMobile, rewrite_driver()->device_type());
}

TEST_F(InstawebContextDeviceTypeTest, ATabletIsLookedUpAsATablet) {
  EXPECT_EQ(UserAgentMatcher::kTablet, LookupDeviceType(kTabletUserAgent));
  EXPECT_EQ(UserAgentMatcher::kTablet, rewrite_driver()->device_type());
}

TEST_F(InstawebContextDeviceTypeTest, ADesktopBrowserIsLookedUpAsDesktop) {
  EXPECT_EQ(UserAgentMatcher::kDesktop, LookupDeviceType(kDesktopUserAgent));
  EXPECT_EQ(UserAgentMatcher::kDesktop, rewrite_driver()->device_type());
}

TEST_F(InstawebContextDeviceTypeTest, ARequestWithoutAUserAgentIsDesktop) {
  EXPECT_EQ(UserAgentMatcher::kDesktop, LookupDeviceType(nullptr));
  EXPECT_EQ(UserAgentMatcher::kDesktop, rewrite_driver()->device_type());
}

TEST_F(InstawebContextDeviceTypeTest, TheLookupAndTheReportUseTheSameEntry) {
  // The cache key suffix is what has to match between the page view that
  // stores a nonce and the report that redeems it.
  for (const char* user_agent :
       {kPhoneUserAgent, kTabletUserAgent, kDesktopUserAgent}) {
    EXPECT_EQ(UserAgentMatcher::DeviceTypeSuffix(ReportDeviceType(user_agent)),
              UserAgentMatcher::DeviceTypeSuffix(LookupDeviceType(user_agent)))
        << user_agent;
  }
}

// The body of a response is cut into windows of kHtmlFlushWindowBytes, with
// a flush between two windows.

// Records what the window does to a sink.
class RecordingSink {
 public:
  RecordingSink() : can_flush_(true), num_flushes_(0), largest_piece_(0) {}

  void Parse(const char* data, size_t size) {
    total_ += size;
    largest_piece_ = std::max(largest_piece_, size);
    flush_points_.push_back(total_);
  }
  bool CanFlush() const { return can_flush_; }
  void Flush() {
    ++num_flushes_;
    // The flush comes after everything parsed so far.
    flush_marks_.push_back(total_);
  }

  bool can_flush_;
  int num_flushes_;
  size_t total_ = 0;
  size_t largest_piece_;
  std::vector<size_t> flush_points_;
  std::vector<size_t> flush_marks_;
};

class HtmlFlushWindowTest : public testing::Test {
 protected:
  HtmlFlushWindowTest() : bytes_(3 * kHtmlFlushWindowBytes + 5, 'a') {}

  GoogleString bytes_;
  HtmlFlushWindow window_;
  RecordingSink sink_;
};

TEST_F(HtmlFlushWindowTest, OneBigInputIsCutIntoWindows) {
  window_.Add(&sink_, bytes_.data(), bytes_.size());
  EXPECT_EQ(bytes_.size(), sink_.total_);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.largest_piece_);
  ASSERT_EQ(3, sink_.num_flushes_);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.flush_marks_[0]);
  EXPECT_EQ(2 * kHtmlFlushWindowBytes, sink_.flush_marks_[1]);
  EXPECT_EQ(3 * kHtmlFlushWindowBytes, sink_.flush_marks_[2]);
}

TEST_F(HtmlFlushWindowTest, ManySmallInputsFlushAtTheSamePoints) {
  for (size_t i = 0; i < bytes_.size(); i += 4000) {
    window_.Add(&sink_, bytes_.data() + i,
                std::min<size_t>(4000, bytes_.size() - i));
  }
  EXPECT_EQ(bytes_.size(), sink_.total_);
  ASSERT_EQ(3, sink_.num_flushes_);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.flush_marks_[0]);
  EXPECT_EQ(2 * kHtmlFlushWindowBytes, sink_.flush_marks_[1]);
  EXPECT_EQ(3 * kHtmlFlushWindowBytes, sink_.flush_marks_[2]);
}

TEST_F(HtmlFlushWindowTest, AtTheLimitAndBelowThereIsNoFlush) {
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes - 1);
  EXPECT_EQ(0, sink_.num_flushes_);
  window_.Add(&sink_, bytes_.data(), 1);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.total_);
  EXPECT_EQ(0, sink_.num_flushes_);
}

TEST_F(HtmlFlushWindowTest, OneByteOverTheLimitFlushesOnce) {
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes + 1);
  EXPECT_EQ(kHtmlFlushWindowBytes + 1, sink_.total_);
  ASSERT_EQ(1, sink_.num_flushes_);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.flush_marks_[0]);
}

TEST_F(HtmlFlushWindowTest, OneBigInputAtTheLimitIsNotCut) {
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes);
  EXPECT_EQ(1U, sink_.flush_points_.size());
  EXPECT_EQ(0, sink_.num_flushes_);
}

TEST_F(HtmlFlushWindowTest, AFlushThatCannotBeDoneIsRetriedAtThePiece) {
  sink_.can_flush_ = false;
  window_.Add(&sink_, bytes_.data(), 2 * kHtmlFlushWindowBytes + 10);
  EXPECT_EQ(0, sink_.num_flushes_);
  EXPECT_EQ(kHtmlFlushWindowBytes, sink_.largest_piece_);
  sink_.can_flush_ = true;
  window_.Add(&sink_, bytes_.data(), 10);
  ASSERT_EQ(1, sink_.num_flushes_);
  EXPECT_EQ(2 * kHtmlFlushWindowBytes + 10, sink_.flush_marks_[0]);
  // And a window starts again from there, with those 10 bytes in it.
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes - 10);
  EXPECT_EQ(1, sink_.num_flushes_);
  window_.Add(&sink_, bytes_.data(), 1);
  EXPECT_EQ(2, sink_.num_flushes_);
}

TEST_F(HtmlFlushWindowTest, AnOriginFlushStartsANewWindow) {
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes - 10);
  window_.Flushed();
  window_.Add(&sink_, bytes_.data(), kHtmlFlushWindowBytes);
  EXPECT_EQ(0, sink_.num_flushes_);
}

// The window driving a real driver, the way the output filter does.
class HtmlFlushWindowDriverTest : public RewriteTestBase {
 protected:
  class DriverSink {
   public:
    explicit DriverSink(RewriteDriver* driver) : driver_(driver) {}
    void Parse(const char* data, size_t size) {
      driver_->ParseText(StringPiece(data, size));
    }
    bool CanFlush() const { return FlushWouldRelease(*driver_); }
    void Flush() {
      ++num_flushes_;
      driver_->Flush();
    }
    int num_flushes_ = 0;

   private:
    RewriteDriver* driver_;
  };

  // Runs a page and returns what the driver wrote: through the window, or in
  // one piece as the uncompressed branch used to, on a second driver with the
  // same options. The response headers the filters leave are in headers_.
  GoogleString Run(const GoogleString& page, bool through_window) {
    RewriteDriver* driver =
        through_window ? rewrite_driver() : other_rewrite_driver();
    RewriteOptions* driver_options =
        through_window ? options() : other_options();
    driver_options->EnableFilter(RewriteOptions::kInlineImages);
    driver->AddFilters();
    GoogleString output;
    StringWriter writer(&output);
    driver->SetWriter(&writer);
    headers_.Clear();
    driver->set_response_headers_ptr(&headers_);
    EXPECT_TRUE(driver->StartParse("http://example.com/index.html"));
    HtmlFlushWindow window;
    DriverSink sink(driver);
    if (through_window) {
      window.Add(&sink, page.data(), page.size());
    } else {
      sink.Parse(page.data(), page.size());
    }
    num_flushes_ = sink.num_flushes_;
    driver->FinishParse();
    return output;
  }

  // The page comes out of the window byte for byte as it comes out of one
  // piece, with the same response headers.
  void ExpectSameAsOnePiece(const GoogleString& page) {
    const GoogleString whole = Run(page, false);
    const GoogleString whole_headers = headers_.ToString();
    EXPECT_EQ(whole, Run(page, true));
    EXPECT_EQ(whole_headers, headers_.ToString());
    EXPECT_TRUE(headers_.HasValueCaseInsensitive(HttpAttributes::kVary,
                                                 HttpAttributes::kUserAgent));
  }

  // Adds the instrumentation beacon, which a browser gets.
  void EnableBeacon() {
    options()->set_beacon_url("http://example.com/beacon");
    options()->EnableFilter(RewriteOptions::kAddInstrumentation);
    SetCurrentUserAgent(kDesktopUserAgent);
    SetDriverRequestHeaders();
  }

  static GoogleString Page(size_t size) {
    GoogleString page = "<html><body><p>";
    GoogleString tail = "</p></body></html>";
    page.append(size - page.size() - tail.size(), 'x');
    return page + tail;
  }

  HtmlFlushWindow window_;
  ResponseHeaders headers_;
  int num_flushes_ = 0;
};

TEST_F(HtmlFlushWindowDriverTest, ThePageIsTheSameOneByteBelowTheLimit) {
  ExpectSameAsOnePiece(Page(kHtmlFlushWindowBytes - 1));
  EXPECT_EQ(0, num_flushes_);
}

TEST_F(HtmlFlushWindowDriverTest, ThePageIsTheSameAtTheLimit) {
  ExpectSameAsOnePiece(Page(kHtmlFlushWindowBytes));
  EXPECT_EQ(0, num_flushes_);
}

TEST_F(HtmlFlushWindowDriverTest, ThePageIsTheSameOneByteOverTheLimit) {
  ExpectSameAsOnePiece(Page(kHtmlFlushWindowBytes + 1));
  EXPECT_EQ(1, num_flushes_);
}

// The instrumentation beacon is added when the document ends, after several
// windows have gone out: once, inside the body.
TEST_F(HtmlFlushWindowDriverTest, TheBeaconIsAddedOnceAtTheEndOfASplitPage) {
  EnableBeacon();
  GoogleString page = "<html><head></head><body><p>";
  page.append(3 * kHtmlFlushWindowBytes, 'x');
  page.append("</p></body></html>");
  const GoogleString output = Run(page, true);
  EXPECT_EQ(3, num_flushes_);
  const size_t text_end = output.find("</p>");
  ASSERT_NE(GoogleString::npos, text_end);
  const size_t beacon = output.find("<script", text_end);
  ASSERT_NE(GoogleString::npos, beacon);
  EXPECT_LT(beacon, output.find("</body>"));
  EXPECT_EQ(GoogleString::npos, output.find("<script", beacon + 1));
}

// When the body has already gone out with an earlier window, the beacon
// still comes once, at the end of the document.
TEST_F(HtmlFlushWindowDriverTest, TheBeaconFollowsABodyFlushedEarlier) {
  EnableBeacon();
  GoogleString page = "<html><head></head><body><p>";
  const GoogleString body_end = "</p></body>";
  page.append(kHtmlFlushWindowBytes - page.size() - body_end.size(), 'x');
  page.append(body_end);
  ASSERT_EQ(kHtmlFlushWindowBytes, page.size());
  page.append("</html>");
  const GoogleString output = Run(page, true);
  EXPECT_EQ(1, num_flushes_);
  const size_t beacon = output.find("<script", output.find("</p>"));
  ASSERT_NE(GoogleString::npos, beacon);
  EXPECT_LT(output.find("</body>"), beacon);
  EXPECT_EQ(GoogleString::npos, output.find("<script", beacon + 1));
}

TEST_F(HtmlFlushWindowDriverTest, NothingIsFlushedBeforeTheTypeIsKnown) {
  // More than a window of blank space before the first element, after a
  // comment: the events are held back and a flush would release nothing.
  GoogleString blank =
      "<!-- a -->" + GoogleString(2 * kHtmlFlushWindowBytes, ' ');
  GoogleString output;
  StringWriter writer(&output);
  RewriteDriver* driver = rewrite_driver();
  options()->EnableFilter(RewriteOptions::kInlineImages);
  driver->AddFilters();
  driver->SetWriter(&writer);
  driver->set_response_headers_ptr(&headers_);
  ASSERT_TRUE(driver->StartParse("http://example.com/index.html"));
  DriverSink sink(driver);
  window_.Add(&sink, blank.data(), blank.size());
  EXPECT_EQ(0, sink.num_flushes_);
  EXPECT_NE(nullptr, driver->mutable_response_headers());
  const GoogleString page = "<html><body>text</body></html>";
  window_.Add(&sink, page.data(), page.size());
  // The window was long full: it is flushed as soon as there is more.
  window_.Add(&sink, "<p>", 3);
  EXPECT_EQ(1, sink.num_flushes_);
  driver->FinishParse();
  EXPECT_TRUE(headers_.HasValueCaseInsensitive(HttpAttributes::kVary,
                                               HttpAttributes::kUserAgent));
}

TEST(InstawebContextSourcePinTest, BothBodyBranchesGoThroughTheWindow) {
  // An uncompressed body is cut into windows like an inflated one. The
  // context needs a live httpd request to execute, so this is pinned by
  // reading the source.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/instaweb_context.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  const size_t start = source.find("void InstawebContext::Rewrite(");
  ASSERT_NE(GoogleString::npos, start);
  const size_t end = source.find("\n}\n", start);
  ASSERT_NE(GoogleString::npos, end);
  const GoogleString body = source.substr(start, end - start);
  int windowed = 0;
  for (size_t at = body.find("flush_window_.Add("); at != GoogleString::npos;
       at = body.find("flush_window_.Add(", at + 1)) {
    ++windowed;
  }
  EXPECT_EQ(2, windowed);
  EXPECT_EQ(GoogleString::npos, body.find("ProcessBytes("))
      << "a body branch bypasses the window";
}

TEST(InstawebContextSourcePinTest, TheVaryTokensAreAddedWhenTheParseStarts) {
  // The context needs a live httpd request to execute, so this is pinned by
  // reading the source. A flush can make the headers read-only before the
  // Vary filter has run, so the tokens are named as the parse starts.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/instaweb_context.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  const size_t start = source.find("->StartParseWithType(");
  ASSERT_NE(GoogleString::npos, start);
  const size_t add = source.find("HtmlVaryFilter::AddVaryTokens(", start);
  ASSERT_NE(GoogleString::npos, add);
  EXPECT_LT(add - start, 400U) << "the tokens are no longer added right after "
                                  "the parse starts";
  // And a flush that arrives before the body is held back, as it would send
  // the headers without them.
  const size_t held =
      source.find("bool InstawebContext::FlushWouldSendEditableHeaders");
  ASSERT_NE(GoogleString::npos, held);
  const size_t held_end = source.find("\n}\n", held);
  EXPECT_NE(GoogleString::npos,
            source.substr(held, held_end - held).find("HtmlVaryTokens("));
}

TEST(InstawebContextSourcePinTest, AFlushWritesThePopulatedHeaders) {
  // A FLUSH bucket makes Apache send the headers, so once they are populated
  // they are written back at a flush even when there is no output yet.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/mod_instaweb.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  const size_t flush = source.find("context->Flush();");
  ASSERT_NE(GoogleString::npos, flush);
  const size_t end = source.find("} else if (operation == FINISH)", flush);
  ASSERT_NE(GoogleString::npos, end);
  EXPECT_NE(GoogleString::npos,
            source.substr(flush, end - flush).find("populated_headers()"))
      << "a flush with no output returns before the headers are written";
}

TEST(HtmlHeldOutputTest, OutputIsSentOnOnceItIsAWindow) {
  // A page of at most one window is never flushed, so it holds no output
  // until its end and goes out whole, as before.
  EXPECT_FALSE(HeldOutputIsSentOn(0));
  EXPECT_FALSE(HeldOutputIsSentOn(kHtmlFlushWindowBytes - 1));
  EXPECT_TRUE(HeldOutputIsSentOn(kHtmlFlushWindowBytes));
  EXPECT_TRUE(HeldOutputIsSentOn(64 * kHtmlFlushWindowBytes));
}

TEST(InstawebContextSourcePinTest, HeldOutputIsPassedOnBeforeTheEnd) {
  // Output held past a window goes downstream while the body is still being
  // read, and an error from the next filter stops the loop as at a flush.
  // This needs a live httpd request to execute, so it is pinned by reading
  // the source.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/mod_instaweb.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  const size_t rewrite = source.find("if (operation == REWRITE) {");
  ASSERT_NE(GoogleString::npos, rewrite);
  const size_t rewrite_end =
      source.find("} else if (operation == FLUSH)", rewrite);
  ASSERT_NE(GoogleString::npos, rewrite_end);
  EXPECT_NE(
      GoogleString::npos,
      source.substr(rewrite, rewrite_end - rewrite).find("HeldOutputIsSentOn("))
      << "held output is no longer sent on before the end";
  const size_t data = source.find("REWRITE, buf, bytes);");
  ASSERT_NE(GoogleString::npos, data);
  const size_t data_end =
      source.find("} else if (APR_BUCKET_IS_EOS(bucket))", data);
  ASSERT_NE(GoogleString::npos, data_end);
  const GoogleString branch = source.substr(data, data_end - data);
  const size_t pass = branch.find("ap_pass_brigade(filter->next");
  EXPECT_NE(GoogleString::npos, pass)
      << "the output of a data bucket is no longer passed on";
  EXPECT_NE(GoogleString::npos, branch.find("return false;", pass))
      << "an error passing it on no longer stops the loop";
}

TEST(InstawebContextSourcePinTest, TheLookupClassifiesFromTheRequestHeaders) {
  // The helper above is only worth something if the lookup calls it.  That
  // call site needs a live httpd request to execute, so it is pinned by
  // reading the source.
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/instaweb_context.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;

  const size_t lookup =
      source.find("void InstawebContext::BlockingPropertyCacheLookup()");
  ASSERT_NE(GoogleString::npos, lookup)
      << "the lookup has been renamed; this pin needs updating";
  const size_t lookup_end = source.find("\n}\n", lookup);
  ASSERT_NE(GoogleString::npos, lookup_end);
  const GoogleString body = source.substr(lookup, lookup_end - lookup);

  EXPECT_NE(GoogleString::npos,
            body.find("DeviceTypeForPropertyCacheLookup(*request_headers_"))
      << "the lookup no longer takes the device class from the request's own "
         "headers";
  EXPECT_EQ(GoogleString::npos, body.find("user_agent()"))
      << "the lookup reads the driver's user agent, which is empty until the "
         "driver is given the request headers: every request would be looked "
         "up as desktop";
  EXPECT_NE(GoogleString::npos, body.find("device_type,"))
      << "the device class is no longer passed to the property page";

  // And nothing in the file reads the driver's user agent to classify.
  EXPECT_EQ(0, CountSubstring(source, "GetDeviceTypeForUA(driver->user_agent"))
      << "the device class is derived from the driver's user agent again";
  EXPECT_EQ(0, CountSubstring(
                   source, "GetDeviceTypeForUA(rewrite_driver_->user_agent"));
}

// The HTML output filter decides once per response: the first claim wins,
// every later one (a second instance of the filter) is refused, and another
// request starts afresh.
TEST(InstawebContextHtmlFilterDecisionTest, OnlyTheFirstClaimDecides) {
  MockApache::Initialize();
  request_rec request;
  memset(&request, 0, sizeof(request));
  MockApache::PrepareRequest(&request);
  request.notes = apr_table_make(request.pool, 4);
  EXPECT_TRUE(InstawebContext::ClaimHtmlFilterDecision(&request));
  EXPECT_FALSE(InstawebContext::ClaimHtmlFilterDecision(&request));
  EXPECT_FALSE(InstawebContext::ClaimHtmlFilterDecision(&request));
  request_rec other;
  memset(&other, 0, sizeof(other));
  MockApache::PrepareRequest(&other);
  other.notes = apr_table_make(other.pool, 4);
  EXPECT_TRUE(InstawebContext::ClaimHtmlFilterDecision(&other));
  MockApache::CleanupRequest(&other);
  MockApache::CleanupRequest(&request);
  MockApache::Terminate();
}

// The filter needs a live httpd, so where it claims is pinned by reading
// mod_instaweb.cc: on its first call for a response, before it reads the
// options (build_context_for_request), and a refused claim passes the
// response on untouched.
TEST(InstawebContextHtmlFilterDecisionTest, TheOutputFilterClaimsFirst) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/apache/mod_instaweb.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString src;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) src.push_back(c);
  }
  const size_t filter = src.find(
      "apr_status_tinstaweb_out_filter(ap_filter_t*filter,"
      "apr_bucket_brigade*bb){");
  ASSERT_NE(GoogleString::npos, filter);
  const size_t first = src.find("if(context==nullptr){", filter);
  const size_t claim = src.find(
      "if(!InstawebContext::ClaimHtmlFilterDecision(request)){"
      "ap_remove_output_filter(filter);"
      "returnap_pass_brigade(filter->next,bb);}",
      filter);
  const size_t built = src.find("build_context_for_request(request,", filter);
  ASSERT_NE(GoogleString::npos, first);
  ASSERT_NE(GoogleString::npos, claim);
  ASSERT_NE(GoogleString::npos, built);
  EXPECT_LT(first, claim);
  EXPECT_LT(claim, built);
  // Comments between the two are stripped of whitespace but kept; the
  // claim is still the first statement of the block.
  EXPECT_EQ(GoogleString::npos,
            src.substr(first, claim - first).find(';'));
}

}  // namespace

}  // namespace net_instaweb

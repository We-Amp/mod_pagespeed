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

#include "net/instaweb/rewriter/public/add_instrumentation_filter.h"

#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/request_timing_info.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/escaping.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/html/amp_document_filter.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

class AddInstrumentationFilterTest : public RewriteTestBase {
 protected:
  AddInstrumentationFilterTest() {}

  void SetUp() override {
    options()->set_beacon_url("http://example.com/beacon?org=xxx");
    AddInstrumentationFilter::InitStats(statistics());
    options()->EnableFilter(RewriteOptions::kAddInstrumentation);
    RewriteTestBase::SetUp();
    report_unload_time_ = false;
    xhtml_mode_ = false;
    cdata_mode_ = false;
    https_mode_ = false;
  }

  bool AddBody() const override { return false; }

  void AddFilters() {
    AddFiltersWithUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
  }

  void AddFiltersWithUserAgent(StringPiece user_agent) {
    SetCurrentUserAgent(user_agent);
    SetDriverRequestHeaders();
    rewrite_driver()->AddFilters();
  }

  void RunInjection() {
    options()->set_report_unload_time(report_unload_time_);
    AddFilters();
    ParseUrl(GetTestUrl(),
             "<head></head><head></head><body></body><body></body>");
    EXPECT_EQ(
        1, statistics()
               ->GetVariable(
                   AddInstrumentationFilter::kInstrumentationScriptAddedCount)
               ->Get());
  }

  void SetMimetypeToXhtml() {
    SetXhtmlMimetype();
    xhtml_mode_ = !cdata_mode_;
  }

  void DoNotRelyOnContentType() {
    cdata_mode_ = true;
    server_context()->set_response_headers_finalized(false);
  }

  void AssumeHttps() { https_mode_ = true; }

  GoogleString GetTestUrl() {
    return StrCat((https_mode_ ? "https://example.com/" : kTestDomain),
                  "index.html?a&b");
  }

  GoogleString CreateInitString(StringPiece beacon_url,
                                StringPiece extra_params) {
    GoogleString url;
    EscapeToJsStringLiteral(rewrite_driver()->google_url().Spec(), false, &url);
    GoogleString str = "pagespeed.addInstrumentationInit(";
    StrAppend(&str, "'", beacon_url, "', ");
    StrAppend(&str, "'", extra_params, "', ");
    StrAppend(&str, "'", url, "');");
    return str;
  }

  // Number of occurrences of the init call in the output.
  int CountInitCalls() {
    int count = 0;
    size_t pos = 0;
    while ((pos = output_buffer_.find("pagespeed.addInstrumentationInit(",
                                      pos)) != GoogleString::npos) {
      ++count;
      ++pos;
    }
    return count;
  }

  bool report_unload_time_;
  bool xhtml_mode_;
  bool cdata_mode_;
  bool https_mode_;
  ResponseHeaders response_headers_;
};

TEST_F(AddInstrumentationFilterTest, ScriptInjection) {
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
}

TEST_F(AddInstrumentationFilterTest, CspForbidsInlineScript) {
  // Under a script-src policy without 'unsafe-inline' the browser would
  // block both the head timing script and the onload beacon script, so
  // neither may be injected.
  AddFilters();
  ParseUrl(GetTestUrl(),
           "<head><meta http-equiv=\"Content-Security-Policy\" "
           "content=\"script-src *;\"></head><body></body>");
  EXPECT_EQ(
      0, statistics()
             ->GetVariable(
                 AddInstrumentationFilter::kInstrumentationScriptAddedCount)
             ->Get());
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("mod_pagespeed_start"));
  EXPECT_EQ(GoogleString::npos,
            output_buffer_.find("pagespeed.addInstrumentationInit"));
}

TEST_F(AddInstrumentationFilterTest, CspAllowsInlineScript) {
  // With 'unsafe-inline' permitted the filter behaves as usual.
  AddFilters();
  ParseUrl(GetTestUrl(),
           "<head><meta http-equiv=\"Content-Security-Policy\" "
           "content=\"script-src * 'unsafe-inline';\"></head>"
           "<body></body>");
  EXPECT_EQ(
      1, statistics()
             ->GetVariable(
                 AddInstrumentationFilter::kInstrumentationScriptAddedCount)
             ->Get());
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
}

// ReportUnloadTime is a deprecated no-op: the collector always reports on
// page-hide, so no second (beforeunload) script may be injected.
TEST_F(AddInstrumentationFilterTest, ScriptInjectionWithNavigation) {
  report_unload_time_ = true;
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
  EXPECT_EQ(1, CountInitCalls());
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("beforeunload"));
}

// Test an https fetch.
TEST_F(AddInstrumentationFilterTest, TestScriptInjectionWithHttps) {
  AssumeHttps();
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(CreateInitString(
                  options()->beacon_url().https, "")) != GoogleString::npos);
}

// Test an https fetch using Xhtml, with the deprecated no-op
// ReportUnloadTime option enabled.
TEST_F(AddInstrumentationFilterTest,
       TestScriptInjectionWithHttpsUnloadAndXhtml) {
  SetMimetypeToXhtml();
  AssumeHttps();
  report_unload_time_ = true;
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(CreateInitString(
                  options()->beacon_url().https, "")) != GoogleString::npos);
  EXPECT_EQ(1, CountInitCalls());
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("beforeunload"));
}

// Test that experiment id reporting is done correctly.
TEST_F(AddInstrumentationFilterTest, TestExperimentIdReporting) {
  NullMessageHandler handler;
  options()->set_running_experiment(true);
  options()->AddExperimentSpec("id=2;percent=10;slot=4;", &handler);
  options()->AddExperimentSpec("id=7;percent=10;level=CoreFilters;slot=4;",
                               &handler);
  options()->SetExperimentState(2);
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(CreateInitString(options()->beacon_url().http,
                                                   "&exptid=2")) !=
              GoogleString::npos);
}

// Test that extended instrumentation is injected properly.
TEST_F(AddInstrumentationFilterTest, TestExtendedInstrumentation) {
  options()->set_enable_extended_instrumentation(true);
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
  EXPECT_TRUE(output_buffer_.find("getResourceTimingData=function()") !=
              GoogleString::npos);
}

// The shipped collector asset must be the PerformanceObserver/sendBeacon
// implementation, with the legacy IE8/early-Chrome paths gone.
TEST_F(AddInstrumentationFilterTest, TestNoAttachEventInAsset) {
  RunInjection();
  EXPECT_NE(GoogleString::npos, output_buffer_.find("sendBeacon"));
  EXPECT_NE(GoogleString::npos, output_buffer_.find("PerformanceObserver"));
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("attachEvent"));
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("chrome.loadTimes"));
}

// Test that headers fetch timing reporting is done correctly.
TEST_F(AddInstrumentationFilterTest, TestHeadersFetchTimingReporting) {
  RequestTimingInfo* timing_info = mutable_timing_info();
  timing_info->FetchStarted();
  AdvanceTimeMs(200);
  timing_info->FetchHeaderReceived();
  AdvanceTimeMs(100);
  timing_info->FirstByteReturned();
  AdvanceTimeMs(200);
  timing_info->FetchFinished();
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(CreateInitString(
                  options()->beacon_url().http,
                  "&hft=200&ft=500&s_ttfb=300")) != GoogleString::npos)
      << output_buffer_;
}

TEST_F(AddInstrumentationFilterTest, Quoting) {
  AddFilters();
  GoogleString url = "http://example.com/?');alert('foo)";
  ParseUrl(url, "<head></head><body></body>");
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("?');alert('foo)"));
}

// The page URL is a JS string literal: "&" is written as \x26.
TEST_F(AddInstrumentationFilterTest, PageUrlIsJsEscaped) {
  RunInjection();
  EXPECT_NE(GoogleString::npos, output_buffer_.find("index.html?a\\x26b');"))
      << output_buffer_;
}

// The configured beacon URL is spliced into a single-quoted JS literal, so it
// must be JS-escaped exactly like the page URL next to it.
TEST_F(AddInstrumentationFilterTest, BeaconUrlIsJsEscaped) {
  options()->set_beacon_url("http://example.com/beacon?x=');y=1;//");
  RunInjection();
  GoogleString escaped;
  EscapeToJsStringLiteral(options()->beacon_url().http, false, &escaped);
  EXPECT_EQ("http://example.com/beacon?x=\\x27);y=1;//", escaped);
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(StrCat("'", escaped, "',"))) << output_buffer_;
  // The unescaped splice would terminate the literal at the quote after x=.
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("x=');y=1;//"))
      << output_buffer_;
}

// Test that head script is inserted after title and meta tags.
TEST_F(AddInstrumentationFilterTest, TestScriptAfterTitleAndMeta) {
  AddFilters();
  ParseUrl(GetTestUrl(),
           "<head><meta name='abc' /><title></title></head><body></body>");
  EXPECT_TRUE(
      output_buffer_.find("<head><meta name='abc' /><title></title><script"));
}

TEST_F(AddInstrumentationFilterTest, TestNon200Response) {
  AddFilters();
  response_headers_.set_status_code(HttpStatus::kForbidden);
  rewrite_driver()->set_response_headers_ptr(&response_headers_);
  ParseUrl(GetTestUrl(),
           "<head></head><head></head><body></body><body></body>");
  EXPECT_EQ(1,
            statistics()
                ->GetVariable(
                    AddInstrumentationFilter::kInstrumentationScriptAddedCount)
                ->Get());
  EXPECT_TRUE(output_buffer_.find(CreateInitString(options()->beacon_url().http,
                                                   "&rc=403")) !=
              GoogleString::npos);
}

TEST_F(AddInstrumentationFilterTest, TestRequestId) {
  rewrite_driver()->request_context()->set_request_id(1234567890L);
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(CreateInitString(options()->beacon_url().http,
                                                   "&id=1234567890")) !=
              GoogleString::npos);
}

TEST_F(AddInstrumentationFilterTest, TestNoDeferInstrumentationScript) {
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
  const StringPiece* nodefer =
      HtmlKeywords::KeywordToString(HtmlName::kDataPagespeedNoDefer);
  EXPECT_TRUE(output_buffer_.find(nodefer->as_string()) != GoogleString::npos);
}

TEST_F(AddInstrumentationFilterTest, TestDeferInstrumentationScript) {
  rewrite_driver()->set_defer_instrumentation_script(true);
  RunInjection();
  EXPECT_TRUE(output_buffer_.find(
                  CreateInitString(options()->beacon_url().http, "")) !=
              GoogleString::npos);
  const StringPiece* nodefer =
      HtmlKeywords::KeywordToString(HtmlName::kDataPagespeedNoDefer);
  EXPECT_TRUE(output_buffer_.find(nodefer->as_string()) == GoogleString::npos);
}

TEST_F(AddInstrumentationFilterTest, TestDisableForBots) {
  AddFiltersWithUserAgent(UserAgentMatcherTestBase::kGooglebotUserAgent);
  ValidateNoChanges(GetTestUrl(),
                    "<head></head><head></head><body></body><body></body>");
}

// Test script tag and type attribute without pedantic filter
TEST_F(AddInstrumentationFilterTest, TestScriptTagTypeAttribute) {
  options()->EnableFilter(RewriteOptions::kAddInstrumentation);
  AddFilters();

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<!DOCTYPE html><html><head></head><body>"
      "<img src='Puzzle.jpg'/></body></html>");
  rewrite_driver()->FinishParse();

  // check html without type attribute in head
  EXPECT_TRUE(output_buffer_.find("<script>window.mod_pagespeed_start") !=
              StringPiece::npos);

  // check html without type attribute in data-pagespeed-no-defer tag
  EXPECT_TRUE(output_buffer_.find("<script data-pagespeed-no-defer>") !=
              StringPiece::npos);
}

// Test script tag and type attribute with pedantic filter
TEST_F(AddInstrumentationFilterTest, TestScriptTagTypeAttributePedantic) {
  options()->EnableFilter(RewriteOptions::kAddInstrumentation);
  options()->EnableFilter(RewriteOptions::kPedantic);
  AddFilters();

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<!DOCTYPE html><html><head></head><body>"
      "<img src='Puzzle.jpg'/></body></html>");
  rewrite_driver()->FinishParse();

  // check html with type attribute in head
  EXPECT_TRUE(
      output_buffer_.find(
          "<script type='text/javascript'>window.mod_pagespeed_start") !=
      StringPiece::npos);

  // check html with type attribute in data-pagespeed-no-defer tag
  EXPECT_TRUE(
      output_buffer_.find(
          "<script data-pagespeed-no-defer type=\"text/javascript\">") !=
      StringPiece::npos);
}

const char kBeaconUrl[] = "http://example.com/beacon?org=xxx";

class AddInstrumentationAmpTest : public AddInstrumentationFilterTest {
 protected:
  void SetUp() override {
    AddInstrumentationFilterTest::SetUp();
    SetCurrentUserAgent(UserAgentMatcherTestBase::kIPhone4Safari);
    options()->EnableFilter(RewriteOptions::kAddInstrumentation);
    options()->set_beacon_url(kBeaconUrl);
    options()->set_report_unload_time(true);
    AddFilters();
  }

  void CheckInstrumentation(StringPiece html, bool expect_has_beacon) {
    for (int i = 0, n = html.size(); i < n; ++i) {
      if (rewrite_driver_->request_headers() == nullptr) {
        SetDriverRequestHeaders();
      }
      SetupWriter();
      rewrite_driver_->StartParse(
          absl::StrFormat("http://example.com/amp_doc_%d.html", i));
      rewrite_driver_->ParseText(html.substr(0, i));
      rewrite_driver_->Flush();
      rewrite_driver_->ParseText(html.substr(i));
      rewrite_driver_->FinishParse();
      EXPECT_EQ(expect_has_beacon,
                output_buffer_.find(kBeaconUrl) != GoogleString::npos);
    }
  }

  bool AddBody() const override { return false; }
  bool AddHtmlTags() const override { return false; }
};

TEST_F(AddInstrumentationAmpTest, IsAmpHtml) {
  CheckInstrumentation("<!doctype foo>  <html amp><head/><body></body></html>",
                       false);
  EXPECT_TRUE(rewrite_driver_->is_amp_document());
}

TEST_F(AddInstrumentationAmpTest, IsAmpLightningBolt) {
  CheckInstrumentation(
      StrCat("<!doctype foo>  <html ", AmpDocumentFilter::kUtf8LightningBolt,
             "><head/><body></body></html>"),
      false);
  EXPECT_TRUE(rewrite_driver_->is_amp_document());
}

TEST_F(AddInstrumentationAmpTest, IsNotAmp) {
  CheckInstrumentation("<!doctype foo>  <html><head/><body></body></html>",
                       true);
  EXPECT_FALSE(rewrite_driver_->is_amp_document());
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/js_disable_filter.h"

#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/opt/logging/enums.pb.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

namespace {

const char kUnrelatedNoscriptTags[] =
    "<noscript>This is original noscript tag</noscript>";
const char kUnrelatedTags[] =
    "<div id=\"contentContainer\">"
    "<h1>Hello 1</h1>"
    "<div id=\"middleFooter\"><h3>Hello 3</h3></div>"
    "</div>";
const char kXUACompatibleMetaTag[] =
    "<meta http-equiv=\"X-UA-Compatible\" content=\"IE=edge\">";

}  // namespace

class JsDisableFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    // RewriteTestBase sends an empty user agent, which BotChecker classifies as
    // a bot, and DeviceProperties::SupportsJsDefer withholds the whole
    // defer_javascript family from bots. Speak as a browser, exactly as
    // LazyloadImagesFilterTest::SetUp does for the same reason. Individual
    // tests below override this to exercise the non-browser paths.
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
    options()->EnableFilter(RewriteOptions::kDisableJavascript);
    options()->Disallow("*donotmove*");
  }

  bool AddBody() const override { return false; }

  void ExpectLogRecord(int index, int status, bool has_pagespeed_no_defer) {
    AbstractLogRecord* log_record = rewrite_driver_->log_record();
    const RewriterInfo& rewriter_info =
        log_record->logging_info()->rewriter_info(index);
    EXPECT_EQ("jd", rewriter_info.id());
    EXPECT_EQ(status, rewriter_info.status());
    EXPECT_EQ(has_pagespeed_no_defer,
              rewriter_info.rewrite_resource_info().has_pagespeed_no_defer());
  }
};

TEST_F(JsDisableFilterTest, DisablesScript) {
  const GoogleString input_html =
      StrCat("<body>", kUnrelatedNoscriptTags,
             "<script></script>"
             "<script src=\"blah1\" random=\"true\">hi1</script>",
             kUnrelatedTags,
             "<img src=\"abc.jpg\" onload=\"foo1('abc');foo2();\">"
             "<script src=\"blah2\" random=\"false\">hi2</script>"
             "<script src=\"blah3\" data-pagespeed-no-defer=\"\"></script>"
             "<script src=\"blah4\" pagespeed_no_defer=\"\"></script>"
             "<script src=\"something-donotmove\"></script>"
             "</body>");
  const GoogleString expected = StrCat(
      "<body>", kUnrelatedNoscriptTags,
      "<script type=\"text/psajs\" data-pagespeed-orig-index=\"0\"></script>"
      "<script src=\"blah1\" random=\"true\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"1\">hi1</script>",
      kUnrelatedTags,
      StrCat(
          "<img src=\"abc.jpg\" data-pagespeed-onload=\"foo1('abc');foo2();\" "
          "onload=\"",
          JsDisableFilter::kElementOnloadCode,
          "\">"
          "<script src=\"blah2\" random=\"false\""
          " type=\"text/psajs\" data-pagespeed-orig-index=\"2\">hi2</script>"
          "<script src=\"blah3\" data-pagespeed-no-defer=\"\"></script>"
          "<script src=\"blah4\" pagespeed_no_defer=\"\"></script>"
          "<script src=\"something-donotmove\"></script>"
          "</body>"));

  ValidateExpectedUrl("http://example.com/", input_html, expected);
  // The Disallow'ed something-donotmove script is left untouched and emits
  // no log record (see DisallowedScriptEmitsNoLogRecord).
  ASSERT_EQ(5, logging_info()->rewriter_info_size());
  ExpectLogRecord(0, RewriterApplication::APPLIED_OK, false);
  ExpectLogRecord(1, RewriterApplication::APPLIED_OK, false);
  ExpectLogRecord(2, RewriterApplication::APPLIED_OK, false);
  ExpectLogRecord(3, RewriterApplication::APPLIED_OK, true);
  ExpectLogRecord(4, RewriterApplication::APPLIED_OK, true);
  rewrite_driver_->log_record()->WriteLog();
  for (int i = 0; i < logging_info()->rewriter_stats_size(); i++) {
    if (logging_info()->rewriter_stats(i).id() == "jd" &&
        logging_info()->rewriter_stats(i).has_html_status()) {
      EXPECT_EQ(RewriterHtmlApplication::ACTIVE,
                logging_info()->rewriter_stats(i).html_status());
      const RewriteStatusCount& count_applied =
          logging_info()->rewriter_stats(i).status_counts(0);
      EXPECT_EQ(RewriterApplication::APPLIED_OK,
                count_applied.application_status());
      EXPECT_EQ(5, count_applied.count());
      return;
    }
  }
  FAIL();
}

TEST_F(JsDisableFilterTest, ModuleScriptNotDisabled) {
  // Modules are deferred by spec and the psajs re-execution path cannot run
  // module syntax, so module elements keep type="module" untouched (no
  // text/psajs, no data-pagespeed-orig-type, no data-pagespeed-orig-index)
  // while classic scripts around them are still disabled. A module's onload
  // handler is also left alone: the module is not deferred by this filter,
  // so rerouting its handler through the deferJs re-trigger would decouple
  // it from the actual load.
  const GoogleString input_html =
      StrCat("<body>",
             "<script type=\"module\" src=\"blah1.js\" onload=\"foo();\">"
             "</script>"
             "<script type=\"module\">import './x.js';</script>"
             "<script src=\"blah2\"></script>",
             "</body>");
  const GoogleString expected =
      StrCat("<body>",
             "<script type=\"module\" src=\"blah1.js\" onload=\"foo();\">"
             "</script>"
             "<script type=\"module\">import './x.js';</script>"
             "<script src=\"blah2\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\"></script>",
             "</body>");
  ValidateExpectedUrl("http://example.com/", input_html, expected);
  // The skipped modules emit no log record; only the disabled classic
  // script is logged.
  ASSERT_EQ(1, logging_info()->rewriter_info_size());
  ExpectLogRecord(0, RewriterApplication::APPLIED_OK, false);
}

TEST_F(JsDisableFilterTest, DisallowedScriptEmitsNoLogRecord) {
  // A script skipped because its src matches a Disallow pattern carries no
  // pagespeed_no_defer attribute, so it must not log a no-defer record:
  // RewriteResourceInfo has no skip-reason field, and logging one would
  // conflate an admin-config skip with an author opt-out in log analysis.
  const GoogleString input_html =
      StrCat("<body>",
             "<script src=\"something-donotmove\"></script>"
             "<script src=\"blah1\"></script>"
             "<script src=\"blah2\" data-pagespeed-no-defer=\"\"></script>",
             "</body>");
  const GoogleString expected =
      StrCat("<body>",
             "<script src=\"something-donotmove\"></script>"
             "<script src=\"blah1\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\"></script>"
             "<script src=\"blah2\" data-pagespeed-no-defer=\"\"></script>",
             "</body>");
  ValidateExpectedUrl("http://example.com/", input_html, expected);
  // Only the disabled classic script and the author no-defer opt-out are
  // logged; the Disallow'ed script emits no record.
  ASSERT_EQ(2, logging_info()->rewriter_info_size());
  ExpectLogRecord(0, RewriterApplication::APPLIED_OK, false);
  ExpectLogRecord(1, RewriterApplication::APPLIED_OK, true);
}

TEST_F(JsDisableFilterTest, CspForbidsInlineScript) {
  // Under a script-src policy without 'unsafe-inline' the deferJs runtime
  // (which re-executes disabled scripts via inline JS) would be blocked,
  // so scripts and onload handlers must be left alone.
  const GoogleString input_html = StrCat(
      "<head>"
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src *;\">"
      "</head><body>",
      "<script src=\"blah1\" random=\"true\">hi1</script>"
      "<img src=\"abc.jpg\" onload=\"foo1('abc');foo2();\">"
      "</body>");
  ValidateNoChanges("csp_no_inline", input_html);
}

TEST_F(JsDisableFilterTest, CspAllowsInlineScript) {
  // With 'unsafe-inline' permitted the filter behaves as usual.
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-inline';\">";
  const GoogleString input_html =
      StrCat("<head>", kCsp, "</head><body>",
             "<script src=\"blah1\" random=\"true\">hi1</script>"
             "<img src=\"abc.jpg\" onload=\"foo1('abc');foo2();\">"
             "</body>");
  const GoogleString expected = StrCat(
      "<head>", kCsp, "</head><body>",
      "<script src=\"blah1\" random=\"true\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"0\">hi1</script>"
      "<img src=\"abc.jpg\" data-pagespeed-onload=\"foo1('abc');foo2();\" "
      "onload=\"",
      JsDisableFilter::kElementOnloadCode, "\"></body>");
  ValidateExpected("csp_unsafe_inline", input_html, expected);
}

TEST_F(JsDisableFilterTest, MovedOnloadIsTheOnlyDataPagespeedOnload) {
  // The moved onload handler is the element's only data-pagespeed-onload,
  // whatever the letter case of the page's attributes.
  const GoogleString input_html =
      "<body>"
      "<img data-pagespeed-onload=\"bar1()\" src=\"abc.jpg\""
      " onload=\"foo1();\" DATA-PageSpeed-Onload=\"bar2()\">"
      "</body>";
  const GoogleString expected = StrCat(
      "<body>"
      "<img src=\"abc.jpg\" data-pagespeed-onload=\"foo1();\" onload=\"",
      JsDisableFilter::kElementOnloadCode, "\"></body>");
  ValidateExpected("page_data_pagespeed_onload", input_html, expected);
}

TEST_F(JsDisableFilterTest, OnloadCodeMarksTheElementWithoutAnAttribute) {
  // The replacement onload handler records its run without writing an
  // attribute.
  EXPECT_EQ(
      StringPiece::npos,
      StringPiece(JsDisableFilter::kElementOnloadCode).find("setAttribute"));
}

TEST_F(JsDisableFilterTest, OnloadIsMovedOnceWithDeferJavascriptToo) {
  // With defer_javascript and disable_javascript both enabled, an element's
  // own onload handler is still the one data-pagespeed-onload holds.
  options()->EnableFilter(RewriteOptions::kDeferJavascript);
  Parse("both_filters",
        "<body><img src=\"abc.jpg\" onload=\"foo1();\"></body>");
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(
                StrCat("<img src=\"abc.jpg\" data-pagespeed-onload=\"foo1();\" "
                       "onload=\"",
                       JsDisableFilter::kElementOnloadCode, "\">")))
      << output_buffer_;
  EXPECT_EQ(output_buffer_.find("data-pagespeed-onload"),
            output_buffer_.rfind("data-pagespeed-onload"))
      << output_buffer_;
}

TEST_F(JsDisableFilterTest, PageOnloadEqualToTheReplacementIsMoved) {
  // An onload the page wrote is moved even when it reads like the
  // replacement, and the page's own data-pagespeed-onload is dropped.
  const GoogleString input_html =
      StrCat("<body><img src=\"abc.jpg\" onload=\"",
             JsDisableFilter::kElementOnloadCode,
             "\" data-pagespeed-onload=\"bar1()\"></body>");
  const GoogleString expected =
      StrCat("<body><img src=\"abc.jpg\" data-pagespeed-onload=\"",
             JsDisableFilter::kElementOnloadCode, "\" onload=\"",
             JsDisableFilter::kElementOnloadCode, "\"></body>");
  ValidateExpected("page_replacement_onload", input_html, expected);
}

TEST_F(JsDisableFilterTest,
       PageOnloadEqualToTheReplacementIsMovedWithDeferJavascriptToo) {
  // The same with defer_javascript and disable_javascript both enabled.
  options()->EnableFilter(RewriteOptions::kDeferJavascript);
  Parse("both_filters_page_replacement",
        StrCat("<body><img src=\"abc.jpg\" onload=\"",
               JsDisableFilter::kElementOnloadCode,
               "\" data-pagespeed-onload=\"bar1()\"></body>"));
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(
                StrCat("<img src=\"abc.jpg\" data-pagespeed-onload=\"",
                       JsDisableFilter::kElementOnloadCode, "\" onload=\"",
                       JsDisableFilter::kElementOnloadCode, "\">")))
      << output_buffer_;
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("bar1()"))
      << output_buffer_;
}

TEST_F(JsDisableFilterTest, OnloadCodeIsTheTextTheRuntimeAccepts) {
  // The deferJs runtime runs a moved handler only for an element whose onload
  // is exactly this text (js_defer.js, ELEMENT_ONLOAD_CODE), and the handler
  // of <body> marks the element found by an element lookup.
  EXPECT_STREQ(
      "var elem=this;"
      "if (this==window) elem=document.querySelector('body');"
      "elem.pagespeedLoaded=true",
      JsDisableFilter::kElementOnloadCode);
}

TEST_F(JsDisableFilterTest, InvalidUserAgent) {
  SetCurrentUserAgent("BlackListUserAgent");
  const char script[] =
      "<head>"
      "<script "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script"
      "> func();</script>"
      "</head><body>Hello, world!</body>";

  ValidateNoChanges("defer_script", script);
  rewrite_driver_->log_record()->WriteLog();
  for (int i = 0; i < logging_info()->rewriter_stats_size(); i++) {
    if (logging_info()->rewriter_stats(i).id() == "jd" &&
        logging_info()->rewriter_stats(i).has_html_status()) {
      EXPECT_EQ(RewriterHtmlApplication::USER_AGENT_NOT_SUPPORTED,
                logging_info()->rewriter_stats(i).html_status());
      return;
    }
  }
  FAIL();
}

TEST_F(JsDisableFilterTest, DisablesScriptWithExperimental) {
  options()->set_enable_defer_js_experimental(true);

  const char kUnrelatedNoscriptTags[] =
      "<noscript>This is original noscript tag</noscript>";
  const char kUnrelatedTags[] =
      "<div id=\"contentContainer\">"
      "<h1>Hello 1</h1>"
      "<div id=\"middleFooter\"><h3>Hello 3</h3></div>"
      "</div>";

  const GoogleString input_html = StrCat(
      "<body>", kUnrelatedNoscriptTags,
      "<script src=\"blah1\" random=\"true\">hi1</script>", kUnrelatedTags,
      "<script src=\"blah2\" random=\"false\">hi2</script>", "</body>");
  const GoogleString expected =
      StrCat("<body>", kUnrelatedNoscriptTags,
             "<script src=\"blah1\" random=\"true\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\">hi1</script>",
             kUnrelatedTags,
             "<script src=\"blah2\" random=\"false\""
             " type=\"text/psajs\" data-pagespeed-orig-index=\"1\">hi2</script>"
             "<script type=\"text/javascript\" data-pagespeed-no-defer>",
             JsDisableFilter::kEnableJsExperimental, "</script></body>");

  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, DisablesScriptWithQueryParam) {
  const GoogleString input_html =
      StrCat(kUnrelatedNoscriptTags,
             "<script src=\"x?a=b&amp;c=d\" random=\"true\">hi1</script>",
             kUnrelatedTags,
             "<script src=\"y?a=b&amp;c=d\" random=\"false\">hi2</script>");
  const GoogleString expected = StrCat(
      kUnrelatedNoscriptTags,
      "<script src=\"x?a=b&amp;c=d\" random=\"true\""
      " type=\"text/psajs\" data-pagespeed-orig-index=\"0\">hi1</script>",
      kUnrelatedTags,
      "<script src=\"y?a=b&amp;c=d\" random=\"false\""
      " type=\"text/psajs\" data-pagespeed-orig-index=\"1\">hi2</script>");

  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, DisablesScriptWithUnescapedQueryParam) {
  const GoogleString input_html = StrCat(
      kUnrelatedNoscriptTags,
      "<script src=\"x?a=b&c=d\" random=\"true\">hi1</script>", kUnrelatedTags,
      "<script src=\"y?a=b&c=d\" random=\"false\">hi2</script>");
  const GoogleString expected = StrCat(
      kUnrelatedNoscriptTags,
      "<script src=\"x?a=b&c=d\" random=\"true\""
      " type=\"text/psajs\" data-pagespeed-orig-index=\"0\">hi1</script>",
      kUnrelatedTags,
      "<script src=\"y?a=b&c=d\" random=\"false\""
      " type=\"text/psajs\" data-pagespeed-orig-index=\"1\">hi2</script>");

  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, DisablesScriptWithNullSrc) {
  const GoogleString input_html =
      StrCat(kUnrelatedNoscriptTags, "<script src random=\"true\">hi1</script>",
             kUnrelatedTags, "<script src random=\"false\">hi2</script>");
  const GoogleString expected =
      StrCat(kUnrelatedNoscriptTags,
             "<script src random=\"true\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\">hi1</script>",
             kUnrelatedTags,
             "<script src random=\"false\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"1\">hi2</script>");

  ValidateExpected("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, DisablesScriptOnlyFromFirstSrc) {
  options()->set_enable_defer_js_experimental(true);
  options_->EnableFilter(RewriteOptions::kDeferJavascript);
  options_->DisableFilter(RewriteOptions::kDisableJavascript);
  const GoogleString input_html =
      StrCat("<body>", kUnrelatedNoscriptTags,
             "<script random=\"true\">hi1</script>", kUnrelatedTags,
             "<script random=\"false\">hi2</script>"
             "<script src=\"1.js?a#12296;=en\"></script></body>");
  // TODO(jmarantz): this URL is sure ugly.  find out why.
  static const char kUrl[] =
      "http://test.com/http://example.com/.html?PageSpeed=noscript";
  const GoogleString expected = StrCat(
      "<body>", absl::StrFormat(kNoScriptRedirectFormatter, kUrl, kUrl),
      kUnrelatedNoscriptTags,
      "<script random=\"true\" type=\"text/psajs\" "
      "data-pagespeed-orig-index=\"0\">hi1</script>",
      kUnrelatedTags,
      "<script random=\"false\" type=\"text/psajs\" "
      "data-pagespeed-orig-index=\"1\">hi2</script>"
      "<script src=\"1.js?a#12296;=en\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"2\"></script>"
      "<script type=\"text/javascript\" data-pagespeed-no-defer>",
      JsDisableFilter::kEnableJsExperimental,
      "</script><script type=\"text/javascript\" src=\"/psajs/js_defer.0.js\">"
      "</script></body>");

  ValidateExpected("http://example.com/", input_html, expected);
}

// End-to-end proof of the #558 gate at the markup layer: an automated client
// gets the document as authored. Scripts keep their original type (no
// text/psajs), pick up no data-pagespeed-orig-index, keep their onload=
// handlers, and -- because support_noscript rides on the same
// SupportsJsDefer seam -- get no <noscript> redirect banner either. Compare
// DisablesScriptOnlyFromFirstSrc above, which is the identical input under a
// browser user agent.
TEST_F(JsDisableFilterTest, NoDeferMarkupForBots) {
  options_->EnableFilter(RewriteOptions::kDeferJavascript);
  const GoogleString input_html =
      StrCat("<body>", kUnrelatedNoscriptTags,
             "<script random=\"true\">hi1</script>", kUnrelatedTags,
             "<img src=\"abc.jpg\" onload=\"foo1('abc');foo2();\">"
             "<script src=\"1.js\"></script></body>");

  const char* kBotUserAgents[] = {
      UserAgentMatcherTestBase::kGooglebotUserAgent, "Mediapartners-Google",
      "Wget/1.21.4",
      "",  // No user agent at all -- a bot under BotChecker.
  };
  for (const char* user_agent : kBotUserAgents) {
    SCOPED_TRACE(user_agent);
    SetCurrentUserAgent(user_agent);
    ValidateNoChanges("bot_useragent", input_html);
  }
}

TEST_F(JsDisableFilterTest, AddsMetaTagForIE) {
  SetCurrentUserAgent("Mozilla/5.0 ( MSIE 10.0; Trident/5.0)");
  const GoogleString input_html =
      StrCat("<body>", kUnrelatedNoscriptTags,
             "<script src=\"blah1\" random=\"true\">hi1</script>",
             kUnrelatedTags, "</body>");
  const GoogleString expected =
      StrCat(StrCat("<head>", kXUACompatibleMetaTag,
                    "</head>"
                    "<body>"),
             StrCat(kUnrelatedNoscriptTags,
                    "<script src=\"blah1\" random=\"true\" type=\"text/psajs\""
                    " data-pagespeed-orig-index=\"0\">hi1</script>",
                    kUnrelatedTags),
             "</body>");

  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, DisablesScriptWithMultipleTypeAttributes) {
  const GoogleString input_html = StrCat(
      kUnrelatedNoscriptTags,
      "<script src=\"x?a=b&amp;c=d\" type='text/javascript' type='a' type='b'>"
      "hi1</script>",
      kUnrelatedTags);
  const GoogleString expected = StrCat(
      kUnrelatedNoscriptTags,
      "<script src=\"x?a=b&amp;c=d\""
      " data-pagespeed-orig-type='text/javascript'"
      " type=\"text/psajs\" data-pagespeed-orig-index=\"0\">hi1</script>",
      kUnrelatedTags);

  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

TEST_F(JsDisableFilterTest, ScriptWithPagespeedPrioritizeAttribute) {
  options()->set_enable_prioritizing_scripts(true);
  const GoogleString input_html = StrCat(
      "<body>", kUnrelatedNoscriptTags,
      "<script src=\"blah1\" random=\"true\">hi1</script>", kUnrelatedTags,
      "<img src=\"abc.jpg\" onload=\"foo1();foo2();\">"
      "<script src=\"blah2\" random=\"false\" data-pagespeed-prioritize>hi2"
      "</script>"
      "<script data-pagespeed-prioritize>hi5</script>"
      "</body>");
  const GoogleString expected = StrCat(
      "<body>", kUnrelatedNoscriptTags,
      "<script src=\"blah1\" random=\"true\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"0\">hi1</script>",
      kUnrelatedTags,
      StrCat("<img src=\"abc.jpg\" data-pagespeed-onload=\"foo1();foo2();\" "
             "onload=\"",
             JsDisableFilter::kElementOnloadCode,
             "\">"
             "<script src=\"blah2\" random=\"false\" data-pagespeed-prioritize "
             "type=\"text/prioritypsajs\" data-pagespeed-orig-index=\"1\">"
             "hi2</script>"
             "<script data-pagespeed-prioritize type=\"text/prioritypsajs\" "
             "data-pagespeed-orig-index=\"2\">hi5</script>"
             "</body>"));
  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

// Scripts and onload handlers inside a <template> are left as they are: the
// deferJs runtime looks only in the main document, so they would never run.
// Scripts outside are still disabled, and are numbered as if the template
// scripts were not there.
TEST_F(JsDisableFilterTest, TemplateContentNotDisabled) {
  const GoogleString kTemplates =
      "<template>"
      "<script src=\"blah1\"></script>"
      "<img src=\"abc.jpg\" onload=\"foo1();\">"
      "</template>"
      "<my-card><template shadowrootmode=\"open\">"
      "<script>hi2</script>"
      "<img src=\"def.jpg\" onload=\"foo2();\">"
      "</template></my-card>";
  const GoogleString input_html =
      StrCat("<body>", kTemplates, "<script src=\"blah3\"></script></body>");
  const GoogleString expected =
      StrCat("<body>", kTemplates,
             "<script src=\"blah3\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\"></script>"
             "</body>");
  ValidateExpectedUrl("http://example.com/", input_html, expected);
  ASSERT_EQ(1, logging_info()->rewriter_info_size());
  ExpectLogRecord(0, RewriterApplication::APPLIED_OK, false);
}

// A <head> inside a template does not get the IE meta tag: the page's head
// does (here one is added before <body>).
TEST_F(JsDisableFilterTest, NoMetaTagForIEInsideTemplate) {
  SetCurrentUserAgent("Mozilla/5.0 ( MSIE 10.0; Trident/5.0)");
  const GoogleString input_html =
      "<template><head></head></template>"
      "<body><script src=\"blah1\"></script></body>";
  const GoogleString expected =
      StrCat("<template><head></head></template><head>", kXUACompatibleMetaTag,
             "</head><body>"
             "<script src=\"blah1\" type=\"text/psajs\""
             " data-pagespeed-orig-index=\"0\"></script></body>");
  ValidateExpectedUrl("http://example.com/", input_html, expected);
}

// The template check holds across a flush between the <template> start and
// its script.
TEST_F(JsDisableFilterTest, TemplateContentNotDisabledAcrossFlush) {
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse("http://example.com/");
  rewrite_driver()->ParseText("<body><template shadowrootmode=\"open\">");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<script src=\"blah1\"></script></template>"
      "<script src=\"blah2\"></script></body>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      "<body><template shadowrootmode=\"open\">"
      "<script src=\"blah1\"></script></template>"
      "<script src=\"blah2\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"0\"></script></body>",
      output_buffer_);
}

// A script whose text passes the 10 MB token limit is passed through with
// the rest of the page, but its start tag is still an element: it is
// deferred like the scripts before it, also across a flush, and so runs
// after them, in page order.
TEST_F(JsDisableFilterTest, HugeScriptIsDeferredAfterEarlierScripts) {
  GoogleString rest = "var a = \"";
  rest.append(10 * 1024 * 1024 + 2, 'A');
  rest += "\";</script><script>b()</script></body>";
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse("http://example.com/");
  rewrite_driver()->ParseText("<body><script src=\"lib.js\"></script>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(StrCat("<script>", rest));
  rewrite_driver()->FinishParse();
  const GoogleString expected = StrCat(
      "<body><script src=\"lib.js\" type=\"text/psajs\""
      " data-pagespeed-orig-index=\"0\"></script>"
      "<script type=\"text/psajs\" data-pagespeed-orig-index=\"1\">",
      rest);
  EXPECT_TRUE(expected == output_buffer_) << output_buffer_.substr(0, 200);
}

}  // namespace net_instaweb

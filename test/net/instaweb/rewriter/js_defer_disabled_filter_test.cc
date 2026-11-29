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

#include "net/instaweb/rewriter/public/js_defer_disabled_filter.h"

#include <memory>

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

const char* kDeferJsCodeNonGStatic =
    "<script type=\"text/javascript\" "
    "src=\"/psajs/js_defer.0.js\"></script>";

class JsDeferDisabledFilterTest : public RewriteTestBase {
 protected:
  // TODO(matterbury): Delete this method as it should be redundant.
  void SetUp() override {
    RewriteTestBase::SetUp();
    // RewriteTestBase sends an empty user agent, which BotChecker classifies as
    // a bot, and DeviceProperties::SupportsJsDefer withholds the whole
    // defer_javascript family from bots. Speak as a browser, exactly as
    // LazyloadImagesFilterTest::SetUp does for the same reason. Individual
    // tests below override this to exercise the non-browser paths.
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
    SetHtmlMimetype();  // Prevent insertion of CDATA tags to static JS.
  }

  virtual void InitJsDeferDisabledFilter(bool debug) {
    if (debug) {
      options()->EnableFilter(RewriteOptions::kDebug);
    }
    js_defer_disabled_filter_ =
        std::make_unique<JsDeferDisabledFilter>(rewrite_driver());
    rewrite_driver()->AddFilter(js_defer_disabled_filter_.get());
  }

  bool AddHtmlTags() const override { return false; }
  bool AddBody() const override { return false; }

  std::unique_ptr<JsDeferDisabledFilter> js_defer_disabled_filter_;
};

// TODO(atulvasu): Write tests that actually execute script.
TEST_F(JsDeferDisabledFilterTest, DeferScript) {
  InitJsDeferDisabledFilter(false);

  ValidateExpected(
      "defer_script",
      "<html><head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body></html>",
      StrCat("<html><head>"
             "<script type='text/psajs' "
             "src='http://www.google.com/javascript/ajax_apis.js'></script>"
             "<script type='text/psajs'"
             "> func();</script>"
             "</head><body>Hello, world!",
             kDeferJsCodeNonGStatic, "</body></html>"));
}

TEST_F(JsDeferDisabledFilterTest, JsDeferPreserveURLsOn) {
  // Make sure that we don't defer when preserve urls is on.
  options()->set_js_preserve_urls(true);
  options()->set_support_noscript_enabled(false);
  options()->SoftEnableFilterForTesting(RewriteOptions::kDeferJavascript);
  rewrite_driver()->AddFilters();
  GoogleString before =
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body>";
  ValidateNoChanges("js_defer_preserve_urls_on", before);
}

TEST_F(JsDeferDisabledFilterTest, DeferScriptMultiBody) {
  InitJsDeferDisabledFilter(false);
  ValidateExpected(
      "defer_script_multi_body",
      "<html><head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'> func(); </script>"
      "</head><body>Hello, world!</body><body>"
      "<script type='text/psajs'> func2(); </script></body></html>",
      StrCat("<html><head>"
             "<script type='text/psajs' "
             "src='http://www.google.com/javascript/ajax_apis.js'></script>"
             "<script type='text/psajs'> func(); </script>"
             "</head><body>Hello, world!"
             "</body><body><script type='text/psajs'> func2(); "
             "</script>",
             kDeferJsCodeNonGStatic, "</body></html>"));
}

TEST_F(JsDeferDisabledFilterTest, DeferScriptOptimized) {
  InitJsDeferDisabledFilter(false);
  Parse("optimized",
        "<body><script type='text/psajs' src='foo.js'></script></body>");
  EXPECT_NE(GoogleString::npos, output_buffer_.find("js_defer.0.js"))
      << "js_defer.js should have been included";
}

TEST_F(JsDeferDisabledFilterTest, DeferScriptDebug) {
  InitJsDeferDisabledFilter(true);
  Parse("optimized",
        "<head></head><body><script type='text/psajs' src='foo.js'>"
        "</script></body>");
  EXPECT_NE(GoogleString::npos, output_buffer_.find("js_defer_debug.0.js"))
      << "js_defer_debug.js should have been included";
}

TEST_F(JsDeferDisabledFilterTest, CspForbidsInlineScript) {
  // Under a script-src policy without 'unsafe-inline' the deferJs runtime
  // (which re-executes deferred scripts via inline JS) would be blocked by
  // the browser, so the filter must not add its bootstrap script.
  InitJsDeferDisabledFilter(false);
  ValidateNoChanges("csp_no_inline",
                    "<html><head>"
                    "<meta http-equiv=\"Content-Security-Policy\" "
                    "content=\"script-src *;\">"
                    "<script type='text/psajs' src='a.js'></script>"
                    "</head><body>Hello, world!</body></html>");
}

TEST_F(JsDeferDisabledFilterTest, CspAllowsInlineScript) {
  // With 'unsafe-inline' permitted the filter behaves as usual.
  InitJsDeferDisabledFilter(false);
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-inline';\">";
  ValidateExpected(
      "csp_unsafe_inline",
      StrCat("<html><head>", kCsp,
             "<script type='text/psajs' src='a.js'></script>"
             "</head><body>Hello, world!</body></html>"),
      StrCat("<html><head>", kCsp,
             "<script type='text/psajs' src='a.js'></script>"
             "</head><body>Hello, world!",
             kDeferJsCodeNonGStatic, "</body></html>"));
}

TEST_F(JsDeferDisabledFilterTest, InvalidUserAgent) {
  InitJsDeferDisabledFilter(false);
  SetCurrentUserAgent("BlackListUserAgent");
  const char script[] =
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body>";

  ValidateNoChanges("defer_script", script);
}

// The decision record for #558: Googlebot loses defer_javascript, deliberately.
// kDeferJSAllowlist in user_agent_matcher.cc still names *Googlebot* -- that
// entry dates from 2013 and its comment read "Do allow googlebot, since we run
// defer js for modern browsers." That stance is reversed here: the !IsBot() term
// in DeviceProperties::SupportsJsDefer overrides the allowlist, so a crawler
// receives the page exactly as authored -- real type="text/javascript", real
// src, no injected deferral runtime -- rather than a psajs rewrite it would have
// to re-execute serially. Deliberately parallel to
// LazyloadImagesFilterTest.LazyloadDisabledForGooglebot, which has shipped the
// same behaviour for the sibling filter for years.
TEST_F(JsDeferDisabledFilterTest, DeferDisabledForGooglebot) {
  InitJsDeferDisabledFilter(false);
  SetCurrentUserAgent(UserAgentMatcherTestBase::kGooglebotUserAgent);
  const char script[] =
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body>";

  // No js_defer.js runtime is appended: the filter did not apply at all.
  ValidateNoChanges("googlebot_useragent", script);
}

TEST_F(JsDeferDisabledFilterTest, AllowMobileUserAgent) {
  InitJsDeferDisabledFilter(false);
  SetCurrentUserAgent(UserAgentMatcherTestBase::kIPhone4Safari);
  const char script[] =
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body>";

  GoogleString expected = StrCat(
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script></head><body>"
      "Hello, world!",
      kDeferJsCodeNonGStatic, "</body>");

  ValidateExpected("defer_script", script, expected);
}

TEST_F(JsDeferDisabledFilterTest, DisAllowMobileUserAgent) {
  InitJsDeferDisabledFilter(false);
  options_->ClearSignatureForTesting();
  options_->set_enable_aggressive_rewriters_for_mobile(false);
  SetCurrentUserAgent(UserAgentMatcherTestBase::kIPhone4Safari);
  const char script[] =
      "<head>"
      "<script type='text/psajs' "
      "src='http://www.google.com/javascript/ajax_apis.js'></script>"
      "<script type='text/psajs'"
      "> func();</script>"
      "</head><body>Hello, world!</body>";

  ValidateNoChanges("defer_script", script);
}

TEST_F(JsDeferDisabledFilterTest, TestDeferJsUrlFromGStatic) {
  StaticAssetManager static_asset_manager("", server_context()->thread_system(),
                                          server_context()->hasher(),
                                          server_context()->message_handler());
  static_asset_manager.ServeAssetsFromGStatic(StaticAssetManager::kGStaticBase);
  static_asset_manager.SetGStaticHashForTest(StaticAssetEnum::DEFER_JS, "1");

  server_context()->set_static_asset_manager(&static_asset_manager);

  InitJsDeferDisabledFilter(false);
  ValidateExpected(
      "defer_script_url",
      "<html><body>Hello, world!</body><body>"
      "<script type='text/psajs'> func2(); </script></body></html>",
      "<html><body>Hello, world!"
      "</body><body><script type='text/psajs'> func2(); "
      "</script>"
      "<script type=\"text/javascript\" "
      "src=\"//www.gstatic.com/psa/static/1-js_defer.js\">"
      "</script></body></html>");
}

TEST_F(JsDeferDisabledFilterTest, TestDeferJsUrlFromNonGStatic) {
  InitJsDeferDisabledFilter(false);

  ValidateExpected(
      "defer_script_url",
      "<html><body>Hello, world!</body><body>"
      "<script type='text/psajs'> func2(); </script></body></html>",
      StrCat("<html><body>Hello, world!",
             "</body><body><script type='text/psajs'> func2(); "
             "</script>",
             kDeferJsCodeNonGStatic, "</body></html>"));
}

// An element left open at the end of the input has no end tag in the source.
// The deferral script added at the end of <body> follows it, so its end tag is
// written first; browsers would otherwise parse the script as part of it.
TEST_F(JsDeferDisabledFilterTest, EndTagsOmittedAtEndOfInput) {
  InitJsDeferDisabledFilter(false);
  ValidateExpected("unclosed_template", "<html><body>Hello<template>x",
                   StrCat("<html><body>Hello<template>x</template>",
                          kDeferJsCodeNonGStatic));
  ValidateExpected("unclosed_template_div", "<html><body>Hello<template><div>x",
                   StrCat("<html><body>Hello<template><div>x</div></template>",
                          kDeferJsCodeNonGStatic));
  ValidateExpected("unclosed_textarea", "<html><body>Hello<textarea>a<p>b",
                   StrCat("<html><body>Hello<textarea>a<p>b</textarea>",
                          kDeferJsCodeNonGStatic));
}

// A flush after <body>: the end tags are still written before the script.
TEST_F(JsDeferDisabledFilterTest, EndTagsOmittedAtEndOfInputAfterFlush) {
  InitJsDeferDisabledFilter(false);
  SetupWriter();
  SetDriverRequestHeaders();
  html_parse()->StartParse("http://test.com/flush.html");
  html_parse()->ParseText("<html><body>Hello");
  html_parse()->Flush();
  html_parse()->ParseText("<template><div>x");
  html_parse()->FinishParse();
  EXPECT_EQ(StrCat("<html><body>Hello<template><div>x</div></template>",
                   kDeferJsCodeNonGStatic),
            output_buffer_);
}

// Past the parse limit the rest of the page is passed through as text, with
// the real end tags of the elements still open in it. No end tags are added
// for them: the text is written as it came in, and the defer script follows
// it.
TEST_F(JsDeferDisabledFilterTest, PassedThroughTailGetsNoEndTags) {
  InitJsDeferDisabledFilter(false);
  SetupWriter();
  SetDriverRequestHeaders();
  const GoogleString head =
      StrCat("<html><body>Hello<p>", GoogleString(64, 'x'));
  const GoogleString tail =
      StrCat(GoogleString(16, 'y'), "</p><p>after</p></body></html>");
  html_parse()->StartParse("http://test.com/pass_through.html");
  rewrite_driver()->set_pass_through_after(head.size() - 10);
  html_parse()->ParseText(StrCat(head, tail));
  html_parse()->FinishParse();
  EXPECT_TRUE(rewrite_driver()->passing_through());
  EXPECT_EQ(StrCat(head, tail, kDeferJsCodeNonGStatic), output_buffer_);
}

}  // namespace net_instaweb

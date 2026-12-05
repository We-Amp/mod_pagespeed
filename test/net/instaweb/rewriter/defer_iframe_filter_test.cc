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

#include "net/instaweb/rewriter/public/defer_iframe_filter.h"

#include "net/instaweb/rewriter/public/lazyload_images_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

class DeferIframeFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    // RewriteTestBase sends an empty user agent, which BotChecker classifies as
    // a bot, and DeviceProperties::SupportsJsDefer withholds the whole
    // defer_javascript family from bots. Speak as a browser, exactly as
    // LazyloadImagesFilterTest::SetUp does for the same reason.
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
    SetHtmlMimetype();  // Prevent insertion of CDATA tags to static JS.
    rewrite_driver_->AddOwnedPostRenderFilter(
        new DeferIframeFilter(rewrite_driver_));
  }

  GoogleString GeneratePagespeedIframeTag(const StringPiece& src) {
    return StrCat("<pagespeed_iframe src=\"", src,
                  "\">"
                  "<script type=\"text/javascript\">"
                  "\nif(window.pagespeed){if(pagespeed.deferIframe){"
                  "pagespeed.deferIframe.convertToIframe();}}"
                  "</script></pagespeed_iframe>");
  }
};

TEST_F(DeferIframeFilterTest, TestDeferIframe) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<iframe src=\"http://test.com/1.html\"></iframe>"
      "</body>";
  GoogleString output_html =
      StrCat("<head></head><body><script type=\"text/javascript\">",
             defer_iframe_js_code, "pagespeed.deferIframeInit();</script>",
             GeneratePagespeedIframeTag("http://test.com/1.html"), "</body>");
  ValidateExpected("defer_iframe", input_html, output_html);
}

// A deferred iframe does not keep its content.
TEST_F(DeferIframeFilterTest, RenamedIframeDropsItsContent) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<iframe src=\"http://test.com/1.html\">"
      "<script>var a = 1;</script><img src=\"a.jpg\">"
      "</iframe>"
      "<iframe src=\"http://test.com/2.html\">No iframes.</iframe>"
      "</body>";
  GoogleString output_html =
      StrCat("<head></head><body><script type=\"text/javascript\">",
             defer_iframe_js_code, "pagespeed.deferIframeInit();</script>",
             GeneratePagespeedIframeTag("http://test.com/1.html"),
             GeneratePagespeedIframeTag("http://test.com/2.html"), "</body>");
  ValidateExpected("defer_iframe_content", input_html, output_html);
}

// Also for an unclosed iframe whose content arrives after a flush.
TEST_F(DeferIframeFilterTest, UnclosedRenamedIframeDropsItsContent) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<body><iframe src=\"http://test.com/1.html\">");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("<script>var a = 1;</script></body>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      StrCat("<body><script type=\"text/javascript\">", defer_iframe_js_code,
             "pagespeed.deferIframeInit();</script>"
             "<pagespeed_iframe src=\"http://test.com/1.html\">"
             "<script type=\"text/javascript\">",
             DeferIframeFilter::kDeferIframeIframeJs, "</script>"),
      output_buffer_);
}

// An iframe written as "<iframe .../>" on an HTML page stays open, as in a
// browser, and is deferred without its content.
TEST_F(DeferIframeFilterTest, SelfClosedIframeInHtmlDropsItsContent) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<iframe src=\"http://test.com/1.html\"/>"
      "<img src=\"a.jpg\">"
      "</iframe>"
      "</body>";
  GoogleString output_html =
      StrCat("<head></head><body><script type=\"text/javascript\">",
             defer_iframe_js_code,
             "pagespeed.deferIframeInit();</script>"
             "<pagespeed_iframe src=\"http://test.com/1.html\"/>"
             "<script type=\"text/javascript\">",
             DeferIframeFilter::kDeferIframeIframeJs,
             "</script></pagespeed_iframe></body>");
  ValidateExpected("defer_iframe_self_closed", input_html, output_html);
}

// An iframe that is not deferred keeps its content unchanged.
TEST_F(DeferIframeFilterTest, IframeInTextElementKeepsItsContent) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    SCOPED_TRACE(tag);
    ValidateNoChanges(
        StrCat("defer_iframe_text_content_", tag),
        StrCat("<head></head><body><", tag,
               "><iframe src=\"http://test.com/1.html\">No iframes.</", tag,
               "><b title=\"x\"></iframe></", tag, "></body>"));
  }
}

TEST_F(DeferIframeFilterTest, CspForbidsInlineScript) {
  // Under a script-src policy without 'unsafe-inline' the browser would
  // block the inline iframe-swap scripts, so the iframe must be left
  // untouched.
  GoogleString input_html =
      "<head>"
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src *;\">"
      "</head>"
      "<body>"
      "<iframe src=\"http://test.com/1.html\"></iframe>"
      "</body>";
  ValidateExpected("defer_iframe_csp_no_inline", input_html, input_html);
}

TEST_F(DeferIframeFilterTest, CspAllowsInlineScript) {
  // With 'unsafe-inline' permitted the filter behaves as usual.
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-inline';\">";
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  GoogleString input_html =
      StrCat("<head>", kCsp,
             "</head>"
             "<body>"
             "<iframe src=\"http://test.com/1.html\"></iframe>"
             "</body>");
  GoogleString output_html =
      StrCat("<head>", kCsp, "</head><body><script type=\"text/javascript\">",
             defer_iframe_js_code, "pagespeed.deferIframeInit();</script>",
             GeneratePagespeedIframeTag("http://test.com/1.html"), "</body>");
  ValidateExpected("defer_iframe_csp_unsafe_inline", input_html, output_html);
}

TEST_F(DeferIframeFilterTest, TestNoIframePresent) {
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<img src=\"http://test.com/1.jpeg\"/>"
      "</body>";
  ValidateExpected("defer_iframe", input_html, input_html);
}

TEST_F(DeferIframeFilterTest, TestIframeInNoscript) {
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<noscript>"
      "<iframe src=\"http://test.com/1.html\"></iframe>"
      "</noscript>"
      "</body>";
  ValidateExpected("defer_iframe", input_html, input_html);
}

// Browsers read the content of <noembed> and <noframes> as text, like that
// of <noscript> when scripts run: an iframe there is left alone and the
// runtime script is not inserted there; a later iframe outside still gets
// both.
TEST_F(DeferIframeFilterTest, TestIframeInTextElements) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    SCOPED_TRACE(tag);
    const GoogleString text =
        StrCat("<", tag, "><iframe src=\"http://test.com/1.html\"></iframe></",
               tag, ">");
    ValidateExpected(
        StrCat("defer_iframe_text_", tag),
        StrCat("<head></head><body>", text,
               "<iframe src=\"http://test.com/2.html\"></iframe>"
               "</body>"),
        StrCat("<head></head><body>", text, "<script type=\"text/javascript\">",
               defer_iframe_js_code, "pagespeed.deferIframeInit();</script>",
               GeneratePagespeedIframeTag("http://test.com/2.html"),
               "</body>"));
  }
}

TEST_F(DeferIframeFilterTest, TestMultipleIframePresent) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  GoogleString input_html =
      "<head></head>"
      "<body>"
      "<iframe src=\"http://test.com/1.html\"></iframe>"
      "<iframe src=\"http://test.com/2.html\"></iframe>"
      "</body>";
  GoogleString output_html =
      StrCat("<head></head><body><script type=\"text/javascript\">",
             defer_iframe_js_code, "pagespeed.deferIframeInit();</script>",
             GeneratePagespeedIframeTag("http://test.com/1.html"),
             GeneratePagespeedIframeTag("http://test.com/2.html"), "</body>");
  ValidateExpected("defer_iframe", input_html, output_html);
}

// Class oracle: an emitted inline script that calls into the support script
// from a separate <script> element must first check that the support script
// ran, so a page where it is blocked or fails to load logs no ReferenceError.
// The browser test missing_support_script_test.mjs keeps a copy of each text.
TEST(InlineScriptGuardTest, SeparateScriptsAreGuarded) {
  const struct {
    const char* name;
    const char* code;
    const char* expected;
  } kScripts[] = {
      {"DeferIframeFilter::kDeferIframeIframeJs",
       DeferIframeFilter::kDeferIframeIframeJs,
       "\nif(window.pagespeed){if(pagespeed.deferIframe){"
       "pagespeed.deferIframe.convertToIframe();}}"},
      {"LazyloadImagesFilter::kLoadAllImages",
       LazyloadImagesFilter::kLoadAllImages,
       "if(window.pagespeed){if(pagespeed.lazyLoadImages){"
       "pagespeed.lazyLoadImages.loadAllImages();}}"},
      {"LazyloadImagesFilter::kOverrideAttributeFunctions",
       LazyloadImagesFilter::kOverrideAttributeFunctions,
       "if(window.pagespeed){if(pagespeed.lazyLoadImages){"
       "pagespeed.lazyLoadImages.overrideAttributeFunctions();}}"},
  };
  for (const auto& script : kScripts) {
    SCOPED_TRACE(script.name);
    EXPECT_STREQ(script.expected, script.code);
    GoogleString code(script.code);
    // The first statement is the check; the call is inside it.
    size_t start = code.find_first_not_of('\n');
    EXPECT_EQ(start, code.find("if(window.pagespeed){if(pagespeed.")) << code;
    // Emitted as raw script text (no CDATA), so it must stay XML-safe for
    // pages served as XHTML.
    EXPECT_EQ(GoogleString::npos, code.find_first_of("<>\"'&")) << code;
  }
}

// An iframe inside a <template> is left as it is: the conversion runtime
// looks only in the main document. The first iframe being inside a template
// does not put the runtime script there.
TEST_F(DeferIframeFilterTest, TestIframeInTemplate) {
  StringPiece defer_iframe_js_code =
      server_context()->static_asset_manager()->GetAsset(
          StaticAssetEnum::DEFER_IFRAME, options());
  const char kTemplates[] =
      "<template><iframe src=\"http://test.com/1.html\"></iframe></template>"
      "<my-card><template shadowrootmode=\"open\">"
      "<iframe src=\"http://test.com/2.html\"></iframe>"
      "</template></my-card>";
  GoogleString input_html =
      StrCat("<head></head><body>", kTemplates,
             "<iframe src=\"http://test.com/3.html\"></iframe>"
             "</body>");
  GoogleString output_html =
      StrCat("<head></head><body>", kTemplates,
             "<script type=\"text/javascript\">", defer_iframe_js_code,
             "pagespeed.deferIframeInit();</script>",
             GeneratePagespeedIframeTag("http://test.com/3.html"), "</body>");
  ValidateExpected("defer_iframe_template", input_html, output_html);
}

// The template check holds across a flush between the <template> start and
// its iframe.
TEST_F(DeferIframeFilterTest, TestIframeInTemplateAcrossFlush) {
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<body><template shadowrootmode=\"open\">");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<iframe src=\"http://test.com/1.html\"></iframe></template></body>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      "<body><template shadowrootmode=\"open\">"
      "<iframe src=\"http://test.com/1.html\"></iframe></template></body>",
      output_buffer_);
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/support_noscript_filter.h"

#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

const char kChromeUserAgent[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.4 (KHTML, like Gecko) "
    "Chrome/22.0.1229.64 Safari/537.4";
const char kUnsupportedUserAgent[] = "Unsupported";
// Supports native loading="lazy"; auto mode picks native mode for it.
const char kChrome120UserAgent[] =
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/120.0.0.0 Safari/537.36";

class SupportNoscriptFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    options()->EnableFilter(RewriteOptions::kDelayImages);
    SetResponseWithDefaultHeaders("http://test.com/1.jpeg", kContentTypeJpeg,
                                  "bogusimage but it is not parsed",
                                  100 /* sec */);
    SetResponseWithDefaultHeaders("http://test.com/2.jpeg", kContentTypeJpeg,
                                  "bogusimage but it is not parsed",
                                  100 /* sec */);
  }
};

TEST_F(SupportNoscriptFilterTest, TestNoscript) {
  GoogleString input_html =
      "<head></head><body>"
      "<img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head></head><body>"
      "<noscript><meta HTTP-EQUIV=\"refresh\" content=\"0;url="
      "'http://test.com/support_noscript&#39;%22.html?PageSpeed=noscript'\" "
      "/><style><!--table,div,span,font,p{display:none} --></style>"
      "<div style=\"display:block\">Please click <a href="
      "\"http://test.com/support_noscript&#39;%22.html?PageSpeed=noscript\">"
      "here</a> if you are not redirected within a few seconds.</div>"
      "</noscript><img src=\"http://test.com/1.jpeg\"/></body>";
  SetCurrentUserAgent(kChromeUserAgent);
  ValidateExpected("support_noscript'\"", input_html, output_html);
}

TEST_F(SupportNoscriptFilterTest, TestNoscriptMultipleBodies) {
  GoogleString input_html =
      "<head></head><body>"
      "<img src=\"http://test.com/1.jpeg\"/></body>"
      "<body><img src=\"http://test.com/2.jpeg\"/></body>";
  GoogleString output_html =
      "<head></head><body>"
      "<noscript><meta HTTP-EQUIV=\"refresh\" content=\"0;"
      "url='http://test.com/support_noscript.html?PageSpeed=noscript'\" />"
      "<style><!--table,div,span,font,p{display:none} --></style>"
      "<div style=\"display:block\">Please click "
      "<a href=\"http://test.com/support_noscript.html?PageSpeed=noscript\">"
      "here</a> if you are not redirected within a few seconds.</div>"
      "</noscript><img src=\"http://test.com/1.jpeg\"/></body>"
      "<body><img src=\"http://test.com/2.jpeg\"/></body>";
  SetCurrentUserAgent(kChromeUserAgent);
  ValidateExpected("support_noscript", input_html, output_html);
}

TEST_F(SupportNoscriptFilterTest, TestNoBody) {
  GoogleString input_html = "<head></head>";
  SetCurrentUserAgent(kChromeUserAgent);
  ValidateExpected("support_noscript", input_html, input_html);
}

TEST_F(SupportNoscriptFilterTest, TestUnsupportedUserAgent) {
  GoogleString input_html =
      "<head></head><body>"
      "<img src=\"http://test.com/1.jpeg\"/></body>";
  SetCurrentUserAgent(kUnsupportedUserAgent);
  ValidateExpected("support_noscript", input_html, input_html);
}

// A <body> inside a <template> is not the page's body: the redirect goes into
// the page's own <body>, and the template is left as it is.
TEST_F(SupportNoscriptFilterTest, TestTemplateBody) {
  const char kTemplates[] =
      "<template><body><p>t</p></body></template>"
      "<my-card><template shadowrootmode=\"open\"><body><p>s</p></body>"
      "</template></my-card>";
  GoogleString input_html =
      StrCat("<head></head>", kTemplates,
             "<body><img src=\"http://test.com/1.jpeg\"/></body>");
  GoogleString output_html = StrCat(
      "<head></head>", kTemplates,
      "<body>"
      "<noscript><meta HTTP-EQUIV=\"refresh\" content=\"0;"
      "url='http://test.com/support_noscript.html?PageSpeed=noscript'\" />"
      "<style><!--table,div,span,font,p{display:none} --></style>"
      "<div style=\"display:block\">Please click "
      "<a href=\"http://test.com/support_noscript.html?PageSpeed=noscript\">"
      "here</a> if you are not redirected within a few seconds.</div>"
      "</noscript><img src=\"http://test.com/1.jpeg\"/></body>");
  SetCurrentUserAgent(kChromeUserAgent);
  ValidateExpected("support_noscript", input_html, output_html);
}

// A <body> inside a noscript, noembed or noframes element is not the page's
// body either: the redirect goes into the page's own <body>, and the content
// of that element is left as it is.
TEST_F(SupportNoscriptFilterTest, TestBodyInsideSometimesLiteralElement) {
  for (const char* name : {"noscript", "noembed", "noframes"}) {
    GoogleString literal =
        StrCat("<", name, "><body><p>t</p></body></", name, ">");
    GoogleString input_html =
        StrCat("<head></head>", literal,
               "<body><img src=\"http://test.com/1.jpeg\"/></body>");
    GoogleString output_html = StrCat(
        "<head></head>", literal,
        "<body>"
        "<noscript><meta HTTP-EQUIV=\"refresh\" content=\"0;"
        "url='http://test.com/support_noscript.html?PageSpeed=noscript'\" />"
        "<style><!--table,div,span,font,p{display:none} --></style>"
        "<div style=\"display:block\">Please click "
        "<a href=\"http://test.com/support_noscript.html?PageSpeed=noscript\">"
        "here</a> if you are not redirected within a few seconds.</div>"
        "</noscript><img src=\"http://test.com/1.jpeg\"/></body>");
    SetCurrentUserAgent(kChromeUserAgent);
    ValidateExpected("support_noscript", input_html, output_html);
  }
}

// A page whose only <body> is inside a template gets no redirect, as a page
// without a body does.
TEST_F(SupportNoscriptFilterTest, TestOnlyTemplateBody) {
  GoogleString input_html =
      "<head></head><template shadowrootmode=\"open\"><body>"
      "<img src=\"http://test.com/1.jpeg\"/></body></template>";
  SetCurrentUserAgent(kChromeUserAgent);
  ValidateExpected("support_noscript", input_html, input_html);
}

// The template check holds across a flush between the <template> start and
// its <body>.
TEST_F(SupportNoscriptFilterTest, TestTemplateBodyAcrossFlush) {
  SetCurrentUserAgent(kChromeUserAgent);
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "support_noscript.html"));
  rewrite_driver()->ParseText("<head></head><template>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<body><p>t</p></body></template>"
      "<body><img src=\"http://test.com/1.jpeg\"/></body>");
  rewrite_driver()->FinishParse();
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find("<head></head><template><body><p>t</p></body>"
                                "</template><body><noscript>"))
      << output_buffer_;
}

// Native lazy loading needs no script, so with only lazyload_images enabled
// the redirect to ?PageSpeed=noscript is not added for a browser that gets
// native mode, but is for one that gets the script mode.
class SupportNoscriptLazyloadTest : public RewriteTestBase {
 protected:
  // Not derived from SupportNoscriptFilterTest: that fixture enables
  // delay_images, and a filter cannot be enabled again once disabled, so
  // lazyload_images has to start out alone.
  void SetUp() override {
    RewriteTestBase::SetUp();
    options()->EnableFilter(RewriteOptions::kLazyloadImages);
    SetResponseWithDefaultHeaders("http://test.com/1.jpeg", kContentTypeJpeg,
                                  "bogusimage but it is not parsed",
                                  100 /* sec */);
  }

  // True if the rewritten page carries the noscript redirect.
  bool HasNoscriptRedirect(const char* user_agent) {
    SetCurrentUserAgent(user_agent);
    SetDriverRequestHeaders();
    SetupWriter();
    rewrite_driver()->StartParse(StrCat(kTestDomain, "support_noscript.html"));
    rewrite_driver()->ParseText(
        "<head></head><body><img src=\"http://test.com/1.jpeg\"/></body>");
    rewrite_driver()->FinishParse();
    return output_buffer_.find("?PageSpeed=noscript") != GoogleString::npos;
  }
};

TEST_F(SupportNoscriptLazyloadTest, NativeModeAddsNoNoscript) {
  EXPECT_FALSE(HasNoscriptRedirect(kChrome120UserAgent)) << output_buffer_;
  // Native mode injects no lazy-load script either.
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("lazyLoad"))
      << output_buffer_;
}

TEST_F(SupportNoscriptLazyloadTest, ExplicitNativeModeAddsNoNoscript) {
  options()->set_lazyload_images_mode(
      RewriteOptions::kLazyloadImagesModeNative);
  EXPECT_FALSE(HasNoscriptRedirect(kChromeUserAgent)) << output_buffer_;
}

TEST_F(SupportNoscriptLazyloadTest, ScriptModeUserAgentAddsNoscript) {
  EXPECT_TRUE(HasNoscriptRedirect(kChromeUserAgent)) << output_buffer_;
}

TEST_F(SupportNoscriptLazyloadTest, ExplicitJsModeAddsNoscript) {
  options()->set_lazyload_images_mode(RewriteOptions::kLazyloadImagesModeJs);
  EXPECT_TRUE(HasNoscriptRedirect(kChrome120UserAgent)) << output_buffer_;
}

// Another filter that needs script keeps the redirect, native lazyload or not.
TEST_F(SupportNoscriptLazyloadTest, OtherScriptFilterKeepsNoscript) {
  options()->EnableFilter(RewriteOptions::kDelayImages);
  EXPECT_TRUE(HasNoscriptRedirect(kChrome120UserAgent)) << output_buffer_;
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/handle_noscript_redirect_filter.h"

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

class HandleNoscriptRedirectFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    options()->EnableFilter(RewriteOptions::kHandleNoscriptRedirect);
    RewriteTestBase::SetUp();
    rewrite_driver()->AddFilters();
  }
};

TEST_F(HandleNoscriptRedirectFilterTest, TestOneHead) {
  GoogleString input_html =
      "<head></head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head><link rel=\"canonical\" href=\"http://test.com/one_head.html\"/>"
      "</head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateExpected("one_head", input_html, output_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestMultipleHeads) {
  GoogleString input_html =
      "<head></head><head></head>"
      "<body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head>"
      "<link rel=\"canonical\" href=\"http://test.com/multiple_heads.html\"/>"
      "</head><head></head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateExpected("multiple_heads", input_html, output_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestNoHead) {
  GoogleString input_html =
      "<body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head><link rel=\"canonical\" href=\"http://test.com/no_head.html\"/>"
      "</head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateExpected("no_head", input_html, output_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestOneHeadCanonical) {
  GoogleString input_html =
      "<head><link rel=\"canonical\" href=\"http://test.com/foo.html\"></head>"
      "<body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateNoChanges("one_head_canonical", input_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestTwoHeadCanonical) {
  GoogleString input_html =
      "<head></head>"
      "<head><link rel=\"canonical\" href=\"http://test.com/foo.html\"/>"
      "</head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head><link rel=\"canonical\" "
      "href=\"http://test.com/two_head_canonical.html\"/></head>"
      "<head><link rel=\"canonical\" href=\"http://test.com/foo.html\"/></head>"
      "<body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateExpected("two_head_canonical", input_html, output_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestCanonicalUrlHtmlEscaped) {
  // Regression: the request URL is HTML-escaped before it is formatted into
  // the inserted canonical href, matching SupportNoscriptFilter. A '&' in the
  // path survives URL normalization (unlike '<' or '"', which get
  // percent-encoded), so it reaches the formatter verbatim and must be emitted
  // as "&amp;", not a raw "&".
  GoogleString input_html =
      "<head></head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head><link rel=\"canonical\" href=\"http://test.com/a&amp;b.html\"/>"
      "</head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateExpectedUrl("http://test.com/a&b.html", input_html, output_html);
}

TEST_F(HandleNoscriptRedirectFilterTest, TestTwoLinksInHead) {
  GoogleString input_html =
      "<head><link rel=\"canonical\" href=\"http://test.com/foo.html\">"
      "<link href=special.css rel=stylesheet type=text/css/></head>"
      "<body><img src=\"http://test.com/1.jpeg\"/></body>";
  ValidateNoChanges("two_links_in_head", input_html);
}

// A <head> inside a <template> is not the page's head: the canonical link goes
// into the page's own <head>, and the template is left as it is. A template's
// <head> inside the page's <head> ends first.
TEST_F(HandleNoscriptRedirectFilterTest, TestTemplateHead) {
  const char kTemplates[] =
      "<template><head></head></template>"
      "<template shadowrootmode=\"open\"><head></head></template>";
  GoogleString input_html =
      StrCat("<head>", kTemplates,
             "</head><body><img src=\"http://test.com/1.jpeg\"/></body>");
  GoogleString output_html = StrCat(
      "<head>", kTemplates,
      "<link rel=\"canonical\" href=\"http://test.com/template_head.html\"/>"
      "</head><body><img src=\"http://test.com/1.jpeg\"/></body>");
  ValidateExpected("template_head", input_html, output_html);
}

// A canonical link inside a template is not the page's, so the page still
// gets one.
TEST_F(HandleNoscriptRedirectFilterTest, TestCanonicalInsideTemplate) {
  const char kTemplate[] =
      "<template shadowrootmode=\"open\">"
      "<link rel=\"canonical\" href=\"http://test.com/foo.html\"></template>";
  GoogleString input_html = StrCat("<head>", kTemplate, "</head><body></body>");
  GoogleString output_html =
      StrCat("<head>", kTemplate,
             "<link rel=\"canonical\" "
             "href=\"http://test.com/canonical_inside_template.html\"/>"
             "</head><body></body>");
  ValidateExpected("canonical_inside_template", input_html, output_html);
}

// The template check holds across a flush between the <template> start and
// its <head>.
TEST_F(HandleNoscriptRedirectFilterTest, TestTemplateHeadAcrossFlush) {
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "flush.html"));
  rewrite_driver()->ParseText("<head><template>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("<head></head></template></head><body></body>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      "<head><template><head></head></template>"
      "<link rel=\"canonical\" href=\"http://test.com/flush.html\"/>"
      "</head><body></body>",
      output_buffer_);
}

// Combination fixture: the inserted canonical <link> is a real element, so it
// is visible to downstream attribute-level filters added after this filter
// (HtmlAttributeQuoteRemoval is added last, for maximum effect).
class HandleNoscriptRedirectRemoveQuotesTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    options()->EnableFilter(RewriteOptions::kHandleNoscriptRedirect);
    options()->EnableFilter(RewriteOptions::kRemoveQuotes);
    RewriteTestBase::SetUp();
    rewrite_driver()->AddFilters();
  }
};

TEST_F(HandleNoscriptRedirectRemoveQuotesTest, TestCanonicalLinkQuotesRemoved) {
  // kRemoveQuotes strips the quote-safe rel/href quotes from the inserted link
  // (URL characters including '/' are in the unquoted allow-set), and
  // HtmlWriterFilter emits a guard space before "/>" because the trailing
  // attribute is now unquoted. The pre-existing <img> is unquoted likewise.
  GoogleString input_html =
      "<head></head><body><img src=\"http://test.com/1.jpeg\"/></body>";
  GoogleString output_html =
      "<head><link rel=canonical href=http://test.com/remove_quotes.html />"
      "</head><body><img src=http://test.com/1.jpeg /></body>";
  ValidateExpected("remove_quotes", input_html, output_html);
}

}  // namespace net_instaweb

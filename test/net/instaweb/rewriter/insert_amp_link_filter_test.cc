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

#include "net/instaweb/rewriter/public/insert_amp_link_filter.h"

#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

const char kHtmlPrefix[] = "<html>\n<head>\n";
const char kNonAmpLink[] = "<link rel=stylesheet href=\"style.css\"/>\n";
const char kHtmlSuffix[] = "</head>\n<body><p>Hello world!</p></body>\n</html>";
// Default AMP pattern which changes the domain, inserts an extra '/amp',
// respects the trailing slash (if present) and includes the query.
const char kDefaultAmpPattern[] =
    "https://ampversion.com${path_no_trailing_slash}"
    "/amp${maybe_trailing_slash}${maybe_query}";

class InsertAmpLinkFilterTest : public RewriteTestBase {
 protected:
  InsertAmpLinkFilterTest() {}
  void SetUp() override { RewriteTestBase::SetUp(); }

  bool AddBody() const override { return false; }

  virtual void AddFilter(const GoogleString& pattern) {
    options()->set_amp_link_pattern(pattern);
    options()->EnableFilter(RewriteOptions::kInsertAmpLink);
  }
};

TEST_F(InsertAmpLinkFilterTest, DoNotAddAmpLinkIfAlreadyPresent) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a.html",
      StrCat(kHtmlPrefix, "<link rel=AMPHtml href=blah>", kHtmlSuffix),
      StrCat(kHtmlPrefix, "<link rel=AMPHtml href=blah>", kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, DoNotAddAmpLinkIfAlreadyPresentQuoted) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a.html",
      StrCat(kHtmlPrefix, "<link rel=\"AMPHtml\" href=blah>", kHtmlSuffix),
      StrCat(kHtmlPrefix, "<link rel=\"AMPHtml\" href=blah>", kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, AmpLinkAddedIfOtherLinkTypePresent) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a/b/", StrCat(kHtmlPrefix, kNonAmpLink, kHtmlSuffix),
      StrCat(kHtmlPrefix, kNonAmpLink,
             "<link rel=\"amphtml\" href=\"https://ampversion.com/a/b/amp/\">",
             kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, MultipleHeadTagsOnlyOneLinkTagAdded) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a?q=3",

      "<html><head></head><head></head></html>",

      "<html><head>"
      "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">"
      "</head><head></head></html>");
}

TEST_F(InsertAmpLinkFilterTest, NoAmpTagAddedIfNoHeadTag) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl("http://test.com/a?q=3", "<html><body></body></html>",
                      "<html><body></body></html>");
}

// A <head> inside a <template> is not the page's head: the link goes into
// the page's own <head>, and the template is left as it is.
TEST_F(InsertAmpLinkFilterTest, TemplateHeadBeforePageHead) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a?q=3",
      "<html><template><head></head></template>"
      "<my-card><template shadowrootmode=\"open\"><head></head></template>"
      "</my-card><head></head></html>",
      "<html><template><head></head></template>"
      "<my-card><template shadowrootmode=\"open\"><head></head></template>"
      "</my-card><head>"
      "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">"
      "</head></html>");
}

// A template's <head> ends before the page's <head> that holds it.
TEST_F(InsertAmpLinkFilterTest, TemplateHeadInsidePageHead) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a?q=3",
      "<html><head><template><head></head></template></head></html>",
      "<html><head><template><head></head></template>"
      "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">"
      "</head></html>");
}

// An amphtml link inside a template is not the page's, so the page still
// gets one.
TEST_F(InsertAmpLinkFilterTest, AmpLinkInsideTemplateNotCounted) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a?q=3",
      "<html><head><template shadowrootmode=\"open\">"
      "<link rel=amphtml href=blah></template></head></html>",
      "<html><head><template shadowrootmode=\"open\">"
      "<link rel=amphtml href=blah></template>"
      "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">"
      "</head></html>");
}

// A page whose only <head> is inside a template gets no link, as a page
// without a head does.
TEST_F(InsertAmpLinkFilterTest, OnlyTemplateHead) {
  AddFilter(kDefaultAmpPattern);
  ValidateNoChanges("only_template_head",
                    "<html><template><head></head></template>"
                    "<body></body></html>");
}

// The template check holds across a flush between the <template> start and
// its <head>.
TEST_F(InsertAmpLinkFilterTest, TemplateHeadAcrossFlush) {
  AddFilter(kDefaultAmpPattern);
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse("http://test.com/a?q=3");
  rewrite_driver()->ParseText("<html><template>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("<head></head></template><head></head></html>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      "<html><template><head></head></template><head>"
      "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">"
      "</head></html>",
      output_buffer_);
}

// Tests for badly formed patterns.

TEST_F(InsertAmpLinkFilterTest, NoClosingBrace) {
  AddFilter("${url");
  ValidateExpectedUrl(
      "http://test.com/a", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(kHtmlPrefix, "<link rel=\"amphtml\" href=\"${url\">",
             kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, UnknownPattern) {
  AddFilter("a${unknown_pattern}b");
  ValidateExpectedUrl(
      "http://test.com/a", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(kHtmlPrefix,
             "<link rel=\"amphtml\" href=\"a${unknown_pattern}b\">",
             kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, ClosingBraceWithoutOpeningBrace) {
  AddFilter("}${url}");
  ValidateExpectedUrl(
      "http://test.com/a", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(kHtmlPrefix, "<link rel=\"amphtml\" href=\"}http://test.com/a\">",
             kHtmlSuffix));
}

// Tests that the default pattern can produce URLs in the
// expected form (i.e. "insert an extra '/amp', but respect the trailing
// slash if present and include the query).

TEST_F(InsertAmpLinkFilterTest, DefaultTemplateUrlHasNoTrailingSlash) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a.html", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(
          kHtmlPrefix,
          "<link rel=\"amphtml\" href=\"https://ampversion.com/a.html/amp\">",
          kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, DefaultTemplateUrlHasTrailingSlash) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a/b/", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(kHtmlPrefix,
             "<link rel=\"amphtml\" href=\"https://ampversion.com/a/b/amp/\">",
             kHtmlSuffix));
}

TEST_F(InsertAmpLinkFilterTest, DefaultTemplateUrlHasQueryString) {
  AddFilter(kDefaultAmpPattern);
  ValidateExpectedUrl(
      "http://test.com/a?q=3", StrCat(kHtmlPrefix, kHtmlSuffix),
      StrCat(kHtmlPrefix,
             "<link rel=\"amphtml\" href=\"https://ampversion.com/a/amp?q=3\">",
             kHtmlSuffix));
}

}  // namespace net_instaweb

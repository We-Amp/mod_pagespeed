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

// Unit-test the css utilities.

#include "net/instaweb/rewriter/public/css_util.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <vector>

#include "base/logging.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_parse.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "third_party/css_parser/src/util/utf8/public/unicodetext.h"
#include "third_party/css_parser/src/webutil/css/media.h"
#include "third_party/css_parser/src/webutil/css/parser.h"
#include "third_party/css_parser/src/webutil/css/selector.h"

namespace net_instaweb {

namespace css_util {

class CssUtilTest : public testing::Test {
 protected:
  CssUtilTest() {}

  GoogleMessageHandler message_handler_;

 private:
  CssUtilTest(const CssUtilTest&) = delete;
  CssUtilTest& operator=(const CssUtilTest&) = delete;
};

TEST_F(CssUtilTest, TestGetDimensions) {
  HtmlParse html_parse(&message_handler_);
  HtmlElement* img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "height:50px;width:80px;border-width:0px;");

  std::unique_ptr<StyleExtractor> extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_EQ(kHasBothDimensions, extractor->state());
  EXPECT_EQ(80, extractor->width());
  EXPECT_EQ(50, extractor->height());

  html_parse.DeleteNode(img);
  img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle, "border-width:0px;");
  extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_EQ(kNoDimensions, extractor->state());
  EXPECT_EQ(kNoValue, extractor->width());
  EXPECT_EQ(kNoValue, extractor->height());

  html_parse.DeleteNode(img);
  img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "border-width:0px;width:80px;");

  extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_EQ(kHasWidthOnly, extractor->state());
  EXPECT_EQ(kNoValue, extractor->height());
  EXPECT_EQ(80, extractor->width());

  html_parse.DeleteNode(img);
  img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "border-width:0px;height:200px");
  extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_EQ(kHasHeightOnly, extractor->state());
  EXPECT_EQ(200, extractor->height());
  EXPECT_EQ(kNoValue, extractor->width());
  html_parse.DeleteNode(img);
}

TEST_F(CssUtilTest, TestAnyDimensions) {
  HtmlParse html_parse(&message_handler_);
  HtmlElement* img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "width:80px;border-width:0px;");
  std::unique_ptr<StyleExtractor> extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_TRUE(extractor->HasAnyDimensions());
  EXPECT_EQ(kHasWidthOnly, extractor->state());

  html_parse.DeleteNode(img);
  img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "border-width:0px;background-color:blue;");
  extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_FALSE(extractor->HasAnyDimensions());

  html_parse.DeleteNode(img);
  img = html_parse.NewElement(nullptr, HtmlName::kImg);
  html_parse.AddAttribute(img, HtmlName::kStyle,
                          "border-width:0px;width:30px;height:40px");
  extractor = std::make_unique<StyleExtractor>(img);
  EXPECT_TRUE(extractor->HasAnyDimensions());
}

TEST_F(CssUtilTest, VectorizeMediaAttribute) {
  const char kSimpleMedia[] = "screen";
  const char* kSimpleVector[] = {"screen"};
  StringVector simple_expected(kSimpleVector,
                               kSimpleVector + std::size(kSimpleVector));
  StringVector simple_actual;
  VectorizeMediaAttribute(kSimpleMedia, &simple_actual);
  EXPECT_TRUE(simple_expected == simple_actual);

  const char kUglyMessMedia[] = "screen,, ,printer , screen ";
  const char* kUglyMessVector[] = {"screen", "printer", "screen"};
  StringVector ugly_expected(kUglyMessVector,
                             kUglyMessVector + std::size(kUglyMessVector));
  StringVector ugly_actual;
  VectorizeMediaAttribute(kUglyMessMedia, &ugly_actual);
  EXPECT_TRUE(ugly_expected == ugly_actual);

  const char kAllSubsumesMedia[] = "screen,, ,printer , all ";
  StringVector subsumes_actual;
  VectorizeMediaAttribute(kAllSubsumesMedia, &subsumes_actual);
  EXPECT_TRUE(subsumes_actual.empty());
}

TEST_F(CssUtilTest, StringifyMediaVector) {
  const char kSimpleMedia[] = "screen";
  const char* kSimpleVector[] = {"screen"};
  StringVector simple_vector(kSimpleVector,
                             kSimpleVector + std::size(kSimpleVector));
  GoogleString simple_media = StringifyMediaVector(simple_vector);
  EXPECT_EQ(kSimpleMedia, simple_media);

  const char kMultipleMedia[] = "screen,printer,screen";
  const char* kMultipleVector[] = {"screen", "printer", "screen"};
  StringVector multiple_vector(kMultipleVector,
                               kMultipleVector + std::size(kMultipleVector));
  GoogleString multiple_media = StringifyMediaVector(multiple_vector);
  EXPECT_EQ(kMultipleMedia, multiple_media);

  StringVector all_vector;
  GoogleString all_media = StringifyMediaVector(all_vector);
  EXPECT_EQ(css_util::kAllMedia, all_media);
}

TEST_F(CssUtilTest, IsComplexMediaQuery) {
  Css::MediaQuery query;
  EXPECT_FALSE(css_util::IsComplexMediaQuery(query));

  query.set_media_type(UTF8ToUnicodeText("screen"));
  EXPECT_FALSE(css_util::IsComplexMediaQuery(query));

  query.set_qualifier(Css::MediaQuery::ONLY);
  EXPECT_TRUE(css_util::IsComplexMediaQuery(query));

  query.set_qualifier(Css::MediaQuery::NOT);
  EXPECT_TRUE(css_util::IsComplexMediaQuery(query));

  query.set_qualifier(Css::MediaQuery::NO_QUALIFIER);
  EXPECT_FALSE(css_util::IsComplexMediaQuery(query));

  query.add_expression(new Css::MediaExpression(UTF8ToUnicodeText("foo"),
                                                UTF8ToUnicodeText("bar")));
  EXPECT_TRUE(css_util::IsComplexMediaQuery(query));
}

// Helper function.
Css::MediaQuery* NewSimpleMedium(const StringPiece& media_type) {
  Css::MediaQuery* query = new Css::MediaQuery;
  query->set_media_type(
      UTF8ToUnicodeText(media_type.data(), media_type.size()));
  return query;
}

TEST_F(CssUtilTest, ConvertMediaQueriesToStringVector) {
  Css::MediaQueries queries;
  queries.push_back(NewSimpleMedium("screen"));
  queries.push_back(NewSimpleMedium(""));
  queries.push_back(NewSimpleMedium("  "));
  queries.push_back(NewSimpleMedium("printer"));
  queries.push_back(NewSimpleMedium("all"));

  const char* kExpectedVector[] = {"screen", "printer", "all"};
  StringVector expected_vector(kExpectedVector,
                               kExpectedVector + std::size(kExpectedVector));
  StringVector actual_vector;
  EXPECT_TRUE(ConvertMediaQueriesToStringVector(queries, &actual_vector));
  EXPECT_EQ(expected_vector, actual_vector);

  // Complex media queries are not converted.
  Css::MediaQuery* complex = new Css::MediaQuery;
  complex->set_qualifier(Css::MediaQuery::ONLY);
  complex->set_media_type(UTF8ToUnicodeText("screen"));
  queries.push_back(complex);
  EXPECT_FALSE(ConvertMediaQueriesToStringVector(queries, &actual_vector));
  EXPECT_TRUE(actual_vector.empty());
}

TEST_F(CssUtilTest, ConvertStringVectorToMediaQueries) {
  const char* kInputVector[] = {"screen", "",      " ",
                                "print ", " all ", "not braille and (color)"};
  StringVector input_vector(kInputVector,
                            kInputVector + std::size(kInputVector));
  Css::MediaQueries queries;
  ConvertStringVectorToMediaQueries(input_vector, &queries);

  ASSERT_EQ(4, queries.size());
  EXPECT_STREQ("screen", UnicodeTextToUTF8(queries[0]->media_type()));
  EXPECT_EQ(Css::MediaQuery::NO_QUALIFIER, queries[0]->qualifier());
  EXPECT_EQ(0, queries[0]->expressions().size());

  EXPECT_STREQ("print", UnicodeTextToUTF8(queries[1]->media_type()));
  EXPECT_EQ(Css::MediaQuery::NO_QUALIFIER, queries[1]->qualifier());
  EXPECT_EQ(0, queries[1]->expressions().size());

  EXPECT_STREQ("all", UnicodeTextToUTF8(queries[2]->media_type()));
  EXPECT_EQ(Css::MediaQuery::NO_QUALIFIER, queries[2]->qualifier());
  EXPECT_EQ(0, queries[2]->expressions().size());

  // NOTE: We do not parse media strings. Only assign them to media_type().
  EXPECT_STREQ("not braille and (color)",
               UnicodeTextToUTF8(queries[3]->media_type()));
  EXPECT_EQ(Css::MediaQuery::NO_QUALIFIER, queries[3]->qualifier());
  EXPECT_EQ(0, queries[3]->expressions().size());
}

TEST_F(CssUtilTest, ClearVectorIfContainsMediaAll) {
  const char* kInputVector[] = {"screen", "", " ", "print "};
  StringVector input_vector(kInputVector,
                            kInputVector + std::size(kInputVector));

  // 1. No 'all' in there.
  StringVector output_vector = input_vector;
  ClearVectorIfContainsMediaAll(&output_vector);
  EXPECT_TRUE(input_vector == output_vector);

  // 2. 'all' in there.
  output_vector = input_vector;
  output_vector.push_back(kAllMedia);
  ClearVectorIfContainsMediaAll(&output_vector);
  EXPECT_TRUE(output_vector.empty());
}

TEST_F(CssUtilTest, CanMediaAffectScreenTest) {
  EXPECT_TRUE(css_util::CanMediaAffectScreen(""));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("  \t\n "));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("  screen  "));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("all\n"));
  // Case insensitive, handles multiple (possibly junk) media types.
  EXPECT_TRUE(css_util::CanMediaAffectScreen("print, audio ,, ,sCrEeN"));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("not!?#?;valid,screen,@%*%@*"));
  // Some cases that fail.
  EXPECT_FALSE(css_util::CanMediaAffectScreen("print"));
  EXPECT_FALSE(css_util::CanMediaAffectScreen("not screen"));
  EXPECT_FALSE(css_util::CanMediaAffectScreen("print screen"));
  EXPECT_FALSE(css_util::CanMediaAffectScreen("not!?#?;valid"));
  // We must handle CSS3 media queries (http://www.w3.org/TR/css3-mediaqueries/)
  EXPECT_TRUE(css_util::CanMediaAffectScreen("not print"));
  // "not" negates the entire media query, so a negated query with a
  // condition is still true on screens where the condition fails.
  EXPECT_TRUE(css_util::CanMediaAffectScreen("not screen and (color)"));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("not all and (monochrome)"));
  EXPECT_TRUE(css_util::CanMediaAffectScreen(
      "only screen and (max-device-width: 480px) "));
  // "(parens)" are equivalent to "all and (parens)" -- thus screen-affecting.
  EXPECT_TRUE(css_util::CanMediaAffectScreen("(monochrome)"));
  EXPECT_TRUE(css_util::CanMediaAffectScreen("(print)"));
  EXPECT_FALSE(css_util::CanMediaAffectScreen("not (audio or print)"));
}

TEST_F(CssUtilTest, JsDetectableSelector) {
  // We set up a series of selectors, parse them permissively,
  // and check the result.
  const char kSelectors[] =
      "a, a:visited, p, :visited, p:visited a, p :visited a, p > :hover > a, "
      "hjf98a7o, img[src^=\"mod_pagespeed_examples/images\"]";
  const char* kExpected[] = {
      "a", "a",        "p",
      "",  "p a",      "p",
      "p", "hjf98a7o", "img[src^=\"mod_pagespeed_examples/images\"]"};
  Css::Parser parser(kSelectors);
  parser.set_preservation_mode(true);
  parser.set_quirks_mode(false);
  std::unique_ptr<const Css::Selectors> selectors(parser.ParseSelectors());
  EXPECT_EQ(Css::Parser::kNoError, parser.errors_seen_mask());
  CHECK(selectors.get() != nullptr);
  EXPECT_EQ(std::size(kExpected), selectors->size());
  for (size_t i = 0; i < selectors->size(); ++i) {
    EXPECT_EQ(kExpected[i], JsDetectableSelector(*(*selectors)[i]));
  }
}

TEST_F(CssUtilTest, EliminateElementsNotIn) {
  const char* kSmallVector[] = {"screen", "print", "alternate"};
  StringVector small_vector(kSmallVector,
                            kSmallVector + std::size(kSmallVector));
  std::sort(small_vector.begin(), small_vector.end());
  const char* kLargeVector[] = {"aural",   "visual", "screen",
                                "tactile", "print",  "olfactory"};
  StringVector large_vector(kLargeVector,
                            kLargeVector + std::size(kLargeVector));
  std::sort(large_vector.begin(), large_vector.end());
  const char* kIntersectVector[] = {"screen", "print"};
  StringVector intersect_vector(kIntersectVector,
                                kIntersectVector + std::size(kIntersectVector));
  std::sort(intersect_vector.begin(), intersect_vector.end());
  StringVector empty_vector;
  StringVector input_vector;

  // 1. empty + empty => empty
  EliminateElementsNotIn(&input_vector, empty_vector);
  EXPECT_TRUE(input_vector.empty());

  // 2. empty + non-empty => non-empty
  EliminateElementsNotIn(&input_vector, small_vector);
  EXPECT_TRUE(input_vector == small_vector);

  // 3. non-empty + empty => non-empty
  EliminateElementsNotIn(&input_vector, empty_vector);
  EXPECT_TRUE(input_vector == small_vector);

  // 4. non-empty + non-empty => items only in both
  input_vector = small_vector;
  EliminateElementsNotIn(&input_vector, large_vector);
  EXPECT_TRUE(input_vector == intersect_vector);
  input_vector = large_vector;
  EliminateElementsNotIn(&input_vector, small_vector);
  EXPECT_TRUE(input_vector == intersect_vector);
}

namespace {

// An element that counts how often it is moved, to show how the work of
// EliminateElementsNotIn grows.
struct CountedInt {
  CountedInt() = default;
  explicit CountedInt(int v) : value(v) {}
  CountedInt(const CountedInt&) = default;
  CountedInt& operator=(const CountedInt&) = default;
  CountedInt(CountedInt&& other) noexcept : value(other.value) { ++moves; }
  CountedInt& operator=(CountedInt&& other) noexcept {
    value = other.value;
    ++moves;
    return *this;
  }
  bool operator<(const CountedInt& o) const { return value < o.value; }
  bool operator==(const CountedInt& o) const { return value == o.value; }

  int value = 0;
  static int64 moves;
};

int64 CountedInt::moves = 0;

// The elements of `inner` that are in `outer`, by plain membership.
std::vector<int> ExpectedIntersection(const std::vector<int>& inner,
                                      const std::vector<int>& outer) {
  std::vector<int> result;
  size_t o = 0;
  for (int v : inner) {
    while (o < outer.size() && outer[o] < v) {
      ++o;
    }
    if (o < outer.size() && outer[o] == v) {
      result.push_back(v);
      ++o;
    }
  }
  return result;
}

}  // namespace

TEST_F(CssUtilTest, EliminateElementsNotInMixedPatterns) {
  const std::vector<std::vector<int>> inners = {
      {1}, {1, 2, 3, 4, 5, 6}, {2, 4, 6, 8}, {0, 1, 2, 9, 10}, {5, 5, 7, 7}};
  const std::vector<std::vector<int>> outers = {
      {1}, {2, 3, 4}, {1, 3, 5, 7, 9}, {6, 7, 8}, {5, 7}, {0, 10}};
  for (const auto& inner : inners) {
    for (const auto& outer : outers) {
      std::vector<int> actual = inner;
      EliminateElementsNotIn(&actual, outer);
      EXPECT_EQ(ExpectedIntersection(inner, outer), actual);
    }
  }
}

TEST_F(CssUtilTest, EliminateElementsNotInWorkIsLinear) {
  for (int n : {1000, 4000}) {
    std::vector<CountedInt> inner;
    std::vector<CountedInt> outer;
    for (int i = 0; i < n; ++i) {
      inner.emplace_back(i);
      if (i % 2 == 1) {
        outer.emplace_back(i);
      }
    }
    CountedInt::moves = 0;
    EliminateElementsNotIn(&inner, outer);
    ASSERT_EQ(static_cast<size_t>(n / 2), inner.size());
    EXPECT_EQ(1, inner[0].value);
    EXPECT_LE(CountedInt::moves, n) << "n=" << n;
  }
}

TEST(CssUtilLicenseCommentsTest, IsLicenseComment) {
  EXPECT_TRUE(IsLicenseComment("/*! x */"));
  EXPECT_TRUE(IsLicenseComment("/*!*/"));
  EXPECT_TRUE(IsLicenseComment("/* @license MIT */"));
  EXPECT_TRUE(IsLicenseComment("/* @preserve */"));
  EXPECT_FALSE(IsLicenseComment("/* plain */"));
  EXPECT_FALSE(IsLicenseComment("/** doc */"));
  EXPECT_FALSE(IsLicenseComment("/* ! not bang */"));
}

TEST(CssUtilLicenseCommentsTest, Extract) {
  StringVector comments;
  ExtractLicenseComments(
      "/*! a */ x { content: '/*! s */'; background: URL( q/*! u */.png ) }"
      " /* plain */ /* @license b */ y { content: \"\\\"/*! t */\" }"
      " /*! c */ /*! unterminated",
      &comments);
  ASSERT_EQ(3, comments.size());
  EXPECT_EQ("/*! a */", comments[0]);
  EXPECT_EQ("/* @license b */", comments[1]);
  EXPECT_EQ("/*! c */", comments[2]);
}

TEST(CssUtilLicenseCommentsTest, ExtractAfterUnusualText) {
  const char* const kBefore[] = {
      // Not a URL: a function whose name only ends in "url".
      "a{b:myurl(/*! x */)}",
      "a{b:my-url( /*! x */)}",
      "a{b:\xC3\xA9url(/*! x */)}",
      // A URL that is never closed.
      "a{b:url(c.png}/*! x */",
      "a{b:url(c.png}url(d.png /*! x */",
      // A string that ends at a line end.
      "a{b:'c\r}/*! x */",
      "a{b:'c\f}/*! x */",
      "a{b:'c\r\n}/*! x */",
      // An escaped line end does not end it.
      "a{b:'/*! no */\\\r\n/*! no */'}/*! x */",
      "a{b:'/*! no */\\\r/*! no */'}/*! x */",
  };
  for (const char* css : kBefore) {
    StringVector comments;
    ExtractLicenseComments(css, &comments);
    EXPECT_THAT(comments, ::testing::ElementsAre("/*! x */")) << css;
  }
  const char* const kUrls[] = {"a{b:url(/*! x */)}", "a{b:c,URL(/*! x */)}",
                               "a{b:\\url(/*! x */)}", "url(/*! x */)"};
  for (const char* css : kUrls) {
    StringVector comments;
    ExtractLicenseComments(css, &comments);
    EXPECT_THAT(comments, ::testing::IsEmpty()) << css;
  }
}

TEST(CssUtilLicenseCommentsTest, Insert) {
  StringVector comments;
  comments.push_back("/*! a */");
  comments.push_back("/*! b */");
  comments.push_back("/*! a */");

  GoogleString css("a{color:red}");
  InsertLicenseComments(comments, &css);
  EXPECT_EQ("/*! a */\n/*! b */\na{color:red}", css);

  // After a BOM and @charset, which must stay first.
  css = "\xEF\xBB\xBF@charset \"a;b\";a{color:red}";
  InsertLicenseComments(comments, &css);
  EXPECT_EQ("\xEF\xBB\xBF@charset \"a;b\";/*! a */\n/*! b */\na{color:red}",
            css);

  // Not added again if the output already holds it.
  css = "@media /*! a */ x{}";
  InsertLicenseComments(comments, &css);
  EXPECT_EQ("/*! b */\n@media /*! a */ x{}", css);

  // Text inside a string is not a comment that the output holds.
  css = "x{content:'/*! a */'}";
  InsertLicenseComments(comments, &css);
  EXPECT_EQ("/*! a */\n/*! b */\nx{content:'/*! a */'}", css);

  css = "a{}";
  InsertLicenseComments(StringVector(), &css);
  EXPECT_EQ("a{}", css);
}

TEST(CssUtilReferenceTest, IsReferenceToDocument) {
  EXPECT_TRUE(IsReferenceToDocument(""));
  EXPECT_TRUE(IsReferenceToDocument(" \n"));
  EXPECT_TRUE(IsReferenceToDocument("#"));
  EXPECT_TRUE(IsReferenceToDocument(" #id"));
  EXPECT_FALSE(IsReferenceToDocument("a.png"));
  EXPECT_FALSE(IsReferenceToDocument("a.svg#id"));
  EXPECT_FALSE(IsReferenceToDocument("?a=b"));
  EXPECT_FALSE(IsReferenceToDocument("/"));
}

TEST(CssUtilReferenceTest, MayHaveQueryOnlyReference) {
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(?a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url( '?a=b')}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(\"\n?a=b\")}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("@import '?a=b';"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(\\?a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(\"\\?a=b\")}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(\\3f a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(\\00003Fa=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url('\\\n?a=b')}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url(/**/?a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("a{background:url( /*x*/ /**/ ?a)}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{background:url(/*?a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference(
      "a{content:'/*';background:url(?a=b);content:'*/'}"));
  EXPECT_TRUE(
      MayHaveQueryOnlyReference("a{content:\"/*\"}b{background:url(?a=b)}"));
  EXPECT_TRUE(MayHaveQueryOnlyReference(
      "a{content:'(/*'}b{background:url(?a=b)}c{content:'*/'}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{background:url(/**/a?b)}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{content:'\\f101'}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{content:'\\201c?'}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{content:'\\"));
  EXPECT_FALSE(MayHaveQueryOnlyReference(""));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{background:url()}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{background:url(b.png?a=b)}"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a{color:red}/* why? */"));
}

// The work grows with the size of the text, whatever its comments look like.
TEST(CssUtilReferenceTest, MayHaveQueryOnlyReferenceIsLinear) {
  for (const char* repeated :
       {"(/*", "(/*/", "(/**/", "/*(/**/", "/*(/*/", "( /* (/*/ */", "(\\3f"}) {
    for (const char* end : {"", "*/", "*/a"}) {
      for (int repeats : {1000, 10000}) {
        GoogleString css("(");
        for (int i = 0; i < repeats; ++i) {
          css += repeated;
        }
        css += end;
        size_t steps = 0;
        MayHaveQueryOnlyReference(css, &steps);
        EXPECT_GE(3 * css.size(), steps) << repeated << " " << end;
      }
    }
  }
}

TEST(CssUtilReferenceTest, MayHaveQueryOnlyReferenceAfterOverlappingComments) {
  EXPECT_TRUE(MayHaveQueryOnlyReference("url(/*(/**/?a)"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("url(/*/ */?a)"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("url(/* '(/*/ */ ?a)"));
  EXPECT_TRUE(MayHaveQueryOnlyReference("url(/**//**/\\?a)"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("url(/*/?a)"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("url(/**/a/**/?a)"));
  EXPECT_FALSE(MayHaveQueryOnlyReference("a/**/?a"));
}

// Many distinct comments, each given twice, are all kept, once and in order.
TEST(CssUtilLicenseCommentsTest, InsertManyDistinct) {
  const int kNumComments = 5000;
  StringVector comments;
  GoogleString expected;
  for (int i = 0; i < kNumComments; ++i) {
    comments.push_back(StrCat("/*!", IntegerToString(i), "*/"));
    StrAppend(&expected, comments.back(), "\n");
  }
  const StringVector repeated(comments);
  comments.insert(comments.end(), repeated.begin(), repeated.end());
  StrAppend(&expected, "a{color:red}");

  size_t comment_bytes = 0;
  for (const GoogleString& comment : comments) {
    comment_bytes += comment.size();
  }

  // The stylesheet and the comments are each read once.
  GoogleString css("a{color:red}");
  size_t bytes_searched = 0;
  size_t expected_bytes = css.size() + comment_bytes;
  InsertLicenseComments(comments, &css, &bytes_searched);
  EXPECT_EQ(expected, css);
  EXPECT_EQ(expected_bytes, bytes_searched);

  // All of them are in the output now.
  expected_bytes += css.size() + comment_bytes;
  InsertLicenseComments(comments, &css, &bytes_searched);
  EXPECT_EQ(expected, css);
  EXPECT_EQ(expected_bytes, bytes_searched);
}

}  // namespace css_util

}  // namespace net_instaweb

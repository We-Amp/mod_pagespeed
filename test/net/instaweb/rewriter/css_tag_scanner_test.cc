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

// Unit-test the css filter

#include "net/instaweb/rewriter/public/css_tag_scanner.h"

#include <chrono>
#include <cstdint>

#include "net/instaweb/rewriter/public/css_util.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/null_writer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_parse.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"

namespace net_instaweb {

namespace {

const char kUrl[] = "http://www.myhost.com/static/mycss.css";
const char kPrint[] = "print";
const char kAlternateStylesheet[] = "alternate stylesheet";

class CssTagScannerTest : public testing::Test {
 protected:
  CssTagScannerTest()
      : html_parse_(&message_handler_),
        link_(nullptr),
        href_(nullptr),
        media_(nullptr) {}

  void SetUp() override {
    link_ = html_parse_.NewElement(nullptr, HtmlName::kLink);
    // Set up link_ to a reasonable (and legal) start state.
    html_parse_.AddAttribute(link_, HtmlName::kRel, "stylesheet");
    html_parse_.AddAttribute(link_, HtmlName::kHref, kUrl);
  }

  void CheckGurlResolve(const GoogleUrl& base, const char* relative_path,
                        const char* abs_path) {
    GoogleUrl resolved(base, relative_path);
    EXPECT_TRUE(resolved.IsWebValid());
    EXPECT_STREQ(resolved.Spec(), abs_path);
  }

  GoogleMessageHandler message_handler_;

 protected:
  HtmlParse html_parse_;
  HtmlElement* link_;
  HtmlElement::Attribute* href_;
  const char* media_;
  StringPieceVector nonstandard_attributes_;

 private:
  CssTagScannerTest(const CssTagScannerTest&) = delete;
  CssTagScannerTest& operator=(const CssTagScannerTest&) = delete;
};

// This test verifies that we understand how Resolve works.
TEST_F(CssTagScannerTest, TestGurl) {
  GoogleUrl base_slash("http://base/");
  EXPECT_TRUE(base_slash.IsWebValid());
  CheckGurlResolve(base_slash, "r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_slash, "/r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_slash, "../r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_slash, "./r/path.ext", "http://base/r/path.ext");

  GoogleUrl base_no_slash("http://base");
  EXPECT_TRUE(base_no_slash.IsWebValid());
  CheckGurlResolve(base_no_slash, "r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_no_slash, "/r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_no_slash, "../r/path.ext", "http://base/r/path.ext");
  CheckGurlResolve(base_no_slash, "./r/path.ext", "http://base/r/path.ext");
}

// This test makes sure we can identify a few different forms of CSS tags we've
// seen.
TEST_F(CssTagScannerTest, MinimalOK) {
  // We can parse css if it has only href= and rel=stylesheet attributes.
  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ("", media_);
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(0, nonstandard_attributes_.size());
}

TEST_F(CssTagScannerTest, NonstandardAttributeOK) {
  // Add a nonstandard attribute.
  html_parse_.AddAttribute(link_, HtmlName::kOther, "value");
  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ("", media_);
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(1, nonstandard_attributes_.size());
  EXPECT_EQ("other", nonstandard_attributes_[0]);
}

TEST_F(CssTagScannerTest, WithTypeOK) {
  // Type=text/css works
  html_parse_.AddAttribute(link_, HtmlName::kType, "text/css");
  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ("", media_);
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(0, nonstandard_attributes_.size());
}

TEST_F(CssTagScannerTest, BadTypeFail) {
  // Types other than text/css don't work.
  html_parse_.AddAttribute(link_, HtmlName::kType, "text/plain");
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, WithMediaOK) {
  // Add a media attribute.  It should still pass, yielding media.
  html_parse_.AddAttribute(link_, HtmlName::kMedia, kPrint);
  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ(kPrint, media_);
  EXPECT_FALSE(css_util::CanMediaAffectScreen(media_));
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(0, nonstandard_attributes_.size());
}

TEST_F(CssTagScannerTest, DoubledHrefFail) {
  // We used to just count href and rel attributes; if we double the href
  // attribute we ought to fail.  We *could* succeed if the urls match, but it's
  // not worth the bother.
  HtmlElement::Attribute* attr = link_->FindAttribute(HtmlName::kHref);
  link_->AddAttribute(*attr);
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, MissingRelFail) {
  // Removal of rel= attribute.
  link_->DeleteAttribute(HtmlName::kRel);
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, AlternateRelFail) {
  // rel="alternate stylesheet" should fail.
  link_->DeleteAttribute(HtmlName::kRel);
  html_parse_.AddAttribute(link_, HtmlName::kRel, kAlternateStylesheet);
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, MissingRelDoubledHrefFail) {
  // Removal of rel= attribute and doubling of href.  This used to succeed since
  // we just counted to 2.
  link_->DeleteAttribute(HtmlName::kRel);
  HtmlElement::Attribute* attr = link_->FindAttribute(HtmlName::kHref);
  link_->AddAttribute(*attr);
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, DoubledRelOK) {
  // Double the rel="stylesheet" and everything is OK.
  HtmlElement::Attribute* attr = link_->FindAttribute(HtmlName::kRel);
  link_->AddAttribute(*attr);
  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ("", media_);
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(0, nonstandard_attributes_.size());
}

TEST_F(CssTagScannerTest, MissingHrefDoubledRelFailOK) {
  // Double the rel and remove the href, and we should reject rather than
  // counting to 2.
  link_->DeleteAttribute(HtmlName::kHref);
  HtmlElement::Attribute* attr = link_->FindAttribute(HtmlName::kRel);
  link_->AddAttribute(*attr);
  EXPECT_FALSE(CssTagScanner::ParseCssElement(link_, &href_, &media_));
}

TEST_F(CssTagScannerTest, RelCaseInsensitiveOK) {
  // The rel attribute is case-insensitive.
  link_->DeleteAttribute(HtmlName::kRel);
  html_parse_.AddAttribute(link_, HtmlName::kRel, "StyleSheet");

  EXPECT_TRUE(CssTagScanner::ParseCssElement(link_, &href_, &media_,
                                             &nonstandard_attributes_));
  EXPECT_STREQ("", media_);
  EXPECT_STREQ(kUrl, href_->DecodedValueOrNull());
  EXPECT_EQ(0, nonstandard_attributes_.size());
}

TEST_F(CssTagScannerTest, EndsBetweenRules) {
  const char* const kEnds[] = {
      "", " \n", "/* c */", "a{b:c}", "a{b:c}\n", "a{b:c} /* c */ ",
      "a{b:c}/*# sourceMappingURL=x.map */", "@import url(x);",
      "@charset \"utf-8\";", "@layer a,b;", "@media screen{a{b:c}}",
      "@media screen{a{b:c};}", "@media screen{a{b:c};d{e:f}}",
      "@font-face{src:url(a.woff)}", "<!-- a{b:c} -->", "-->", "@a;@b{}",
      // A stray ';' that the next block closes.
      "a{b:c};d{e:f}", ";a{b:c}", "a{b:c}}d{e:f}",
      // Characters that are not structure.
      "a{b:\"}\"}", "a{b:'{'}", "a{b:\"\\\"{\"}", "a{b:/*{*/c}", "a\\{{b:c}",
      "a{b:url(x{y)}", "a{b:url( x;'\"y )}", "a{b:url(x\\)y{)}",
      "a{b:URL(x{)}", "a{b:\\75 rl(x{)}", "a{b:url('x)}{')}",
      "a{b:c)}", "a{b:c]}",
      // A newline ends a string.
      "a{b:\"x\n}", "a{b:'x\\\ny}'}",
      // An escaped CR LF is one newline and does not end it.
      "a{b:'x\\\r\ny}'}",
  };
  for (const char* css : kEnds) {
    EXPECT_TRUE(CssTagScanner::EndsBetweenRules(css)) << css;
  }
  const char* const kOpen[] = {
      ";", "a{b:c};", "a{b:c} ; \n", "a{b:c};/* c */", "a{b:c}}", "a{b:c})",
      "a{b:c} // note", "a{b:c} // note\n", "a{b:c}\n//# sourceMappingURL=x",
      "a{b:c} d", "a{b:c} -", "a{b:c} \\", "a{b:c} <!-", "a{b:c} --",
      "@import url(x)", "@layer a", "@media screen", "@foo }", "@", "@;",
      "@1;", "@-1;", "a;", "a{b:c", "@media screen{a{b:c}", "a{b:c} /*",
      "a{b:c} /* *", "a{b:c} /*/", "a{b:\"x}", "a{b:'x\\", "a{b:(c}",
      "a{b:[c}", "a{b:(c}]}", "@a (;", "@a [;]",
      "a{b:url(x}", "a{b:url(x\\)}", "a{b:url('x'}",
      // Not a url( token, so the "{" opens a block.
      "a{b:#url(x{)}", "a{b:1url(x{)}", "a{b:xurl(x{)}", "@url(x{);",
      // The string goes on after the escaped CR LF, up to the second quote.
      "a{b:'x\\\r\n}/*'*/",
  };
  for (const char* css : kOpen) {
    EXPECT_FALSE(CssTagScanner::EndsBetweenRules(css)) << css;
  }
}

TEST_F(CssTagScannerTest, TestHasParentScopedRule) {
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@scope{p{color:red}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@SCOPE /* */ {p{}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("a{} @scope\n{p{}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@scope to (.end) {p{}}"));
  EXPECT_TRUE(
      CssTagScanner::HasParentScopedRule("@scope (.a) {} @scope {p{}}"));
  // An escaped at-keyword may spell @scope.
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@\\73 cope {p{}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@scope"));

  EXPECT_FALSE(CssTagScanner::HasParentScopedRule(""));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("p {color: red}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@scope (.a) {p{}}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@scope(.a){p{}}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@scope /* x */ (.a) {}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@scope (.a) to (.b) {}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@scoped {p{}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@sc\\6f pe {p{}}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@\\53 COPE{p{}}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@\\73 upports (a) {}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@\\73 coped {p{}}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@media screen {p{}}"));
  // CR LF after a hex escape is one whitespace.
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("@\\73\r\ncope {p{}}"));
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule("@\\73\r\n cope {p{}}"));
  // The scan does not know about comments and strings; these false positives
  // only keep a stylesheet where it is.
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("/* @scope { */ p{}"));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule("a{content:'@scope {'}"));
}

TEST_F(CssTagScannerTest, TestHasParentScopedRuleOverlappingComments) {
  // "/*/" lets two scans starting at different places pair "/*" and "*/"
  // differently; the second @scope here has no scope-start selector.
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule(
      "a{content:'@scope /*'} @scope /*//*/{p{}} */ ("));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule(
      "a{content:'@scope /*'} @scope /*//*/ to (.b) {p{}} */ ("));
}

namespace {

// A straightforward version of CssTagScanner::HasParentScopedRule, without
// the memos that keep that one linear.
bool ReferenceHasParentScopedRule(StringPiece s) {
  for (size_t pos = s.find('@'); pos != StringPiece::npos;
       pos = s.find('@', pos + 1)) {
    // Decode the at-keyword name.
    GoogleString name;
    size_t i = pos + 1;
    while (i < s.size()) {
      char c = s[i];
      if (c == '\\') {
        if (i + 1 >= s.size() || s[i + 1] == '\n') {
          break;
        }
        ++i;
        int value = 0;
        int digits = 0;
        while (digits < 6 && i < s.size() && IsHexDigit(s[i])) {
          value = value * 16 + (IsDecimalDigit(s[i]) ? s[i] - '0'
                                                     : LowerChar(s[i]) - 'a' + 10);
          ++i;
          ++digits;
        }
        if (digits > 0) {
          if (s.substr(i, 2) == "\r\n") {
            i += 2;
          } else if (i < s.size() && IsHtmlSpace(s[i])) {
            ++i;
          }
          name.push_back(value < 0x80 ? LowerChar(static_cast<char>(value))
                                      : '\x80');
        } else {
          name.push_back(LowerChar(s[i]));
          ++i;
        }
      } else if (IsAsciiAlphaNumeric(c) || c == '-' || c == '_' ||
                 static_cast<unsigned char>(c) >= 0x80) {
        name.push_back(LowerChar(c));
        ++i;
      } else {
        break;
      }
    }
    if (name != "scope") {
      continue;
    }
    for (;;) {
      while (i < s.size() && IsHtmlSpace(s[i])) {
        ++i;
      }
      if (s.substr(i, 2) != "/*") {
        break;
      }
      size_t end = s.find("*/", i + 2);
      i = (end == StringPiece::npos) ? s.size() : end + 2;
    }
    if (i >= s.size() || s[i] != '(') {
      return true;
    }
  }
  return false;
}

}  // namespace

TEST_F(CssTagScannerTest, TestHasParentScopedRuleMatchesReference) {
  static const char* const kPieces[] = {
      "@scope", " ", "/*", "*/", "/", "*", "(", ")", "{", "}", "'", "\"",
      "\\", "to", "x", "@scoped", "@\\73 cope", "/*/", "@scope /*", "\r\n"};
  const int kNumPieces = arraysize(kPieces);
  uint32_t state = 12345;  // A fixed seed: the same inputs on every run.
  auto next = [&state]() {
    state = state * 1103515245u + 12345u;
    return (state >> 16) & 0x7fff;
  };
  for (int n = 0; n < 5000; ++n) {
    GoogleString css;
    for (int len = 1 + next() % 16; len > 0; --len) {
      css.append(kPieces[next() % kNumPieces]);
    }
    EXPECT_EQ(ReferenceHasParentScopedRule(css),
              CssTagScanner::HasParentScopedRule(css))
        << css;
  }
}

TEST_F(CssTagScannerTest, TestHasParentScopedRuleIsLinear) {
  // Many "@scope /*" inside one comment, followed by many comments before the
  // scope-start selector: every @scope leads through the same comments. This
  // must not take time quadratic in the size of the input.
  const int kCount = 200000;
  GoogleString css = "@scope /*";
  for (int i = 0; i < kCount; ++i) {
    css.append(" @scope /*");
  }
  css.append(" */");
  for (int i = 0; i < kCount; ++i) {
    css.append(" /* c */");
  }
  css.append(" (.a) {p{}}");
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule(css));

  // A very long at-keyword name.
  GoogleString long_name = StrCat("@", GoogleString(4000000, 's'), " {}");
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule(long_name));
}

TEST_F(CssTagScannerTest, TestHasParentScopedRuleMemoLimit) {
  // Below the limit the answer is the reference's; past it, true.
  GoogleString css = "@scope";
  for (int i = 0; i < 1000; ++i) {
    css.append("/**/");
  }
  css.append("(.a) {p{}}");
  ASSERT_FALSE(ReferenceHasParentScopedRule(css));
  size_t memo_bytes = 0;
  EXPECT_FALSE(
      CssTagScanner::HasParentScopedRuleWithMemoLimit(css, 4000, &memo_bytes));
  EXPECT_LE(memo_bytes, size_t{504});  // 4000 positions, up to 64-bit words.
  EXPECT_TRUE(
      CssTagScanner::HasParentScopedRuleWithMemoLimit(css, 3000, &memo_bytes));

  // A small limit never loses a true answer.
  static const char* const kPieces[] = {
      "@scope", " ",       "/*",         "*/",  "/",         "*",   "(",
      ")",      "{",       "}",          "'",   "\"",        "\\",  "to",
      "x",      "@scoped", "@\\73 cope", "/*/", "@scope /*", "\r\n"};
  const int kNumPieces = arraysize(kPieces);
  uint32_t state = 54321;  // A fixed seed: the same inputs on every run.
  auto next = [&state]() {
    state = state * 1103515245u + 12345u;
    return (state >> 16) & 0x7fff;
  };
  for (int n = 0; n < 5000; ++n) {
    GoogleString random_css;
    for (int len = 1 + next() % 16; len > 0; --len) {
      random_css.append(kPieces[next() % kNumPieces]);
    }
    const bool expected = ReferenceHasParentScopedRule(random_css);
    for (size_t limit : {0, 1, 8, 64}) {
      bool result = CssTagScanner::HasParentScopedRuleWithMemoLimit(
          random_css, limit, nullptr);
      if (expected) {
        EXPECT_TRUE(result) << random_css << " limit " << limit;
      } else if (limit > random_css.size()) {
        EXPECT_FALSE(result) << random_css << " limit " << limit;
      }
    }
  }
}

TEST_F(CssTagScannerTest, TestHasParentScopedRuleMemoryIsBounded) {
  // Many comments between "@scope" and its scope-start selector: the walk
  // remembers every position after a comment end.
  auto many_comments = [](int count) {
    GoogleString css = "@scope";
    for (int i = 0; i < count; ++i) {
      css.append("/**/");
    }
    css.append("(.a) {p{}}");
    return css;
  };

  // About 4 MB: below the limit, one bit per position, the reference's answer.
  GoogleString css = many_comments(1000000);
  ASSERT_FALSE(ReferenceHasParentScopedRule(css));
  size_t memo_bytes = 0;
  EXPECT_FALSE(CssTagScanner::HasParentScopedRuleWithMemoLimit(
      css, CssTagScanner::kParentScopedRuleMemoLimit, &memo_bytes));
  EXPECT_LE(memo_bytes, css.size() / 8 + 8);
  EXPECT_FALSE(CssTagScanner::HasParentScopedRule(css));

  // About 10 MB: more positions than the limit, so the scan stops there and
  // answers true (the reference says false), having used 1 MiB.
  css = many_comments(2500000);
  ASSERT_FALSE(ReferenceHasParentScopedRule(css));
  EXPECT_TRUE(CssTagScanner::HasParentScopedRuleWithMemoLimit(
      css, CssTagScanner::kParentScopedRuleMemoLimit, &memo_bytes));
  EXPECT_LE(memo_bytes, CssTagScanner::kParentScopedRuleMemoLimit / 8);
  EXPECT_TRUE(CssTagScanner::HasParentScopedRule(css));
}

TEST_F(CssTagScannerTest, TestHasImport) {
  // Should work.
  EXPECT_TRUE(CssTagScanner::HasImport("@import", &message_handler_));
  EXPECT_TRUE(CssTagScanner::HasImport("@Import", &message_handler_));
  EXPECT_TRUE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "@import url('http://foo.com');\n",
                               &message_handler_));
  EXPECT_TRUE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "@iMPorT url('http://foo.com');\n",
                               &message_handler_));

  // Should fail.
  EXPECT_FALSE(CssTagScanner::HasImport("", &message_handler_));
  EXPECT_FALSE(CssTagScanner::HasImport("@impor", &message_handler_));
  EXPECT_FALSE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "@impor",
                               &message_handler_));
  // Make sure we aren't overflowing the buffer.
  GoogleString import_string = "@import";
  StringPiece truncated_import(import_string.data(), import_string.size() - 1);
  EXPECT_FALSE(CssTagScanner::HasImport(truncated_import, &message_handler_));

  // False positives.
  EXPECT_TRUE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "@importinvalid url('http://foo.com');\n",
                               &message_handler_));
  EXPECT_TRUE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "/* @import url('http://foo.com'); */\n",
                               &message_handler_));
  EXPECT_TRUE(
      CssTagScanner::HasImport("@charset 'iso-8859-1';\n"
                               "a { color: pink; }\n"
                               "/* @import after rulesets is invalid */\n"
                               "@import url('http://foo.com');\n",
                               &message_handler_));
}

TEST_F(CssTagScannerTest, TestHasUrl) {
  // Should work.
  EXPECT_TRUE(CssTagScanner::HasUrl("url("));
  EXPECT_TRUE(CssTagScanner::HasUrl("URL("));
  EXPECT_TRUE(CssTagScanner::HasUrl("a { background: Url(x.png); }"));

  // Should fail.
  EXPECT_FALSE(CssTagScanner::HasUrl(""));
  EXPECT_FALSE(CssTagScanner::HasUrl("a { color: pink; }"));
}

TEST_F(CssTagScannerTest, IsStylesheetOrAlternate) {
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate("stylesheet"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate("canonical stylesheet"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate(" stylesheet"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate(" styleSheet"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate("alternate stylesheet"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate("stylesheet alternate"));
  EXPECT_TRUE(
      CssTagScanner::IsStylesheetOrAlternate("stylesheet alternate canonical"));
  EXPECT_TRUE(CssTagScanner::IsStylesheetOrAlternate(
      "StyleshEet alternAte canoNical "));
  EXPECT_FALSE(CssTagScanner::IsStylesheetOrAlternate("alternate"));
  EXPECT_FALSE(CssTagScanner::IsStylesheetOrAlternate("prev"));
  EXPECT_FALSE(CssTagScanner::IsStylesheetOrAlternate(""));
}

TEST_F(CssTagScannerTest, IsAlternateStylesheet) {
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet("stylesheet"));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet("canonical stylesheet"));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet(" stylesheet"));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet(" styleSheet"));
  EXPECT_TRUE(CssTagScanner::IsAlternateStylesheet("alternate stylesheet"));
  EXPECT_TRUE(CssTagScanner::IsAlternateStylesheet("stylesheet alternate"));
  EXPECT_TRUE(
      CssTagScanner::IsAlternateStylesheet("stylesheet alternate canonical"));
  EXPECT_TRUE(
      CssTagScanner::IsAlternateStylesheet("StyleshEet alternAte canoNical "));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet("alternate"));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet("prev"));
  EXPECT_FALSE(CssTagScanner::IsAlternateStylesheet(""));
}

class RewriteDomainTransformerTest : public RewriteTestBase {
 public:
  RewriteDomainTransformerTest()
      : old_base_url_("http://old-base.com/"),
        new_base_url_("http://new-base.com/") {}

  GoogleString Transform(const StringPiece& input) {
    GoogleString output_buffer;
    StringWriter output_writer(&output_buffer);
    RewriteDomainTransformer transformer(&old_base_url_, &new_base_url_,
                                         server_context(), options(),
                                         message_handler());
    EXPECT_TRUE(CssTagScanner::TransformUrls(input, &output_writer,
                                             &transformer, message_handler()));
    return output_buffer;
  }

  // Test for rewriting CSS delivered in chunks --- the chunks are provided
  // in the NULL-terminated array pieces, and the return value includes what was
  // produced out and what was retained for reparse for each chunk.
  GoogleString TransformStreaming(const char* pieces[]) {
    RewriteDomainTransformer transformer(&old_base_url_, &new_base_url_,
                                         server_context(), options(),
                                         message_handler());
    CssTagScanner scanner(&transformer, message_handler());
    GoogleString result;

    for (int c = 0; pieces[c]; ++c) {
      const char* piece = pieces[c];
      bool last_piece = (pieces[c + 1] == nullptr);

      GoogleString output_piece;
      StringWriter output_writer(&output_piece);
      EXPECT_TRUE(scanner.TransformUrlsStreaming(
          piece,
          last_piece ? CssTagScanner::kInputIncludesEnd
                     : CssTagScanner::kInputDoesNotIncludeEnd,
          &output_writer));
      StrAppend(&result, "portion=", output_piece,
                ", retain=", scanner.RetainedForReparse(), "|");
    }
    return result;
  }

  // The whole output for input that comes in two parts.
  GoogleString TransformInTwoParts(StringPiece first, StringPiece second) {
    RewriteDomainTransformer transformer(&old_base_url_, &new_base_url_,
                                         server_context(), options(),
                                         message_handler());
    CssTagScanner scanner(&transformer, message_handler());
    GoogleString result;
    StringWriter writer(&result);
    EXPECT_TRUE(scanner.TransformUrlsStreaming(
        first, CssTagScanner::kInputDoesNotIncludeEnd, &writer));
    EXPECT_TRUE(scanner.TransformUrlsStreaming(
        second, CssTagScanner::kInputIncludesEnd, &writer));
    return result;
  }

 protected:
  GoogleUrl old_base_url_;
  GoogleUrl new_base_url_;

 private:
  RewriteDomainTransformerTest(const RewriteDomainTransformerTest&) = delete;
  RewriteDomainTransformerTest& operator=(const RewriteDomainTransformerTest&) = delete;
};

TEST_F(RewriteDomainTransformerTest, Empty) { EXPECT_STREQ("", Transform("")); }

TEST_F(RewriteDomainTransformerTest, NoMatch) {
  EXPECT_STREQ("hello", Transform("hello"));
}

TEST_F(RewriteDomainTransformerTest, Absolute) {
  const char css_with_abs_path[] = "a url(http://other_base/image.png) b";
  EXPECT_STREQ(css_with_abs_path, Transform(css_with_abs_path));
}

TEST_F(RewriteDomainTransformerTest, AbsoluteSQuote) {
  const char css_with_abs_path[] = "a url('http://other_base/image.png') b";
  EXPECT_STREQ(css_with_abs_path, Transform(css_with_abs_path));
}

TEST_F(RewriteDomainTransformerTest, AbsoluteDQuote) {
  const char css_with_abs_path[] = "a url(\"http://other_base/image.png\") b";
  EXPECT_STREQ(css_with_abs_path, Transform(css_with_abs_path));
}

TEST_F(RewriteDomainTransformerTest, UnquotedUrlTrailingWhitespace) {
  EXPECT_STREQ("a{background:url(http://old-base.com/x",
               Transform("a{background:url(x   "));
}

TEST_F(RewriteDomainTransformerTest, UnquotedUrlLongWhitespaceIsLinear) {
  // An unterminated unquoted url followed by a very long run of whitespace
  // must be handled in linear time.
  GoogleString input = "a{background:url(x";
  input.append(1 << 20, ' ');
  const auto start = std::chrono::steady_clock::now();
  GoogleString output = Transform(input);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_STREQ("a{background:url(http://old-base.com/x", output);
  EXPECT_LT(elapsed, std::chrono::seconds(10));
}

TEST_F(RewriteDomainTransformerTest, Relative) {
  EXPECT_STREQ("a url(http://old-base.com/subdir/image.png) b",
               Transform("a url(subdir/image.png) b"));
}

TEST_F(RewriteDomainTransformerTest, RelativeSQuote) {
  EXPECT_STREQ("a url('http://old-base.com/subdir/image.png') b",
               Transform("a url('subdir/image.png') b"));
}

TEST_F(RewriteDomainTransformerTest, EscapeSQuote) {
  EXPECT_STREQ("a url('http://old-base.com/subdir/imag\\'e.png') b",
               Transform("a url('subdir/imag\\'e.png') b"));
}

// Testcase for Issue 60.
TEST_F(RewriteDomainTransformerTest, RelativeSQuoteSpaced) {
  EXPECT_STREQ("a url('http://old-base.com/subdir/image.png') b",
               Transform("a url( 'subdir/image.png' ) b"));
}

TEST_F(RewriteDomainTransformerTest, RelativeDQuote) {
  EXPECT_STREQ("a url(\"http://old-base.com/subdir/image.png\") b",
               Transform("a url(\"subdir/image.png\") b"));
}

TEST_F(RewriteDomainTransformerTest, EscapeDQuote) {
  EXPECT_STREQ("a url(\"http://old-base.com/subdir/%22image.png\") b",
               Transform("a url(\"subdir/\\\"image.png\") b"));
}

TEST_F(RewriteDomainTransformerTest, 2Relative1Abs) {
  const char input[] = "a url(s/1.png) b url(2.png) c url(http://a/3.png) d";
  const char expected[] =
      "a url(http://old-base.com/s/1.png) b "
      "url(http://old-base.com/2.png) c url(http://a/3.png) d";
  EXPECT_STREQ(expected, Transform(input));
}

TEST_F(RewriteDomainTransformerTest, StringLineCont) {
  // Make sure we understand escaping of new lines inside string --
  // url('foo\                           (ignore this, avoids -Werror=comment)
  // bar') stuff
  //  is interpretted the same as
  // url('foobar') stuff
  const char kExpected[] = "url('http://old-base.com/foobar') stuff";
  EXPECT_STREQ(kExpected, Transform("url('foo\\\nbar') stuff"));

  // There are actually 4 possible new lines for this, per the spec:
  // nl     \n|\r\n|\r|\f
  // Test the other 3
  EXPECT_STREQ(kExpected, Transform("url('foo\\\rbar') stuff"));
  EXPECT_STREQ(kExpected, Transform("url('foo\\\r\nbar') stuff"));
  EXPECT_STREQ(kExpected, Transform("url('foo\\\fbar') stuff"));
}

TEST_F(RewriteDomainTransformerTest, ContAndUnterminated) {
  // We had a logic error in how we handled an unterminated string
  // which also had line continuations after the break point.
  // Note that what we parse here is foo as URL, which gets mapped,
  // and the rest is preserved, including the newline, to get the original
  // error recovery behavior.
  EXPECT_STREQ("@import \"http://old-base.com/foo\nbar\\\nbaz",
               Transform("@import \"foo\nbar\\\nbaz"));
}

TEST_F(RewriteDomainTransformerTest, StringUnterminated) {
  // Properly extend URLs that occur in unclosed string literals;
  // but don't alter the quote mismatch. Notice that the
  // quote didn't get escaped.
  EXPECT_STREQ("@import 'http://old-base.com/foo\n\"bar stuff",
               Transform("@import 'foo\n\"bar stuff"));

  // Try with a different newline separator, too.
  EXPECT_STREQ("@import 'http://old-base.com/foo\f\"bar stuff",
               Transform("@import 'foo\f\"bar stuff"));
}

TEST_F(RewriteDomainTransformerTest, StringMultineTerminated) {
  // Multiline string. This testcase used to show that having a close
  // quote matters, but it doesn't --- unescaped newline closes the string.
  EXPECT_STREQ("@import 'http://old-base.com/foo\nbar' stuff",
               Transform("@import 'foo\nbar' stuff"));
}

TEST_F(RewriteDomainTransformerTest, UrlProperClose) {
  // Note: the \) in the output is due to some unneeded escaping done;
  // it'd be fine if it were missing.
  EXPECT_STREQ("url('http://old-base.com/foo\\).bar')",
               Transform("url('foo).bar')"));
}

TEST_F(RewriteDomainTransformerTest, UrlUnquoted) {
  // Unquoted URLs can't have space in them, either. A browser ignores this
  // one, up to the parenthesis, so it is left alone.
  EXPECT_STREQ("url(/foo bar)url(http://old-base.com/a)",
               Transform("url(/foo bar)url(/a)"));
}

TEST_F(RewriteDomainTransformerTest, InvalidUnquotedUrlIsSteppedOver) {
  // Quotes and comments do not start inside a url( token.
  EXPECT_STREQ("p{a:url(b \"c)}q{d:url(http://old-base.com/e)}",
               Transform("p{a:url(b \"c)}q{d:url(e)}"));
  EXPECT_STREQ("p{a:url(b /*)}q{d:url(http://old-base.com/e)}",
               Transform("p{a:url(b /*)}q{d:url(e)}"));
  EXPECT_STREQ("p{a:url(b\\62 'c\\)url(d)}q{e:url(http://old-base.com/f)}",
               Transform("p{a:url(b\\62 'c\\)url(d)}q{e:url(f)}"));
  const char* input[] = {"p{a:url(b \"", "c)}q{d:url(e)}", nullptr};
  EXPECT_EQ(
      "portion=p{a:, retain=url(b \"|"
      "portion=url(b \"c)}q{d:url(http://old-base.com/e)}, retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, InvalidCharacterInUnquotedUrl) {
  // These are left as written.
  for (const char* url :
       {"url(a\"b)", "url(a'b)", "url(a(b)", "url(a\x01)", "url(a\x7f)"}) {
    const GoogleString input = StrCat("p{a:", url, "}q{b:url(");
    EXPECT_EQ(StrCat(input, "http://old-base.com/c)}"),
              Transform(StrCat(input, "c)}")));
  }
  EXPECT_STREQ("url(http://old-base.com/a\\(b)", Transform("url(a\\(b)"));
}

TEST_F(RewriteDomainTransformerTest, StreamingInvalidUrlAndLongerName) {
  // Wherever the input is split, the output is the same.
  static const char kInput[] = "p{a:my-url(b)url(c\"d)}q{e:url(f)}";
  static const char kOutput[] =
      "p{a:my-url(b)url(c\"d)}q{e:url(http://old-base.com/f)}";
  for (size_t i = 1; i < STATIC_STRLEN(kInput); ++i) {
    const GoogleString first(kInput, i);
    EXPECT_EQ(kOutput, TransformInTwoParts(first, kInput + i)) << first;
  }
}

TEST_F(RewriteDomainTransformerTest, UrlStringEndedByNewline) {
  // The string is invalid and ends at the newline, which has to stay.
  for (const char* newline : {"\n", "\r", "\f", "\r\n"}) {
    const GoogleString input =
        StrCat("p{a:url('b", newline, ")}q{c:'d'}r{e:url(");
    EXPECT_EQ(StrCat(input, "http://old-base.com/f)}"),
              Transform(StrCat(input, "f)}")));
  }
}

TEST_F(RewriteDomainTransformerTest, UrlInLongerName) {
  // Only a whole name makes a URL use. In others, a quote starts a string.
  const char* const kNames[] = {
      "my-url", "xurl",    "-url",  "_url",     "1url",        "#url",
      "@url",   "\\75url", "\\url", "\\75 url", "\xc3\xa9url", "@importurl"};
  for (const char* name : kNames) {
    const GoogleString input = StrCat("p{a:", name, "(b'c)'}");
    EXPECT_EQ(StrCat(input, "url(http://old-base.com/d)"),
              Transform(StrCat(input, "url(d)")));
  }
  EXPECT_STREQ("a/**/url(http://old-base.com/b)", Transform("a/**/url(b)"));
  EXPECT_STREQ("'a'url(http://old-base.com/b)", Transform("'a'url(b)"));
  EXPECT_STREQ("\\\nurl(http://old-base.com/b)", Transform("\\\nurl(b)"));
  EXPECT_STREQ("@import url(http://old-base.com/b)",
               Transform("@import url(b)"));
}

TEST_F(RewriteDomainTransformerTest, StreamingUrlInLongerName) {
  const char* input[] = {"my-", "url(b)", " url(b)", nullptr};
  EXPECT_EQ(
      "portion=my-, retain=|"
      "portion=url(b), retain=|"
      "portion= url(http://old-base.com/b), retain=|",
      TransformStreaming(input));
  const char* escape[] = {"\\7", "5 ", "url(b)", nullptr};
  EXPECT_EQ(
      "portion=, retain=\\7|"
      "portion=, retain=\\75 |"
      "portion=\\75 url(b), retain=|",
      TransformStreaming(escape));
}

TEST_F(RewriteDomainTransformerTest, LotsOfWhitespace) {
  // Make sure we do sane thing with trailing whitespace in unquoted url()
  EXPECT_STREQ("url(http://old-base.com/foo)",
               Transform("url(/foo \t  \f     )"));

  // Leading, too.
  EXPECT_STREQ("url(http://old-base.com/foo)",
               Transform("url(  \r\n  /foo \t  \f     )"));
}

TEST_F(RewriteDomainTransformerTest, DontUnescapeTooMuch) {
  // Demonstrate that our escaping doesn't cause us to produce improperly
  // closed URLs in output.
  EXPECT_STREQ("url(http://old-base.com/\\)stuff)",
               Transform("url(/\\)stuff)"));

  EXPECT_STREQ("url(\"http://old-base.com/%22stuff\")",
               Transform("url(\"/\\\"stuff\")"));
}

TEST_F(RewriteDomainTransformerTest, ImportUrl) {
  EXPECT_STREQ(
      "a @import url(http://old-base.com/style.css) div { display: block; }",
      Transform("a @import url(style.css) div { display: block; }"));
}

TEST_F(RewriteDomainTransformerTest, ImportUrlQuote) {
  EXPECT_STREQ(
      "a @import url('http://old-base.com/style.css') div { display: block; }",
      Transform("a @import url('style.css') div { display: block; }"));
}

TEST_F(RewriteDomainTransformerTest, ImportUrlQuoteNoCloseParen) {
  // Despite what CSS2.1 specifies, in practice browsers don't seem to
  // recover consistently from an unclosed url(; so we don't either.
  const char kInput[] = "a @import url('style.css' div { display: block; }";
  EXPECT_STREQ(kInput, Transform(kInput));
}

TEST_F(RewriteDomainTransformerTest, ImportSQuote) {
  EXPECT_STREQ(
      "a @import 'http://old-base.com/style.css' div { display: block; }",
      Transform("a @import 'style.css' div { display: block; }"));
}

TEST_F(RewriteDomainTransformerTest, ImportDQuote) {
  EXPECT_STREQ(
      "a @import \"http://old-base.com/style.css\" div { display: block; }",
      Transform("a @import \t \"style.css\" div { display: block; }"));
}

TEST_F(RewriteDomainTransformerTest, ImportSQuoteDQuote) {
  EXPECT_STREQ("a @import 'http://old-base.com/style.css'\"screen\";",
               Transform("a @import 'style.css'\"screen\";"));
}

TEST_F(RewriteDomainTransformerTest, BrokenEscape) {
  // First one is unchanged due to our own limitations.
  EXPECT_STREQ("@import 'foo/\\1234'; url(foo\\",
               Transform("@import 'foo/\\1234'; url(foo\\"));
}

// Text inside a string is not a URL use, whatever it looks like: lexing a URL
// out of it would run past the closing quote and change where the string
// ends. What follows the string is still rewritten.
TEST_F(RewriteDomainTransformerTest, UrlInsideStringIsText) {
  const char kTwoStrings[] = "p{content:\"url(a\"} q r{content:\"}s{}\"}";
  EXPECT_STREQ(kTwoStrings, Transform(kTwoStrings));
  const char kEscapedQuote[] = "p{content:'\\'url(a'}";
  EXPECT_STREQ(kEscapedQuote, Transform(kEscapedQuote));
  const char kLineContinuation[] = "p{content:'\\\r\nurl(a'}";
  EXPECT_STREQ(kLineContinuation, Transform(kLineContinuation));
  // An escaped quote outside a string does not start one.
  const char kEscapedQuoteInName[] = "p\\'q{content:'url(a'}";
  EXPECT_STREQ(kEscapedQuoteInName, Transform(kEscapedQuoteInName));
  EXPECT_STREQ("p{content:'url(a'}q{b:url(http://old-base.com/a)}",
               Transform("p{content:'url(a'}q{b:url(a)}"));
  // An unescaped newline ends a string.
  EXPECT_STREQ("p{content:'a\n}q{b:url(http://old-base.com/a)}",
               Transform("p{content:'a\n}q{b:url(a)}"));
}

TEST_F(RewriteDomainTransformerTest, ImportInsideStringIsText) {
  // The closing quote of the string is not the opening quote of an argument.
  const char kImportInString[] = "p{content:\"@import\"}q{content:\"}s{}\"}";
  EXPECT_STREQ(kImportInString, Transform(kImportInString));
}

TEST_F(RewriteDomainTransformerTest, CustomPropertyStringIsText) {
  const char kCustomProperties[] = ":root{--a:\"url(b\"} p q{--c:\"}s{}\"}";
  EXPECT_STREQ(kCustomProperties, Transform(kCustomProperties));
}

TEST_F(RewriteDomainTransformerTest, UrlInsideCommentIsText) {
  EXPECT_STREQ("/* it's url(a) */url(http://old-base.com/a)/*/ url(a",
               Transform("/* it's url(a) */url(a)/*/ url(a"));
  // Licence comments, which minification keeps, are comments too.
  EXPECT_STREQ("/*! \"url(a) */p{b:url(http://old-base.com/a)}",
               Transform("/*! \"url(a) */p{b:url(a)}"));
}

TEST_F(RewriteDomainTransformerTest, UndecodableStringIsSteppedOver) {
  // A quoted argument we can not decode is left alone (see BrokenEscape), and
  // neither its tail nor what follows it is mistaken for something else.
  EXPECT_STREQ("url('a\\62 c') url(http://old-base.com/x) 'url(x'",
               Transform("url('a\\62 c') url(x) 'url(x'"));
  EXPECT_STREQ("url(\"a\\62 )}p{}\") q{b:url(http://old-base.com/x)}",
               Transform("url(\"a\\62 )}p{}\") q{b:url(x)}"));
  EXPECT_STREQ("@import 'a\\62 c'; url(http://old-base.com/x) 'url(x'",
               Transform("@import 'a\\62 c'; url(x) 'url(x'"));
}

TEST_F(RewriteDomainTransformerTest, StreamingStringAndComment) {
  // A string or comment cut by a chunk boundary is retained until its end is
  // seen, since until then text inside it can not be told from a URL use.
  const char* string_input[] = {"p{content:'url(", "a'}", "q{b:url(a)}",
                                nullptr};
  EXPECT_EQ(
      "portion=p{content:, retain='url(|"
      "portion='url(a'}, retain=|"
      "portion=q{b:url(http://old-base.com/a)}, retain=|",
      TransformStreaming(string_input));
  const char* comment_input[] = {"a/", "* url(x", ") */b{c:url(x)}", nullptr};
  EXPECT_EQ(
      "portion=a, retain=/|"
      "portion=, retain=/* url(x|"
      "portion=/* url(x) */b{c:url(http://old-base.com/x)}, retain=|",
      TransformStreaming(comment_input));
}

TEST_F(RewriteDomainTransformerTest, StreamingUrlInterrupt) {
  const char* input[] = {"u",       "rl(", "\"foo", ".png\"",
                         ") bar u", "x",   nullptr};
  EXPECT_EQ(
      "portion=, retain=u|"
      "portion=, retain=url(|"
      "portion=, retain=url(\"foo|"
      "portion=, retain=url(\"foo.png\"|"
      "portion=url(\"http://old-base.com/foo.png\") bar , retain=u|"
      "portion=ux, retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, StreamingOtherAtRule) {
  // export has same length as import, so we can tell it's not import
  // when seeing it.
  const char* input[] = {"@export", " \"foo.png\";", nullptr};
  EXPECT_EQ(
      "portion=@export, retain=|"
      "portion= \"foo.png\";, retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, StreamingUrlArgInterrupt) {
  const char* input[] = {"background-image:url(", "foo.png", ")", nullptr};
  EXPECT_EQ(
      "portion=background-image:, retain=url(|"
      "portion=, retain=url(foo.png|"
      "portion=url(http://old-base.com/foo.png), retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, StreamingImportInterrupt) {
  const char* input[] = {"@", "imp", "ort", " ", " \"foo.css", "\";", nullptr};
  EXPECT_EQ(
      "portion=, retain=@|"
      "portion=, retain=@imp|"
      "portion=, retain=@import|"
      "portion=, retain=@import |"
      "portion=, retain=@import  \"foo.css|"
      "portion=@import \"http://old-base.com/foo.css\";, retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, StreamingEscape) {
  const char* input[] = {"background-image: url(\"foo\\", "\"bar\")", nullptr};
  EXPECT_EQ(
      "portion=background-image: , retain=url(\"foo\\|"
      "portion=url(\"http://old-base.com/foo%22bar\"), retain=|",
      TransformStreaming(input));
}

TEST_F(RewriteDomainTransformerTest, StreamingCharByChar) {
  // Just run through input char-by-char.
  const char input[] =
      "@import \"other.css\"; "
      "ul { list-style-image:url(a.png); }";
  RewriteDomainTransformer transformer(&old_base_url_, &new_base_url_,
                                       server_context(), options(),
                                       message_handler());
  CssTagScanner scanner(&transformer, message_handler());
  GoogleString result;

  for (size_t i = 0; i < STATIC_STRLEN(input); ++i) {
    char character = input[i];
    bool last_piece = (i == (STATIC_STRLEN(input) - 1));

    GoogleString output_piece;
    StringWriter output_writer(&output_piece);
    EXPECT_TRUE(scanner.TransformUrlsStreaming(
        GoogleString(1, character),
        last_piece ? CssTagScanner::kInputIncludesEnd
                   : CssTagScanner::kInputDoesNotIncludeEnd,
        &output_writer));
    StrAppend(&result, output_piece, "|");
  }

  EXPECT_EQ(
      "||||||||||||||||||@import \"http://old-base.com/other.css\"|;"
      "| ||||ul {| |l|i|s|t|-|s|t|y|l|e|-|i|m|a|g|e|:"
      "||||||||||url(http://old-base.com/a.png)|;| |}|",
      result);
}

// CSS functional notation and @-keywords are ASCII case-insensitive, so
// uppercase URL( and @IMPORT must be transformed exactly like their lowercase
// forms. Transformed constructs are reserialized as lowercase url(/@import.
TEST_F(RewriteDomainTransformerTest, RelativeUppercaseUrl) {
  EXPECT_STREQ("a url(http://old-base.com/subdir/image.png) b",
               Transform("a URL(subdir/image.png) b"));
}

TEST_F(RewriteDomainTransformerTest, RelativeMixedCaseUrl) {
  EXPECT_STREQ("a url('http://old-base.com/subdir/image.png') b",
               Transform("a Url('subdir/image.png') b"));
}

TEST_F(RewriteDomainTransformerTest, ImportUppercase) {
  EXPECT_STREQ(
      "a @import 'http://old-base.com/style.css' div { display: block; }",
      Transform("a @IMPORT 'style.css' div { display: block; }"));
}

TEST_F(RewriteDomainTransformerTest, AbsoluteUppercase) {
  // Case-insensitive matching must not alter pass-through semantics: an
  // absolute URL the transformer declines is emitted with bytes preserved.
  const char css_with_abs_path[] = "a URL(http://other_base/image.png) b";
  EXPECT_STREQ(css_with_abs_path, Transform(css_with_abs_path));
}

TEST_F(RewriteDomainTransformerTest, StreamingUppercaseUrlInterrupt) {
  // An uppercase url( keyword split across chunk boundaries must be
  // recognized with the same streaming/interrupt contract as lowercase.
  const char* input[] = {"U", "RL(", "foo.png)", nullptr};
  EXPECT_EQ(
      "portion=, retain=U|"
      "portion=, retain=URL(|"
      "portion=url(http://old-base.com/foo.png), retain=|",
      TransformStreaming(input));
}

class FailTransformer : public CssTagScanner::Transformer {
 public:
  FailTransformer() {}
  ~FailTransformer() override {}

  TransformStatus Transform(GoogleString* str) override { return kFailure; }

 private:
  FailTransformer(const FailTransformer&) = delete;
  FailTransformer& operator=(const FailTransformer&) = delete;
};

TEST(FailTransformerTest, TransformUrlsFails) {
  NullWriter writer;
  NullMessageHandler handler;

  FailTransformer fail_transformer;
  EXPECT_FALSE(CssTagScanner::TransformUrls("url(foo)", &writer,
                                            &fail_transformer, &handler));
}

}  // namespace

}  // namespace net_instaweb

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

#include "third_party/css_parser/src/webutil/css/parser.h"

#include <limits>
#include <memory>
#include <vector>

#include "base/logging.h"
#include "third_party/css_parser/src/webutil/css/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace Css {

class ParserTest : public testing::Test {
 public:
  // Accessor for private method.
  Value* ParseAny(Parser* p) { return p->ParseAny(); }

  // The various Test* functions below check that parselen characters
  // are parsed.  Pass -1 to indicate that the entire string should be
  // parsed.

  // Checks that unescaping s returns value.
  void TestUnescape(const char* s, int parselen, char32 value) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    EXPECT_EQ(value, a.ParseEscape());
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseIdent(s) returns utf8golden.
  void TestIdent(const char* s, int parselen, string utf8golden) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    EXPECT_EQ(utf8golden, UnicodeTextToUTF8(a.ParseIdent()));
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseString<">(s) returns utf8golden.
  void TestDstring(const char* s, int parselen, string utf8golden) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    EXPECT_EQ(utf8golden, UnicodeTextToUTF8(a.ParseString<'"'>()));
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseString<'>(s) returns utf8golden.
  void TestSstring(const char* s, int parselen, string utf8golden) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    EXPECT_EQ(utf8golden, UnicodeTextToUTF8(a.ParseString<'\''>()));
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseAny(s) returns goldennum with goldenunit unit.
  void TestAnyNum(const char* s, int parselen, double goldennum,
                  Value::Unit goldenunit, bool preservation_mode,
                  string verbatim_text) {
    SCOPED_TRACE(s);
    Parser a(s);
    a.set_preservation_mode(preservation_mode);
    if (parselen == -1) parselen = strlen(s);
    std::unique_ptr<Value> t(a.ParseAny());
    EXPECT_EQ(t->GetLexicalUnitType(), Value::NUMBER);
    EXPECT_EQ(t->GetDimension(), goldenunit);
    EXPECT_DOUBLE_EQ(t->GetFloatValue(), goldennum);
    EXPECT_EQ(parselen, a.getpos() - s);
    EXPECT_EQ(verbatim_text, t->bytes_in_original_buffer());
  }

  // Checks that ParseAny(s) returns goldennum with OTHER unit (with
  // unit text goldenunit).
  void TestAnyNumOtherUnit(const char* s, int parselen, double goldennum,
                           string goldenunit) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    std::unique_ptr<Value> t(a.ParseAny());
    EXPECT_EQ(t->GetLexicalUnitType(), Value::NUMBER);
    EXPECT_EQ(t->GetDimension(), Value::OTHER);
    EXPECT_EQ(t->GetDimensionUnitText(), goldenunit);
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseAny(s) returns a string-type value with type goldenty
  // and value utf8golden.
  void TestAnyString(const char* s, int parselen, Value::ValueType goldenty,
                     string utf8golden) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    std::unique_ptr<Value> t(a.ParseAny());
    EXPECT_EQ(goldenty, t->GetLexicalUnitType());
    EXPECT_EQ(utf8golden, UnicodeTextToUTF8(t->GetStringValue()));
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseAny(s) returns a ident value with identifier goldenty
  // and value utf8golden.
  void TestAnyIdent(const char* s, int parselen, Identifier::Ident goldenty) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    std::unique_ptr<Value> t(a.ParseAny());
    EXPECT_EQ(Value::IDENT, t->GetLexicalUnitType());
    EXPECT_EQ(goldenty, t->GetIdentifier().ident());
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  // Checks that ParseAny(s) returns OTHER identifier (with text goldenident).
  void TestAnyOtherIdent(const char* s, int parselen,
                         const string& goldenident) {
    SCOPED_TRACE(s);
    Parser a(s);
    if (parselen == -1) parselen = strlen(s);
    std::unique_ptr<Value> t(a.ParseAny());
    EXPECT_EQ(Value::IDENT, t->GetLexicalUnitType());
    EXPECT_EQ(Identifier::OTHER, t->GetIdentifier().ident());
    EXPECT_EQ(goldenident, UnicodeTextToUTF8(t->GetIdentifierText()));
    EXPECT_EQ(parselen, a.getpos() - s);
  }

  Declarations* ParseAndExpandBackground(const string& str,
                                         bool quirks_mode = true) {
    std::unique_ptr<Parser> p(new Parser(str));
    p->set_quirks_mode(quirks_mode);
    std::unique_ptr<Values> vals(p->ParseValues(Property::BACKGROUND));
    if (vals.get() == nullptr || vals->size() == 0) {
      return nullptr;
    }
    Declaration background(Property::BACKGROUND, vals.release(), false);
    std::unique_ptr<Declarations> decls(new Declarations);
    Parser::ExpandBackground(background, decls.get());
    if (decls->size() == 0) {
      return nullptr;
    }
    return decls.release();
  }

  void TestBackgroundPosition(const string& str, const string& x,
                              const string& y) {
    std::unique_ptr<Declarations> decls(ParseAndExpandBackground(str));
    // Find and check position x and y values.
    bool found_x = false;
    bool found_y = false;
    for (Declarations::const_iterator iter = decls->begin();
         iter != decls->end(); ++iter) {
      Declaration* decl = *iter;
      switch (decl->prop()) {
        case Property::BACKGROUND_POSITION_X:
          EXPECT_EQ(x, decl->values()->get(0)->ToString());
          found_x = true;
          break;
        case Property::BACKGROUND_POSITION_Y:
          EXPECT_EQ(y, decl->values()->get(0)->ToString());
          found_y = true;
          break;
        default:
          break;
      }
    }
    EXPECT_TRUE(found_x);
    EXPECT_TRUE(found_y);
  }

  enum MethodToTest {
    PARSE_STYLESHEET,
    PARSE_CHARSET,
    EXTRACT_CHARSET,
  };

  void TrapEOF(CssStringPiece contents) { TrapEOF(contents, PARSE_STYLESHEET); }
  void TrapEOF(CssStringPiece contents, MethodToTest method) {
    int size = contents.size();
    if (size == 0) {
      // new char[0] doesn't seem to work correctly with ASAN (maybe it gets
      // optimized out?) So we use NULL, which shouldn't be dereferenced.
      CssStringPiece copy_contents(nullptr, 0);
      TryParse(copy_contents, method);
    } else {
      // We copy the data region of contents into  it's own buffer which is
      // not NULL-terminated. Therefore a single check past the end of the
      // buffer will be a buffer overflow.
      char* copy = new char[size];
      memcpy(copy, contents.data(), size);
      CssStringPiece copy_contents(copy, size);
      TryParse(copy_contents, method);
      delete[] copy;
    }
  }

  void TryParse(CssStringPiece contents, MethodToTest method) {
    Parser parser(contents);
    switch (method) {
      case PARSE_STYLESHEET:
        delete parser.ParseStylesheet();
        EXPECT_NE(Parser::kNoError, parser.errors_seen_mask());
        break;
      case PARSE_CHARSET:
        parser.ParseCharset();
        break;
      case EXTRACT_CHARSET:
        parser.ExtractCharset();
        break;
    }
  }

  const char* SkipPast(char delim, CssStringPiece input_text) {
    Parser p(input_text);
    EXPECT_TRUE(p.SkipPastDelimiter(delim)) << input_text;
    return p.in_;  // Note: This is a pointer into the buffer owned by caller.
  }

  void FailureSkipPast(char delim, CssStringPiece input_text) {
    Parser p(input_text);
    EXPECT_FALSE(p.SkipPastDelimiter(delim)) << input_text;
    EXPECT_TRUE(p.Done());
  }
};

TEST_F(ParserTest, ErrorNumber) {
  EXPECT_EQ(0, Parser::ErrorNumber(Parser::kUtf8Error));
  EXPECT_EQ(1, Parser::ErrorNumber(Parser::kDeclarationError));
  EXPECT_EQ(8, Parser::ErrorNumber(Parser::kRulesetError));
  EXPECT_EQ(14, Parser::ErrorNumber(Parser::kAtRuleError));
}

TEST_F(ParserTest, unescape) {
  // TODO(oschaaf): this line broke.
  // Invalid Unicode char.
  // TestUnescape("\\abcdef aabc", 8, ' ');
  TestUnescape("\\A", 2, 0xA);
  TestUnescape("\\A0b5C\r\n", 8, 0xa0b5C);
  TestUnescape("\\AB ", 4, 0xAB);
}

TEST_F(ParserTest, ident) {
  // We're a little more forgiving than the standard:
  //
  // In CSS 2.1, identifiers (including element names, classes, and
  // IDs in selectors) can contain only the characters [A-Za-z0-9]
  // and ISO 10646 characters U+00A1 and higher, plus the hyphen (-)
  // and the underscore (_); they cannot start with a digit, or a
  // hyphen followed by a digit. Only properties, values, units,
  // pseudo-classes, pseudo-elements, and at-rules may start with a
  // hyphen (-); other identifiers (e.g. element names, classes, or
  // IDs) may not. Identifiers can also contain escaped characters
  // and any ISO 10646 character as a numeric code (see next
  // item). For instance, the identifier "B&W?" may be written as
  // "B\&W\?" or "B\26 W\3F".
  TestIdent("abcd rexo\n", 4, "abcd");
  TestIdent("台灣華語", 12, "台灣華語");
  TestIdent("\\41\\42 \\43 \\44", 14, "ABCD");
  TestIdent("\\41\\42 \\43 \\44g'r,'rcg.,',", 15, "ABCDg");
  TestIdent("\\41\\42 \\43 \\44\r\ng'r,'rcg.,',", 17, "ABCDg");
  TestIdent("-blah-_67", 9, "-blah-_67");
  TestIdent("\\!\\&\\^\\*\\\\e", 11, "!&^*\\e");
}

TEST_F(ParserTest, string) {
  TestSstring("'ab\\'aoe\"\\'eo灣'灣", 17, "ab'aoe\"'eo灣");
  TestDstring("\"ab'aoe\\\"'eo灣\"灣", 16, "ab'aoe\"'eo灣");
  TestSstring("'ab\naoeu", 3, "ab");
  TestDstring("\"ab\naoeu", 3, "ab");
  TestDstring("\"ab\\\naoeu\"", 10, "abaoeu");
  // The other newlines.
  TestDstring("\"ab\raoeu", 3, "ab");
  TestDstring("\"ab\faoeu", 3, "ab");
  TestDstring("\"ab\\\raoeu\"", 10, "abaoeu");
  TestDstring("\"ab\\\faoeu\"", 10, "abaoeu");
  TestDstring("\"ab\\\r\naoeu\"", 11, "abaoeu");
}

// Text that cannot be read as it is written is kept as it is.
TEST_F(ParserTest, TextWithErrorsIsKept) {
  const char* const kDeclarations[] = {
      // A string that is ended by a newline.
      "a:'b\nc'", "a:'b\rc'", "a:'b\fc'",
      // Characters that our strings cannot hold: a control character, a
      // noncharacter and one past the end of Unicode.
      "a:'b\x01'", "a:url(b\x01)", "a:url(b\xef\xbf\xbf)", "a:'b\xef\xbf\xbf'",
      "a:url(b\\110000)", "a:'b\\110000'", "a:b\xef\xbf\xbf"};
  for (const char* declaration : kDeclarations) {
    SCOPED_TRACE(declaration);
    Parser p(declaration);
    p.set_preservation_mode(true);
    std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
    EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_LE(1, declarations->size());
    EXPECT_EQ(Property::UNPARSEABLE, declarations->at(0)->prop());
  }
}

// A quote or bracket in an address without quotes makes it invalid, up to the
// next closing parenthesis. The declaration after it is not affected.
TEST_F(ParserTest, InvalidUnquotedUrlIsKept) {
  for (const char* url : {"url(a\"b)", "url(a'b)", "url(a(b)", "url(a b')",
                          "url(a /*b)", "url(a\"\\)b)", "url(/**/\"b\")"}) {
    SCOPED_TRACE(url);
    const string text = string("c:") + url + ";color:red";
    Parser p(text);
    p.set_preservation_mode(true);
    std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
    EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(2, declarations->size());
    EXPECT_EQ(Property::UNPARSEABLE, declarations->at(0)->prop());
    EXPECT_EQ(Property::COLOR, declarations->at(1)->prop());
  }
  for (const char* url : {"url( a\\\"b\\(c )", "url(/*a*/b)", "url('a(b')"}) {
    SCOPED_TRACE(url);
    const string text = string("background-image:") + url;
    Parser p(text);
    std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
    ASSERT_EQ(1, declarations->size());
    ASSERT_EQ(1, declarations->at(0)->values()->size());
    EXPECT_EQ(Value::URI,
              declarations->at(0)->values()->at(0)->GetLexicalUnitType());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  }
}

TEST_F(ParserTest, ImportWithErrorInUrlIsKept) {
  for (const char* import : {"@import 'a\\110000';", "@import url(a\\110000);",
                             "@import 'a\x01';", "@import url(a\xff);"}) {
    SCOPED_TRACE(import);
    Parser p(import);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
    EXPECT_EQ(0, stylesheet->imports().size());
    ASSERT_EQ(1, stylesheet->rulesets().size());
    ASSERT_EQ(Ruleset::UNPARSED_REGION, stylesheet->ruleset(0).type());
    const CssStringPiece bytes =
        stylesheet->ruleset(0).unparsed_region()->bytes_in_original_buffer();
    EXPECT_EQ(import, string(bytes.data(), bytes.size()));
  }
}

TEST_F(ParserTest, anynum) {
  TestAnyNum("3.1415 4aone", 6, 3.1415, Value::NO_UNIT, false, "");
  TestAnyNum(".1415 4aone", 5, 0.1415, Value::NO_UNIT, true, ".1415");
  TestAnyNum("5 4aone", 1, 5, Value::NO_UNIT, true, "5");

  TestAnyNum("0.1415pt 4aone", 8, 0.1415, Value::PT, true, "0.1415");
  TestAnyNum(".1415pc 4aone", 7, 0.1415, Value::PC, true, ".1415");
  TestAnyNum("5s 4aone", 2, 5, Value::S, false, "");

  TestAnyNumOtherUnit("5sacks 4aone", 6, 5, "sacks");
  TestAnyNumOtherUnit("5灣 4aone", 4, 5, "灣");
}

TEST_F(ParserTest, anystring) {
  TestAnyIdent("none b c d e", 4, Identifier::NONE);
  TestAnyIdent("none; b c d e", 4, Identifier::NONE);
  TestAnyIdent("none  ; b c d e", 4, Identifier::NONE);
  TestAnyOtherIdent("a b c d e", 1, "a");
  TestAnyOtherIdent("a; b c d e", 1, "a");
  TestAnyOtherIdent("a  ; b c d e", 1, "a");
  TestAnyString("'ab\\'aoe\"\\'eo灣'灣  ; b c d e", 17, Value::STRING,
                "ab'aoe\"'eo灣");
}

TEST_F(ParserTest, color) {
  // allowed in quirks mode
  std::unique_ptr<Parser> a(new Parser("abCdEF brc.,aoek"));
  EXPECT_EQ(a->ParseColor().ToString(), "#abcdef");

  // not allowed in stanard compliant mode.
  a = std::make_unique<Parser>("abCdEF brc.,aoek");
  a->set_quirks_mode(false);
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // this is allowed
  a = std::make_unique<Parser>("#abCdEF brc.,aoek");
  a->set_quirks_mode(false);
  EXPECT_EQ(a->ParseColor().ToString(), "#abcdef");

  a = std::make_unique<Parser>("abC btneo");
  EXPECT_EQ(a->ParseColor().ToString(), "#aabbcc");

  // no longer allowed
  a = std::make_unique<Parser>("#white something");
  EXPECT_FALSE(a->ParseColor().IsDefined());

  a = std::make_unique<Parser>("#white something");
  a->set_quirks_mode(false);
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // this is allowed
  a = std::make_unique<Parser>("white something");
  EXPECT_EQ(a->ParseColor().ToString(), "#ffffff");

  a = std::make_unique<Parser>("white something");
  a->set_quirks_mode(false);
  EXPECT_EQ(a->ParseColor().ToString(), "#ffffff");

  // system color
  a = std::make_unique<Parser>("buttonface something");
  EXPECT_EQ(a->ParseColor().ToString(), "#ece9d8");

  // string patterns

  a = std::make_unique<Parser>("'abCdEF' brc.,aoek");
  EXPECT_EQ(a->ParseColor().ToString(), "#abcdef");

  a = std::make_unique<Parser>("'abCdEF' brc.,aoek");
  a->set_quirks_mode(false);
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // this is not allowed since color values must end on string boundary
  a = std::make_unique<Parser>("'#abCdEF brc'.,aoek");
  a->set_quirks_mode(false);
  EXPECT_FALSE(a->ParseColor().IsDefined());

  a = std::make_unique<Parser>("\"abC\" btneo");
  EXPECT_EQ(a->ParseColor().ToString(), "#aabbcc");

  // no longer allowed
  a = std::make_unique<Parser>("'#white' something");
  EXPECT_FALSE(a->ParseColor().IsDefined());

  a = std::make_unique<Parser>("'#white' something");
  a->set_quirks_mode(false);
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // this is allowed
  a = std::make_unique<Parser>("'white' something");
  EXPECT_EQ(a->ParseColor().ToString(), "#ffffff");

  a = std::make_unique<Parser>("'white' something");
  a->set_quirks_mode(false);
  EXPECT_EQ(a->ParseColor().ToString(), "#ffffff");

  // no longer allowed
  a = std::make_unique<Parser>("100%");
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // no longer allowed
  a = std::make_unique<Parser>("100px");
  EXPECT_FALSE(a->ParseColor().IsDefined());

  // this is allowed
  a = std::make_unique<Parser>("100");
  EXPECT_EQ(a->ParseColor().ToString(), "#110000");

  // should be parsed as a number
  a = std::make_unique<Parser>("100px");
  std::unique_ptr<Value> t(a->ParseAnyExpectingColor());
  EXPECT_EQ(Value::NUMBER, t->GetLexicalUnitType());
  EXPECT_EQ("100px", t->ToString());

  a = std::make_unique<Parser>("rgb(12,25,30)");
  t.reset(a->ParseAny());
  EXPECT_EQ(t->GetColorValue().ToString(), "#0c191e");

  a = std::make_unique<Parser>("rgb( 12% , 25%, 30%)");
  t.reset(a->ParseAny());
  EXPECT_EQ(t->GetColorValue().ToString(), "#1e3f4c");

  a = std::make_unique<Parser>("rgb( 12% , 25% 30%)");
  t.reset(a->ParseAny());
  EXPECT_FALSE(t.get());

  // Parsed as color in quirks-mode.
  a = std::make_unique<Parser>("0000ff");
  t.reset(a->ParseAnyExpectingColor());
  EXPECT_EQ(Value::COLOR, t->GetLexicalUnitType());
  EXPECT_EQ("#0000ff", t->ToString());
  EXPECT_EQ(Parser::kNoError, a->errors_seen_mask());

  // Parsed as dimension in standards-mode.
  a = std::make_unique<Parser>("0000ff");
  a->set_quirks_mode(false);
  t.reset(a->ParseAnyExpectingColor());
  EXPECT_EQ(Value::NUMBER, t->GetLexicalUnitType());
  EXPECT_EQ("0ff", t->ToString());
  EXPECT_EQ(Parser::kNoError, a->errors_seen_mask());

  // Original preserved in preservation-mode + standards-mode.
  a = std::make_unique<Parser>("0000ff");
  a->set_quirks_mode(false);
  a->set_preservation_mode(true);
  t.reset(a->ParseAnyExpectingColor());
  EXPECT_EQ(Value::NUMBER, t->GetLexicalUnitType());
  EXPECT_EQ("0ff", t->ToString());
  // ValueError assures that we will preserve the original string.
  EXPECT_EQ(Parser::kValueError, a->errors_seen_mask());
}

TEST_F(ParserTest, url) {
  std::unique_ptr<Parser> a(new Parser("url(blah)"));
  std::unique_ptr<Value> t(a->ParseAny());

  EXPECT_EQ(Value::URI, t->GetLexicalUnitType());
  EXPECT_EQ("blah", UnicodeTextToUTF8(t->GetStringValue()));

  a = std::make_unique<Parser>("url( blah )");
  t.reset(a->ParseAny());

  EXPECT_EQ(Value::URI, t->GetLexicalUnitType());
  EXPECT_EQ("blah", UnicodeTextToUTF8(t->GetStringValue()));

  a = std::make_unique<Parser>("url( blah extra)");
  t.reset(a->ParseAny());

  EXPECT_EQ(static_cast<Value*>(nullptr), t.get());
}

TEST_F(ParserTest, rect) {
  // rect can be either comma or space delimited
  std::unique_ptr<Parser> a(new Parser("rect( 12,  10,auto  200px)"));
  std::unique_ptr<Value> t(a->ParseAny());

  EXPECT_EQ(Value::RECT, t->GetLexicalUnitType());
  ASSERT_EQ(4, t->GetParameters()->size());
  EXPECT_EQ(Value::NUMBER, t->GetParameters()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(12, t->GetParameters()->get(0)->GetIntegerValue());
  EXPECT_EQ(Value::IDENT, t->GetParameters()->get(2)->GetLexicalUnitType());
  EXPECT_EQ(Identifier::AUTO,
            t->GetParameters()->get(2)->GetIdentifier().ident());

  a = std::make_unique<Parser>("rect(auto)");
  t.reset(a->ParseAny());

  EXPECT_EQ(static_cast<Value*>(nullptr), t.get());

  a = std::make_unique<Parser>("rect()");
  t.reset(a->ParseAny());

  EXPECT_EQ(static_cast<Value*>(nullptr), t.get());

  a = std::make_unique<Parser>("rect(13 10 auto 4)");
  t.reset(a->ParseAny());

  EXPECT_EQ(13, t->GetParameters()->get(0)->GetIntegerValue());

  a = std::make_unique<Parser>("rect(14,10,1,2)");
  t.reset(a->ParseAny());

  EXPECT_EQ(14, t->GetParameters()->get(0)->GetIntegerValue());

  a = std::make_unique<Parser>("rect(15 10 1)");
  t.reset(a->ParseAny());

  EXPECT_EQ(static_cast<Value*>(nullptr), t.get());

  a = std::make_unique<Parser>("rect(16 10 1 2 3)");
  t.reset(a->ParseAny());

  EXPECT_EQ(static_cast<Value*>(nullptr), t.get());
}

TEST_F(ParserTest, background) {
  std::unique_ptr<Declarations> decls(ParseAndExpandBackground("#333"));

  EXPECT_EQ(6, decls->size());

  decls.reset(ParseAndExpandBackground("fff"));
  EXPECT_TRUE(decls.get());
  // Not valid for quirks_mode=false
  EXPECT_FALSE(ParseAndExpandBackground("fff", false));

  decls.reset(ParseAndExpandBackground("fff000"));
  EXPECT_TRUE(decls.get());
  // Not valid for quirks_mode=false
  EXPECT_FALSE(ParseAndExpandBackground("fff000", false));

  // This should now be parsed as background position instead of color.
  decls.reset(ParseAndExpandBackground("100%"));
  ASSERT_TRUE(decls.get());
  ASSERT_EQ(6, decls->size());
  EXPECT_EQ(Property::BACKGROUND_COLOR, decls->get(0)->prop());
  EXPECT_EQ(Identifier::TRANSPARENT,
            decls->get(0)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Property::BACKGROUND_POSITION_X, decls->get(4)->prop());
  EXPECT_EQ("100%", decls->get(4)->values()->get(0)->ToString());

  EXPECT_FALSE(ParseAndExpandBackground(""));
  EXPECT_FALSE(ParseAndExpandBackground(";"));
  EXPECT_FALSE(ParseAndExpandBackground("\"string\""));
  EXPECT_FALSE(ParseAndExpandBackground("normal"));

  decls.reset(ParseAndExpandBackground("inherit"));
  ASSERT_EQ(6, decls->size());
  for (int i = 0; i < 6; ++i) {
    EXPECT_EQ(Identifier::INHERIT,
              decls->get(i)->values()->get(0)->GetIdentifier().ident());
  }

  EXPECT_FALSE(ParseAndExpandBackground("inherit none"));
  EXPECT_FALSE(ParseAndExpandBackground("none inherit"));

  decls.reset(ParseAndExpandBackground("none"));
  EXPECT_EQ(Identifier::TRANSPARENT,
            decls->get(0)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::NONE,
            decls->get(1)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::REPEAT,
            decls->get(2)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::SCROLL,
            decls->get(3)->values()->get(0)->GetIdentifier().ident());

  decls.reset(ParseAndExpandBackground("fixed"));
  EXPECT_EQ(Identifier::FIXED,
            decls->get(3)->values()->get(0)->GetIdentifier().ident());

  decls.reset(ParseAndExpandBackground("transparent"));
  EXPECT_EQ(Identifier::TRANSPARENT,
            decls->get(0)->values()->get(0)->GetIdentifier().ident());

  // IE specific. Firefox should bail out.
  decls.reset(ParseAndExpandBackground("none url(abc)"));
  EXPECT_EQ(Value::URI, decls->get(1)->values()->get(0)->GetLexicalUnitType());

  decls.reset(ParseAndExpandBackground("none red fixed"));
  EXPECT_EQ("#ff0000",
            decls->get(0)->values()->get(0)->GetColorValue().ToString());
  EXPECT_EQ(Identifier::NONE,
            decls->get(1)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::FIXED,
            decls->get(3)->values()->get(0)->GetIdentifier().ident());

  // The rest are position tests
  TestBackgroundPosition("none", "0%", "0%");
  TestBackgroundPosition("10", "10", "50%");
  TestBackgroundPosition("10 20%", "10", "20%");
  TestBackgroundPosition("10 100%", "10", "100%");
  TestBackgroundPosition("top left", "left", "top");
  TestBackgroundPosition("left top", "left", "top");
  TestBackgroundPosition("bottom", "50%", "bottom");
  TestBackgroundPosition("bottom center", "center", "bottom");
  TestBackgroundPosition("center bottom", "center", "bottom");
  TestBackgroundPosition("left", "left", "50%");
  TestBackgroundPosition("left center", "left", "center");
  TestBackgroundPosition("center left", "left", "center");
  TestBackgroundPosition("center", "center", "50%");
  TestBackgroundPosition("center center", "center", "center");
  TestBackgroundPosition("center 30%", "center", "30%");
  TestBackgroundPosition("30% center", "30%", "center");
  TestBackgroundPosition("30% bottom", "30%", "bottom");
  TestBackgroundPosition("left 30%", "left", "30%");
  TestBackgroundPosition("30% left", "left", "30%");
  // IE specific
  TestBackgroundPosition("30% 20% 50%", "30%", "20%");
  TestBackgroundPosition("bottom center right", "center", "bottom");
  TestBackgroundPosition("bottom right top", "right", "bottom");
  TestBackgroundPosition("bottom top right", "right", "top");
  TestBackgroundPosition("top right left", "right", "top");
  TestBackgroundPosition("right left top", "left", "top");
}

TEST_F(ParserTest, font_family) {
  std::unique_ptr<Parser> a(
      new Parser(" Arial font, 'Sans', system, menu new "));
  std::unique_ptr<Values> t(new Values);

  EXPECT_TRUE(a->ParseFontFamily(t.get()));
  ASSERT_EQ(4, t->size());
  EXPECT_EQ(Value::IDENT, t->get(0)->GetLexicalUnitType());
  EXPECT_EQ("Arial font", UnicodeTextToUTF8(t->get(0)->GetIdentifierText()));
  EXPECT_EQ(Value::STRING, t->get(1)->GetLexicalUnitType());
  EXPECT_EQ("system", UnicodeTextToUTF8(t->get(2)->GetIdentifierText()));
  EXPECT_EQ("menu new", UnicodeTextToUTF8(t->get(3)->GetIdentifierText()));

  a = std::make_unique<Parser>("Verdana 3");
  t = std::make_unique<Values>();
  EXPECT_FALSE(a->ParseFontFamily(t.get()));

  a = std::make_unique<Parser>("Verdana :");
  t = std::make_unique<Values>();
  EXPECT_FALSE(a->ParseFontFamily(t.get()));

  a = std::make_unique<Parser>("Verdana ;");
  t = std::make_unique<Values>();
  EXPECT_TRUE(a->ParseFontFamily(t.get()));
  ASSERT_EQ(1, t->size());
  EXPECT_EQ(Value::IDENT, t->get(0)->GetLexicalUnitType());
  EXPECT_EQ("Verdana", UnicodeTextToUTF8(t->get(0)->GetIdentifierText()));

  // Legal base example.
  std::unique_ptr<Declarations> d;
  a = std::make_unique<Parser>("font-family: foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  ASSERT_EQ(1, d->size());
  EXPECT_EQ(1, d->at(0)->values()->size());

  // Illegal leading comma.
  a = std::make_unique<Parser>("font-family: ,foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  // Illegal trailing comma.
  a = std::make_unique<Parser>("font-family: foo,");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  // Legal empty string with separating comma.
  a = std::make_unique<Parser>("font-family: '',foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  ASSERT_EQ(1, d->size());
  EXPECT_EQ(2, d->at(0)->values()->size());

  // Illegal empty elements in comma-separated list.
  a = std::make_unique<Parser>("font-family: '',,foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  // Fonts must be comma separated.
  a = std::make_unique<Parser>("font-family: 'bar' foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  a = std::make_unique<Parser>("font-family: 'bar' 'foo'");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  a = std::make_unique<Parser>("font-family: bar 'foo'");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());

  a = std::make_unique<Parser>("font-family: 'bar'foo");
  d.reset(a->ParseRawDeclarations());
  ASSERT_TRUE(nullptr != d.get());
  EXPECT_EQ(0, d->size());
}

TEST_F(ParserTest, font) {
  std::unique_ptr<Parser> a(new Parser("font: caption"));
  std::unique_ptr<Declarations> declarations(a->ParseDeclarations());
  const char expected_caption_expansion[] =
      "font: caption; "
      "font-style: normal; "
      "font-variant: normal; "
      "font-weight: normal; "
      "font-size: 10.6667px; "
      "line-height: normal; "
      "font-family: caption";
  EXPECT_EQ(expected_caption_expansion, declarations->ToString());

  a = std::make_unique<Parser>("font: inherit");
  declarations.reset(a->ParseDeclarations());
  const char expected_inherit_expansion[] =
      "font: inherit; "
      "font-style: inherit; "
      "font-variant: inherit; "
      "font-weight: inherit; "
      "font-size: inherit; "
      "line-height: inherit; "
      "font-family: inherit";
  EXPECT_EQ(expected_inherit_expansion, declarations->ToString());

  a = std::make_unique<Parser>("normal 10px /120% Arial 'Sans'");
  std::unique_ptr<Values> t(a->ParseFont());
  EXPECT_TRUE(nullptr == t.get());

  a = std::make_unique<Parser>("normal 10px /120% Arial, 'Sans'");
  t.reset(a->ParseFont());
  ASSERT_EQ(7, t->size());
  EXPECT_DOUBLE_EQ(10, t->get(3)->GetFloatValue());
  EXPECT_EQ(Value::PERCENT, t->get(4)->GetDimension());

  a = std::make_unique<Parser>("italic 10px Arial, Sans");
  t.reset(a->ParseFont());
  ASSERT_EQ(7, t->size());
  EXPECT_DOUBLE_EQ(10, t->get(3)->GetFloatValue());
  EXPECT_EQ(Identifier::NORMAL, t->get(4)->GetIdentifier().ident());

  a = std::make_unique<Parser>("SMALL-caps normal x-large Arial");
  t.reset(a->ParseFont());
  ASSERT_EQ(6, t->size());
  EXPECT_EQ(Identifier::NORMAL, t->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::SMALL_CAPS, t->get(1)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::X_LARGE, t->get(3)->GetIdentifier().ident());
  EXPECT_EQ(Identifier::NORMAL, t->get(4)->GetIdentifier().ident());

  a = std::make_unique<Parser>("bolder 100 120 Arial");
  t.reset(a->ParseFont());
  ASSERT_EQ(6, t->size());
  EXPECT_EQ(100, t->get(2)->GetIntegerValue());
  EXPECT_EQ(120, t->get(3)->GetIntegerValue());
  EXPECT_EQ(Identifier::NORMAL, t->get(4)->GetIdentifier().ident());

  a = std::make_unique<Parser>("10px normal");
  t.reset(a->ParseFont());
  ASSERT_EQ(6, t->size());
  EXPECT_EQ(10, t->get(3)->GetIntegerValue());
  EXPECT_EQ(Identifier::NORMAL, t->get(5)->GetIdentifier().ident());

  a = std::make_unique<Parser>("normal 10px ");
  t.reset(a->ParseFont());
  EXPECT_EQ(5, t->size()) << "missing font-family should be allowed";

  a = std::make_unique<Parser>("10px/12pt ");
  t.reset(a->ParseFont());
  EXPECT_EQ(5, t->size()) << "missing font-family should be allowed";

  a = std::make_unique<Parser>("menu 10px");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get())
      << "system font with extra value";

  a = std::make_unique<Parser>("Arial, menu ");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get()) << "missing font-size";

  a = std::make_unique<Parser>("transparent 10px ");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get()) << "unknown property";

  a = std::make_unique<Parser>("normal / 10px Arial");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get())
      << "line-height without font-size";

  a = std::make_unique<Parser>("normal 10px/ Arial");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get())
      << "slash without line-height";

  a = std::make_unique<Parser>("normal 10px Arial #333");
  t.reset(a->ParseFont());
  EXPECT_EQ(static_cast<Values*>(nullptr), t.get()) << "invalid type";
}

TEST_F(ParserTest, numbers) {
  std::unique_ptr<Parser> p;
  std::unique_ptr<Value> v;

  p = std::make_unique<Parser>("1");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1, v->GetIntegerValue());
  EXPECT_EQ(Value::NO_UNIT, v->GetDimension());
  EXPECT_TRUE(p->Done());

  p = std::make_unique<Parser>("1;");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1, v->GetIntegerValue());
  EXPECT_EQ(Value::NO_UNIT, v->GetDimension());
  EXPECT_EQ(';', *p->in_);

  p = std::make_unique<Parser>("3vm;");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(3, v->GetIntegerValue());
  EXPECT_EQ(Value::VM, v->GetDimension());
  EXPECT_EQ(';', *p->in_);

  p = std::make_unique<Parser>("1em;");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1, v->GetIntegerValue());
  EXPECT_EQ(Value::EM, v->GetDimension());
  EXPECT_EQ(';', *p->in_);

  p = std::make_unique<Parser>("1.1em;");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1.1, v->GetFloatValue());
  EXPECT_EQ(Value::EM, v->GetDimension());
  EXPECT_EQ(';', *p->in_);

  p = std::make_unique<Parser>(".1");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(.1, v->GetFloatValue());
  EXPECT_EQ(Value::NO_UNIT, v->GetDimension());
  EXPECT_TRUE(p->Done());

  // Note: 1.em is *not* parsed as 1.0em, instead it needs to be parsed as
  // INT(1) DELIM(.) IDENT(em)
  p = std::make_unique<Parser>("1.em;");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1, v->GetIntegerValue());
  EXPECT_EQ(Value::NO_UNIT, v->GetDimension());  // Unit is not parsed.
  EXPECT_EQ('.', *p->in_);                       // Parsing ends on dot.

  // Make sure this also works if file ends with dot.
  p = std::make_unique<Parser>("1.");
  v.reset(p->ParseNumber());
  ASSERT_EQ(Value::NUMBER, v->GetLexicalUnitType());
  EXPECT_EQ(1, v->GetIntegerValue());
  EXPECT_EQ(Value::NO_UNIT, v->GetDimension());
  EXPECT_EQ('.', *p->in_);
}

TEST_F(ParserTest, values) {
  std::unique_ptr<Parser> a(new Parser(
      "rgb(12,25,30) url(blah) url('blah.png') 12% !important 'arial'"));
  std::unique_ptr<Values> t(a->ParseValues(Property::OTHER));

  ASSERT_EQ(4, t->size());
  EXPECT_EQ(Value::COLOR, t->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Value::URI, t->get(1)->GetLexicalUnitType());
  EXPECT_EQ(Value::URI, t->get(2)->GetLexicalUnitType());
  EXPECT_EQ(Value::NUMBER, t->get(3)->GetLexicalUnitType());
  EXPECT_EQ(Value::PERCENT, t->get(3)->GetDimension());

  a = std::make_unique<Parser>(
      "rgb( 12,  25,30) @ignored  url( blah  )"
      " rect(12 10 auto 200px)"
      " { should be {nested }discarded } ident;");
  t.reset(a->ParseValues(Property::OTHER));

  ASSERT_EQ(4, t->size());
  EXPECT_EQ(Value::COLOR, t->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Value::URI, t->get(1)->GetLexicalUnitType());
  EXPECT_EQ(Value::RECT, t->get(2)->GetLexicalUnitType());
  EXPECT_EQ(Value::IDENT, t->get(3)->GetLexicalUnitType());
  EXPECT_EQ("ident", UnicodeTextToUTF8(t->get(3)->GetIdentifierText()));

  // test value copy constructor.
  std::unique_ptr<Value> val(new Value(*(t->get(2))));
  EXPECT_EQ(Value::RECT, val->GetLexicalUnitType());
  ASSERT_EQ(4, val->GetParameters()->size());
  EXPECT_EQ(Value::NUMBER, val->GetParameters()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(12, val->GetParameters()->get(0)->GetIntegerValue());
  EXPECT_EQ(Value::IDENT, val->GetParameters()->get(2)->GetLexicalUnitType());
  EXPECT_EQ("auto", UnicodeTextToUTF8(
                        val->GetParameters()->get(2)->GetIdentifierText()));
}

TEST_F(ParserTest, SkipCornerCases) {
  // Comments are not nested.
  std::unique_ptr<Parser> p(new Parser("\f /* foobar /* */ foobar */"));
  p->SkipSpace();
  EXPECT_STREQ("foobar */", p->in_);

  // Proper nesting. Ignore escaped closing chars.
  p = std::make_unique<Parser>(
      "{[ (]}) foo\\]\\}bar ] \\} } Now it's closed. }");
  EXPECT_TRUE(p->SkipMatching());
  EXPECT_STREQ(" Now it's closed. }", p->in_);

  // Ignore closing chars in comments and strings.
  p = std::make_unique<Parser>(
      "[/*]*/ 'fake ]' () { \"also fake }\" ]} ] Finally.");
  EXPECT_TRUE(p->SkipMatching());
  EXPECT_STREQ(" Finally.", p->in_);

  // False on unclosed.
  p = std::make_unique<Parser>("(");
  EXPECT_FALSE(p->SkipMatching());
  EXPECT_STREQ("", p->in_);

  p = std::make_unique<Parser>("foo({[)]}, bar\\)(), ')', /*)*/,), baz");
  EXPECT_TRUE(p->SkipPastDelimiter(','));
  EXPECT_STREQ(" baz", p->in_);

  p = std::make_unique<Parser>("{[](} f\\(oo)} @rule bar");
  EXPECT_TRUE(p->SkipToNextAny());
  EXPECT_STREQ("bar", p->in_);

  // First {} block ends @media statement.
  p = std::make_unique<Parser>(
      "not all and (color), print { .a { color: red; } } "
      ".b { color: green; }");
  EXPECT_TRUE(p->SkipToAtRuleEnd());
  EXPECT_STREQ(" .b { color: green; }", p->in_);

  // But not nested inside parentheses.
  p = std::make_unique<Parser>(
      "and(\"don't\" { stop, here }) { } .b { color: green; }");
  EXPECT_TRUE(p->SkipToAtRuleEnd());
  EXPECT_STREQ(" .b { color: green; }", p->in_);

  // ; technically also ends a @media statement.
  p = std::make_unique<Parser>("screen; .a { color: red; }");
  EXPECT_TRUE(p->SkipToAtRuleEnd());
  EXPECT_STREQ(" .a { color: red; }", p->in_);

  // Or it runs to EOF.
  p = std::make_unique<Parser>("screen and (color, print");
  EXPECT_FALSE(p->SkipToAtRuleEnd());
  EXPECT_STREQ("", p->in_);

  // Commas separate each media query.
  p = std::make_unique<Parser>(
      "not all and (color), print { .a { color: red; } }");
  p->SkipToMediaQueryEnd();
  EXPECT_STREQ(", print { .a { color: red; } }", p->in_);

  // But not nested inside parentheses.
  p = std::make_unique<Parser>("and(\"don't\", stop, here), screen { }");
  p->SkipToMediaQueryEnd();
  EXPECT_STREQ(", screen { }", p->in_);

  // { also signals end of media query.
  p = std::make_unique<Parser>("screen { .a { color: red; } }");
  p->SkipToMediaQueryEnd();
  EXPECT_STREQ("{ .a { color: red; } }", p->in_);

  // ; technically also ends a media query.
  p = std::make_unique<Parser>("screen; .a { color: red; }");
  p->SkipToMediaQueryEnd();
  EXPECT_STREQ("; .a { color: red; }", p->in_);

  // Or it runs to EOF.
  p = std::make_unique<Parser>("screen and (color, print");
  p->SkipToMediaQueryEnd();
  EXPECT_STREQ("", p->in_);
}

TEST_F(ParserTest, SkipMatching) {
  static const char* truetestcases[] = {
      "{{{{}}}} serif",
      "{ {  { {  }    }   }    } serif",  // whitespace
      "{@ident1{{ @ident {}}}} serif",    // @-idents
      "{{ident{{}ident2}}} serif",        // idents
  };
  for (int i = 0; i < arraysize(truetestcases); ++i) {
    SCOPED_TRACE(truetestcases[i]);
    Parser p(truetestcases[i]);
    EXPECT_TRUE(p.SkipMatching());
    Values values;
    EXPECT_TRUE(p.ParseFontFamily(&values));
    ASSERT_EQ(1, values.size());
    EXPECT_EQ(Value::IDENT, values.get(0)->GetLexicalUnitType());
    EXPECT_EQ("serif", UnicodeTextToUTF8(values.get(0)->GetIdentifierText()));
  }

  static const char* falsetestcases[] = {
      "{{{{}}} serif",    // too many opens
      "{{{{}}}}} serif",  // too many closes
      "{{{{}}}}}",        // no tokenxs
  };
  for (int i = 0; i < arraysize(falsetestcases); ++i) {
    SCOPED_TRACE(falsetestcases[i]);
    Parser p(falsetestcases[i]);
    p.SkipMatching();
    Values values;
    p.ParseFontFamily(&values);
    EXPECT_EQ(0, values.size());
  }
}

TEST_F(ParserTest, declarations) {
  std::unique_ptr<Parser> a(
      new Parser("color: #333; line-height: 1.3;"
                 "text-align: justify; font-family: \"Gill Sans MT\","
                 "\"Gill Sans\", GillSans, Arial, Helvetica, sans-serif"));
  std::unique_ptr<Declarations> t(a->ParseDeclarations());

  // Declarations is a vector of Declaration, and we go through them:
  ASSERT_EQ(4, t->size());
  EXPECT_EQ(Property::COLOR, t->get(0)->prop());
  EXPECT_EQ(Property::LINE_HEIGHT, t->get(1)->prop());
  EXPECT_EQ(Property::TEXT_ALIGN, t->get(2)->prop());
  EXPECT_EQ(Property::FONT_FAMILY, t->get(3)->prop());

  ASSERT_EQ(1, t->get(0)->values()->size());
  EXPECT_EQ(Value::COLOR, t->get(0)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("#333333", t->get(0)->values()->get(0)->GetColorValue().ToString());

  ASSERT_EQ(6, t->get(3)->values()->size());
  EXPECT_EQ(Value::STRING, t->get(3)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("Gill Sans MT",
            UnicodeTextToUTF8(t->get(3)->values()->get(0)->GetStringValue()));

  a = std::make_unique<Parser>(
      "background-color: 333; color: \"abcdef\";"
      "background-color: #red; color: \"white\";"
      "background-color: rgb(255, 10%, 10)");
  t.reset(a->ParseDeclarations());

  ASSERT_EQ(4, t->size()) << "#red is not valid";
  EXPECT_EQ(Property::BACKGROUND_COLOR, t->get(0)->prop());
  EXPECT_EQ(Property::COLOR, t->get(1)->prop());
  EXPECT_EQ(Property::COLOR, t->get(2)->prop());
  EXPECT_EQ(Property::BACKGROUND_COLOR, t->get(3)->prop());
  ASSERT_EQ(1, t->get(0)->values()->size());
  EXPECT_EQ(Value::COLOR, t->get(0)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("#333333", t->get(0)->values()->get(0)->GetColorValue().ToString());
  ASSERT_EQ(1, t->get(1)->values()->size());
  EXPECT_EQ(Value::COLOR, t->get(1)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("#abcdef", t->get(1)->values()->get(0)->GetColorValue().ToString());
  ASSERT_EQ(1, t->get(2)->values()->size());
  EXPECT_EQ(Value::COLOR, t->get(2)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("#ffffff", t->get(2)->values()->get(0)->GetColorValue().ToString());
  ASSERT_EQ(1, t->get(3)->values()->size());
  EXPECT_EQ(Value::COLOR, t->get(3)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("#ff190a", t->get(3)->values()->get(0)->GetColorValue().ToString());

  // expand background
  a = std::make_unique<Parser>("background: #333 fixed no-repeat; ");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(7, t->size());
  EXPECT_EQ(Property::BACKGROUND, t->get(0)->prop());
  EXPECT_EQ(3, t->get(0)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_COLOR, t->get(1)->prop());
  EXPECT_EQ(1, t->get(1)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_IMAGE, t->get(2)->prop());
  EXPECT_EQ(1, t->get(2)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_REPEAT, t->get(3)->prop());
  EXPECT_EQ(1, t->get(3)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_ATTACHMENT, t->get(4)->prop());
  EXPECT_EQ(1, t->get(4)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_POSITION_X, t->get(5)->prop());
  EXPECT_EQ(1, t->get(5)->values()->size());
  EXPECT_EQ(Property::BACKGROUND_POSITION_Y, t->get(6)->prop());
  EXPECT_EQ(1, t->get(6)->values()->size());

  // expand font
  a = std::make_unique<Parser>(
      "font: small-caps 24px Arial, 'Sans', monospace; ");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(7, t->size());
  EXPECT_EQ(Property::FONT, t->get(0)->prop());
  EXPECT_EQ(8, t->get(0)->values()->size());
  EXPECT_EQ(Property::FONT_STYLE, t->get(1)->prop());
  EXPECT_EQ(Property::FONT_VARIANT, t->get(2)->prop());
  EXPECT_EQ(Property::FONT_WEIGHT, t->get(3)->prop());
  EXPECT_EQ(Property::FONT_SIZE, t->get(4)->prop());
  EXPECT_EQ(Property::LINE_HEIGHT, t->get(5)->prop());
  EXPECT_EQ(Property::FONT_FAMILY, t->get(6)->prop());
  ASSERT_EQ(3, t->get(6)->values()->size());
  EXPECT_EQ("monospace", UnicodeTextToUTF8(
                             t->get(6)->values()->get(2)->GetIdentifierText()));

  a = std::make_unique<Parser>("{font-size: #333; color:red");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(0, t->size());

  a = std::make_unique<Parser>("{font-size: #333; color:red");
  a->set_quirks_mode(false);
  t.reset(a->ParseDeclarations());
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("font-size {background: #333; color:red");
  t.reset(a->ParseDeclarations());
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("font-size {background: #333; color:red");
  a->set_quirks_mode(false);
  t.reset(a->ParseDeclarations());
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("font-size }background: #333; color:red");
  t.reset(a->ParseDeclarations());
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("font-size }background: #333; color:red");
  a->set_quirks_mode(false);
  t.reset(a->ParseDeclarations());
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("top:1px; {font-size: #333; color:red}");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(1, t->size());
  EXPECT_EQ(Property::TOP, t->get(0)->prop());

  a = std::make_unique<Parser>("top:1px; {font-size: #333; color:red}");
  a->set_quirks_mode(false);
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(1, t->size());
  EXPECT_EQ(Property::TOP, t->get(0)->prop());

  // First, the unterminated string should be closed at the new line.
  // A string at the start of a declaration is yet-another parse error,
  // so the recovery should skip to the first ';' after the string end,
  // which would be the one after height: (since the one after the width is
  // inside the string).
  a = std::make_unique<Parser>(
      "display:block; 'width: 100%;\n height: 100%; color:red");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(2, t->size());
  EXPECT_EQ(Property::DISPLAY, t->get(0)->prop());
  EXPECT_EQ(Property::COLOR, t->get(1)->prop());

  // Make sure we count {} when doing recovery
  a = std::make_unique<Parser>(
      "display:block; 'width: 100%;\n {height: 100%; color:red}; top: 1px");
  t.reset(a->ParseDeclarations());
  ASSERT_EQ(2, t->size());
  EXPECT_EQ(Property::DISPLAY, t->get(0)->prop());
  EXPECT_EQ(Property::TOP, t->get(1)->prop());
}

TEST_F(ParserTest, illegal_constructs) {
  std::unique_ptr<Parser> a(new Parser("width: {$width}"));
  std::unique_ptr<Declarations> t(a->ParseDeclarations());

  // From CSS2.1 spec http://www.w3.org/TR/CSS2/syndata.html#parsing-errors:
  //   User agents must ignore a declaration with an illegal value.
  EXPECT_EQ(0, t->size());

  a = std::make_unique<Parser>("font-family: \"Gill Sans MT;");
  t.reset(a->ParseDeclarations());

  ASSERT_EQ(1, t->size());
  EXPECT_EQ(Property::FONT_FAMILY, t->get(0)->prop());
  ASSERT_EQ(1, t->get(0)->values()->size());
  EXPECT_EQ(Value::STRING, t->get(0)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("Gill Sans MT;",
            UnicodeTextToUTF8(t->get(0)->values()->get(0)->GetStringValue()));

  a = std::make_unique<Parser>("font-family: 'Gill Sans MT");
  t.reset(a->ParseDeclarations());

  ASSERT_EQ(1, t->size());
  EXPECT_EQ(Property::FONT_FAMILY, t->get(0)->prop());
  ASSERT_EQ(1, t->get(0)->values()->size());
  EXPECT_EQ(Value::STRING, t->get(0)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ("Gill Sans MT",
            UnicodeTextToUTF8(t->get(0)->values()->get(0)->GetStringValue()));
}

TEST_F(ParserTest, value_validation) {
  std::unique_ptr<Parser> a(new Parser("width: {$width}"));
  std::unique_ptr<Declarations> t(a->ParseDeclarations());

  // Let's take border-color as an example. It only accepts color and the
  // transparent keyword in particular (and inherit is a common one).
  a = std::make_unique<Parser>(
      "border-color: \"string\"; "
      "border-color: url(\"abc\"); "
      "border-color: 12345; "
      "border-color: none; "
      "border-color: inherited; "
      "border-color: red; "
      "border-color: #123456; "
      "border-color: transparent; "
      "border-color: inherit; "
      "border-color: unknown; ");
  t.reset(a->ParseDeclarations());

  ASSERT_EQ(10, t->size());
  EXPECT_EQ(Value::COLOR, t->get(5)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Value::COLOR, t->get(6)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Value::IDENT, t->get(7)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Identifier::TRANSPARENT,
            t->get(7)->values()->get(0)->GetIdentifier().ident());
  EXPECT_EQ(Value::IDENT, t->get(8)->values()->get(0)->GetLexicalUnitType());
  EXPECT_EQ(Identifier::INHERIT,
            t->get(8)->values()->get(0)->GetIdentifier().ident());
}

TEST_F(ParserTest, universalselector) {
  Parser p("*");
  std::unique_ptr<SimpleSelectors> t(p.ParseSimpleSelectors(false));

  EXPECT_EQ(SimpleSelectors::NONE, t->combinator());
  ASSERT_EQ(1, t->size());
  EXPECT_EQ(SimpleSelector::UNIVERSAL, t->get(0)->type());
}

TEST_F(ParserTest, universalselectorcondition) {
  std::unique_ptr<Parser> a(new Parser(" *[foo=bar]"));
  std::unique_ptr<SimpleSelectors> t(a->ParseSimpleSelectors(true));

  EXPECT_EQ(SimpleSelectors::DESCENDANT, t->combinator());
  ASSERT_EQ(2, t->size());
  EXPECT_EQ(SimpleSelector::UNIVERSAL, t->get(0)->type());
  EXPECT_EQ(SimpleSelector::EXACT_ATTRIBUTE, t->get(1)->type());

  a = std::make_unique<Parser>(" *[foo=");
  t.reset(a->ParseSimpleSelectors(true));

  // This is not a valid selector.
  EXPECT_FALSE(t.get());
}

TEST_F(ParserTest, comment_breaking_descendant_combinator) {
  Parser p(" a b/*foo*/c /*foo*/d/*foo*/ e { }");
  std::unique_ptr<Ruleset> t(p.ParseRuleset());

  ASSERT_EQ(1, t->selectors().size());
  const Selector* s = t->selectors().get(0);
  ASSERT_EQ(5, s->size());
  EXPECT_EQ(SimpleSelectors::NONE, s->get(0)->combinator());
  EXPECT_EQ(SimpleSelectors::DESCENDANT, s->get(1)->combinator());
  EXPECT_EQ(SimpleSelectors::DESCENDANT, s->get(2)->combinator());
  EXPECT_EQ(SimpleSelectors::DESCENDANT, s->get(3)->combinator());
  EXPECT_EQ(SimpleSelectors::DESCENDANT, s->get(4)->combinator());
}

TEST_F(ParserTest, comment_breaking_child_combinator) {
  Parser p(" a >b/*f>oo*/>c /*fo>o*/>d/*f>oo*/ > e>f { }");
  std::unique_ptr<Ruleset> t(p.ParseRuleset());

  ASSERT_EQ(1, t->selectors().size());
  const Selector* s = t->selectors().get(0);
  ASSERT_EQ(6, s->size());
  EXPECT_EQ(SimpleSelectors::NONE, s->get(0)->combinator());
  EXPECT_EQ(SimpleSelectors::CHILD, s->get(1)->combinator());
  EXPECT_EQ(SimpleSelectors::CHILD, s->get(2)->combinator());
  EXPECT_EQ(SimpleSelectors::CHILD, s->get(3)->combinator());
  EXPECT_EQ(SimpleSelectors::CHILD, s->get(4)->combinator());
  EXPECT_EQ(SimpleSelectors::CHILD, s->get(5)->combinator());
}

TEST_F(ParserTest, ruleset_starts_with_combinator) {
  Parser p(" >a { }");
  std::unique_ptr<Ruleset> t(p.ParseRuleset());

  // This is not a valid selector.
  EXPECT_FALSE(t.get());
}

TEST_F(ParserTest, simple_selectors) {
  // First, a basic case
  std::unique_ptr<Parser> a(new Parser("*[lang|=fr]"));
  std::unique_ptr<SimpleSelectors> t(a->ParseSimpleSelectors(false));

  EXPECT_EQ(SimpleSelectors::NONE, t->combinator());

  {
    const SimpleSelector* c = t->get(0);
    ASSERT_TRUE(c != nullptr);
    ASSERT_EQ(SimpleSelector::UNIVERSAL, c->type());
  }
  {
    const SimpleSelector* c = t->get(1);
    ASSERT_TRUE(c != nullptr);
    ASSERT_EQ(SimpleSelector::BEGIN_HYPHEN_ATTRIBUTE, c->type());
    EXPECT_EQ("lang", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("fr", UnicodeTextToUTF8(c->value()));
  }

  // Now, a very complex one.
  a = std::make_unique<Parser>(
      "> P:first_child:hover[class~='hidden'][width]#content"
      "[id*=logo][id^=logo][id$=\"logo\"]"
      "[lang=en].anotherclass.moreclass #next");
  t.reset(a->ParseSimpleSelectors(true));

  EXPECT_EQ(SimpleSelectors::CHILD, t->combinator());

  // We're going to go through the conditions in reverse order, for kicks.
  SimpleSelectors::const_reverse_iterator it = t->rbegin();

  // .moreclass
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::CLASS, c->type());
    EXPECT_EQ("moreclass", UnicodeTextToUTF8(c->value()));
  }

  // .anotherclass
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::CLASS, c->type());
    EXPECT_EQ("anotherclass", UnicodeTextToUTF8(c->value()));
  }

  // EXACT_ATTRIBUTE [lang=en]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::EXACT_ATTRIBUTE, c->type());
    EXPECT_EQ("lang", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("en", UnicodeTextToUTF8(c->value()));
  }

  // END_WITH_ATTRIBUTE [id$="logo"]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::END_WITH_ATTRIBUTE, c->type());
    EXPECT_EQ("id", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("logo", UnicodeTextToUTF8(c->value()));
  }

  // BEGIN_WITH_ATTRIBUTE [id^=logo]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::BEGIN_WITH_ATTRIBUTE, c->type());
    EXPECT_EQ("id", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("logo", UnicodeTextToUTF8(c->value()));
  }

  // SUBSTRING_ATTRIBUTE [id*=logo]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::SUBSTRING_ATTRIBUTE, c->type());
    EXPECT_EQ("id", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("logo", UnicodeTextToUTF8(c->value()));
  }

  // ID #content
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::ID, c->type());
    EXPECT_EQ("content", UnicodeTextToUTF8(c->value()));
  }

  // EXIST_ATTRIBUTE [width]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::EXIST_ATTRIBUTE, c->type());
    EXPECT_EQ("width", UnicodeTextToUTF8(c->attribute()));
  }

  // ONE_OF_ATTRIBUTE [class~=hidden]
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::ONE_OF_ATTRIBUTE, c->type());
    EXPECT_EQ("class", UnicodeTextToUTF8(c->attribute()));
    EXPECT_EQ("hidden", UnicodeTextToUTF8(c->value()));
  }

  // PSEUDOCLASS :hover
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::PSEUDOCLASS, c->type());
    EXPECT_EQ("hover", UnicodeTextToUTF8(c->pseudoclass()));
  }

  // PSEUDOCLASS :first_child
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::PSEUDOCLASS, c->type());
    EXPECT_EQ("first_child", UnicodeTextToUTF8(c->pseudoclass()));
  }

  // P
  {
    SimpleSelector* c = *it++;
    ASSERT_EQ(SimpleSelector::ELEMENT_TYPE, c->type());
    EXPECT_EQ("P", UnicodeTextToUTF8(c->element_text()));
    EXPECT_EQ(kHtmlTagP, c->element_type());
  }

  ASSERT_TRUE(it == t->rend());
}

TEST_F(ParserTest, bad_simple_selectors) {
  std::unique_ptr<Parser> a;
  std::unique_ptr<SimpleSelectors> t;

  // valid or not?
  a = std::make_unique<Parser>("");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("{}");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("#");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("# {");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("#{");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("##");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("*[class=");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("*[class=hidden];");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("*[class=hidden].;");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>("#a {");
  t.reset(a->ParseSimpleSelectors(false));
  EXPECT_TRUE(t.get());
}

TEST_F(ParserTest, selectors) {
  std::unique_ptr<Parser> a(new Parser("h1 p #id {"));
  std::unique_ptr<Selectors> t(a->ParseSelectors());
  EXPECT_TRUE(t.get());
  ASSERT_EQ(1, t->size());
  EXPECT_EQ(3, (*t)[0]->size());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>(" h1 p #id , div.p > h2 > div.t #id");
  t.reset(a->ParseSelectors());
  EXPECT_TRUE(t.get());
  ASSERT_EQ(2, t->size());
  EXPECT_EQ(3, (*t)[0]->size());
  EXPECT_EQ(4, (*t)[1]->size());
  EXPECT_TRUE(a->Done());

  a = std::make_unique<Parser>(
      "/*c*/h1 p #id/*c*/,/*c*/div.p > h2 > div.t #id/*c*/");
  t.reset(a->ParseSelectors());
  EXPECT_TRUE(t.get());
  ASSERT_EQ(2, t->size());
  EXPECT_EQ(3, (*t)[0]->size());
  EXPECT_EQ(4, (*t)[1]->size());
  EXPECT_TRUE(a->Done());

  a = std::make_unique<Parser>("{}");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>("");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_TRUE(a->Done());

  a = std::make_unique<Parser>("  ,h1 p #id {");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>("  , {");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>("h1 p #id, {");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>("h1 p #id, {");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_EQ('{', *a->getpos());

  a = std::make_unique<Parser>("h1 p #id;");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_TRUE(a->Done());

  a = std::make_unique<Parser>(" h1 p[class=/*{*/ #id , h2 #id");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_TRUE(a->Done());

  a = std::make_unique<Parser>(" h1 #id. , h2 #id");
  t.reset(a->ParseSelectors());
  EXPECT_FALSE(t.get());
  EXPECT_TRUE(a->Done());
}

TEST_F(ParserTest, rulesets) {
  std::unique_ptr<Parser> a(new Parser("h1 p #id ;"));
  std::unique_ptr<Ruleset> t(a->ParseRuleset());

  EXPECT_EQ(static_cast<Ruleset*>(nullptr), t.get());

  a = std::make_unique<Parser>(", { }");
  t.reset(a->ParseRuleset());

  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>(", h1 p #id, { };");
  t.reset(a->ParseRuleset());

  EXPECT_FALSE(t.get());

  a = std::make_unique<Parser>(
      "h1 p + #id { font-size: 7px; width:10pt !important;}");
  t.reset(a->ParseRuleset());

  ASSERT_EQ(1, t->selectors().size());
  ASSERT_EQ(3, t->selector(0).size());
  EXPECT_EQ(SimpleSelectors::SIBLING, t->selectors()[0]->at(2)->combinator());
  ASSERT_EQ(2, t->declarations().size());
  EXPECT_EQ(false, t->declarations()[0]->IsImportant());
  EXPECT_EQ(Property::WIDTH, t->declarations()[1]->prop());
  EXPECT_EQ(true, t->declarations()[1]->IsImportant());

  a = std::make_unique<Parser>(
      "h1 p + #id , h1:first_child { font-size: 10px; }");
  t.reset(a->ParseRuleset());

  ASSERT_EQ(2, t->selectors().size());
  ASSERT_EQ(3, t->selector(0).size());
  ASSERT_EQ(1, t->selector(1).size());
  EXPECT_EQ(SimpleSelectors::SIBLING, t->selectors()[0]->at(2)->combinator());
  ASSERT_EQ(1, t->declarations().size());
  EXPECT_EQ(false, t->declarations()[0]->IsImportant());
}

TEST_F(ParserTest, atrules) {
  std::unique_ptr<Parser> a(
      new Parser("@IMPORT url(assets/style.css) screen,printer;"));
  std::unique_ptr<Stylesheet> t(new Stylesheet());
  a->ParseStatement(nullptr, t.get());

  ASSERT_EQ(1, t->imports().size());
  EXPECT_EQ("assets/style.css", UnicodeTextToUTF8(t->import(0).link()));
  EXPECT_EQ(2, t->import(0).media_queries().size());
  EXPECT_EQ(true, a->Done());

  a = std::make_unique<Parser>("@import url(foo.css)");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());
  // We should raise an error for unclosed @import.
  EXPECT_NE(Parser::kNoError, a->errors_seen_mask());
  // But also still record it.
  EXPECT_EQ(1, t->imports().size());

  a = std::make_unique<Parser>("@charset \"ISO-8859-1\" ;");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());
  EXPECT_EQ(true, a->Done());

  a = std::make_unique<Parser>(
      "@media print,screen {\n\tbody { font-size: 10pt }\n}");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());

  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(1, t->ruleset(0).selectors().size());
  ASSERT_EQ(2, t->ruleset(0).media_queries().size());
  EXPECT_EQ(MediaQuery::NO_QUALIFIER, t->ruleset(0).media_query(0).qualifier());
  EXPECT_EQ("print",
            UnicodeTextToUTF8(t->ruleset(0).media_query(0).media_type()));
  EXPECT_EQ(0, t->ruleset(0).media_query(0).expressions().size());
  EXPECT_EQ(MediaQuery::NO_QUALIFIER, t->ruleset(0).media_query(1).qualifier());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(t->ruleset(0).media_query(1).media_type()));
  EXPECT_EQ(0, t->ruleset(0).media_query(1).expressions().size());
  ASSERT_EQ(1, t->ruleset(0).selectors()[0]->size());
  EXPECT_EQ(kHtmlTagBody, t->ruleset(0).selector(0)[0]->get(0)->element_type());
  ASSERT_EQ(1, t->ruleset(0).declarations().size());
  EXPECT_EQ(Property::FONT_SIZE, t->ruleset(0).declarations()[0]->prop());
  EXPECT_EQ(true, a->Done());

  a = std::make_unique<Parser>(
      "@page :left { margin-left: 4cm; margin-right: 3cm; }");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());

  EXPECT_EQ(0, t->rulesets().size());
  EXPECT_EQ(true, a->Done());

  // Make sure media strings can be shared between multiple rulesets.
  a = std::make_unique<Parser>(
      "@media print { a { color: red; }  p { color: blue; } }");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());

  ASSERT_EQ(2, t->rulesets().size());
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  EXPECT_EQ("print",
            UnicodeTextToUTF8(t->ruleset(0).media_query(0).media_type()));
  ASSERT_EQ(1, t->ruleset(1).media_queries().size());
  EXPECT_EQ("print",
            UnicodeTextToUTF8(t->ruleset(1).media_query(0).media_type()));
  t->ToString();  // Make sure it can be written as a string.

  a = std::make_unique<Parser>(
      "@font-face { font-family: 'Cabin'; src: local('Wingdings'); }");
  t = std::make_unique<Stylesheet>();
  a->ParseStatement(nullptr, t.get());

  EXPECT_EQ(0, t->rulesets().size());
  ASSERT_EQ(1, t->font_faces().size());
  EXPECT_EQ(2, t->font_face(0).declarations().size());
}

TEST_F(ParserTest, stylesheets) {
  std::unique_ptr<Parser> a(
      new Parser("\n"
                 "\t@import \"mystyle.css\" all; "
                 "@import url(\"mystyle.css\" );\n"
                 "\tBODY {\n"
                 "color:black !important; \n"
                 "background: white !important; }\n"
                 "* {\n"
                 "\tcolor: inherit !important;\n"
                 "background: transparent;\n"
                 "}\n"
                 "\n"
                 "<!-- html comments * { font-size: 1 } -->\n"
                 "H1 + *[REL-up] {}"));

  std::unique_ptr<Stylesheet> t(a->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, a->errors_seen_mask());
  ASSERT_EQ(2, t->imports().size());
  EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(t->import(0).link()));
  ASSERT_EQ(1, t->import(0).media_queries().size());
  EXPECT_EQ("all",
            UnicodeTextToUTF8(t->import(0).media_queries()[0]->media_type()));
  EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(t->import(1).link()));
  // html-style comment should NOT work
  EXPECT_EQ(4, t->rulesets().size());
  EXPECT_TRUE(a->Done());
}

TEST_F(ParserTest, ParseRawStylesheetDoesNotExpand) {
  {
    Parser p("a { background: none; }");
    std::unique_ptr<Stylesheet> stylesheet(p.ParseRawStylesheet());
    ASSERT_EQ(1, stylesheet->rulesets().size());
    ASSERT_EQ(1, stylesheet->ruleset(0).declarations().size());
    ASSERT_EQ(1, stylesheet->ruleset(0).declaration(0).values()->size());
    EXPECT_TRUE(p.Done());
  }
  {
    Parser p("a { font: 12px verdana; }");
    std::unique_ptr<Stylesheet> stylesheet(p.ParseRawStylesheet());
    ASSERT_EQ(1, stylesheet->rulesets().size());
    ASSERT_EQ(1, stylesheet->ruleset(0).declarations().size());
    const Values& values = *stylesheet->ruleset(0).declaration(0).values();
    ASSERT_EQ(6, values.size());
    // ParseRaw will expand the values out to:
    // font: normal normal normal 12px/normal verdana
    // But it will not expand out the six other declarations.
    // TODO(sligocki): There has got to be a nicer way to test this.
    EXPECT_EQ(Identifier::NORMAL, values[0]->GetIdentifier().ident());
    EXPECT_EQ(Identifier::NORMAL, values[1]->GetIdentifier().ident());
    EXPECT_EQ(Identifier::NORMAL, values[2]->GetIdentifier().ident());
    EXPECT_DOUBLE_EQ(12.0, values[3]->GetFloatValue());
    EXPECT_EQ(Value::PX, values[3]->GetDimension());
    EXPECT_EQ(Identifier::NORMAL, values[4]->GetIdentifier().ident());
    EXPECT_EQ("verdana", UnicodeTextToUTF8(values[5]->GetIdentifierText()));
    EXPECT_TRUE(p.Done());
  }
}

TEST_F(ParserTest, ParseStylesheetDoesExpand) {
  {
    Parser p("a { background: none; }");
    std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
    ASSERT_EQ(1, stylesheet->rulesets().size());
    const Declarations& declarations = stylesheet->ruleset(0).declarations();
    ASSERT_EQ(7, declarations.size());
    EXPECT_EQ(Property::BACKGROUND, declarations[0]->prop());
    EXPECT_EQ(Property::BACKGROUND_COLOR, declarations[1]->prop());
    EXPECT_EQ(Property::BACKGROUND_IMAGE, declarations[2]->prop());
    EXPECT_EQ(Property::BACKGROUND_REPEAT, declarations[3]->prop());
    EXPECT_EQ(Property::BACKGROUND_ATTACHMENT, declarations[4]->prop());
    EXPECT_EQ(Property::BACKGROUND_POSITION_X, declarations[5]->prop());
    EXPECT_EQ(Property::BACKGROUND_POSITION_Y, declarations[6]->prop());
    EXPECT_TRUE(p.Done());
  }
  {
    Parser p("a { font: 12px verdana; }");
    std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
    ASSERT_EQ(1, stylesheet->rulesets().size());
    const Declarations& declarations = stylesheet->ruleset(0).declarations();
    ASSERT_EQ(7, declarations.size());
    EXPECT_EQ(Property::FONT, declarations[0]->prop());
    EXPECT_EQ(6, declarations[0]->values()->size());
    EXPECT_EQ(Property::FONT_STYLE, declarations[1]->prop());
    EXPECT_EQ(Property::FONT_VARIANT, declarations[2]->prop());
    EXPECT_EQ(Property::FONT_WEIGHT, declarations[3]->prop());
    EXPECT_EQ(Property::FONT_SIZE, declarations[4]->prop());
    EXPECT_EQ(Property::LINE_HEIGHT, declarations[5]->prop());
    EXPECT_EQ(Property::FONT_FAMILY, declarations[6]->prop());
  }
}

TEST_F(ParserTest, percentage_colors) {
  Value hundred(100.0, Value::PERCENT);
  EXPECT_EQ(255, Parser::ValueToRGB(&hundred));
  Value zero(0.0, Value::PERCENT);
  EXPECT_EQ(0, Parser::ValueToRGB(&zero));

  // Out-of-range numbers must saturate to the 0-255 channel range without an
  // out-of-range double->int conversion (UBSan float-cast-overflow, #1250).
  const double kIntMax = 2147483647.0;
  const double kInf = std::numeric_limits<double>::infinity();
  const double kNan = std::numeric_limits<double>::quiet_NaN();
  const struct {
    double number;
    int expected;
  } kCases[] = {
      {kIntMax, 255}, {kIntMax + 1, 255}, {-kIntMax, 0}, {-kIntMax - 2, 0},
      {1e308, 255},   {-1e308, 0},        {kInf, 255},   {-kInf, 0},
      {kNan, 0},      {50, 50},
  };
  for (const auto& c : kCases) {
    Value plain(c.number, Value::NO_UNIT);
    EXPECT_EQ(c.expected, Parser::ValueToRGB(&plain)) << c.number;
  }
  // Percentages: scaled by 2.55, so 100% is 255.
  const struct {
    double number;
    int expected;
  } kPercentCases[] = {
      {kIntMax, 255},    {kIntMax + 1, 255}, {1767921191.0, 255},
      {-kIntMax - 2, 0}, {1e308, 255},       {-1e308, 0},
      {kInf, 255},       {-kInf, 0},         {kNan, 0},
      {50, 127},
  };
  for (const auto& c : kPercentCases) {
    Value pct(c.number, Value::PERCENT);
    EXPECT_EQ(c.expected, Parser::ValueToRGB(&pct)) << c.number;
  }
}

TEST_F(ParserTest, value_equality) {
  Value hundred(100.0, Value::PERCENT);
  Value hundred2(100.0, Value::PERCENT);
  Value zero(0.0, Value::PERCENT);
  Identifier auto_ident(Identifier::AUTO);
  Value ident(auto_ident);
  EXPECT_TRUE(hundred.Equals(hundred2));
  EXPECT_FALSE(hundred.Equals(zero));
  EXPECT_FALSE(hundred.Equals(ident));
}

TEST_F(ParserTest, Utf8Error) {
  Parser p("font-family: \"\xCB\xCE\xCC\xE5\"");
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(1, declarations->size());
  EXPECT_EQ(Parser::kUtf8Error, p.errors_seen_mask());
}

TEST_F(ParserTest, DeclarationError) {
  std::unique_ptr<Parser> p(new Parser("font-family ; "));
  std::unique_ptr<Declarations> declarations(p->ParseDeclarations());
  EXPECT_EQ(0, declarations->size());
  EXPECT_EQ(Parser::kDeclarationError, p->errors_seen_mask());

  p = std::make_unique<Parser>("padding-top: 1.em");
  declarations.reset(p->ParseDeclarations());
  EXPECT_TRUE(Parser::kDeclarationError & p->errors_seen_mask());

  p = std::make_unique<Parser>("color: red !ie");
  declarations.reset(p->ParseDeclarations());
  EXPECT_TRUE(Parser::kDeclarationError & p->errors_seen_mask());

  p = std::make_unique<Parser>("color: red !important really");
  declarations.reset(p->ParseDeclarations());
  EXPECT_TRUE(Parser::kDeclarationError & p->errors_seen_mask());
}

TEST_F(ParserTest, SelectorError) {
  Parser p(".bold: { font-weight: bold }");
  std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
  EXPECT_EQ(0, stylesheet->rulesets().size());
  EXPECT_TRUE(Parser::kSelectorError & p.errors_seen_mask());

  Parser p3("}}");
  stylesheet.reset(p3.ParseStylesheet());
  EXPECT_EQ(0, stylesheet->rulesets().size());
  EXPECT_TRUE(Parser::kSelectorError & p3.errors_seen_mask());

  Parser p4("div[too=many=equals] { color: red; }");
  stylesheet.reset(p4.ParseStylesheet());
  EXPECT_TRUE(Parser::kSelectorError & p4.errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\ndiv[too=\"many\"] {color: #ff0000}\n",
            stylesheet->ToString());
}

TEST_F(ParserTest, MediaError) {
  // Note: Unrecognized text inside a balanced (...) expression is now kept
  // as a raw expression (MQ4 general-enclosed), so a *query-level* error
  // (doubled 'and') is used here to pin the "not all" demotion.
  std::unique_ptr<Parser> p(new Parser(
      "@media screen and and (max-width: 300px) { .a { color: red; } }"));
  std::unique_ptr<Stylesheet> stylesheet(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());
  // Note: User agents are to represent a media query as "not all" when one
  // of the specified media features is not known.
  // http://www.w3.org/TR/css3-mediaqueries/#error-handling
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      "@media not all { .a {color: #ff0000} }\n",
      stylesheet->ToString());

  p = std::make_unique<Parser>(
      "@media screen and and (max-width: 300px), print "
      "{ .a { color: red; } }");
  stylesheet.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());
  // Note: First media query should be treated as "not all", but the second
  // one should be used normally.
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      "@media not all, print { .a {color: #ff0000} }\n",
      stylesheet->ToString());

  // The old form of the inputs above — garbage inside a balanced expression —
  // is now general-enclosed: preserved as a raw expression, no error.
  p = std::make_unique<Parser>(
      "@media screen and (max-width^?`) { .a { color: red; } }");
  stylesheet.reset(p->ParseStylesheet());
  EXPECT_FALSE(Parser::kMediaError & p->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      "@media screen and (max-width^?`) { .a {color: #ff0000} }\n",
      stylesheet->ToString());

  p = std::make_unique<Parser>("@media { .a { color: red; } }");
  stylesheet.reset(p->ParseStylesheet());
  EXPECT_FALSE(Parser::kMediaError & p->errors_seen_mask());
  // Note: Empty media query means no media restrictions.
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      ".a {color: #ff0000}\n",
      stylesheet->ToString());
}

TEST_F(ParserTest, HtmlCommentError) {
  Parser good("<!-- a { color: red } -->");
  std::unique_ptr<Stylesheet> stylesheet(good.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, good.errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\na {color: #ff0000}\n", stylesheet->ToString());

  const char* bad_strings[] = {
      "<    a { color: red } -->", "<!   a { color: red } -->",
      "<!-  a { color: red } -->", "<!-- a { color: red } --",
      "<!-- a { color: red } ->",  "<!-- a { color: red } -",
      "<>a { color: red }",
  };

  for (int i = 0; i < arraysize(bad_strings); ++i) {
    Parser bad(bad_strings[i]);
    stylesheet.reset(bad.ParseStylesheet());
    EXPECT_TRUE(Parser::kHtmlCommentError & bad.errors_seen_mask());
  }
}

TEST_F(ParserTest, ValueError) {
  Parser p("(12)");
  std::unique_ptr<Value> value(p.ParseAny());
  EXPECT_TRUE(Parser::kValueError & p.errors_seen_mask());
  EXPECT_TRUE(nullptr == value.get());
}

TEST_F(ParserTest, SkippedTokenError) {
  Parser p("12pt @foo Arial");
  std::unique_ptr<Values> values(p.ParseValues(Property::FONT));
  EXPECT_TRUE(Parser::kSkippedTokenError & p.errors_seen_mask());
  EXPECT_EQ("12pt Arial", values->ToString());
}

TEST_F(ParserTest, CharsetError) {
  // Valid
  Parser p("@charset \"UTF-8\";");
  std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n@charset \"UTF-8\";\n\n\n\n",
            stylesheet->ToString());

  // Browsers ignore it: identifier instead of string.
  Parser p2("@charset foobar;");
  stylesheet.reset(p2.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p2.errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n\n", stylesheet->ToString());

  // Browsers ignore it: text after the string.
  Parser p3("@charset \"UTF-8\" \"or 9\";");
  stylesheet.reset(p3.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p3.errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n\n", stylesheet->ToString());

  // Error: No closing ;
  Parser p4("@charset \"UTF-8\"");
  stylesheet.reset(p4.ParseStylesheet());
  EXPECT_EQ(Parser::kCharsetError, p4.errors_seen_mask());
  // @charset is still recorded even though it was unclosed.
  EXPECT_EQ("/* AUTHOR */\n@charset \"UTF-8\";\n\n\n\n",
            stylesheet->ToString());
}

TEST_F(ParserTest, OnlyAnEffectiveCharsetIsKept) {
  const struct {
    const char* css;
    size_t charsets;
  } kCases[] = {
      {"@charset \"utf-8\";a{b:c}", 1},
      {" @charset \"utf-8\";a{b:c}", 0},
      {"/* x */@charset \"utf-8\";a{b:c}", 0},
      {"@charset  \"utf-8\";a{b:c}", 0},
      {"@charset 'utf-8';a{b:c}", 0},
      {"@CHARSET \"utf-8\";a{b:c}", 0},
      {"@charset \"utf\\2d 8\";a{b:c}", 0},
      {"@charset \"utf-8\";@charset \"gbk\";a{b:c}", 1},
      {"a{}@charset \"gbk\";a{b:c}", 0},
  };
  for (const auto& test : kCases) {
    SCOPED_TRACE(test.css);
    Parser p(test.css);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(test.charsets, stylesheet->charsets().size());
    for (const Ruleset* ruleset : stylesheet->rulesets()) {
      EXPECT_EQ(Ruleset::RULESET, ruleset->type());
    }
  }
}

TEST_F(ParserTest, SelectorErrorSkipsWholeTokens) {
  // The '{' in a string, in () or in [] is not the start of the declarations.
  for (const char* selector :
       {"a % \"{b:c} d\" e", "a % '{' e", "a % ({b:c}) e", "a % [{b:c}] e",
        "a[%\"{\"] e", "a % \\{ e"}) {
    SCOPED_TRACE(selector);
    const string css = string(selector) + "{f:g}h{i:j}";
    Parser p(css);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> stylesheet(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    ASSERT_EQ(2, stylesheet->rulesets().size());
    const Selectors& selectors = stylesheet->ruleset(0).selectors();
    EXPECT_TRUE(selectors.is_dummy());
    EXPECT_EQ(selector, selectors.bytes_in_original_buffer());
  }
}

TEST_F(ParserTest, AcceptCorrectValues) {
  // http://github.com/apache/incubator-pagespeed-mod/issues/128
  Parser p("list-style-type: none");
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(1, declarations->size());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ("list-style-type: none", declarations->ToString());
}

TEST_F(ParserTest, AcceptAllValues) {
  Parser p("display: -moz-inline-box");
  p.set_preservation_mode(true);
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, declarations->size());
  ASSERT_EQ(1, declarations->at(0)->values()->size());
  const Value* value = declarations->at(0)->values()->at(0);
  EXPECT_EQ(Value::IDENT, value->GetLexicalUnitType());
  EXPECT_EQ(Identifier::OTHER, value->GetIdentifier().ident());
  EXPECT_EQ("-moz-inline-box",
            UnicodeTextToUTF8(value->GetIdentifier().ident_text()));
  EXPECT_EQ("display: -moz-inline-box", declarations->ToString());
}

TEST_F(ParserTest, VerbatimDeclarations) {
  Parser p("color: red; z-i ndex: 42; width: 1px");
  p.set_preservation_mode(false);
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(Parser::kDeclarationError, p.errors_seen_mask());
  ASSERT_EQ(2, declarations->size());
  EXPECT_EQ(Property::COLOR, declarations->at(0)->prop());
  EXPECT_EQ(Property::WIDTH, declarations->at(1)->prop());
  // Unparsed declartion is ignored.
  EXPECT_EQ("color: #ff0000; width: 1px", declarations->ToString());

  Parser p2("color: red; z-i ndex: 42; width: 1px");
  p2.set_preservation_mode(true);
  declarations.reset(p2.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p2.errors_seen_mask());
  EXPECT_EQ(Parser::kDeclarationError, p2.unparseable_sections_seen_mask());
  ASSERT_EQ(3, declarations->size());
  EXPECT_EQ(Property::COLOR, declarations->at(0)->prop());
  EXPECT_EQ(Property::UNPARSEABLE, declarations->at(1)->prop());
  EXPECT_EQ("z-i ndex: 42", declarations->at(1)->bytes_in_original_buffer());
  EXPECT_EQ(Property::WIDTH, declarations->at(2)->prop());
  EXPECT_EQ(
      "color: #ff0000; /* Unparsed declaration: */ z-i ndex: 42; "
      "width: 1px",
      declarations->ToString());
}

TEST_F(ParserTest, CssHacks) {
  Parser p("*border: 0px");
  p.set_preservation_mode(false);
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(Parser::kDeclarationError, p.errors_seen_mask());

  Parser p2("*border: 0px");
  p2.set_preservation_mode(true);
  declarations.reset(p2.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p2.errors_seen_mask());
  ASSERT_EQ(1, declarations->size());
  // * is not a valid identifier char, so we don't parse it into prop_text.
  EXPECT_EQ(Property::UNPARSEABLE, declarations->at(0)->prop());
  EXPECT_EQ("/* Unparsed declaration: */ *border: 0px",
            declarations->ToString());

  Parser p3("width: 1px; _width: 3px;");
  declarations.reset(p3.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p3.errors_seen_mask());
  ASSERT_EQ(2, declarations->size());
  EXPECT_EQ(Property::WIDTH, declarations->at(0)->prop());
  EXPECT_EQ(Property::OTHER, declarations->at(1)->prop());
  // _ is a valid identifier char, so we do parse it into prop_text.
  EXPECT_EQ("_width", declarations->at(1)->prop_text());
  EXPECT_EQ("width: 1px; _width: 3px", declarations->ToString());
}

TEST_F(ParserTest, Function) {
  Parser p("box-shadow: -1px -2px 2px rgba(0, 13, 255, .15)");
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, declarations->size());
  EXPECT_EQ(4, declarations->at(0)->values()->size());
  const Value* val = declarations->at(0)->values()->at(3);
  EXPECT_EQ(Value::FUNCTION, val->GetLexicalUnitType());
  EXPECT_EQ(UTF8ToUnicodeText("rgba"), val->GetFunctionName());
  const Values& params = *val->GetParameters();
  ASSERT_EQ(4, params.size());
  EXPECT_EQ(Value::NUMBER, params[0]->GetLexicalUnitType());
  EXPECT_EQ(0, params[0]->GetIntegerValue());
  EXPECT_EQ(Value::NUMBER, params[1]->GetLexicalUnitType());
  EXPECT_EQ(13, params[1]->GetIntegerValue());
  EXPECT_EQ(Value::NUMBER, params[2]->GetLexicalUnitType());
  EXPECT_EQ(255, params[2]->GetIntegerValue());
  EXPECT_EQ(Value::NUMBER, params[3]->GetLexicalUnitType());
  EXPECT_DOUBLE_EQ(0.15, params[3]->GetFloatValue());

  EXPECT_EQ("box-shadow: -1px -2px 2px rgba(0, 13, 255, 0.15)",
            declarations->ToString());
}

// Functions inside functions and mixed use of commas and spaces, oh my.
TEST_F(ParserTest, ComplexFunction) {
  Parser p(
      "-webkit-gradient(linear, left top, left bottom, from(#ccc), to(#ddd))");
  std::unique_ptr<Value> val(ParseAny(&p));
  EXPECT_EQ(Value::FUNCTION, val->GetLexicalUnitType());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(
      "-webkit-gradient(linear, left top, left bottom, "
      "from(#cccccc), to(#dddddd))",
      val->ToString());
}

// An empty function argument is kept: "var(--a,)" has an empty fallback, which
// is not the same as "var(--a)".
TEST_F(ParserTest, FunctionEmptyArguments) {
  static const struct {
    const char* input;
    const char* expected;
    int params;
  } kCases[] = {
      {"var(--a,)", "var(--a, )", 2},
      {"var(--a, )", "var(--a, )", 2},
      {"var( --a , /* none */ )", "var(--a, )", 2},
      {"var(--a,,b)", "var(--a, , b)", 3},
      {"var(--a,,)", "var(--a, , )", 3},
      {"var(,b)", "var(, b)", 2},
      {"f(,)", "f(, )", 2},
      {"env(x,)", "env(x, )", 2},
      {"var(--a, var(--b,))", "var(--a, var(--b, ))", 2},
      {"var(--a, b c,)", "var(--a, b c, )", 4},
      // No empty argument.
      {"f()", "f()", 0},
      {"f( )", "f()", 0},
      {"f(a)", "f(a)", 1},
      {"f(a , b c)", "f(a, b c)", 3},
  };
  for (bool preserve : {false, true}) {
    for (const auto& c : kCases) {
      SCOPED_TRACE(c.input);
      Parser p(c.input);
      p.set_preservation_mode(preserve);
      std::unique_ptr<Value> val(ParseAny(&p));
      ASSERT_TRUE(val != nullptr);
      EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
      ASSERT_EQ(Value::FUNCTION, val->GetLexicalUnitType());
      EXPECT_EQ(c.params, val->GetParametersWithSeparators()->size());
      EXPECT_EQ(c.expected, val->ToString());
      // Copies are equal and keep the empty arguments.
      const Value copy(*val);
      EXPECT_TRUE(copy.Equals(*val));
      EXPECT_EQ(c.expected, copy.ToString());
    }
  }

  // The number of arguments counts for rect(), and rgb() takes three numbers.
  for (const char* input : {"rect(1px,2px,3px,4px,)", "rgb(1,2,3,)"}) {
    SCOPED_TRACE(input);
    Parser p(input);
    std::unique_ptr<Value> val(ParseAny(&p));
    EXPECT_TRUE(val == nullptr);
  }
}

TEST_F(ParserTest, MaxNestedFunctions) {
  Parser p("a(b(1,2,3))");
  p.set_max_function_depth(1);
  std::unique_ptr<Value> val(ParseAny(&p));
  EXPECT_TRUE(nullptr == val.get());
  EXPECT_TRUE(Parser::kFunctionError & p.errors_seen_mask());
}

TEST_F(ParserTest, Counter) {
  Parser p("content: \"Section \" counter(section)");
  std::unique_ptr<Declarations> declarations(p.ParseDeclarations());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, declarations->size());
  ASSERT_EQ(2, declarations->at(0)->values()->size());
  const Value* val = declarations->at(0)->values()->at(1);
  EXPECT_EQ(Value::FUNCTION, val->GetLexicalUnitType());
  EXPECT_EQ(UTF8ToUnicodeText("counter"), val->GetFunctionName());
  const Values& params = *val->GetParameters();
  ASSERT_EQ(1, params.size());
  EXPECT_EQ(Value::IDENT, params[0]->GetLexicalUnitType());
  EXPECT_EQ(UTF8ToUnicodeText("section"), params[0]->GetIdentifierText());

  EXPECT_EQ("content: \"Section \" counter(section)", declarations->ToString());
}

TEST_F(ParserTest, ParseNextImport) {
  std::unique_ptr<Parser> parser(
      new Parser("@IMPORT url(assets/style.css) screen,printer;"));
  std::unique_ptr<Import> import(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_TRUE(parser->Done());
  if (import.get() != nullptr) {
    EXPECT_EQ("assets/style.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(2, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("\n\t@import \"mystyle.css\" all; \n");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_TRUE(parser->Done());
  if (import.get() != nullptr) {
    EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(1, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("\n\t@import url(\"mystyle.css\"); \n");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_TRUE(parser->Done());
  if (import.get() != nullptr) {
    EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(0, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("*border: 0px");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() == nullptr);
  EXPECT_FALSE(parser->Done());

  parser = std::make_unique<Parser>(
      "@import \"mystyle.css\" all;\n"
      "*border: 0px");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_FALSE(parser->Done());

  parser = std::make_unique<Parser>(
      "@import \"mystyle.css\" all;\n"
      "@import url(\"mystyle.css\" );\n");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_FALSE(parser->Done());
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_TRUE(parser->Done());
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() == nullptr);
  EXPECT_TRUE(parser->Done());

  parser = std::make_unique<Parser>(
      "@import \"mystyle.css\" all;\n"
      "@import url(\"mystyle.css\" );\n"
      "*border: 0px");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_FALSE(parser->Done());
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() != nullptr);
  EXPECT_FALSE(parser->Done());
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() == nullptr);
  EXPECT_FALSE(parser->Done());

  parser = std::make_unique<Parser>(
      "@charset \"ISO-8859-1\";\n"
      "@import \"mystyle.css\" all;");
  import.reset(parser->ParseNextImport());
  EXPECT_TRUE(import.get() == nullptr);
}

TEST_F(ParserTest, ParseSingleImport) {
  std::unique_ptr<Parser> parser(
      new Parser("@IMPORT url(assets/style.css) screen,printer;"));
  std::unique_ptr<Import> import(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() != nullptr);
  if (import.get() != nullptr) {
    EXPECT_EQ("assets/style.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(2, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("\n\t@import \"mystyle.css\" all; \n");
  import.reset(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() != nullptr);
  if (import.get() != nullptr) {
    EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(1, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("\n\t@import url(\"mystyle.css\"); \n");
  import.reset(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() != nullptr);
  if (import.get() != nullptr) {
    EXPECT_EQ("mystyle.css", UnicodeTextToUTF8(import->link()));
    EXPECT_EQ(0, import->media_queries().size());
  }

  parser = std::make_unique<Parser>("*border: 0px");
  import.reset(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() == nullptr);

  parser = std::make_unique<Parser>(
      "@import \"mystyle.css\" all;\n"
      "@import url(\"mystyle.css\" );\n");
  import.reset(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() == nullptr);

  parser = std::make_unique<Parser>(
      "@charset \"ISO-8859-1\";\n"
      "@import \"mystyle.css\" all;");
  import.reset(parser->ParseAsSingleImport());
  EXPECT_TRUE(import.get() == nullptr);
}

TEST_F(ParserTest, MediaQueries) {
  Parser p(
      "@import url(a.css);\n"
      "@import url(b.css) screen;\n"
      "@import url(c.css) NOT (max-width: 300px) and (color);\n"
      "@import url(d.css) only print and (color), not screen;\n"
      "@media { .a { color: red; } }\n"
      "@media onLy screen And (max-width: 250px) { .a { color: green } }\n"
      ".a { color: blue; }\n"
      "@media (nonsense: foo(')', \")\")) { body { color: red } }\n");

  std::unique_ptr<Stylesheet> s(p.ParseStylesheet());

  ASSERT_EQ(4, s->imports().size());
  EXPECT_EQ(0, s->import(0).media_queries().size());

  ASSERT_EQ(1, s->import(1).media_queries().size());
  EXPECT_EQ(MediaQuery::NO_QUALIFIER,
            s->import(1).media_queries()[0]->qualifier());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(s->import(1).media_queries()[0]->media_type()));
  EXPECT_EQ(0, s->import(1).media_queries()[0]->expressions().size());

  ASSERT_EQ(1, s->import(2).media_queries().size());
  EXPECT_EQ(MediaQuery::NOT, s->import(2).media_queries()[0]->qualifier());
  EXPECT_EQ("",
            UnicodeTextToUTF8(s->import(2).media_queries()[0]->media_type()));
  ASSERT_EQ(2, s->import(2).media_queries()[0]->expressions().size());
  EXPECT_EQ(
      "max-width",
      UnicodeTextToUTF8(s->import(2).media_queries()[0]->expression(0).name()));
  ASSERT_TRUE(s->import(2).media_queries()[0]->expression(0).has_value());
  EXPECT_EQ("300px",
            UnicodeTextToUTF8(
                s->import(2).media_queries()[0]->expression(0).value()));
  EXPECT_EQ(
      "color",
      UnicodeTextToUTF8(s->import(2).media_queries()[0]->expression(1).name()));
  ASSERT_FALSE(s->import(2).media_queries()[0]->expression(1).has_value());

  ASSERT_EQ(2, s->import(3).media_queries().size());
  EXPECT_EQ(MediaQuery::ONLY, s->import(3).media_queries()[0]->qualifier());
  EXPECT_EQ("print",
            UnicodeTextToUTF8(s->import(3).media_queries()[0]->media_type()));
  ASSERT_EQ(1, s->import(3).media_queries()[0]->expressions().size());
  EXPECT_EQ(
      "color",
      UnicodeTextToUTF8(s->import(3).media_queries()[0]->expression(0).name()));
  ASSERT_FALSE(s->import(3).media_queries()[0]->expression(0).has_value());

  EXPECT_EQ(MediaQuery::NOT, s->import(3).media_queries()[1]->qualifier());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(s->import(3).media_queries()[1]->media_type()));
  EXPECT_EQ(0, s->import(3).media_queries()[1]->expressions().size());

  ASSERT_EQ(4, s->rulesets().size());
  EXPECT_EQ(0, s->ruleset(0).media_queries().size());

  ASSERT_EQ(1, s->ruleset(1).media_queries().size());
  EXPECT_EQ(MediaQuery::ONLY, s->ruleset(1).media_query(0).qualifier());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(s->ruleset(1).media_query(0).media_type()));
  ASSERT_EQ(1, s->ruleset(1).media_query(0).expressions().size());
  EXPECT_EQ(
      "max-width",
      UnicodeTextToUTF8(s->ruleset(1).media_query(0).expression(0).name()));
  ASSERT_TRUE(s->ruleset(1).media_query(0).expression(0).has_value());
  EXPECT_EQ("250px", UnicodeTextToUTF8(
                         s->ruleset(1).media_query(0).expression(0).value()));

  EXPECT_EQ(0, s->ruleset(2).media_queries().size());

  ASSERT_EQ(1, s->ruleset(3).media_queries().size());
  EXPECT_EQ(MediaQuery::NO_QUALIFIER, s->ruleset(3).media_query(0).qualifier());
  EXPECT_EQ("", UnicodeTextToUTF8(s->ruleset(3).media_query(0).media_type()));
  ASSERT_EQ(1, s->ruleset(3).media_query(0).expressions().size());
  EXPECT_EQ("nonsense", UnicodeTextToUTF8(
                            s->ruleset(3).media_query(0).expression(0).name()));
  ASSERT_TRUE(s->ruleset(3).media_query(0).expression(0).has_value());
  EXPECT_EQ(
      "foo(')', \")\")",
      UnicodeTextToUTF8(s->ruleset(3).media_query(0).expression(0).value()));
}

// Test that we do not "fix" malformed @media queries.
TEST_F(ParserTest, InvalidMediaQueries) {
  std::unique_ptr<Parser> p;
  std::unique_ptr<Stylesheet> s;

  // This @media query is technically invalid because CSS is defined to
  // be lexed context-free first and defines the flex primitive:
  //   FUNCTION {ident}\(
  // Thus "and(color)" will be parsed as a function instead of an identifier
  // followed by a media expression.
  // See: b/7694757 and
  //      http://lists.w3.org/Archives/Public/www-style/2012Dec/0263.html
  p = std::make_unique<Parser>("@media all and(color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Missing "and" between "all" and "(color)".
  p = std::make_unique<Parser>("@media all (color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Missing "and" and space between "all" and "(color)".
  p = std::make_unique<Parser>("@media all(color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Too many "and"s.
  p = std::make_unique<Parser>(
      "@media all and and (color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Too many "and"s and missing space.
  p = std::make_unique<Parser>(
      "@media all and and(color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Trailing "and".
  p = std::make_unique<Parser>("@media all and { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Starting "and".
  p = std::make_unique<Parser>("@media and (color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());

  // Starting "and" and no space.
  p = std::make_unique<Parser>("@media and(color) { a { color: red; } }");
  s.reset(p->ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & p->errors_seen_mask());
}

TEST_F(ParserTest, ExtractCharset) {
  std::unique_ptr<Parser> parser;
  UnicodeText charset;

  parser = std::make_unique<Parser>("@charset \"ISO-8859-1\" ;");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ("ISO-8859-1", UnicodeTextToUTF8(charset));

  parser = std::make_unique<Parser>("@charset foobar;");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kCharsetError, parser->errors_seen_mask());
  EXPECT_EQ("", UnicodeTextToUTF8(charset));

  parser = std::make_unique<Parser>("@charset \"UTF-8\" \"or 9\";");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kCharsetError, parser->errors_seen_mask());
  EXPECT_EQ("", UnicodeTextToUTF8(charset));

  parser = std::make_unique<Parser>("@charsets \"UTF-8\" and \"ISO-8859-1\";");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ("", UnicodeTextToUTF8(charset));

  parser =
      std::make_unique<Parser>("@IMPORT url(assets/style.css) screen,printer");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ("", UnicodeTextToUTF8(charset));

  parser = std::make_unique<Parser>("wotcha!");
  charset = parser->ExtractCharset();
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ("", UnicodeTextToUTF8(charset));
}

TEST_F(ParserTest, AtFontFace) {
  std::unique_ptr<Parser> parser;
  std::unique_ptr<Stylesheet> stylesheet;

  // @font-face is parsed.
  parser = std::make_unique<Parser>(
      "@font-face{font-family:'Ubuntu';font-style:normal}\n"
      ".foo { width: 1px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n"
      "@font-face { font-family: \"Ubuntu\"; font-style: normal }\n"
      ".foo {width: 1px}\n",
      stylesheet->ToString());

  // Same in preservation mode.
  parser = std::make_unique<Parser>(
      "@font-face{font-family:'Ubuntu';font-style:normal}"
      ".foo { width: 1px; }");
  parser->set_preservation_mode(true);
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n"
      "@font-face { font-family: \"Ubuntu\"; font-style: normal }\n"
      ".foo {width: 1px}\n",
      stylesheet->ToString());

  // Inside @media
  parser = std::make_unique<Parser>(
      "@media print {\n"
      "  .foo { width: 1px; }\n"
      "  @font-face { font-family: 'Ubuntu'; font-style: normal; }\n"
      "  .bar { height: 2em; }\n"
      "}\n");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n"
      // Failed to parse complex src: value.
      "@media print { @font-face { font-family: \"Ubuntu\"; "
      "font-style: normal } }\n"
      "@media print { .foo {width: 1px} }\n"
      "@media print { .bar {height: 2em} }\n",
      stylesheet->ToString());

  // Complex src values.
  parser = std::make_unique<Parser>(
      "@media print {\n"
      "  @font-face { font-family: 'Dothraki'; src: local('Khal'),"
      " url('dothraki.woff') format('woff'); }\n"
      "}\n");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n"
      "@media print { @font-face { font-family: \"Dothraki\"; "
      "src: local(\"Khal\") , url(dothraki.woff) format(\"woff\") } }\n"
      "\n",
      stylesheet->ToString());

  // @font-face with all properties.
  parser = std::make_unique<Parser>(
      "@font-face {\n"
      "  font-family: MainText;\n"
      "  src: url(gentium.eot);\n"  // For use with older UAs.
      // Overrides last src.
      "  src: local(\"Gentium\"), url('gentium.ttf') format('truetype'), "
      "url(gentium.woff);\n"
      "  font-style: italic;\n"
      "  font-weight: 800;\n"
      "  font-stretch: ultra-condensed;\n"
      // TODO(sligocki): Parse unicode-range and font-variant.
      "  unicode-range: U+590-5ff, u+4??, U+1F63B;\n"
      "  font-variant: historical-forms, character-variant(cv13), "
      "annotiation(circled);\n"
      "  font-feature-settings: 'hwid', 'swsh' 2;\n"
      "}\n");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_NE(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n"
      "@font-face { font-family: MainText; src: url(gentium.eot);"
      " src: local(\"Gentium\") ,"
      " url(gentium.ttf) format(\"truetype\") ,"
      " url(gentium.woff);"
      " font-style: italic; font-weight: 800;"
      " font-stretch: ultra-condensed;"
      " font-variant: historical-forms , character-variant(cv13) , "
      "annotiation(circled);"
      " font-feature-settings: \"hwid\" , \"swsh\" 2 }\n\n",
      stylesheet->ToString());
}

TEST_F(ParserTest, UnexpectedAtRule) {
  std::unique_ptr<Parser> parser;
  std::unique_ptr<Stylesheet> stylesheet;

  // Unexpected at-rule with block.
  parser = std::make_unique<Parser>(
      "@creature { toughness: 2; power: 2; abilities: double-strike; "
      "protection: black green; }\n"
      ".foo {width: 1px}\n");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 1px}\n", stylesheet->ToString());

  // preservation mode.
  parser = std::make_unique<Parser>(
      "@creature { toughness: 2; power: 2; abilities: double-strike; "
      "protection: black green; }\n"
      ".foo {width: 1px}\n");
  parser->set_preservation_mode(true);
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      "/* Unparsed region: */ @creature { toughness: 2; power: 2; "
      "abilities: double-strike; protection: black green; }\n"
      ".foo {width: 1px}\n",
      stylesheet->ToString());

  // ... and with extra selectors.
  parser = std::make_unique<Parser>(
      "@page :first { margin-top: 8cm; }\n"
      ".foo { width: 1px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 1px}\n", stylesheet->ToString());

  // ... and with subblocks inside block.
  parser = std::make_unique<Parser>(
      "@keyframes wiggle {\n"
      "  0% {transform:rotate(6deg);}\n"
      "  50% {transform:rotate(6deg);}\n"
      "  100% {transform:rotate(6deg);}\n"
      "}\n"
      "@-webkit-keyframes wiggle {\n"
      "  0% {transform:rotate(6deg);}\n"
      "  50% {transform:rotate(6deg);}\n"
      "  100% {transform:rotate(6deg);}\n"
      "}\n"
      ".foo { width: 1px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 1px}\n", stylesheet->ToString());

  parser = std::make_unique<Parser>(
      "@font-feature-values Jupiter Sans {\n"
      "  @swash {\n"
      "    delicate: 1;\n"
      "    flowing: 2;\n"
      "  }\n"
      "}\n"
      ".foo { width: 2px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 2px}\n", stylesheet->ToString());

  // Unexpected at-rule ending in ';'.
  parser = std::make_unique<Parser>(
      "@namespace foo \"http://example.com/ns/foo\";\n"
      ".foo { width: 1px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 1px}\n", stylesheet->ToString());

  // Unexpected at-rule with nothing else to parse before ';'.
  parser = std::make_unique<Parser>(
      "@use-klingon;\n"
      ".foo { width: 1px; }");
  stylesheet.reset(parser->ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & parser->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.foo {width: 1px}\n", stylesheet->ToString());

  // Unexpected at-keyword in a block.
  parser = std::make_unique<Parser>(
      "@media screen {\n"
      "  .bar { height: 2px; on-hover: @use-klingon}\n"
      "  .baz { height: 4px }\n"
      "}\n"
      ".foo {\n"
      "  three-dee: @three-dee { @background-lighting { azimuth: 30deg; } };\n"
      "  width: 1px;\n"
      "}\n");
  stylesheet.reset(parser->ParseStylesheet());
  // Note: These don't actually call the at-rule parsing code because they
  // are not full at-rules, but just at-keywords and are skipped by
  // SkipToNextAny().
  EXPECT_NE(Parser::kNoError, parser->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n\n"
      "@media screen { .bar {height: 2px} }\n"
      "@media screen { .baz {height: 4px} }\n"
      ".foo {width: 1px}\n",
      stylesheet->ToString());
}

// Make sure parser does not overflow buffers when file ends abruptly.
// Note: You must test with --config=asan for these tests to detect overflows.
TEST_F(ParserTest, EOFMedia) {
  TrapEOF("@media");
  TrapEOF("@media ");
  TrapEOF("@media (");
  TrapEOF("@media ( ");
  TrapEOF("@media (size");
  TrapEOF("@media (size ");
  TrapEOF("@media (size:");
  TrapEOF("@media (size: ");
  TrapEOF("@media (size: foo");
  TrapEOF("@media (size: foo ");
  TrapEOF("@media (size: foo)");
  TrapEOF("@media (size: foo) ");
  TrapEOF("@media ( size : foo ) ");
}

TEST_F(ParserTest, EOFOther) {
  TrapEOF(".a { margin: 5");
  TrapEOF(".a { margin: 5.5");
  TrapEOF(".a { color: rgb");
  TrapEOF(".a { color: rgb(80, 80, 80");
  TrapEOF(".a[");

  TrapEOF("", EXTRACT_CHARSET);
  TrapEOF("", PARSE_CHARSET);
  TrapEOF("'foo'", PARSE_CHARSET);
}

// Check that SkipPastDelimiter() correctly respects matching delimiters.
TEST_F(ParserTest, SkipPastDelimiter) {
  EXPECT_STREQ(" 6 7 8 9", SkipPast('5', "1 2 3 4 5 6 7 8 9"));
  EXPECT_STREQ(" 1, bar", SkipPast(',', "foo(a, b), 1, bar"));
  EXPECT_STREQ(" bar }", SkipPast('}', "foo: 'end brace: }'; } bar }"));
  EXPECT_STREQ(" h1 { color: blue}\n", SkipPast('}',
                                                "@three-dee {\n"
                                                "  @background-lighting {n"
                                                "    azimuth: 30deg;\n"
                                                "    elevation: 190deg;\n"
                                                "  }\n"
                                                "  h1 { color: red}\n"
                                                "}\n"
                                                "} h1 { color: blue}\n"));
  // Make sure we match malformed strings correctly.
  EXPECT_STREQ("\nfoo4: bar4\n",
               SkipPast('}',
                        "foo1: 'bar1}'\n"
                        "foo2: 'bar2}\n"  // Notice missing closing '
                        "foo3: bar3}\n"   // Actual closing }
                        "foo4: bar4\n"));
  // Make sure we match delimiters correct. Correct matching is specified
  // by the letters in the comment below. Two symbols with the same letter
  // above them should be matched. '-' mark closing delimiters that do not
  // match any opening ones. '*' marks the actual matching '}'.
  //                                 ABC--CB-D-E----EDA-*---
  EXPECT_STREQ("\"}", SkipPast('}', "(([))])}{)'})\"'}))}\"}"));

  FailureSkipPast('5', "abcdef");
  // Make sure we fail when a string is closed by EOF.
  FailureSkipPast('}', "'}");
  // Pattern:           ABC--CB-D-E----EDA--F----
  FailureSkipPast('}', "(([))])}{)'})\"'}))\"}'[]");
}

// Make sure we don't allow SkipPastDelimiter to recurse arbitrarily deep
// and fill the stack with stack frames.
// See b/7733984
TEST_F(ParserTest, SkipPastDelimiterRecusiveDepth) {
  string bad(1000000, '{');
  FailureSkipPast('}', bad);
}

TEST_F(ParserTest, ParseMediaQueries) {
  std::unique_ptr<Parser> a(new Parser("screen"));
  std::unique_ptr<MediaQueries> q(a->ParseMediaQueries());
  ASSERT_TRUE(nullptr != q.get());
  EXPECT_EQ(1, q->size());
  EXPECT_EQ(MediaQuery::NO_QUALIFIER, (*q)[0]->qualifier());
  EXPECT_EQ("screen", UnicodeTextToUTF8((*q)[0]->media_type()));

  // qualifier
  a = std::make_unique<Parser>("only screen");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ(MediaQuery::ONLY, (*q)[0]->qualifier());
  EXPECT_EQ("screen", UnicodeTextToUTF8((*q)[0]->media_type()));

  // media expression
  a = std::make_unique<Parser>("screen and (max-width: 640px)");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ("screen", UnicodeTextToUTF8((*q)[0]->media_type()));
  ASSERT_EQ(1, (*q)[0]->expressions().size());
  EXPECT_EQ("max-width", UnicodeTextToUTF8((*q)[0]->expression(0).name()));
  ASSERT_TRUE((*q)[0]->expression(0).has_value());
  EXPECT_EQ("640px", UnicodeTextToUTF8((*q)[0]->expression(0).value()));

  // tailing whitespaces of values are not trimmed.
  a = std::make_unique<Parser>("screen and (max-width:  640 px  )");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ("screen", UnicodeTextToUTF8((*q)[0]->media_type()));
  ASSERT_EQ(1, (*q)[0]->expressions().size());
  EXPECT_EQ("max-width", UnicodeTextToUTF8((*q)[0]->expression(0).name()));
  ASSERT_TRUE((*q)[0]->expression(0).has_value());
  EXPECT_EQ("640 px  ", UnicodeTextToUTF8((*q)[0]->expression(0).value()));

  // multiple queries
  a = std::make_unique<Parser>(
      "not screen and (max-width: 500px), projection and (color)");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ(2, q->size());
  EXPECT_EQ(MediaQuery::NOT, (*q)[0]->qualifier());
  EXPECT_EQ("screen", UnicodeTextToUTF8((*q)[0]->media_type()));
  ASSERT_EQ(1, (*q)[0]->expressions().size());
  EXPECT_EQ("max-width", UnicodeTextToUTF8((*q)[0]->expression(0).name()));
  ASSERT_TRUE((*q)[0]->expression(0).has_value());
  EXPECT_EQ("500px", UnicodeTextToUTF8((*q)[0]->expression(0).value()));
  EXPECT_EQ("projection", UnicodeTextToUTF8((*q)[1]->media_type()));
  ASSERT_EQ(1, (*q)[1]->expressions().size());
  EXPECT_EQ("color", UnicodeTextToUTF8((*q)[1]->expression(0).name()));
  ASSERT_FALSE((*q)[1]->expression(0).has_value());

  // empty input. never return NULL.
  a = std::make_unique<Parser>("");
  q.reset(a->ParseMediaQueries());
  EXPECT_TRUE(nullptr != q.get());
  EXPECT_EQ(0, q->size());

  // any media_type is allowed
  a = std::make_unique<Parser>("foobar");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ(1, q->size());
  EXPECT_EQ("foobar", UnicodeTextToUTF8((*q)[0]->media_type()));

  // Basic media query
  a = std::make_unique<Parser>("screen and (max-width: 640px)");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ("screen and (max-width: 640px)", q->ToString());

  // Missing "and" invalidates media query.
  a = std::make_unique<Parser>("screen (max-width: 640px)");
  q.reset(a->ParseMediaQueries());
  EXPECT_EQ("not all", q->ToString());
}

TEST_F(ParserTest, ImportInMiddle) {
  std::unique_ptr<Parser> p(
      new Parser(".a { color: red; }\n"
                 "@import url('foo.css');\n"
                 ".b { color: blue; }\n"));
  std::unique_ptr<Stylesheet> s(p->ParseStylesheet());
  EXPECT_EQ(0, s->imports().size());
  EXPECT_EQ(2, s->rulesets().size());
  EXPECT_TRUE(Parser::kImportError & p->errors_seen_mask());
  EXPECT_EQ("/* AUTHOR */\n\n\n\n.a {color: #ff0000}\n.b {color: #0000ff}\n",
            s->ToString());

  p = std::make_unique<Parser>(
      "@font-face { font-family: 'InFront'; }\n"
      "@import url('foo.css');\n"
      ".b { color: blue; }\n");
  s.reset(p->ParseStylesheet());
  EXPECT_EQ(0, s->imports().size());
  EXPECT_EQ(1, s->font_faces().size());
  EXPECT_EQ(1, s->rulesets().size());
  EXPECT_TRUE(Parser::kImportError & p->errors_seen_mask());
  EXPECT_EQ(
      "/* AUTHOR */\n\n\n@font-face { font-family: \"InFront\" }\n"
      ".b {color: #0000ff}\n",
      s->ToString());
}

TEST_F(ParserTest, ParseAnyParens) {
  std::unique_ptr<Parser> p(new Parser("(2 + 3) 9 7)"));
  std::unique_ptr<Value> value(p->ParseAny());
  // ParseAny() should parse past exactly "(2 + 3)".
  EXPECT_STREQ(" 9 7)", p->in_);
}

TEST_F(ParserTest, BadPartialImport) {
  const char kBadPartialImport[] = "@import url(R\xd5\x9b";
  Parser parser(kBadPartialImport);
  delete parser.ParseStylesheet();
  EXPECT_NE(Parser::kNoError, parser.errors_seen_mask());
}

TEST_F(ParserTest, BadPartialImportEncoding) {
  const char kBadPartialImportEncoding[] = "@import url(R\xd5";
  Parser parser(kBadPartialImportEncoding);
  delete parser.ParseStylesheet();
  EXPECT_NE(Parser::kNoError, parser.errors_seen_mask());
}

TEST_F(ParserTest, AtSupportsBasic) {
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p("@supports (display: grid) { .a { width: 1px } }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    EXPECT_TRUE(p.Done());
    ASSERT_EQ(1, t->rulesets().size());
    ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
    EXPECT_EQ("@supports (display: grid)", t->ruleset(0).group_prelude());
    EXPECT_EQ(0, t->ruleset(0).media_queries().size());
    const Stylesheet& body = t->ruleset(0).group_body();
    EXPECT_TRUE(body.charsets().empty());
    EXPECT_TRUE(body.imports().empty());
    EXPECT_TRUE(body.font_faces().empty());
    ASSERT_EQ(1, body.rulesets().size());
    ASSERT_EQ(Ruleset::RULESET, body.ruleset(0).type());
    EXPECT_EQ("@supports (display: grid) { .a {width: 1px} }",
              t->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, AtSupportsNestedParens) {
  Parser p(
      "@supports ((display: flex) and (not (display: grid)))"
      " { .b { width: 2px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  EXPECT_EQ("@supports ((display: flex) and (not (display: grid)))",
            t->ruleset(0).group_prelude());
  ASSERT_EQ(1, t->ruleset(0).group_body().rulesets().size());
}

TEST_F(ParserTest, AtSupportsString) {
  // A string in the prelude may contain '{', ')' and ';' without terminating
  // the prelude capture.
  Parser p("@supports (content: \"ab{cd)e;f\") { .c { width: 3px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  EXPECT_EQ("@supports (content: \"ab{cd)e;f\")",
            t->ruleset(0).group_prelude());
  ASSERT_EQ(1, t->ruleset(0).group_body().rulesets().size());
}

TEST_F(ParserTest, AtSupportsFontFace) {
  // Font feature query: the @font-face must live in the body's bucket, never
  // hoisted to the top level (that would move it outside its condition).
  Parser p(
      "@supports (font-variation-settings: normal) {"
      " @font-face { font-family: 'Cabin'; src: local('Wingdings'); } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_TRUE(t->font_faces().empty());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  const Stylesheet& body = t->ruleset(0).group_body();
  ASSERT_EQ(1, body.font_faces().size());
  EXPECT_EQ(2, body.font_face(0).declarations().size());
  EXPECT_TRUE(body.rulesets().empty());
}

TEST_F(ParserTest, AtLayerBlock) {
  Parser p(
      "@layer framework.base { .d { width: 4px } }\n"
      "@layer { .e { width: 5px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(2, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  EXPECT_EQ("@layer framework.base", t->ruleset(0).group_prelude());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(1).type());
  EXPECT_EQ("@layer", t->ruleset(1).group_prelude());
  ASSERT_EQ(1, t->ruleset(1).group_body().rulesets().size());
}

TEST_F(ParserTest, AtLayerStatement) {
  // Statement form stays an UnparsedRegion, and its order relative to
  // block-form @layer rules is preserved (cascade order depends on it).
  Parser p(
      "@layer a, b;\n"
      "@layer b { .f { width: 6px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  ASSERT_EQ(2, t->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());
  CssStringPiece bytes = t->ruleset(0).unparsed_region()
      ->bytes_in_original_buffer();
  EXPECT_EQ("@layer a, b;", string(bytes.data(), bytes.size()));
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(1).type());
  EXPECT_EQ("@layer b", t->ruleset(1).group_prelude());

  // Non-preservation mode: dropped with an error, like unknown at-rules.
  Parser q("@layer a, b;");
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & q.errors_seen_mask());
  EXPECT_EQ(0, t2->rulesets().size());
}

TEST_F(ParserTest, AtContainerNamedRange) {
  // Container name and range query are opaque prelude bytes.
  Parser p("@container sidebar (width >= 400px) { .g { width: 7px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  EXPECT_EQ("@container sidebar (width >= 400px)",
            t->ruleset(0).group_prelude());
  ASSERT_EQ(1, t->ruleset(0).group_body().rulesets().size());
}

TEST_F(ParserTest, NestedGroups) {
  Parser p("@layer x{@supports (a:b){@media screen{.a{width: 1px}}}}");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  EXPECT_EQ("@layer x", t->ruleset(0).group_prelude());
  const Stylesheet& layer_body = t->ruleset(0).group_body();
  ASSERT_EQ(1, layer_body.rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, layer_body.ruleset(0).type());
  EXPECT_EQ("@supports (a:b)", layer_body.ruleset(0).group_prelude());
  const Stylesheet& supports_body = layer_body.ruleset(0).group_body();
  // @media keeps the flatten-with-annotation model inside group bodies too.
  ASSERT_EQ(1, supports_body.rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, supports_body.ruleset(0).type());
  ASSERT_EQ(1, supports_body.ruleset(0).media_queries().size());
  EXPECT_EQ("screen", UnicodeTextToUTF8(
                          supports_body.ruleset(0).media_query(0)
                              .media_type()));
  EXPECT_EQ(
      "@layer x { @supports (a:b) { @media screen { .a {width: 1px} } } }",
      t->ruleset(0).ToString());
}

TEST_F(ParserTest, GroupInsideMedia) {
  Parser p("@media screen { @supports (a: b) { .a { width: 1px } } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  // The enclosing @media is an annotation on the group node (same model as
  // every other @media child); the body ruleset carries no annotation.
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(t->ruleset(0).media_query(0).media_type()));
  const Stylesheet& body = t->ruleset(0).group_body();
  ASSERT_EQ(1, body.rulesets().size());
  EXPECT_EQ(0, body.ruleset(0).media_queries().size());
}

TEST_F(ParserTest, ImportInsideGroupRejected) {
  Parser p(
      "@supports (a:b) { @import url(x.css); @charset \"utf-8\";"
      " .a { width: 1px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  // Both rejections demote to verbatim body children: mask clean.
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  EXPECT_TRUE(t->imports().empty());
  EXPECT_TRUE(t->charsets().empty());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  const Stylesheet& body = t->ruleset(0).group_body();
  EXPECT_TRUE(body.imports().empty());
  EXPECT_TRUE(body.charsets().empty());
  ASSERT_EQ(3, body.rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, body.ruleset(0).type());
  CssStringPiece bytes = body.ruleset(0).unparsed_region()
      ->bytes_in_original_buffer();
  EXPECT_EQ("@import url(x.css);", string(bytes.data(), bytes.size()));
  ASSERT_EQ(Ruleset::UNPARSED_REGION, body.ruleset(1).type());
  ASSERT_EQ(Ruleset::RULESET, body.ruleset(2).type());
}

TEST_F(ParserTest, GroupBodyInnerErrorDemotion) {
  // Inner failures demote *inside* the body (statement-level granularity);
  // the group node itself survives and the error mask stays clean, which is
  // the invariant css_combine's CleanParse depends on.
  Parser p(
      "@supports (a:b) {"
      " @keyframes k { 0% { top: 0 } }"
      " ,z { width: 1px }"
      " .a { width: 2px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  const Stylesheet& body = t->ruleset(0).group_body();
  ASSERT_EQ(3, body.rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, body.ruleset(0).type());
  ASSERT_EQ(Ruleset::RULESET, body.ruleset(1).type());
  EXPECT_TRUE(body.ruleset(1).selectors().is_dummy());
  ASSERT_EQ(Ruleset::RULESET, body.ruleset(2).type());
  EXPECT_FALSE(body.ruleset(2).selectors().is_dummy());
}

TEST_F(ParserTest, GroupNonPreservationInnerErrorKeepsMask) {
  // Non-preservation mirrors @media: the group node is attached, the broken
  // inner ruleset is lost, and the error mask stays set.
  Parser p("@supports (a:b) { ,z { width: 1px } .a { width: 2px } }");
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_NE(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
  const Stylesheet& body = t->ruleset(0).group_body();
  ASSERT_EQ(1, body.rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, body.ruleset(0).type());
}

TEST_F(ParserTest, TopLevelTrailingStraySemicolonRecovered) {
  // A stray ';' after the last statement of a sheet is skipped. Left alone it
  // made selector recovery scan to EOF and fail the whole sheet.
  struct Case {
    const char* css;
    int rulesets;
  };
  const Case kCases[] = {
      {"a{b:c};", 1},
      {"a{b:c};;", 1},
      {"a{b:c} ; \n ", 1},
      {"a{b:c}; /*x*/ ", 1},
      {";", 0},
  };
  for (bool preserve : {false, true}) {
    for (const Case& c : kCases) {
      SCOPED_TRACE(std::string(preserve ? "preservation " : "plain ") + c.css);
      Parser p(c.css);
      p.set_preservation_mode(preserve);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
      EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
      EXPECT_TRUE(p.Done());
      ASSERT_EQ(c.rulesets, t->rulesets().size());
      for (int i = 0; i < c.rulesets; ++i) {
        EXPECT_EQ(Ruleset::RULESET, t->ruleset(i).type());
      }
    }
  }
}

TEST_F(ParserTest, TopLevelLeadingOrMidStraySemicolonUnchanged) {
  // A ';' that is followed by another statement is NOT skipped: browsers make
  // it part of the next statement's selector and drop that statement, and the
  // parser keeps matching them. Preservation mode keeps the bytes as an
  // unparsed section (non-zero mask); the other mode drops the following rule.
  const char* kCases[] = {
      "a{b:c}; d{e:f}",
      ";a{b:c}",
      ";;a{b:c}",
      "a{b:c};;d{e:f}",
  };
  for (const char* css : kCases) {
    SCOPED_TRACE(css);
    {
      Parser p(css);
      p.set_preservation_mode(true);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
      EXPECT_TRUE(p.Done());
    }
    {
      Parser p(css);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_TRUE(p.Done());
      for (int i = 0; i < t->rulesets().size(); ++i) {
        EXPECT_NE(Ruleset::UNPARSED_REGION, t->ruleset(i).type());
      }
      // Only the rule before the ';' (if any) survives.
      EXPECT_EQ(css[0] == 'a' ? 1 : 0, t->rulesets().size());
    }
  }
}

TEST_F(ParserTest, TopLevelStraySemicolonKeepsRuleErrors) {
  // An error inside a rule is reported exactly as before; the skipped
  // trailing ';' neither hides it nor adds one.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "plain");
    Parser with_semi("d{e:f} a{padding-top:1.em};");
    with_semi.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t1(with_semi.ParseStylesheet());
    Parser without_semi("d{e:f} a{padding-top:1.em}");
    without_semi.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(without_semi.ParseStylesheet());
    EXPECT_NE(Parser::kNoError, with_semi.errors_seen_mask() |
                                    with_semi.unparseable_sections_seen_mask());
    EXPECT_EQ(without_semi.errors_seen_mask(), with_semi.errors_seen_mask());
    EXPECT_EQ(without_semi.unparseable_sections_seen_mask(),
              with_semi.unparseable_sections_seen_mask());
    EXPECT_EQ(t2->rulesets().size(), t1->rulesets().size());
    EXPECT_TRUE(with_semi.Done());
  }
}

TEST_F(ParserTest, TopLevelAtRuleSemicolonUnaffected) {
  // The ';' that ends an at-rule is part of the at-rule, not a stray one:
  // output is the same with and without a trailing ';' after the last rule.
  const char* kSheets[] = {
      "@import url(x);a{b:c}",
      "@charset \"utf-8\";a{b:c}",
      "@layer a,b;a{b:c}",
  };
  for (bool preserve : {false, true}) {
    for (const char* css : kSheets) {
      SCOPED_TRACE(std::string(preserve ? "preservation " : "plain ") + css);
      Parser p1(css);
      p1.set_preservation_mode(preserve);
      std::unique_ptr<Stylesheet> t1(p1.ParseStylesheet());
      std::string with_semi_css = std::string(css) + ";";
      Parser p2(with_semi_css);
      p2.set_preservation_mode(preserve);
      std::unique_ptr<Stylesheet> t2(p2.ParseStylesheet());
      EXPECT_EQ(p1.errors_seen_mask(), p2.errors_seen_mask());
      EXPECT_EQ(p1.unparseable_sections_seen_mask(),
                p2.unparseable_sections_seen_mask());
      EXPECT_EQ(t1->ToString(), t2->ToString());
    }
  }
}

// The bytes of an unparsed region.
string RegionBytes(const Ruleset& ruleset) {
  CssStringPiece bytes = ruleset.unparsed_region()->bytes_in_original_buffer();
  return string(bytes.data(), bytes.size());
}

TEST_F(ParserTest, BlockStraySemicolonKeptWithNextStatement) {
  // A ';' in front of a statement in a block: browsers disagree on whether
  // the statement applies, so both are kept verbatim as one region. The rules
  // around them are parsed as usual.
  struct Case {
    const char* body;
    const char* region;
    int before;  // Parsed rules before the region.
    int after;   // Parsed rules after it.
  };
  const Case kCases[] = {
      // Leading, middle, double.
      {";.x{b:c}", ";.x{b:c}", 0, 0},
      {".a{b:c};.x{b:c}.d{e:f}", ";.x{b:c}", 1, 1},
      {".a{b:c}; ; .x { b: c } .d{e:f}", "; ; .x { b: c }", 1, 1},
      // A trailing ';' after the region is still dropped.
      {".a{b:c};.x{b:c};", ";.x{b:c}", 1, 0},
      {".a{b:c};/* } */.x{b:c}", ";/* } */.x{b:c}", 1, 0},
      // Before an at-rule. A statement without a block does not end the
      // region: some browsers read on to the next block.
      {".a{b:c};@font-face{b:c}.d{e:f}", ";@font-face{b:c}", 1, 1},
      {".a{b:c};@page{b:c}", ";@page{b:c}", 1, 0},
      {".a{b:c};@supports (g:h){.x{b:c}}.d{e:f}",
       ";@supports (g:h){.x{b:c}}", 1, 1},
      {";@layer x;.x{b:c}.d{e:f}", ";@layer x;.x{b:c}", 0, 1},
      {";b:c;.x{b:c}.d{e:f}", ";b:c;.x{b:c}", 0, 1},
      // Braces that do not end the block.
      {";.x[y=\"}\"]{b:\"}\"}.d{e:f}", ";.x[y=\"}\"]{b:\"}\"}", 0, 1},
      {";.x\\{y{b:url({})}.d{e:f}", ";.x\\{y{b:url({})}", 0, 1},
      {";.x{b:c)}.d{e:f}", ";.x{b:c)}", 0, 1},
  };
  for (const char* group :
       {"@media screen", "@supports (a:b)", "@layer l", "@container (a:b)"}) {
    const bool media = string(group) == "@media screen";
    for (const Case& c : kCases) {
      const string css = string(group) + "{" + c.body + "}.last{b:c}";
      SCOPED_TRACE(css);
      Parser p(css);
      p.set_preservation_mode(true);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
      EXPECT_TRUE(Parser::kSelectorError & p.unparseable_sections_seen_mask());
      EXPECT_TRUE(p.Done());
      const int in_block = c.before + 1 + c.after;
      ASSERT_EQ(media ? in_block + 1 : 2, t->rulesets().size());
      // The block ends where it did: the rule after it is outside.
      const Ruleset& last = t->ruleset(t->rulesets().size() - 1);
      ASSERT_EQ(Ruleset::RULESET, last.type());
      EXPECT_TRUE(last.media_queries().empty());
      const Stylesheet& body = media ? *t : t->ruleset(0).group_body();
      if (!media) {
        ASSERT_EQ(in_block, body.rulesets().size());
      }
      EXPECT_EQ(0, body.font_faces().size());
      for (int i = 0; i < in_block; ++i) {
        const Ruleset& r = body.ruleset(i);
        if (i == c.before) {
          ASSERT_EQ(Ruleset::UNPARSED_REGION, r.type());
          EXPECT_EQ(c.region, RegionBytes(r));
        } else {
          EXPECT_EQ(Ruleset::RULESET, r.type());
        }
        EXPECT_EQ(media ? 1 : 0, r.media_queries().size());
      }
    }
  }
}

TEST_F(ParserTest, NestedBlockStraySemicolonKept) {
  // The innermost block holds the region, and every closing brace is found.
  Parser p(
      "@layer l{@supports (a:b){@media screen{.a{b:c};.x{b:c}}.d{e:f}}"
      ".g{h:i}}.last{b:c}");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(2, t->rulesets().size());
  const Stylesheet& layer = t->ruleset(0).group_body();
  ASSERT_EQ(2, layer.rulesets().size());
  const Stylesheet& supports = layer.ruleset(0).group_body();
  ASSERT_EQ(3, supports.rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, supports.ruleset(1).type());
  EXPECT_EQ(";.x{b:c}", RegionBytes(supports.ruleset(1)));
  EXPECT_EQ(1, supports.ruleset(1).media_queries().size());
  EXPECT_TRUE(supports.ruleset(2).media_queries().empty());
}

TEST_F(ParserTest, BlockStraySemicolonWithoutSafeRegionFails) {
  // No verbatim form that is safe on its own: the error is kept, so that the
  // whole sheet is left as it is.
  const char* kCases[] = {
      // No block between the ';' and the end of the enclosing block.
      "@media screen{.a{b:c};.x}.d{e:f}",
      "@supports (a:b){.a{b:c};.x}.d{e:f}",
      "@layer l{.a{b:c};@layer x;}.d{e:f}",
      // Unbalanced.
      "@media screen{;.x:is(.y{b:c}}.d{e:f}",
      "@container (a:b){;.x[y{b:c}}.d{e:f}",
      // EOF.
      "@media screen{.a{b:c};.x{b:c",
      "@supports (a:b){.a{b:c};.x",
      // Written without an @media block.
      "@media{.a{b:c};.x{b:c}}",
      "@supports (a:b){@media{;.x{b:c}}}",
  };
  for (const char* css : kCases) {
    SCOPED_TRACE(css);
    Parser p(css);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_NE(Parser::kNoError, p.errors_seen_mask());
    EXPECT_TRUE(p.Done());
  }
}

TEST_F(ParserTest, BlockStraySemicolonWithoutPreservationMode) {
  // Nothing can be kept verbatim: the statement is left out and the error
  // says so. The rest of the sheet is still parsed.
  for (const char* css :
       {"@media screen{.a{b:c};.x{b:c}.d{e:f}}.last{b:c}",
        "@supports (a:b){.a{b:c};;.x{b:c}.d{e:f}}.last{b:c}"}) {
    SCOPED_TRACE(css);
    Parser p(css);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_TRUE(Parser::kSelectorError & p.errors_seen_mask());
    EXPECT_TRUE(p.Done());
    const string text = t->ToString();
    EXPECT_NE(string::npos, text.find("a {")) << text;
    EXPECT_EQ(string::npos, text.find("x {")) << text;
    EXPECT_NE(string::npos, text.find("d {")) << text;
    EXPECT_NE(string::npos, text.find("last {")) << text;
  }
}

TEST_F(ParserTest, GroupBodyTailStraySemicolonRecovered) {
  // With nothing after it in the block, a ';' means the same everywhere and
  // is dropped.
  for (const char* css :
       {"@supports (a:b){.x{c:d};}", "@layer l{.x{c:d};}",
        "@container (a:b){.x{c:d} ; ; /* e */ }"}) {
    for (bool preserve : {false, true}) {
      SCOPED_TRACE(string(preserve ? "preservation " : "plain ") + css);
      Parser p(css);
      p.set_preservation_mode(preserve);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
      EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
      EXPECT_TRUE(p.Done());
      ASSERT_EQ(1, t->rulesets().size());
      ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
      const Stylesheet& body = t->ruleset(0).group_body();
      ASSERT_EQ(1, body.rulesets().size());
      EXPECT_EQ(Ruleset::RULESET, body.ruleset(0).type());
    }
  }
}

TEST_F(ParserTest, MediaBodyTailStraySemicolonRecovered) {
  // The regression that motivated the recovery: with no '{' left in the body,
  // selector recovery used to eat the @media block's closing '}' hunting for
  // one, run to EOF, and fail the whole sheet — so it was served unminified
  // and uncombinable. It must now parse cleanly.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p("@media screen{.x{color:red};}");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    EXPECT_TRUE(p.Done());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ(Ruleset::RULESET, t->ruleset(0).type());
    ASSERT_EQ(1, t->ruleset(0).media_queries().size());
    EXPECT_EQ("screen",
              UnicodeTextToUTF8(t->ruleset(0).media_query(0).media_type()));
  }
}

TEST_F(ParserTest, MediaBodyOnlyStraySemicolon) {
  // A body holding nothing but a ';' is accepted as an empty block. @media has
  // no AST node of its own, so the empty block simply stops being emitted
  // rather than falling back to original bytes.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    {
      // Only a ';': zero rulesets, clean masks.
      Parser p("@media screen{;}");
      p.set_preservation_mode(preserve);
      std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
      EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
      EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
      EXPECT_TRUE(p.Done());
      EXPECT_EQ(0, t->rulesets().size());
    }
  }
}

TEST_F(ParserTest, MediaBodyStraySemicolonAfterNestedMedia) {
  // Nested @media is deliberately not parsed: in preservation mode the inner
  // block is saved verbatim as an unparsed region carrying the outer "screen"
  // annotation, which demotes the error to the unparseable mask. A trailing
  // stray ';' after it used to derail selector recovery through the outer
  // closing brace and fail the sheet anyway; the recovery now keeps the
  // demotion intact, so the inner bytes survive untouched.
  Parser p("@media screen{@media print{a{b:c}};}");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  EXPECT_TRUE(p.Done());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());
  CssStringPiece bytes =
      t->ruleset(0).unparsed_region()->bytes_in_original_buffer();
  EXPECT_EQ("@media print{a{b:c}}", string(bytes.data(), bytes.size()));
  // Those verbatim bytes are exactly what CssMinify re-emits for an unparsed
  // region, so the inner block survives serialization unchanged.
  EXPECT_NE(string::npos, t->ToString().find("@media print{a{b:c}}"));
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  EXPECT_EQ("screen",
            UnicodeTextToUTF8(t->ruleset(0).media_query(0).media_type()));
}

TEST_F(ParserTest, GroupBodyGarbageCrossingBraceFallsBack) {
  // Non-';' garbage at statement position with no '{' after it: selector
  // recovery scans past the group's closing brace to EOF. Accepted
  // @media-parity contract (the same input inside @media fails identically
  // today): the error is *preserved* — never a clean mask alongside byte
  // loss — so downstream falls back to the original bytes.
  Parser p("@supports (a:b) { .x { width: 1px } ) }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_NE(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(0, t->rulesets().size());
}

TEST_F(ParserTest, MediaBodyGarbageCrossingBraceFallsBack) {
  // The same residual from the @media side, pinned so the ';' recovery above
  // is not mistaken for general garbage tolerance: only the literal ';' is
  // special-cased. Non-';' garbage at statement position with no '{' after it
  // still lets selector recovery scan past the block's closing brace to EOF,
  // and the error is *preserved* — never a clean mask alongside byte loss —
  // so downstream falls back to the original bytes. Unlike the group case
  // there is no @media node to drop, so the rule parsed before the garbage
  // stays in the flattened sheet; that residue is inert precisely because the
  // preserved error forces the byte-for-byte fallback.
  Parser p("@media screen { .x { width: 1px } ) }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_NE(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(1, t->rulesets().size());
}

TEST_F(ParserTest, GroupUnbalancedEOF) {
  // EOF before the body's '}': the error must be preserved (no verbatim
  // save), exactly like @media, so downstream falls back to original bytes.
  Parser p("@supports (a:b) { .a { width: 1px }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_TRUE(Parser::kAtRuleError & p.errors_seen_mask());
  EXPECT_EQ(0, t->rulesets().size());
}

TEST_F(ParserTest, GroupDepthLimit) {
  // 17 nested groups: the 17th exceeds kMaxGroupRuleDepth (16) and is
  // demoted to a verbatim UnparsedRegion child of the 16th body; the mask
  // stays clean in preservation mode.
  string css;
  for (int i = 0; i < 17; ++i) {
    css += "@supports (a:b){";
  }
  css += ".a{width: 1px}";
  for (int i = 0; i < 17; ++i) {
    css += "}";
  }
  Parser p(css);
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  const Stylesheet* sheet = t.get();
  for (int i = 0; i < 16; ++i) {
    ASSERT_EQ(1, sheet->rulesets().size()) << "depth " << i;
    ASSERT_EQ(Ruleset::GROUP_RULE, sheet->ruleset(0).type()) << "depth " << i;
    sheet = &sheet->ruleset(0).group_body();
  }
  ASSERT_EQ(1, sheet->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, sheet->ruleset(0).type());
  CssStringPiece bytes = sheet->ruleset(0).unparsed_region()
      ->bytes_in_original_buffer();
  EXPECT_EQ("@supports (a:b){.a{width: 1px}}",
            string(bytes.data(), bytes.size()));
}

TEST_F(ParserTest, MediaQueriesBytesLimit) {
  // Very long media lists on blocks with many statements are refused: the
  // parser reports an error so that callers leave the stylesheet alone.
  const int kRepeat = 1000;
  string queries = "a", expressions = "a", rules, font_faces, at_rules, groups;
  for (int i = 0; i < kRepeat; ++i) {
    queries += ",a";
    expressions += " and (b)";
    rules += "b{}";
    font_faces += "@font-face{}";
    at_rules += "@c;";
    groups += "@layer{}";
  }
  const string text(10 * kRepeat, 'a');
  const string kTooMuch[] = {
      "@media " + queries + "{" + rules + "}",
      "@media " + queries + "{" + font_faces + "}",
      "@media " + queries + "{" + at_rules + "}",
      "@media " + queries + "{" + groups + "}",
      "@media " + expressions + "{" + rules + "}",
      "@media " + text + "{" + rules + "}",
      "@media (" + text + ":" + text + "){" + rules + "}",
      "@media (" + text + ">1){" + rules + "}",
      "@supports (a:b){@media " + queries + "{" + rules + "}}",
  };
  for (const string& css : kTooMuch) {
    SCOPED_TRACE(css.substr(0, 30));
    Parser p(css);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> t(p.ParseRawStylesheet());
    EXPECT_TRUE(p.errors_seen_mask() & Parser::kMediaError);
    EXPECT_TRUE(p.Done());
    int64_t bytes = 0;
    for (const Ruleset* ruleset : t->rulesets()) {
      bytes += ruleset->media_queries().ApproximateBytes();
    }
    for (const FontFace* font_face : t->font_faces()) {
      bytes += font_face->media_queries().ApproximateBytes();
    }
    EXPECT_GE(Parser::MaxMediaQueriesBytes(css.size()), bytes);
  }

  // The same queries and the same rules side by side are fine.
  const string css = "@media " + queries + "{b{}}@media a{" + rules + "}";
  Parser p(css);
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseRawStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(kRepeat + 1, t->rulesets().size());
}

TEST_F(ParserTest, MediaRangeSyntax) {
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p("@media (width >= 768px) { .a { width: 1px } }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    ASSERT_EQ(Ruleset::RULESET, t->ruleset(0).type());
    ASSERT_EQ(1, t->ruleset(0).media_queries().size());
    const MediaQuery& query = t->ruleset(0).media_query(0);
    EXPECT_EQ(MediaQuery::NO_QUALIFIER, query.qualifier());
    EXPECT_EQ("", UnicodeTextToUTF8(query.media_type()));
    ASSERT_EQ(1, query.expressions().size());
    EXPECT_TRUE(query.expression(0).is_raw());
    ASSERT_TRUE(query.expression(0).has_value());
    EXPECT_EQ("width >= 768px",
              UnicodeTextToUTF8(query.expression(0).value()));
    EXPECT_EQ("(width >= 768px)", query.ToString());
  }
}

TEST_F(ParserTest, MediaRangeDoubleAndGeneralEnclosed) {
  Parser p(
      "@media (400px <= width <= 700px) { .a { width: 1px } }\n"
      "@media ((min-width: 400px) or (hover)) { .b { width: 2px } }\n"
      "@media screen and (width >= 768px) and (color) "
      "{ .c { width: 3px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(3, t->rulesets().size());

  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  ASSERT_EQ(1, t->ruleset(0).media_query(0).expressions().size());
  EXPECT_TRUE(t->ruleset(0).media_query(0).expression(0).is_raw());
  EXPECT_EQ("400px <= width <= 700px",
            UnicodeTextToUTF8(
                t->ruleset(0).media_query(0).expression(0).value()));

  // General-enclosed: the whole parenthesized disjunction is ONE raw
  // expression (query-level 'or' between expressions still demotes).
  ASSERT_EQ(1, t->ruleset(1).media_queries().size());
  ASSERT_EQ(1, t->ruleset(1).media_query(0).expressions().size());
  EXPECT_TRUE(t->ruleset(1).media_query(0).expression(0).is_raw());
  EXPECT_EQ("(min-width: 400px) or (hover)",
            UnicodeTextToUTF8(
                t->ruleset(1).media_query(0).expression(0).value()));

  // Structured and raw expressions mix under 'and'.
  ASSERT_EQ(1, t->ruleset(2).media_queries().size());
  const MediaQuery& query = t->ruleset(2).media_query(0);
  EXPECT_EQ("screen", UnicodeTextToUTF8(query.media_type()));
  ASSERT_EQ(2, query.expressions().size());
  EXPECT_TRUE(query.expression(0).is_raw());
  EXPECT_EQ("width >= 768px",
            UnicodeTextToUTF8(query.expression(0).value()));
  EXPECT_FALSE(query.expression(1).is_raw());
  EXPECT_EQ("color", UnicodeTextToUTF8(query.expression(1).name()));
}

TEST_F(ParserTest, MediaRawDeepCopy) {
  // Every ruleset inside @media gets its annotation via DeepCopy: the raw
  // flag and bytes must survive the copy chain.
  Parser p("@media (width >= 768px) { .a { width: 1px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  std::unique_ptr<MediaQueries> copy(t->ruleset(0).media_queries().DeepCopy());
  ASSERT_EQ(1, copy->size());
  ASSERT_EQ(1, (*copy)[0]->expressions().size());
  EXPECT_TRUE((*copy)[0]->expression(0).is_raw());
  EXPECT_EQ("width >= 768px",
            UnicodeTextToUTF8((*copy)[0]->expression(0).value()));
  EXPECT_EQ(t->ruleset(0).media_queries().ToString(), copy->ToString());
}

TEST_F(ParserTest, MediaOrStillDemotes) {
  // Query-level 'or' between expressions is not modeled: the whole query is
  // an error, so in preservation mode the whole @media block demotes to a
  // verbatim UnparsedRegion and in non-preservation mode becomes "not all".
  Parser p("@media (a) or (b) { .a { width: 1px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_NE(Parser::kNoError, p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());

  Parser q("@media (a) or (b) { .a { width: 1px } }");
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_TRUE(Parser::kMediaError & q.errors_seen_mask());
  ASSERT_EQ(1, t2->rulesets().size());
  ASSERT_EQ(1, t2->ruleset(0).media_queries().size());
  EXPECT_EQ(MediaQuery::NOT, t2->ruleset(0).media_query(0).qualifier());
  EXPECT_EQ("all",
            UnicodeTextToUTF8(t2->ruleset(0).media_query(0).media_type()));
}

TEST_F(ParserTest, ImportWithMQ4Media) {
  Parser p("@import url(x.css) (width >= 768px);");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->imports().size());
  EXPECT_EQ("x.css", UnicodeTextToUTF8(t->import(0).link()));
  ASSERT_EQ(1, t->import(0).media_queries().size());
  ASSERT_EQ(1, t->import(0).media_queries()[0]->expressions().size());
  EXPECT_TRUE(t->import(0).media_queries()[0]->expression(0).is_raw());
  EXPECT_EQ("width >= 768px",
            UnicodeTextToUTF8(
                t->import(0).media_queries()[0]->expression(0).value()));
}

TEST_F(ParserTest, ImportLayerAndSupportsConditionsAreNotMedia) {
  // Cascade-layer and supports() conditions are not media queries. Reading
  // the bare "layer" keyword as a media type would scope the import to a
  // medium that never matches, so such imports fail to parse instead.
  const char* kImports[] = {
      "@import url(x.css) layer;",
      "@import url(x.css) LAYER;",
      "@import url(x.css) layer(base);",
      "@import url(x.css) layer screen;",
      "@import 'x.css' supports(display: grid);",
  };
  for (const char* css : kImports) {
    SCOPED_TRACE(css);
    Parser p(css);
    p.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    // Preservation mode keeps the @import verbatim and demotes its error to
    // an unparseable section.
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_TRUE(Parser::kImportError & p.unparseable_sections_seen_mask());
    EXPECT_EQ(0, t->imports().size());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());

    Parser single(css);
    std::unique_ptr<Import> import(single.ParseAsSingleImport());
    EXPECT_TRUE(import.get() == nullptr);
    EXPECT_TRUE(Parser::kImportError & single.errors_seen_mask());
  }

  // A media type that merely starts with those words is still media.
  Parser p("@import url(x.css) layered, supports;");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->imports().size());
  EXPECT_EQ(2, t->import(0).media_queries().size());
}

TEST_F(ParserTest, CalcInMediaValue) {
  // Regression: the ':'-value capture used the error-reporting skip, so a
  // balanced calc() in a media value set kBlockError and (in preservation
  // mode) demoted the whole @media block.
  Parser p("@media (max-width: calc(100px + 2em)) { .a { width: 1px } }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, t->ruleset(0).type());
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  const MediaQuery& query = t->ruleset(0).media_query(0);
  ASSERT_EQ(1, query.expressions().size());
  EXPECT_FALSE(query.expression(0).is_raw());
  EXPECT_EQ("max-width", UnicodeTextToUTF8(query.expression(0).name()));
  EXPECT_EQ("calc(100px + 2em)",
            UnicodeTextToUTF8(query.expression(0).value()));
}

TEST_F(ParserTest, MediaRawExpressionInvalidUtf8) {
  // Invalid UTF-8 inside a raw (MQ4 range / general-enclosed) media
  // expression must not be silently sanitized: MediaExpression::NewRaw feeds
  // the captured bytes to UnicodeText::CopyUTF8, which rewrites them with
  // only a LOG(WARNING). The parse must report kUtf8Error so that, in
  // preservation mode, the whole @media statement demotes to a verbatim
  // UnparsedRegion holding the original bytes.
  const char kCss[] = "@media (width >= \xff) {a{b:c}}";

  Parser p(kCss);
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_TRUE(Parser::kUtf8Error & p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());
  CssStringPiece bytes =
      t->ruleset(0).unparsed_region()->bytes_in_original_buffer();
  EXPECT_EQ(kCss, string(bytes.data(), bytes.size()));

  // Non-preservation mode: the parse continues (the raw expression is kept),
  // but the error must be visible in the mask instead of a clean parse.
  Parser q(kCss);
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_TRUE(Parser::kUtf8Error & q.errors_seen_mask());
  ASSERT_EQ(1, t2->rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, t2->ruleset(0).type());
}

TEST_F(ParserTest, MediaColonValueInvalidUtf8) {
  // Same sanitization hole in the structured name:value capture: the value
  // bytes cross UnicodeText::CopyUTF8, which rewrites invalid UTF-8 with
  // only a LOG(WARNING). The parse must report kUtf8Error.
  const char kCss[] = "@media (max-width: \xff) {a{b:c}}";

  Parser p(kCss);
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_TRUE(Parser::kUtf8Error & p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::UNPARSED_REGION, t->ruleset(0).type());
  CssStringPiece bytes =
      t->ruleset(0).unparsed_region()->bytes_in_original_buffer();
  EXPECT_EQ(kCss, string(bytes.data(), bytes.size()));

  Parser q(kCss);
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_TRUE(Parser::kUtf8Error & q.errors_seen_mask());
  ASSERT_EQ(1, t2->rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, t2->ruleset(0).type());
}

TEST_F(ParserTest, MediaRawExpressionValidUtf8) {
  // Positive control: interchange-valid non-ASCII UTF-8 (U+00E9) is kept
  // without error in both capture forms — only bytes that CopyUTF8 would
  // alter demote the statement.
  Parser p("@media (\xc3\xa9 >= 1px) {a{b:c}}");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, t->ruleset(0).type());
  ASSERT_EQ(1, t->ruleset(0).media_queries().size());
  const MediaQuery& query = t->ruleset(0).media_query(0);
  ASSERT_EQ(1, query.expressions().size());
  EXPECT_TRUE(query.expression(0).is_raw());
  EXPECT_EQ("\xc3\xa9 >= 1px",
            UnicodeTextToUTF8(query.expression(0).value()));

  Parser q("@media (max-width: \xc3\xa9) {a{b:c}}");
  q.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
  EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t2->rulesets().size());
  ASSERT_EQ(Ruleset::RULESET, t2->ruleset(0).type());
  ASSERT_EQ(1, t2->ruleset(0).media_queries().size());
  const MediaQuery& query2 = t2->ruleset(0).media_query(0);
  ASSERT_EQ(1, query2.expressions().size());
  EXPECT_FALSE(query2.expression(0).is_raw());
  EXPECT_EQ("max-width", UnicodeTextToUTF8(query2.expression(0).name()));
  EXPECT_EQ("\xc3\xa9", UnicodeTextToUTF8(query2.expression(0).value()));
}

TEST_F(ParserTest, CalcAdditionOperator) {
  // Regression test for the calc()-addition cases ported from mod_pagespeed
  // 2.0's css_minify_test.cc (CssVarInCalc,
  // CustomPropertyCalcOperandsPreserved): a '+' that is not the sign of a
  // number used to fail value parsing (kNumberError), which dropped the
  // entire declaration in non-preservation mode. It now lexes as an
  // OPERATOR value, mirroring how '-' already lexed as an identifier.
  {
    Parser a("+ 2px");
    std::unique_ptr<Value> v(ParseAny(&a));
    ASSERT_TRUE(v.get() != nullptr);
    EXPECT_EQ(Value::OPERATOR, v->GetLexicalUnitType());
    EXPECT_EQ("+", UnicodeTextToUTF8(v->GetStringValue()));
  }
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    Parser p("h1 { width: calc(1px + 2px); }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ("h1 {width: calc(1px + 2px)}", t->ruleset(0).ToString());

    Parser q("h1 { width: calc(var(--sidebar) + 20px); }");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ("h1 {width: calc(var(--sidebar) + 20px)}",
              t2->ruleset(0).ToString());

    // Operands of a calc() expression stored in a custom property.
    Parser r(":root { --x: 1px + 2px; }");
    r.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t3(r.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, r.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, r.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t3->rulesets().size());
    EXPECT_EQ(":root {--x: 1px + 2px}", t3->ruleset(0).ToString());

    // A '+' directly attached to a number still parses as a signed number.
    Parser s(":root { --x: +2px; }");
    s.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t4(s.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, s.errors_seen_mask());
    ASSERT_EQ(1, t4->rulesets().size());
    EXPECT_EQ(":root {--x: +2px}", t4->ruleset(0).ToString());
  }
}

// =============================================================================
// Modern-CSS regression cases ported from mod_pagespeed 2.0's
// test/lib/css/css_minify_test.cc. The two CSS implementations stay separate
// on purpose and share test material rather than code: 2.0 asserts minified
// string output, while here we port the constructs and assert this parser's
// tree/serialization behavior instead. Cases that expose known AST-parser
// limitations pin the exact current behavior with a comment — teaching the
// AST parser full modern-CSS semantics would be a parser-feature change in
// its own right, and nothing these tests check requires it.
// =============================================================================

TEST_F(ParserTest, CustomPropertyNamesAreCaseSensitive) {
  Parser p(":root { --Test: 1; --test: 2; COLOR: red; Foo-Bar: 3; }");
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  const Declarations& decls = t->ruleset(0).declarations();
  ASSERT_EQ(4, decls.size());
  EXPECT_EQ("--Test", decls[0]->prop_text());
  EXPECT_EQ("--test", decls[1]->prop_text());
  // Ordinary names are still lowercased.
  EXPECT_EQ(Property::COLOR, decls[2]->prop());
  EXPECT_EQ("foo-bar", decls[3]->prop_text());
}

TEST_F(ParserTest, CustomPropertyValuesAreVerbatim) {
  Parser p(
      ":root { --gap: 0px; --c:   #ff0 ; --w: calc(var(--gap) + 1px) ; "
      "--n: 0.50em !important; --u: url(a.png) }");
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  ASSERT_EQ(1, t->rulesets().size());
  const Declarations& decls = t->ruleset(0).declarations();
  ASSERT_EQ(5, decls.size());
  EXPECT_EQ("--gap: 0px", decls[0]->ToString());
  EXPECT_EQ("--c: #ff0", decls[1]->ToString());
  EXPECT_EQ("--w: calc(var(--gap) + 1px)", decls[2]->ToString());
  EXPECT_EQ("--n: 0.50em !important", decls[3]->ToString());
  // url() values keep the structured form so URLs can still be rewritten.
  EXPECT_FALSE(decls[4]->has_verbatim_value());
  EXPECT_EQ("--u: url(a.png)", decls[4]->ToString());
}

TEST_F(ParserTest, ModernCssCustomProperties) {
  // Optimizer suite: CssCustomProperties, CssVarUsage, CssVarWithFallback.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    Parser p(":root { --my-color: #ff0; }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    ASSERT_EQ(1, t->ruleset(0).declarations().size());
    const Declaration* decl = t->ruleset(0).declarations()[0];
    EXPECT_EQ(Property::OTHER, decl->prop());
    EXPECT_EQ("--my-color", decl->prop_text());
    // Custom property values are opaque: kept as written, not canonicalized.
    EXPECT_EQ(":root {--my-color: #ff0}", t->ruleset(0).ToString());

    Parser q("h1 { color: var(--my-color); }");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ("h1 {color: var(--my-color)}", t2->ruleset(0).ToString());

    Parser r("h1 { color: var(--my-color, #ff0); }");
    r.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t3(r.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, r.errors_seen_mask());
    ASSERT_EQ(1, t3->rulesets().size());
    EXPECT_EQ("h1 {color: var(--my-color, #ffff00)}",
              t3->ruleset(0).ToString());

    // Optimizer suite: DoubleHyphenClassSelectorNotOpaque — a double hyphen inside a
    // class name is an ordinary identifier, not a custom property.
    Parser s(".foo--bar:hover { color: red }");
    s.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t4(s.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, s.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, s.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t4->rulesets().size());
    EXPECT_EQ(".foo--bar:hover {color: #ff0000}", t4->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssCustomPropertyValues) {
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    // Optimizer suite: CustomPropertyCommentBecomesTokenSeparator — the value
    // is kept as written, comment included, so the tokens stay apart.
    Parser p(":root { --x: a/*c*/b; }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ(":root {--x: a/*c*/b}", t->ruleset(0).ToString());

    // Optimizer suite: CustomPropertyInternalSpaceRunsPreserved — interior
    // whitespace runs are kept, as in 2.0.
    Parser q(":root { --msg: a   b; }");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ(":root {--msg: a   b}", t2->ruleset(0).ToString());

    // Optimizer suite: CustomPropertySelectorFragmentPreserved. KNOWN LIMITATION: a
    // selector fragment is not a representable value here — the declaration
    // is dropped in non-preservation mode and passed through verbatim in
    // preservation mode.
    Parser r(":root { --sel: .a > .b; }");
    r.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t3(r.ParseStylesheet());
    ASSERT_EQ(1, t3->rulesets().size());
    if (preserve) {
      EXPECT_EQ(Parser::kNoError, r.errors_seen_mask());
      EXPECT_EQ(
          static_cast<uint64_t>(Parser::kNumberError | Parser::kValueError |
                                Parser::kDeclarationError),
          r.unparseable_sections_seen_mask());
      EXPECT_EQ(":root {/* Unparsed declaration: */ --sel: .a > .b}",
                t3->ruleset(0).ToString());
    } else {
      EXPECT_EQ(
          static_cast<uint64_t>(Parser::kNumberError | Parser::kValueError |
                                Parser::kDeclarationError),
          r.errors_seen_mask());
      EXPECT_EQ(":root {}", t3->ruleset(0).ToString());
    }

    // Optimizer suite: CustomPropertyValueWithBalancedBraces. KNOWN LIMITATION: a {}
    // block inside a value is not representable — dropped/verbatim as
    // above; surrounding declarations still parse either way.
    Parser s(".a{--x: {a:b};color: red}");
    s.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t4(s.ParseStylesheet());
    ASSERT_EQ(1, t4->rulesets().size());
    if (preserve) {
      EXPECT_EQ(Parser::kNoError, s.errors_seen_mask());
      EXPECT_EQ(static_cast<uint64_t>(Parser::kBlockError |
                                      Parser::kSkippedTokenError |
                                      Parser::kDeclarationError),
                s.unparseable_sections_seen_mask());
      EXPECT_EQ(".a {/* Unparsed declaration: */ --x: {a:b}; color: #ff0000}",
                t4->ruleset(0).ToString());
    } else {
      EXPECT_EQ(static_cast<uint64_t>(Parser::kBlockError |
                                      Parser::kSkippedTokenError |
                                      Parser::kDeclarationError),
                s.errors_seen_mask());
      EXPECT_EQ(".a {color: #ff0000}", t4->ruleset(0).ToString());
    }
  }
}

TEST_F(ParserTest, ModernCssCustomPropertyUnterminated) {
  // Optimizer suite: CustomPropertyUnterminatedValueDoesNotCrash. The unterminated
  // ruleset raises kRulesetError but must not crash; the declaration itself
  // parses and survives.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p(".a{--x: 1px + 2px");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_TRUE(Parser::kRulesetError & p.errors_seen_mask());
    EXPECT_TRUE(p.Done());
    ASSERT_EQ(1, t->rulesets().size());
  }
}

TEST_F(ParserTest, ModernCssFunctionalPseudoclassParams) {
  // Optimizer suite: SelectorSpaceBeforeWhere/Is/Not/Has, CompoundSelectorNoSpace.
  //
  // Functional pseudo-class arguments are captured verbatim and re-emitted
  // on serialization (opaque pass-through), so these parse
  // cleanly in both modes and round-trip un-mangled. They used to report
  // kSelectorError and serialize with the arguments silently dropped
  // (".prose :where" — a selector no browser would match), demoting to a
  // byte-exact unparsed-selectors region in preservation mode.
  for (const char* css :
       {".prose :where(h2){color:red}", ".prose:where(h2){color:red}",
        ".div :is(.a,.b){color:red}", ".x :not(.y){color:red}",
        ".a :has(.b){color:red}"}) {
    SCOPED_TRACE(css);

    Parser p(css);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_TRUE(p.Done());
    ASSERT_EQ(1, t->rulesets().size());

    Parser q(css);
    q.set_preservation_mode(true);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    // A real parsed ruleset now, not an unparsed-selectors dummy region,
    // so its declarations are processed in preservation mode too.
    EXPECT_FALSE(t2->ruleset(0).selectors().is_dummy());

    // The selector survives un-mangled in both modes (declaration
    // serialization normalizes the color either way).
    const string selector = string(css).substr(0, string(css).find('{'));
    EXPECT_EQ(selector + " {color: #ff0000}", t->ruleset(0).ToString());
    EXPECT_EQ(selector + " {color: #ff0000}", t2->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssTailwindTypographyPattern) {
  // Optimizer suite: TailwindTypographyPattern — real-world Tailwind CSS v4 selector
  // with nested functional pseudo-classes and attribute selectors. The
  // nested balanced argument text round-trips verbatim in
  // both modes; this used to serialize as the matches-nothing
  // ".prose :where:not" in non-preservation mode and demote to a
  // byte-exact dummy region in preservation mode.
  const char* kCss =
      ".prose :where(h2):not(:where([class~=not-prose],[class~=not-prose] *))"
      "{color:red}";
  const char* kSerialized =
      ".prose :where(h2):not(:where([class~=not-prose],[class~=not-prose] *))"
      " {color: #ff0000}";

  Parser p(kCss);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->rulesets().size());
  EXPECT_EQ(kSerialized, t->ruleset(0).ToString());

  Parser q(kCss);
  q.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
  EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
  ASSERT_EQ(1, t2->rulesets().size());
  EXPECT_FALSE(t2->ruleset(0).selectors().is_dummy());
  EXPECT_EQ(kSerialized, t2->ruleset(0).ToString());
}

TEST_F(ParserTest, ModernCssFunctionalPseudoclassRoundTrip) {
  // Functional pseudo-class argument pass-through. Each
  // selector parses with kNoError in non-preservation mode and serializes
  // with its argument text verbatim, and serialization is idempotent
  // (parse -> ToString -> re-parse -> identical ToString).
  for (const char* selector :
       {":where(h2)", ":is(h1, h2)", ":not(.a, .b)", ":has(> img)",
        ":matches(.x)", ":lang(en)", ":nth-child(2n+1)",
        ":nth-child(2n of .foo)",
        // Nested functional pseudo-classes.
        ":not(:where(h2))", ":where(:is(.a, .b) > .c)",
        // A ')' inside a quoted string in the arguments does not terminate
        // the balanced capture.
        ":not([data-x=\")\"])",
        // Pseudo-element separator (::) with arguments.
        "::slotted(span)",
        // Tailwind-v4-style compound selector mixing element, class,
        // attribute, functional pseudo-class and plain pseudo-class.
        "a.x[href]:where(.y):hover",
        // The legacy documented-gap case from ParserTest.SelectorError.
        "div:nth-child(1n)",
        // Empty argument list: valid, and the parens are kept.
        ":where()"}) {
    SCOPED_TRACE(selector);
    const string css = string(selector) + "{color:red}";
    const string expected = string(selector) + " {color: #ff0000}";

    Parser p(css);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ(expected, t->ruleset(0).ToString());

    // Idempotence: re-parsing the serialization yields the same
    // serialization. (The Parser borrows the input buffer, so the
    // serialized text must outlive it — hence the named variable.)
    const string serialized = t->ruleset(0).ToString();
    Parser p2(serialized);
    std::unique_ptr<Stylesheet> t2(p2.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p2.errors_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ(expected, t2->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssFunctionalPseudoclassMalformed) {
  // An unbalanced argument list (EOF before ')') keeps the
  // pre-pass-through kSelectorError behavior.
  Parser p(".a:where(h2{ color:red }");
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_TRUE(Parser::kSelectorError & p.errors_seen_mask());
  EXPECT_TRUE(p.Done());
  EXPECT_EQ(0, t->rulesets().size());

  // Mixed stylesheet: a malformed functional pseudo-class in one ruleset
  // does not affect a well-formed functional-pseudo-class ruleset, and
  // the error mask still reports the bad one.
  Parser p2(".ok:where(h2){color:red} .a:where(h2{ color:red }");
  std::unique_ptr<Stylesheet> t2(p2.ParseStylesheet());
  EXPECT_TRUE(Parser::kSelectorError & p2.errors_seen_mask());
  EXPECT_TRUE(p2.Done());
  ASSERT_EQ(1, t2->rulesets().size());
  EXPECT_EQ(".ok:where(h2) {color: #ff0000}", t2->ruleset(0).ToString());
}

TEST_F(ParserTest, ModernCssDescendantCombinatorInsideAtRules) {
  // Optimizer suite: DescendantCombinatorInsideAtLayer,
  // DescendantCombinatorInsideNestedAtRules. The @layer/@supports group
  // structure itself parses cleanly, and with functional pseudo-class
  // pass-through the inner
  // functional-pseudo-class ruleset parses cleanly too.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    Parser p("@layer base{.prose :where(h2){font-weight:700}}");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    ASSERT_EQ(Ruleset::GROUP_RULE, t->ruleset(0).type());
    EXPECT_EQ("@layer base", t->ruleset(0).group_prelude());
    ASSERT_EQ(1, t->ruleset(0).group_body().rulesets().size());

    Parser q(
        "@layer base{@supports (display:grid){.prose :where(h2){color:red}}}");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, q.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    ASSERT_EQ(Ruleset::GROUP_RULE, t2->ruleset(0).type());
    EXPECT_EQ("@layer base", t2->ruleset(0).group_prelude());
    const Stylesheet& layer_body = t2->ruleset(0).group_body();
    ASSERT_EQ(1, layer_body.rulesets().size());
    ASSERT_EQ(Ruleset::GROUP_RULE, layer_body.ruleset(0).type());
    EXPECT_EQ("@supports (display:grid)",
              layer_body.ruleset(0).group_prelude());
    ASSERT_EQ(1, layer_body.ruleset(0).group_body().rulesets().size());
  }
}

TEST_F(ParserTest, ModernCssMediaFeatureColonSpace) {
  // Optimizer suite: MediaFeatureColonSpacePreserved. Accepted without error in both
  // modes; serialization normalizes "max-width :" to "max-width:", which is
  // semantically safe.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p("@media (max-width : 600px){h1{color:red}}");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    EXPECT_EQ(Parser::kNoError, p.unparseable_sections_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ("@media (max-width: 600px) { h1 {color: #ff0000} }",
              t->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssDescendantBeforePseudoClass) {
  // Optimizer suite: SelectorSpaceBeforeHover, SelectorSpaceBeforeFirstChild,
  // SelectorSpaceBeforePseudoElement. A descendant combinator before a
  // non-functional pseudo-class/element parses cleanly — the space is
  // preserved as DESCENDANT, not glued into a compound selector.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    Parser p(".nav :hover{color:blue}");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    ASSERT_EQ(2, t->ruleset(0).selector(0).size());
    EXPECT_EQ(SimpleSelectors::DESCENDANT,
              t->ruleset(0).selectors()[0]->at(1)->combinator());
    EXPECT_EQ(".nav :hover {color: #0000ff}", t->ruleset(0).ToString());

    Parser q("ul :first-child{color:red}");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ("ul :first-child {color: #ff0000}", t2->ruleset(0).ToString());

    Parser r(".card ::before{content:''}");
    r.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t3(r.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, r.errors_seen_mask());
    ASSERT_EQ(1, t3->rulesets().size());
    EXPECT_EQ(".card ::before {content: \"\"}", t3->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssEscapedSpaceInSelector) {
  // Optimizer suite: EscapedSpaceInSelectorPreserved,
  // EscapedSpaceBeforeCombinatorPreserved. The escaped space is part of the
  // class identifier and must survive; the serializer emits it as "\ ".
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");

    Parser p(".a\\ { color: red; }");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ(".a\\  {color: #ff0000}", t->ruleset(0).ToString());

    Parser q(".a\\  > b { color: red; }");
    q.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
    EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
    ASSERT_EQ(1, t2->rulesets().size());
    EXPECT_EQ(".a\\  > b {color: #ff0000}", t2->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssTrailingBackslashAtEof) {
  // Optimizer suite: TrailingBackslashAtEofDoesNotCrash. The dangling escape raises
  // kSelectorError but the preceding ruleset survives and nothing crashes.
  for (bool preserve : {false, true}) {
    SCOPED_TRACE(preserve ? "preservation" : "non-preservation");
    Parser p("h1{color:red}\\");
    p.set_preservation_mode(preserve);
    std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
    EXPECT_TRUE(Parser::kSelectorError & p.errors_seen_mask());
    EXPECT_TRUE(p.Done());
    ASSERT_EQ(1, t->rulesets().size());
    EXPECT_EQ("h1 {color: #ff0000}", t->ruleset(0).ToString());
  }
}

TEST_F(ParserTest, ModernCssDeepNestingDoesNotCrash) {
  // Optimizer suite: Phase5DeepNestingDoesNotCrash. 200 nested blocks far exceed
  // kMaxGroupRuleDepth; the parser must terminate without crashing.
  string css;
  for (int i = 0; i < 200; ++i) {
    css += "a{";
  }
  css += "color:red";
  for (int i = 0; i < 200; ++i) {
    css += "}";
  }

  Parser p(css);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(
      static_cast<uint64_t>(Parser::kBlockError | Parser::kDeclarationError),
      p.errors_seen_mask());
  EXPECT_TRUE(p.Done());

  Parser q(css);
  q.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t2(q.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, q.errors_seen_mask());
  EXPECT_EQ(
      static_cast<uint64_t>(Parser::kBlockError | Parser::kDeclarationError),
      q.unparseable_sections_seen_mask());
  EXPECT_TRUE(q.Done());
}

TEST_F(ParserTest, UnicodeRangeLexingShapes) {
  // Companion to CalcAdditionOperator pinning how unicode-range values lex
  // now that a non-numeric '+' is an OPERATOR. net/instaweb's
  // collect_dependencies_filter reconstructs the original token text from
  // these parsed values to evaluate basic-text coverage, so the shapes are
  // a contract:
  //  - Digit-leading tokens keep lexing as IDENT "U" + NUMBER whose
  //    "-XXXX" tail became a dimension unit (verbatim bytes preserved).
  //  - Letter-leading tokens (U+FEFF) lex as IDENT "U" + OPERATOR "+" +
  //    IDENT "FEFF" --- before the OPERATOR change they failed value
  //    parsing and demoted to UNPARSEABLE dummies in preservation mode.
  //  - Wildcard tokens (U+26??) still fail value parsing and demote.
  Parser p("@font-face { unicode-range: U+0000-00FF, U+FEFF; }");
  p.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t(p.ParseStylesheet());
  EXPECT_EQ(Parser::kNoError, p.errors_seen_mask());
  ASSERT_EQ(1, t->font_faces().size());
  const FontFace& face = t->font_face(0);
  ASSERT_EQ(1, face.declarations().size());
  const Declaration& decl = *face.declarations().at(0);
  EXPECT_EQ("unicode-range", decl.prop_text());
  ASSERT_TRUE(decl.values() != nullptr);
  const Values& values = *decl.values();
  ASSERT_EQ(6, values.size());
  EXPECT_EQ(Value::IDENT, values.get(0)->GetLexicalUnitType());
  EXPECT_EQ("U", UnicodeTextToUTF8(values.get(0)->GetIdentifierText()));
  EXPECT_EQ(Value::NUMBER, values.get(1)->GetLexicalUnitType());
  EXPECT_EQ("+0000", values.get(1)->bytes_in_original_buffer());
  EXPECT_EQ("-00FF", values.get(1)->GetDimensionUnitText());
  EXPECT_EQ(Value::COMMA, values.get(2)->GetLexicalUnitType());
  EXPECT_EQ(Value::IDENT, values.get(3)->GetLexicalUnitType());
  EXPECT_EQ("U", UnicodeTextToUTF8(values.get(3)->GetIdentifierText()));
  EXPECT_EQ(Value::OPERATOR, values.get(4)->GetLexicalUnitType());
  EXPECT_EQ("+", UnicodeTextToUTF8(values.get(4)->GetStringValue()));
  EXPECT_EQ(Value::IDENT, values.get(5)->GetLexicalUnitType());
  EXPECT_EQ("FEFF", UnicodeTextToUTF8(values.get(5)->GetIdentifierText()));

  // Wildcard forms still fail value parsing and demote to an UNPARSEABLE
  // dummy carrying the verbatim declaration bytes in preservation mode.
  Parser w("@font-face { unicode-range: U+26??; }");
  w.set_preservation_mode(true);
  std::unique_ptr<Stylesheet> t2(w.ParseStylesheet());
  ASSERT_EQ(1, t2->font_faces().size());
  const FontFace& wface = t2->font_face(0);
  ASSERT_EQ(1, wface.declarations().size());
  EXPECT_EQ(Property::UNPARSEABLE,
            wface.declarations().at(0)->property().prop());
}

// Non-ASCII text must behave the same whether plain char is signed (MSVC and
// clang-cl on Windows) or unsigned: UTF-8 bytes above 0x7F are not negative.
TEST_F(ParserTest, NonAsciiUtf8IteratesAsCodepoints) {
  const string utf8 = "caf\xC3\xA9 \xE2\x82\xAC \xF0\x9F\x98\x80";
  UnicodeText text = UTF8ToUnicodeText(utf8);
  std::vector<char32> runes;
  for (UnicodeText::const_iterator it = text.begin(); it != text.end(); ++it) {
    runes.push_back(*it);
  }
  ASSERT_EQ(8, runes.size());
  EXPECT_EQ('f', runes[2]);
  EXPECT_EQ(0xE9, runes[3]);
  EXPECT_EQ(0x20AC, runes[5]);
  EXPECT_EQ(0x1F600, runes[7]);
  UnicodeText::const_iterator last = text.begin();
  for (int i = 0; i < 3; ++i) ++last;
  EXPECT_EQ(2, last.utf8_length());
  EXPECT_EQ("\xC3\xA9", last.get_utf8_string());
}

TEST_F(ParserTest, NonAsciiIdentLowercaseAndRoundTrip) {
  const string upper = "CAF\xC3\x89";
  EXPECT_EQ("caf\xC3\x89",
            UnicodeTextToUTF8(LowercaseAscii(UTF8ToUnicodeText(upper))));

  Parser a("font-family: caf\xC3\xA9");
  std::unique_ptr<Declarations> declarations(a.ParseDeclarations());
  ASSERT_EQ(1, declarations->size());
  const Values* values = declarations->get(0)->values();
  ASSERT_EQ(1, values->size());
  EXPECT_EQ("caf\xC3\xA9",
            UnicodeTextToUTF8(values->get(0)->GetIdentifierText()));
  EXPECT_EQ("caf\xC3\xA9", values->get(0)->ToString());

  Parser b("content: \"\xE2\x82\xAC sign\"");
  std::unique_ptr<Declarations> content(b.ParseDeclarations());
  ASSERT_EQ(1, content->size());
  const Values* strings = content->get(0)->values();
  ASSERT_EQ(1, strings->size());
  EXPECT_EQ("\xE2\x82\xAC sign",
            UnicodeTextToUTF8(strings->get(0)->GetStringValue()));
}

}  // namespace Css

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

#include "pagespeed/kernel/base/escaping.h"

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

class EscapingTest : public testing::Test {
 public:
  void ExpectEscape(const char* name, const char* expect, const char* in) {
    GoogleString out_unquoted, out_quoted;
    EscapeToJsStringLiteral(in, false, &out_unquoted);
    EscapeToJsStringLiteral(in, true, &out_quoted);
    EXPECT_STREQ(expect, out_unquoted) << " on test " << name;
    EXPECT_STREQ(StrCat("\"", expect, "\""), out_quoted) << " on test " << name;
  }
};

// Decodes the escapes EscapeToJsStringLiteral writes: \\ and \xNN.
GoogleString DecodeJsLiteral(StringPiece literal) {
  GoogleString out;
  for (size_t i = 0; i < literal.size(); ++i) {
    if (literal[i] != '\\') {
      out.push_back(literal[i]);
    } else if (literal.substr(i, 2) == "\\\\") {
      out.push_back('\\');
      ++i;
    } else {
      EXPECT_EQ("\\x", literal.substr(i, 2)) << literal;
      uint32 code = 0;
      EXPECT_TRUE(AccumulateHexValue(literal[i + 2], &code)) << literal;
      EXPECT_TRUE(AccumulateHexValue(literal[i + 3], &code)) << literal;
      out.push_back(static_cast<char>(code));
      i += 3;
    }
  }
  return out;
}

TEST_F(EscapingTest, JsEscapeBasic) {
  ExpectEscape("normal", "abc", "abc");
  ExpectEscape("single_quote", "abc\\x27d", "abc'd");
  ExpectEscape("double_quote", "abc\\x22d", "abc\"d");
  ExpectEscape("less_than", "abc\\x3cd", "abc<d");
  ExpectEscape("greater_than", "abc\\x3ed", "abc>d");
  ExpectEscape("ampersand", "abc\\x26d", "abc&d");
  ExpectEscape("backslash", "abc\\\\d", "abc\\d");
  ExpectEscape("line_ends", "abc\\x0a\\x0dde", "abc\n\rde");
  ExpectEscape("tab", "abc\\x09d", "abc\td");
  ExpectEscape("delete", "abc\\x7fd",
               "abc\x7F"
               "d");
}

TEST_F(EscapingTest, JsEscapeCopiesOtherCharacters) {
  ExpectEscape("slash", "/s", "/s");
  ExpectEscape("dashes", "-----!", "-----!");
  ExpectEscape("url", "http://a.com/b?c=d#e", "http://a.com/b?c=d#e");
  ExpectEscape("utf8", "caf\xC3\xA9", "caf\xC3\xA9");
}

TEST_F(EscapingTest, JsEscapeMarkup) {
  ExpectEscape("end_tag", "Foo\\x3c/script\\x3eBar", "Foo</script>Bar");
  ExpectEscape("comment", "\\x3c!-- a --\\x3e", "<!-- a -->");
}

// The exact output for every byte, and it decodes to the same byte.
TEST_F(EscapingTest, JsEscapeEveryByte) {
  GoogleString all_bytes;
  for (int i = 0; i < 256; ++i) {
    const char byte = static_cast<char>(i);
    const StringPiece in(&byte, 1);
    all_bytes.push_back(byte);
    GoogleString expected(1, byte);
    if (byte == '\\') {
      expected = "\\\\";
    } else if (i < 0x20 || i == 0x7F ||
               StringPiece("'\"<>&").find(byte) != StringPiece::npos) {
      expected = absl::StrFormat("\\x%02x", i);
    }
    GoogleString out;
    EscapeToJsStringLiteral(in, false, &out);
    EXPECT_EQ(expected, out) << i;
    EXPECT_EQ(in, DecodeJsLiteral(out)) << i;
  }
  GoogleString out;
  EscapeToJsStringLiteral(all_bytes, false, &out);
  EXPECT_EQ(all_bytes, DecodeJsLiteral(out));
}

TEST_F(EscapingTest, JsEscapeEmptyAndQuoted) {
  ExpectEscape("empty", "", "");
  // With quotes asked for, a quote inside is still encoded.
  GoogleString out;
  EscapeToJsStringLiteral("a\"b'c", true, &out);
  EXPECT_EQ("\"a\\x22b\\x27c\"", out);
}

// Text that already looks escaped decodes to itself.
TEST_F(EscapingTest, JsEscapeOfEscapedText) {
  const char kIn[] = "\\x27 \\\\ \\u003c \\";
  GoogleString out;
  EscapeToJsStringLiteral(kIn, false, &out);
  EXPECT_EQ("\\\\x27 \\\\\\\\ \\\\u003c \\\\", out);
  EXPECT_EQ(kIn, DecodeJsLiteral(out));
}

GoogleString JsFileLiteral(StringPiece in) {
  GoogleString out;
  EscapeToJsFileStringLiteral(in, &out);
  return out;
}

// Decodes a whole literal of EscapeToJsFileStringLiteral, with its quotes.
GoogleString DecodeJsFileLiteral(StringPiece literal) {
  EXPECT_GE(literal.size(), 2u);
  const char quote = literal[0];
  EXPECT_TRUE(quote == '"' || quote == '\'') << literal;
  EXPECT_EQ(quote, literal[literal.size() - 1]) << literal;
  const StringPiece body = literal.substr(1, literal.size() - 2);
  EXPECT_EQ(StringPiece::npos, body.find(quote)) << literal;
  // Rewrite the escapes DecodeJsLiteral does not know, keeping pairs of
  // backslashes together.
  GoogleString simple;
  for (size_t i = 0; i < body.size(); ++i) {
    const StringPiece two = body.substr(i, 2);
    if (two == "\\\\" || two == "\\x") {
      two.AppendToString(&simple);
      ++i;
    } else if (two == "\\n") {
      simple.append("\\x0a");
      ++i;
    } else if (two == "\\r") {
      simple.append("\\x0d");
      ++i;
    } else if (body.substr(i, 6) == "\\u2028") {
      simple.append("\xE2\x80\xA8");
      i += 5;
    } else if (body.substr(i, 6) == "\\u2029") {
      simple.append("\xE2\x80\xA9");
      i += 5;
    } else {
      simple.push_back(body[i]);
    }
  }
  return DecodeJsLiteral(simple);
}

// Every byte decodes to itself, in a literal with either kind of quotes.
TEST_F(EscapingTest, JsFileLiteralEveryByte) {
  GoogleString all_bytes;
  for (int i = 0; i < 256; ++i) {
    all_bytes.push_back(static_cast<char>(i));
  }
  all_bytes.append("\xE2\x80\xA8 \xE2\x80\xA9");
  // One more of a kind makes the literal use the other kind.
  for (const char* extra : {"'", "\""}) {
    const GoogleString in = StrCat(all_bytes, extra);
    const GoogleString out = JsFileLiteral(in);
    EXPECT_EQ(*extra == '"' ? '\'' : '"', out[0]);
    EXPECT_EQ(in, DecodeJsFileLiteral(out));
    for (char c : out) {
      const unsigned char code = static_cast<unsigned char>(c);
      EXPECT_TRUE(code >= 0x20 && code != 0x7F) << static_cast<int>(code);
    }
  }
}

TEST_F(EscapingTest, JsFileLiteralPicksTheRarerQuote) {
  EXPECT_EQ("\"\"", JsFileLiteral(""));
  EXPECT_EQ("\"abc\"", JsFileLiteral("abc"));
  EXPECT_EQ("'a=\"b\"'", JsFileLiteral("a=\"b\""));
  EXPECT_EQ("\"a='b'\"", JsFileLiteral("a='b'"));
  EXPECT_EQ("'\"a\"+\\x27'", JsFileLiteral("\"a\"+'"));
  EXPECT_EQ("\"'a'+\\x22\"", JsFileLiteral("'a'+\""));
  // A tie takes double quotes.
  EXPECT_EQ("\"\\x22'\"", JsFileLiteral("\"'"));
}

TEST_F(EscapingTest, JsFileLiteralOtherCharacters) {
  EXPECT_EQ("\"a<b>c&d/e\"", JsFileLiteral("a<b>c&d/e"));
  EXPECT_EQ("\"a\\\\b\"", JsFileLiteral("a\\b"));
  EXPECT_EQ("\"a\\r\\nb\\x09\\x7f\"", JsFileLiteral("a\r\nb\t\x7F"));
  EXPECT_EQ(StringPiece("\"\\x00\""), JsFileLiteral(StringPiece("\0", 1)));
  EXPECT_EQ("\"a\\u2028b\\u2029\"", JsFileLiteral("a\xE2\x80\xA8"
                                                  "b\xE2\x80\xA9"));
  // Other characters with the same first bytes, and a cut-off one.
  EXPECT_EQ("\"\xE2\x80\xA6\xE2\x80\"", JsFileLiteral("\xE2\x80\xA6\xE2\x80"));
}

// Appends to what is there.
TEST_F(EscapingTest, JsFileLiteralAppends) {
  GoogleString out = "var a = ";
  EscapeToJsFileStringLiteral("x", &out);
  EXPECT_EQ("var a = \"x\"", out);
}

TEST_F(EscapingTest, JsonEscapeBasic) {
  GoogleString out;
  EscapeToJsonStringLiteral("abc\1\3\n\t\"\\", true, &out);
  EXPECT_EQ("\"abc\\u0001\\u0003\\u000a\\u0009\\u0022\\u005c\"", out);
}

TEST_F(EscapingTest, JsonEscapeAppend) {
  GoogleString out;
  EscapeToJsonStringLiteral("ab", true, &out);
  EscapeToJsStringLiteral("cd", false, &out);
  EXPECT_EQ("\"ab\"cd", out);
}

TEST_F(EscapingTest, JsonEscapeKeepsUtf8Verbatim) {
  // Bytes above 0x7F in valid UTF-8 input are part of multi-byte
  // sequences and need no escaping in JSON; writing each one as \u00xx
  // would decode to unrelated Latin-1 characters and corrupt the text.
  GoogleString out;
  // "caf<0xC3><0xA9>" is "café"; <0xE2><0x82><0xAC> is the euro sign.
  EscapeToJsonStringLiteral("caf\xC3\xA9 \xE2\x82\xAC", true, &out);
  EXPECT_EQ("\"caf\xC3\xA9 \xE2\x82\xAC\"", out);
  // A four-byte sequence stays verbatim as well.
  out.clear();
  EscapeToJsonStringLiteral("\xF0\x9F\x92\xA9", true, &out);
  EXPECT_EQ("\"\xF0\x9F\x92\xA9\"", out);
  // Control characters and JSON metacharacters are still escaped.
  out.clear();
  EscapeToJsonStringLiteral("a\x01\"\\\x7F", true, &out);
  EXPECT_EQ("\"a\\u0001\\u0022\\u005c\x7F\"", out);
}

TEST_F(EscapingTest, JsonEscapeEscapesMalformedUtf8) {
  // Bytes that do not form a well-formed UTF-8 sequence would make the
  // output invalid JSON if passed through, so each is escaped as \u00xx.
  GoogleString out;

  // A continuation byte with no lead byte.
  EscapeToJsonStringLiteral("a\x80" "b", true, &out);
  EXPECT_EQ("\"a\\u0080b\"", out);

  // A truncated two-byte sequence at the end of the input.
  out.clear();
  EscapeToJsonStringLiteral("caf\xC3", true, &out);
  EXPECT_EQ("\"caf\\u00c3\"", out);

  // A three-byte sequence whose last continuation byte is missing: the
  // lead byte and the orphaned continuation byte are escaped singly.
  out.clear();
  EscapeToJsonStringLiteral("\xE2\x82z", true, &out);
  EXPECT_EQ("\"\\u00e2\\u0082z\"", out);

  // An overlong encoding is not well-formed UTF-8.
  out.clear();
  EscapeToJsonStringLiteral("\xC0\xAF", true, &out);
  EXPECT_EQ("\"\\u00c0\\u00af\"", out);

  // A surrogate half (U+D800) is not a character and not valid UTF-8.
  out.clear();
  EscapeToJsonStringLiteral("\xED\xA0\x80", true, &out);
  EXPECT_EQ("\"\\u00ed\\u00a0\\u0080\"", out);

  // A code point above U+10FFFF is not valid UTF-8 either.
  out.clear();
  EscapeToJsonStringLiteral("\xF4\x90\x80\x80", true, &out);
  EXPECT_EQ("\"\\u00f4\\u0090\\u0080\\u0080\"", out);
}

}  // namespace

}  // namespace net_instaweb

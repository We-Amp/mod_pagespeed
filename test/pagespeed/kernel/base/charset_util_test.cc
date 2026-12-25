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

#include "pagespeed/kernel/base/charset_util.h"

#include <cstring>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

class CharsetUtilTest : public testing::Test {
 public:
  CharsetUtilTest() {}

  // buffer must point to a large enough char array, and target will be set to
  // point to it with the correct length.
  void TestCharsetForBom(const StringPiece bom, const StringPiece contents,
                         const StringPiece charset) {
    GoogleString target = StrCat(bom, contents);
    EXPECT_EQ(charset, GetCharsetForBom(target));
  }

 private:
  CharsetUtilTest(const CharsetUtilTest&) = delete;
  CharsetUtilTest& operator=(const CharsetUtilTest&) = delete;
};

TEST_F(CharsetUtilTest, ProperBom) {
  EXPECT_EQ(3, std::strlen(kUtf8Bom));
  EXPECT_EQ(0xEF, static_cast<unsigned char>(kUtf8Bom[0]));
  EXPECT_EQ(0xBB, static_cast<unsigned char>(kUtf8Bom[1]));
  EXPECT_EQ(0xBF, static_cast<unsigned char>(kUtf8Bom[2]));
}

TEST_F(CharsetUtilTest, StripUtf8Bom) {
  StringPiece originalContents("<!DOCTYPE yadda yadda>");
  GoogleString contents;

  originalContents.CopyToString(&contents);
  StringPiece noBomContents(contents);
  EXPECT_FALSE(StripUtf8Bom(&noBomContents));
  EXPECT_STREQ(originalContents, noBomContents);

  contents = StrCat(kUtf8Bom, originalContents);
  StringPiece utf8Contents(contents);
  EXPECT_TRUE(StripUtf8Bom(&utf8Contents));
  EXPECT_STREQ(originalContents, utf8Contents);

  contents = StrCat(kUtf16BigEndianBom, originalContents);
  StringPiece utf16beContents(contents);
  EXPECT_FALSE(StripUtf8Bom(&utf16beContents));
  EXPECT_STREQ(StrCat(kUtf16BigEndianBom, originalContents), utf16beContents);
}

TEST_F(CharsetUtilTest, GetCharsetForBom) {
  StringPiece contents("<!DOCTYPE yadda yadda>");

  TestCharsetForBom(StringPiece(), contents, StringPiece());

  TestCharsetForBom(StringPiece(kUtf8Bom, STATIC_STRLEN(kUtf8Bom)), contents,
                    kUtf8Charset);

  TestCharsetForBom(
      StringPiece(kUtf16BigEndianBom, STATIC_STRLEN(kUtf16BigEndianBom)),
      contents, kUtf16BigEndianCharset);

  TestCharsetForBom(
      StringPiece(kUtf16LittleEndianBom, STATIC_STRLEN(kUtf16LittleEndianBom)),
      contents, kUtf16LittleEndianCharset);

  TestCharsetForBom(
      StringPiece(kUtf32BigEndianBom, STATIC_STRLEN(kUtf32BigEndianBom)),
      contents, kUtf32BigEndianCharset);

  TestCharsetForBom(
      StringPiece(kUtf32LittleEndianBom, STATIC_STRLEN(kUtf32LittleEndianBom)),
      contents, kUtf32LittleEndianCharset);
}

TEST_F(CharsetUtilTest, IsUtf8Name) {
  EXPECT_TRUE(IsUtf8Name("utf-8"));
  EXPECT_TRUE(IsUtf8Name("UTF-8"));
  EXPECT_TRUE(IsUtf8Name("utf8"));
  for (const char* charset : {"", " utf-8", "\"utf-8\"", "utf-16", "gbk"}) {
    EXPECT_FALSE(IsUtf8Name(charset)) << charset;
  }
}

TEST_F(CharsetUtilTest, ScriptReadsTheSameInAnyCharset) {
  for (const char* script : {
           "", "a = 'e';",
           "a = '\xc3\xa9';",          // U+00E9
           "a = '\xc3\xa9\\n';",       // two bytes: a pair in both groups
           "a = '\xe9';",              // a quote is never a second byte
           "a = '\xe9t\xe9_\xe9 0';",  // but these can be, or a space ends it
           "a = '\xe4\xb8\xad';",      // U+4E2D
           "a = '\xe2\x80\xa6';",      // U+2026
           "a = '\xff\\n\x80\\n';",    // not a first byte
       }) {
    EXPECT_TRUE(ScriptReadsTheSameInAnyCharset(script)) << script;
  }
  for (const char* script : {
           "a = '\x83\\n';",
           "a = '\xe9\\n';",
           "a = '\xa0\\n';",  // a first byte in GBK only
           "a = `\xe9`;",
           "[\xe9]",
           "{\xe9}",
           "\xe9|a",
           "\xe9^a",
           "\xe9@a",
           "\xe9~a",
           "a = '\xe4\xb8\xad\\n';",  // the third byte is a first one
           "a = '\xc4\x83\x5c';",     // in Shift_JIS, C4 is a character
           "a = '\x1b$B';",           // ISO-2022-JP
           "// \xe2\x80\xa8 a",
           "// \xe2\x80\xa9 a",
       }) {
    EXPECT_FALSE(ScriptReadsTheSameInAnyCharset(script)) << script;
  }
  EXPECT_FALSE(ScriptReadsTheSameInAnyCharset(StringPiece("a\0;\0", 4)));
}

}  // namespace
}  // namespace net_instaweb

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

////#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

bool StripUtf8Bom(StringPiece* contents) {
  bool result = false;
  StringPiece bom;
  bom.set(kUtf8Bom, STATIC_STRLEN(kUtf8Bom));
  if (strings::StartsWith(*contents, bom)) {
    contents->remove_prefix(bom.length());
    result = true;
  }
  return result;
}

const StringPiece GetCharsetForBom(const StringPiece contents) {
  // Bad/empty data?
  if (contents.empty()) {
    return StringPiece();
  }
  // If it starts with a printable ASCII character it can't have a BOM, and
  // since that's the most common case and the comparisons below are relatively
  // expensive, test this here for early exit.
  if (contents[0] >= ' ' && contents[0] <= '~') {
    return StringPiece();
  }

  // Check for the BOMs we know about. Since some BOMs contain NUL(s) we have
  // to use STATIC_STRLEN and manual StringPiece construction.
  StringPiece bom;
  bom.set(kUtf8Bom, STATIC_STRLEN(kUtf8Bom));
  if (strings::StartsWith(contents, bom)) {
    return kUtf8Charset;
  }
  bom.set(kUtf16BigEndianBom, STATIC_STRLEN(kUtf16BigEndianBom));
  if (strings::StartsWith(contents, bom)) {
    return kUtf16BigEndianCharset;
  }
  // UTF-16LE's BOM is a leading substring of UTF-32LE's BOM, so we must
  // check the longer one first. All the others have unique prefixes.
  bom.set(kUtf32LittleEndianBom, STATIC_STRLEN(kUtf32LittleEndianBom));
  if (strings::StartsWith(contents, bom)) {
    return kUtf32LittleEndianCharset;
  }
  bom.set(kUtf16LittleEndianBom, STATIC_STRLEN(kUtf16LittleEndianBom));
  if (strings::StartsWith(contents, bom)) {
    return kUtf16LittleEndianCharset;
  }
  bom.set(kUtf32BigEndianBom, STATIC_STRLEN(kUtf32BigEndianBom));
  if (strings::StartsWith(contents, bom)) {
    return kUtf32BigEndianCharset;
  }

  return StringPiece();
}

bool IsValidUtf8(StringPiece text) {
  const size_t n = text.size();
  size_t i = 0;
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(text[i]);
    if (c < 0x80) {
      ++i;
      continue;
    }
    size_t len;
    unsigned char lo = 0x80, hi = 0xBF;  // bounds of the second byte
    if (c >= 0xC2 && c <= 0xDF) {
      len = 2;
    } else if (c >= 0xE0 && c <= 0xEF) {
      len = 3;
      if (c == 0xE0) lo = 0xA0;
      if (c == 0xED) hi = 0x9F;
    } else if (c >= 0xF0 && c <= 0xF4) {
      len = 4;
      if (c == 0xF0) lo = 0x90;
      if (c == 0xF4) hi = 0x8F;
    } else {
      return false;
    }
    if (n - i < len) {
      return false;
    }
    const unsigned char c1 = static_cast<unsigned char>(text[i + 1]);
    if (c1 < lo || c1 > hi) {
      return false;
    }
    for (size_t k = 2; k < len; ++k) {
      const unsigned char ck = static_cast<unsigned char>(text[i + k]);
      if (ck < 0x80 || ck > 0xBF) {
        return false;
      }
    }
    i += len;
  }
  return true;
}

bool IsUtf8Name(StringPiece charset) {
  return StringCaseEqual(charset, kUtf8Charset) ||
         StringCaseEqual(charset, "utf8");
}

bool ScriptReadsTheSameInAnyCharset(StringPiece script) {
  // Byte ranges as in https://encoding.spec.whatwg.org/. Whether the last byte
  // is the first one of a character: in GBK, gb18030, Big5 or EUC-KR, and in
  // Shift_JIS. That does not depend on which characters exist: where two bytes
  // are not one, a decoder reads an ASCII second byte again, by itself. The
  // four-byte characters of gb18030 have only digits in them, and EUC-JP has
  // no ASCII bytes in a character.
  bool in_double_byte = false;
  bool in_shift_jis = false;
  for (size_t i = 0, n = script.size(); i < n; ++i) {
    const unsigned char c = static_cast<unsigned char>(script[i]);
    // UTF-16 has NUL bytes where there is any ASCII, and ISO-2022-JP needs ESC.
    if (c == 0 || c == 0x1B) {
      return false;
    }
    if (c < 0x80) {
      if ((in_double_byte || in_shift_jis) && c >= 0x40 && c != 0x7F &&
          c != '_' && !IsAsciiAlphaNumeric(script[i])) {
        return false;
      }
      in_double_byte = false;
      in_shift_jis = false;
      continue;
    }
    // U+2028 and U+2029 end a line.
    if (c == 0xE2 && (script.substr(i).starts_with("\xE2\x80\xA8") ||
                      script.substr(i).starts_with("\xE2\x80\xA9"))) {
      return false;
    }
    in_double_byte = !in_double_byte && c >= 0x81 && c <= 0xFE;
    in_shift_jis =
        !in_shift_jis && ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC));
  }
  return true;
}

}  // namespace net_instaweb

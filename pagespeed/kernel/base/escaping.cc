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

#include <cstddef>

////#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// Appends to *escaped. The quotes of both kinds, <, > and & are written as \xNN,
// so the output has no character with a meaning in HTML or in XML, and it does
// not matter which kind of quotes the caller puts around it. Control
// characters are written the same way. See the header for what is copied.
void EscapeToJsStringLiteral(const StringPiece& original, bool add_quotes,
                             GoogleString* escaped) {
  static const char kHexDigits[] = "0123456789abcdef";
  // Optimistically assume no escaping will be required and reserve enough space
  // for that result.  This assumes that either escaped is empty (or nearly so),
  // or reserve(...) behaves sanely and only vector doubles rather than
  // increasing size linearly.  The latter is true in gcc at least (but not true
  // of some implementations of std::vector, thus the caveat).
  escaped->reserve(escaped->size() + original.size() + (add_quotes ? 2 : 0));
  if (add_quotes) {
    (*escaped) += "\"";
  }
  for (size_t c = 0; c < original.length(); ++c) {
    const unsigned char code = static_cast<unsigned char>(original[c]);
    if (code == '\\') {
      (*escaped) += "\\\\";
    } else if (code < 0x20 || code == 0x7F || code == '\'' || code == '"' ||
               code == '<' || code == '>' || code == '&') {
      (*escaped) += "\\x";
      (*escaped) += kHexDigits[code >> 4];
      (*escaped) += kHexDigits[code & 0xF];
    } else {
      (*escaped) += original[c];
    }
  }
  if (add_quotes) {
    (*escaped) += "\"";
  }
}

void EscapeToJsFileStringLiteral(const StringPiece& original,
                                 GoogleString* escaped) {
  static const char kHexDigits[] = "0123456789abcdef";
  size_t double_quotes = 0;
  size_t single_quotes = 0;
  for (size_t c = 0; c < original.length(); ++c) {
    if (original[c] == '"') {
      ++double_quotes;
    } else if (original[c] == '\'') {
      ++single_quotes;
    }
  }
  const char quote = double_quotes <= single_quotes ? '"' : '\'';
  escaped->reserve(escaped->size() + original.size() + 2);
  (*escaped) += quote;
  for (size_t c = 0; c < original.length(); ++c) {
    const unsigned char code = static_cast<unsigned char>(original[c]);
    if (code == '\\') {
      (*escaped) += "\\\\";
    } else if (code == '\n') {
      (*escaped) += "\\n";
    } else if (code == '\r') {
      (*escaped) += "\\r";
    } else if (code < 0x20 || code == 0x7F || original[c] == quote) {
      (*escaped) += "\\x";
      (*escaped) += kHexDigits[code >> 4];
      (*escaped) += kHexDigits[code & 0xF];
    } else if (code == 0xE2 && original.substr(c, 3) == "\xE2\x80\xA8") {
      (*escaped) += "\\u2028";
      c += 2;
    } else if (code == 0xE2 && original.substr(c, 3) == "\xE2\x80\xA9") {
      (*escaped) += "\\u2029";
      c += 2;
    } else {
      (*escaped) += original[c];
    }
  }
  (*escaped) += quote;
}

namespace {

// Returns the length in bytes (2..4) of the well-formed UTF-8 sequence
// starting at the beginning of the given string, or 0 when the lead byte
// cannot begin one (a lone continuation byte or a reserved byte) or the
// sequence is truncated or ill-formed (overlong encodings and surrogate
// halves included).
size_t Utf8SequenceLengthIfValid(const StringPiece& sequence) {
  unsigned char lead = static_cast<unsigned char>(sequence[0]);
  size_t length;
  unsigned char min_second = 0x80;
  unsigned char max_second = 0xBF;
  if (lead >= 0xC2 && lead <= 0xDF) {
    length = 2;  // 0xC0 and 0xC1 could only start overlong sequences.
  } else if (lead == 0xE0) {
    length = 3;
    min_second = 0xA0;  // Below that the sequence would be overlong.
  } else if (lead == 0xED) {
    length = 3;
    max_second = 0x9F;  // Above that the sequence is a surrogate half.
  } else if (lead >= 0xE1 && lead <= 0xEF) {
    length = 3;  // 0xED is handled above.
  } else if (lead == 0xF0) {
    length = 4;
    min_second = 0x90;  // Below that the sequence would be overlong.
  } else if (lead >= 0xF1 && lead <= 0xF3) {
    length = 4;
  } else if (lead == 0xF4) {
    length = 4;
    max_second = 0x8F;  // Above that the code point exceeds U+10FFFF.
  } else {
    return 0;
  }

  if (sequence.size() < length) {
    return 0;
  }
  unsigned char second = static_cast<unsigned char>(sequence[1]);
  if (second < min_second || second > max_second) {
    return 0;
  }
  for (size_t i = 2; i < length; ++i) {
    unsigned char continuation = static_cast<unsigned char>(sequence[i]);
    if (continuation < 0x80 || continuation > 0xBF) {
      return 0;
    }
  }
  return length;
}

}  // namespace

void EscapeToJsonStringLiteral(const StringPiece& original, bool add_quotes,
                               GoogleString* escaped) {
  // Optimistically assume no escaping will be required and reserve enough space
  // for that result.
  escaped->reserve(escaped->size() + original.size() + (add_quotes ? 2 : 0));
  if (add_quotes) {
    (*escaped) += "\"";
  }
  for (size_t c = 0; c < original.length(); ++c) {
    unsigned char code = static_cast<unsigned char>(original[c]);

    // Control characters, the JSON metacharacters and < > stay escaped.
    if (code <= 0x1F || code == '<' || code == '>' || code == '"' ||
        code == '\\') {
      *(escaped) += absl::StrFormat("\\u00%02x", code);
      continue;
    }

    if (code < 0x80) {
      (*escaped) += original[c];
      continue;
    }

    // Well-formed multi-byte UTF-8 sequences are copied verbatim so the
    // output decodes back to the same text; a byte that does not belong
    // to one (or continues a malformed sequence) is escaped as \u00xx so
    // the output stays valid JSON.
    size_t sequence_length = Utf8SequenceLengthIfValid(original.substr(c));
    if (sequence_length > 0) {
      escaped->append(original.substr(c, sequence_length).as_string());
      c += sequence_length - 1;
    } else {
      *(escaped) += absl::StrFormat("\\u00%02x", code);
    }
  }
  if (add_quotes) {
    (*escaped) += "\"";
  }
}

}  // namespace net_instaweb

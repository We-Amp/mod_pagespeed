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

#include "pagespeed/kernel/http/compressed_body.h"

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/packs/entity_decode.h"

namespace net_instaweb {

namespace {

// `url` without its query and fragment.
StringPiece PathOf(StringPiece url) {
  return url.substr(0, url.find_first_of("?#"));
}

bool HasCompressedSignature(StringPiece body) {
  return body.starts_with("\x1f\x8b") ||        // gzip
         body.starts_with("\x28\xb5\x2f\xfd");  // zstd
}

// Whether `text` holds a control character other than tab, line feed, form
// feed and carriage return.
bool HasControlCharacter(StringPiece text) {
  for (char c : text) {
    if (static_cast<unsigned char>(c) < 0x20 && c != '\t' && c != '\n' &&
        c != '\f' && c != '\r') {
      return true;
    }
  }
  return false;
}

// Whether `body` starts the way an image, a font or a PDF does.
bool HasBinarySignature(StringPiece body) {
  static const StringPiece kSignatures[] = {
      "\x89PNG",
      "GIF8",
      "\xff\xd8\xff",
      "RIFF",
      "BM",
      "II*",
      "MM",
      "%PDF",
      "wOFF",
      "wOF2",
      "OTTO",
      "true",
      StringPiece("\0\0\1\0", 4),  // ICO
      StringPiece("\0\0\2\0", 4),  // CUR
      StringPiece("\0\1\0\0", 4),  // TrueType
      StringPiece("\0asm", 4)};
  for (StringPiece signature : kSignatures) {
    if (body.starts_with(signature)) return true;
  }
  return body.size() >= 8 && body.substr(4, 4) == "ftyp";  // AVIF, MP4
}

// Whether the headers state exactly one coding, and it is gzip.
bool StatesOnlyGzip(const ResponseHeaders& headers) {
  ConstStringStarVector codings;
  return headers.Lookup(HttpAttributes::kContentEncoding, &codings) &&
         codings.size() == 1 && codings[0] != nullptr &&
         StringCaseEqual(*codings[0], HttpAttributes::kGzip);
}

bool StatesACoding(const ResponseHeaders& headers) {
  ConstStringStarVector codings;
  headers.Lookup(HttpAttributes::kContentEncoding, &codings);
  for (const GoogleString* coding : codings) {
    if (coding != nullptr && !coding->empty() &&
        !StringCaseEqual(*coding, "identity")) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool UrlNamesCompressedFile(StringPiece url) {
  const StringPiece path = PathOf(url);
  return StringCaseEndsWith(path, ".br") || StringCaseEndsWith(path, ".gz") ||
         StringCaseEndsWith(path, ".zst");
}

bool TextIsCompressed(StringPiece body) {
  if (HasCompressedSignature(body)) return true;
  if (body.starts_with("\xff\xfe") || body.starts_with("\xfe\xff")) {
    return false;  // UTF-16
  }
  return HasControlCharacter(body.substr(0, 4)) ||
         (HasControlCharacter(body) &&
          !pagespeed::packs::IsWellFormedUtf8(body));
}

bool BodyIsCompressed(StringPiece body, const ResponseHeaders& headers) {
  const ContentType* type = headers.DetermineContentType();
  if (type != nullptr &&
      (type->IsCss() || type->IsJsLike() || type->IsHtmlLike() ||
       StringCaseEqual(type->mime_type(), "image/svg+xml"))) {
    return TextIsCompressed(body);
  }
  if (HasCompressedSignature(body)) return true;
  if (HasBinarySignature(body)) return false;
  return StatesACoding(headers) ||
         (type != nullptr && type->IsImage() && TextIsCompressed(body));
}

bool FetchedInputIsCompressed(StringPiece url, StringPiece body,
                              const ResponseHeaders& headers) {
  const StringPiece path = PathOf(url);
  if (StringCaseEndsWith(path, ".br") || StringCaseEndsWith(path, ".zst")) {
    return true;
  }
  if (StatesOnlyGzip(headers) && body.starts_with("\x1f\x8b")) return false;
  const ContentType* type = headers.DetermineContentType();
  if (type != nullptr && type->IsImage() &&
      !StringCaseEqual(type->mime_type(), "image/svg+xml") &&
      !HasCompressedSignature(body) && !StatesACoding(headers)) {
    return false;  // An image in a format this file does not know.
  }
  return BodyIsCompressed(body, headers);
}

}  // namespace net_instaweb

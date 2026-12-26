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

#include "pagespeed/kernel/http/content_type.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "base/logging.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

namespace {

const ContentType kTypes[] = {
    // Canonical types:
    {"text/html", ".html", ContentType::kHtml},                // RFC 2854
    {"application/xhtml+xml", ".xhtml", ContentType::kXhtml},  // RFC 3236
    {"application/ce-html+xml", ".xhtml", ContentType::kCeHtml},

    // RFC 4329 defines application/javascript as canonical for JavaScript.
    // text/javascript can break firewall gzipping.
    {"application/javascript", ".js", ContentType::kJavascript},
    {"text/css", ".css", ContentType::kCss},
    {"text/plain", ".txt", ContentType::kText},
    {"text/xml", ".xml", ContentType::kXml},  // RFC 3023
    {"image/png", ".png", ContentType::kPng},
    {"image/gif", ".gif", ContentType::kGif},
    {"image/jpeg", ".jpg", ContentType::kJpeg},
    {"application/x-shockwave-flash", ".swf", ContentType::kSwf},
    {"image/webp", ".webp", ContentType::kWebp},
    // While the official MIME type is image/vnd.microsoft.icon, old IE browsers
    // will not accept that type, so we use portable image/x-icon as canonical.
    {"image/x-icon", ".ico", ContentType::kIco},
    // Always return the data with Content-Type: application/javascript;
    // charset=utf-8 in the HTTP header (application/x-javascript is
    // also fine; application/json, less so). Using the right MIME type
    // and charset is critical; never use text/plain or text/html, and
    // do not mistype utf-8 as utf8.
    {"application/json", ".json", ContentType::kJson},
    {"application/javascript", ".map", ContentType::kSourceMap},
    {"application/pdf", ".pdf", ContentType::kPdf},  // RFC 3778
    {"application/octet-stream", ".bin", ContentType::kOctetStream},
    // SVG is XML.  If at some point we start optimizing svg as images, we need
    // to
    // be very careful not to just lump them in with images for all purposes, to
    // avoid creating security vulnerabilities.  Cache extension opts in
    // explicitly through ContentType::IsSvg().
    {"image/svg+xml", ".svg", ContentType::kXml},

    // AVIF. Appended at the end of the canonical block (index 18) rather than
    // beside webp so the existing index-referenced kContentType* handles below
    // (kTypes[0]..kTypes[16]) keep their indices. Drives the ".avif" output-URL
    // extension via NameExtensionToContentType.
    {"image/avif", ".avif", ContentType::kAvif},  // kTypes[18]

    // Synonyms; Note that the canonical types above are referenced by index
    // in the named references declared below.  The synonyms below are not
    // index-sensitive.
    {"application/x-javascript", ".js", ContentType::kJavascript},
    {"text/javascript", ".js", ContentType::kJavascript},
    {"text/x-javascript", ".js", ContentType::kJavascript},
    {"text/ecmascript", ".js", ContentType::kJavascript},
    {"text/js", ".js", ContentType::kJavascript},
    {"text/jscript", ".js", ContentType::kJavascript},
    {"text/x-js", ".js", ContentType::kJavascript},
    {"application/ecmascript", ".js", ContentType::kJavascript},
    {"application/json", ".json", ContentType::kJson},
    {"application/x-json", ".json", ContentType::kJson},
    {"image/jpeg", ".jpeg", ContentType::kJpeg},
    {"image/jpg", ".jpg", ContentType::kJpeg},
    {"image/vnd.microsoft.icon", ".ico", ContentType::kIco},
    {"text/html", ".htm", ContentType::kHtml},
    {"application/xml", ".xml", ContentType::kXml},  // RFC 3023

    {"video/mpeg", ".mpg", ContentType::kVideo},  // RFC 2045
    {"video/mp4", ".mp4", ContentType::kVideo},   // RFC 4337
    {"video/3gp", ".3gp", ContentType::kVideo},
    {"video/x-flv", ".flv", ContentType::kVideo},
    {"video/ogg", ".ogg", ContentType::kVideo},  // RFC 5334
    {"video/webm", ".webm", ContentType::kVideo},
    {"video/x-ms-asf", ".asf", ContentType::kVideo},
    {"video/x-ms-wmv", ".wmv", ContentType::kVideo},
    {"video/quicktime", ".mov", ContentType::kVideo},
    {"video/mpeg4", ".mp4", ContentType::kVideo},

    {"audio/mpeg", ".mp3", ContentType::kAudio},
    {"audio/ogg", ".ogg", ContentType::kAudio},
    {"audio/webm", ".webm", ContentType::kAudio},
    {"audio/mp4", ".mp4", ContentType::kAudio},
    {"audio/x-mpeg", ".mp3", ContentType::kAudio},
    {"audio/x-wav", ".wav", ContentType::kAudio},
    {"audio/mp3", ".mp3", ContentType::kAudio},
    {"audio/wav", ".wav", ContentType::kAudio},

    {"binary/octet-stream", ".bin", ContentType::kOctetStream},
};

}  // namespace

const ContentType& kContentTypeHtml = kTypes[0];
const ContentType& kContentTypeXhtml = kTypes[1];
const ContentType& kContentTypeCeHtml = kTypes[2];

const ContentType& kContentTypeJavascript = kTypes[3];
const ContentType& kContentTypeCss = kTypes[4];
const ContentType& kContentTypeText = kTypes[5];
const ContentType& kContentTypeXml = kTypes[6];

const ContentType& kContentTypePng = kTypes[7];
const ContentType& kContentTypeGif = kTypes[8];
const ContentType& kContentTypeJpeg = kTypes[9];
const ContentType& kContentTypeSwf = kTypes[10];
const ContentType& kContentTypeWebp = kTypes[11];
const ContentType& kContentTypeIco = kTypes[12];

const ContentType& kContentTypeJson = kTypes[13];
const ContentType& kContentTypeSourceMap = kTypes[14];

const ContentType& kContentTypePdf = kTypes[15];

const ContentType& kContentTypeBinaryOctetStream = kTypes[16];

// kTypes[17] is image/svg+xml (no named reference; maps to kXml).
const ContentType& kContentTypeAvif = kTypes[18];

int ContentType::MaxProducedExtensionLength() {
  // Counts extension characters WITHOUT the dot: "jpeg", "webp", and "avif"
  // are all 4.
  return 4;
}

bool ContentType::IsCss() const { return type_ == kCss; }

bool ContentType::IsJsLike() const {
  switch (type_) {
    case kJavascript:
    case kJson:
      return true;
    default:
      return false;
  }
}

bool ContentType::IsHtmlLike() const {
  switch (type_) {
    case kHtml:
    case kXhtml:
    case kCeHtml:
      return true;
    default:
      return false;
  }
}

bool ContentType::IsXmlLike() const {
  switch (type_) {
    case kXhtml:
    case kCeHtml:  // CE-HTML (CEA-2014) is XHTML, parsed as XML.
    case kXml:
      return true;
    default:
      return false;
  }
}

bool ContentType::IsFlash() const {
  switch (type_) {
    case kSwf:
      return true;
    default:
      return false;
  }
}

bool ContentType::IsSvg() const {
  return type_ == kXml && strcmp(mime_type_, "image/svg+xml") == 0;
}

bool ContentType::IsImage() const {
  switch (type_) {
    case kPng:
    case kGif:
    case kJpeg:
    case kWebp:
    case kAvif:
      return true;
    default:
      return false;
  }
}

bool ContentType::IsVideo() const { return type_ == kVideo; }

bool ContentType::IsAudio() const { return type_ == kAudio; }

const ContentType* NameExtensionToContentType(const StringPiece& name) {
  // Get the name from the extension.
  StringPiece::size_type ext_pos = name.rfind('.');
  if (ext_pos != StringPiece::npos) {
    StringPiece ext = name.substr(ext_pos);
    // TODO(jmarantz): convert to a map if the list gets large.
    for (const auto& kType : kTypes) {
      if (StringCaseEqual(ext, kType.file_extension())) {
        return &kType;
      }
    }
  }
  return nullptr;
}

const ContentType* MimeTypeToContentType(const StringPiece& mime_type) {
  // TODO(jmarantz): convert to a map if the list gets large.

  // The content-type can have a "; charset=...".  We are not interested
  // in that, for the purpose of our ContentType object.
  //
  // TODO(jmarantz): we should be grabbing the encoding, however, and
  // saving it so that when we emit content-type headers for resources,
  // they include the proper encoding.
  StringPiece stripped_mime_type;
  StringPiece::size_type semi_colon = mime_type.find(';');
  if (semi_colon == StringPiece::npos) {
    stripped_mime_type = mime_type;
  } else {
    stripped_mime_type = mime_type.substr(0, semi_colon);
  }

  for (const auto& kType : kTypes) {
    if (StringCaseEqual(stripped_mime_type, kType.mime_type())) {
      return &kType;
    }
  }
  return nullptr;
}

namespace {

// Removes the text up to the first ';' that is not in a quoted string from
// *str and returns it, without the ';'.
StringPiece NextParameter(StringPiece* str) {
  bool quoted = false;
  size_t end = 0;
  for (; end < str->size(); ++end) {
    const char c = (*str)[end];
    if (quoted && c == '\\') {
      ++end;  // The next character is escaped.
    } else if (c == '"') {
      quoted = !quoted;
    } else if (c == ';' && !quoted) {
      break;
    }
  }
  end = std::min(end, str->size());
  const StringPiece parameter = str->substr(0, end);
  str->remove_prefix(std::min(end + 1, str->size()));
  return parameter;
}

}  // namespace

bool IsValidCharsetValue(StringPiece charset) {
  bool quoted = false;
  if (charset.size() >= 2 && charset[0] == '"' &&
      charset[charset.size() - 1] == '"') {
    quoted = true;
    charset = charset.substr(1, charset.size() - 2);
  }
  if (charset.empty()) {
    return false;
  }
  for (size_t i = 0; i < charset.size(); ++i) {
    if (quoted && charset[i] == '\\') {
      ++i;
      if (i == charset.size()) {
        return false;  // Escapes the closing quote.
      }
    }
    const char c = charset[i];
    // The characters of a token (RFC 9110, 5.6.2).
    if (!IsAsciiAlphaNumeric(c) &&
        StringPiece("!#$%&'*+-.^_`|~").find(c) == StringPiece::npos) {
      return false;
    }
  }
  return true;
}

// TODO(nforman): Have some further indication of whether
// content_type_str was just empty or invalid.
bool ParseContentType(const StringPiece& content_type_str,
                      GoogleString* mime_type, GoogleString* charset) {
  StringPiece content_type = content_type_str;
  // Set default values
  mime_type->clear();
  charset->clear();

  if (content_type.empty()) {
    return false;
  }

  // Mime type is in the form: "\w+/\w+ *;(.*;)* *charset *= *\w+"
  // A quoted value of another parameter can hold a ';' or a "charset=".
  const StringPiece mime_type_piece = NextParameter(&content_type);
  mime_type->assign(mime_type_piece.data(), mime_type_piece.size());
  while (!content_type.empty()) {
    StringPieceVector eq_split;
    SplitStringPieceToVector(NextParameter(&content_type), "=", &eq_split,
                             false);
    if (eq_split.size() == 2) {
      TrimWhitespace(&eq_split[0]);
      if (StringCaseEqual(eq_split[0], "charset")) {
        TrimWhitespace(&eq_split[1]);
        charset->assign(eq_split[1].data(), eq_split[1].size());
        break;
      }
    }
  }

  return !mime_type->empty() || !charset->empty();
}

void MimeTypeListToContentTypeSet(const GoogleString& in,
                                  std::set<const ContentType*>* out) {
  CHECK(out != nullptr) << "'out' is a required parameter.";
  out->clear();
  if (in.empty()) {
    return;
  }
  StringPieceVector strings;
  SplitStringPieceToVector(in, ",", &strings, true /* omit_empty */);
  for (auto trimmed : strings) {
    // Mime-type lists are commonly written with whitespace after the
    // commas (e.g. "text/html, application/xhtml+xml"); trim each entry
    // before lookup.
    TrimWhitespace(&trimmed);
    if (trimmed.empty()) {
      continue;
    }
    const ContentType* ct = MimeTypeToContentType(trimmed);
    if (ct == nullptr) {
      LOG(WARNING) << "'" << trimmed << "' is not a recognized mime-type.";
    } else {
      VLOG(1) << "Adding '" << trimmed << "' to the content-type set.";
      out->insert(ct);
    }
  }
}

bool ContentType::IsCompressible() const {
  // TODO(jcrowell): Investigate images with exif data as compressible.
  return IsXmlLike() || IsHtmlLike() || IsJsLike() || IsCss() || type_ == kText;
}

bool ContentType::IsLikelyStaticResource() const {
  switch (type_) {
    case kCeHtml:
    case kHtml:
    case kJson:
    case kSourceMap:
    case kOctetStream:
    case kOther:
    case kText:
    case kXhtml:
    case kXml:
      return false;
    case kCss:
    case kGif:
    case kIco:
    case kJavascript:
    case kJpeg:
    case kPdf:
    case kPng:
    case kSwf:
    case kVideo:
    case kAudio:
    case kWebp:
    case kAvif:
      return true;
  };
  LOG(DFATAL) << "Unexpected content type: " << type_;
  return false;
}

}  // namespace net_instaweb

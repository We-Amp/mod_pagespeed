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

//         nforman@google.com  (Naomi Forman)

#include "pagespeed/kernel/http/google_url.h"

#include <algorithm>  // for std::find
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>  // for std::swap

#include "absl/strings/ascii.h"
#include "base/logging.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#include "pagespeed/kernel/http/query_params.h"

namespace net_instaweb {

namespace {

// The backend the build selected (--//pagespeed/kernel/http:url_backend).
#if defined(PAGESPEED_URL_BACKEND_ADA)
const UrlBackendOps& BuildUrlBackend() { return kAdaUrlBackend; }
#else
const UrlBackendOps& BuildUrlBackend() { return kGurlUrlBackend; }
#endif

// Set only by SetUrlBackendForTesting.
std::atomic<const UrlBackendOps*> url_backend_for_testing{nullptr};

}  // namespace

const UrlBackendOps& ActiveUrlBackend() {
  const UrlBackendOps* ops =
      url_backend_for_testing.load(std::memory_order_relaxed);
  return ops != nullptr ? *ops : BuildUrlBackend();
}

void SetUrlBackendForTesting(const UrlBackendOps* ops) {
  url_backend_for_testing.store(ops, std::memory_order_relaxed);
}

const size_t GoogleUrl::npos = std::string::npos;

GoogleUrl::GoogleUrl() : backend_(ActiveUrlBackend().new_empty()) { Init(); }

GoogleUrl::GoogleUrl(UrlBackend* backend) : backend_(backend) { Init(); }

GoogleUrl::GoogleUrl(const GoogleString& spec)
    : backend_(ActiveUrlBackend().parse(spec)) {
  Init();
}

GoogleUrl::GoogleUrl(StringPiece sp) : backend_(ActiveUrlBackend().parse(sp)) {
  Init();
}

GoogleUrl::GoogleUrl(const char* str)
    : backend_(ActiveUrlBackend().parse(str)) {
  Init();
}

// The following three constructors create a new GoogleUrl by resolving the
// String(Piece) against the base.
GoogleUrl::GoogleUrl(const GoogleUrl& base, const GoogleString& str) {
  Reset(base, str);
}

GoogleUrl::GoogleUrl(const GoogleUrl& base, StringPiece sp) { Reset(base, sp); }

GoogleUrl::GoogleUrl(const GoogleUrl& base, const char* str) {
  Reset(base, str);
}

GoogleUrl::~GoogleUrl() { delete backend_; }

void GoogleUrl::Swap(GoogleUrl* google_url) {
  std::swap(backend_, google_url->backend_);
  std::swap(is_web_valid_, google_url->is_web_valid_);
  std::swap(is_web_or_data_valid_, google_url->is_web_or_data_valid_);
}

void GoogleUrl::Init() {
  if (backend_ == nullptr) {
    is_web_valid_ = false;
    is_web_or_data_valid_ = false;
  } else {
    is_web_valid_ =
        backend_->is_valid() && (SchemeIs("http") || SchemeIs("https"));
    is_web_or_data_valid_ =
        is_web_valid_ || (backend_->is_valid() && SchemeIs("data"));
  }
}

void GoogleUrl::SetBackend(UrlBackend* backend) {
  delete backend_;
  backend_ = backend;
  Init();
}

bool GoogleUrl::Reset(const GoogleUrl& base, const GoogleString& str) {
  SetBackend(base.backend_->Resolve(str));
  return backend_->is_valid();
}

bool GoogleUrl::Reset(const GoogleUrl& base, StringPiece sp) {
  SetBackend(base.backend_->Resolve(sp));
  return backend_->is_valid();
}

bool GoogleUrl::Reset(const GoogleUrl& base, const char* str) {
  SetBackend(base.backend_->Resolve(str));
  return backend_->is_valid();
}

bool GoogleUrl::Reset(StringPiece new_value) {
  SetBackend(ActiveUrlBackend().parse(new_value));
  return backend_->is_valid();
}

bool GoogleUrl::Reset(const GoogleUrl& new_value) {
  SetBackend(new_value.backend_->Clone());
  return backend_->is_valid();
}

void GoogleUrl::Clear() { SetBackend(ActiveUrlBackend().new_empty()); }

bool GoogleUrl::IsWebValid() const {
  DCHECK(is_web_valid_ ==
         (backend_->is_valid() && (SchemeIs("http") || SchemeIs("https"))));
  return is_web_valid_;
}

bool GoogleUrl::IsWebOrDataValid() const {
  DCHECK(is_web_or_data_valid_ ==
         (backend_->is_valid() &&
          (SchemeIs("http") || SchemeIs("https") || SchemeIs("data"))));
  return is_web_or_data_valid_;
}

bool GoogleUrl::IsAnyValid() const { return backend_->is_valid(); }

GoogleUrl* GoogleUrl::CopyAndAddQueryParam(StringPiece unescaped_name,
                                           StringPiece unescaped_value) const {
  if (unescaped_value.data() == nullptr) {
    return CopyAndAddEscapedQueryParam(EscapeQueryParam(unescaped_name),
                                       StringPiece());
  } else {
    return CopyAndAddEscapedQueryParam(EscapeQueryParam(unescaped_name),
                                       EscapeQueryParam(unescaped_value));
  }
}

GoogleUrl* GoogleUrl::CopyAndAddEscapedQueryParam(
    StringPiece escaped_name, StringPiece escaped_value) const {
  QueryParams query_params;
  query_params.ParseFromUrl(*this);
  query_params.AddEscaped(escaped_name, escaped_value);
  GoogleString query_params_string = query_params.ToEscapedString();
  return new GoogleUrl(backend_->ReplaceQuery(query_params_string));
}

// Returns the offset at which the leaf ends in valid url spec.
// If there is no path, steps backward until valid end is found.
size_t GoogleUrl::LeafEndPosition() const {
  const UrlParts& parsed = backend_->parts();
  if (parsed.path.is_valid()) {
    return parsed.path.end();
  }
  if (parsed.port.is_valid()) {
    return parsed.port.end();
  }
  if (parsed.host.is_valid()) {
    return parsed.host.end();
  }
  if (parsed.password.is_valid()) {
    return parsed.password.end();
  }
  if (parsed.username.is_valid()) {
    return parsed.username.end();
  }
  if (parsed.scheme.is_valid()) {
    return parsed.scheme.end();
  }
  return npos;
}

// Returns the offset at which the leaf starts in the fully
// qualified spec.
size_t GoogleUrl::LeafStartPosition() const {
  // The leaf ends where the path ends, so look for its last '/' from there
  // backward: a '/' inside the query or the fragment is not a path separator
  // and must not be taken for the start of the leaf.
  size_t leaf_end = LeafEndPosition();
  if (leaf_end == npos) {
    return npos;
  }
  return backend_->possibly_invalid_spec().rfind('/', leaf_end);
}

// Find the start of the path, includes '/'
size_t GoogleUrl::PathStartPosition() const {
  StringPiece spec = backend_->spec();
  const UrlParts& parsed = backend_->parts();
  size_t origin_size = parsed.path.begin;
  if (!parsed.path.is_valid()) {
    origin_size = spec.size();
  }
  CHECK_LT(0, static_cast<int>(origin_size));
  CHECK_LE(origin_size, spec.size());
  return origin_size;
}

StringPiece GoogleUrl::AllExceptQuery() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  StringPiece spec = backend_->possibly_invalid_spec();
  size_t leaf_end = LeafEndPosition();
  if (leaf_end == npos) {
    return StringPiece();
  } else {
    return StringPiece(spec.data(), leaf_end);
  }
}

StringPiece GoogleUrl::AllAfterQuery() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  StringPiece spec = backend_->possibly_invalid_spec();
  const UrlParts& parsed = backend_->parts();
  size_t query_end;
  if (has_query()) {
    query_end = parsed.query.end();
  } else {
    query_end = LeafEndPosition();
  }
  if (query_end == npos) {
    return StringPiece();
  } else {
    return StringPiece(spec.data() + query_end, spec.size() - query_end);
  }
}

// Find the last slash of the path, before any query or fragment.  See
// http://en.wikipedia.org/wiki/URI_scheme -- the query-string
// syntax is not well-defined.  But the query-separator is well-defined:
// it's a ? so I believe this implies that the first ? has to delimit
// the query string.
StringPiece GoogleUrl::AllExceptLeaf() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t last_slash = LeafStartPosition();
  if (last_slash == npos) {
    // No leaf found.
    return StringPiece();
  } else {
    size_t after_last_slash = last_slash + 1;
    return StringPiece(backend_->spec().data(), after_last_slash);
  }
}

StringPiece GoogleUrl::LeafWithQuery() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t last_slash = LeafStartPosition();
  if (last_slash == npos) {
    // No slashes found.
    return StringPiece();
  } else {
    size_t after_last_slash = last_slash + 1;
    StringPiece spec = backend_->spec();
    return StringPiece(spec.data() + after_last_slash,
                       spec.size() - after_last_slash);
  }
}

StringPiece GoogleUrl::LeafSansQuery() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t leaf_start = LeafStartPosition();
  if (leaf_start == npos) {
    return StringPiece();
  }
  // The leaf runs from after the last '/' of the path to the end of the
  // path: neither the query nor the fragment is part of it.
  size_t after_last_slash = leaf_start + 1;
  size_t leaf_end = LeafEndPosition();
  if (leaf_end == npos || leaf_end < after_last_slash) {
    return StringPiece();
  }
  return StringPiece(backend_->spec().data() + after_last_slash,
                     leaf_end - after_last_slash);
}

// For "http://a.com/b/c/d?e=f/g returns "http://a.com" without trailing slash
StringPiece GoogleUrl::Origin() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t origin_size = PathStartPosition();
  if (origin_size == npos) {
    return StringPiece();
  } else {
    return StringPiece(backend_->spec().data(), origin_size);
  }
}

// For "http://a.com/b/c/d?e=f/g returns "/b/c/d?e=f/g" including leading slash
StringPiece GoogleUrl::PathAndLeaf() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t origin_size = PathStartPosition();
  if (origin_size == npos) {
    return StringPiece();
  } else {
    StringPiece spec = backend_->spec();
    return StringPiece(spec.data() + origin_size, spec.size() - origin_size);
  }
}

// For "http://a.com/b/c/d/g.html?q=v" returns "/b/c/d/" including leading and
// trailing slashes.
StringPiece GoogleUrl::PathSansLeaf() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  size_t path_start = PathStartPosition();
  size_t leaf_start = LeafStartPosition();
  if (path_start == npos || leaf_start == npos) {
    // Things like data: URLs do not have leaves, etc.
    return StringPiece();
  }
  size_t after_last_slash = leaf_start + 1;
  if (after_last_slash < path_start) {
    // The last '/' lies before the path, so there is no directory to return
    // and certainly not one that runs past the spec.
    return StringPiece();
  }
  return StringPiece(backend_->spec().data() + path_start,
                     after_last_slash - path_start);
}

StringPiece GoogleUrl::NetPath() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  if (!has_scheme()) {
    return Spec();
  }
  StringPiece spec = backend_->possibly_invalid_spec();
  const UrlParts& parsed = backend_->parts();
  // Just remove scheme and : from beginning of URL.
  return StringPiece(spec.data() + parsed.scheme.end() + 1,
                     spec.size() - parsed.scheme.end() - 1);
}

// Extracts the filename portion of the path and returns it. The filename
// is everything after the last slash in the path. This may be empty.
GoogleString GoogleUrl::ExtractFileName() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return "";
  }

  return backend_->ExtractFileName();
}

StringPiece GoogleUrl::Host() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  const UrlParts& parsed = backend_->parts();
  if (!parsed.host.is_nonempty()) {
    return StringPiece();
  }
  // Just remove scheme and : from beginning of URL.
  return StringPiece(backend_->spec().data() + parsed.host.begin,
                     parsed.host.len);
}

StringPiece GoogleUrl::HostAndPort() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  const UrlParts& parsed = backend_->parts();
  if (!parsed.host.is_nonempty()) {
    return StringPiece();
  }
  return StringPiece(backend_->spec().data() + parsed.host.begin,
                     parsed.host.len + parsed.port.len + 1);  // Yes, it works.
}

StringPiece GoogleUrl::PathSansQuery() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  const UrlParts& parsed = backend_->parts();
  size_t path_start = PathStartPosition();
  if (path_start == npos || !parsed.path.is_valid()) {
    return StringPiece();
  } else {
    return StringPiece(backend_->spec().data() + path_start, parsed.path.len);
  }
}

StringPiece GoogleUrl::Query() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  if (!has_query()) {
    return StringPiece();
  }
  const UrlParts& parsed = backend_->parts();
  return StringPiece(backend_->spec().data() + parsed.query.begin,
                     parsed.query.len);
}

StringPiece GoogleUrl::Scheme() const {
  if (!backend_->is_valid()) {
    LOG(DFATAL) << "Invalid URL: " << backend_->possibly_invalid_spec();
    return StringPiece();
  }

  if (!has_scheme()) {
    return StringPiece();
  }
  const UrlParts& parsed = backend_->parts();
  return StringPiece(backend_->spec().data() + parsed.scheme.begin,
                     parsed.scheme.len);
}

StringPiece GoogleUrl::Spec() const {
  StringPiece spec = backend_->spec();
  return StringPiece(spec.data(), spec.size());
}

StringPiece GoogleUrl::UncheckedSpec() const {
  StringPiece spec = backend_->possibly_invalid_spec();
  return StringPiece(spec.data(), spec.size());
}

int GoogleUrl::DefaultPortForScheme(StringPiece scheme) {
  return ActiveUrlBackend().default_port_for_scheme(scheme);
}

UrlRelativity GoogleUrl::FindRelativity(StringPiece url) {
  GoogleUrl temp(url);
  if (temp.IsAnyValid()) {
    return kAbsoluteUrl;
  } else if (strings::StartsWith(url, "//")) {
    return kNetPath;
  } else if (strings::StartsWith(url, "/")) {
    return kAbsolutePath;
  } else {
    return kRelativePath;
  }
}

StringPiece GoogleUrl::Relativize(UrlRelativity url_relativity,
                                  const GoogleUrl& base_url) const {
  // Default, in case we cannot relativize appropriately.
  StringPiece result = Spec();

  switch (url_relativity) {
    case kRelativePath: {
      StringPiece url_spec = Spec();
      StringPiece relative_path = base_url.AllExceptLeaf();
      if (strings::StartsWith(url_spec, relative_path)) {
        result = url_spec.substr(relative_path.size());
      }
      break;  // TODO(sligocki): Should we fall through here?
    }
    case kAbsolutePath:
      if (Origin() == base_url.Origin()) {
        result = PathAndLeaf();
      }
      break;
    case kNetPath:
      if (Scheme() == base_url.Scheme()) {
        result = NetPath();
      }
      break;
    case kAbsoluteUrl:
      result = Spec();
      break;
  }

  // There are several corner cases that the naive algorithm above fails on.
  // Ex: http://foo.com/?bar or http://foo.com//bar relative to
  // http://foo.com/bar.html. Check if result resolves correctly and if not,
  // return absolute URL.
  GoogleUrl resolved_result(base_url, result);
  if (resolved_result != *this) {
    result = Spec();
  }

  return result;
}

namespace {

// Parsing states for GoogleUrl::Unescape
enum UnescapeState : std::uint8_t {
  NORMAL,   // We are not in the middle of parsing an escape.
  ESCAPE1,  // We just parsed % .
  ESCAPE2   // We just parsed %X for some hex digit X.
};

int HexStringToInt(const GoogleString& value) {
  uint32 good_val = 0;
  for (char c : value) {
    bool ok = AccumulateHexValue(c, &good_val);
    if (!ok) {
      return -1;
    }
  }
  return static_cast<int>(good_val);
}

}  // namespace

GoogleString GoogleUrl::UnescapeHelper(StringPiece escaped,
                                       bool convert_plus_to_space) {
  GoogleString unescaped, escape_text;
  unsigned char escape_value;
  UnescapeState state = NORMAL;
  int iter = 0;
  int n = escaped.size();
  while (iter < n) {
    char c = escaped[iter];
    switch (state) {
      case NORMAL:
        if (c == '%') {
          escape_text.clear();
          state = ESCAPE1;
        } else {
          if ((c == '+') && convert_plus_to_space) {
            c = ' ';
          }
          unescaped.push_back(c);
        }
        ++iter;
        break;
      case ESCAPE1:
        if (IsHexDigit(c)) {
          escape_text.push_back(c);
          state = ESCAPE2;
          ++iter;
        } else {
          // Unexpected, % followed by non-hex chars, pass it through.
          unescaped.push_back('%');
          state = NORMAL;
        }
        break;
      case ESCAPE2:
        if (IsHexDigit(c)) {
          escape_text.push_back(c);
          escape_value = HexStringToInt(escape_text);
          unescaped.push_back(escape_value);
          state = NORMAL;
          ++iter;
        } else {
          // Unexpected, % followed by non-hex chars, pass it through.
          unescaped.push_back('%');
          unescaped.append(escape_text);
          state = NORMAL;
        }
        break;
    }
  }
  // Unexpected, % followed by end of string, pass it through.
  if (state == ESCAPE1 || state == ESCAPE2) {
    unescaped.push_back('%');
    unescaped.append(escape_text);
  }
  return unescaped;
}

GoogleString GoogleUrl::EscapeQueryParam(StringPiece unescaped) {
  GoogleString escaped;
  for (const char *p = unescaped.data(), *e = p + unescaped.size(); p < e;
       ++p) {
    // See http://en.wikipedia.org/wiki/Query_string#URL_encoding
    char c = *p;
    if (IsAsciiAlphaNumeric(c) || (c == '.') || (c == '~') || (c == '_') ||
        (c == '-')) {
      // Do not escape unreserved chars.
      escaped.push_back(c);
    } else if (c == ' ') {
      // Space can be escaped as '+' in query params.
      escaped.push_back('+');
    } else {
      // Escape both reserved chars (ex: '/') and uncategorized chars (ex: ' ').
      StrAppend(&escaped,
                absl::StrFormat("%%%02x", static_cast<unsigned int>(
                                              static_cast<unsigned char>(c))));
    }
  }
  return escaped;
}

// From RFC 3986 Section 2.3:
//      reserved    = gen-delims / sub-delims
//
//      gen-delims  = ":" / "/" / "?" / "#" / "[" / "]" / "@"
//
//      sub-delims  = "!" / "$" / "&" / "'" / "(" / ")"
//                  / "*" / "+" / "," / ";" / "="
const char GoogleUrl::kReservedChars[] = ":/?#[]@!$&'()*+,;=";

bool GoogleUrl::IsReservedChar(char c) {
  const char* start = kReservedChars;
  const char* end = kReservedChars + STATIC_STRLEN(kReservedChars);
  return (std::find(start, end, c) != end);
}

GoogleString GoogleUrl::Sanitize(StringPiece url) {
  GoogleString escaped;
  for (const char *p = url.data(), *e = p + url.size(); p < e; ++p) {
    char c = *p;
    if (IsAsciiAlphaNumeric(c) || (c == '.') || (c == '~') || (c == '_') ||
        (c == '-') || (c == '%') || IsReservedChar(c)) {
      // Do not escape unreserved nor reserved chars (ex: '/', ':', '#', '?')
      // nor '%' (to avoid double escaping).
      escaped.push_back(c);
    } else {
      // Escape uncategorized chars (ex: ' ', '^', '"')
      StrAppend(&escaped,
                absl::StrFormat("%%%02X", static_cast<unsigned int>(
                                              static_cast<unsigned char>(c))));
    }
  }
  return escaped;
}

GoogleString GoogleUrl::CanonicalizePath(StringPiece path) {
  return ActiveUrlBackend().canonicalize_path(path);
}

const char* GoogleUrl::spec_c_str() const {
  return backend_->possibly_invalid_spec_c_str();
}

int GoogleUrl::IntPort() const { return backend_->IntPort(); }

int GoogleUrl::EffectiveIntPort() const { return backend_->EffectiveIntPort(); }

bool GoogleUrl::is_empty() const {
  return backend_->possibly_invalid_spec().empty();
}
bool GoogleUrl::has_scheme() const {
  return backend_->parts().scheme.is_valid();
}
bool GoogleUrl::has_path() const { return backend_->parts().path.is_valid(); }
bool GoogleUrl::has_query() const { return backend_->parts().query.is_valid(); }

bool GoogleUrl::SchemeIs(const char* lower_ascii_scheme) const {
  return SchemeIs(StringPiece(lower_ascii_scheme));
}
bool GoogleUrl::SchemeIs(StringPiece lower_ascii_scheme) const {
  DCHECK(std::none_of(lower_ascii_scheme.begin(), lower_ascii_scheme.end(),
                      [](char c) { return absl::ascii_isupper(c); }));
  if (!has_scheme()) {
    return lower_ascii_scheme.empty();
  }
  const UrlParts& parsed = backend_->parts();
  return backend_->possibly_invalid_spec().substr(
             parsed.scheme.begin, parsed.scheme.len) == lower_ascii_scheme;
}

// As GURL's: two URLs are equal when their texts are, valid or not.
bool GoogleUrl::operator==(const GoogleUrl& other) const {
  return backend_->possibly_invalid_spec() ==
         other.backend_->possibly_invalid_spec();
}
bool GoogleUrl::operator!=(const GoogleUrl& other) const {
  return !(*this == other);
}

bool GoogleUrl::isPortGurlUnspecified(int port) {
  return port == kUrlPortUnspecified;
}

int GoogleUrl::getGurlUnspecifiedPortNumber() { return kUrlPortUnspecified; }

}  // namespace net_instaweb

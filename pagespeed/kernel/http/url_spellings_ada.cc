// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The ada parser (WHATWG URL Standard) keeps a '|' in a path and an escaped
// dot inside a path segment ("a%2eb") as written; the googleurl parser writes
// "%7C" and decodes the dot.  A URL this build wrote therefore has a second
// spelling, the one an operator pattern written before may name.  A host ada
// reports in punycode is also checked in Unicode, the way an operator may
// have written it.

#include <cstddef>
#include <string>
#include <string_view>

#include "ada.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/configured_host_ada.h"
#include "pagespeed/kernel/http/url_spellings.h"

namespace net_instaweb {
namespace {

// A path segment the parser resolves as "." or ".."; such a segment never
// survives in a parsed URL, but text from elsewhere is left as it is.
bool IsDotSegment(StringPiece segment) {
  GoogleString lower = segment.as_string();
  LowerString(&lower);
  return lower == "." || lower == "%2e" || lower == ".." || lower == ".%2e" ||
         lower == "%2e." || lower == "%2e%2e";
}

void AppendSegment(StringPiece segment, GoogleString* out) {
  if (IsDotSegment(segment)) {
    segment.AppendToString(out);
    return;
  }
  for (size_t i = 0; i < segment.size(); ++i) {
    const char c = segment[i];
    if (c == '%' && i + 2 < segment.size() && segment[i + 1] == '2' &&
        (segment[i + 2] == 'e' || segment[i + 2] == 'E')) {
      out->push_back('.');
      i += 2;
    } else if (c == '|') {
      out->append("%7C");
    } else {
      out->push_back(c);
    }
  }
}

// The googleurl spelling of url, or url itself when it has none other.
GoogleString OtherSpelling(StringPiece url) {
  const size_t authority = url.find("://");
  if (authority == StringPiece::npos) {
    return url.as_string();
  }
  const size_t path_start = url.find('/', authority + 3);
  if (path_start == StringPiece::npos) {
    return url.as_string();
  }
  size_t path_end = url.find_first_of("?#", path_start);
  if (path_end == StringPiece::npos) {
    path_end = url.size();
  }
  // A '?' or '#' before the path start belongs to the authority of text that
  // is not a URL; leave such text alone.
  const size_t query_or_fragment = url.find_first_of("?#", authority + 3);
  if (query_or_fragment != StringPiece::npos &&
      query_or_fragment < path_start) {
    return url.as_string();
  }
  GoogleString result(url.data(), path_start);
  StringPiece path = url.substr(path_start, path_end - path_start);
  size_t begin = 0;
  while (begin <= path.size()) {
    size_t end = path.find('/', begin);
    if (end == StringPiece::npos) {
      end = path.size();
    }
    AppendSegment(path.substr(begin, end - begin), &result);
    if (end == path.size()) {
      break;
    }
    result.push_back('/');
    begin = end + 1;
  }
  url.substr(path_end).AppendToString(&result);
  return result;
}

// The authority of text written "scheme://authority/...", or empty.
StringPiece Authority(StringPiece text, size_t* begin) {
  const size_t scheme_end = text.find("://");
  if (scheme_end == StringPiece::npos) {
    return StringPiece();
  }
  *begin = scheme_end + 3;
  size_t end = text.find_first_of("/?#", *begin);
  if (end == StringPiece::npos) {
    end = text.size();
  }
  return text.substr(*begin, end - *begin);
}

// url with a punycode host written in Unicode, or url itself.
GoogleString UnicodeHostSpelling(StringPiece url) {
  size_t begin = 0;
  StringPiece authority = Authority(url, &begin);
  const size_t at = authority.rfind('@');
  if (at != StringPiece::npos) {
    begin += at + 1;
    authority.remove_prefix(at + 1);
  }
  StringPiece host = authority.substr(0, authority.find(':'));
  if (host.find("xn--") == StringPiece::npos) {
    return url.as_string();
  }
  const std::string unicode =
      ada::idna::to_unicode(std::string_view(host.data(), host.size()));
  if (unicode.empty()) {
    return url.as_string();
  }
  return StrCat(url.substr(0, begin), unicode, url.substr(begin + host.size()));
}

}  // namespace

bool EveryUrlSpelling(StringPiece url,
                      absl::FunctionRef<bool(StringPiece spelling)> check) {
  if (!check(url)) {
    return false;
  }
  // Most URLs have none of the forms; skip building copies for them.
  if (url.find('|') == StringPiece::npos &&
      url.find("%2") == StringPiece::npos &&
      url.find("xn--") == StringPiece::npos) {
    return true;
  }
  const GoogleString other = OtherSpelling(url);
  if (other != url && !check(other)) {
    return false;
  }
  const GoogleString unicode = UnicodeHostSpelling(url);
  return unicode == url || check(unicode);
}

void ForEachUrlPatternSpelling(StringPiece pattern,
                               absl::FunctionRef<void(StringPiece)> add) {
  add(pattern);
  size_t begin = 0;
  const StringPiece authority = Authority(pattern, &begin);
  if (!HasNonAscii(authority) || authority.find('@') != StringPiece::npos) {
    return;
  }
  StringPiece host = authority;
  StringPiece port;
  const size_t colon = authority.rfind(':');
  if (colon != StringPiece::npos) {
    host = authority.substr(0, colon);
    port = authority.substr(colon);
  }
  GoogleString ascii;
  if (ConfiguredHostToAscii(host, &ascii)) {
    add(StrCat(pattern.substr(0, begin), ascii, port,
               pattern.substr(begin + authority.size())));
  }
}

}  // namespace net_instaweb

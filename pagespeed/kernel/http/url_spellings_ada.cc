// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The ada parser (WHATWG URL Standard) keeps a '|' in a path and an escaped
// dot inside a path segment ("a%2eb") as written; the googleurl parser writes
// "%7C" and decodes the dot.  A URL this build wrote therefore has a second
// spelling, the one an operator pattern written before may name.

#include <cstddef>

#include "pagespeed/kernel/base/string.h"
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

}  // namespace

bool EveryUrlSpelling(StringPiece url,
                      absl::FunctionRef<bool(StringPiece spelling)> check) {
  if (!check(url)) {
    return false;
  }
  // Most URLs have neither form; skip building a copy for them.
  if (url.find('|') == StringPiece::npos &&
      url.find("%2") == StringPiece::npos) {
    return true;
  }
  const GoogleString other = OtherSpelling(url);
  return other == url || check(other);
}

}  // namespace net_instaweb

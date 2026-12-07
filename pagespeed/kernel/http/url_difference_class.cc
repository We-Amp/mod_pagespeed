// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// A line-by-line port of classify() and its helpers in
// tools/url-corpus/generate.py.  Keep the two in step: url_corpus_test
// fails when they disagree on a corpus row.

#include "pagespeed/kernel/http/url_difference_class.h"

#include <cstddef>

#include "pagespeed/kernel/base/string.h"

namespace net_instaweb {

namespace {

bool IsAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsAlnum(char c) { return IsAlpha(c) || IsDigit(c); }
bool IsHex(char c) {
  return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
bool IsSlash(char c) { return c == '/' || c == '\\'; }
char Lower(char c) { return (c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c; }

bool Contains(StringPiece s, StringPiece needle) {
  return s.find(needle) != StringPiece::npos;
}

// _strip(): leading and trailing C0 controls and spaces trimmed, then tab,
// LF and CR removed.
GoogleString Strip(StringPiece data) {
  size_t begin = 0;
  size_t end = data.size();
  while (begin < end && static_cast<unsigned char>(data[begin]) <= 0x20) {
    ++begin;
  }
  while (end > begin && static_cast<unsigned char>(data[end - 1]) <= 0x20) {
    --end;
  }
  GoogleString out;
  for (size_t i = begin; i < end; ++i) {
    const char c = data[i];
    if (c != '\t' && c != '\n' && c != '\r') {
      out.push_back(c);
    }
  }
  return out;
}

// _scheme_of(): the lowercased scheme and the offset just past its ':', or
// false when data does not start with a scheme.
bool SchemeOf(StringPiece data, GoogleString* scheme, size_t* end) {
  if (data.empty() || !IsAlpha(data[0])) {
    return false;
  }
  size_t i = 1;
  while (i < data.size() && (IsAlnum(data[i]) || data[i] == '+' ||
                             data[i] == '.' || data[i] == '-')) {
    ++i;
  }
  if (i >= data.size() || data[i] != ':') {
    return false;
  }
  scheme->clear();
  for (size_t j = 0; j < i; ++j) {
    scheme->push_back(Lower(data[j]));
  }
  *end = i + 1;
  return true;
}

// _ipv6_host_form().
bool Ipv6HostForm(StringPiece host) {
  for (size_t i = 0; i + 2 < host.size(); ++i) {
    if (host[i] == '%' && host[i + 1] == '5' &&
        (Lower(host[i + 2]) == 'b' || Lower(host[i + 2]) == 'd')) {
      return true;
    }
  }
  if (host.empty() || host[0] != '[') {
    return false;
  }
  const size_t close = host.find(']', 1);
  const StringPiece inner =
      host.substr(1, (close == StringPiece::npos ? host.size() : close) - 1);
  if (Contains(inner, "%")) {
    return true;
  }
  // An IPv4 part (four dot-separated alphanumeric runs) at the end, after
  // the last ':' or making up the whole of inner.
  size_t colon = inner.rfind(':');
  StringPiece v4 = colon == StringPiece::npos ? inner : inner.substr(colon + 1);
  StringPieceVector numbers;
  SplitStringPieceToVector(v4, ".", &numbers, false);
  if (numbers.size() != 4) {
    return false;
  }
  for (StringPiece n : numbers) {
    if (n.empty()) {
      return false;
    }
    for (char c : n) {
      if (!IsAlnum(c)) {
        return false;
      }
    }
  }
  for (StringPiece n : numbers) {
    if (n.size() > 1 && n[0] == '0') {
      return true;
    }
  }
  return false;
}

bool IdnHost(StringPiece host) {
  for (size_t i = 0; i < host.size(); ++i) {
    if (static_cast<unsigned char>(host[i]) >= 0x80) {
      return true;
    }
    // "%[89a-fA-F][0-9a-fA-F]": an escaped byte of 0x80 or above.
    if (host[i] == '%' && i + 2 < host.size() &&
        (host[i + 1] == '8' || host[i + 1] == '9' ||
         (Lower(host[i + 1]) >= 'a' && Lower(host[i + 1]) <= 'f')) &&
        IsHex(host[i + 2])) {
      return true;
    }
  }
  return false;
}

// The schemes whose host the URL Standard reads as a domain (_SPECIAL).
bool IsSpecialScheme(const GoogleString& scheme) {
  return scheme == "http" || scheme == "https" || scheme == "ws" ||
         scheme == "wss" || scheme == "ftp" || scheme == "file";
}

// LONG_HOST_BYTES and LONG_LABEL_CODE_POINTS.
constexpr size_t kLongHostBytes = 256;
constexpr int kLongLabelCodePoints = 64;

// _long_host(): a host (port left out) written kLongHostBytes or longer, or
// with a label of kLongLabelCodePoints or more non-ASCII code points,
// counted as the UTF-8 lead bytes (0xC0 to 0xFF) in it.
bool LongHost(StringPiece host) {
  size_t name_end;
  if (!host.empty() && host[0] == '[') {
    const size_t close = host.find(']', 1);
    name_end = close == StringPiece::npos ? host.size() : close + 1;
  } else {
    name_end = host.find(':');
    if (name_end == StringPiece::npos) {
      name_end = host.size();
    }
  }
  const StringPiece name = host.substr(0, name_end);
  if (name.size() >= kLongHostBytes) {
    return true;
  }
  int lead_bytes = 0;
  for (const char c : name) {
    if (c == '.') {
      lead_bytes = 0;
    } else if (static_cast<unsigned char>(c) >= 0xC0 &&
               ++lead_bytes >= kLongLabelCodePoints) {
      return true;
    }
  }
  return false;
}

// "(\.|%2e){1,2}" over the whole of a lowercased segment.
bool IsDotSegment(StringPiece seg) {
  int units = 0;
  size_t i = 0;
  while (i < seg.size()) {
    if (seg[i] == '.') {
      ++i;
    } else if (seg.substr(i, 3) == "%2e") {
      i += 3;
    } else {
      return false;
    }
    ++units;
  }
  return units >= 1 && units <= 2;
}

// classify(), or with with_long_host false, classify() as it would be
// without the long-host class.
const char* Classify(const StringPiece* base, StringPiece input,
                     bool with_long_host) {
  const GoogleString s = Strip(input);
  GoogleString scheme;
  size_t end = 0;
  bool has_scheme = SchemeOf(s, &scheme, &end);
  GoogleString base_scheme;
  bool has_base_scheme = false;
  if (base != nullptr) {
    size_t base_end = 0;
    has_base_scheme = SchemeOf(Strip(*base), &base_scheme, &base_end);
  }
  StringPiece rest;
  bool absolute;
  if (!has_scheme) {
    has_scheme = has_base_scheme;
    scheme = base_scheme;
    rest = s;
    absolute = false;
  } else {
    rest = StringPiece(s).substr(end);
    absolute = true;
  }
  if (!has_scheme) {
    return "-";
  }
  if (!IsSpecialScheme(scheme)) {
    return "non-web-scheme";
  }

  bool has_authority = false;
  StringPiece authority;
  const bool scheme_differs = !has_base_scheme || scheme != base_scheme;
  const bool two_slashes =
      rest.size() >= 2 && IsSlash(rest[0]) && IsSlash(rest[1]);
  if (scheme == "file") {
    // A file URL has a host only after exactly two slashes.
    if (two_slashes) {
      rest = rest.substr(2);
      const size_t stop = rest.find_first_of("/\\?#");
      has_authority = true;
      if (stop == StringPiece::npos) {
        authority = rest;
        rest = StringPiece();
      } else {
        authority = rest.substr(0, stop);
        rest = rest.substr(stop);
      }
    }
  } else if (two_slashes || (absolute && scheme_differs)) {
    size_t skip = 0;
    while (skip < rest.size() && IsSlash(rest[skip])) {
      ++skip;
    }
    rest = rest.substr(skip);
    size_t stop = rest.find_first_of("/\\?#");
    has_authority = true;
    if (stop == StringPiece::npos) {
      authority = rest;
      rest = StringPiece();
    } else {
      authority = rest.substr(0, stop);
      rest = rest.substr(stop);
    }
  }
  const size_t query = rest.find_first_of("?#");
  const StringPiece path =
      query == StringPiece::npos ? rest : rest.substr(0, query);

  StringPiece userinfo;
  StringPiece host;
  if (has_authority) {
    const size_t at = authority.rfind('@');
    if (at == StringPiece::npos) {
      host = authority;
    } else {
      userinfo = authority.substr(0, at);
      host = authority.substr(at + 1);
    }
  }
  if (with_long_host && has_authority && LongHost(host)) {
    return "long-host";
  }
  if (scheme != "http" && scheme != "https") {
    return "non-web-scheme";
  }

  if (Ipv6HostForm(host)) {
    return "ipv6-host-form";
  }
  if (IdnHost(host)) {
    return "idn-host";
  }
  if (Contains(host, "*")) {
    return "star-host";
  }
  if (Contains(host, " ") || Contains(host, "%20")) {
    return "space-in-host";
  }
  if (Contains(userinfo, "'") || Contains(userinfo, "%27")) {
    return "quote-in-userinfo";
  }
  if (Contains(path, "|")) {
    return "pipe-in-path";
  }
  GoogleString lower_path;
  for (char c : path) {
    lower_path.push_back(Lower(c));
  }
  bool dot_segment = false;
  size_t start = 0;
  while (start <= lower_path.size()) {
    size_t stop = lower_path.find_first_of("/\\", start);
    if (stop == GoogleString::npos) {
      stop = lower_path.size();
    }
    const StringPiece seg = StringPiece(lower_path).substr(start, stop - start);
    if (Contains(seg, "%2e")) {
      if (!IsDotSegment(seg)) {
        return "pct2e-in-segment";
      }
      dot_segment = true;
    }
    start = stop + 1;
  }
  return dot_segment ? "pct2e2e-segment" : "-";
}

}  // namespace

const char* UrlDifferenceClass(const StringPiece* base, StringPiece input) {
  return Classify(base, input, /*with_long_host=*/true);
}

const char* UrlDifferenceClassWithoutLongHost(const StringPiece* base,
                                              StringPiece input) {
  return Classify(base, input, /*with_long_host=*/false);
}

}  // namespace net_instaweb

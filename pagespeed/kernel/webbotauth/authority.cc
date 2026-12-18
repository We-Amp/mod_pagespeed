// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/webbotauth/authority.h"

#include <cstddef>
#include <cstring>

namespace net_instaweb {
namespace webbotauth {

namespace {

bool IsAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool IsDigit(char c) { return c >= '0' && c <= '9'; }
bool IsHex(char c) {
  return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

// RFC 3986 reg-name and IPv4address: unreserved, pct-encoded, sub-delims.
bool IsRegName(StringPiece host) {
  static const char kUnreservedAndSubDelims[] = "-._~!$&'()*+,;=";
  for (size_t i = 0; i < host.size(); ++i) {
    const char c = host[i];
    if (IsAlpha(c) || IsDigit(c) ||
        (c != '\0' && strchr(kUnreservedAndSubDelims, c) != nullptr)) {
      continue;
    }
    if (c == '%' && i + 2 < host.size() && IsHex(host[i + 1]) &&
        IsHex(host[i + 2])) {
      i += 2;
      continue;
    }
    return false;
  }
  return true;
}

// The inside of an RFC 3986 IP-literal ("[...]"): IPv6 hex groups, colons
// and an embedded IPv4 tail. Exact IPv6 grammar is the server's job; this
// only keeps out bytes that could never be part of one.
bool IsIpLiteral(StringPiece inside) {
  if (inside.empty()) return false;
  for (char c : inside) {
    if (!IsHex(c) && c != ':' && c != '.') return false;
  }
  return true;
}

// True for a port of up to five digits whose value is at most 65535.
// *value gets its value.
bool ParsePort(StringPiece port, int* value) {
  if (port.size() > 5) return false;
  int v = 0;
  for (char c : port) {
    if (!IsDigit(c)) return false;
    v = v * 10 + (c - '0');
  }
  if (v > 65535) return false;
  *value = v;
  return true;
}

}  // namespace

bool NormalizeAuthority(StringPiece raw, GoogleString* out) {
  if (raw.empty()) return false;
  StringPiece host;
  StringPiece rest;  // Empty, or ":" and the port.
  if (raw[0] == '[') {
    const StringPiece::size_type close = raw.find(']');
    if (close == StringPiece::npos || !IsIpLiteral(raw.substr(1, close - 1))) {
      return false;
    }
    host = raw.substr(0, close + 1);
    rest = raw.substr(close + 1);
  } else {
    const StringPiece::size_type colon = raw.find(':');
    host = raw.substr(0, colon);
    if (colon != StringPiece::npos) rest = raw.substr(colon);
    // A reg-name has no ':' and no '@', so user information fails here too.
    if (host.empty() || !IsRegName(host)) return false;
  }

  bool keep_port = false;
  if (!rest.empty()) {
    if (rest[0] != ':') return false;
    int port = 0;
    if (!ParsePort(rest.substr(1), &port)) return false;
    // RFC 9110 section 4.2.3: a port that is empty or the scheme's default
    // is the same as no port. Both 80 and 443 are dropped whatever the
    // scheme of the connection the request arrived on: behind a proxy that
    // ends TLS the server sees plain HTTP while the signer used https, so
    // the local scheme is not the signer's. The host still binds.
    keep_port = rest.size() > 1 && port != 80 && port != 443;
  }

  out->assign(host.data(), host.size());
  LowerString(out);
  if (keep_port) out->append(rest.data(), rest.size());
  return true;
}

namespace {

// The scheme and authority of an absolute-form target ("scheme://authority"
// up to the path, query or fragment), as [authority_begin, authority_end)
// offsets. False for any other form.
bool AbsoluteFormAuthority(StringPiece target, size_t* begin, size_t* end) {
  if (target.empty() || target[0] == '/' || target[0] == '*') return false;
  const size_t separator = target.find("://");
  if (separator == StringPiece::npos || separator == 0) return false;
  for (size_t i = 0; i < separator; ++i) {
    const char c = target[i];
    const bool scheme_char =
        IsAlpha(c) || IsDigit(c) || c == '+' || c == '-' || c == '.';
    if (!scheme_char) return false;
  }
  *begin = separator + 3;
  *end = target.find_first_of("/?#", *begin);
  if (*end == StringPiece::npos) *end = target.size();
  return true;
}

}  // namespace

bool SplitRequestTarget(StringPiece target, StringPiece* authority,
                        StringPiece* wire_path) {
  size_t begin = 0;
  size_t end = 0;
  if (!AbsoluteFormAuthority(target, &begin, &end)) {
    *authority = StringPiece();
    *wire_path = target;
    return false;
  }
  StringPiece named = target.substr(begin, end - begin);
  const size_t at = named.rfind('@');
  if (at != StringPiece::npos) named.remove_prefix(at + 1);
  *authority = named;
  *wire_path = target.substr(end);
  return true;
}

StringPiece RawRequestAuthority(StringPiece target, StringPiece host) {
  StringPiece authority;
  StringPiece wire_path;
  if (SplitRequestTarget(target, &authority, &wire_path)) return authority;
  return host;
}

bool ClaimedSignatureAgentHost(StringPiece value, GoogleString* host) {
  // The first sf-string, unescaped; else the whole value, trimmed.
  StringPiece url = value;
  GoogleString unquoted;
  const size_t quote = value.find('"');
  if (quote != StringPiece::npos) {
    size_t i = quote + 1;
    bool closed = false;
    for (; i < value.size(); ++i) {
      const char c = value[i];
      if (c == '\\' && i + 1 < value.size()) {
        unquoted.push_back(value[++i]);
      } else if (c == '"') {
        closed = true;
        break;
      } else {
        unquoted.push_back(c);
      }
    }
    if (!closed) return false;
    url = unquoted;
  }
  while (!url.empty() && (url[0] == ' ' || url[0] == '\t')) {
    url.remove_prefix(1);
  }
  while (!url.empty() &&
         (url[url.size() - 1] == ' ' || url[url.size() - 1] == '\t')) {
    url.remove_suffix(1);
  }
  static const char* const kSchemes[] = {"https://", "http://"};
  for (const char* scheme : kSchemes) {
    const size_t n = strlen(scheme);
    if (url.size() >= n && StringCaseEqual(url.substr(0, n), scheme)) {
      url.remove_prefix(n);
      break;
    }
  }
  const size_t end = url.find_first_of("/?#");
  if (end != StringPiece::npos) url = url.substr(0, end);
  if (url.find('@') != StringPiece::npos ||
      url.find('[') != StringPiece::npos) {
    return false;
  }
  const size_t colon = url.find(':');
  if (colon != StringPiece::npos) url = url.substr(0, colon);
  if (!url.empty() && url[url.size() - 1] == '.') url.remove_suffix(1);
  if (url.empty() || url.size() > kMaxClaimedHostLength) return false;
  host->clear();
  for (char c : url) {
    if (!IsAlpha(c) && !IsDigit(c) && c != '-' && c != '.') return false;
    host->push_back(LowerChar(c));
  }
  return true;
}

}  // namespace webbotauth
}  // namespace net_instaweb

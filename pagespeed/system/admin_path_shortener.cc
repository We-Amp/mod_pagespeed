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

#include "pagespeed/system/admin_path_shortener.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <string>

#include "pagespeed/kernel/base/json.h"
#include "pagespeed/system/query_mask.h"

namespace net_instaweb {

const char kShortenedPathEllipsis[] = "\xE2\x80\xA6";
const char kInternalAddress[] = "[internal address]";

namespace {

constexpr int kMaxNesting = 64;

bool IsSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

bool IsQuote(char c) { return c == '"' || c == '\''; }

bool IsAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

bool IsOneOf(char c, const char* set) {
  return c != '\0' && std::strchr(set, c) != nullptr;
}

bool IsSeparator(char c) { return c == '/' || c == '\\'; }

// A token starts after one of these (or at the start of the text).
bool IsBoundary(char c) {
  return IsSpace(c) || IsQuote(c) || IsOneOf(c, "([{=,;:<>|`");
}

// An unquoted path ends at one of these.
bool EndsUnquotedPath(char c) {
  return IsSpace(c) || IsQuote(c) || IsOneOf(c, ",;:|<>`");
}

// A URL ends at one of these.
bool EndsUrl(char c) { return IsSpace(c) || IsQuote(c) || IsOneOf(c, "<>`"); }

// Whether a path component can start at t[j].
bool StartsComponent(StringPiece t, size_t j) {
  return j < t.size() && !IsSeparator(t[j]) && !EndsUnquotedPath(t[j]);
}

// The length of what opens a path at t[i] ("/", "~/", "\\", "C:\"), or 0
// when no path starts there.
size_t PathPrefixLength(StringPiece t, size_t i) {
  const size_t n = t.size();
  if (i >= n) return 0;
  const char c = t[i];
  if (c == '/') {
    return StartsComponent(t, i + 1) ? 1 : 0;
  }
  if (c == '~' && i + 1 < n && t[i + 1] == '/') {
    return StartsComponent(t, i + 2) ? 2 : 0;
  }
  if (c == '\\' && i + 1 < n && t[i + 1] == '\\') {
    return StartsComponent(t, i + 2) ? 2 : 0;
  }
  if (IsAlpha(c) && i + 2 < n && t[i + 1] == ':' && IsSeparator(t[i + 2])) {
    return StartsComponent(t, i + 3) ? 3 : 0;
  }
  return 0;
}

// If a URL scheme and "://" start at t[i], the index just past "://";
// otherwise npos.
size_t SchemeEnd(StringPiece t, size_t i) {
  const size_t n = t.size();
  if (i >= n || !IsAlpha(t[i])) return StringPiece::npos;
  size_t j = i + 1;
  while (j < n && (IsAlpha(t[j]) || IsDigit(t[j]) || IsOneOf(t[j], "+.-"))) {
    ++j;
  }
  if (j + 3 <= n && t.substr(j, 3) == "://") return j + 3;
  return StringPiece::npos;
}

// Leaves out the sentence punctuation that ends `t` at `end`.
size_t TrimSentenceEnd(StringPiece t, size_t start, size_t end) {
  while (end > start && IsOneOf(t[end - 1], ".!?")) --end;
  return end;
}

// The end of the unquoted path whose components start at t[i]: brackets
// opened inside the path may close inside it.
size_t UnquotedPathEnd(StringPiece t, size_t i) {
  int depth = 0;
  size_t j = i;
  for (; j < t.size(); ++j) {
    const char c = t[j];
    if (EndsUnquotedPath(c)) break;
    if (IsOneOf(c, "([{")) {
      ++depth;
    } else if (IsOneOf(c, ")]}")) {
      if (depth == 0) break;
      --depth;
    }
  }
  return j;
}

// `token` is one path whose first `prefix_length` bytes open it: keeps its
// last component.  A path of one component stays, and so does a pattern
// unless `whole` says the token is known to be one path.
GoogleString ShortenPathToken(StringPiece token, size_t prefix_length,
                              bool whole = false) {
  if (!whole && token.find_first_of("*?") != StringPiece::npos) {
    return GoogleString(token.data(), token.size());
  }
  size_t end = token.size();
  while (end > prefix_length && IsSeparator(token[end - 1])) --end;
  const StringPiece body = token.substr(prefix_length, end - prefix_length);
  const size_t last_separator = body.find_last_of("/\\");
  if (last_separator == StringPiece::npos ||
      last_separator + 1 == body.size()) {
    return GoogleString(token.data(), token.size());
  }
  return StrCat(kShortenedPathEllipsis, body.substr(last_separator, 1),
                body.substr(last_separator + 1), token.substr(end));
}

bool CaseEquals(StringPiece a, StringPiece b) { return StringCaseEqual(a, b); }

bool ParseIpv4(StringPiece host, int octets[4]) {
  StringPieceVector parts;
  SplitStringPieceToVector(host, ".", &parts, false /* omit_empty */);
  if (parts.size() != 4) return false;
  for (int k = 0; k < 4; ++k) {
    const StringPiece part = parts[k];
    if (part.empty() || part.size() > 3) return false;
    int value = 0;
    for (char c : part) {
      if (!IsDigit(c)) return false;
      value = value * 10 + (c - '0');
    }
    if (value > 255) return false;
    octets[k] = value;
  }
  return true;
}

bool IsInternalIpv4(const int o[4]) {
  return o[0] == 0 || o[0] == 10 || o[0] == 127 ||
         (o[0] == 169 && o[1] == 254) ||
         (o[0] == 172 && o[1] >= 16 && o[1] <= 31) ||
         (o[0] == 192 && o[1] == 168) ||
         (o[0] == 100 && o[1] >= 64 && o[1] <= 127);
}

bool IsInternalIpv6(StringPiece host) {
  const size_t zone = host.find('%');
  if (zone != StringPiece::npos) host = host.substr(0, zone);
  for (char c : host) {
    if (!(IsDigit(c) || (c >= 'a' && c <= 'f') || c == ':' || c == '.')) {
      return false;
    }
  }
  if (host == "::1" || host == "::") return true;
  static const char kMapped[] = "::ffff:";
  if (StringPiece(host).starts_with(kMapped)) {
    int octets[4];
    return ParseIpv4(host.substr(sizeof(kMapped) - 1), octets) &&
           IsInternalIpv4(octets);
  }
  const size_t colon = host.find(':');
  if (colon == 0 || colon == StringPiece::npos || colon > 4) return false;
  uint32_t first = 0;
  for (size_t k = 0; k < colon; ++k) {
    const char c = host[k];
    first = first * 16 + (IsDigit(c) ? c - '0' : c - 'a' + 10);
  }
  return (first & 0xfe00) == 0xfc00 ||  // unique local
         (first & 0xffc0) == 0xfe80 ||  // link local
         (first & 0xffc0) == 0xfec0;    // site local
}

// The length of ":digits" at t[j], or 0.
size_t PortLength(StringPiece t, size_t j) {
  if (j >= t.size() || t[j] != ':') return 0;
  size_t k = j + 1;
  while (k < t.size() && k - j <= 5 && IsDigit(t[k])) ++k;
  return k > j + 1 ? k - j : 0;
}

// The length of an internal address that carries a port at t[i]
// ("10.0.0.5:6379", "[fd00::5]:6379", "localhost:8080"), or 0.
size_t InternalHostPortLength(StringPiece t, size_t i) {
  const size_t n = t.size();
  size_t host_end = i;
  if (t[i] == '[') {
    // An IPv6 literal is at most 45 characters, zone and brackets aside.
    const size_t limit = std::min(n, i + 64);
    while (host_end < limit && t[host_end] != ']') ++host_end;
    if (host_end == limit || !IsInternalHost(t.substr(i, host_end + 1 - i))) {
      return 0;
    }
    ++host_end;
  } else if (IsDigit(t[i])) {
    const size_t limit = std::min(n, i + 16);
    while (host_end < limit && (IsDigit(t[host_end]) || t[host_end] == '.')) {
      ++host_end;
    }
    int octets[4];
    if (!ParseIpv4(t.substr(i, host_end - i), octets) ||
        !IsInternalIpv4(octets)) {
      return 0;
    }
  } else {
    static const char kLocalhost[] = "localhost";
    const size_t length = sizeof(kLocalhost) - 1;
    if (i + length > n || !CaseEquals(t.substr(i, length), kLocalhost)) {
      return 0;
    }
    host_end = i + length;
  }
  const size_t port = PortLength(t, host_end);
  if (port == 0) return 0;
  const size_t end = host_end + port;
  // "10.0.0.5:6379x" is not an address; a sentence may end after one.
  if (end < n && (IsAlpha(t[end]) || IsDigit(t[end]))) return 0;
  if (end + 1 < n && t[end] == '.' && !IsSpace(t[end + 1])) return 0;
  return end - i;
}

// Whether `token`, the word after a cache server phrase, looks like a host
// or an address: host characters only, and a port, a dot or brackets.
bool LooksLikeServer(StringPiece token) {
  bool has_dot = false;
  for (char c : token) {
    if (!(IsAlpha(c) || IsDigit(c) || IsOneOf(c, ".-_:[]%"))) return false;
    has_dot = has_dot || c == '.';
  }
  const size_t colon = token.rfind(':');
  const bool has_port = colon != StringPiece::npos &&
                        colon + 1 < token.size() &&
                        PortLength(token, colon) == token.size() - colon;
  return has_port || has_dot || (!token.empty() && token[0] == '[');
}

// The phrases after which the module's own cache messages name a cache
// server ("Redis AUTH rejected by host:port: ...").
const char* const kCacheServerMarkers[] = {
    "Redis AUTH rejected by ",
    "Failed to add server ",
    "Redis server at ",
};

// Masks the cache server the module's own cache messages name, and every
// internal address in `t` that carries a port.
GoogleString MaskInternalHostPorts(StringPiece t) {
  GoogleString out;
  out.reserve(t.size());
  const size_t n = t.size();
  size_t i = 0;
  while (i < n) {
    bool marked = false;
    for (const char* marker : kCacheServerMarkers) {
      const StringPiece phrase(marker);
      if (t[i] != phrase[0] || !t.substr(i).starts_with(phrase)) continue;
      out.append(phrase.data(), phrase.size());
      i += phrase.size();
      size_t end = i;
      while (end < n && !IsSpace(t[end])) ++end;
      while (end > i && IsOneOf(t[end - 1], ":,;.")) --end;
      const StringPiece server = t.substr(i, end - i);
      if (LooksLikeServer(server) && !StringCaseStartsWith(server, "unix:") &&
          !t.substr(i).starts_with(kInternalAddress)) {
        out += kInternalAddress;
        i = end;
      }
      marked = true;
      break;
    }
    if (marked) continue;
    if (i == 0 || IsBoundary(t[i - 1])) {
      const size_t length = InternalHostPortLength(t, i);
      if (length > 0) {
        out += kInternalAddress;
        i += length;
        continue;
      }
    }
    out.push_back(t[i++]);
  }
  return out;
}

// An option value that is one internal host:port ("10.0.0.9:3128",
// "proxy.internal:3128", "proxyhost:3128").
bool IsInternalHostPortValue(StringPiece value) {
  if (value.empty() || value.find_first_of(" \t,") != StringPiece::npos) {
    return false;
  }
  if (InternalHostPortLength(value, 0) == value.size()) return true;
  const size_t colon = value.rfind(':');
  if (colon == StringPiece::npos || colon == 0 || value[0] == '[' ||
      value.find(':') != colon ||
      PortLength(value, colon) != value.size() - colon) {
    return false;
  }
  return IsInternalHost(value.substr(0, colon));
}

// The options whose value is a host or an address, by their name's ending
// ("WebBotAuthDirectoryHost", "FetchProxy").  Only these have a
// "name:port" value read as an address: elsewhere "16:9" or "10:30" is a
// ratio or a time.
bool IsAddressOption(StringPiece name) {
  for (const char* ending :
       {"Host", "Hosts", "Proxy", "Server", "Servers", "Address", "Endpoint"}) {
    if (name.ends_with(ending)) return true;
  }
  return false;
}

// Replaces the host and port of each URL in `text` whose host is internal
// (and the user information before it) by kInternalAddress.  "file:" URLs
// name no server and stay.
GoogleString ShortenInternalUrlHosts(StringPiece text) {
  GoogleString out;
  out.reserve(text.size());
  size_t copied = 0;
  size_t search = 0;
  while (true) {
    const size_t marker = text.find("://", search);
    if (marker == StringPiece::npos) break;
    search = marker + 3;
    size_t scheme = marker;
    while (scheme > 0 &&
           (IsAlpha(text[scheme - 1]) || IsDigit(text[scheme - 1]) ||
            IsOneOf(text[scheme - 1], "+.-"))) {
      --scheme;
    }
    while (scheme < marker && !IsAlpha(text[scheme])) ++scheme;
    if (scheme == marker ||
        CaseEquals(text.substr(scheme, marker - scheme), "file")) {
      continue;
    }
    const size_t authority = marker + 3;
    size_t authority_end = authority;
    while (authority_end < text.size() && !EndsUrl(text[authority_end]) &&
           !IsOneOf(text[authority_end], "/?#,;{}")) {
      ++authority_end;
    }
    StringPiece host_port = text.substr(authority, authority_end - authority);
    const size_t at = host_port.rfind('@');
    if (at != StringPiece::npos) host_port = host_port.substr(at + 1);
    StringPiece host = host_port;
    if (!host.empty() && host[0] == '[') {
      const size_t close = host.find(']');
      host = close == StringPiece::npos ? StringPiece()
                                        : host.substr(1, close - 1);
    } else {
      const size_t colon = host.find(':');
      if (colon != StringPiece::npos) host = host.substr(0, colon);
    }
    if (!IsInternalHost(host)) continue;
    out.append(text.data() + copied, authority - copied);
    out.append(kInternalAddress);
    copied = authority_end;
    search = authority_end;
  }
  out.append(text.data() + copied, text.size() - copied);
  return out;
}

// The options whose value is a request path on this server, not a path in
// its file system.
bool IsRequestPathOption(StringPiece name) {
  static const char* const kNames[] = {
      "AdminPath",         "GlobalAdminPath", "ConsolePath",
      "MessagesPath",      "StatisticsPath",  "GlobalStatisticsPath",
      "HealthPath",        "BeaconUrl",       "LazyloadImagesBlankUrl",
      "StaticAssetPrefix", "AmpLinkPattern",  "Allow",
      "Disallow",          "RejectedUrl",     "UrlValuedAttribute",
  };
  for (const char* known : kNames) {
    if (name == known) return true;
  }
  return false;
}

// The options whose value names a server or a socket.
bool IsServerOption(StringPiece name) {
  static const char* const kNames[] = {
      "RedisServer",
      "MemcachedServers",
      "DistributedRewriteServers",
      "DaemonSocketPath",
      "DaemonApiSocketPath",
      "FetchProxy",
      "TestProxy",
      "ExperimentalCentralControllerPort",
  };
  for (const char* known : kNames) {
    if (name == known) return true;
  }
  return false;
}

// A server option's value: a list of host[:port], "unix:/path" or path
// entries, separated by commas or white space.
GoogleString ShortenServerList(StringPiece value) {
  GoogleString out;
  size_t i = 0;
  while (i < value.size()) {
    if (value[i] == ',' || IsSpace(value[i])) {
      out.push_back(value[i]);
      ++i;
      continue;
    }
    if (value.substr(i).starts_with(kInternalAddress)) {
      // Already shortened (the text holds a space).
      out += kInternalAddress;
      i += sizeof(kInternalAddress) - 1;
      continue;
    }
    size_t end = i;
    while (end < value.size() && value[end] != ',' && !IsSpace(value[end])) {
      ++end;
    }
    const StringPiece entry = value.substr(i, end - i);
    if (entry.find_first_not_of('*') == StringPiece::npos) {
      // A secret option's value, already masked.
      out.append(entry.data(), entry.size());
    } else if (PathPrefixLength(entry, 0) > 0 ||
               StringCaseStartsWith(entry, "unix:")) {
      out += ShortenServerPaths(entry);
    } else {
      out += kInternalAddress;
    }
    i = end;
  }
  return out;
}

// One line of the Options section: "  Name (id)<spaces>value".
GoogleString ShortenOptionLine(StringPiece line) {
  const size_t open = line.find(" (");
  const size_t close =
      open == StringPiece::npos ? StringPiece::npos : line.find(')', open);
  if (close == StringPiece::npos) {
    return ShortenInternalUrlHosts(ShortenServerPaths(line));
  }
  StringPiece name = line.substr(0, open);
  TrimWhitespace(&name);
  size_t value_start = close + 1;
  while (value_start < line.size() && line[value_start] == ' ') ++value_start;
  const StringPiece head = line.substr(0, value_start);
  const StringPiece value = line.substr(value_start);
  if (IsRequestPathOption(name)) {
    return GoogleString(line.data(), line.size());
  }
  if (IsServerOption(name)) {
    // A port of 0 is "none": it names no service.
    if (value == "0") return GoogleString(line.data(), line.size());
    return StrCat(head, ShortenServerList(value));
  }
  if (PathPrefixLength(value, 0) > 0) {
    // A path option's value is the rest of the line, spaces and all.
    return StrCat(head, ShortenWholePath(value));
  }
  if (IsAddressOption(name) && IsInternalHostPortValue(value)) {
    return StrCat(head, kInternalAddress);
  }
  return StrCat(head, ShortenInternalUrlHosts(ShortenServerPaths(value)));
}

bool IsConfigSection(StringPiece line) {
  static const char* const kSections[] = {
      "Filters",
      "Options",
      "Domain Lawyer",
      "URL cache invalidation entries",
      "Rejected request map",
      "Override caching wildcards",
  };
  for (const char* section : kSections) {
    if (line == section) return true;
  }
  return false;
}

using TextTransform = GoogleString (*)(StringPiece text);

void TransformJsonStrings(TextTransform transform, Json::Value* value) {
  if (value->isString()) {
    *value = Json::Value(transform(value->asString()));
  } else if (value->isArray() || value->isObject()) {
    for (Json::Value& member : *value) {
      TransformJsonStrings(transform, &member);
    }
  }
}

// Reads `body` strictly as one JSON object and writes it with every string
// value transformed; false, leaving `out` alone, when it cannot be read.
bool TransformJson(TextTransform transform, StringPiece body,
                   GoogleString* out) {
  if (body.empty()) return false;
  Json::CharReaderBuilder reader_builder;
  Json::CharReaderBuilder::strictMode(&reader_builder.settings_);
  reader_builder.settings_["stackLimit"] = kMaxNesting;
  std::unique_ptr<Json::CharReader> reader(reader_builder.newCharReader());
  Json::Value root;
  std::string errors;
  try {
    if (!reader->parse(body.data(), body.data() + body.size(), &root,
                       &errors)) {
      return false;
    }
  } catch (const std::exception&) {
    // The reader throws past its nesting limit.
    return false;
  }
  if (!root.isObject()) return false;
  TransformJsonStrings(transform, &root);
  Json::StreamWriterBuilder writer;
  writer["commentStyle"] = "None";
  writer["indentation"] = "";
  // ASCII only: non-ASCII text as \uXXXX escapes, so the answer is valid
  // UTF-8 whatever bytes the optimizer sent.
  writer["emitUTF8"] = false;
  *out = Json::writeString(writer, root);
  return true;
}

// A string that is one URL or path is masked to its end, whatever it holds.
GoogleString MaskQueryValuesInString(StringPiece text) {
  return strings::StartsWith(text, "/") ||
                 strings::StartsWith(text, "http://") ||
                 strings::StartsWith(text, "https://")
             ? MaskQueryValues(text)
             : MaskQueryValuesInText(text);
}

}  // namespace

GoogleString ShortenServerPaths(StringPiece t) {
  GoogleString out;
  out.reserve(t.size());
  const size_t n = t.size();
  size_t i = 0;
  while (i < n) {
    const char c = t[i];
    if (i > 0 && !IsBoundary(t[i - 1])) {
      out.push_back(c);
      ++i;
      continue;
    }
    // A path in quotes runs to the closing quote: it may hold spaces.
    if (IsQuote(c)) {
      const size_t prefix = PathPrefixLength(t, i + 1);
      const size_t close = prefix == 0 ? StringPiece::npos : t.find(c, i + 1);
      if (close != StringPiece::npos) {
        const StringPiece inner = t.substr(i + 1, close - i - 1);
        if (inner.find('\n') == StringPiece::npos) {
          out.push_back(c);
          out += ShortenPathToken(inner, prefix);
          out.push_back(c);
          i = close + 1;
          continue;
        }
      }
      out.push_back(c);
      ++i;
      continue;
    }
    const size_t after_scheme = SchemeEnd(t, i);
    if (after_scheme != StringPiece::npos) {
      size_t end = after_scheme;
      while (end < n && !EndsUrl(t[end])) ++end;
      if (CaseEquals(t.substr(i, after_scheme - 3 - i), "file")) {
        // "file:///a/b", "file://host/share/b": the path keeps its last
        // component.
        end = TrimSentenceEnd(t, after_scheme, end);
        const StringPiece path = t.substr(after_scheme, end - after_scheme);
        out.append(t.data() + i, after_scheme - i);
        out += ShortenPathToken(path,
                                !path.empty() && IsSeparator(path[0]) ? 1 : 0);
      } else {
        // Every other URL stays, request path and all.
        out.append(t.data() + i, end - i);
      }
      i = end;
      continue;
    }
    if (c == '/' && i + 1 < n && t[i + 1] == '/') {
      // A protocol-relative URL stays.
      size_t end = i;
      while (end < n && !EndsUrl(t[end])) ++end;
      out.append(t.data() + i, end - i);
      i = end;
      continue;
    }
    const size_t prefix = PathPrefixLength(t, i);
    if (prefix > 0) {
      const size_t end =
          TrimSentenceEnd(t, i + prefix, UnquotedPathEnd(t, i + prefix));
      out += ShortenPathToken(t.substr(i, end - i), prefix);
      i = end;
      continue;
    }
    out.push_back(c);
    ++i;
  }
  return out;
}

GoogleString ShortenServerMessage(StringPiece text) {
  return MaskInternalHostPorts(
      ShortenInternalUrlHosts(ShortenServerPaths(text)));
}

GoogleString ShortenWholePath(StringPiece path) {
  StringPiece trimmed = path;
  TrimWhitespace(&trimmed);
  const size_t prefix = PathPrefixLength(trimmed, 0);
  if (prefix == 0 || trimmed.size() != path.size()) {
    return ShortenServerPaths(path);
  }
  return ShortenPathToken(path, prefix, true /* whole */);
}

GoogleString ShortenServerPathsInConfig(StringPiece config) {
  GoogleString out;
  out.reserve(config.size());
  StringPiece section;
  size_t start = 0;
  while (start <= config.size()) {
    size_t end = config.find('\n', start);
    const bool last = end == StringPiece::npos;
    if (last) end = config.size();
    const StringPiece line = config.substr(start, end - start);
    if (IsConfigSection(line)) {
      section = line;
      out.append(line.data(), line.size());
    } else if (line.empty()) {
      section = StringPiece();
    } else if (section == "Options") {
      out += ShortenOptionLine(line);
    } else if (section == "Domain Lawyer") {
      out += ShortenInternalUrlHosts(ShortenServerPaths(line));
    } else {
      out += ShortenServerPaths(line);
    }
    if (last) break;
    out.push_back('\n');
    start = end + 1;
  }
  return out;
}

bool ShortenServerPathsInJson(StringPiece body, GoogleString* out) {
  return TransformJson(ShortenServerMessage, body, out);
}

bool MaskQueryValuesInJson(StringPiece body, GoogleString* out) {
  return TransformJson(MaskQueryValuesInString, body, out);
}

GoogleString ShortenCacheBackendStatus(StringPiece status,
                                       const StringVector& server_hosts) {
  const GoogleString t = ShortenServerPaths(status);
  const size_t n = t.size();
  auto is_name_char = [](char c) {
    return IsAlpha(c) || IsDigit(c) || IsOneOf(c, ".-_%");
  };
  auto is_v6_char = [](char c) {
    return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') ||
           IsOneOf(c, ":.%");
  };
  // A configured cache server's host.  A name without a dot counts only
  // with a port after it, so a word that happens to match stays.
  auto is_server_host = [&server_hosts](StringPiece host, bool has_port) {
    if (!has_port && host.find('.') == StringPiece::npos) return false;
    for (const GoogleString& known : server_hosts) {
      if (!known.empty() && host == known) return true;
    }
    return false;
  };
  // A name (not a bare word) that is internal by itself.
  auto internal_name = [](StringPiece host) {
    int octets[4];
    GoogleString lower(host.data(), host.size());
    LowerString(&lower);
    if (ParseIpv4(lower, octets)) return IsInternalIpv4(octets);
    return lower == "localhost" ||
           (lower.find('.') != GoogleString::npos && IsInternalHost(lower));
  };
  auto port_length = [&t](size_t j) { return PortLength(t, j); };
  // Every scan from a token start is bounded, so the whole pass is linear:
  // an IPv6 literal fits in kMaxAddress bytes, a host name in kMaxName.
  constexpr size_t kMaxAddress = 64;
  constexpr size_t kMaxName = 255;
  GoogleString out;
  out.reserve(n);
  size_t i = 0;
  while (i < n) {
    if (i > 0 && !IsBoundary(t[i - 1])) {
      out.push_back(t[i++]);
      continue;
    }
    size_t end = i;
    bool internal = false;
    if (t[i] == '[') {
      // "[v6]" or "[v6]:port".
      const size_t limit = std::min(n, i + kMaxAddress);
      size_t close = i + 1;
      while (close < limit && t[close] != ']') ++close;
      if (close < limit &&
          IsInternalHost(StringPiece(t).substr(i, close + 1 - i))) {
        end = close + 1;
        end += port_length(end);
        internal = true;
      }
    } else {
      // A bare IPv6 literal: at least two colons.
      size_t j = i;
      const size_t v6_limit = std::min(n, i + kMaxAddress);
      while (j < v6_limit && is_v6_char(t[j])) ++j;
      const StringPiece v6 = StringPiece(t).substr(i, j - i);
      size_t colons = 0;
      for (char c : v6) colons += (c == ':');
      // A run past the limit is no address.
      const bool too_long = j < n && is_v6_char(t[j]);
      if (colons >= 2 && !too_long && (j == n || !is_name_char(t[j])) &&
          IsInternalHost(v6)) {
        end = j;
        internal = true;
      } else {
        j = i;
        const size_t name_limit = std::min(n, i + kMaxName + 1);
        while (j < name_limit && is_name_char(t[j])) ++j;
        if (j == name_limit && j < n && is_name_char(t[j])) j = i;
        // A dot that ends a sentence is not part of the name.
        size_t name_end = j;
        while (name_end > i && t[name_end - 1] == '.') --name_end;
        const StringPiece host = StringPiece(t).substr(i, name_end - i);
        const size_t port = name_end == j ? port_length(j) : 0;
        if (!host.empty() && (j == n || t[j] != '/') &&
            (internal_name(host) || is_server_host(host, port > 0))) {
          end = name_end + port;
          internal = true;
        }
      }
    }
    if (internal) {
      out += kInternalAddress;
      i = end;
    } else {
      out.push_back(t[i++]);
    }
  }
  return out;
}

GoogleString MaskInternalHostPort(StringPiece host_port) {
  StringPiece host = host_port;
  if (!host.empty() && host[0] == '[') {
    const size_t close = host.find(']');
    if (close != StringPiece::npos) host = host.substr(0, close + 1);
  } else {
    const size_t colon = host.rfind(':');
    if (colon != StringPiece::npos &&
        host.find(':') == colon) {  // one colon: host:port
      host = host.substr(0, colon);
    }
  }
  if (IsInternalHost(host)) return kInternalAddress;
  return GoogleString(host_port.data(), host_port.size());
}

bool IsInternalHost(StringPiece host) {
  if (!host.empty() && host[0] == '[' && host[host.size() - 1] == ']') {
    host = host.substr(1, host.size() - 2);
  }
  GoogleString lower(host.data(), host.size());
  LowerString(&lower);
  while (!lower.empty() && lower.back() == '.') lower.pop_back();
  if (lower.empty()) return false;
  if (lower.find(':') != GoogleString::npos) return IsInternalIpv6(lower);
  int octets[4];
  if (ParseIpv4(lower, octets)) return IsInternalIpv4(octets);
  for (char c : lower) {
    if (!(IsAlpha(c) || IsDigit(c) || c == '.' || c == '-' || c == '_')) {
      return false;
    }
  }
  if (lower.find('.') == GoogleString::npos) return true;
  static const char* const kSuffixes[] = {".localhost", ".local",
                                          ".internal",  ".lan",
                                          ".home.arpa", ".localdomain"};
  for (const char* suffix : kSuffixes) {
    if (StringPiece(lower).ends_with(suffix)) return true;
  }
  return false;
}

}  // namespace net_instaweb

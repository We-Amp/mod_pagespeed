// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/webbotauth/key_directory_list.h"

#include <set>
#include <vector>

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"

namespace net_instaweb {
namespace webbotauth {

namespace {

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

// An internationalized host is written in UTF-8 and fetched under its
// ASCII form, so bytes above 0x7f are host bytes too.
bool IsHostChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || IsDigit(c) ||
         c == '-' || c == '.' || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}

bool IsIpLiteralChar(char c) { return IsHostChar(c) || c == ':'; }

bool IsAscii(StringPiece s) {
  for (char c : s) {
    if (static_cast<unsigned char>(c) >= 0x80) return false;
  }
  return true;
}

// The source name of `url`: its host, lower-cased. False when `url` is not
// an https URL with a host and an optional numeric port, or names user
// information.
bool UrlSourceName(StringPiece url, GoogleString* source, GoogleString* why) {
  static const char kScheme[] = "https://";
  const size_t scheme_size = sizeof(kScheme) - 1;
  if (url.size() < scheme_size ||
      !StringCaseEqual(url.substr(0, scheme_size), kScheme)) {
    *why = "is not an https URL";
    return false;
  }
  StringPiece authority = url.substr(scheme_size);
  const size_t end = authority.find_first_of("/?#");
  if (end != StringPiece::npos) authority = authority.substr(0, end);
  if (authority.find('@') != StringPiece::npos) {
    *why = "names user information";
    return false;
  }
  StringPiece host;
  StringPiece rest;
  if (!authority.empty() && authority[0] == '[') {
    const size_t close = authority.find(']');
    if (close == StringPiece::npos) {
      *why = "has no valid host";
      return false;
    }
    host = authority.substr(0, close + 1);
    rest = authority.substr(close + 1);
    for (char c : host.substr(1, host.size() - 2)) {
      if (!IsIpLiteralChar(c)) {
        *why = "has no valid host";
        return false;
      }
    }
    if (host.size() == 2) {
      *why = "has no valid host";
      return false;
    }
  } else {
    const size_t colon = authority.find(':');
    host = authority.substr(0, colon);
    rest = colon == StringPiece::npos ? StringPiece() : authority.substr(colon);
    for (char c : host) {
      if (!IsHostChar(c)) {
        *why = "has no valid host";
        return false;
      }
    }
  }
  // A fully qualified name's final dot names the same host.
  if (host.size() > 1 && host[0] != '[' && host[host.size() - 1] == '.') {
    host.remove_suffix(1);
  }
  if (host.empty() || host == ".") {
    *why = "has no host";
    return false;
  }
  if (!rest.empty()) {
    // ":" and then a port, 1 to 65535.
    int port = 0;
    const StringPiece digits = rest.substr(1);
    bool valid = rest[0] == ':' && !digits.empty() && digits.size() <= 5;
    for (char c : digits) {
      valid = valid && IsDigit(c);
    }
    if (valid) {
      for (char c : digits) port = port * 10 + (c - '0');
    }
    if (!valid || port < 1 || port > 65535) {
      *why = "has no valid port";
      return false;
    }
  }
  host.CopyToString(source);
  LowerString(source);
  return true;
}

}  // namespace

bool ParseKeyDirectoryList(StringPiece urls, StringPiece host_override,
                           std::vector<KeyDirectoryEntry>* out,
                           GoogleString* error) {
  out->clear();
  StringPiece trimmed = urls;
  TrimWhitespace(&trimmed);
  if (trimmed.empty()) return true;
  StringPieceVector parts;
  SplitStringPieceToVector(trimmed, ",", &parts, /*omit_empty_strings=*/false);
  for (StringPiece part : parts) {
    TrimWhitespace(&part);
    if (part.empty()) {
      *error = "has an empty entry";
      return false;
    }
    for (char c : part) {
      if (IsSpace(c)) {
        *error = StrCat("entry \"", part,
                        "\" contains a space; separate URLs with commas");
        return false;
      }
    }
    KeyDirectoryEntry entry;
    part.CopyToString(&entry.url);
    GoogleString why;
    if (!UrlSourceName(part, &entry.source, &why)) {
      *error = StrCat("entry \"", part, "\" ", why);
      return false;
    }
    for (const KeyDirectoryEntry& earlier : *out) {
      if (StringCaseEqual(earlier.source, entry.source)) {
        *error = StrCat("lists two directories on host \"", entry.source,
                        "\"; list each host once");
        return false;
      }
    }
    out->push_back(entry);
    if (out->size() > kMaxKeyDirectories) {
      *error = StrCat("lists more than ",
                      IntegerToString(static_cast<int>(kMaxKeyDirectories)),
                      " key directories");
      return false;
    }
  }
  if (!host_override.empty()) {
    if (out->size() > 1) {
      *error =
          "lists more than one key directory while a directory host is "
          "set, which names a single directory; remove the directory host "
          "and each directory is named by its own host";
      return false;
    }
    host_override.CopyToString(&out->front().source);
  }
  return true;
}

std::set<GoogleString> ParseKeyDirectoryAllowlist(StringPiece spec) {
  std::set<GoogleString> out;
  StringPieceVector parts;
  SplitStringPieceToVector(spec, ",", &parts, /*omit_empty_strings=*/true);
  for (StringPiece part : parts) {
    TrimWhitespace(&part);
    if (!part.empty()) {
      out.insert(GoogleString(part.data(), part.size()));
    }
  }
  return out;
}

namespace {

// The ASCII origin ("https://host[:port]") of `url`, or false.
bool AsciiOrigin(StringPiece url, GoogleString* origin) {
  GoogleString ascii;
  if (!AsciiKeyDirectoryUrl(url, &ascii)) return false;
  GoogleUrl gurl(ascii);
  if (!gurl.IsWebValid()) return false;
  gurl.Origin().CopyToString(origin);
  return true;
}

}  // namespace

bool AsciiKeyDirectoryUrl(StringPiece url, GoogleString* ascii) {
  GoogleUrl gurl(url);
  if (!gurl.IsWebValid()) return false;
  // The URL parser gives the host in punycode when it can convert it; a host
  // it leaves non-ASCII is refused here, and the address policy refuses one
  // too.
  if (!IsAscii(gurl.Host())) return false;
  gurl.Spec().CopyToString(ascii);
  return IsAscii(*ascii);
}

bool IsAllowlistedHttpsUrl(StringPiece url,
                           const std::set<GoogleString>& allow) {
  GoogleString origin;
  if (!AsciiOrigin(url, &origin)) return false;
  if (!StringCaseStartsWith(origin, "https://")) return false;
  for (const GoogleString& entry : allow) {
    GoogleString allowed;
    if (AsciiOrigin(entry, &allowed) && StringCaseEqual(allowed, origin)) {
      return true;
    }
  }
  return false;
}

}  // namespace webbotauth
}  // namespace net_instaweb

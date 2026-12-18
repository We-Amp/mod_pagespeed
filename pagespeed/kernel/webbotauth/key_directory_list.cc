// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/webbotauth/key_directory_list.h"

#include <vector>

#include "pagespeed/kernel/base/string_util.h"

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
  if (host.empty()) {
    *why = "has no host";
    return false;
  }
  if (!rest.empty()) {
    // ":" and then a port of digits, possibly empty.
    if (rest[0] != ':' || rest.size() > 6) {
      *why = "has no valid port";
      return false;
    }
    for (char c : rest.substr(1)) {
      if (!IsDigit(c)) {
        *why = "has no valid port";
        return false;
      }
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

}  // namespace webbotauth
}  // namespace net_instaweb

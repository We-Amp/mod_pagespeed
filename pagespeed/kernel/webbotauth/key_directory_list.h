// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The list of fetched key directories a feature is configured with: one or
// more https URLs, each fetched by its own background warmer and named, as a
// key source, by its host, and the allowlist they are checked against. Pure
// parsing and URL checks; no fetch.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_LIST_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_LIST_H_

#include <cstddef>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace webbotauth {

// The most key directories one feature can list.
constexpr size_t kMaxKeyDirectories = 16;

// One fetched key directory.
struct KeyDirectoryEntry {
  // The URL as configured, surrounding space removed.
  GoogleString url;
  // The key source name: the URL's host, lower-cased, without the port (an
  // IPv6 literal keeps its brackets), or the host override. Keys read from
  // the directory are cached under it, and WebBotAuthVerifiedBots entries
  // name it as "keyid@source".
  GoogleString source;
};

// Parses `urls`, a comma-separated list of https URLs (space around each one
// is ignored). An empty or all-space `urls` is an empty list. A host's final
// dot is dropped from its source name, so "a.example." and "a.example" have
// the same source name and cannot both be listed; the allowlist is still
// matched against the URL as written (see IsAllowlistedHttpsUrl). A port,
// when written, is 1 to 65535. `host_override`, when not empty, is the source
// name of the only URL, and is an error with more than one.
//
// Returns false, with *error saying why and *out unspecified, when an entry
// is empty, contains space, is not an https URL with a host, names user
// information, when two entries have the same source name (each directory's
// keys are cached under its source name, so two directories cannot share
// one), or when there are more than kMaxKeyDirectories entries.
bool ParseKeyDirectoryList(StringPiece urls, StringPiece host_override,
                           std::vector<KeyDirectoryEntry>* out,
                           GoogleString* error);

// Parses a comma-separated allowlist of https origins (space around each
// one is ignored, empty entries are skipped).
std::set<GoogleString> ParseKeyDirectoryAllowlist(StringPiece spec);

// Sets *ascii to `url` with its host in ASCII (punycode) form. Returns false
// when the URL is not a valid http(s) URL or its host has no ASCII form.
bool AsciiKeyDirectoryUrl(StringPiece url, GoogleString* ascii);

// Returns true iff `url` is an https URL whose origin is in `allow`, both
// taken in their ASCII form (case-insensitive; a default port compares equal
// to no port). The host is compared as written: "https://a.example./k" needs
// "https://a.example." on the allowlist, not "https://a.example".
bool IsAllowlistedHttpsUrl(StringPiece url,
                           const std::set<GoogleString>& allow);

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_LIST_H_

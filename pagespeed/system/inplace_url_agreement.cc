// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/inplace_url_agreement.h"

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"

namespace net_instaweb {

bool InPlaceUrlAgrees(StringPiece server_uri, StringPiece server_host,
                      StringPiece module_path, StringPiece module_host,
                      bool merge_slashes) {
  if (!StringCaseEqual(server_host, module_host)) {
    return false;
  }
  // The server's path is percent-decoded, the module's canonical path keeps
  // its escapes.  Decoding the escapes of the module's path puts the two in
  // the same form; the one further step the server takes that the module
  // does not is merging runs of slashes, applied here only when the server
  // applied it.  Nothing else -- no separator or dot-segment handling -- so
  // every other normalization on which the two parsers differ shows up as a
  // difference.
  GoogleString path = GoogleUrl::UnescapeIgnorePlus(module_path);
  if (merge_slashes) {
    GoogleString merged;
    merged.reserve(path.size());
    for (const char c : path) {
      if (c != '/' || merged.empty() || merged.back() != '/') {
        merged.push_back(c);
      }
    }
    path.swap(merged);
  }
  return path == server_uri;
}

StringPiece InPlaceRequestTargetPath(StringPiece request_target) {
  StringPiece path = request_target.substr(0, request_target.find('?'));
  if (!path.empty() && path[0] == '/') {
    return path;
  }
  const size_t scheme_end = path.find("://");
  if (scheme_end == StringPiece::npos) {
    return StringPiece();
  }
  const size_t path_start = path.find('/', scheme_end + 3);
  if (path_start == StringPiece::npos) {
    return StringPiece();
  }
  return path.substr(path_start);
}

bool InPlaceRawPathIsCanonical(StringPiece request_target,
                               StringPiece module_path) {
  // A fragment is never sent, and the module's URL drops one wherever it
  // starts, query included; a server may still forward it with the target.
  if (request_target.find('#') != StringPiece::npos) {
    return false;
  }
  const StringPiece path = InPlaceRequestTargetPath(request_target);
  return !path.empty() && path == module_path;
}

bool RequestPathReadsAlike(StringPiece request_target,
                           StringPiece module_path) {
  if (request_target.find('#') != StringPiece::npos) {
    return false;
  }
  StringPiece target_path = InPlaceRequestTargetPath(request_target);
  if (target_path.empty()) {
    target_path = "/";
  }
  const GoogleString sent = GoogleUrl::UnescapeIgnorePlus(target_path);
  const GoogleString parsed = GoogleUrl::UnescapeIgnorePlus(module_path);
  StringPieceVector sent_segments, parsed_segments, resolved;
  SplitStringPieceToVector(sent, "/", &sent_segments, true);
  SplitStringPieceToVector(parsed, "/", &parsed_segments, true);
  bool is_directory = StringPiece(sent).ends_with("/");
  for (const StringPiece segment : sent_segments) {
    if (segment == "..") {
      if (resolved.empty()) {
        return false;
      }
      resolved.pop_back();
    } else if (segment != ".") {
      resolved.push_back(segment);
    }
  }
  if (!sent_segments.empty()) {
    is_directory |= sent_segments.back() == "." || sent_segments.back() == "..";
  }
  return resolved == parsed_segments &&
         is_directory == StringPiece(parsed).ends_with("/");
}

bool InPlaceRawTargetIsCanonical(StringPiece request_target,
                                 const GoogleUrl& module_url) {
  // The module's URL drops a fragment and keeps the rest of the target in
  // its path and query; a target with a '#' is never its own canonical form.
  return module_url.IsWebValid() && !request_target.empty() &&
         request_target[0] == '/' &&
         request_target.find('#') == StringPiece::npos &&
         request_target == module_url.PathAndLeaf();
}

bool InPlaceHostHeaderAgrees(StringPiece host_header, StringPiece module_host) {
  if (module_host.empty() || !host_header.starts_with(module_host)) {
    return false;
  }
  // What may follow the name: nothing, or ':' and a decimal port.
  host_header.remove_prefix(module_host.size());
  return host_header.empty() ||
         (host_header[0] == ':' &&
          host_header.find_first_not_of("0123456789", 1) == StringPiece::npos);
}

bool InPlaceQueryAgrees(StringPiece server_query, const GoogleUrl& module_url) {
  return module_url.IsWebValid() && module_url.Query() == server_query;
}

}  // namespace net_instaweb

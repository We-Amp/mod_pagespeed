// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// Decides whether the module's reading of a request names what the server
// routed on, for in-place optimization in the server ports.  Free of any
// server's headers so the decision can be unit-tested on its own.
//
// A request has two readings: the server's, on which it selected the
// location, applied the access rules and chooses the response, and the
// module's, the URL it parsed from the request line and keys its in-place
// lookups and recordings on.  The two parsers normalize differently, so one
// key could be reached by spellings the server treats as different
// resources.  In-place optimization acts only when both readings name the
// same path on the same host; every other request is left to the server.

#ifndef PAGESPEED_SYSTEM_INPLACE_URL_AGREEMENT_H_
#define PAGESPEED_SYSTEM_INPLACE_URL_AGREEMENT_H_

#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class GoogleUrl;

// True when the server and the module read the request alike.  `server_uri`
// is the server's normalized request path (percent-decoded, dot segments
// resolved, slash runs merged when the server merges them, no query);
// `server_host` is the host the server matched the request to.
// `module_path` is the path of the URL the module parsed, in its canonical,
// percent-encoded form and without query; `module_host` is that URL's host.
// `merge_slashes` is the server's setting for the request: when set, runs of
// slashes in the module's decoded path are merged as the server merged them.
// The module's path is decoded (and merged) and compared byte for byte with
// the server's; the hosts are compared without regard to case.
bool InPlaceUrlAgrees(StringPiece server_uri, StringPiece server_host,
                      StringPiece module_path, StringPiece module_host,
                      bool merge_slashes);

// The path of a request target as the client sent it, without query: the
// target itself up to its first '?' in origin form ("/p?q"), the part from
// the first '/' after the authority in absolute form ("http://h/p?q").
// Empty for a target of neither form.
StringPiece InPlaceRequestTargetPath(StringPiece request_target);

// True when the request target as the client sent it already spells its path
// the one way the module keys it: the target's path (see
// InPlaceRequestTargetPath) is byte for byte `module_path`, the path of the
// URL the module parsed, in its canonical form and without query.  A target
// that holds a '#' anywhere, its query included, never is.
//
// The module's parser resolves dot segments (escaped ones too), reads a
// backslash as a slash, escapes bytes outside printable ASCII and drops a
// fragment, and a server
// may forward the target to an origin as it was sent.  A target the parser
// changed is therefore one of several spellings that share the module's key
// while the origin may read them apart; such a request is left to the
// server: no lookup, no recording.
bool InPlaceRawPathIsCanonical(StringPiece request_target,
                               StringPiece module_path);

// True when a server and the module read the same path in `request_target`, the
// target as the client sent it.  The two do not parse every spelling of a path
// alike.  `module_path` is as for InPlaceUrlAgrees.  Runs of
// slashes count as one.  For answers that depend on access rules of the server
// but not on the spelling of the path; it takes no part of the server's state,
// so it also holds where the server has rewritten the request.
bool RequestPathReadsAlike(StringPiece request_target, StringPiece module_path);

// For a server that routes on and forwards the request target exactly as
// sent, path and query: true when `request_target`, in origin form, is byte
// for byte the path and query of `module_url`, the URL the module parsed
// from it, and carries no fragment.
bool InPlaceRawTargetIsCanonical(StringPiece request_target,
                                 const GoogleUrl& module_url);

// True when `host_header`, the Host header's value, names `module_host`, the
// host of the module's URL: `module_host` byte for byte, optionally followed
// by ':' and a decimal port.
bool InPlaceHostHeaderAgrees(StringPiece host_header, StringPiece module_host);

// True when `server_query`, the query the server serves the request under
// (without its '?'), is byte for byte the query of `module_url`, the URL a
// response would be recorded under.
bool InPlaceQueryAgrees(StringPiece server_query, const GoogleUrl& module_url);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_INPLACE_URL_AGREEMENT_H_

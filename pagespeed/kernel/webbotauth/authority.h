// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The "@authority" value of RFC 9421 section 2.2.3, from the authority a
// request named. Every server type calls this with the authority exactly as
// it received it, so the same request gives the same value on every port.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_AUTHORITY_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_AUTHORITY_H_

#include <cstddef>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace webbotauth {

// Normalises `raw`, the request's authority as received (the request line's
// authority for an absolute-form target, else the Host header or the HTTP/2
// and HTTP/3 ":authority"), into the "@authority" component value:
//   - the host is lower-cased (RFC 9110 section 4.2.3);
//   - an IPv6 or other IP literal keeps its brackets;
//   - a trailing dot is kept: no rule removes it, and a signer signs what it
//     sent;
//   - an empty port, ":80" and ":443" are dropped; any other port is kept as
//     sent.
// Returns false, leaving *out unspecified, when `raw` is empty or is not an
// authority an HTTP request can name: user information, a port that is not
// 0-65535 in digits, or a character outside RFC 3986 host syntax.
bool NormalizeAuthority(StringPiece raw, GoogleString* out);

// Splits a request target as sent. For an absolute-form target
// ("scheme://authority" followed by the path, query or fragment, if any),
// *authority is the authority with any user information dropped and
// *wire_path is what follows it; the result is true. For any other form
// (origin-form, asterisk-form, or a path that only looks like a scheme)
// *authority is empty, *wire_path is the whole target and the result is
// false. Both point into `target`.
bool SplitRequestTarget(StringPiece target, StringPiece* authority,
                        StringPiece* wire_path);

// The authority a request named, as received: the authority of an
// absolute-form `target` (see SplitRequestTarget), else `host`, the Host
// header as sent, port included. Points into `target` or `host`.
StringPiece RawRequestAuthority(StringPiece target, StringPiece host);

// The longest claimed host ClaimedSignatureAgentHost returns.
constexpr size_t kMaxClaimedHostLength = 64;

// The host a Signature-Agent field value names, for counting only: the
// requester chooses it, so it proves nothing. `value` is the first field
// line, as sent. The URL is the first sf-string in it (a bare string, or the
// value of a dictionary member such as sig1="https://..."), else the value
// itself; any "http://" or "https://" scheme, the port, the path and one
// trailing dot are dropped and the host is lower-cased. Returns false, with
// *host unspecified, when there is no host, when it names user information
// or a bracketed IPv6 literal, when it holds a character other than a
// letter, digit, '-' or '.', or when it is longer than kMaxClaimedHostLength.
// A dotted IPv4 address is a host like any other.
bool ClaimedSignatureAgentHost(StringPiece value, GoogleString* host);

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_AUTHORITY_H_

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Whether an admin request can only have been made on the server itself.
// Each port computes the three inputs from its own request and connection
// and calls AdminRequestIsLocal(); the decision itself has no web-server
// type in it, so it is unit-tested here and built by every port.

#ifndef PAGESPEED_SYSTEM_ADMIN_LOCAL_REQUEST_H_
#define PAGESPEED_SYSTEM_ADMIN_LOCAL_REQUEST_H_

#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// Request header names a proxy adds when it forwards a request.  Compared by
// name only, case-insensitively; their values are never read.
inline constexpr const char* kProxyForwardingHeaders[] = {
    "X-Forwarded-For",   "X-Forwarded-Host",   "X-Forwarded-Proto",
    "X-Forwarded-Server", "X-Forwarded-Port",  "Forwarded",
    "X-ARR-ClientIP",    "X-ARR-SSL",          "X-ARR-LOG-ID",
    "X-Real-IP",         "X-Client-IP",        "True-Client-IP",
    "CF-Connecting-IP",  "CF-Ray",             "CDN-Loop",
    "Via",               "X-Original-URL",     "X-Original-Host",
    "X-Rewrite-URL",     "X-Azure-ClientIP",   "X-Azure-SocketIP",
    "X-Azure-FDID",      "Fastly-Client-IP",   "X-Cluster-Client-IP",
    "X-Envoy-External-Address",
};
inline constexpr int kProxyForwardingHeaderCount =
    static_cast<int>(sizeof(kProxyForwardingHeaders) /
                     sizeof(kProxyForwardingHeaders[0]));

// True when `name` is one of kProxyForwardingHeaders, in any letter case.
bool IsProxyForwardingHeader(StringPiece name);

// True when the request can only have been made on the server itself.
//   socket_peer_is_loopback:     the address of the connection's own socket,
//                                which no module rewrites, is loopback.
//   settled_address_is_loopback: the client address the web server uses for
//                                the request, after its own address-replacing
//                                modules ran, is loopback.
//   relayed:                     the request carries any of
//                                kProxyForwardingHeaders, or its connection
//                                was accepted through a relay protocol.
bool AdminRequestIsLocal(bool socket_peer_is_loopback,
                         bool settled_address_is_loopback, bool relayed);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_ADMIN_LOCAL_REQUEST_H_

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// The "is this request local" decision for the IIS port's admin, statistics,
// console, message and diagnostic pages, split out of iis_http_module.cpp so
// it can be unit-tested without IIS.
//
// A request is local when the client address is a loopback address or equals
// the server's own address.  A request that carries reverse-proxy forwarding
// headers was relayed by a proxy, so its client address is the proxy's, not
// the visitor's: it only counts as local when the operator opted in with
// TreatProxiedRequestsAsLocal.  Header values are never interpreted; their
// presence is enough.
//
// What counts is what the client sent.  An inbound rewrite on this server
// (URL Rewrite) adds X-Original-URL to the request it rewrites; that header
// says nothing about how the request arrived.  So the module records, before
// any other module runs, whether the request carried forwarding headers as
// it arrived (kIisArrivalForwardingVariable), and a header that an inbound
// rewrite adds is only counted when it was there on arrival.  A request a
// proxy on this server relays is a request of its own, and arrives with the
// headers that proxy added, so it is still judged relayed.

#ifndef PAGESPEED_IIS_IIS_LOCAL_REQUEST_H_
#define PAGESPEED_IIS_IIS_LOCAL_REQUEST_H_

#include <functional>

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/admin_local_request.h"

namespace net_instaweb {

// Request header names that identify a request relayed by a reverse proxy or
// tunnel: the shared list of admin_local_request.h.  Compared by presence
// only.
inline constexpr const char* const* kIisForwardingHeaders =
    kProxyForwardingHeaders;
inline constexpr int kIisForwardingHeaderCount = kProxyForwardingHeaderCount;

// True when the request has at least one of kIisForwardingHeaders.
// `has_header` answers whether a request header (by name) is present.
bool IisHasForwardingHeaders(const std::function<bool(const char*)>& has_header);

// The forwarding headers an inbound rewrite on this server adds to the
// request it rewrites (a subset of kIisForwardingHeaders).
extern const char* const kIisRewriteAddedHeaders[];
extern const int kIisRewriteAddedHeaderCount;

// The server variable the global GL_PRE_BEGIN_REQUEST notification sets, on
// every request and over whatever is there, to the record below.
inline constexpr char kIisArrivalForwardingVariable[] =
    "X-PAGESPEED-ARRIVAL-FORWARDING";

// The record kept at arrival: whether the request, as the client sent it,
// carried any of kIisForwardingHeaders.
const char* IisArrivalForwardingRecord(bool had_forwarding_headers);

// True when the request counts as relayed by a proxy.
//   has_header:     whether a request header (by name) is present now.
//   arrival_record: the value read back from kIisArrivalForwardingVariable,
//                   empty when it could not be read.
// With a valid record, the request is relayed when it carried forwarding
// headers on arrival, or carries one now that an inbound rewrite does not
// add.  Without one (unreadable or malformed) every forwarding header present
// now counts, as IisHasForwardingHeaders() does.
bool IisRequestIsRelayed(const std::function<bool(const char*)>& has_header,
                         StringPiece arrival_record);

// True when the request counts as local for the admin-style pages.
//   peer_is_loopback:   the client address is a loopback address.
//   remote_ip/local_ip: textual client and server addresses; equal means the
//                       client is the server itself.
//   has_forwarding_headers: see IisRequestIsRelayed().
//   treat_proxied_as_local: the site option TreatProxiedRequestsAsLocal.
bool IisIsLocalRequest(bool peer_is_loopback, StringPiece remote_ip,
                       StringPiece local_ip, bool has_forwarding_headers,
                       bool treat_proxied_as_local);

// Access decision for an admin-style page.
//   local_only:           InfoUrlsLocalOnly (default on).
//   is_local:             IisIsLocalRequest().
//   allowlist_configured: a *Domains allowlist exists for this page.
//   host_on_allowlist:    the request host matches that allowlist.
// A host on a configured allowlist is always allowed.  Otherwise the page is
// served to local requests only, or, with InfoUrlsLocalOnly off, to everyone
// unless an allowlist is configured (in which case the host must match).
bool IisAdminAccessAllowed(bool local_only, bool is_local,
                           bool allowlist_configured, bool host_on_allowlist);

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_LOCAL_REQUEST_H_

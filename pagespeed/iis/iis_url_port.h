// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Builds the absolute URL the IIS port works with for a request: drops the
// port from the authority of HTTP.sys's full URL (which always names one)
// and applies X-Forwarded-Proto under RespectXForwardedProto.  Split out of
// iis_http_module.cpp so it can be unit-tested without IIS.
//
// An IPv6 literal host is bracketed and holds colons of its own
// ("http://[2001:db8::1]:80/"): only a colon after the closing bracket starts
// the port.  Colons in the path, query or fragment are never touched.

#ifndef PAGESPEED_IIS_IIS_URL_PORT_H_
#define PAGESPEED_IIS_IIS_URL_PORT_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// `url` with the ":port" of its authority removed; a URL without a port, or
// without a "scheme://" prefix, is returned unchanged.
GoogleString IisUrlWithoutPort(StringPiece url);

// `full_url` (HTTP.sys's full URL for the request) with its port dropped when
// that port is the default one for the connection's scheme: 80 for http, 443
// for https.  Any other port stays in the URL.
GoogleString IisConnectionUrl(StringPiece full_url, bool connection_is_https,
                              int local_port);

enum class IisForwardedProto {
  kNotApplied,   // Option off, or no (or an empty) header.
  kApplied,      // The scheme of the URL was replaced.
  kUnsupported,  // Option on, but the value is not http or https.
};

// Applies X-Forwarded-Proto to `url` the way the Apache and nginx ports do.
// Nothing happens unless `respect_x_forwarded_proto` (the global
// RespectXForwardedProto option) is on.  A value of http or https, in any
// case, replaces the scheme of `url`; only the scheme changes, the port (if
// any) stays.  Any other value leaves `url` unchanged and returns
// kUnsupported, for the caller to log a warning.
IisForwardedProto IisApplyXForwardedProto(bool respect_x_forwarded_proto,
                                          StringPiece x_forwarded_proto,
                                          GoogleString* url);

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_URL_PORT_H_

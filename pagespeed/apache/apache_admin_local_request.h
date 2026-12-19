// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Whether an Apache admin request can only have been made on the server
// itself (pagespeed/system/admin_local_request.h), from httpd's own request
// record.  Pulled out of instaweb_handler.cc so it is unit-tested without a
// live httpd.

#ifndef PAGESPEED_APACHE_APACHE_ADMIN_LOCAL_REQUEST_H_
#define PAGESPEED_APACHE_APACHE_ADMIN_LOCAL_REQUEST_H_

#include "pagespeed/apache/apache_httpd_includes.h"  // NOLINT

namespace net_instaweb {

// True when `r` can only have been made on the server itself: the
// connection's peer (`c->client_addr`, which mod_remoteip does not rewrite)
// and the request's client address (`r->useragent_addr`, as mod_remoteip and
// the module's self-fetch relabel left it) are both loopback addresses (::1,
// 127.0.0.0/8 or ::ffff:127.x.y.z), and the request carries none of the
// headers a proxy adds when it forwards a request.
bool ApacheAdminRequestIsLocal(const request_rec* r);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_ADMIN_LOCAL_REQUEST_H_

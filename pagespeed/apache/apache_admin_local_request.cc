// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_admin_local_request.h"

#include "apr_network_io.h"  // NOLINT
#include "apr_tables.h"      // NOLINT
#include "pagespeed/system/admin_local_request.h"
#include "pagespeed/system/loopback_route_fetcher.h"

namespace net_instaweb {

namespace {

// ::1, 127.0.0.0/8 and ::ffff:127.x.y.z, judged on the address itself.
bool IsLoopbackSockaddr(const apr_sockaddr_t* addr) {
  return addr != nullptr &&
         LoopbackRouteFetcher::IsLoopbackAddr(
             reinterpret_cast<const struct sockaddr*>(&addr->sa));
}

}  // namespace

bool ApacheAdminRequestIsLocal(const request_rec* r) {
  if (r == nullptr || r->connection == nullptr) {
    return false;
  }
  bool relayed = false;
  for (const char* name : kProxyForwardingHeaders) {
    // apr_table_get compares names without regard to letter case.
    if (r->headers_in != nullptr &&
        apr_table_get(r->headers_in, name) != nullptr) {
      relayed = true;
      break;
    }
  }
  return AdminRequestIsLocal(IsLoopbackSockaddr(r->connection->client_addr),
                             IsLoopbackSockaddr(r->useragent_addr), relayed);
}

}  // namespace net_instaweb

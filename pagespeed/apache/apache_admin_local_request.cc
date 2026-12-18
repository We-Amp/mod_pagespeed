// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_admin_local_request.h"

#include "apr_tables.h"  // NOLINT
#include "pagespeed/system/admin_local_request.h"
#include "pagespeed/system/admin_site.h"

namespace net_instaweb {

namespace {

bool IsLoopbackText(const char* ip) {
  return ip != nullptr && IsLoopbackClientIp(ip);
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
  return AdminRequestIsLocal(IsLoopbackText(r->connection->client_ip),
                             IsLoopbackText(r->useragent_ip), relayed);
}

}  // namespace net_instaweb

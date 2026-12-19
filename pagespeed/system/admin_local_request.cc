// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/admin_local_request.h"

namespace net_instaweb {

bool IsProxyForwardingHeader(StringPiece name) {
  for (const char* header : kProxyForwardingHeaders) {
    if (StringCaseEqual(name, header)) {
      return true;
    }
  }
  return false;
}

bool AdminRequestIsLocal(bool socket_peer_is_loopback,
                         bool settled_address_is_loopback, bool relayed) {
  return socket_peer_is_loopback && settled_address_is_loopback && !relayed;
}

}  // namespace net_instaweb

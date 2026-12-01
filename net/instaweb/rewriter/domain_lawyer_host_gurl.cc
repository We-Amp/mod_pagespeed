// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The default parser: configured domains are used as written.

#include "net/instaweb/rewriter/public/domain_lawyer_host.h"

namespace net_instaweb {

bool CanonicalizeConfiguredDomainHost(GoogleString* normalized_domain,
                                      MessageHandler* handler) {
  return true;
}

}  // namespace net_instaweb

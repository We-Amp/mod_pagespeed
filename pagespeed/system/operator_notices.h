// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The lines a server logs when it reads its configuration, about the settings
// with which an operator overrides the module's defaults: which values are in
// force, and which have no effect.

#ifndef PAGESPEED_SYSTEM_OPERATOR_NOTICES_H_
#define PAGESPEED_SYSTEM_OPERATOR_NOTICES_H_

#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/system/operator_policy.h"

namespace net_instaweb {

// What one site has, its server-wide values merged in.
struct OperatorSettings {
  PurgeFacts::Setting block_purges;
  int ignored_client_directives = kDefaultIgnoredClientDirectives;
  bool enable_cache_purge = false;
  // Touching cache.flush does nothing: purges are recorded in that file.
  bool flush_file_off = false;
  bool public_admin_access = false;
  bool honor_csp = true;
};

struct OperatorNotice {
  // Something the operator may not expect, rather than a value in force.
  bool warning = false;
  GoogleString text;
};

// One notice per distinct value, with the number of sites that have it.
// Nothing for a site with only defaults.
std::vector<OperatorNotice> OperatorNotices(
    const std::vector<OperatorSettings>& sites);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_OPERATOR_NOTICES_H_

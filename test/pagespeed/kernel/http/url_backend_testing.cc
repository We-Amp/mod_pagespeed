// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {

bool UrlBackendIsAda() {
#if defined(PAGESPEED_URL_BACKEND_ADA)
  return true;
#else
  return false;
#endif
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The FetchHttps directive as every fetcher reads it: a comma-separated list
// of whole keywords (case-insensitive, surrounding whitespace ignored), turned
// into flags.  Free of curl and of platform headers so the curl fetcher, the
// nginx native fetcher and the IIS WinHTTP fetcher share one interpretation.

#ifndef PAGESPEED_SYSTEM_HTTPS_FETCH_OPTIONS_H_
#define PAGESPEED_SYSTEM_HTTPS_FETCH_OPTIONS_H_

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class HttpsFetchOptions {
 public:
  enum Flag : uint32 {
    kEnableHttps = 1 << 0,
    kAllowSelfSigned = 1 << 1,
    kAllowUnknownCertificateAuthority = 1 << 2,
    kAllowCertificateNotYetValid = 1 << 3,
  };

  // Parses `directive` into `*options`.  Starts from no flags, so HTTPS is
  // enabled only when the directive says "enable" (a later "disable" turns it
  // off again).  Returns false and fills `*error_message` on an unknown
  // keyword; `*options` is then unspecified.
  static bool Parse(StringPiece directive, uint32* options,
                    GoogleString* error_message);

 private:
  HttpsFetchOptions() = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_HTTPS_FETCH_OPTIONS_H_

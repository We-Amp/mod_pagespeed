// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/https_fetch_options.h"

namespace net_instaweb {

bool HttpsFetchOptions::Parse(StringPiece directive, uint32* options,
                              GoogleString* error_message) {
  *options = 0;
  StringPieceVector keywords;
  SplitStringPieceToVector(directive, ",", &keywords, true);

  for (const StringPiece& keyword : keywords) {
    StringPiece trimmed = keyword;
    TrimWhitespace(&trimmed);

    if (StringCaseEqual(trimmed, "enable")) {
      *options |= kEnableHttps;
    } else if (StringCaseEqual(trimmed, "disable")) {
      *options &= ~kEnableHttps;
    } else if (StringCaseEqual(trimmed, "allow_self_signed")) {
      *options |= kAllowSelfSigned;
    } else if (StringCaseEqual(trimmed,
                               "allow_unknown_certificate_authority")) {
      *options |= kAllowUnknownCertificateAuthority;
    } else if (StringCaseEqual(trimmed, "allow_certificate_not_yet_valid")) {
      *options |= kAllowCertificateNotYetValid;
    } else {
      *error_message =
          StrCat("Invalid HTTPS option keyword: ", trimmed.as_string());
      return false;
    }
  }
  return true;
}

}  // namespace net_instaweb

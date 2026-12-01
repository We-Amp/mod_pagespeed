// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The default parser: a URL has one spelling.

#include "pagespeed/kernel/http/url_spellings.h"

namespace net_instaweb {

bool EveryUrlSpelling(StringPiece url,
                      absl::FunctionRef<bool(StringPiece spelling)> check) {
  return check(url);
}

void ForEachUrlPatternSpelling(StringPiece pattern,
                               absl::FunctionRef<void(StringPiece)> add) {
  add(pattern);
}

}  // namespace net_instaweb

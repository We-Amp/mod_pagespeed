// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_inplace_url_agreement.h"

#include <string>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/system/inplace_url_agreement.h"

namespace net_instaweb {

bool IisInPlaceUrlAgrees(StringPiece iis_path, StringPiece module_path) {
  // Case is folded on the decoded paths, so a letter the module keeps
  // escaped compares like the letter itself.  The module's folded path is
  // handed to the shared comparison with only its percent signs escaped,
  // which the comparison decodes back to exactly that path.  The host takes
  // no part: IIS chose the site, and the module's URL carries the host of
  // the same request.
  GoogleString iis = iis_path.as_string();
  LowerString(&iis);
  GoogleString decoded = GoogleUrl::UnescapeIgnorePlus(module_path);
  LowerString(&decoded);
  GoogleString module;
  module.reserve(decoded.size());
  for (const char c : decoded) {
    if (c == '%') {
      module.append("%25");
    } else {
      module.push_back(c);
    }
  }
  return InPlaceUrlAgrees(iis, "", module, "", false /* merge_slashes */);
}

bool IisInPlaceRequestAgrees(StringPiece iis_path, StringPiece raw_target,
                             StringPiece module_path) {
  return IisInPlaceUrlAgrees(iis_path, module_path) &&
         InPlaceRawPathIsCanonical(raw_target, module_path);
}

bool IisInPlaceHostAgrees(const char* host_header, StringPiece module_host) {
  return host_header != nullptr &&
         InPlaceHostHeaderAgrees(host_header, module_host);
}

bool IisPristineQuery(const wchar_t* value, size_t length,
                      std::wstring* query) {
  query->clear();
  if (value == nullptr || length == 0 || value[0] != kIisPristineQueryPrefix) {
    return false;
  }
  query->assign(value + 1, length - 1);
  return true;
}

bool IisInPlaceRecordUrlKept(StringPiece routed_path, StringPiece routed_query,
                             StringPiece current_path,
                             StringPiece current_query) {
  return !routed_path.empty() && routed_path == current_path &&
         routed_query == current_query;
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// With the ada parser a URL on an internationalized domain is valid and its
// host is reported in ASCII (punycode) form, so a configured domain written in
// Unicode is converted to that form when it is added.  Only the host is
// converted, never the entry as a URL, so nothing in the entry can move the
// host elsewhere.  An entry the conversion refuses (configured_host_ada.h) is
// refused rather than kept in a form no URL host will ever equal.  Entries
// written in ASCII are used as written, exactly as with the default parser.

#include <cstddef>

#include "net/instaweb/rewriter/public/domain_lawyer_host.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/configured_host_ada.h"

namespace net_instaweb {

bool CanonicalizeConfiguredDomainHost(GoogleString* normalized_domain,
                                      MessageHandler* handler) {
  const size_t scheme_end = normalized_domain->find("://");
  if (scheme_end == GoogleString::npos) {
    return true;
  }
  const size_t authority_begin = scheme_end + 3;
  size_t authority_end = normalized_domain->find('/', authority_begin);
  if (authority_end == GoogleString::npos) {
    authority_end = normalized_domain->size();
  }
  const StringPiece authority(normalized_domain->data() + authority_begin,
                              authority_end - authority_begin);
  if (!HasNonAscii(authority)) {
    return true;
  }

  // A port, if any, is kept as written; it must be digits (or a wildcard).
  StringPiece host = authority;
  StringPiece port;
  const size_t colon = authority.rfind(':');
  bool ok = true;
  if (colon != StringPiece::npos) {
    host = authority.substr(0, colon);
    port = authority.substr(colon);
    for (size_t i = 1; i < port.size(); ++i) {
      ok = ok && (IsDecimalDigit(port[i]) || port[i] == '*' || port[i] == '?');
    }
  }
  GoogleString ascii;
  if (!ok || !ConfiguredHostToAscii(host, &ascii)) {
    if (handler != nullptr) {
      handler->Message(kWarning,
                       "Domain %s has a host name that cannot be read as an "
                       "internationalized domain name; it is ignored.  Write "
                       "the host in its ASCII (punycode) form.",
                       normalized_domain->c_str());
    }
    return false;
  }
  GoogleString result(*normalized_domain, 0, authority_begin);
  StrAppend(&result, ascii, port,
            StringPiece(*normalized_domain).substr(authority_end));
  normalized_domain->swap(result);
  return true;
}

}  // namespace net_instaweb

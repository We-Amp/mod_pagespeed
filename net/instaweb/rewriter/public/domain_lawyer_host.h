// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// How DomainLawyer writes the host of a configured domain, so that it compares
// equal to the host GoogleUrl reports for a URL on that domain.  The answer
// depends on the URL parser the build uses
// (--//pagespeed/kernel/http:url_backend):
//  - ada (WHATWG URL Standard, the default) reports such a host in its ASCII
//    (punycode) form, so a configured name written in Unicode is converted to
//    that form when it is added; one that cannot be converted is ignored, and
//    a kWarning message names it (domain_lawyer_host_ada.cc; a domain mapping
//    whose Unicode domain ada refuses as a URL gets the kWarning "Cannot map
//    ...: not a valid domain" from DomainLawyer instead);
//  - googleurl refuses an internationalized host name in a URL, so a
//    configured name is used as written, as it always was.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_DOMAIN_LAWYER_HOST_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_DOMAIN_LAWYER_HOST_H_

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"

namespace net_instaweb {

// normalized_domain is a configured domain as DomainLawyer::NormalizeDomainName
// writes it: "scheme://host[:port]/[path/]", with any wildcard characters of
// the entry still in it.  Rewrites its host in the form URL hosts are compared
// in.  Returns false, and reports a kWarning to handler when it is not null,
// when the entry cannot be used.
bool CanonicalizeConfiguredDomainHost(GoogleString* normalized_domain,
                                      MessageHandler* handler);

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_DOMAIN_LAWYER_HOST_H_

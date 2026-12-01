// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// What a <base> the URL parser refuses means for the page's base URL.  The
// answer depends on the parser the build uses
// (--//pagespeed/kernel/http:url_backend):
//  - googleurl (the default): the <base> is ignored and the document URL
//    stays the base, as it always was;
//  - ada: the parser refuses some URLs a browser accepts (a host longer than
//    it reads, which a browser's host conversion shortens), so a refused
//    <base> may be the one the browser uses: the page's base URL is not
//    known, and nothing is made relative to it.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_REFUSED_BASE_POLICY_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_REFUSED_BASE_POLICY_H_

namespace net_instaweb {

// True when a refused <base> leaves the page's base URL not known.
bool RefusedBaseLeavesBaseUnknown();

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_REFUSED_BASE_POLICY_H_

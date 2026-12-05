// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// The IIS port's reading of the in-place URL agreement
// (pagespeed/system/inplace_url_agreement.h).  IIS routes a request, matches
// its <location> sections and applies request filtering on the decoded path
// HTTP.sys hands it (HTTP_REQUEST::CookedUrl.pAbsPath); the module keys the
// in-place cache on its own parse of the full URL.  In-place optimization
// acts only when the two name the same path.  Free of the IIS headers so the
// decision can be unit-tested on any platform.

#ifndef PAGESPEED_IIS_IIS_INPLACE_URL_AGREEMENT_H_
#define PAGESPEED_IIS_IIS_INPLACE_URL_AGREEMENT_H_

#include <string>

#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// True when IIS and the module read the request's path alike.  `iis_path` is
// the decoded path IIS routes on, as UTF-8, without query.  `module_path` is
// the path of the URL the module parsed, in its canonical percent-encoded
// form and without query.
//
// IIS compares paths without regard to case (its <location> matching, request
// filtering and the file system all do), so ASCII letters are compared
// without regard to case; any other byte must match exactly.  IIS does not
// merge runs of slashes, so neither does the comparison.
bool IisInPlaceUrlAgrees(StringPiece iis_path, StringPiece module_path);

// IisInPlaceUrlAgrees, and the request target as the client sent it
// (`raw_target`, HTTP_REQUEST::pRawUrl: origin or absolute form) already
// spells its path the way the module keys it (InPlaceRawPathIsCanonical).
// A rewrite or proxy rule that forwards the target as sent ({UNENCODED_URL})
// sees the spelling, not IIS's decoded path, so only the one spelling the
// key names is optimized in place.
bool IisInPlaceRequestAgrees(StringPiece iis_path, StringPiece raw_target,
                             StringPiece module_path);

// Whether the request's Host header (`host_header`, null when the request
// has none) names the host of the URL the module keys the request on
// (`module_host`), as InPlaceHostHeaderAgrees reads it.  The site, and any
// application or proxy behind it, answers for the Host header; in-place
// optimization acts only when that is the keyed host.  A request without a
// Host header is left to IIS.
bool IisInPlaceHostAgrees(const char* host_header, StringPiece module_host);

// The server variable X-PRISTINE-QUERY holds the decoded query of the
// request as it arrived behind this prefix ("q", or "q?a=b").
inline constexpr wchar_t kIisPristineQueryPrefix = L'q';

// The query kept in X-PRISTINE-QUERY (`value`, `length` wide characters),
// without its prefix, in *query: false when the prefix is missing (the
// variable was never set by this module).  An empty query reads back empty.
bool IisPristineQuery(const wchar_t* value, size_t length, std::wstring* query);

// Whether a response may be recorded in place: IIS still executes the
// request under the decoded path and query it routed it on (`routed_path`,
// `routed_query`, kept before any module could change the request), byte for
// byte.  A URL Rewrite rule can send a request to another path, or the same
// path with another query, chosen from a request header, a cookie or a
// server variable; that response is not the URL's for every client.  False
// when either path is empty.
bool IisInPlaceRecordUrlKept(StringPiece routed_path, StringPiece routed_query,
                             StringPiece current_path,
                             StringPiece current_query);

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_INPLACE_URL_AGREEMENT_H_

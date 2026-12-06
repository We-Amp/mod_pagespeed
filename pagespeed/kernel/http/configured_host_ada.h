// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The host part of a configured domain or URL pattern, converted to the ASCII
// form the ada URL parser reports for a URL's host.  Linked only into builds
// with --//pagespeed/kernel/http:url_backend=ada (the default).

#ifndef PAGESPEED_KERNEL_HTTP_CONFIGURED_HOST_ADA_H_
#define PAGESPEED_KERNEL_HTTP_CONFIGURED_HOST_ADA_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// host is a host name as configured, without a port; '*' and '?' are
// wildcard characters, allowed in labels written in ASCII.  An ASCII host is
// copied as written.  Otherwise the host is converted with IDNA (each label
// on its own when the host has wildcards) and false is returned, to refuse
// it, when:
//  - it holds a character that is not part of a host name ('@', '#', '\',
//    '%', '/', ':', brackets) or a forbidden code point, before or after
//    the conversion;
//  - a label written in Unicode holds a wildcard character, or converts to
//    one (fullwidth or small asterisk), or to a dot;
//  - it, or a label written in Unicode, converts to a number, so that the
//    host would be read as an address.
bool ConfiguredHostToAscii(StringPiece host, GoogleString* ascii);

// True when text has a byte outside ASCII.
bool HasNonAscii(StringPiece text);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_CONFIGURED_HOST_ADA_H_

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Operator patterns -- Allow and Disallow, cache invalidation and purges,
// LoadFromFile mappings -- are written against URL text.  The two URL parsers
// GoogleUrl can be built with (--//pagespeed/kernel/http:url_backend) write a
// few rare forms differently: a '|' in a path, or an escaped dot inside a path
// segment.  A pattern written for one form must keep matching a URL the other
// parser wrote, so these checks ask about every spelling of the URL.
//
// With the default parser a URL has one spelling, its own text, and these
// functions only ever see that.

#ifndef PAGESPEED_KERNEL_HTTP_URL_SPELLINGS_H_
#define PAGESPEED_KERNEL_HTTP_URL_SPELLINGS_H_

#include "absl/functional/function_ref.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// Calls `check` with url and then with each other spelling of it, stopping at
// the first false.  With ada the other spellings are the googleurl spelling
// of a '|' or an escaped dot in the path, and the Unicode spelling of a host
// ada reports in punycode.  Returns true when every call returned true.  Use it so
// that a refusal for any spelling is a refusal for the URL.
bool EveryUrlSpelling(StringPiece url,
                      absl::FunctionRef<bool(StringPiece spelling)> check);

// As EveryUrlSpelling, for a URL's path alone: the spellings of a '|' or an
// escaped dot in it.
bool EveryUrlPathSpelling(StringPiece path,
                          absl::FunctionRef<bool(StringPiece spelling)> check);

// Calls `add` with an operator's URL pattern and with each other spelling of
// it.  With ada, a pattern written as "scheme://host..." with a host in
// Unicode is also added with that host in the punycode form ada reports, as
// configured domains are; together with the Unicode spelling of a URL (above)
// a pattern then matches the URL whichever way either is written.  A pattern
// in Unicode that gets no punycode form (no scheme, or a host that cannot be
// converted) is reported with a warning.  With the
// default parser the pattern is added once, as written.
void ForEachUrlPatternSpelling(StringPiece pattern,
                               absl::FunctionRef<void(StringPiece)> add);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_URL_SPELLINGS_H_

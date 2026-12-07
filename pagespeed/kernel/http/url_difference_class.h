// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The known difference classes between GoogleUrl's two URL parsers
// (googleurl and ada), decided from the input text alone, never from either
// parser's answer.  This is the classifier of tools/url-corpus/generate.py
// (classify()) in C++: the corpus's `class` column is its output, and
// url_corpus_test checks that the two agree on every corpus row.  The
// differential mode of google_url_fuzz uses it to tell an expected
// difference from a new one.
//
// For tests and fuzzers only.

#ifndef PAGESPEED_KERNEL_HTTP_URL_DIFFERENCE_CLASS_H_
#define PAGESPEED_KERNEL_HTTP_URL_DIFFERENCE_CLASS_H_

#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// The class an input belongs to, as named in tools/url-corpus/README.md, or
// "-" for none.  base is the base the input is resolved against; nullptr
// when the input is parsed on its own.
const char* UrlDifferenceClass(const StringPiece* base, StringPiece input);

// The class the input would have without the long-host class: the class
// of the rest of the input when its host is long.  The differential fuzz
// mode compares a long host as it compares a short one (ada's own 1 KB
// limit is allowed for apart), so it asks for this class instead.
const char* UrlDifferenceClassWithoutLongHost(const StringPiece* base,
                                              StringPiece input);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_URL_DIFFERENCE_CLASS_H_

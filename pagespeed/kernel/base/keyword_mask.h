// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Settings that are "none", "all" or a comma-separated list of known words,
// held as a bit mask: bit i stands for words[i].

#ifndef PAGESPEED_KERNEL_BASE_KEYWORD_MASK_H_
#define PAGESPEED_KERNEL_BASE_KEYWORD_MASK_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

struct KeywordList {
  const char* const* words;
  int size;

  int all() const { return (1 << size) - 1; }
};

// Reads `value` into *mask.  Letter case and white space around a word do not
// matter, and a word may be repeated.  False, with the reason appended to
// *error and *mask untouched, for an unknown or empty word, and for none or
// all next to another word.
bool ParseKeywordMask(StringPiece value, const KeywordList& list, int* mask,
                      GoogleString* error);

// "none", "all", or the words in the list's own order.
GoogleString KeywordMaskToString(int mask, const KeywordList& list);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_BASE_KEYWORD_MASK_H_

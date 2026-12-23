// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/base/keyword_mask.h"

namespace net_instaweb {

namespace {

const char kNone[] = "none";
const char kAll[] = "all";

GoogleString LegalValues(const KeywordList& list) {
  GoogleString legal = StrCat(kNone, ", ", kAll, ", or a list of ");
  for (int i = 0; i < list.size; ++i) {
    StrAppend(&legal, i == 0 ? "" : ",", list.words[i]);
  }
  return legal;
}

}  // namespace

bool ParseKeywordMask(StringPiece value, const KeywordList& list, int* mask,
                      GoogleString* error) {
  StringPieceVector words;
  SplitStringPieceToVector(value, ",", &words, false /* keep empty ones */);
  int parsed = 0;
  for (StringPiece word : words) {
    TrimWhitespace(&word);
    const bool none = StringCaseEqual(word, kNone);
    if (none || StringCaseEqual(word, kAll)) {
      if (words.size() != 1) {
        StrAppend(error, "'", word, "' cannot be combined with other words.");
        return false;
      }
      *mask = none ? 0 : list.all();
      return true;
    }
    int bit = 0;
    for (int i = 0; i < list.size; ++i) {
      if (StringCaseEqual(word, list.words[i])) {
        bit = 1 << i;
      }
    }
    if (bit == 0) {
      StrAppend(error, "Unknown word '", word, "'; use ", LegalValues(list),
                ".");
      return false;
    }
    parsed |= bit;
  }
  if (parsed == 0) {
    StrAppend(error, "The value is empty; use ", LegalValues(list), ".");
    return false;
  }
  *mask = parsed;
  return true;
}

GoogleString KeywordMaskToString(int mask, const KeywordList& list) {
  if (mask == 0) {
    return kNone;
  }
  if (mask == list.all()) {
    return kAll;
  }
  GoogleString out;
  for (int i = 0; i < list.size; ++i) {
    if ((mask & (1 << i)) != 0) {
      StrAppend(&out, out.empty() ? "" : ",", list.words[i]);
    }
  }
  return out;
}

}  // namespace net_instaweb

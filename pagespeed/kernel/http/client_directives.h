// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// What a client asks of a cache in its Cache-Control and Pragma request
// headers, and which of those wishes the operator's IgnoreClientDirectives
// setting leaves standing.  No web-server types and no options here, so every
// port shares one decision.
//
// Cookies and Authorization are not directives: nothing here looks at them,
// and no value of the setting changes how they are treated.

#ifndef PAGESPEED_KERNEL_HTTP_CLIENT_DIRECTIVES_H_
#define PAGESPEED_KERNEL_HTTP_CLIENT_DIRECTIVES_H_

#include "pagespeed/kernel/base/keyword_mask.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// The words of IgnoreClientDirectives: a set bit means "ignored".
enum ClientDirectiveBit {
  kIgnoreReloadHtml = 1 << 0,
  kIgnoreReloadFiles = 1 << 1,
  kIgnoreNoTransform = 1 << 2,
};

// A reload of a file is answered from the cache; everything else a client
// asks for is honoured.
inline constexpr int kDefaultIgnoredClientDirectives = kIgnoreReloadFiles;

const KeywordList& ClientDirectiveKeywords();

struct ClientDirectiveFacts {
  // The request's Cache-Control and Pragma values, joined with ", " when
  // there are several lines.  An absent header is an empty value.
  StringPiece cache_control;
  StringPiece pragma;
  // The stored response is a page rather than a file.
  bool is_html = false;
};

struct ClientDirectiveVerdict {
  // The client asked for a fresh copy (no-cache, max-age=0, or Pragma:
  // no-cache without a Cache-Control) and gets one.
  bool reload = false;
  // It asked for a fresh copy, or limited the age of the answer (max-age,
  // min-fresh), and the setting says to ignore that.
  bool reload_ignored = false;
  // The client asked for an untransformed response and gets one.
  bool no_transform = false;
  bool no_transform_ignored = false;
  // The response to this request may not be stored.  Never ignored.
  bool no_store = false;
};

// `ignored` is a mask of ClientDirectiveBit.
ClientDirectiveVerdict DecideClientDirectives(const ClientDirectiveFacts& facts,
                                              int ignored);

// Whether these headers ask for a fresh copy, whatever the setting says.
bool ClientAsksForReload(StringPiece cache_control, StringPiece pragma);

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTTP_CLIENT_DIRECTIVES_H_

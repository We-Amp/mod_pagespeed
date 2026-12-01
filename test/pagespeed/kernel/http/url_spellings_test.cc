// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The spellings operator patterns and URLs are compared in, on the URL parser
// this build uses (url_spellings.h).

#include "pagespeed/kernel/http/url_spellings.h"

#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {
namespace {

std::vector<GoogleString> PatternSpellings(StringPiece pattern) {
  std::vector<GoogleString> out;
  ForEachUrlPatternSpelling(pattern, [&out](StringPiece spelling) {
    out.push_back(spelling.as_string());
  });
  return out;
}

std::vector<GoogleString> UrlSpellings(StringPiece url) {
  std::vector<GoogleString> out;
  EveryUrlSpelling(url, [&out](StringPiece spelling) {
    out.push_back(spelling.as_string());
    return true;
  });
  return out;
}

TEST(UrlSpellingsTest, PatternHosts) {
  using V = std::vector<GoogleString>;
  const GoogleString unicode =
      "http://b\xc3\xbc"
      "cher.de/*";
  EXPECT_EQ(UrlBackendIsAda() ? V({unicode, "http://xn--bcher-kva.de/*"})
                              : V({unicode}),
            PatternSpellings(unicode));
  // '?' is a wildcard in a pattern: the Unicode label holding it is not
  // converted, and nothing before the '?' is taken for the host.
  const GoogleString wildcard = "http://b\xc3\xbc?her.de/*";
  EXPECT_EQ(V({wildcard}), PatternSpellings(wildcard));
  const GoogleString port =
      "http://b\xc3\xbc"
      "cher.de:8080/a?b";
  EXPECT_EQ(UrlBackendIsAda() ? V({port, "http://xn--bcher-kva.de:8080/a?b"})
                              : V({port}),
            PatternSpellings(port));
  // Unicode in the path only, or no scheme: kept as written.
  EXPECT_EQ(V({"http://a.de/b\xc3\xbc"}),
            PatternSpellings("http://a.de/b\xc3\xbc"));
  EXPECT_EQ(V({"*b\xc3\xbc"
               "cher*"}),
            PatternSpellings("*b\xc3\xbc"
                             "cher*"));
  EXPECT_EQ(V({"*.example.com/*"}), PatternSpellings("*.example.com/*"));
}

TEST(UrlSpellingsTest, UrlHostsAndPaths) {
  using V = std::vector<GoogleString>;
  EXPECT_EQ(V({"http://a.de/x"}), UrlSpellings("http://a.de/x"));
  EXPECT_EQ(UrlBackendIsAda() ? V({"http://xn--bcher-kva.de/x",
                                   "http://b\xc3\xbc"
                                   "cher.de/x"})
                              : V({"http://xn--bcher-kva.de/x"}),
            UrlSpellings("http://xn--bcher-kva.de/x"));
  EXPECT_EQ(UrlBackendIsAda() ? V({"http://a.de/a|b", "http://a.de/a%7Cb"})
                              : V({"http://a.de/a|b"}),
            UrlSpellings("http://a.de/a|b"));
  // A host longer than a host name can be is not converted.
  const GoogleString long_host =
      StrCat("http://xn--bcher-kva.", GoogleString(260, 'a'), ".de/x");
  EXPECT_EQ(V({long_host}), UrlSpellings(long_host));
}

}  // namespace
}  // namespace net_instaweb

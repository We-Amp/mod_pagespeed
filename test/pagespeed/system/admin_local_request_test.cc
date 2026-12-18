// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// An admin request counts as made on the server itself only when the
// connection's own peer and the address the web server settled on are both
// loopback and the request was not relayed.

#include "pagespeed/system/admin_local_request.h"

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

TEST(AdminRequestIsLocalTest, OnlyLoopbackOnBothAddressesAndNotRelayedIsLocal) {
  for (int peer = 0; peer < 2; ++peer) {
    for (int settled = 0; settled < 2; ++settled) {
      for (int relayed = 0; relayed < 2; ++relayed) {
        const bool expected = peer == 1 && settled == 1 && relayed == 0;
        EXPECT_EQ(expected,
                  AdminRequestIsLocal(peer == 1, settled == 1, relayed == 1))
            << "peer=" << peer << " settled=" << settled
            << " relayed=" << relayed;
      }
    }
  }
}

TEST(ProxyForwardingHeadersTest, HoldsTwentyFiveNames) {
  EXPECT_EQ(25, kProxyForwardingHeaderCount);
}

TEST(ProxyForwardingHeadersTest, EachNameMakesARequestRelayed) {
  for (const char* name : kProxyForwardingHeaders) {
    EXPECT_TRUE(IsProxyForwardingHeader(name)) << name;
    EXPECT_FALSE(AdminRequestIsLocal(true, true, IsProxyForwardingHeader(name)))
        << name;
  }
}

TEST(ProxyForwardingHeadersTest, MatchingIgnoresLetterCase) {
  for (const char* name : kProxyForwardingHeaders) {
    GoogleString lower(name);
    LowerString(&lower);
    GoogleString upper(name);
    UpperString(&upper);
    EXPECT_TRUE(IsProxyForwardingHeader(lower)) << lower;
    EXPECT_TRUE(IsProxyForwardingHeader(upper)) << upper;
  }
}

TEST(ProxyForwardingHeadersTest, OtherHeadersDoNotMakeARequestRelayed) {
  for (const char* name :
       {"Host", "User-Agent", "X-Requested-With", "X-Forwarded", "Forward",
        "X-Forwarded-For-Extra", "Origin", ""}) {
    EXPECT_FALSE(IsProxyForwardingHeader(name)) << name;
  }
}

}  // namespace
}  // namespace net_instaweb

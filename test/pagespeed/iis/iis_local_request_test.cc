// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/iis/iis_local_request.h"

#include <set>
#include <string>

#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Direct requests: no forwarding headers.
TEST(IisLocalRequestTest, DirectLoopbackIsLocalUnderBothOptionValues) {
  EXPECT_TRUE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5", false, false));
  EXPECT_TRUE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5", false, true));
  EXPECT_TRUE(IisIsLocalRequest(true, "::1", "::1", false, false));
}

TEST(IisLocalRequestTest, DirectRequestFromServerAddressIsLocal) {
  EXPECT_TRUE(IisIsLocalRequest(false, "10.0.0.5", "10.0.0.5", false, false));
  EXPECT_TRUE(IisIsLocalRequest(false, "10.0.0.5", "10.0.0.5", false, true));
}

TEST(IisLocalRequestTest, DirectRemoteRequestIsNotLocal) {
  EXPECT_FALSE(IisIsLocalRequest(false, "203.0.113.9", "10.0.0.5", false, false));
  EXPECT_FALSE(IisIsLocalRequest(false, "203.0.113.9", "10.0.0.5", false, true));
}

TEST(IisLocalRequestTest, UnknownAddressesAreNotLocal) {
  EXPECT_FALSE(IisIsLocalRequest(false, "", "", false, false));
  EXPECT_FALSE(IisIsLocalRequest(false, "", "", false, true));
}

// Requests relayed by a proxy on the same server.
TEST(IisLocalRequestTest, ProxiedLoopbackIsNotLocalByDefault) {
  EXPECT_FALSE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5", true, false));
  EXPECT_FALSE(IisIsLocalRequest(true, "::1", "::1", true, false));
}

TEST(IisLocalRequestTest, ProxiedServerAddressIsNotLocalByDefault) {
  EXPECT_FALSE(IisIsLocalRequest(false, "10.0.0.5", "10.0.0.5", true, false));
}

TEST(IisLocalRequestTest, ProxiedLoopbackIsLocalWhenOperatorOptsIn) {
  EXPECT_TRUE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5", true, true));
  EXPECT_TRUE(IisIsLocalRequest(false, "10.0.0.5", "10.0.0.5", true, true));
}

TEST(IisLocalRequestTest, OptInNeverMakesARemotePeerLocal) {
  EXPECT_FALSE(IisIsLocalRequest(false, "203.0.113.9", "10.0.0.5", true, true));
}

// Forwarding header detection.
bool HasAnyOf(const std::set<std::string>& present) {
  return IisHasForwardingHeaders(
      [&present](const char* name) { return present.count(name) > 0; });
}

TEST(IisLocalRequestTest, NoForwardingHeaders) {
  EXPECT_FALSE(HasAnyOf({}));
  EXPECT_FALSE(HasAnyOf({"User-Agent", "Accept", "Host"}));
}

TEST(IisLocalRequestTest, EachForwardingHeaderIsDetected) {
  for (int i = 0; i < kIisForwardingHeaderCount; ++i) {
    EXPECT_TRUE(HasAnyOf({kIisForwardingHeaders[i]})) << kIisForwardingHeaders[i];
  }
}

TEST(IisLocalRequestTest, CommonProxyHeadersAreCovered) {
  EXPECT_TRUE(HasAnyOf({"X-Forwarded-For"}));
  EXPECT_TRUE(HasAnyOf({"Forwarded"}));
  EXPECT_TRUE(HasAnyOf({"X-ARR-ClientIP"}));
  EXPECT_TRUE(HasAnyOf({"X-Real-IP"}));
  EXPECT_TRUE(HasAnyOf({"X-Original-URL"}));
  EXPECT_TRUE(HasAnyOf({"X-Forwarded-Port"}));
  EXPECT_TRUE(HasAnyOf({"CF-Ray"}));
}

// Relayed or not: judged on the headers the client sent, recorded on arrival.
bool Relayed(const std::set<std::string>& present_now, StringPiece record) {
  return IisRequestIsRelayed(
      [&present_now](const char* name) { return present_now.count(name) > 0; },
      record);
}

const char* Direct() { return IisArrivalForwardingRecord(false); }
const char* Forwarded() { return IisArrivalForwardingRecord(true); }

TEST(IisRelayedRequestTest, RecordsAreDistinct) {
  EXPECT_STRNE(Direct(), Forwarded());
}

TEST(IisRelayedRequestTest, ArrivalRecordMatchesTheHeadersSent) {
  EXPECT_STREQ(Direct(), IisArrivalForwardingRecord(HasAnyOf({"Host"})));
  EXPECT_STREQ(Forwarded(),
               IisArrivalForwardingRecord(HasAnyOf({"X-Original-URL"})));
}

TEST(IisRelayedRequestTest, RewriteAddedHeadersAreForwardingHeaders) {
  for (int i = 0; i < kIisRewriteAddedHeaderCount; ++i) {
    EXPECT_TRUE(HasAnyOf({kIisRewriteAddedHeaders[i]}))
        << kIisRewriteAddedHeaders[i];
  }
}

// A local client's request that an inbound URL Rewrite rule rewrote: the
// rewrite added X-Original-URL, which the client did not send.
TEST(IisRelayedRequestTest, InboundRewriteOfADirectRequestIsNotRelayed) {
  EXPECT_FALSE(Relayed({"X-Original-URL"}, Direct()));
  EXPECT_FALSE(Relayed({"X-Rewrite-URL"}, Direct()));
  EXPECT_TRUE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5",
                                Relayed({"X-Original-URL"}, Direct()), false));
  EXPECT_TRUE(IisIsLocalRequest(false, "10.0.0.5", "10.0.0.5",
                                Relayed({"X-Original-URL"}, Direct()), false));
}

// A request a proxy on this server relayed arrives with the proxy's headers
// (X-Original-URL from the proxy's own rewrite included): still relayed,
// whatever an inbound rewrite here adds afterwards.
TEST(IisRelayedRequestTest, SameServerProxiedRequestIsStillRelayed) {
  EXPECT_TRUE(Relayed({"X-Forwarded-For", "X-ARR-LOG-ID", "X-Original-URL"},
                      Forwarded()));
  EXPECT_TRUE(Relayed({"X-Original-URL"}, Forwarded()));
  EXPECT_FALSE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5",
                                 Relayed({"X-Original-URL"}, Forwarded()),
                                 false));
}

// The record only ever discounts a header an inbound rewrite adds: any other
// forwarding header present now counts, even when the record says the
// request arrived without one.
TEST(IisRelayedRequestTest, OtherForwardingHeadersCountWhateverTheRecord) {
  EXPECT_TRUE(Relayed({"X-Forwarded-For"}, Direct()));
  EXPECT_TRUE(Relayed({"X-ARR-ClientIP", "X-Original-URL"}, Direct()));
  for (int i = 0; i < kIisForwardingHeaderCount; ++i) {
    const std::string name = kIisForwardingHeaders[i];
    bool rewrite_added = false;
    for (int j = 0; j < kIisRewriteAddedHeaderCount; ++j) {
      rewrite_added |= name == kIisRewriteAddedHeaders[j];
    }
    EXPECT_EQ(!rewrite_added, Relayed({name}, Direct())) << name;
    EXPECT_TRUE(Relayed({name}, Forwarded())) << name;
  }
}

// A client that sends X-Original-URL itself: recorded on arrival, so the
// request is judged relayed exactly as before.
TEST(IisRelayedRequestTest, ClientSentRewriteHeaderStillCounts) {
  const char* record = IisArrivalForwardingRecord(HasAnyOf({"X-Original-URL"}));
  EXPECT_TRUE(Relayed({"X-Original-URL"}, record));
  EXPECT_FALSE(IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5",
                                 Relayed({"X-Original-URL"}, record), false));
}

// Without a readable record, every forwarding header present now counts,
// as before the record existed.
TEST(IisRelayedRequestTest, MissingOrMalformedRecordCountsEveryHeader) {
  for (StringPiece record : {StringPiece(""), StringPiece("a"),
                             StringPiece("a00"), StringPiece("A0"),
                             StringPiece("0"), StringPiece("a2")}) {
    EXPECT_TRUE(Relayed({"X-Original-URL"}, record)) << record;
    EXPECT_TRUE(Relayed({"X-Rewrite-URL"}, record)) << record;
    EXPECT_TRUE(Relayed({"X-Forwarded-For"}, record)) << record;
    EXPECT_FALSE(Relayed({"Host"}, record)) << record;
  }
}

TEST(IisRelayedRequestTest, NoHeadersIsNotRelayed) {
  EXPECT_FALSE(Relayed({}, Direct()));
  EXPECT_FALSE(Relayed({}, ""));
  EXPECT_TRUE(Relayed({}, Forwarded()));
}

// A remote client is never local, whatever it sends.
TEST(IisRelayedRequestTest, RemotePeerIsNeverLocal) {
  for (bool relayed : {false, true}) {
    for (bool opt_in : {false, true}) {
      EXPECT_FALSE(IisIsLocalRequest(false, "203.0.113.9", "10.0.0.5",
                                     relayed, opt_in));
    }
  }
}

// Access decision.
TEST(IisAdminAccessTest, LocalOnlyServesLocalRequestsOnly) {
  EXPECT_TRUE(IisAdminAccessAllowed(true, true, false, false));
  EXPECT_FALSE(IisAdminAccessAllowed(true, false, false, false));
}

TEST(IisAdminAccessTest, HostOnAllowlistIsServedWhateverTheClient) {
  EXPECT_TRUE(IisAdminAccessAllowed(true, false, true, true));
  EXPECT_TRUE(IisAdminAccessAllowed(true, true, true, true));
  EXPECT_TRUE(IisAdminAccessAllowed(false, false, true, true));
}

TEST(IisAdminAccessTest, HostOffAllowlistFallsBackToTheLocalRule) {
  EXPECT_FALSE(IisAdminAccessAllowed(true, false, true, false));
  EXPECT_TRUE(IisAdminAccessAllowed(true, true, true, false));
}

TEST(IisAdminAccessTest, LocalOnlyOffServesEveryoneUnlessAllowlisted) {
  EXPECT_TRUE(IisAdminAccessAllowed(false, false, false, false));
  EXPECT_FALSE(IisAdminAccessAllowed(false, false, true, false));
}

// The combination operators rely on: a proxied request is served only when
// its host is on the allowlist.
TEST(IisAdminAccessTest, ProxiedRequestNeedsAnAllowlistedHost) {
  const bool proxied_is_local =
      IisIsLocalRequest(true, "127.0.0.1", "10.0.0.5", true, false);
  EXPECT_FALSE(IisAdminAccessAllowed(true, proxied_is_local, false, false));
  EXPECT_FALSE(IisAdminAccessAllowed(true, proxied_is_local, true, false));
  EXPECT_TRUE(IisAdminAccessAllowed(true, proxied_is_local, true, true));
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/webbotauth/authority.h"

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

GoogleString Normalized(StringPiece raw) {
  GoogleString out;
  EXPECT_TRUE(NormalizeAuthority(raw, &out)) << raw;
  return out;
}

bool Rejected(StringPiece raw) {
  GoogleString out;
  return !NormalizeAuthority(raw, &out);
}

TEST(NormalizeAuthorityTest, PlainHost) {
  EXPECT_EQ("example.com", Normalized("example.com"));
  EXPECT_EQ("localhost", Normalized("localhost"));
  EXPECT_EQ("192.0.2.1", Normalized("192.0.2.1"));
}

TEST(NormalizeAuthorityTest, HostIsLowerCased) {
  EXPECT_EQ("example.com", Normalized("Example.COM"));
  EXPECT_EQ("example.com:8443", Normalized("EXAMPLE.com:8443"));
}

TEST(NormalizeAuthorityTest, NonDefaultPortIsKept) {
  EXPECT_EQ("example.com:8443", Normalized("example.com:8443"));
  EXPECT_EQ("example.com:8080", Normalized("example.com:8080"));
  EXPECT_EQ("example.com:0", Normalized("example.com:0"));
  EXPECT_EQ("example.com:65535", Normalized("example.com:65535"));
  // Kept as sent: no rule strips leading zeros.
  EXPECT_EQ("example.com:08443", Normalized("example.com:08443"));
}

TEST(NormalizeAuthorityTest, DefaultPortsAndEmptyPortAreDropped) {
  EXPECT_EQ("example.com", Normalized("example.com:80"));
  EXPECT_EQ("example.com", Normalized("example.com:443"));
  EXPECT_EQ("example.com", Normalized("example.com:"));
  EXPECT_EQ("example.com", Normalized("example.com:0443"));
}

TEST(NormalizeAuthorityTest, TrailingDotIsKept) {
  EXPECT_EQ("example.com.", Normalized("example.com."));
  EXPECT_EQ("example.com.:8443", Normalized("Example.com.:8443"));
  EXPECT_EQ("example.com.", Normalized("example.com.:443"));
}

TEST(NormalizeAuthorityTest, IpLiteralKeepsItsBrackets) {
  EXPECT_EQ("[::1]", Normalized("[::1]"));
  EXPECT_EQ("[::1]", Normalized("[::1]:80"));
  EXPECT_EQ("[2001:db8::a]:8443", Normalized("[2001:DB8::A]:8443"));
  EXPECT_EQ("[::ffff:192.0.2.1]", Normalized("[::ffff:192.0.2.1]"));
}

TEST(NormalizeAuthorityTest, PercentEncodedRegName) {
  EXPECT_EQ("ex%2dample.com", Normalized("ex%2Dample.com"));
  EXPECT_TRUE(Rejected("ex%2gample.com"));
  EXPECT_TRUE(Rejected("example.com%"));
}

TEST(NormalizeAuthorityTest, Rejects) {
  EXPECT_TRUE(Rejected(""));
  EXPECT_TRUE(Rejected(":8443"));
  EXPECT_TRUE(Rejected("user@example.com"));
  EXPECT_TRUE(Rejected("user:pass@example.com"));
  EXPECT_TRUE(Rejected("example.com:65536"));
  EXPECT_TRUE(Rejected("example.com:123456"));
  EXPECT_TRUE(Rejected("example.com:84a3"));
  EXPECT_TRUE(Rejected("example.com:80:80"));
  EXPECT_TRUE(Rejected("example.com/path"));
  EXPECT_TRUE(Rejected("example.com?q"));
  EXPECT_TRUE(Rejected("exa mple.com"));
  EXPECT_TRUE(Rejected("example.com\r\n"));
  EXPECT_TRUE(Rejected(StringPiece("exa\0mple.com", 12)));
  EXPECT_TRUE(Rejected("[::1"));
  EXPECT_TRUE(Rejected("[]"));
  EXPECT_TRUE(Rejected("[::g]"));
  EXPECT_TRUE(Rejected("[::1]8443"));
  EXPECT_TRUE(Rejected("[::1]:x"));
}

// The request target as sent, split the same way on every port that receives
// the target raw.
TEST(SplitRequestTargetTest, RawAuthorityAndWirePath) {
  // Absolute-form: the target's authority, port kept, user information
  // dropped, over any Host line.
  EXPECT_EQ(
      "Example.com:8443",
      RawRequestAuthority("http://u:p@Example.com:8443/a?b", "other.example"));
  StringPiece authority;
  StringPiece wire_path;
  EXPECT_TRUE(SplitRequestTarget("http://u:p@Example.com:8443/a?b", &authority,
                                 &wire_path));
  EXPECT_EQ("Example.com:8443", authority);
  EXPECT_EQ("/a?b", wire_path);
  EXPECT_EQ("[::1]:80", RawRequestAuthority("https://[::1]:80?q", ""));
  EXPECT_TRUE(SplitRequestTarget("https://[::1]:80?q", &authority, &wire_path));
  EXPECT_EQ("?q", wire_path);
  EXPECT_TRUE(SplitRequestTarget("http://example.com", &authority, &wire_path));
  EXPECT_EQ("", wire_path);
  // Origin-form and asterisk-form: the Host line as sent, port included.
  EXPECT_EQ("example.com:8080", RawRequestAuthority("/x", "example.com:8080"));
  EXPECT_FALSE(SplitRequestTarget("/x//y?z", &authority, &wire_path));
  EXPECT_EQ("", authority);
  EXPECT_EQ("/x//y?z", wire_path);
  EXPECT_EQ("example.com", RawRequestAuthority("*", "example.com"));
  // A path that only looks like a scheme is not absolute-form.
  EXPECT_FALSE(SplitRequestTarget("/http://a/b", &authority, &wire_path));
  EXPECT_EQ("/http://a/b", wire_path);
  EXPECT_EQ("h", RawRequestAuthority("/http://a/b", "h"));
  // No authority at all.
  EXPECT_EQ("", RawRequestAuthority("/x", StringPiece()));
}

GoogleString Claimed(StringPiece value) {
  GoogleString host;
  EXPECT_TRUE(ClaimedSignatureAgentHost(value, &host)) << value;
  return host;
}

bool NoClaimedHost(StringPiece value) {
  GoogleString host;
  return !ClaimedSignatureAgentHost(value, &host);
}

TEST(ClaimedSignatureAgentHostTest, TheHostOfTheFirstString) {
  EXPECT_EQ("agent.example", Claimed("\"https://Agent.Example/.well-known/"
                                     "http-message-signatures-directory\""));
  EXPECT_EQ("agent.example", Claimed("\"https://agent.example:8443/d\""));
  EXPECT_EQ("agent.example", Claimed("\"http://agent.example.\""));
  // A dictionary member's string.
  EXPECT_EQ("agent.example", Claimed("sig1=\"https://agent.example/d\""));
  // No quotes: the value itself, with or without a scheme.
  EXPECT_EQ("agent.example", Claimed(" https://AGENT.example/d "));
  EXPECT_EQ("agent.example", Claimed("agent.example"));
}

TEST(ClaimedSignatureAgentHostTest, NothingCountableIsNoHost) {
  EXPECT_TRUE(NoClaimedHost(""));
  EXPECT_TRUE(NoClaimedHost("\"\""));
  EXPECT_TRUE(NoClaimedHost("\"https://agent.example"));  // unterminated
  EXPECT_TRUE(NoClaimedHost("\"https://user@agent.example/\""));
  EXPECT_TRUE(NoClaimedHost("\"https://[2001:db8::1]/\""));
  EXPECT_TRUE(NoClaimedHost("\"https://agent_x.example/\""));
  EXPECT_TRUE(NoClaimedHost("\"https://agent<b>.example/\""));
  EXPECT_TRUE(NoClaimedHost(StrCat(
      "\"https://", GoogleString(kMaxClaimedHostLength + 1, 'a'), "/\"")));
  EXPECT_EQ(GoogleString(kMaxClaimedHostLength, 'a'),
            Claimed(GoogleString(kMaxClaimedHostLength, 'a')));
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

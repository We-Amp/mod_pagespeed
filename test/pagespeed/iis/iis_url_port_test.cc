// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/iis/iis_url_port.h"

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

TEST(IisUrlPortTest, NameAndIpv4HostsLoseThePort) {
  EXPECT_EQ("http://localhost/a.html",
            IisUrlWithoutPort("http://localhost:80/a.html"));
  EXPECT_EQ("https://example.com/",
            IisUrlWithoutPort("https://example.com:443/"));
  EXPECT_EQ("http://10.0.0.5/x?y=1",
            IisUrlWithoutPort("http://10.0.0.5:80/x?y=1"));
}

// A bracketed IPv6 host keeps its own colons; only the port goes.
TEST(IisUrlPortTest, Ipv6HostsKeepTheirAddress) {
  EXPECT_EQ("http://[::1]/", IisUrlWithoutPort("http://[::1]:80/"));
  EXPECT_EQ(
      "http://[::1]/pagespeed_admin/rule_packs?json=1",
      IisUrlWithoutPort("http://[::1]:80/pagespeed_admin/rule_packs?json=1"));
  EXPECT_EQ("https://[2001:db8::1]/a.css",
            IisUrlWithoutPort("https://[2001:db8::1]:443/a.css"));
  EXPECT_EQ("http://[fd00:6c61:62::9]/oc/a.html",
            IisUrlWithoutPort("http://[fd00:6c61:62::9]:80/oc/a.html"));
  EXPECT_EQ("http://[::ffff:10.0.0.5]/",
            IisUrlWithoutPort("http://[::ffff:10.0.0.5]:80/"));
}

TEST(IisUrlPortTest, TheResultIsAValidUrlNamingTheSameHost) {
  for (const char* in : {"http://[::1]:80/", "http://[2001:db8::1]:80/p",
                         "http://[fe80::1]:80/q?r=s:t"}) {
    GoogleUrl before(in);
    GoogleUrl after(IisUrlWithoutPort(in));
    ASSERT_TRUE(before.IsWebValid()) << in;
    EXPECT_TRUE(after.IsWebValid()) << in;
    EXPECT_EQ(before.Host(), after.Host()) << in;
    EXPECT_EQ(before.PathAndLeaf(), after.PathAndLeaf()) << in;
  }
}

TEST(IisUrlPortTest, UrlsWithoutAPortAreUnchanged) {
  EXPECT_EQ("http://localhost/a.html",
            IisUrlWithoutPort("http://localhost/a.html"));
  EXPECT_EQ("http://[::1]/a.html", IisUrlWithoutPort("http://[::1]/a.html"));
  EXPECT_EQ("http://[2001:db8::1]", IisUrlWithoutPort("http://[2001:db8::1]"));
  EXPECT_EQ("not a url", IisUrlWithoutPort("not a url"));
}

TEST(IisUrlPortTest, ColonsAfterTheAuthorityAreLeftAlone) {
  EXPECT_EQ("http://host/a:b?c=d:e#f:g",
            IisUrlWithoutPort("http://host:80/a:b?c=d:e#f:g"));
  EXPECT_EQ("http://host/a:b", IisUrlWithoutPort("http://host/a:b"));
  EXPECT_EQ("http://[::1]/a:b", IisUrlWithoutPort("http://[::1]:80/a:b"));
  EXPECT_EQ("http://host?q=1:2", IisUrlWithoutPort("http://host:8080?q=1:2"));
}

TEST(IisUrlPortTest, UserinfoIsNotTakenForTheHost) {
  EXPECT_EQ("http://u:p@host/", IisUrlWithoutPort("http://u:p@host:80/"));
  EXPECT_EQ("http://u:p@[::1]/", IisUrlWithoutPort("http://u:p@[::1]:80/"));
}

// A zone id is a "%25" escape inside the brackets. The URL parser does not
// accept zone ids at all, so the port removal must neither invent nor lose
// validity: the result is valid exactly when the input was.
TEST(IisUrlPortTest, ZoneIdHostsKeepTheirZone) {
  EXPECT_EQ("http://[fe80::1%25eth0]/",
            IisUrlWithoutPort("http://[fe80::1%25eth0]:80/"));
  GoogleUrl before("http://[fe80::1%25eth0]:80/");
  GoogleUrl after(IisUrlWithoutPort("http://[fe80::1%25eth0]:80/"));
  EXPECT_EQ(before.IsWebValid(), after.IsWebValid());
}

// An empty port ("host:") is the default port; the colon goes with it.
TEST(IisUrlPortTest, EmptyPortLosesTheColon) {
  EXPECT_EQ("http://host/x", IisUrlWithoutPort("http://host:/x"));
  EXPECT_EQ("http://[::1]/x", IisUrlWithoutPort("http://[::1]:/x"));
  EXPECT_TRUE(GoogleUrl(IisUrlWithoutPort("http://host:/x")).IsWebValid());
  EXPECT_TRUE(GoogleUrl(IisUrlWithoutPort("http://[::1]:/x")).IsWebValid());
}

TEST(IisUrlPortTest, EmptyAuthorityIsLeftUnchanged) {
  EXPECT_EQ("http:///x", IisUrlWithoutPort("http:///x"));
  EXPECT_EQ("http://", IisUrlWithoutPort("http://"));
  EXPECT_EQ("http://?q=1:2", IisUrlWithoutPort("http://?q=1:2"));
}

TEST(IisUrlPortTest, AnUnclosedBracketIsLeftUnchanged) {
  EXPECT_EQ("http://[::1:80/", IisUrlWithoutPort("http://[::1:80/"));
  // Whatever comes back must not be accepted as a valid URL either.
  EXPECT_FALSE(GoogleUrl(IisUrlWithoutPort("http://[::1:80/")).IsWebValid());
}

// The port goes only when it is the default one for the connection's scheme.
TEST(IisUrlPortTest, ConnectionUrlDropsOnlyTheDefaultPort) {
  EXPECT_EQ("http://host/a", IisConnectionUrl("http://host:80/a", false, 80));
  EXPECT_EQ("https://host/a",
            IisConnectionUrl("https://host:443/a", true, 443));
  EXPECT_EQ("http://host:8080/a",
            IisConnectionUrl("http://host:8080/a", false, 8080));
  EXPECT_EQ("https://host:8443/a",
            IisConnectionUrl("https://host:8443/a", true, 8443));
  // 443 on a plain connection and 80 on a TLS one are not default ports.
  EXPECT_EQ("http://host:443/a",
            IisConnectionUrl("http://host:443/a", false, 443));
  EXPECT_EQ("https://host:80/a",
            IisConnectionUrl("https://host:80/a", true, 80));
  EXPECT_EQ("http://[::1]/a", IisConnectionUrl("http://[::1]:80/a", false, 80));
}

// With RespectXForwardedProto off the header is ignored, whatever it says.
TEST(IisUrlPortTest, ForwardedProtoIsIgnoredWhenTheOptionIsOff) {
  for (const char* value : {"https", "http", "HTTPS", "ftp", ""}) {
    GoogleString url = "http://host/a";
    EXPECT_EQ(IisForwardedProto::kNotApplied,
              IisApplyXForwardedProto(false, value, &url))
        << value;
    EXPECT_EQ("http://host/a", url) << value;
  }
  GoogleString url = "http://host:8080/a";
  EXPECT_EQ(IisForwardedProto::kNotApplied,
            IisApplyXForwardedProto(false, "https", &url));
  EXPECT_EQ("http://host:8080/a", url);
}

// With the option on, http and https (in any case) set the scheme.
TEST(IisUrlPortTest, ForwardedProtoSetsTheSchemeWhenTheOptionIsOn) {
  GoogleString url = "http://host/a?b=c:d";
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "https", &url));
  EXPECT_EQ("https://host/a?b=c:d", url);

  url = "https://host/a";
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "http", &url));
  EXPECT_EQ("http://host/a", url);

  url = "http://[::1]/a";
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "HTTPS", &url));
  EXPECT_EQ("https://[::1]/a", url);

  url = "https://host/a";
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "Http", &url));
  EXPECT_EQ("http://host/a", url);
  EXPECT_TRUE(GoogleUrl(url).IsWebValid());
}

// Any other value leaves the URL alone and is reported, so the module can
// log a warning; an empty value counts as no header.
TEST(IisUrlPortTest, UnsupportedForwardedProtoIsReportedAndIgnored) {
  for (const char* value : {"ftp", "ws", "https:x", "http:", "https ", " https",
                            "https,http", "httpss"}) {
    GoogleString url = "http://host/a";
    EXPECT_EQ(IisForwardedProto::kUnsupported,
              IisApplyXForwardedProto(true, value, &url))
        << value;
    EXPECT_EQ("http://host/a", url) << value;
  }
  GoogleString url = "http://host/a";
  EXPECT_EQ(IisForwardedProto::kNotApplied,
            IisApplyXForwardedProto(true, "", &url));
  EXPECT_EQ("http://host/a", url);
}

// The header changes only the scheme: the port rule is the connection's, as
// on Apache and nginx.  A request on the default port keeps no port; one on
// another port keeps it.
TEST(IisUrlPortTest, ForwardedProtoKeepsTheConnectionPortRule) {
  GoogleString url = IisConnectionUrl("http://host:80/a", false, 80);
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "https", &url));
  EXPECT_EQ("https://host/a", url);

  url = IisConnectionUrl("http://host:8080/a", false, 8080);
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "https", &url));
  EXPECT_EQ("https://host:8080/a", url);
  GoogleUrl forwarded(url);
  ASSERT_TRUE(forwarded.IsWebValid());
  EXPECT_EQ(8080, forwarded.EffectiveIntPort());

  url = IisConnectionUrl("https://host:443/a", true, 443);
  EXPECT_EQ(IisForwardedProto::kApplied,
            IisApplyXForwardedProto(true, "http", &url));
  EXPECT_EQ("http://host/a", url);

  // With the option off, the header no longer removes a non-default port.
  url = IisConnectionUrl("http://host:8080/a", false, 8080);
  EXPECT_EQ(IisForwardedProto::kNotApplied,
            IisApplyXForwardedProto(false, "https", &url));
  EXPECT_EQ("http://host:8080/a", url);
}

}  // namespace
}  // namespace net_instaweb

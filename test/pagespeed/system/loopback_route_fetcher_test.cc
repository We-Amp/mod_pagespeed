/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

//
// Unit tests for LoopbackRouteFetcher
//
#include "pagespeed/system/loopback_route_fetcher.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/config/rewrite_options_manager.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/callback.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/platform.h"
#include "test/net/instaweb/http/mock_callback.h"
#include "test/net/instaweb/http/reflecting_test_fetcher.h"
#include "test/net/instaweb/rewriter/rewrite_options_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {

namespace {

const char kOwnIp[] = "198.51.100.1";

// RAII wrapper for addrinfo results from getaddrinfo.
struct AddrInfoDeleter {
  void operator()(struct addrinfo* ai) const {
    if (ai != nullptr) {
      freeaddrinfo(ai);
    }
  }
};
using AddrInfoPtr = std::unique_ptr<struct addrinfo, AddrInfoDeleter>;

// Helper to resolve an IP address string to a sockaddr using getaddrinfo.
// Returns the addrinfo (caller owns via unique_ptr), or nullptr on failure.
AddrInfoPtr ResolveAddr(const char* ip, int family) {
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family;
  hints.ai_flags = AI_NUMERICHOST;
  struct addrinfo* result = nullptr;
  int err = getaddrinfo(ip, "80", &hints, &result);
  if (err != 0) {
    return nullptr;
  }
  return AddrInfoPtr(result);
}

class LoopbackRouteFetcherTest : public RewriteOptionsTestBase<RewriteOptions> {
 public:
  LoopbackRouteFetcherTest()
      : thread_system_(Platform::CreateThreadSystem()),
        options_(thread_system_.get()),
        loopback_route_fetcher_(&options_, kOwnIp, 42, "",
                                &reflecting_fetcher_),
        plain_http_fetcher_(&options_, kOwnIp, 8080, "http",
                            &reflecting_fetcher_),
        tls_fetcher_(&options_, kOwnIp, 8443, "https", &reflecting_fetcher_),
        tls_default_port_fetcher_(&options_, kOwnIp, 443, "https",
                                  &reflecting_fetcher_) {}

  void PrepareDone(bool ok) { EXPECT_TRUE(ok); }

 protected:
  GoogleMessageHandler handler_;
  ReflectingTestFetcher reflecting_fetcher_;
  std::unique_ptr<ThreadSystem> thread_system_;
  RewriteOptions options_;
  // No connection scheme plumbed — legacy behavior.
  LoopbackRouteFetcher loopback_route_fetcher_;
  // Connection came in over plain http on port 8080.
  LoopbackRouteFetcher plain_http_fetcher_;
  // Connection came in over TLS on port 8443.
  LoopbackRouteFetcher tls_fetcher_;
  // Connection came in over TLS on port 443.
  LoopbackRouteFetcher tls_default_port_fetcher_;
};

TEST_F(LoopbackRouteFetcherTest, LoopbackRouteFetcherWorks) {
  // As we use the reflecting fetcher as the backend here, the reply
  // messages will contain the URL the fetcher got as payload. Further,
  // the reflecting fetcher will copy all the request headers it got into its
  // response's header, so we can use the result's response_headers to check
  // the request headers we sent.

  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.com/url", &handler_, &dest);
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":42/url"), dest.buffer());
  EXPECT_STREQ("somehost.com", dest.response_headers()->Lookup1("Host"));

  // And also test handling of protocol-relative urls.
  ExpectStringAsyncFetch destPR(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.com//foo/bar", &handler_,
                                &destPR);
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":42//foo/bar"), destPR.buffer());
  EXPECT_STREQ("somehost.com", destPR.response_headers()->Lookup1("Host"));

  // Now make somehost.com known, as well as somehost.cdn.com
  options_.WriteableDomainLawyer()->AddOriginDomainMapping(
      "somehost.cdn.com", "somehost.com", "", &handler_);

  ExpectStringAsyncFetch dest2(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.com/url", &handler_, &dest2);
  EXPECT_STREQ("http://somehost.com/url", dest2.buffer());

  ExpectStringAsyncFetch dest3(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.cdn.com/url", &handler_,
                                &dest3);
  EXPECT_STREQ("http://somehost.cdn.com/url", dest3.buffer());

  // Should still be redirected if the port doesn't match.
  ExpectStringAsyncFetch dest4(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.cdn.com:123/url", &handler_,
                                &dest4);
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":42/url"), dest4.buffer());
  EXPECT_STREQ("somehost.cdn.com:123",
               dest4.response_headers()->Lookup1("Host"));

  // Now add a session authorization for the CDN's origin. It should now
  // connect directly.
  RequestContextPtr request_context5(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  request_context5->AddSessionAuthorizedFetchOrigin(
      "http://somehost.cdn.com:123");

  ExpectStringAsyncFetch dest5(true, request_context5);
  loopback_route_fetcher_.Fetch("http://somehost.cdn.com:123/url", &handler_,
                                &dest5);
  EXPECT_STREQ("http://somehost.cdn.com:123/url", dest5.buffer());

  // The same authorization doesn't permit a different port, however.
  RequestContextPtr request_context6(
      RequestContext::NewTestRequestContext(thread_system_.get()));
  request_context5->AddSessionAuthorizedFetchOrigin(
      "http://somehost.cdn.com:123");

  ExpectStringAsyncFetch dest6(true, request_context6);
  loopback_route_fetcher_.Fetch("http://somehost.cdn.com:456/url", &handler_,
                                &dest6);
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":42/url"), dest6.buffer());
  EXPECT_STREQ("somehost.cdn.com:456",
               dest6.response_headers()->Lookup1("Host"));
}

// The X-Forwarded-Proto scheme defect: when X-Forwarded-Proto is in play
// the resource URL's
// scheme reflects the original client connection, not the transport this
// server actually speaks on own_port. Munging must use the connection's
// transport scheme, otherwise we synthesize structurally unfetchable URLs
// like https://127.0.0.1:<plain-http-port>/... — a guaranteed TLS handshake
// failure whose result is then remembered by the 300s failure cache.
// The loopback fetch connects to this server and names the original host in
// the Host header: the host GoogleUrl reports, never a raw spelling.  An
// internationalized host is valid only on ada, which reports it in punycode;
// a host GoogleUrl refuses is never fetched.
TEST_F(LoopbackRouteFetcherTest, HostHeaderIsTheHostGoogleUrlReports) {
  ExpectStringAsyncFetch idn(
      UrlBackendIsAda(),
      RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch(
      "http://b\xc3\xbc" "cher.de/a.css", &handler_, &idn);
  if (UrlBackendIsAda()) {
    EXPECT_STREQ(StrCat("http://", kOwnIp, ":42/a.css"), idn.buffer());
    EXPECT_STREQ("xn--bcher-kva.de", idn.response_headers()->Lookup1("Host"));
  }

  ExpectStringAsyncFetch space(
      !UrlBackendIsAda(),
      RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://a b.example.com/a.css", &handler_,
                                &space);
  if (!UrlBackendIsAda()) {
    EXPECT_STREQ("a%20b.example.com",
                 space.response_headers()->Lookup1("Host"));
  }

  ExpectStringAsyncFetch star(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://a*b.example.com/a.css", &handler_,
                                &star);
  EXPECT_STREQ(UrlBackendIsAda() ? "a*b.example.com" : "a%2Ab.example.com",
               star.response_headers()->Lookup1("Host"));

  ExpectStringAsyncFetch userinfo(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("http://somehost.com@evil.com/a.css",
                                &handler_, &userinfo);
  EXPECT_STREQ("evil.com", userinfo.response_headers()->Lookup1("Host"));
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":42/a.css"), userinfo.buffer());
}

TEST_F(LoopbackRouteFetcherTest, MungesWithConnectionSchemeOverPlainHttp) {
  // https resource URL (from an X-Forwarded-Proto: https page) arriving over
  // the plain-http listener on 8080 must loop back over plain http.
  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  plain_http_fetcher_.Fetch("https://somehost.com/style.css", &handler_,
                            &dest);
  EXPECT_STREQ(StrCat("http://", kOwnIp, ":8080/style.css"), dest.buffer());
  // The Host header still carries the original authority, so cache keys and
  // virtual-host routing are unaffected.
  EXPECT_STREQ("somehost.com", dest.response_headers()->Lookup1("Host"));
}

TEST_F(LoopbackRouteFetcherTest, MungesWithConnectionSchemeOverTls) {
  // Mirror image: http resource URL arriving over a TLS listener loops back
  // over TLS.
  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  tls_fetcher_.Fetch("http://somehost.com/app.js", &handler_, &dest);
  EXPECT_STREQ(StrCat("https://", kOwnIp, ":8443/app.js"), dest.buffer());
  EXPECT_STREQ("somehost.com", dest.response_headers()->Lookup1("Host"));
}

TEST_F(LoopbackRouteFetcherTest, ElidesDefaultPortOfConnectionScheme) {
  // Port elision must follow the connection scheme too: 443 is default for
  // the https transport even when the resource URL says http.
  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  tls_default_port_fetcher_.Fetch("http://somehost.com/app.js", &handler_,
                                  &dest);
  EXPECT_STREQ(StrCat("https://", kOwnIp, "/app.js"), dest.buffer());
  EXPECT_STREQ("somehost.com", dest.response_headers()->Lookup1("Host"));
}

TEST_F(LoopbackRouteFetcherTest, EmptyConnectionSchemeKeepsResourceScheme) {
  // Ports that don't plumb the connection scheme keep the legacy behavior:
  // the resource URL's scheme survives into the munged URL.
  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  loopback_route_fetcher_.Fetch("https://somehost.com/style.css", &handler_,
                                &dest);
  EXPECT_STREQ(StrCat("https://", kOwnIp, ":42/style.css"), dest.buffer());
  EXPECT_STREQ("somehost.com", dest.response_headers()->Lookup1("Host"));
}

TEST_F(LoopbackRouteFetcherTest, ConnectionSchemeDoesNotAffectKnownOrigins) {
  // Known origins are still fetched exactly as given (same mapping as in
  // LoopbackRouteFetcherWorks above).
  options_.WriteableDomainLawyer()->AddOriginDomainMapping(
      "somehost.cdn.com", "somehost.com", "", &handler_);
  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));
  plain_http_fetcher_.Fetch("http://somehost.com/url", &handler_, &dest);
  EXPECT_STREQ("http://somehost.com/url", dest.buffer());
}

TEST_F(LoopbackRouteFetcherTest, CanDetectSelfSrc) {
  AddrInfoPtr loopback_1 = ResolveAddr("127.0.0.1", AF_INET);
  ASSERT_NE(nullptr, loopback_1.get());

  AddrInfoPtr loopback_2 = ResolveAddr("127.12.34.45", AF_INET);
  ASSERT_NE(nullptr, loopback_2.get());

  AddrInfoPtr loopback_3 = ResolveAddr("::1", AF_INET6);
  ASSERT_NE(nullptr, loopback_3.get());

  AddrInfoPtr loopback_4 = ResolveAddr("::FFFF:127.0.0.2", AF_INET6);
  ASSERT_NE(nullptr, loopback_4.get());

  AddrInfoPtr not_loopback_1 = ResolveAddr("128.0.0.1", AF_INET);
  ASSERT_NE(nullptr, not_loopback_1.get());

  AddrInfoPtr not_loopback_2 = ResolveAddr("::1:1", AF_INET6);
  ASSERT_NE(nullptr, not_loopback_2.get());

  AddrInfoPtr not_loopback_3 = ResolveAddr("::1:FFFF:127.0.0.1", AF_INET6);
  ASSERT_NE(nullptr, not_loopback_3.get());

  EXPECT_TRUE(
      LoopbackRouteFetcher::IsLoopbackAddr(loopback_1->ai_addr));
  EXPECT_TRUE(
      LoopbackRouteFetcher::IsLoopbackAddr(loopback_2->ai_addr));
  EXPECT_TRUE(
      LoopbackRouteFetcher::IsLoopbackAddr(loopback_3->ai_addr));
  EXPECT_TRUE(
      LoopbackRouteFetcher::IsLoopbackAddr(loopback_4->ai_addr));
  EXPECT_FALSE(
      LoopbackRouteFetcher::IsLoopbackAddr(not_loopback_1->ai_addr));
  EXPECT_FALSE(
      LoopbackRouteFetcher::IsLoopbackAddr(not_loopback_2->ai_addr));
  EXPECT_FALSE(
      LoopbackRouteFetcher::IsLoopbackAddr(not_loopback_3->ai_addr));
}

TEST_F(LoopbackRouteFetcherTest, ProxySuffix) {
  RewriteOptionsManager options_manager;
  DomainLawyer* lawyer = options_.WriteableDomainLawyer();
  lawyer->set_proxy_suffix(".suffix");

  ExpectStringAsyncFetch dest(
      true, RequestContext::NewTestRequestContext(thread_system_.get()));

  GoogleString url("http://www.foo.com.suffix");
  RequestHeaders request_headers;
  options_manager.PrepareRequest(
      &options_, dest.request_context(), &url, &request_headers,
      NewCallback(this, &LoopbackRouteFetcherTest::PrepareDone));
  loopback_route_fetcher_.Fetch("http://www.foo.com", &handler_, &dest);
  EXPECT_STREQ("http://www.foo.com", dest.buffer());
  EXPECT_EQ(nullptr, dest.response_headers()->Lookup1("Host"));
}

// Direct tests of IsAddressOfThisHost.  The host's own addresses come from
// getifaddrs; a case whose address this host does not have is skipped.

struct sockaddr_in V4Addr(const char* ip) {
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  EXPECT_EQ(1, inet_pton(AF_INET, ip, &a.sin_addr)) << ip;
  return a;
}

struct sockaddr_in6 V6Addr(const char* ip) {
  struct sockaddr_in6 a;
  memset(&a, 0, sizeof(a));
  a.sin6_family = AF_INET6;
  EXPECT_EQ(1, inet_pton(AF_INET6, ip, &a.sin6_addr)) << ip;
  return a;
}

template <class SockAddr>
bool IsOwn(const SockAddr& a) {
  return LoopbackRouteFetcher::IsAddressOfThisHost(
      reinterpret_cast<const struct sockaddr*>(&a));
}

// The first address of `family` configured on this host for which
// `loopback` matches IsLoopbackAddr, as text, or "".
GoogleString OwnAddress(int family, bool loopback) {
  GoogleString found;
  struct ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return found;
  }
  for (const struct ifaddrs* i = interfaces; i != nullptr; i = i->ifa_next) {
    const struct sockaddr* a = i->ifa_addr;
    if (a == nullptr || a->sa_family != family ||
        LoopbackRouteFetcher::IsLoopbackAddr(a) != loopback) {
      continue;
    }
    char text[INET6_ADDRSTRLEN];
    const void* bytes =
        family == AF_INET
            ? static_cast<const void*>(
                  &reinterpret_cast<const struct sockaddr_in*>(a)->sin_addr)
            : static_cast<const void*>(
                  &reinterpret_cast<const struct sockaddr_in6*>(a)->sin6_addr);
    if (inet_ntop(family, bytes, text, sizeof(text)) != nullptr) {
      found = text;
      break;
    }
  }
  freeifaddrs(interfaces);
  return found;
}

TEST(IsAddressOfThisHostTest, HostIpv4AddressInPlainAndMappedForm) {
  const GoogleString host = OwnAddress(AF_INET, false);
  if (host.empty()) {
    GTEST_SKIP() << "this host has no non-loopback IPv4 address";
  }
  EXPECT_TRUE(IsOwn(V4Addr(host.c_str()))) << host;
  EXPECT_TRUE(IsOwn(V6Addr(StrCat("::ffff:", host).c_str()))) << host;
}

TEST(IsAddressOfThisHostTest, OtherAddressesAreNotThisHost) {
  EXPECT_FALSE(IsOwn(V4Addr("203.0.113.9")));
  EXPECT_FALSE(IsOwn(V6Addr("::ffff:203.0.113.9")));
}

TEST(IsAddressOfThisHostTest, Ipv4LoopbackIsThisHost) {
  EXPECT_TRUE(IsOwn(V4Addr("127.0.0.1")));
  EXPECT_TRUE(IsOwn(V6Addr("::ffff:127.0.0.1")));
}

TEST(IsAddressOfThisHostTest, Ipv6LoopbackIsThisHost) {
  if (OwnAddress(AF_INET6, true).empty()) {
    GTEST_SKIP() << "this host has no IPv6 loopback address";
  }
  EXPECT_TRUE(IsOwn(V6Addr("::1")));
}

TEST(IsAddressOfThisHostTest, NullAndOtherFamiliesAreNotThisHost) {
  EXPECT_FALSE(LoopbackRouteFetcher::IsAddressOfThisHost(nullptr));
  struct sockaddr_un local;
  memset(&local, 0, sizeof(local));
  local.sun_family = AF_UNIX;
  EXPECT_FALSE(IsOwn(local));
}

TEST(IsAddressOfThisHostTest, HostIpv6Address) {
  const GoogleString host = OwnAddress(AF_INET6, false);
  if (host.empty()) {
    GTEST_SKIP() << "this host has no non-loopback IPv6 address";
  }
  EXPECT_TRUE(IsOwn(V6Addr(host.c_str()))) << host;
  EXPECT_FALSE(IsOwn(V6Addr("2001:db8::1")));
}

}  // namespace

}  // namespace net_instaweb

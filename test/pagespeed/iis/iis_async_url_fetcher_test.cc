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

// Regression test for IisAsyncUrlFetcher::DeriveHost lifetime contract.
//
// The previous inline implementation of host derivation in
// IisAsyncUrlFetcher::Fetch was:
//
//   const char* host = fetch->request_headers()->Lookup1(kHost);
//   if (host == NULL) {
//     GoogleUrl gurl(url);
//     host = gurl.HostAndPort().as_string().c_str();   // dangling
//   }
//   message_handler->Message(..., "%s", host);
//   worker->GetUrl(url, host);
//
// `gurl.HostAndPort().as_string()` returned a temporary GoogleString. Calling
// `.c_str()` on that temporary and stashing the pointer in `host` produced a
// pointer into a buffer that was freed at the next semicolon. The reads via
// `%s` in Message() and via `std::string(host)` in worker->GetUrl() were
// reading freed memory.
//
// Under AppVerifier's PageHeap, freed allocations land on a guard page. The
// reads tripped STATUS_ACCESS_VIOLATION, which AppVerifier raises as a
// FIRST_CHANCE_ACCESS_VIOLATION stop (Heaps provider, stop code 0x13). On the
// Windows AppVerif CI job this surfaced as `vrfcore.dll 0x80000003`
// Application Error events during every test that triggers a background
// image rewrite — `test_config_isolation` (the unlucky one without
// fetch_until retry), `test_lazyload`, `test_query_params_resource`, etc.
//
// The fix extracts the host-derivation to a static helper that returns by
// value, so the caller holds the std::string for the duration of the
// subsequent reads. This test exercises that contract on any platform:
//
// 1. With an explicit Host header, DeriveHost returns a copy of it.
// 2. Without an explicit Host header, DeriveHost returns HostAndPort
//    derived from the URL.
// 3. The returned string is independent of the inputs and survives even if
//    the inputs are freed or overwritten (the central lifetime property
//    that distinguishes the fix from the dangling-pointer original).

#include "pagespeed/iis/iis_async_url_fetcher.h"

#include "pagespeed/iis/asyncwinhttp.h"

#include <string>
#include <thread>

#include "net/instaweb/http/public/async_fetch.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/thread/win_thread_system.h"
#include "pagespeed/opt/http/request_context.h"
#include "gtest/gtest.h"

namespace net_instaweb {
namespace {

TEST(IisAsyncUrlFetcherDeriveHostTest, ExplicitHostHeaderUsed) {
  // When an explicit Host header is supplied (non-null), DeriveHost should
  // return a copy of it — even if the URL would derive a different host.
  GoogleString result =
      IisAsyncUrlFetcher::DeriveHost("client.example.com",
                                     "http://other.example.org:8080/path");
  EXPECT_EQ("client.example.com", result);
}

TEST(IisAsyncUrlFetcherDeriveHostTest, DerivesFromUrlWhenHeaderMissing) {
  // When no explicit Host header is supplied, DeriveHost should fall back to
  // extracting HostAndPort from the URL.
  GoogleString result =
      IisAsyncUrlFetcher::DeriveHost(nullptr,
                                     "http://example.com:8080/img.jpg");
  EXPECT_EQ("example.com:8080", result);
}

TEST(IisAsyncUrlFetcherDeriveHostTest, DerivesFromUrlWithDefaultPort) {
  // Default port should be omitted from HostAndPort.
  GoogleString result =
      IisAsyncUrlFetcher::DeriveHost(nullptr, "http://example.com/img.jpg");
  EXPECT_EQ("example.com", result);
}

TEST(IisAsyncUrlFetcherDeriveHostTest,
     ReturnedStringSurvivesInputMutation) {
  // Lifetime regression: callers used to assign the c_str() of a temporary
  // GoogleString to a const char*, leaving them with a dangling pointer once
  // the temporary went out of scope at the end of the statement. The fix
  // returns a fresh GoogleString by value. Verify the returned string
  // remains valid (and uncorrupted) after the input URL is mutated, proving
  // we are not aliasing into the caller's storage.
  GoogleString url = "http://example.com:8080/img.jpg";
  GoogleString result = IisAsyncUrlFetcher::DeriveHost(nullptr, url);
  // Mutate the input. If the result were aliasing into url's buffer, this
  // would corrupt it.
  url = "http://attacker.example.org/";
  EXPECT_EQ("example.com:8080", result);
}

TEST(IisAsyncUrlFetcherDeriveHostTest,
     ReturnedStringSurvivesHeaderMutation) {
  // Same lifetime regression for the explicit-Host path. Use a heap-allocated
  // C string that we destroy after the call to ensure the result is a
  // standalone copy.
  std::string header = "client.example.com";
  GoogleString result =
      IisAsyncUrlFetcher::DeriveHost(header.c_str(),
                                     "http://other.example.org/path");
  header = "scribble-over-original-bytes";
  EXPECT_EQ("client.example.com", result);
}


// The IIS native fetcher's WinHTTP client resolves "localhost"
// through the OS resolver, which can prefer the IPv6 loopback while the
// origin site only answers on IPv4. The async connect then fails, PSOL
// remembers the fetch failure, and rewrites of local sub-resources never
// converge (the Windows CI lane surfaced this as rewrite-convergence
// timeouts under Application Verifier). WinHTTP::LoopbackConnectHost is the
// pure decision helper for the fix: it picks the address handed to
// WinHttpConnect for a loopback host per attempt, while the Host request
// header keeps naming the original authority. These tests pin the mapping.

using WinHttpClient = ::ASyncWinHTTP::WinHTTP;

TEST(WinHttpLoopbackConnectHostTest, LocalhostPinsIpv4ThenIpv6) {
  // First attempt connects to the IPv4 loopback; the single retry attempt
  // falls back to the IPv6 loopback. The IPv6 loopback must be BRACKETED:
  // WinHttpConnect rejects a bare "::1" synchronously (error 12005,
  // ERROR_WINHTTP_INVALID_URL), which completes the fetch as failed before
  // the retry can engage.
  EXPECT_EQ(std::wstring(L"127.0.0.1"),
            WinHttpClient::LoopbackConnectHost(L"localhost", false));
  EXPECT_EQ(std::wstring(L"[::1]"),
            WinHttpClient::LoopbackConnectHost(L"localhost", true));
}

TEST(WinHttpLoopbackConnectHostTest, LocalhostMatchIsCaseInsensitive) {
  EXPECT_EQ(std::wstring(L"127.0.0.1"),
            WinHttpClient::LoopbackConnectHost(L"LOCALHOST", false));
  EXPECT_EQ(std::wstring(L"[::1]"),
            WinHttpClient::LoopbackConnectHost(L"LocalHost", true));
}

TEST(WinHttpLoopbackConnectHostTest, Ipv6LoopbackTargetRetriesIpv4) {
  // A URL that already names the IPv6 loopback keeps it for the first
  // attempt but retries on IPv4 (the observed failure was a native fetch of
  // http://[::1]:8080/... against a binding that only answered on IPv4).
  // The first-attempt address must stay bracketed -- WinHttpCrackUrl keeps
  // the brackets, and WinHttpConnect requires them for IPv6 literals.
  EXPECT_EQ(std::wstring(L"[::1]"),
            WinHttpClient::LoopbackConnectHost(L"::1", false));
  EXPECT_EQ(std::wstring(L"127.0.0.1"),
            WinHttpClient::LoopbackConnectHost(L"::1", true));
  EXPECT_EQ(std::wstring(L"[::1]"),
            WinHttpClient::LoopbackConnectHost(L"[::1]", false));
  EXPECT_EQ(std::wstring(L"127.0.0.1"),
            WinHttpClient::LoopbackConnectHost(L"[::1]", true));
}

TEST(WinHttpLoopbackConnectHostTest, NonLoopbackHostsAreNotPinned) {
  EXPECT_EQ(std::wstring(),
            WinHttpClient::LoopbackConnectHost(L"example.com", false));
  EXPECT_EQ(std::wstring(),
            WinHttpClient::LoopbackConnectHost(L"example.com", true));
  // An explicit 127.0.0.1 already names the answering family; leave it be.
  EXPECT_EQ(std::wstring(),
            WinHttpClient::LoopbackConnectHost(L"127.0.0.1", false));
  // No prefix confusion with hostnames that merely start with "localhost".
  EXPECT_EQ(std::wstring(),
            WinHttpClient::LoopbackConnectHost(L"localhost.example.com", false));
}

// Teardown of the WinHTTP client waits until every handle it opened has
// closed. A client that never opened one (never started, or a request that
// failed before the session was created) must not wait at all, and a
// request that cannot start must still report its completion exactly once.

class CountingCompletionHandler : public ::ASyncWinHTTP::WinHTTPEvents {
 public:
  void OnData(const char*, int, ::ASyncWinHTTP::WinHTTPContentType) override {
  }
  void OnCompleted(::ASyncWinHTTP::WinHTTPStatus status) override {
    ++completions;
    last_status = status;
  }
  int completions = 0;
  ::ASyncWinHTTP::WinHTTPStatus last_status =
      ::ASyncWinHTTP::WinHTTPStatus::NotStarted;
};

// Runs `fn` on a separate thread and reports whether it returned within
// `timeout_ms`. A thread that does not return is left behind (it is torn
// down with the test process) so the test fails instead of hanging.
template <typename Fn>
bool ReturnsWithin(DWORD timeout_ms, Fn fn) {
  HANDLE done = CreateEventA(nullptr, TRUE, FALSE, nullptr);
  std::thread worker([fn, done]() {
    fn();
    SetEvent(done);
  });
  bool returned = WaitForSingleObject(done, timeout_ms) == WAIT_OBJECT_0;
  if (returned) {
    worker.join();
    CloseHandle(done);
  } else {
    worker.detach();
  }
  return returned;
}

TEST(WinHttpTeardownTest, UnstartedClientDestroysWithoutWaiting) {
  WinHttpClient* client = new WinHttpClient();
  EXPECT_TRUE(ReturnsWithin(10000, [client]() { delete client; }));
}

TEST(WinHttpTeardownTest, RequestThatCannotStartCompletesAndTearsDown) {
  CountingCompletionHandler* handler = new CountingCompletionHandler();
  WinHttpClient* client = new WinHttpClient();
  client->SetEventHandler(handler);
  // Not a URL WinHttpCrackUrl accepts, so no WinHTTP handle is ever opened.
  EXPECT_FALSE(client->GetUrl("not a url", ""));
  EXPECT_EQ(1, handler->completions);
  EXPECT_EQ(::ASyncWinHTTP::WinHTTPStatus::Error, handler->last_status);

  ASSERT_TRUE(ReturnsWithin(10000, [client]() { client->Wait(); }));
  ASSERT_TRUE(ReturnsWithin(10000, [client]() { client->Cancel(); }));
  ASSERT_TRUE(ReturnsWithin(10000, [client]() { delete client; }));
  EXPECT_EQ(1, handler->completions);
  delete handler;
}

// FetchHttps on IIS has the curl fetcher's meaning. allow_self_signed (and
// allow_unknown_certificate_authority) accept a self-signed or untrusted
// certificate but never one that names a different host, and "disable"
// (or a directive without "enable") turns https fetching off.

TEST(WinHttpTlsPolicyTest, RelaxedFlagsStillVerifyTheHostName) {
  DWORD flags = WinHttpClient::RelaxedTlsSecurityFlags();
  EXPECT_EQ(0u, flags & SECURITY_FLAG_IGNORE_CERT_CN_INVALID);
  EXPECT_NE(0u, flags & SECURITY_FLAG_IGNORE_UNKNOWN_CA);
  EXPECT_NE(0u, flags & SECURITY_FLAG_IGNORE_CERT_DATE_INVALID);
  EXPECT_NE(0u, flags & SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE);
}

class CountingMessageHandler : public MessageHandler {
 public:
  int count(MessageType type) const { return counts_[type]; }

 protected:
  void MessageSImpl(MessageType type, const GoogleString&) override {
    ++counts_[type];
  }
  void FileMessageSImpl(MessageType type, const char*, int,
                        const GoogleString&) override {
    ++counts_[type];
  }

 private:
  int counts_[kFatal + 1] = {};
};

struct HttpsOptionsCase {
  const char* directive;
  bool parses;
  bool supports_https;
  bool allow_self_signed;
};

TEST(IisAsyncUrlFetcherHttpsOptionsTest, AppliesDirectiveLikeCurlFetcher) {
  const HttpsOptionsCase kCases[] = {
      {"enable", true, true, false},
      {"disable", true, false, false},
      {"", true, false, false},
      {"enable,allow_self_signed", true, true, true},
      {" Enable , Allow_Self_Signed ", true, true, true},
      {"enable,allow_unknown_certificate_authority", true, true, true},
      {"allow_self_signed", true, false, true},
      {"enable,disable,allow_self_signed", true, false, true},
      // Whole tokens only: a keyword inside another word is not that keyword.
      {"enable,allow_self_signed_x", false, false, false},
      {"enable,not_allow_self_signed", false, false, false},
  };
  for (const HttpsOptionsCase& c : kCases) {
    IisAsyncUrlFetcher fetcher;
    CountingMessageHandler handler;
    EXPECT_EQ(c.parses, fetcher.SetHttpsOptions(c.directive, &handler))
        << c.directive;
    EXPECT_EQ(c.supports_https, fetcher.SupportsHttps()) << c.directive;
    EXPECT_EQ(c.allow_self_signed, fetcher.allow_self_signed()) << c.directive;
    EXPECT_EQ(c.parses ? 0 : 1, handler.count(kError)) << c.directive;
  }
}

TEST(IisAsyncUrlFetcherHttpsOptionsTest, NotYetValidAloneIsReportedIgnored) {
  {
    IisAsyncUrlFetcher fetcher;
    CountingMessageHandler handler;
    EXPECT_TRUE(fetcher.SetHttpsOptions(
        "enable,allow_certificate_not_yet_valid", &handler));
    EXPECT_TRUE(fetcher.SupportsHttps());
    EXPECT_FALSE(fetcher.allow_self_signed());
    EXPECT_EQ(1, handler.count(kWarning));
  }
  {
    // Covered (dates are not checked) when self-signed is allowed.
    IisAsyncUrlFetcher fetcher;
    CountingMessageHandler handler;
    EXPECT_TRUE(fetcher.SetHttpsOptions(
        "enable,allow_self_signed,allow_certificate_not_yet_valid", &handler));
    EXPECT_EQ(0, handler.count(kWarning));
  }
}

TEST(IisAsyncUrlFetcherHttpsOptionsTest, DisabledFetcherRefusesHttpsUrls) {
  WinThreadSystem thread_system;
  CountingMessageHandler handler;
  IisAsyncUrlFetcher fetcher;
  ASSERT_TRUE(fetcher.SetHttpsOptions("disable", &handler));
  const char* kUrls[] = {"https://127.0.0.1:1/a.css",
                         "HTTPS://127.0.0.1:1/b.css"};
  for (const char* url : kUrls) {
    StringAsyncFetch fetch(
        RequestContext::NewTestRequestContext(&thread_system));
    fetcher.Fetch(url, &handler, &fetch);
    // Refused synchronously, before any WinHTTP request is made.
    EXPECT_TRUE(fetch.done()) << url;
    EXPECT_FALSE(fetch.success()) << url;
  }
  EXPECT_EQ(2, handler.count(kWarning));
}

}  // namespace
}  // namespace net_instaweb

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

#include <winsock2.h>
#include <ws2tcpip.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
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

// WinHTTP reports to these tests on threads of the system, and gtest reports
// only the exceptions of the thread it runs on. For a fault on any other
// thread this writes the code, the address and the stack to the test log.
class CrashStackPrinter {
 public:
  CrashStackPrinter() {
#if defined(__SANITIZE_ADDRESS__)
    // AddressSanitizer keeps the unhandled exception filter for itself. A
    // vectored handler that runs last sees the faults its own handlers leave.
    // It runs before any __except, so it never decides about the exception,
    // and what it prints can be a fault that is handled later.
    AddVectoredExceptionHandler(0 /* last */, PrintFault);
#else
    previous_ = SetUnhandledExceptionFilter(PrintUnhandled);
#endif
  }

 private:
  static LONG WINAPI PrintFault(EXCEPTION_POINTERS* exception) {
    switch (exception->ExceptionRecord->ExceptionCode) {
      case EXCEPTION_ACCESS_VIOLATION:
      case EXCEPTION_IN_PAGE_ERROR:
      case EXCEPTION_ILLEGAL_INSTRUCTION:
      case EXCEPTION_PRIV_INSTRUCTION:
      case EXCEPTION_INT_DIVIDE_BY_ZERO:
        Print(exception);
        break;
      default:  // C++ exceptions, debug output, thread names
        break;
    }
    return EXCEPTION_CONTINUE_SEARCH;
  }

  static LONG WINAPI PrintUnhandled(EXCEPTION_POINTERS* exception) {
    Print(exception);
    return previous_ != nullptr ? previous_(exception)
                                : EXCEPTION_CONTINUE_SEARCH;
  }

  static void Print(EXCEPTION_POINTERS* exception) {
    // One at a time, which also covers a fault in here, and only a few: a
    // fault that is handled may come again.
    static LONG printing = 0;
    static LONG printed = 0;
    if (InterlockedExchange(&printing, 1) != 0) {
      return;
    }
    if (InterlockedIncrement(&printed) <= 4) {
      PrintRecord(*exception->ExceptionRecord);
      PrintStack(*exception->ContextRecord);
      fprintf(stderr, "fault: end\n");
      fflush(stderr);
    }
    InterlockedExchange(&printing, 0);
  }

  // What is known without the debug help library, each line as soon as it is
  // there: the rest may not get done in a damaged process.
  static void PrintRecord(const EXCEPTION_RECORD& record) {
    fprintf(stderr, "fault: exception 0x%08lx at %p on thread %lu\n",
            record.ExceptionCode, record.ExceptionAddress,
            GetCurrentThreadId());
    fflush(stderr);
    for (DWORD i = 0; i < record.NumberParameters && i < 2; ++i) {
      fprintf(stderr, "fault: parameter %lu = 0x%llx\n", i,
              static_cast<unsigned long long>(record.ExceptionInformation[i]));
    }
    fflush(stderr);
    PrintModule("at", record.ExceptionAddress);
    fprintf(stderr, "\n");
    fflush(stderr);
  }

  // The file name of the module, without its directory, and the offset.
  static void PrintModule(const char* what, void* address) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = "";
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            static_cast<LPCSTR>(address), &module) ||
        module == nullptr) {
      fprintf(stderr, "fault: %s %p in no module", what, address);
      return;
    }
    GetModuleFileNameA(module, path, sizeof(path) - 1);
    const char* slash = strrchr(path, '\\');
    fprintf(stderr, "fault: %s %p %s+0x%llx", what, address,
            slash != nullptr ? slash + 1 : path,
            static_cast<unsigned long long>(static_cast<char*>(address) -
                                            reinterpret_cast<char*>(module)));
  }

  static void PrintStack(CONTEXT context) {
#if defined(_M_X64)
    const HANDLE process = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    // Fails when the process has done it before. The list of modules is then
    // the one of that moment, so it is read again.
    SymInitialize(process, nullptr, TRUE);
    SymRefreshModuleList(process);
    STACKFRAME64 frame = {};
    frame.AddrPC.Offset = context.Rip;
    frame.AddrPC.Mode = AddrModeFlat;
    frame.AddrFrame.Offset = context.Rbp;
    frame.AddrFrame.Mode = AddrModeFlat;
    frame.AddrStack.Offset = context.Rsp;
    frame.AddrStack.Mode = AddrModeFlat;
    for (int i = 0; i < 64; ++i) {
      if (!StackWalk64(IMAGE_FILE_MACHINE_AMD64, process, GetCurrentThread(),
                       &frame, &context, nullptr, SymFunctionTableAccess64,
                       SymGetModuleBase64, nullptr) ||
          frame.AddrPC.Offset == 0) {
        break;
      }
      PrintModule("frame", reinterpret_cast<void*>(frame.AddrPC.Offset));
      char buffer[sizeof(SYMBOL_INFO) + 512] = {};
      SYMBOL_INFO* symbol = reinterpret_cast<SYMBOL_INFO*>(buffer);
      symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
      symbol->MaxNameLen = 500;
      DWORD64 displacement = 0;
      if (SymFromAddr(process, frame.AddrPC.Offset, &displacement, symbol)) {
        fprintf(stderr, " %s+0x%llx", symbol->Name,
                static_cast<unsigned long long>(displacement));
      }
      fprintf(stderr, "\n");
      fflush(stderr);
    }
#endif
  }

  static LPTOP_LEVEL_EXCEPTION_FILTER previous_;
};
LPTOP_LEVEL_EXCEPTION_FILTER CrashStackPrinter::previous_ = nullptr;
CrashStackPrinter crash_stack_printer;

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

// The end of a request. Its last WinHTTP callback first reports the outcome
// to the event handler and only then lets Wait() and the destructor go on, so
// that a client, and what its handler points at, is never taken away while
// that callback still uses it. Every fetch is answered exactly once, also one
// that is still open when the fetcher shuts down, and never under the
// fetcher's lock.

// A loopback HTTP server for one test. kSilent accepts connections and never
// answers; kStallInBody answers with headers and half a body and then goes
// quiet; kAnswer sends a complete small response.
class LoopbackServer {
 public:
  enum Mode { kSilent, kStallInBody, kAnswer };

  explicit LoopbackServer(Mode mode) : mode_(mode) {
    WSADATA data;
    WSAStartup(MAKEWORD(2, 2), &data);
    accepted_ = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    listener_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    int len = sizeof(addr);
    getsockname(listener_, reinterpret_cast<sockaddr*>(&addr), &len);
    port_ = ntohs(addr.sin_port);
    listen(listener_, SOMAXCONN);
    thread_ = std::thread([this]() { Serve(); });
  }

  ~LoopbackServer() {
    closesocket(listener_);  // ends accept()
    thread_.join();
    for (SOCKET s : held_) {
      closesocket(s);
    }
    CloseHandle(accepted_);
    WSACleanup();
  }

  GoogleString Url(const char* path) const {
    return "http://127.0.0.1:" + std::to_string(port_) + path;
  }

  // True once the server has read the request of a first connection. False
  // after the timeout, or as soon as `ended` is set: the request is over and
  // will not reach the server any more.
  bool WaitForRequest(DWORD timeout_ms, HANDLE ended = nullptr) {
    const HANDLE handles[] = {accepted_, ended};
    return WaitForMultipleObjects(ended != nullptr ? 2 : 1, handles, FALSE,
                                  timeout_ms) == WAIT_OBJECT_0;
  }

  int connections() const { return connections_.load(); }

 private:
  void Serve() {
    for (;;) {
      SOCKET s = accept(listener_, nullptr, nullptr);
      if (s == INVALID_SOCKET) {
        return;
      }
      ++connections_;
      // Read the request up to the end of its headers.
      std::string request;
      char buffer[1024];
      while (request.find("\r\n\r\n") == std::string::npos) {
        int n = recv(s, buffer, sizeof(buffer), 0);
        if (n <= 0) {
          break;
        }
        request.append(buffer, n);
      }
      if (mode_ == kAnswer) {
        const char kResponse[] =
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
            "Content-Length: 2\r\nConnection: close\r\n\r\nok";
        send(s, kResponse, sizeof(kResponse) - 1, 0);
        shutdown(s, SD_SEND);
      } else if (mode_ == kStallInBody) {
        const char kResponse[] =
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
            "Content-Length: 4\r\nConnection: close\r\n\r\nok";
        send(s, kResponse, sizeof(kResponse) - 1, 0);
      }
      held_.push_back(s);  // kept open until the server goes away
      SetEvent(accepted_);
    }
  }

  const Mode mode_;
  SOCKET listener_;
  int port_ = 0;
  HANDLE accepted_;
  std::atomic<int> connections_{0};
  std::vector<SOCKET> held_;  // used by the serving thread, then by ~
  std::thread thread_;
};

// A manual-reset event that starts unsignalled.
class TestEvent {
 public:
  TestEvent() : handle_(CreateEventA(nullptr, TRUE, FALSE, nullptr)) {}
  ~TestEvent() { CloseHandle(handle_); }
  void Set() { SetEvent(handle_); }
  bool Wait(DWORD timeout_ms) {
    return WaitForSingleObject(handle_, timeout_ms) == WAIT_OBJECT_0;
  }
  HANDLE handle() const { return handle_; }

 private:
  HANDLE handle_;
};

// Records its completion and can hold the completing thread inside it.
class HoldingCompletionHandler : public ::ASyncWinHTTP::WinHTTPEvents {
 public:
  explicit HoldingCompletionHandler(bool hold) : hold_(hold) {}
  void OnData(const char*, int, ::ASyncWinHTTP::WinHTTPContentType) override {
  }
  void OnCompleted(::ASyncWinHTTP::WinHTTPStatus status) override {
    last_status = status;
    ++completions;
    entered.Set();
    if (hold_) {
      release.Wait(60000);
    }
    returned = true;
  }
  TestEvent entered;
  TestEvent release;
  std::atomic<int> completions{0};
  std::atomic<bool> returned{false};
  std::atomic<int> last_status{::ASyncWinHTTP::WinHTTPStatus::NotStarted};

 private:
  const bool hold_;
};

// Success once the server has the request. Otherwise the request, and what
// reports on it, may still be busy on another thread: take_down() ends it
// before the caller returns and the objects of the test go away. What it
// returns goes with the failure.
::testing::AssertionResult RequestArrives(
    LoopbackServer* server, const TestEvent& ended,
    std::function<std::string()> take_down) {
  if (server->WaitForRequest(30000, ended.handle())) {
    return ::testing::AssertionSuccess();
  }
  const bool early = WaitForSingleObject(ended.handle(), 0) == WAIT_OBJECT_0;
  auto details = std::make_shared<std::string>();
  const bool down = ReturnsWithin(
      60000, [take_down, details]() { *details = take_down(); });
  return ::testing::AssertionFailure()
         << (early ? "the request ended without reaching the server"
                   : "the request did not reach the server in time")
         << (down ? *details : "; it could not be ended");
}

// Ends the client's request, deletes the client and returns its diagnostics,
// which may only be read when the request has ended.
std::string TakeDown(WinHttpClient* client) {
  client->Cancel();
  client->Wait();
  const std::string diag = client->Diag();
  delete client;
  return ": " + diag;
}

TEST(WinHttpTeardownTest, DestructorWaitsUntilTheHandlerHasTheOutcome) {
  LoopbackServer server(LoopbackServer::kAnswer);
  HoldingCompletionHandler handler(true /* hold */);
  WinHttpClient* client = new WinHttpClient();
  client->SetEventHandler(&handler);
  ASSERT_TRUE(client->GetUrl(server.Url("/a.txt"), ""));
  ASSERT_TRUE(handler.entered.Wait(30000));

  // The request's last callback is inside the handler: the client must not
  // go away under it.
  TestEvent deleted;
  std::thread deleter([client, &deleted]() {
    delete client;
    deleted.Set();
  });
  EXPECT_FALSE(deleted.Wait(500))
      << "the client was destroyed while its last callback was still in the "
         "event handler";
  EXPECT_FALSE(handler.returned.load());
  handler.release.Set();
  EXPECT_TRUE(deleted.Wait(30000));
  deleter.join();
  EXPECT_TRUE(handler.returned.load());
  EXPECT_EQ(1, handler.completions.load());
  EXPECT_EQ(::ASyncWinHTTP::WinHTTPStatus::Ok, handler.last_status.load());
}

TEST(WinHttpTeardownTest, WaitReturnsOnlyAfterTheHandlerHasTheOutcome) {
  LoopbackServer server(LoopbackServer::kAnswer);
  HoldingCompletionHandler handler(false /* hold */);
  WinHttpClient client;
  client.SetEventHandler(&handler);
  ASSERT_TRUE(client.GetUrl(server.Url("/a.txt"), ""));
  ASSERT_TRUE(ReturnsWithin(30000, [&client]() { client.Wait(); }));
  EXPECT_TRUE(handler.returned.load());
  EXPECT_EQ(1, handler.completions.load());
}

TEST(WinHttpTeardownTest, CancelledTwiceCompletesOnceAsCancelled) {
  const LoopbackServer::Mode kModes[] = {LoopbackServer::kSilent,
                                         LoopbackServer::kStallInBody};
  for (LoopbackServer::Mode mode : kModes) {
    LoopbackServer server(mode);
    HoldingCompletionHandler handler(false /* hold */);
    WinHttpClient* client = new WinHttpClient();
    client->SetEventHandler(&handler);
    ASSERT_TRUE(client->GetUrl(server.Url("/a.txt"), ""));
    ASSERT_TRUE(RequestArrives(&server, handler.entered, [client]() {
      return TakeDown(client);
    })) << mode;
    client->Cancel();
    client->Cancel();
    ASSERT_TRUE(ReturnsWithin(60000, [client]() { client->Wait(); })) << mode;
    client->Cancel();
    ASSERT_TRUE(ReturnsWithin(10000, [client]() { delete client; })) << mode;
    EXPECT_EQ(1, handler.completions.load()) << mode;
    EXPECT_EQ(::ASyncWinHTTP::WinHTTPStatus::Cancelled,
              handler.last_status.load())
        << mode;
  }
}

TEST(WinHttpTeardownTest, CancelBeforeTheStartStopsTheRequest) {
  LoopbackServer server(LoopbackServer::kSilent);
  HoldingCompletionHandler handler(false /* hold */);
  WinHttpClient* client = new WinHttpClient();
  client->SetEventHandler(&handler);
  client->Cancel();
  client->GetUrl(server.Url("/a.txt"), "");
  ASSERT_TRUE(ReturnsWithin(60000, [client]() { client->Wait(); }));
  ASSERT_TRUE(ReturnsWithin(10000, [client]() { delete client; }));
  EXPECT_EQ(1, handler.completions.load());
  EXPECT_EQ(::ASyncWinHTTP::WinHTTPStatus::Cancelled,
            handler.last_status.load());
}

// A loopback port on which nothing listens.
int UnusedLoopbackPort() {
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
  SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
  int len = sizeof(addr);
  getsockname(s, reinterpret_cast<sockaddr*>(&addr), &len);
  closesocket(s);
  WSACleanup();
  return ntohs(addr.sin_port);
}

TEST(WinHttpTeardownTest, RequestRetriedOnTheOtherLoopbackCompletesOnce) {
  // "localhost" is tried on the IPv4 loopback and then once on the IPv6
  // one. With nothing listening both attempts fail: one completion.
  const std::string url =
      "http://localhost:" + std::to_string(UnusedLoopbackPort()) + "/a.txt";
  HoldingCompletionHandler handler(false /* hold */);
  WinHttpClient* client = new WinHttpClient();
  client->SetEventHandler(&handler);
  client->GetUrl(url, "");
  ASSERT_TRUE(ReturnsWithin(120000, [client]() { client->Wait(); }));
  EXPECT_EQ(1, handler.completions.load());
  EXPECT_EQ(::ASyncWinHTTP::WinHTTPStatus::Error, handler.last_status.load());
  ASSERT_TRUE(ReturnsWithin(10000, [client]() { delete client; }));
  EXPECT_EQ(1, handler.completions.load());
}

TEST(WinHttpTeardownTest, CancelAtAnyPointOfARetriedRequestCompletesItOnce) {
  // The same request, cancelled at different moments: during the first
  // attempt, around the switch to the second, during the second. It
  // completes once, as cancelled, and is not started again.
  const std::string url =
      "http://localhost:" + std::to_string(UnusedLoopbackPort()) + "/a.txt";
  const DWORD kDelaysMs[] = {0, 1, 500, 1500, 2000, 2100, 2500, 3500};
  for (DWORD delay_ms : kDelaysMs) {
    HoldingCompletionHandler handler(false /* hold */);
    WinHttpClient* client = new WinHttpClient();
    client->SetEventHandler(&handler);
    client->GetUrl(url, "");
    Sleep(delay_ms);
    bool completed_before_cancel = handler.completions.load() > 0;
    client->Cancel();
    ASSERT_TRUE(ReturnsWithin(120000, [client]() { client->Wait(); }))
        << delay_ms;
    ASSERT_TRUE(ReturnsWithin(10000, [client]() { delete client; }))
        << delay_ms;
    EXPECT_EQ(1, handler.completions.load()) << delay_ms;
    if (!completed_before_cancel) {
      EXPECT_NE(::ASyncWinHTTP::WinHTTPStatus::Ok, handler.last_status.load())
          << delay_ms;
    }
  }
}

TEST(WinHttpTeardownTest, DestroyingAnOpenRequestCompletesItOnce) {
  LoopbackServer server(LoopbackServer::kSilent);
  HoldingCompletionHandler handler(false /* hold */);
  WinHttpClient* client = new WinHttpClient();
  client->SetEventHandler(&handler);
  ASSERT_TRUE(client->GetUrl(server.Url("/a.txt"), ""));
  ASSERT_TRUE(RequestArrives(&server, handler.entered,
                             [client]() { return TakeDown(client); }));
  ASSERT_TRUE(ReturnsWithin(60000, [client]() { delete client; }));
  EXPECT_EQ(1, handler.completions.load());
  EXPECT_TRUE(handler.returned.load());
}

// A fetch that counts its answers and can hold the answering thread.
class HoldingFetch : public StringAsyncFetch {
 public:
  HoldingFetch(const RequestContextPtr& context, bool hold)
      : StringAsyncFetch(context), hold_(hold) {}
  void HandleDone(bool success) override {
    StringAsyncFetch::HandleDone(success);
    ++answers;
    entered.Set();
    if (in_done) {
      in_done();
    }
    if (hold_) {
      release.Wait(60000);
    }
    returned = true;
  }
  TestEvent entered;
  TestEvent release;
  std::atomic<int> answers{0};
  std::atomic<bool> returned{false};
  // Run on the answering thread, inside Done().
  std::function<void()> in_done;

 private:
  const bool hold_;
};

// Shuts the fetcher down, which answers its open fetches.
std::string TakeDown(IisAsyncUrlFetcher* fetcher) {
  fetcher->ShutDown();
  return "";
}

class IisAsyncUrlFetcherShutDownTest : public ::testing::Test {
 protected:
  RequestContextPtr NewContext() {
    return RequestContext::NewTestRequestContext(&thread_system_);
  }
  WinThreadSystem thread_system_;
  CountingMessageHandler handler_;
};

TEST_F(IisAsyncUrlFetcherShutDownTest, OpenFetchIsAnsweredOnceAtShutDown) {
  const LoopbackServer::Mode kModes[] = {LoopbackServer::kSilent,
                                         LoopbackServer::kStallInBody};
  for (LoopbackServer::Mode mode : kModes) {
    LoopbackServer server(mode);
    IisAsyncUrlFetcher* fetcher = new IisAsyncUrlFetcher();
    HoldingFetch fetch(NewContext(), false /* hold */);
    fetcher->Fetch(server.Url("/a.css"), &handler_, &fetch);
    ASSERT_TRUE(RequestArrives(&server, fetch.entered, [fetcher]() {
      return TakeDown(fetcher);
    })) << mode;
    EXPECT_EQ(0, fetch.answers.load()) << mode;

    DWORD start = GetTickCount();
    ASSERT_TRUE(ReturnsWithin(60000, [fetcher]() { fetcher->ShutDown(); }))
        << mode;
    DWORD elapsed_ms = GetTickCount() - start;
    std::cout << "ShutDown with an open fetch (mode " << mode << ") took "
              << elapsed_ms << " ms" << std::endl;
    // Answered before ShutDown() returned, once, as a failure.
    EXPECT_EQ(1, fetch.answers.load()) << mode;
    EXPECT_TRUE(fetch.returned.load()) << mode;
    EXPECT_FALSE(fetch.success()) << mode;
    EXPECT_EQ(0, fetcher->Poll(0)) << mode;

    // Shutting down again and deleting change nothing.
    ASSERT_TRUE(ReturnsWithin(10000, [fetcher]() { fetcher->ShutDown(); }));
    ASSERT_TRUE(ReturnsWithin(10000, [fetcher]() { delete fetcher; }));
    EXPECT_EQ(1, fetch.answers.load()) << mode;
  }
}

TEST_F(IisAsyncUrlFetcherShutDownTest, ShutDownWaitsForAFetchBeingAnswered) {
  LoopbackServer server(LoopbackServer::kAnswer);
  IisAsyncUrlFetcher* fetcher = new IisAsyncUrlFetcher();
  HoldingFetch fetch(NewContext(), true /* hold */);
  fetcher->Fetch(server.Url("/a.css"), &handler_, &fetch);
  ASSERT_TRUE(fetch.entered.Wait(30000));

  // The fetch is being answered on a WinHTTP thread right now. ShutDown()
  // may not return, and so let the fetcher be deleted, before that thread
  // is done with the fetch and the fetcher.
  TestEvent shut_down;
  std::thread stopper([fetcher, &shut_down]() {
    fetcher->ShutDown();
    delete fetcher;
    shut_down.Set();
  });
  EXPECT_FALSE(shut_down.Wait(500))
      << "the fetcher shut down while a fetch was still being answered";
  EXPECT_FALSE(fetch.returned.load());
  fetch.release.Set();
  EXPECT_TRUE(shut_down.Wait(30000));
  stopper.join();
  EXPECT_TRUE(fetch.returned.load());
  EXPECT_EQ(1, fetch.answers.load());
  EXPECT_TRUE(fetch.success());
  EXPECT_EQ("ok", fetch.buffer());
}

TEST_F(IisAsyncUrlFetcherShutDownTest, FetchAfterShutDownIsRefusedAtOnce) {
  LoopbackServer server(LoopbackServer::kSilent);
  IisAsyncUrlFetcher fetcher;
  fetcher.ShutDown();
  HoldingFetch fetch(NewContext(), false /* hold */);
  fetcher.Fetch(server.Url("/a.css"), &handler_, &fetch);
  EXPECT_EQ(1, fetch.answers.load());
  EXPECT_FALSE(fetch.success());
  // No request was made.
  EXPECT_FALSE(server.WaitForRequest(300));
  EXPECT_EQ(0, server.connections());
}

TEST_F(IisAsyncUrlFetcherShutDownTest, FetchIsNotAnsweredUnderTheFetchersLock) {
  LoopbackServer server(LoopbackServer::kSilent);
  IisAsyncUrlFetcher fetcher;
  // A fetch that cannot start is answered on the calling thread; one that is
  // cancelled, on the thread that closes its request. Neither may hold the
  // fetcher's lock while it answers: another thread can still use the
  // fetcher (Poll() takes the lock).
  std::atomic<bool> usable_in_failed_start{false};
  HoldingFetch cannot_start(NewContext(), false /* hold */);
  cannot_start.in_done = [&fetcher, &usable_in_failed_start]() {
    usable_in_failed_start =
        ReturnsWithin(5000, [&fetcher]() { fetcher.Poll(0); });
  };
  // With a Host header the fetcher does not parse the URL itself; WinHTTP
  // then refuses it before it opens anything.
  cannot_start.request_headers()->Add(HttpAttributes::kHost, "example.com");
  fetcher.Fetch("not a url", &handler_, &cannot_start);
  ASSERT_TRUE(cannot_start.entered.Wait(30000));
  EXPECT_TRUE(usable_in_failed_start.load());
  EXPECT_EQ(1, cannot_start.answers.load());
  EXPECT_FALSE(cannot_start.success());

  std::atomic<bool> usable_in_cancel{false};
  HoldingFetch cancelled(NewContext(), false /* hold */);
  cancelled.in_done = [&fetcher, &usable_in_cancel]() {
    usable_in_cancel = ReturnsWithin(5000, [&fetcher]() { fetcher.Poll(0); });
  };
  fetcher.Fetch(server.Url("/a.css"), &handler_, &cancelled);
  ASSERT_TRUE(RequestArrives(&server, cancelled.entered,
                             [&fetcher]() { return TakeDown(&fetcher); }));
  ASSERT_TRUE(ReturnsWithin(60000, [&fetcher]() { fetcher.ShutDown(); }));
  EXPECT_TRUE(usable_in_cancel.load());
  EXPECT_EQ(1, cancelled.answers.load());
}

TEST_F(IisAsyncUrlFetcherShutDownTest, AnAnswerCanStartTheNextFetch) {
  // The answer to one fetch starts another on the same thread, as a queue of
  // waiting fetches does: while the fetcher runs the new fetch is made, and
  // during a shutdown it is refused at once.
  LoopbackServer server(LoopbackServer::kAnswer);
  LoopbackServer silent(LoopbackServer::kSilent);
  IisAsyncUrlFetcher* fetcher = new IisAsyncUrlFetcher();
  HoldingFetch second(NewContext(), false /* hold */);
  HoldingFetch first(NewContext(), false /* hold */);
  first.in_done = [&]() {
    fetcher->Fetch(server.Url("/b.css"), &handler_, &second);
  };
  fetcher->Fetch(server.Url("/a.css"), &handler_, &first);
  ASSERT_TRUE(second.entered.Wait(30000));
  EXPECT_TRUE(second.success());
  EXPECT_EQ(1, first.answers.load());

  HoldingFetch refused(NewContext(), false /* hold */);
  HoldingFetch open(NewContext(), false /* hold */);
  open.in_done = [&]() {
    fetcher->Fetch(server.Url("/c.css"), &handler_, &refused);
  };
  fetcher->Fetch(silent.Url("/open.css"), &handler_, &open);
  ASSERT_TRUE(RequestArrives(&silent, open.entered,
                             [fetcher]() { return TakeDown(fetcher); }));
  ASSERT_TRUE(ReturnsWithin(60000, [fetcher]() {
    fetcher->ShutDown();
    delete fetcher;
  }));
  EXPECT_EQ(1, open.answers.load());
  EXPECT_EQ(1, refused.answers.load());
  EXPECT_FALSE(refused.success());
  EXPECT_EQ(1, second.answers.load());
}

TEST_F(IisAsyncUrlFetcherShutDownTest, FinishedFetchesAreCleanedUpAtTheEnd) {
  LoopbackServer server(LoopbackServer::kAnswer);
  IisAsyncUrlFetcher* fetcher = new IisAsyncUrlFetcher();
  HoldingFetch fetch(NewContext(), false /* hold */);
  fetcher->Fetch(server.Url("/a.css"), &handler_, &fetch);
  ASSERT_TRUE(fetch.entered.Wait(30000));
  // No further fetch follows; the fetcher is deleted without ShutDown().
  ASSERT_TRUE(ReturnsWithin(30000, [fetcher]() { delete fetcher; }));
  EXPECT_EQ(1, fetch.answers.load());
  EXPECT_TRUE(fetch.success());
}

TEST_F(IisAsyncUrlFetcherShutDownTest, ManyFetchesFinishingAroundShutDown) {
  // Fetches that have completed, are under way or are being answered when
  // the fetcher shuts down: each is answered once and the fetcher goes away
  // cleanly, round after round.
  LoopbackServer answering(LoopbackServer::kAnswer);
  LoopbackServer silent(LoopbackServer::kSilent);
  for (int round = 0; round < 20; ++round) {
    IisAsyncUrlFetcher* fetcher = new IisAsyncUrlFetcher();
    std::vector<std::unique_ptr<HoldingFetch>> fetches;
    for (int i = 0; i < 12; ++i) {
      fetches.emplace_back(new HoldingFetch(NewContext(), false /* hold */));
      const LoopbackServer& server = (i % 3 == 2) ? silent : answering;
      fetcher->Fetch(server.Url("/a.css"), &handler_, fetches.back().get());
    }
    if (round % 2 == 1) {
      Sleep(round);  // let a varying number of them complete first
    }
    ASSERT_TRUE(ReturnsWithin(60000, [fetcher]() {
      fetcher->ShutDown();
      delete fetcher;
    })) << round;
    for (const auto& fetch : fetches) {
      EXPECT_EQ(1, fetch->answers.load()) << round;
      EXPECT_TRUE(fetch->returned.load()) << round;
    }
  }
}

TEST_F(IisAsyncUrlFetcherShutDownTest, TwoFetchersShutDownIndependently) {
  LoopbackServer first_server(LoopbackServer::kSilent);
  LoopbackServer second_server(LoopbackServer::kSilent);
  IisAsyncUrlFetcher first;
  IisAsyncUrlFetcher second;
  HoldingFetch first_fetch(NewContext(), false /* hold */);
  HoldingFetch second_fetch(NewContext(), false /* hold */);
  first.Fetch(first_server.Url("/a.css"), &handler_, &first_fetch);
  second.Fetch(second_server.Url("/b.css"), &handler_, &second_fetch);
  auto take_both_down = [&first, &second]() {
    TakeDown(&first);
    return TakeDown(&second);
  };
  ASSERT_TRUE(
      RequestArrives(&first_server, first_fetch.entered, take_both_down));
  ASSERT_TRUE(
      RequestArrives(&second_server, second_fetch.entered, take_both_down));

  ASSERT_TRUE(ReturnsWithin(60000, [&first]() { first.ShutDown(); }));
  EXPECT_EQ(1, first_fetch.answers.load());
  // The other fetcher's fetch is left alone.
  EXPECT_EQ(0, second_fetch.answers.load());
  EXPECT_EQ(1, second.Poll(0));
  ASSERT_TRUE(ReturnsWithin(60000, [&second]() { second.ShutDown(); }));
  EXPECT_EQ(1, second_fetch.answers.load());
}

}  // namespace
}  // namespace net_instaweb

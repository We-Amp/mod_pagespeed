// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Tests for the server side of key-directory fetches: the startup check of
// the fetch settings (every FetchHttps token, proxies, trust anchors) and the
// dedicated curl transport, against the local HTTPS test server.

#include "pagespeed/system/key_directory_fetch.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/request_context.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/system/curl_test_certs.h"
#include "test/pagespeed/system/curl_test_server.h"

namespace net_instaweb {
namespace {

// Sets an environment variable (or clears it for nullptr) and restores the
// previous value on destruction.
class ScopedEnv {
 public:
  ScopedEnv(const char* name, const char* value) : name_(name) {
    const char* old = getenv(name);
    had_old_ = (old != nullptr);
    if (had_old_) old_ = old;
    if (value == nullptr) {
      unsetenv(name);
    } else {
      setenv(name, value, 1);
    }
  }
  ~ScopedEnv() {
    if (had_old_) {
      setenv(name_, old_.c_str(), 1);
    } else {
      unsetenv(name_);
    }
  }

 private:
  const char* name_;
  bool had_old_;
  GoogleString old_;
};

class NoEnvironmentProxy {
 private:
  ScopedEnv a_{"https_proxy", nullptr};
  ScopedEnv b_{"HTTPS_PROXY", nullptr};
  ScopedEnv c_{"all_proxy", nullptr};
  ScopedEnv d_{"ALL_PROXY", nullptr};
};

GoogleString WriteTempFile(StringPiece name, const char* content) {
  GoogleString path = StrCat(GTestTempDir(), "/", name);
  StdioFileSystem file_system;
  NullMessageHandler handler;
  EXPECT_TRUE(file_system.WriteFile(path.c_str(), content, &handler));
  return path;
}

TEST(RelaxingFetchHttpsTokenTest, EveryRelaxingTokenIsFound) {
  EXPECT_EQ("", RelaxingFetchHttpsToken(""));
  EXPECT_EQ("", RelaxingFetchHttpsToken("enable"));
  EXPECT_EQ("", RelaxingFetchHttpsToken("disable"));
  EXPECT_EQ("allow_self_signed",
            RelaxingFetchHttpsToken("enable,allow_self_signed"));
  EXPECT_EQ(
      "allow_unknown_certificate_authority",
      RelaxingFetchHttpsToken("enable,allow_unknown_certificate_authority"));
  EXPECT_EQ("allow_certificate_not_yet_valid",
            RelaxingFetchHttpsToken("enable,allow_certificate_not_yet_valid"));
  // Spacing and case do not hide a token; the first one is named.
  EXPECT_EQ("ALLOW_Self_Signed",
            RelaxingFetchHttpsToken(" enable , ALLOW_Self_Signed ,"
                                    "allow_certificate_not_yet_valid"));
  // A relaxing word of a future release counts as well.
  EXPECT_EQ("allow_anything", RelaxingFetchHttpsToken("allow_anything"));
}

// A token that merely contains a relaxing word is not one.
TEST(RelaxingFetchHttpsTokenTest, WholeTokensOnly) {
  EXPECT_EQ("", RelaxingFetchHttpsToken("disallow_self_signed_x"));
  EXPECT_EQ("", RelaxingFetchHttpsToken("enable,disallow_self_signed_x"));
  EXPECT_EQ("", RelaxingFetchHttpsToken("enable;allow_self_signed"
                                        "x_allow_self_signed"));
  EXPECT_EQ("", RelaxingFetchHttpsToken("enableallow_self_signed"));
}

TEST(CheckKeyDirectoryFetchTest, RelaxingSettingDisablesFetches) {
  NoEnvironmentProxy no_proxy;
  const char* const kRelaxing[] = {
      "enable,allow_self_signed",
      "enable,allow_unknown_certificate_authority",
      "enable,allow_certificate_not_yet_valid",
      "allow_self_signed,allow_unknown_certificate_authority",
  };
  for (const char* setting : kRelaxing) {
    SCOPED_TRACE(setting);
    KeyDirectoryFetchCheck check = CheckKeyDirectoryFetch(setting, "", "", "");
    EXPECT_FALSE(check.allowed());
    std::vector<GoogleString> lines = check.StartupLines();
    ASSERT_EQ(1u, lines.size());
    EXPECT_NE(GoogleString::npos,
              lines[0].find("key-directory fetches are disabled"));
    EXPECT_NE(GoogleString::npos, lines[0].find(check.refusing_token));
  }
}

TEST(CheckKeyDirectoryFetchTest, PlainSettingsAllowFetches) {
  NoEnvironmentProxy no_proxy;
  GoogleString ca_file = WriteTempFile("kdf_ca.pem", kTestCaCertPem);
  for (const char* setting :
       {"", "enable", "disable", "enable,disallow_self_signed_x"}) {
    SCOPED_TRACE(setting);
    KeyDirectoryFetchCheck check =
        CheckKeyDirectoryFetch(setting, "", ca_file, "");
    EXPECT_TRUE(check.allowed());
    EXPECT_FALSE(check.proxy_set);
    EXPECT_TRUE(check.ca_store_found);
    EXPECT_TRUE(check.StartupLines().empty());
  }
}

TEST(CheckKeyDirectoryFetchTest, ProxyIsNamedButFetchesGoDirect) {
  NoEnvironmentProxy no_proxy;
  GoogleString ca_file = WriteTempFile("kdf_ca_proxy.pem", kTestCaCertPem);
  KeyDirectoryFetchCheck check =
      CheckKeyDirectoryFetch("enable", "proxy.example:3128", ca_file, "");
  EXPECT_TRUE(check.allowed());
  EXPECT_TRUE(check.proxy_set);
  std::vector<GoogleString> lines = check.StartupLines();
  ASSERT_EQ(1u, lines.size());
  EXPECT_NE(GoogleString::npos, lines[0].find("go direct"));

  ScopedEnv env_proxy("https_proxy", "http://proxy.example:3128");
  EXPECT_TRUE(CheckKeyDirectoryFetch("enable", "", ca_file, "").proxy_set);
}

TEST(CheckKeyDirectoryFetchTest, TrustAnchorsMustBeReadable) {
  NoEnvironmentProxy no_proxy;
  GoogleString ca_file = WriteTempFile("kdf_ca_anchor.pem", kTestCaCertPem);
  GoogleString missing = StrCat(GTestTempDir(), "/kdf_no_such_file.pem");
  EXPECT_TRUE(CheckKeyDirectoryFetch("", "", ca_file, "").ca_store_found);
  EXPECT_TRUE(
      CheckKeyDirectoryFetch("", "", "", GTestTempDir()).ca_store_found);
  KeyDirectoryFetchCheck check = CheckKeyDirectoryFetch("", "", missing, "");
  EXPECT_FALSE(check.ca_store_found);
  EXPECT_TRUE(check.allowed());
  std::vector<GoogleString> lines = check.StartupLines();
  ASSERT_EQ(1u, lines.size());
  EXPECT_NE(GoogleString::npos, lines[0].find("SslCertFile"));
  EXPECT_FALSE(CheckKeyDirectoryFetch("", "", "", missing).ca_store_found);
}

// Nothing set: the check asks for the file that the fetches use. A directory
// alone does not make them work.
TEST(CheckKeyDirectoryFetchTest, NothingSetNeedsASystemCaFile) {
  NoEnvironmentProxy no_proxy;
  GoogleString missing = StrCat(GTestTempDir(), "/kdf_no_system_ca.pem");
  GoogleString ca_file = WriteTempFile("kdf_system_ca.pem", kTestCaCertPem);
  EXPECT_TRUE(CheckKeyDirectoryFetch("", "", "", "", {missing, ca_file})
                  .ca_store_found);
  KeyDirectoryFetchCheck check =
      CheckKeyDirectoryFetch("", "", "", "", {missing, GTestTempDir()});
  EXPECT_FALSE(check.ca_store_found);
  EXPECT_EQ(1u, check.StartupLines().size());
}

// A configured proxy and a missing CA store each give exactly one line, in
// that order; a refused setting gives only its own line.
TEST(CheckKeyDirectoryFetchTest, OneLinePerFinding) {
  NoEnvironmentProxy no_proxy;
  GoogleString missing = StrCat(GTestTempDir(), "/kdf_no_such_ca.pem");
  KeyDirectoryFetchCheck both =
      CheckKeyDirectoryFetch("enable", "proxy.example:3128", missing, "");
  std::vector<GoogleString> lines = both.StartupLines();
  ASSERT_EQ(2u, lines.size());
  EXPECT_NE(GoogleString::npos, lines[0].find("go direct"));
  EXPECT_EQ(GoogleString::npos, lines[0].find("SslCertFile"));
  EXPECT_NE(GoogleString::npos, lines[1].find("SslCertFile"));
  EXPECT_EQ(GoogleString::npos, lines[1].find("go direct"));
  for (const GoogleString& line : lines) {
    EXPECT_EQ(0u, line.find("Web Bot Auth: ")) << line;
  }

  KeyDirectoryFetchCheck refused = CheckKeyDirectoryFetch(
      "enable,allow_self_signed", "proxy.example:3128", missing, "");
  lines = refused.StartupLines();
  ASSERT_EQ(1u, lines.size());
  EXPECT_NE(GoogleString::npos,
            lines[0].find("key-directory fetches are disabled"));
}

// The statistic is 1 once a relaxing token turned fetches off, and stays 0
// for every other setting.
TEST(CheckKeyDirectoryFetchTest, DisabledStatistic) {
  NoEnvironmentProxy no_proxy;
  std::unique_ptr<ThreadSystem> thread_system(Platform::CreateThreadSystem());
  SimpleStats stats(thread_system.get());
  InitKeyDirectoryFetchStats(&stats);
  UpDownCounter* disabled = stats.GetUpDownCounter(kKeyDirectoryFetchDisabled);
  ASSERT_NE(nullptr, disabled);
  EXPECT_EQ(0, disabled->Get());
  for (const char* setting :
       {"", "enable", "disable", "enable,disallow_self_signed_x"}) {
    RecordKeyDirectoryFetchCheck(
        CheckKeyDirectoryFetch(setting, "proxy.example:3128", "", ""), &stats);
    EXPECT_EQ(0, disabled->Get()) << setting;
  }
  for (const char* setting : {"enable,allow_self_signed",
                              "enable,allow_unknown_certificate_authority",
                              "enable,allow_certificate_not_yet_valid"}) {
    SimpleStats fresh(thread_system.get());
    InitKeyDirectoryFetchStats(&fresh);
    RecordKeyDirectoryFetchCheck(CheckKeyDirectoryFetch(setting, "", "", ""),
                                 &fresh);
    EXPECT_EQ(1, fresh.GetUpDownCounter(kKeyDirectoryFetchDisabled)->Get())
        << setting;
    // A later allowed server does not clear it.
    RecordKeyDirectoryFetchCheck(CheckKeyDirectoryFetch("enable", "", "", ""),
                                 &fresh);
    EXPECT_EQ(1, fresh.GetUpDownCounter(kKeyDirectoryFetchDisabled)->Get());
  }
  // A null statistics object is ignored.
  RecordKeyDirectoryFetchCheck(
      CheckKeyDirectoryFetch("allow_self_signed", "", "", ""), nullptr);
}

// Collects a fetch's result; done() may be read from another thread.
class ResultFetch : public AsyncFetch {
 public:
  ResultFetch(const RequestContextPtr& ctx, AbstractMutex* mutex)
      : AsyncFetch(ctx), mutex_(mutex) {}
  bool HandleWrite(const StringPiece& content, MessageHandler*) override {
    content.AppendToString(&buffer_);
    return true;
  }
  bool HandleFlush(MessageHandler*) override { return true; }
  void HandleHeadersComplete() override {}
  void HandleDone(bool success) override {
    ScopedMutex lock(mutex_);
    success_ = success;
    done_ = true;
  }
  bool done() const {
    ScopedMutex lock(mutex_);
    return done_;
  }
  bool success() const {
    ScopedMutex lock(mutex_);
    return success_;
  }
  const GoogleString& buffer() const { return buffer_; }

 private:
  AbstractMutex* mutex_;
  GoogleString buffer_;
  bool success_ = false;
  bool done_ = false;
};

class CurlKeyDirectoryTransportTest : public ::testing::Test {
 protected:
  CurlKeyDirectoryTransportTest()
      : thread_system_(Platform::CreateThreadSystem()) {}

  // Fetches `url` pinned to `address` through a transport trusting
  // `ca_file`, and waits for it.
  void Fetch(const GoogleString& ca_file, const GoogleString& url,
             const char* address, int* status, GoogleString* body,
             bool* success) {
    CurlKeyDirectoryTransport transport(thread_system_.get(), &timer_,
                                        &handler_, ca_file, "");
    std::unique_ptr<AbstractMutex> mutex(thread_system_->NewMutex());
    ResultFetch fetch(
        RequestContext::NewTestRequestContext(thread_system_.get()),
        mutex.get());
    transport.FetchPinned(url, address, 5000, 5000, 64 * 1024, &handler_,
                          &fetch);
    for (int i = 0; i < 1000 && !fetch.done(); ++i) {
      timer_.SleepMs(10);
    }
    ASSERT_TRUE(fetch.done());
    *status = fetch.response_headers()->status_code();
    *body = fetch.buffer();
    *success = fetch.success();
    transport.ShutDown();
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  PosixTimer timer_;
  NullMessageHandler handler_;
};

// The transport reaches a name that does not resolve (pagespeed.test,
// RFC 6761) only over the pin, and ignores a proxy from the environment.
TEST_F(CurlKeyDirectoryTransportTest, FetchesOverThePinWithFullChecks) {
  ScopedEnv env_proxy("https_proxy", "http://127.0.0.1:1");
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  GoogleString ca_file =
      WriteTempFile("kdf_host_name.pem", kTestHostNameCertPem);
  GoogleString port = IntegerToString(server.port());
  int status = 0;
  GoogleString body;
  bool success = false;
  Fetch(ca_file, StrCat("https://pagespeed.test:", port, "/html"), "127.0.0.1",
        &status, &body, &success);
  EXPECT_TRUE(success);
  EXPECT_EQ(HttpStatus::kOK, status);
  EXPECT_EQ(0, body.compare(0, 15, "<!DOCTYPE html>"));

  // The same server under a name its certificate does not carry.
  Fetch(ca_file, StrCat("https://localhost:", port, "/html"), "127.0.0.1",
        &status, &body, &success);
  EXPECT_FALSE(success);
  EXPECT_TRUE(body.empty());
  server.ShutDown();
}

TEST_F(CurlKeyDirectoryTransportTest, UntrustedIssuerFails) {
  NoEnvironmentProxy no_proxy;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kSelfSigned,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  GoogleString ca_file = WriteTempFile("kdf_ca_issuer.pem", kTestCaCertPem);
  int status = 0;
  GoogleString body;
  bool success = true;
  Fetch(ca_file,
        StrCat("https://localhost:", IntegerToString(server.port()), "/html"),
        "127.0.0.1", &status, &body, &success);
  EXPECT_FALSE(success);
  EXPECT_TRUE(body.empty());
  server.ShutDown();
}

// The whole flow over the real transport: a name that resolves to loopback
// is refused before any connection, so the test server is never asked.
TEST_F(CurlKeyDirectoryTransportTest, LoopbackAnswerIsRefusedBeforeConnecting) {
  NoEnvironmentProxy no_proxy;
  class LoopbackResolver : public webbotauth::KeyDirectoryResolver {
   public:
    bool Resolve(const GoogleString& host,
                 std::vector<GoogleString>* addresses) override {
      addresses->push_back("127.0.0.1");
      return true;
    }
  } resolver;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  GoogleString ca_file = WriteTempFile("kdf_flow.pem", kTestHostNameCertPem);
  CurlKeyDirectoryTransport transport(thread_system_.get(), &timer_, &handler_,
                                      ca_file, "");
  webbotauth::KeyDirectoryFetchContext context;
  context.transport = &transport;
  context.resolver = &resolver;
  context.thread_system = thread_system_.get();
  context.timer = &timer_;
  context.handler = &handler_;
  const GoogleString origin =
      StrCat("https://pagespeed.test:", IntegerToString(server.port()));
  std::set<GoogleString> allow = {origin};
  GoogleString body;
  EXPECT_FALSE(webbotauth::FetchKeyDirectory(StrCat(origin, "/html"), allow,
                                             5000, 64 * 1024, context, &body));
  EXPECT_TRUE(body.empty());
  EXPECT_EQ(0, server.connections());
  transport.ShutDown();
  server.ShutDown();
}

// Connects to a loopback address in place of each public address the
// resolver gave, so the whole flow, address checks included, runs against
// local test servers.
class LoopbackMappingTransport : public webbotauth::KeyDirectoryTransport {
 public:
  LoopbackMappingTransport(webbotauth::KeyDirectoryTransport* real,
                           std::map<GoogleString, GoogleString> loopback)
      : real_(real), loopback_(std::move(loopback)) {}

  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override {
    asked_.push_back(address);
    real_->FetchPinned(url, loopback_[address], connect_timeout_ms, timeout_ms,
                       max_response_bytes, handler, fetch);
  }

  const std::vector<GoogleString>& asked() const { return asked_; }

 private:
  webbotauth::KeyDirectoryTransport* real_;
  std::map<GoogleString, GoogleString> loopback_;
  std::vector<GoogleString> asked_;
};

class TwoAddressResolver : public webbotauth::KeyDirectoryResolver {
 public:
  explicit TwoAddressResolver(std::vector<GoogleString> answer)
      : answer_(std::move(answer)) {}
  bool Resolve(const GoogleString& /*host*/,
               std::vector<GoogleString>* addresses) override {
    addresses->insert(addresses->end(), answer_.begin(), answer_.end());
    return true;
  }

 private:
  std::vector<GoogleString> answer_;
};

class KeyDirectoryAddressOrderTest : public CurlKeyDirectoryTransportTest {
 protected:
  // Runs the whole flow for https://pagespeed.test:<port>/html with
  // `answer` as the resolver's answer, each address mapped as `loopback`
  // says, trusting the host-name test certificate.
  bool FetchFlow(int port, std::vector<GoogleString> answer,
                 std::map<GoogleString, GoogleString> loopback,
                 std::vector<GoogleString>* asked, GoogleString* body,
                 int64_t timeout_ms = 5000) {
    GoogleString ca_file = WriteTempFile("kdf_order.pem", kTestHostNameCertPem);
    CurlKeyDirectoryTransport real(thread_system_.get(), &timer_, &handler_,
                                   ca_file, "");
    LoopbackMappingTransport transport(&real, std::move(loopback));
    TwoAddressResolver resolver(std::move(answer));
    webbotauth::KeyDirectoryFetchContext context;
    context.transport = &transport;
    context.resolver = &resolver;
    context.thread_system = thread_system_.get();
    context.timer = &timer_;
    context.handler = &handler_;
    const GoogleString origin =
        StrCat("https://pagespeed.test:", IntegerToString(port));
    std::set<GoogleString> allow = {origin};
    bool ok = webbotauth::FetchKeyDirectory(
        StrCat(origin, "/html"), allow, timeout_ms, size_t{64} * 1024, context,
        body);
    *asked = transport.asked();
    real.ShutDown();
    return ok;
  }
};

const char kFirst[] = "93.184.215.14";
const char kSecond[] = "93.184.215.15";

// The first address refuses the connection (nothing listens on 127.0.0.2);
// the second serves.
TEST_F(KeyDirectoryAddressOrderTest, RefusedAddressIsPassedOver) {
  NoEnvironmentProxy no_proxy;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  std::vector<GoogleString> asked;
  GoogleString body;
  EXPECT_TRUE(FetchFlow(server.port(), {kFirst, kSecond},
                        {{kFirst, "127.0.0.2"}, {kSecond, "127.0.0.1"}}, &asked,
                        &body));
  EXPECT_EQ(0, body.compare(0, 15, "<!DOCTYPE html>"));
  EXPECT_EQ(std::vector<GoogleString>({kFirst, kSecond}), asked);
  EXPECT_EQ(1, server.connections());
  server.ShutDown();
}

// Listens on 127.0.0.2 at `port` and never takes a connection: the TCP
// connection is made, and the TLS handshake after it gets no answer.
class SilentListener {
 public:
  explicit SilentListener(int port) : fd_(socket(AF_INET, SOCK_STREAM, 0)) {
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    addr.sin_addr.s_addr = htonl(0x7f000002);
    ok_ = fd_ >= 0 &&
          bind(fd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) ==
              0 &&
          listen(fd_, 8) == 0;
  }
  ~SilentListener() {
    if (fd_ >= 0) close(fd_);
  }
  bool ok() const { return ok_; }

 private:
  int fd_;
  bool ok_ = false;
};

// Nothing answers at the first address: the connection attempt there ends
// after its share of the time budget, and the second address serves within
// what is left.
TEST_F(KeyDirectoryAddressOrderTest, SilentAddressLeavesTimeForTheNext) {
  NoEnvironmentProxy no_proxy;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  SilentListener silent(server.port());
  ASSERT_TRUE(silent.ok());
  std::vector<GoogleString> asked;
  GoogleString body;
  const int64 start_ms = timer_.NowMonotonicMs();
  EXPECT_TRUE(FetchFlow(server.port(), {kFirst, kSecond},
                        {{kFirst, "127.0.0.2"}, {kSecond, "127.0.0.1"}}, &asked,
                        &body, 4000));
  EXPECT_LT(timer_.NowMonotonicMs() - start_ms, 4000);
  EXPECT_EQ(0, body.compare(0, 15, "<!DOCTYPE html>"));
  EXPECT_EQ(std::vector<GoogleString>({kFirst, kSecond}), asked);
  EXPECT_EQ(1, server.connections());
  server.ShutDown();
}

// The first address presents a certificate that does not verify: it is
// passed over, and nothing it sent is used.
TEST_F(KeyDirectoryAddressOrderTest, WrongCertificateIsPassedOver) {
  NoEnvironmentProxy no_proxy;
  CurlTestServer good(CurlTestServer::kHttps, CurlTestServer::kHostName,
                      thread_system_.get());
  ASSERT_TRUE(good.StartAndWait());
  CurlTestServer wrong(CurlTestServer::kHttps, CurlTestServer::kSelfSigned,
                       thread_system_.get());
  wrong.set_ipv4_listen(0x7f000002, good.port());  // 127.0.0.2, same port
  ASSERT_TRUE(wrong.StartAndWait());

  std::vector<GoogleString> asked;
  GoogleString body;
  EXPECT_TRUE(FetchFlow(good.port(), {kFirst, kSecond},
                        {{kFirst, "127.0.0.2"}, {kSecond, "127.0.0.1"}}, &asked,
                        &body));
  EXPECT_EQ(0, body.compare(0, 15, "<!DOCTYPE html>"));
  EXPECT_EQ(std::vector<GoogleString>({kFirst, kSecond}), asked);
  EXPECT_EQ(1, wrong.connections());
  EXPECT_EQ(1, good.connections());

  // With only the address whose certificate does not verify, the fetch
  // fails.
  body.clear();
  EXPECT_FALSE(
      FetchFlow(good.port(), {kFirst}, {{kFirst, "127.0.0.2"}}, &asked, &body));
  EXPECT_TRUE(body.empty());
  EXPECT_EQ(2, wrong.connections());
  EXPECT_EQ(1, good.connections());
  wrong.ShutDown();
  good.ShutDown();
}

}  // namespace
}  // namespace net_instaweb

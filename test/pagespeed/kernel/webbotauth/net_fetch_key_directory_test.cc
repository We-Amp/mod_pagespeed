// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Hermetic unit tests for key-directory fetches (net_fetch_key_directory):
// the ASCII form of the URL, the allowlist, the address checks on the
// resolver's answer, the address handed to the transport, and the response
// rules. A fake resolver and a fake transport stand in for the network; no
// socket is opened.

#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/platform.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

const char kUrl[] = "https://keys.example.com/.well-known/jwks.json";
const char kOrigin[] = "https://keys.example.com";
const int64_t kLookupMs = 2000;

// Answers every lookup with a fixed set of addresses and records the names
// it was asked for.
class FakeResolver : public KeyDirectoryResolver {
 public:
  explicit FakeResolver(std::vector<GoogleString> addresses)
      : addresses_(std::move(addresses)) {}
  void set_fails(bool fails) { fails_ = fails; }

  bool Resolve(const GoogleString& host,
               std::vector<GoogleString>* addresses) override {
    hosts_.push_back(host);
    if (fails_) return false;
    addresses->insert(addresses->end(), addresses_.begin(), addresses_.end());
    return true;
  }

  const std::vector<GoogleString>& hosts() const { return hosts_; }

 private:
  std::vector<GoogleString> addresses_;
  std::vector<GoogleString> hosts_;
  bool fails_ = false;
};

// Serves a canned response inline and records each URL and address it is
// handed.
class FakeTransport : public KeyDirectoryTransport {
 public:
  explicit FakeTransport(GoogleString body) : body_(std::move(body)) {}
  ~FakeTransport() override { CompleteHeld(); }
  void set_status(int status) { status_ = status; }
  void set_location(GoogleString location) { location_ = std::move(location); }
  // A fetch from `address` fails as a transfer the way a refused connection
  // or a failed certificate check does: here after writing a full 200
  // response, which must still not count.
  void fail_at(const GoogleString& address) { failing_.insert(address); }
  // A fetch from `address` does not complete until CompleteHeld().
  void hold_at(const GoogleString& address) { holding_.insert(address); }
  void CompleteHeld() {
    for (AsyncFetch* fetch : held_) fetch->Done(false);
    held_.clear();
  }

  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t /*timeout_ms*/, size_t /*max_response_bytes*/,
                   MessageHandler* handler, AsyncFetch* fetch) override {
    urls_.push_back(url);
    addresses_.push_back(address);
    if (holding_.count(address) != 0) {
      held_.push_back(fetch);
      return;
    }
    ResponseHeaders* headers = fetch->response_headers();
    headers->SetStatusAndReason(static_cast<HttpStatus::Code>(status_));
    if (!location_.empty()) {
      headers->Add("Location", location_);
    }
    fetch->Write(body_, handler);
    fetch->Done(failing_.count(address) == 0);
  }

  int calls() const { return static_cast<int>(urls_.size()); }
  const std::vector<GoogleString>& urls() const { return urls_; }
  const std::vector<GoogleString>& addresses() const { return addresses_; }

 private:
  GoogleString body_;
  int status_ = HttpStatus::kOK;
  GoogleString location_;
  std::set<GoogleString> failing_;
  std::set<GoogleString> holding_;
  std::vector<AsyncFetch*> held_;
  std::vector<GoogleString> urls_;
  std::vector<GoogleString> addresses_;
};

// base64url (no pad) of 32 zero bytes; the same trick as
// static_key_directory_test.cc.
const char kX[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

GoogleString OneKeyDoc() {
  return StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"only\",\"x\":"
      "\"",
      kX, "\"}]}");
}

std::set<GoogleString> Allow(const char* origin) {
  std::set<GoogleString> allow;
  allow.insert(origin);
  return allow;
}

TEST(KeyDirectoryAllowlistTest, OnlyHttpsOriginsInTheAllowlistPass) {
  std::set<GoogleString> allow = Allow(kOrigin);
  EXPECT_TRUE(IsAllowlistedHttpsUrl(kUrl, allow));
  // Case-insensitive host; an explicit default port is the same origin.
  EXPECT_TRUE(IsAllowlistedHttpsUrl("https://KEYS.EXAMPLE.COM/x", allow));
  EXPECT_TRUE(IsAllowlistedHttpsUrl("https://keys.example.com:443/x", allow));
  // Another port is another origin.
  EXPECT_FALSE(IsAllowlistedHttpsUrl("https://keys.example.com:8443/x", allow));
  // http (not https) is refused even if the host matches.
  EXPECT_FALSE(IsAllowlistedHttpsUrl("http://keys.example.com/x", allow));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("https://other.example.com/x", allow));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("keys.example.com", allow));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("", allow));
  EXPECT_FALSE(IsAllowlistedHttpsUrl(kUrl, std::set<GoogleString>()));
}

// A host is compared, resolved and fetched in its ASCII (punycode) form.
// With the googleurl parser an internationalized host is not a valid URL, so
// it is refused there.
TEST(KeyDirectoryAsciiTest, UnicodeHostTakesItsPunycodeForm) {
  GoogleString ascii;
  const char kUnicodeUrl[] =
      "https://b\xC3\xBC"
      "cher.example/jwks";
  if (UrlBackendIsAda()) {
    ASSERT_TRUE(AsciiKeyDirectoryUrl(kUnicodeUrl, &ascii));
    EXPECT_EQ("https://xn--bcher-kva.example/jwks", ascii);
    EXPECT_TRUE(IsAllowlistedHttpsUrl("https://xn--bcher-kva.example/jwks",
                                      Allow("https://b\xC3\xBC"
                                            "cher.example")));
  } else {
    EXPECT_FALSE(AsciiKeyDirectoryUrl(kUnicodeUrl, &ascii));
  }
  ASSERT_TRUE(
      AsciiKeyDirectoryUrl("https://xn--bcher-kva.example/jwks", &ascii));
  EXPECT_EQ("https://xn--bcher-kva.example/jwks", ascii);
}

TEST(KeyDirectoryPrepareTest, PublicAnswerIsPinned) {
  FakeResolver resolver(
      {"93.184.215.14", "2606:2800:21f:cb07:6820:80da:af6b:8b2c"});
  GoogleString url;
  std::vector<GoogleString> address;
  ASSERT_TRUE(PrepareKeyDirectoryFetch(kUrl, Allow(kOrigin), &resolver,
                                       kLookupMs, &url, &address));
  EXPECT_EQ(kUrl, url);
  // Every checked address, in the resolver's order.
  ASSERT_EQ(2u, address.size());
  EXPECT_EQ("93.184.215.14", address[0]);
  EXPECT_EQ("2606:2800:21f:cb07:6820:80da:af6b:8b2c", address[1]);
  ASSERT_EQ(1u, resolver.hosts().size());
  EXPECT_EQ("keys.example.com", resolver.hosts()[0]);
}

// Every answer that holds a non-public address is refused, as is an empty
// answer or a failed lookup.
TEST(KeyDirectoryPrepareTest, NonPublicAnswersAreRefused) {
  const std::vector<std::vector<GoogleString>> answers = {
      {},
      {"127.0.0.1"},
      {"10.1.2.3"},
      {"172.16.0.1"},
      {"192.168.1.1"},
      {"100.64.0.1"},
      {"169.254.169.254"},
      {"100.100.100.200"},
      {"0.0.0.0"},
      {"::1"},
      {"fe80::1"},
      {"fc00::1"},
      {"fd00:ec2::254"},
      {"::ffff:10.0.0.1"},
      {"::ffff:93.184.215.14"},
      {"93.184.215.14", "10.0.0.1"},
      {"10.0.0.1", "93.184.215.14"},
      {"not-an-address"},
  };
  for (const std::vector<GoogleString>& answer : answers) {
    SCOPED_TRACE(answer.empty() ? GoogleString("(empty)") : answer[0]);
    FakeResolver resolver(answer);
    GoogleString url;
    std::vector<GoogleString> address;
    EXPECT_FALSE(PrepareKeyDirectoryFetch(kUrl, Allow(kOrigin), &resolver,
                                          kLookupMs, &url, &address));
  }
  FakeResolver failing({"93.184.215.14"});
  failing.set_fails(true);
  GoogleString url;
  std::vector<GoogleString> address;
  EXPECT_FALSE(PrepareKeyDirectoryFetch(kUrl, Allow(kOrigin), &failing,
                                        kLookupMs, &url, &address));
}

TEST(KeyDirectoryPrepareTest, AddressLiteralHostsSkipTheLookup) {
  FakeResolver resolver({"10.0.0.1"});
  GoogleString url;
  std::vector<GoogleString> address;
  ASSERT_TRUE(PrepareKeyDirectoryFetch("https://93.184.215.14/jwks",
                                       Allow("https://93.184.215.14"),
                                       &resolver, kLookupMs, &url, &address));
  ASSERT_EQ(1u, address.size());
  EXPECT_EQ("93.184.215.14", address[0]);
  EXPECT_FALSE(PrepareKeyDirectoryFetch("https://127.0.0.1/jwks",
                                        Allow("https://127.0.0.1"), &resolver,
                                        kLookupMs, &url, &address));
  EXPECT_FALSE(PrepareKeyDirectoryFetch("https://169.254.169.254/jwks",
                                        Allow("https://169.254.169.254"),
                                        &resolver, kLookupMs, &url, &address));
  EXPECT_TRUE(resolver.hosts().empty());
}

TEST(KeyDirectoryPrepareTest, RefusedBeforeAnyLookup) {
  FakeResolver resolver({"93.184.215.14"});
  GoogleString url;
  std::vector<GoogleString> address;
  // Empty allowlist, off-allowlist URL, http, a metadata host name, and a
  // URL with user information.
  EXPECT_FALSE(PrepareKeyDirectoryFetch(kUrl, std::set<GoogleString>(),
                                        &resolver, kLookupMs, &url, &address));
  EXPECT_FALSE(PrepareKeyDirectoryFetch("https://other.example.com/jwks",
                                        Allow(kOrigin), &resolver, kLookupMs,
                                        &url, &address));
  EXPECT_FALSE(PrepareKeyDirectoryFetch("http://keys.example.com/jwks",
                                        Allow("http://keys.example.com"),
                                        &resolver, kLookupMs, &url, &address));
  EXPECT_FALSE(
      PrepareKeyDirectoryFetch("https://metadata.google.internal/jwks",
                               Allow("https://metadata.google.internal"),
                               &resolver, kLookupMs, &url, &address));
  EXPECT_FALSE(PrepareKeyDirectoryFetch("https://user@keys.example.com/jwks",
                                        Allow(kOrigin), &resolver, kLookupMs,
                                        &url, &address));
  EXPECT_TRUE(resolver.hosts().empty());
}

class KeyDirectoryFetchTest : public ::testing::Test {
 protected:
  KeyDirectoryFetchTest()
      : thread_system_(Platform::CreateThreadSystem()),
        resolver_({"93.184.215.14"}),
        transport_(OneKeyDoc()) {
    context_.transport = &transport_;
    context_.resolver = &resolver_;
    context_.thread_system = thread_system_.get();
    context_.timer = &timer_;
    context_.handler = &handler_;
  }

  bool Fetch(GoogleString* body, size_t max_bytes = 4096,
             int64_t timeout_ms = 5000) {
    return FetchKeyDirectory(kUrl, Allow(kOrigin), timeout_ms, max_bytes,
                             context_, body);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  PosixTimer timer_;
  NullMessageHandler handler_;
  FakeResolver resolver_;
  FakeTransport transport_;
  KeyDirectoryFetchContext context_;
};

TEST_F(KeyDirectoryFetchTest, OkResponseIsReturned) {
  GoogleString body;
  ASSERT_TRUE(Fetch(&body));
  EXPECT_EQ(OneKeyDoc(), body);
  ASSERT_EQ(1, transport_.calls());
  EXPECT_EQ(kUrl, transport_.urls()[0]);
  EXPECT_EQ("93.184.215.14", transport_.addresses()[0]);
}

TEST_F(KeyDirectoryFetchTest, NonPublicAnswerNeverReachesTheTransport) {
  FakeResolver loopback({"127.0.0.1"});
  context_.resolver = &loopback;
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
  EXPECT_EQ(0, transport_.calls());
}

TEST_F(KeyDirectoryFetchTest, NonOkResponseIsRejected) {
  transport_.set_status(HttpStatus::kInternalServerError);
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
  EXPECT_EQ(1, transport_.calls());
}

// A redirect, here to a link-local address, is never followed: its target is
// not fetched and the lookup fails.
TEST_F(KeyDirectoryFetchTest, RedirectIsNotFollowed) {
  transport_.set_status(HttpStatus::kFound);
  transport_.set_location("https://169.254.169.254/latest/");
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
  EXPECT_EQ(1, transport_.calls());
}

TEST_F(KeyDirectoryFetchTest, OversizedBodyIsRejected) {
  GoogleString body;
  EXPECT_FALSE(Fetch(&body, OneKeyDoc().size() - 1));
}

TEST_F(KeyDirectoryFetchTest, MissingTransportFails) {
  context_.transport = nullptr;
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
}

TEST_F(KeyDirectoryFetchTest, NetFetchKeyDirectoryUsesTheSameFlow) {
  NetFetchKeyDirectory::Options opts;
  opts.host_allowlist = Allow(kOrigin);
  opts.host_to_directory_url["keys.example.com"] = kUrl;
  NetFetchKeyDirectory dir(context_, opts);
  EXPECT_EQ(KeyLookupResult::kFound,
            dir.GetKey("keys.example.com", "only", 0).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            dir.GetKey("keys.example.com", "other", 0).status);
  // An unmapped host fails without a fetch.
  EXPECT_EQ(KeyLookupResult::kError,
            dir.GetKey("unmapped.example.com", "only", 0).status);
  EXPECT_EQ(2, transport_.calls());

  FakeResolver loopback({"127.0.0.1"});
  KeyDirectoryFetchContext local = context_;
  local.resolver = &loopback;
  NetFetchKeyDirectory refused(local, opts);
  EXPECT_EQ(KeyLookupResult::kError,
            refused.GetKey("keys.example.com", "only", 0).status);
  EXPECT_EQ(2, transport_.calls());
}

// The checked addresses are tried in order: one that gives no response
// (refused, or a failed certificate check) is passed over, and its response
// is never used.
TEST_F(KeyDirectoryFetchTest, NextAddressAfterNoResponse) {
  FakeResolver two({"93.184.215.14", "93.184.215.15"});
  context_.resolver = &two;
  transport_.fail_at("93.184.215.14");
  GoogleString body;
  ASSERT_TRUE(Fetch(&body));
  EXPECT_EQ(OneKeyDoc(), body);
  ASSERT_EQ(2, transport_.calls());
  EXPECT_EQ("93.184.215.14", transport_.addresses()[0]);
  EXPECT_EQ("93.184.215.15", transport_.addresses()[1]);
  EXPECT_EQ(kUrl, transport_.urls()[1]);
}

TEST_F(KeyDirectoryFetchTest, NoAddressAnswers) {
  FakeResolver two({"93.184.215.14", "93.184.215.15"});
  context_.resolver = &two;
  transport_.fail_at("93.184.215.14");
  transport_.fail_at("93.184.215.15");
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
  EXPECT_TRUE(body.empty());
  EXPECT_EQ(2, transport_.calls());
}

// A response from a verified server, whatever its status, ends the fetch.
TEST_F(KeyDirectoryFetchTest, AnyResponseEndsTheFetch) {
  FakeResolver two({"93.184.215.14", "93.184.215.15"});
  context_.resolver = &two;
  transport_.set_status(HttpStatus::kNotFound);
  GoogleString body;
  EXPECT_FALSE(Fetch(&body));
  EXPECT_EQ(1, transport_.calls());
}

// One time budget covers every address: one that uses it all up leaves
// nothing for the next.
TEST_F(KeyDirectoryFetchTest, OneTimeBudgetForAllAddresses) {
  FakeResolver two({"93.184.215.14", "93.184.215.15"});
  context_.resolver = &two;
  transport_.hold_at("93.184.215.14");
  GoogleString body;
  const int64_t start_ms = timer_.NowMonotonicMs();
  EXPECT_FALSE(Fetch(&body, 4096, 100));
  EXPECT_LT(timer_.NowMonotonicMs() - start_ms, 2000);
  EXPECT_EQ(1, transport_.calls());
  transport_.CompleteHeld();
}

// Counts warnings; may be called from any thread.
class CountingHandler : public NullMessageHandler {
 public:
  int warnings() const { return warnings_.load(); }

 protected:
  void MessageVImpl(MessageType type, const char* /*msg*/,
                    va_list /*args*/) override {
    if (type == kWarning) ++warnings_;
  }
  void MessageSImpl(MessageType type,
                    const GoogleString& /*message*/) override {
    if (type == kWarning) ++warnings_;
  }

 private:
  std::atomic<int> warnings_{0};
};

// Answers with one public address, after Release() when it was told to
// block.
class SlowResolver : public KeyDirectoryResolver {
 public:
  explicit SlowResolver(bool block) : block_(block) {}

  bool Resolve(const GoogleString& /*host*/,
               std::vector<GoogleString>* addresses) override {
    std::unique_lock<std::mutex> lock(mutex_);
    ++calls_;
    released_.wait(lock, [this] { return !block_; });
    addresses->push_back("93.184.215.14");
    return true;
  }

  void Release() {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      block_ = false;
    }
    released_.notify_all();
  }

  int calls() {
    std::lock_guard<std::mutex> lock(mutex_);
    return calls_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable released_;
  bool block_;
  int calls_ = 0;
};

// Waits until `resolver` is held only by the test and `others` more owners:
// the helper thread that also held it has ended.
void WaitForHelperThread(const std::shared_ptr<SlowResolver>& resolver,
                         int others) {
  for (int i = 0; i < 1000 && resolver.use_count() > 1 + others; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  EXPECT_EQ(1 + others, resolver.use_count());
}

class BoundedResolverTest : public ::testing::Test {
 protected:
  BoundedResolverTest() : thread_system_(Platform::CreateThreadSystem()) {}

  std::unique_ptr<ThreadSystem> thread_system_;
  PosixTimer timer_;
  CountingHandler handler_;
};

TEST_F(BoundedResolverTest, AnswersLikeTheBlockingResolver) {
  auto slow = std::make_shared<SlowResolver>(false);
  BoundedKeyDirectoryResolver bounded(slow, thread_system_.get(), &handler_,
                                      2000);
  std::vector<GoogleString> found;
  ASSERT_TRUE(bounded.Resolve("keys.example.com", &found));
  ASSERT_EQ(1u, found.size());
  EXPECT_EQ("93.184.215.14", found[0]);
  EXPECT_EQ(0, handler_.warnings());
}

// A lookup that does not end in time fails the caller after the limit; its
// late answer is dropped, later lookups wait for it and fail too, only one
// thread runs for it, and one warning is logged.
TEST_F(BoundedResolverTest, SlowLookupIsCutOff) {
  auto slow = std::make_shared<SlowResolver>(true);
  BoundedKeyDirectoryResolver bounded(slow, thread_system_.get(), &handler_,
                                      2000);
  std::vector<GoogleString> found;
  int64_t start_ms = timer_.NowMonotonicMs();
  EXPECT_FALSE(bounded.ResolveWithin("keys.example.com", 50, &found));
  EXPECT_LT(timer_.NowMonotonicMs() - start_ms, 1000);
  EXPECT_TRUE(found.empty());
  for (int i = 0; i < 3; ++i) {
    EXPECT_FALSE(bounded.ResolveWithin("keys.example.com", 20, &found));
  }
  EXPECT_TRUE(found.empty());
  EXPECT_EQ(1, slow->calls());
  EXPECT_EQ(1, handler_.warnings());

  // Once the stuck lookup ends, lookups work again; its answer never reaches
  // the caller that gave up on it.
  slow->Release();
  ASSERT_TRUE(bounded.ResolveWithin("keys.example.com", 5000, &found));
  EXPECT_EQ(1u, found.size());
  EXPECT_EQ(2, slow->calls());
  EXPECT_EQ(1, handler_.warnings());
  WaitForHelperThread(slow, 1);
}

// The helper thread may outlive the resolver that started it.
TEST_F(BoundedResolverTest, LookupOutlivesTheResolver) {
  auto slow = std::make_shared<SlowResolver>(true);
  {
    BoundedKeyDirectoryResolver bounded(slow, thread_system_.get(), &handler_,
                                        2000);
    std::vector<GoogleString> found;
    EXPECT_FALSE(bounded.ResolveWithin("keys.example.com", 20, &found));
  }
  slow->Release();
  WaitForHelperThread(slow, 0);
  EXPECT_EQ(1, slow->calls());
}

// FetchKeyDirectory's time budget bounds the name lookup.
TEST_F(KeyDirectoryFetchTest, SlowLookupUsesTheTimeBudget) {
  auto slow = std::make_shared<SlowResolver>(true);
  BoundedKeyDirectoryResolver bounded(slow, thread_system_.get(), &handler_,
                                      5000);
  context_.resolver = &bounded;
  GoogleString body;
  const int64_t start_ms = timer_.NowMonotonicMs();
  EXPECT_FALSE(Fetch(&body, 4096, 100));
  EXPECT_LT(timer_.NowMonotonicMs() - start_ms, 2000);
  EXPECT_EQ(0, transport_.calls());
  slow->Release();
  WaitForHelperThread(slow, 1);
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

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

#include "pagespeed/system/curl_url_async_fetcher.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/url_async_fetcher_stats.h"
#include "net/instaweb/public/global_constants.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/system_ca_file.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/system/curl_test_certs.h"
#include "test/pagespeed/system/curl_test_server.h"
#include "test/pagespeed/system/tcp_server_thread_for_testing_posix.h"

namespace net_instaweb {

namespace {
const int kFetcherTimeoutMs = 5 * 1000;

// Sets an environment variable and restores its previous value on
// destruction, so that a test that fails early leaves no trace.
class ScopedEnv {
 public:
  ScopedEnv(const char* name, const GoogleString& value) : name_(name) {
    const char* old = getenv(name);
    had_old_ = (old != nullptr);
    if (had_old_) {
      old_ = old;
    }
    setenv(name, value.c_str(), 1);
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

const int kModpagespeedSite = 0;
const int kGoogleFavicon = 1;
const int kGoogleLogo = 2;
const int kCgiSlowJs = 3;
// index 4 is beacon
const int kConnectionRefused = 5;
const int kNoContent = 6;

// Note: We do not subclass StringAsyncFetch because we want to lock access
// to done_.
class CurlTestFetch : public AsyncFetch {
 public:
  explicit CurlTestFetch(const RequestContextPtr& ctx, AbstractMutex* mutex)
      : AsyncFetch(ctx), mutex_(mutex), success_(false), done_(false) {}
  ~CurlTestFetch() override {}

  bool HandleWrite(const StringPiece& content,
                   MessageHandler* handler) override {
    content.AppendToString(&buffer_);
    return true;
  }
  bool HandleFlush(MessageHandler* handler) override { return true; }
  void HandleHeadersComplete() override {}
  void HandleDone(bool success) override {
    ScopedMutex lock(mutex_);
    EXPECT_FALSE(done_);
    success_ = success;
    done_ = true;
  }

  const GoogleString& buffer() const { return buffer_; }
  bool success() const { return success_; }
  bool IsDone() const {
    ScopedMutex lock(mutex_);
    return done_;
  }

  void Reset() override {
    ScopedMutex lock(mutex_);
    AsyncFetch::Reset();
    done_ = false;
    success_ = false;
    response_headers()->Clear();
  }

 private:
  AbstractMutex* mutex_;
  GoogleString buffer_;
  bool success_;
  bool done_;

  CurlTestFetch(const CurlTestFetch&) = delete;
  CurlTestFetch& operator=(const CurlTestFetch&) = delete;
};

// Clears the proxy variables libcurl reads, so a fetch that must go direct is
// not affected by the environment of the machine running the test.
class ScopedNoEnvironmentProxy {
 public:
  ScopedNoEnvironmentProxy()
      : https_proxy_("https_proxy", ""),
        https_proxy_upper_("HTTPS_PROXY", ""),
        all_proxy_("all_proxy", ""),
        all_proxy_upper_("ALL_PROXY", "") {}

 private:
  ScopedEnv https_proxy_;
  ScopedEnv https_proxy_upper_;
  ScopedEnv all_proxy_;
  ScopedEnv all_proxy_upper_;
};

// A Timer whose wall clock runs backward: every NowUs() reading is one second
// earlier than the previous one, as if the host clock were being stepped back
// repeatedly. The monotonic clock is the real one.
class BackwardWallClockTimer : public Timer {
 public:
  int64 NowUs() const override {
    return real_.NowUs() - kStepBackUs * (++wall_reads_);
  }
  // A fake monotonic clock that advances a known 50 ms per reading, so the
  // test can tell a monotonic duration from one clamped up from a negative
  // wall-clock delta.
  int64 NowMonotonicUs() const override {
    return kMonotonicStepUs * (++monotonic_reads_);
  }
  void SleepUs(int64 us) override { real_.SleepUs(us); }

 private:
  static const int64 kStepBackUs = 1000 * 1000;
  static const int64 kMonotonicStepUs = 50 * 1000;
  PosixTimer real_;
  mutable std::atomic<int64> wall_reads_{0};
  mutable std::atomic<int64> monotonic_reads_{0};
};

// Same backward-running wall clock, but with no independent monotonic source:
// NowMonotonicUs() falls back to NowUs(), like any Timer that does not
// override it.
class WallClockOnlyBackwardTimer : public BackwardWallClockTimer {
 public:
  int64 NowMonotonicUs() const override { return NowUs(); }
};

// A real-time Timer that, once armed, shuts the given fetcher down from
// inside its next clock reading. The fetcher reads the clock while it sets up
// a new fetch, so this lands a ShutDown() between StartFetch()'s first
// shutdown check and the point where the fetch is queued for the poll thread.
class ShutDownOnNextReadTimer : public Timer {
 public:
  int64 NowUs() const override { return real_.NowUs(); }
  int64 NowMonotonicUs() const override {
    CurlUrlAsyncFetcher* fetcher = armed_fetcher_.exchange(nullptr);
    if (fetcher != nullptr) {
      fetcher->ShutDown();
    }
    return real_.NowMonotonicUs();
  }
  void SleepUs(int64 us) override { real_.SleepUs(us); }

  void Arm(CurlUrlAsyncFetcher* fetcher) { armed_fetcher_ = fetcher; }

 private:
  PosixTimer real_;
  mutable std::atomic<CurlUrlAsyncFetcher*> armed_fetcher_{nullptr};
};

}  // namespace

class CurlUrlAsyncFetcherTest : public ::testing::Test {
 protected:
  CurlUrlAsyncFetcherTest()
      : thread_system_(Platform::CreateThreadSystem()),
        message_handler_(thread_system_->NewMutex()),
        fetcher_timeout_ms_(FetcherTimeoutMs()) {
    // The fetcher logs every completion, timeouts included, through this
    // handler; quiet keeps those messages in memory (Dump() below still
    // answers) so a log-file write cannot stall the poll thread that is
    // delivering a timeout past WaitTillDone's deadline on a host whose
    // disk is contended (issue #319).
    message_handler_.set_quiet();
  }

  void SetUp() override { SetUpWithProxy(""); }

  static int64 FetcherTimeoutMs() { return kFetcherTimeoutMs; }

  // Writes the embedded test-CA PEM to a temp file and returns its path, so
  // it can be handed to libcurl as CAINFO. The file lives under the gtest temp
  // dir and is reused across this fixture instance.
  const GoogleString& TestCaFile() {
    if (test_ca_file_.empty()) {
      test_ca_file_ = StrCat(GTestTempDir(), "/curl_test_ca.pem");
      StdioFileSystem file_system;
      NullMessageHandler handler;
      file_system.WriteFile(test_ca_file_.c_str(), kTestCaCertPem, &handler);
    }
    return test_ca_file_;
  }

  void SetUpWithProxy(const char* proxy) {
    // Stand up the hermetic local servers. All test traffic is served from
    // 127.0.0.1 on ephemeral ports -- no public-internet dependency.
    http_server_ = std::make_unique<CurlTestServer>(CurlTestServer::kHttp,
                                                    CurlTestServer::kTrustedCa,
                                                    thread_system_.get());
    ASSERT_TRUE(http_server_->StartAndWait());
    https_ca_server_ = std::make_unique<CurlTestServer>(
        CurlTestServer::kHttps, CurlTestServer::kTrustedCa,
        thread_system_.get());
    ASSERT_TRUE(https_ca_server_->StartAndWait());
    https_self_signed_server_ = std::make_unique<CurlTestServer>(
        CurlTestServer::kHttps, CurlTestServer::kSelfSigned,
        thread_system_.get());
    ASSERT_TRUE(https_self_signed_server_->StartAndWait());

    // test_host_ drives the http:// URLs the tests build via StrCat.
    test_host_ = http_server_->host_port();
    https_host_ = https_ca_server_->host_port();
    GoogleString fetch_test_domain = StrCat("//", test_host_);

    timer_.reset(Platform::CreateTimer());
    statistics_ = std::make_unique<SimpleStats>(thread_system_.get());
    CurlUrlAsyncFetcher::InitStats(statistics_.get());
    curl_fetcher_ = std::make_unique<CurlUrlAsyncFetcher>(
        proxy, thread_system_.get(), statistics_.get(), timer_.get(),
        fetcher_timeout_ms_, &message_handler_);
    mutex_.reset(thread_system_->NewMutex());

    // Local-server endpoints (httpbin-equivalent), all on 127.0.0.1.
    // kModpagespeedSite (0): HTML page
    AddTestUrl(StrCat("http:", fetch_test_domain, "/html"), "<!DOCTYPE html>");
    // kGoogleFavicon (1): PNG image
    GoogleString png_path = StrCat(fetch_test_domain, "/image/png");
    static const char kPngHead[] = "\x89PNG";
    favicon_head_.append(kPngHead, 4);
    // The HTTPS favicon URL points at the trusted-CA HTTPS server.
    https_favicon_url_ = StrCat("https://", https_host_, "/image/png");
    AddTestUrl(StrCat("http:", png_path), favicon_head_);
    // kGoogleLogo (2): JPEG image
    AddTestUrl(StrCat("http:", fetch_test_domain, "/image/jpeg"),
               "\xff\xd8\xff");
    // kCgiSlowJs (3): Delayed response. The local /delay endpoint holds the
    // connection open far longer than fetcher_timeout_ms_ (5s) so TestTimeout
    // reliably observes our timeout fire first; the only other caller
    // (TestShutdownWithActiveFetches) cancels before the delay matters.
    AddTestUrl(StrCat("http:", fetch_test_domain, "/delay/30"), "{");
    // index 4: beacon
    AddTestUrl(StrCat("http:", fetch_test_domain, "/get?ets=42"), "");
    // kConnectionRefused (5)
    AddTestUrl("http://127.0.0.1:1023/refused.jpg", "");
    // kNoContent (6)
    AddTestUrl(StrCat("http:", fetch_test_domain, "/status/204"), "");

    // Trust the embedded test CA so the trusted-CA HTTPS server's leaf
    // validates in the "succeeds" cases. (No SSL_CERT_DIR/FILE env handling:
    // the test is fully self-contained and must not pick up host CA state.)
    curl_fetcher_->SetSslCertificatesFile(TestCaFile());

    statistics_->GetUpDownCounter(CurlStats::kCurlFetchLastCheckTimestampMs)
        ->Set(timer_->NowMs());
  }

  void TearDown() override {
    if (curl_fetcher_ != nullptr) {
      curl_fetcher_->ShutDown();
      curl_fetcher_.reset(nullptr);
    }
    if (http_server_ != nullptr) {
      http_server_->ShutDown();
      http_server_.reset(nullptr);
    }
    if (https_ca_server_ != nullptr) {
      https_ca_server_->ShutDown();
      https_ca_server_.reset(nullptr);
    }
    if (https_self_signed_server_ != nullptr) {
      https_self_signed_server_->ShutDown();
      https_self_signed_server_.reset(nullptr);
    }
    timer_.reset(nullptr);
    STLDeleteElements(&fetches_);
  }

  int AddTestUrl(const GoogleString& url, const GoogleString& content_start) {
    urls_.push_back(url);
    content_starts_.push_back(content_start);
    int index = fetches_.size();
    fetches_.push_back(new CurlTestFetch(
        RequestContext::NewTestRequestContext(thread_system_.get()),
        mutex_.get()));
    return index;
  }

  void StartFetch(int idx) {
    fetches_[idx]->Reset();
    curl_fetcher_->Fetch(urls_[idx], &message_handler_, fetches_[idx]);
  }

  // Starts fetch `idx` with CurlUrlAsyncFetcher::FetchPinned().
  void StartPinnedFetch(int idx, StringPiece address) {
    fetches_[idx]->Reset();
    curl_fetcher_->FetchPinned(urls_[idx], address, 0 /* timeout_ms */,
                               0 /* max_response_body_bytes */,
                               &message_handler_, fetches_[idx]);
  }

  // Waits for fetch `idx` and expects it to have failed without content.
  void ExpectPinnedFetchFails(int idx) {
    ASSERT_EQ(1, WaitTillDone(idx, idx));
    EXPECT_FALSE(fetches_[idx]->success()) << urls_[idx];
    EXPECT_EQ(HttpStatus::kNotFound, response_headers(idx)->status_code())
        << urls_[idx];
    EXPECT_STREQ("", contents(idx)) << urls_[idx];
  }

  // Writes `pem` to a file under the test temp dir and returns its path.
  GoogleString WritePem(StringPiece name, const char* pem) {
    GoogleString path = StrCat(GTestTempDir(), "/", name);
    StdioFileSystem file_system;
    NullMessageHandler handler;
    EXPECT_TRUE(file_system.WriteFile(path.c_str(), pem, &handler));
    return path;
  }

  void StartFetches(size_t first, size_t last) {
    for (size_t idx = first; idx <= last; ++idx) {
      StartFetch(idx);
    }
  }

  int ActiveFetches() {
    return statistics_->GetUpDownCounter(CurlStats::kCurlFetchActiveCount)
        ->Get();
  }

  int CountCompletedFetches(size_t first, size_t last) {
    int completed = 0;
    for (size_t idx = first; idx <= last; ++idx) {
      if (fetches_[idx]->IsDone()) {
        ++completed;
      }
    }
    return completed;
  }

  void ValidateFetches(size_t first, size_t last) {
    for (size_t idx = first; idx <= last; ++idx) {
      ASSERT_TRUE(fetches_[idx]->IsDone());
      EXPECT_TRUE(fetches_[idx]->success());

      if (content_starts_[idx].empty()) {
        EXPECT_TRUE(contents(idx).empty());
        EXPECT_EQ(HttpStatus::kNoContent, response_headers(idx)->status_code());
      } else {
        EXPECT_LT(static_cast<size_t>(0), contents(idx).size()) << urls_[idx];
        EXPECT_EQ(HttpStatus::kOK, response_headers(idx)->status_code())
            << urls_[idx];
      }
      EXPECT_STREQ(content_starts_[idx],
                   contents(idx).substr(0, content_starts_[idx].size()));
    }
  }

  void ValidateMonitoringStats(int64 expect_success, int64 expect_failure) {
    EXPECT_EQ(
        expect_success,
        statistics_->GetVariable(CurlStats::kCurlFetchUltimateSuccess)->Get());
    EXPECT_EQ(
        expect_failure,
        statistics_->GetVariable(CurlStats::kCurlFetchUltimateFailure)->Get());
  }

  // Waits until every fetch in [first, last] reports done, then returns how
  // many were done. The budget is a monotonic deadline, not an iteration
  // count: the old budget of 100000 sleeps of 50 us was nominally equal to
  // the fetcher's timeout (fetcher_timeout_ms_), while a fetch the fetcher
  // abandons at that timeout only completes after the timeout plus
  // poll-thread pickup and scheduling, so on a loaded host the loop could
  // give up just before the timeout landed. Three times the timeout removes
  // that race; a fetch still not done by then is a genuine hang, and the
  // callers fail on the returned count then.
  int WaitTillDone(size_t first, size_t last) {
    bool done = false;
    size_t done_count = 0;
    int64 deadline_ms = timer_->NowMonotonicMs() + 3 * fetcher_timeout_ms_;
    while (!done && timer_->NowMonotonicMs() < deadline_ms) {
      usleep(50);
      done_count = 0;
      for (size_t idx = first; idx <= last; ++idx) {
        if (fetches_[idx]->IsDone()) {
          ++done_count;
        }
      }
      done = (done_count == (last - first + 1));
    }
    return done_count;
  }

  int TestFetch(size_t first, size_t last) {
    StartFetches(first, last);
    int done = WaitTillDone(first, last);
    ValidateFetches(first, last);
    return (done == static_cast<int>(last - first + 1));
  }

  void ConnectionRefusedTest() {
    StartFetches(kConnectionRefused, kConnectionRefused);
    ASSERT_EQ(WaitTillDone(kConnectionRefused, kConnectionRefused), 1);
    ASSERT_TRUE(fetches_[kConnectionRefused]->IsDone());
    EXPECT_EQ(HttpStatus::kNotFound,
              response_headers(kConnectionRefused)->status_code());
    ValidateMonitoringStats(0, 1);
  }

  void TestHttpsFails(const GoogleString& url) {
    int index = AddTestUrl(url, "");
    TestHttpsFails(index, index);
  }

  void TestHttpsFails(int first, int last) {
    int num_fetches = last - first + 1;
    CHECK_LT(0, num_fetches);
    StartFetches(first, last);
    ASSERT_EQ(num_fetches, WaitTillDone(first, last));
    for (int index = first; index <= last; ++index) {
      ASSERT_TRUE(fetches_[index]->IsDone()) << urls_[index];
      ASSERT_TRUE(content_starts_[index].empty()) << urls_[index];
      EXPECT_STREQ("", contents(index)) << urls_[index];
      EXPECT_EQ(HttpStatus::kNotFound, response_headers(index)->status_code())
          << urls_[index];
    }
  }

  void TestHttpsSucceeds(const GoogleString& url,
                         const GoogleString& content_start) {
    int index = AddTestUrl(url, content_start);
    StartFetches(index, index);
    ExpectHttpsSucceeds(index);
  }

  void ExpectHttpsSucceeds(int index) {
    ASSERT_EQ(1, WaitTillDone(index, index));
    ASSERT_TRUE(fetches_[index]->IsDone());
    ASSERT_FALSE(content_starts_[index].empty());
    EXPECT_FALSE(contents(index).empty());
    EXPECT_EQ(HttpStatus::kOK, response_headers(index)->status_code());
    EXPECT_EQ(0,
              statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
    EXPECT_STREQ(content_starts_[index],
                 contents(index).substr(0, content_starts_[index].size()));
  }

  RequestHeaders* request_headers(int idx) {
    return fetches_[idx]->request_headers();
  }
  ResponseHeaders* response_headers(int idx) {
    return fetches_[idx]->response_headers();
  }
  const GoogleString& contents(int idx) { return fetches_[idx]->buffer(); }

  GoogleString test_host_;
  GoogleString https_host_;
  GoogleString test_ca_file_;
  std::unique_ptr<CurlTestServer> http_server_;
  std::unique_ptr<CurlTestServer> https_ca_server_;
  std::unique_ptr<CurlTestServer> https_self_signed_server_;
  std::vector<GoogleString> urls_;
  std::vector<GoogleString> content_starts_;
  std::vector<CurlTestFetch*> fetches_;
  std::unique_ptr<CurlUrlAsyncFetcher> curl_fetcher_;
  std::unique_ptr<Timer> timer_;
  std::unique_ptr<AbstractMutex> mutex_;
  std::unique_ptr<ThreadSystem> thread_system_;
  MockMessageHandler message_handler_;
  std::unique_ptr<SimpleStats> statistics_;
  GoogleString https_favicon_url_;
  GoogleString favicon_head_;
  int64 fetcher_timeout_ms_;

 private:
  CurlUrlAsyncFetcherTest(const CurlUrlAsyncFetcherTest&) = delete;
  CurlUrlAsyncFetcherTest& operator=(const CurlUrlAsyncFetcherTest&) = delete;
};

// ---- Basic fetch tests (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, FetchOneURL) {
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
  EXPECT_FALSE(response_headers(kModpagespeedSite)->IsGzipped());
  int request_count =
      statistics_->GetVariable(CurlStats::kCurlFetchRequestCount)->Get();
  EXPECT_EQ(1, request_count);
  int bytes_count =
      statistics_->GetVariable(CurlStats::kCurlFetchByteCount)->Get();
  EXPECT_LT(3000, bytes_count);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, FetchUsingDifferentRequestMethod) {
  request_headers(kModpagespeedSite)->set_method(RequestHeaders::kPurge);
  StartFetches(kModpagespeedSite, kModpagespeedSite);
  ASSERT_EQ(1, WaitTillDone(kModpagespeedSite, kModpagespeedSite));
  ASSERT_TRUE(fetches_[kModpagespeedSite]->IsDone());
  EXPECT_LT(static_cast<size_t>(0), contents(kModpagespeedSite).size());
  EXPECT_EQ(405, response_headers(kModpagespeedSite)->status_code());
  ValidateMonitoringStats(0, 1);
}

// Tests that when the fetcher requests gzipped data it gets it.  Note
// that the callback is delivered content that must be explicitly unzipped.
TEST_F(CurlUrlAsyncFetcherTest, FetchOneURLGzipped) {
  GoogleString gzip_url = StrCat("http://", test_host_, "/gzip");
  int index = AddTestUrl(gzip_url, "{");
  request_headers(index)->Add(HttpAttributes::kAcceptEncoding,
                              HttpAttributes::kGzip);
  StartFetches(index, index);
  ASSERT_EQ(1, WaitTillDone(index, index));
  ASSERT_TRUE(fetches_[index]->IsDone());
  EXPECT_LT(static_cast<size_t>(0), contents(index).size());
  EXPECT_EQ(200, response_headers(index)->status_code());
  // curl may auto-decompress gzip. If it does, verify content starts with {.
  // If not, verify it's gzipped and can be inflated.
  if (response_headers(index)->IsGzipped()) {
    GzipInflater inflater(GzipInflater::kGzip);
    ASSERT_TRUE(inflater.Init());
    ASSERT_TRUE(
        inflater.SetInput(contents(index).data(), contents(index).size()));
    ASSERT_TRUE(inflater.HasUnconsumedInput());
    int size = content_starts_[index].size();
    std::unique_ptr<char[]> buf(new char[size]);
    ASSERT_EQ(size, inflater.InflateBytes(buf.get(), size));
    EXPECT_EQ(content_starts_[index], GoogleString(buf.get(), size));
  } else {
    EXPECT_STREQ("{", contents(index).substr(0, 1));
  }
  EXPECT_EQ(0, ActiveFetches());
}

// Transparent gzip: fetcher adds gzip, inflates before delivering.
TEST_F(CurlUrlAsyncFetcherTest, FetchOneURLWithGzip) {
  curl_fetcher_->set_fetch_with_gzip(true);
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
  EXPECT_FALSE(response_headers(kModpagespeedSite)->IsGzipped());
  int request_count =
      statistics_->GetVariable(CurlStats::kCurlFetchRequestCount)->Get();
  EXPECT_EQ(1, request_count);
  int bytes_count =
      statistics_->GetVariable(CurlStats::kCurlFetchByteCount)->Get();
  EXPECT_LT(1000, bytes_count);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, FetchTwoURLs) {
  EXPECT_TRUE(TestFetch(kGoogleFavicon, kGoogleLogo));
  int request_count =
      statistics_->GetVariable(CurlStats::kCurlFetchRequestCount)->Get();
  EXPECT_EQ(2, request_count);
  int bytes_count =
      statistics_->GetVariable(CurlStats::kCurlFetchByteCount)->Get();
  EXPECT_LT(10000, bytes_count);
  EXPECT_EQ(0, ActiveFetches());
  ValidateMonitoringStats(2, 0);
}

// ---- Threading tests (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, TestCancelThreeThreaded) {
  StartFetches(kModpagespeedSite, kGoogleLogo);
  // Explicit shutdown via TearDown, it's OK to call this twice.
  TearDown();
  // Some fetches may succeed before shutdown, but none should be counted
  // as failures since we cancelled them.
  EXPECT_LE(
      statistics_->GetVariable(CurlStats::kCurlFetchUltimateSuccess)->Get(), 3);
  EXPECT_EQ(
      0, statistics_->GetVariable(CurlStats::kCurlFetchUltimateFailure)->Get());
}

TEST_F(CurlUrlAsyncFetcherTest, TestThreeThreaded) {
  StartFetches(kModpagespeedSite, kGoogleLogo);
  int done = WaitTillDone(kModpagespeedSite, kGoogleLogo);
  EXPECT_EQ(3, done);
  ValidateFetches(kModpagespeedSite, kGoogleLogo);
  ValidateMonitoringStats(3, 0);
}

// ---- Timeout test ----

TEST_F(CurlUrlAsyncFetcherTest, TestTimeout) {
  Variable* timeouts =
      statistics_->GetVariable(CurlStats::kCurlFetchTimeoutCount);
  // The local /delay endpoint deterministically holds the connection open far
  // longer than fetcher_timeout_ms_ (5s), so our fetcher's own timeout is the
  // only thing that can end the fetch -- no retry/backoff scaffolding needed.
  StartFetches(kCgiSlowJs, kCgiSlowJs);
  int64 start_ms = timer_->NowMs();
  ASSERT_EQ(1, WaitTillDone(kCgiSlowJs, kCgiSlowJs));
  int64 elapsed_ms = timer_->NowMs() - start_ms;
  // The contract: the fetcher's OWN timeout ended the fetch, unsuccessfully.
  EXPECT_EQ(1, timeouts->Get());
  ASSERT_TRUE(fetches_[kCgiSlowJs]->IsDone());
  EXPECT_FALSE(fetches_[kCgiSlowJs]->success());

  // Sanity-guard that it ran for ~the timeout (not an instant failure for some
  // other reason) — but with tolerance. `elapsed_ms` is bracketed from AFTER
  // StartFetches returns, so it omits curl's internal dispatch head-start
  // (hundreds of ms); against a zero-latency local server that gap puts a
  // strict `>= fetcher_timeout_ms_` just under the line (~4726 vs 5000). The
  // old strict check only passed because remote-host (httpbin.org) latency
  // padded the window — exactly the external dependency this suite removed.
  const int64 kTimeoutToleranceMs = 1000;
  EXPECT_GE(elapsed_ms, fetcher_timeout_ms_ - kTimeoutToleranceMs);

  int time_duration =
      statistics_->GetVariable(CurlStats::kCurlFetchTimeDurationMs)->Get();
  EXPECT_GE(time_duration, fetcher_timeout_ms_ - kTimeoutToleranceMs);
}

TEST_F(CurlUrlAsyncFetcherTest, Test204) {
  TestFetch(kNoContent, kNoContent);
  EXPECT_EQ(HttpStatus::kNoContent,
            response_headers(kNoContent)->status_code());
  ValidateMonitoringStats(1, 0);
}

// ---- HTTPS tests (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsFailsByDefault) {
  TestHttpsFails(https_favicon_url_);
  ValidateMonitoringStats(0, 1);
}

TEST_F(CurlUrlAsyncFetcherTest, SupportsHttpsFollowsEnable) {
  // SupportsHttps() must agree with what Fetch() enforces: https is fetched
  // only when it is enabled, whatever other keywords are set.
  EXPECT_FALSE(curl_fetcher_->SupportsHttps());
  EXPECT_TRUE(curl_fetcher_->SetHttpsOptions("allow_self_signed"));
  EXPECT_FALSE(curl_fetcher_->allow_https());
  EXPECT_FALSE(curl_fetcher_->SupportsHttps());
  EXPECT_TRUE(curl_fetcher_->SetHttpsOptions("disable,allow_self_signed"));
  EXPECT_FALSE(curl_fetcher_->SupportsHttps());
  EXPECT_TRUE(curl_fetcher_->SetHttpsOptions("enable,allow_self_signed"));
  EXPECT_TRUE(curl_fetcher_->SupportsHttps());
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsFailsForSelfSignedCert) {
  curl_fetcher_->SetHttpsOptions("enable");
  EXPECT_TRUE(curl_fetcher_->SupportsHttps());
  // The self-signed HTTPS server presents a leaf that does NOT chain to the
  // trusted test CA. With verification on this must be rejected as a cert
  // error -- same intent as the former badssl.com self-signed endpoint.
  TestHttpsFails(
      StrCat("https://", https_self_signed_server_->host_port(), "/image/png"));
  // Should have recorded exactly one cert error (single fetch).
  EXPECT_EQ(1,
            statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
  ValidateMonitoringStats(0, 1);
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsSucceeds) {
  curl_fetcher_->SetHttpsOptions("enable");
  EXPECT_TRUE(curl_fetcher_->SupportsHttps());
  // Trusted-CA HTTPS server: cert chains to the injected test CA and its SAN
  // matches 127.0.0.1, so verification (VERIFYPEER=1, VERIFYHOST=2) passes.
  TestHttpsSucceeds(StrCat("https://", https_host_, "/html"),
                    "<!DOCTYPE html>");
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsWithExplicitHost) {
  // Make sure if an explicit Host: header is set, the HTTPS fetch still works.
  // allow_self_signed disables peer verification, so the header value is
  // exercised purely as a request-header passthrough (matching the original
  // intent against the live endpoint).
  GoogleUrl original_url(https_favicon_url_);
  curl_fetcher_->SetHttpsOptions("enable,allow_self_signed");
  int index = AddTestUrl(https_favicon_url_, favicon_head_);
  request_headers(index)->Add(HttpAttributes::kHost,
                              original_url.HostAndPort());
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsUsesHostHeaderName) {
  // LoopbackRouteFetcher fetches a site's resources from the server's own IP
  // address, with the site's name in the Host header. As with serf, that name,
  // not the URL's host, must go out as SNI and be checked against the
  // certificate. This server's certificate names only pagespeed.test, a
  // reserved name (RFC 6761) that does not resolve: the connection must go to
  // the URL's host.
  GoogleString ca_file = StrCat(GTestTempDir(), "/curl_test_host_name.pem");
  StdioFileSystem file_system;
  NullMessageHandler handler;
  ASSERT_TRUE(
      file_system.WriteFile(ca_file.c_str(), kTestHostNameCertPem, &handler));
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile(ca_file);
  int index = AddTestUrl(StrCat("https://", server.host_port(), "/html"),
                         "<!DOCTYPE html>");
  request_headers(index)->Add(
      HttpAttributes::kHost,
      StrCat("pagespeed.test:", IntegerToString(server.port())));
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
  server.ShutDown();
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsKeepsUrlHostName) {
  // The Host header names the TLS server only when the URL host is an IP
  // address. Here the URL names localhost, which the trusted server's
  // certificate covers and pagespeed.test does not.
  curl_fetcher_->SetHttpsOptions("enable");
  GoogleString port = IntegerToString(https_ca_server_->port());
  int index = AddTestUrl(StrCat("https://localhost:", port, "/html"),
                         "<!DOCTYPE html>");
  request_headers(index)->Add(HttpAttributes::kHost,
                              StrCat("pagespeed.test:", port));
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsKeepsUrlHostWithEnvironmentProxy) {
  // libcurl matches no_proxy against the URL host, so with a proxy in the
  // environment the URL stays as it is: this fetch must still go direct,
  // not to the "proxy", a plain HTTP server that answers CONNECT with 405.
  ScopedEnv https_proxy("https_proxy", StrCat("http://", test_host_));
  ScopedEnv no_proxy("no_proxy", "127.0.0.1");
  curl_fetcher_->SetHttpsOptions("enable");
  int index = AddTestUrl(StrCat("https://", https_host_, "/html"),
                         "<!DOCTYPE html>");
  request_headers(index)->Add(
      HttpAttributes::kHost,
      StrCat("pagespeed.test:", IntegerToString(https_ca_server_->port())));
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest,
       TestHttpsFailsWhenHostHeaderNameNotInCertificate) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  // The Host header's name goes out as SNI and is checked against the
  // certificate, so a name the certificate does not cover must fail the
  // fetch even though the URL's address is reachable. This server's
  // certificate names only pagespeed.test.
  GoogleString ca_file = StrCat(GTestTempDir(), "/curl_test_host_name_neg.pem");
  StdioFileSystem file_system;
  NullMessageHandler handler;
  ASSERT_TRUE(
      file_system.WriteFile(ca_file.c_str(), kTestHostNameCertPem, &handler));
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile(ca_file);
  int index = AddTestUrl(StrCat("https://", server.host_port(), "/html"), "");
  request_headers(index)->Add(
      HttpAttributes::kHost,
      StrCat("other.test:", IntegerToString(server.port())));
  TestHttpsFails(index, index);
  ValidateMonitoringStats(0, 1);
  EXPECT_EQ(1,
            statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
  server.ShutDown();
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsUsesHostHeaderNameForIpv6Literal) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  // Same as TestHttpsUsesHostHeaderName with the server named by an IPv6
  // literal: the URL's host is "[::1]", the connection must still go there.
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  server.set_ipv6(true);
  if (!server.StartAndWait()) {
    server.ShutDown();
    GTEST_SKIP() << "no IPv6 loopback on this host";
  }
  GoogleString ca_file = StrCat(GTestTempDir(), "/curl_test_host_name_v6.pem");
  StdioFileSystem file_system;
  NullMessageHandler handler;
  ASSERT_TRUE(
      file_system.WriteFile(ca_file.c_str(), kTestHostNameCertPem, &handler));
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile(ca_file);
  int index = AddTestUrl(StrCat("https://", server.host_port(), "/html"),
                         "<!DOCTYPE html>");
  request_headers(index)->Add(
      HttpAttributes::kHost,
      StrCat("pagespeed.test:", IntegerToString(server.port())));
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
  server.ShutDown();
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsSucceedsWhenEnabled) {
  curl_fetcher_->SetHttpsOptions("enable,allow_self_signed");
  EXPECT_TRUE(curl_fetcher_->SupportsHttps());
  TestHttpsSucceeds(https_favicon_url_, favicon_head_);
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsFailsForBogusCertDir) {
  curl_fetcher_->SetHttpsOptions("enable");
  // Point the CA at an empty directory and clear the CA file: with no trusted
  // CA available, even the trusted-CA server's leaf cannot be verified, so the
  // fetch must fail. Same intent as the former www.google.com + bogus-dir
  // case (a valid HTTPS endpoint that fails because the CA bundle is bogus).
  curl_fetcher_->SetSslCertificatesDir(GTestTempDir());
  curl_fetcher_->SetSslCertificatesFile("");
  TestHttpsFails(StrCat("https://", https_host_, "/image/png"));
  ValidateMonitoringStats(0, 1);
  // Error 60 counts as a certificate error, 77 (a bad CA file) does not.
  EXPECT_EQ(1,
            statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsSucceedsWithCertDirOnly) {
  curl_fetcher_->SetHttpsOptions("enable");
  // A CA directory and no CA file, as with SslCertDirectory alone. The
  // directory names each CA by its subject hash: acfeca04 is
  // `openssl x509 -subject_hash` of kTestCaCertPem, which depends only on
  // the CA's subject.
  GoogleString cert_dir = StrCat(GTestTempDir(), "/curl_test_ca_dir");
  StdioFileSystem file_system;
  NullMessageHandler handler;
  ASSERT_TRUE(file_system.RecursivelyMakeDir(cert_dir, &handler));
  ASSERT_TRUE(file_system.WriteFile(StrCat(cert_dir, "/acfeca04.0").c_str(),
                                    kTestCaCertPem, &handler));
  curl_fetcher_->SetSslCertificatesDir(cert_dir);
  curl_fetcher_->SetSslCertificatesFile("");
  TestHttpsSucceeds(StrCat("https://", https_host_, "/html"),
                    "<!DOCTYPE html>");
  ValidateMonitoringStats(1, 0);
}

TEST(SystemCaFileTest, TakesTheFirstReadableFile) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString missing = StrCat(GTestTempDir(), "/system_ca_missing.pem");
  GoogleString first = StrCat(GTestTempDir(), "/system_ca_first.pem");
  GoogleString second = StrCat(GTestTempDir(), "/system_ca_second.pem");
  ASSERT_TRUE(file_system.WriteFile(first.c_str(), "1", &handler));
  ASSERT_TRUE(file_system.WriteFile(second.c_str(), "2", &handler));
  EXPECT_EQ(first, FirstReadableFile({first, second}));
  EXPECT_EQ(second, FirstReadableFile({missing, second, first}));
  // A directory is no CA file.
  EXPECT_EQ(second, FirstReadableFile({GTestTempDir(), second}));
  EXPECT_EQ("", FirstReadableFile({missing, GTestTempDir()}));
  EXPECT_EQ("", FirstReadableFile({}));
}

TEST(SystemCaFileTest, UsualPlaces) {
  // libcurl's built-in file stays the first choice, so nothing changes where
  // it exists.
  const StringVector& files = SystemCaFiles();
  ASSERT_FALSE(files.empty());
  EXPECT_EQ("/etc/ssl/certs/ca-certificates.crt", files[0]);
  // Enterprise Linux does not have that one.
  EXPECT_NE(files.end(),
            std::find(files.begin(), files.end(), "/etc/pki/tls/cert.pem"));
}

TEST_F(CurlUrlAsyncFetcherTest, NothingSetUsesTheSystemCaFile) {
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile("");
  curl_fetcher_->set_system_ca_files_for_testing(
      {StrCat(GTestTempDir(), "/no_such_system_ca.pem"), TestCaFile()});
  TestHttpsSucceeds(StrCat("https://", https_host_, "/html"),
                    "<!DOCTYPE html>");
  ValidateMonitoringStats(1, 0);
}

TEST_F(CurlUrlAsyncFetcherTest, SystemCaFileStillVerifies) {
  // The file is found, but it did not sign this server's certificate.
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile("");
  curl_fetcher_->set_system_ca_files_for_testing({TestCaFile()});
  TestHttpsFails(
      StrCat("https://", https_self_signed_server_->host_port(), "/html"));
  EXPECT_EQ(1,
            statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
}

TEST_F(CurlUrlAsyncFetcherTest, SslCertFileWinsOverTheSystemCaFile) {
  // The setting names a file that is not there: the fetch fails, although the
  // system's file would do.
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile(
      StrCat(GTestTempDir(), "/no_such_ssl_cert_file.pem"));
  curl_fetcher_->set_system_ca_files_for_testing({TestCaFile()});
  TestHttpsFails(StrCat("https://", https_host_, "/html"));
}

TEST_F(CurlUrlAsyncFetcherTest, SslCertDirectoryWinsOverTheSystemCaFile) {
  // The directory has no certificates.
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile("");
  curl_fetcher_->SetSslCertificatesDir(GTestTempDir());
  curl_fetcher_->set_system_ca_files_for_testing({TestCaFile()});
  TestHttpsFails(StrCat("https://", https_host_, "/html"));
}

TEST_F(CurlUrlAsyncFetcherTest, NoSystemCaFileFailsAndIsSaidOnce) {
  // The self-signed server: no system store of the test machine trusts it.
  curl_fetcher_->SetHttpsOptions("enable");
  curl_fetcher_->SetSslCertificatesFile("");
  curl_fetcher_->set_system_ca_files_for_testing({});
  const GoogleString url =
      StrCat("https://", https_self_signed_server_->host_port(), "/html");
  TestHttpsFails(url);
  TestHttpsFails(url);
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  const size_t at = text.find("No CA certificate file was found");
  ASSERT_NE(GoogleString::npos, at) << text;
  EXPECT_NE(GoogleString::npos, text.find("set SslCertFile", at)) << text;
  EXPECT_EQ(GoogleString::npos,
            text.find("No CA certificate file was found", at + 1))
      << text;
}

TEST_F(CurlUrlAsyncFetcherTest, TestHttpsFailsWhenProxyRefusesConnect) {
  // The "proxy" in the environment is the plain HTTP test server, which
  // answers CONNECT with 405. The fetch must fail as a fetch, not take the
  // proxy's answer for the origin's response headers.
  ScopedEnv https_proxy("https_proxy", StrCat("http://", test_host_));
  ScopedEnv no_proxy("no_proxy", "example.invalid");
  curl_fetcher_->SetHttpsOptions("enable");
  TestHttpsFails(StrCat("https://", https_host_, "/html"));
  ValidateMonitoringStats(0, 1);
}

TEST_F(CurlUrlAsyncFetcherTest, TestRefusedProxyConnectIsExplainedInLog) {
  // The failure line says why, not only libcurl's generic error text: the
  // proxy's status for CONNECT and libcurl's own description.
  ScopedEnv https_proxy("https_proxy", StrCat("http://", test_host_));
  ScopedEnv no_proxy("no_proxy", "example.invalid");
  curl_fetcher_->SetHttpsOptions("enable");
  TestHttpsFails(StrCat("https://", https_host_, "/html"));
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  EXPECT_NE(GoogleString::npos, text.find("proxy CONNECT response 405"))
      << text;
  EXPECT_NE(GoogleString::npos,
            text.find("CONNECT tunnel failed, response 405"))
      << text;
}

// ---- Connection refused tests (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, ThreadedConnectionRefusedNoDetail) {
  StringPiece vb_test(getenv("VIRTUALBOX_TEST"));
  if (!vb_test.empty()) {
    return;
  }
  ConnectionRefusedTest();
  EXPECT_LE(1, message_handler_.SeriousMessages());
  EXPECT_GE(2, message_handler_.SeriousMessages());
}

TEST_F(CurlUrlAsyncFetcherTest, ThreadedConnectionRefusedWithDetail) {
  StringPiece vb_test(getenv("VIRTUALBOX_TEST"));
  if (!vb_test.empty()) {
    return;
  }
  curl_fetcher_->set_list_outstanding_urls_on_error(true);
  ConnectionRefusedTest();
  EXPECT_LE(1, message_handler_.SeriousMessages());
  EXPECT_GE(2, message_handler_.SeriousMessages());
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  EXPECT_TRUE(text.find(urls_[kConnectionRefused]) != GoogleString::npos)
      << text;
}

TEST_F(CurlUrlAsyncFetcherTest,
       ThreadedConnectionRefusedCustomRouteWithDetail) {
  curl_fetcher_->set_list_outstanding_urls_on_error(true);

  int index = AddTestUrl("http://127.0.0.1:1023/refused.jpg", "");
  request_headers(index)->Add(HttpAttributes::kHost,
                              StrCat(test_host_, ":1023"));
  StartFetches(index, index);
  ASSERT_EQ(WaitTillDone(index, index), 1);
  ASSERT_TRUE(fetches_[index]->IsDone());
  EXPECT_EQ(HttpStatus::kNotFound, response_headers(index)->status_code());
  ValidateMonitoringStats(0, 1);
}

// ---- Interim (1xx) responses ----

// A 1xx interim response ends with a blank line of its own. It must not be
// taken for the end of the final response's headers.
TEST_F(CurlUrlAsyncFetcherTest, InterimResponseIsSkipped) {
  for (const char* code : {"100", "103"}) {
    int index =
        AddTestUrl(StrCat("http://", test_host_, "/interim/", code), "");
    StartFetches(index, index);
    ASSERT_EQ(1, WaitTillDone(index, index)) << code;
    EXPECT_TRUE(fetches_[index]->success()) << code;
    EXPECT_EQ(HttpStatus::kOK, response_headers(index)->status_code()) << code;
    EXPECT_STREQ("yes", response_headers(index)->Lookup1("X-Final")) << code;
    // The interim response's headers are not the final response's.
    EXPECT_FALSE(response_headers(index)->Has("Link")) << code;
    EXPECT_STREQ("<!DOCTYPE html><html><body>final</body></html>\n",
                 contents(index))
        << code;
  }
}

// 101 Switching Protocols is the final response, not an interim one.
TEST_F(CurlUrlAsyncFetcherTest, SwitchingProtocolsIsFinal) {
  int index = AddTestUrl(StrCat("http://", test_host_, "/interim/101"), "");
  StartFetches(index, index);
  ASSERT_EQ(1, WaitTillDone(index, index));
  EXPECT_EQ(101, response_headers(index)->status_code());
  EXPECT_STREQ("test", response_headers(index)->Lookup1("Upgrade"));
}

// ---- Content length tracking (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, TestTrackOriginalContentLength) {
  curl_fetcher_->set_track_original_content_length(true);
  StartFetch(kModpagespeedSite);
  WaitTillDone(kModpagespeedSite, kModpagespeedSite);
  const char* ocl_header =
      response_headers(kModpagespeedSite)
          ->Lookup1(HttpAttributes::kXOriginalContentLength);
  ASSERT_TRUE(ocl_header != nullptr);
  int bytes_count =
      statistics_->GetVariable(CurlStats::kCurlFetchByteCount)->Get();
  int64 ocl_value;
  EXPECT_TRUE(StringToInt64(ocl_header, &ocl_value));
  EXPECT_EQ(bytes_count, ocl_value);
}

// ---- POST test (matching Serf) ----

TEST_F(CurlUrlAsyncFetcherTest, TestPost) {
  int index = AddTestUrl(StrCat("http://", test_host_, "/post"), "{");
  request_headers(index)->set_method(RequestHeaders::kPost);
  request_headers(index)->Add(HttpAttributes::kContentType,
                              "application/x-www-form-urlencoded");
  request_headers(index)->set_message_body("a=b&c=d");
  StartFetches(index, index);
  ASSERT_EQ(WaitTillDone(index, index), 1);
  ValidateFetches(index, index);
  EXPECT_EQ(HttpStatus::kOK, response_headers(index)->status_code());
  EXPECT_TRUE(contents(index).find("\"a\": \"b\"") != GoogleString::npos ||
              contents(index).find("a=b") != GoogleString::npos);
}

// ---- BoringSSL EAGAIN regression test ----
//
// On Linux, libcurl is linked against BoringSSL (shared with Envoy).
// When curl_multi uses non-blocking sockets, SSL_connect() may return
// SSL_ERROR_SYSCALL when the underlying BIO gets EAGAIN. Unlike OpenSSL,
// BoringSSL does NOT translate this to SSL_ERROR_WANT_READ — it propagates
// the raw SSL_ERROR_SYSCALL. Without our patch
// (bazel/curl_boringssl_ssl_connect_8_18.patch), curl's ossl_connect_step2()
// treats this as a fatal error and the TLS handshake fails.
//
// This test verifies that HTTPS fetches through curl_multi succeed on Linux,
// which exercises the patched code path. Multiple concurrent fetches are used
// to exercise the handshake path under realistic conditions.

TEST_F(CurlUrlAsyncFetcherTest, TestBoringSSLEagainHandling) {
  curl_fetcher_->SetHttpsOptions("enable");
  EXPECT_TRUE(curl_fetcher_->SupportsHttps());

  // Multiple concurrent HTTPS fetches — each one exercises the SSL_connect()
  // handshake through curl_multi's non-blocking I/O path.
  const int kNumFetches = 5;
  int first_idx = -1;
  for (int i = 0; i < kNumFetches; ++i) {
    int idx =
        AddTestUrl(StrCat("https://", https_host_, "/html"), "<!DOCTYPE html>");
    if (first_idx == -1) first_idx = idx;
  }
  int last_idx = first_idx + kNumFetches - 1;

  StartFetches(first_idx, last_idx);
  ASSERT_EQ(kNumFetches, WaitTillDone(first_idx, last_idx));

  for (int i = first_idx; i <= last_idx; ++i) {
    ASSERT_TRUE(fetches_[i]->IsDone());
    EXPECT_TRUE(fetches_[i]->success())
        << "HTTPS fetch " << (i - first_idx)
        << " failed — if linked against BoringSSL, this indicates the "
           "SSL_ERROR_SYSCALL EAGAIN patch is missing from libcurl";
    EXPECT_EQ(HttpStatus::kOK, response_headers(i)->status_code());
  }

  EXPECT_EQ(0,
            statistics_->GetVariable(CurlStats::kCurlFetchCertErrors)->Get());
}

// ---- Shutdown test (curl-specific) ----

TEST_F(CurlUrlAsyncFetcherTest, TestShutdownWithActiveFetches) {
  StartFetches(kCgiSlowJs, kCgiSlowJs);
  curl_fetcher_->ShutDown();
  CurlTestFetch* fetch = new CurlTestFetch(
      RequestContext::NewTestRequestContext(thread_system_.get()),
      mutex_.get());
  // The fetcher is already shut down, so this Fetch() returns immediately via
  // the shutdown guard and never opens a socket -- no network involved.
  curl_fetcher_->Fetch(StrCat("http://", test_host_, "/html"),
                       &message_handler_, fetch);
  EXPECT_TRUE(fetch->IsDone());
  EXPECT_FALSE(fetch->success());
  delete fetch;
}

// A fetch the shutdown cancels is counted as a cancellation and logged at
// info as one, not as a failed fetch.
TEST_F(CurlUrlAsyncFetcherTest, ShutDownCancelsAtInfoAndCounts) {
  Variable* cancels =
      statistics_->GetVariable(CurlStats::kCurlFetchCancelCount);
  const int64 cancels_before = cancels->Get();
  const int64 failures_before =
      statistics_->GetVariable(CurlStats::kCurlFetchFailureCount)->Get();
  const int serious_before = message_handler_.SeriousMessages();
  StartFetches(kCgiSlowJs, kCgiSlowJs);
  curl_fetcher_->ShutDown();
  ASSERT_TRUE(fetches_[kCgiSlowJs]->IsDone());
  EXPECT_FALSE(fetches_[kCgiSlowJs]->success());
  EXPECT_EQ(cancels_before + 1, cancels->Get());
  EXPECT_EQ(failures_before,
            statistics_->GetVariable(CurlStats::kCurlFetchFailureCount)->Get());
  EXPECT_EQ(serious_before, message_handler_.SeriousMessages());
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  EXPECT_NE(GoogleString::npos,
            text.find(StrCat("Fetch cancelled: fetcher shutting down: ",
                             urls_[kCgiSlowJs])))
      << text;
  EXPECT_EQ(GoogleString::npos, text.find("aborted by")) << text;
}

// Finished fetches must be released as they complete, not kept until the
// fetcher is destroyed: every one holds a curl easy handle and its buffers.
TEST_F(CurlUrlAsyncFetcherTest, FinishedFetchesAreReleased) {
  const int kNumFetches = 20;
  int index = AddTestUrl(StrCat("http://", test_host_, "/get"), "");
  for (int i = 0; i < kNumFetches; ++i) {
    StartFetch(index);
    ASSERT_EQ(1, WaitTillDone(index, index));
    EXPECT_TRUE(fetches_[index]->success());
    // The callback runs just before the fetch is handed back, so at most the
    // fetch that just finished may still be held.
    EXPECT_GE(1, curl_fetcher_->NumCompletedFetchesForTesting()) << i;
  }
  EXPECT_EQ(0, ActiveFetches());
  curl_fetcher_->ShutDown();
  EXPECT_EQ(0, curl_fetcher_->NumCompletedFetchesForTesting());
}

// A fetch started while the fetcher shuts down must still be completed: the
// shutdown lands after StartFetch()'s first check but before the fetch is
// queued, so the poll thread has already drained its queue and exited.
TEST_F(CurlUrlAsyncFetcherTest, FetchStartedDuringShutDownCompletes) {
  ShutDownOnNextReadTimer timer;
  CurlUrlAsyncFetcher fetcher("", thread_system_.get(), statistics_.get(),
                              &timer, fetcher_timeout_ms_, &message_handler_);
  int index = AddTestUrl(StrCat("http://", test_host_, "/get"), "");
  CurlTestFetch* fetch = fetches_[index];
  fetch->Reset();
  timer.Arm(&fetcher);
  fetcher.Fetch(urls_[index], &message_handler_, fetch);
  EXPECT_TRUE(fetcher.shutdown());
  // No poll thread is left to complete it, so it must be done right away.
  ASSERT_TRUE(fetch->IsDone());
  EXPECT_FALSE(fetch->success());
  EXPECT_EQ(HttpStatus::kNotFound, fetch->response_headers()->status_code());
  EXPECT_EQ(0, ActiveFetches());
  // The late fetch is still held; the ShutDown() that the destructor runs
  // releases it before curl is cleaned up.
  EXPECT_EQ(1, fetcher.NumCompletedFetchesForTesting());
  fetcher.ShutDown();
  EXPECT_EQ(0, fetcher.NumCompletedFetchesForTesting());
}

// CancelActiveFetches() must complete every outstanding fetch exactly once,
// promptly, and leave the fetcher usable for new fetches.
TEST_F(CurlUrlAsyncFetcherTest, CancelActiveFetchesCompletesEachFetchOnce) {
  int second_slow = AddTestUrl(StrCat("http://", test_host_, "/delay/30"), "{");
  StartFetches(kCgiSlowJs, kCgiSlowJs);
  StartFetches(second_slow, second_slow);
  curl_fetcher_->CancelActiveFetches();
  // The server holds both responses far longer than the fetcher timeout, so
  // only the cancellation can finish them inside this window.
  int64 deadline_ms = timer_->NowMs() + fetcher_timeout_ms_ / 2;
  while (
      (!fetches_[kCgiSlowJs]->IsDone() || !fetches_[second_slow]->IsDone()) &&
      timer_->NowMs() < deadline_ms) {
    usleep(1000);
  }
  ASSERT_TRUE(fetches_[kCgiSlowJs]->IsDone());
  ASSERT_TRUE(fetches_[second_slow]->IsDone());
  EXPECT_FALSE(fetches_[kCgiSlowJs]->success());
  EXPECT_FALSE(fetches_[second_slow]->success());
  // Each cancellation is counted just before its fetch's callback runs
  // (ReportFetchSuccessStats), so both are counted once both fetches are
  // done; the bounded wait only guards against a slow poll thread.
  Variable* cancels =
      statistics_->GetVariable(CurlStats::kCurlFetchCancelCount);
  deadline_ms = timer_->NowMs() + fetcher_timeout_ms_ / 2;
  while (cancels->Get() < 2 && timer_->NowMs() < deadline_ms) {
    usleep(1000);
  }
  EXPECT_EQ(2, cancels->Get());
  EXPECT_EQ(0, ActiveFetches());
  EXPECT_EQ(0,
            statistics_->GetVariable(CurlStats::kCurlFetchTimeoutCount)->Get());

  // The fetcher keeps working after a cancellation.
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
}

// ---- Coexisting fetcher instances (global init/cleanup refcounting) ----
//
// The admin console's daemon reader lazily creates its own
// CurlUrlAsyncFetcher, so multiple instances coexist in one process and can
// be constructed/destroyed while another instance's poll thread is inside
// libcurl.  curl_global_init/curl_global_cleanup are gated on a process-wide
// refcount (curl_url_async_fetcher.cc) to keep that safe; these tests
// exercise coexistence, sequential reuse, and concurrent construction.

TEST_F(CurlUrlAsyncFetcherTest, SecondFetcherCoexistsAndFetches) {
  CurlUrlAsyncFetcher second("", thread_system_.get(), statistics_.get(),
                             timer_.get(), fetcher_timeout_ms_,
                             &message_handler_);
  int index = AddTestUrl(StrCat("http://", test_host_, "/get"), "");
  CurlTestFetch* fetch = fetches_[index];
  fetch->Reset();
  second.Fetch(urls_[index], &message_handler_, fetch);
  ASSERT_EQ(1, WaitTillDone(index, index));
  ASSERT_TRUE(fetch->IsDone());
  EXPECT_TRUE(fetch->success());
  EXPECT_EQ(HttpStatus::kOK, fetch->response_headers()->status_code());
  // Destroying `second` must not disturb the fixture's fetcher.
  second.ShutDown();
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
}

// Regression test for #1168: the fetch-duration statistic must come from the
// monotonic clock. With a wall clock that runs backward, the old wall-clock
// delta was negative, which trips DCHECK_LE(0, non_negative_delta) in
// Variable::Add in debug builds.
TEST_F(CurlUrlAsyncFetcherTest, FetchDurationUsesMonotonicClock) {
  BackwardWallClockTimer stepping_timer;
  CurlUrlAsyncFetcher stepping_fetcher("", thread_system_.get(),
                                       statistics_.get(), &stepping_timer,
                                       fetcher_timeout_ms_, &message_handler_);
  int index = AddTestUrl(StrCat("http://", test_host_, "/get"), "");
  CurlTestFetch* fetch = fetches_[index];
  fetch->Reset();
  stepping_fetcher.Fetch(urls_[index], &message_handler_, fetch);
  ASSERT_EQ(1, WaitTillDone(index, index));
  EXPECT_TRUE(fetch->success());
  stepping_fetcher.ShutDown();

  const int64 duration_ms =
      statistics_->GetVariable(CurlStats::kCurlFetchTimeDurationMs)->Get();
  // Two monotonic readings 50 ms apart; a clamp alone would give 0.
  EXPECT_LE(50, duration_ms);
  EXPECT_GT(fetcher_timeout_ms_, duration_ms);
}

// A Timer with no monotonic source (wall clock only) that steps backward must
// still never record a negative duration: the delta is clamped at zero.
TEST_F(CurlUrlAsyncFetcherTest, FetchDurationClampedWithoutMonotonicClock) {
  WallClockOnlyBackwardTimer stepping_timer;
  CurlUrlAsyncFetcher stepping_fetcher("", thread_system_.get(),
                                       statistics_.get(), &stepping_timer,
                                       fetcher_timeout_ms_, &message_handler_);
  int index = AddTestUrl(StrCat("http://", test_host_, "/get"), "");
  CurlTestFetch* fetch = fetches_[index];
  fetch->Reset();
  stepping_fetcher.Fetch(urls_[index], &message_handler_, fetch);
  ASSERT_EQ(1, WaitTillDone(index, index));
  EXPECT_TRUE(fetch->success());
  stepping_fetcher.ShutDown();

  EXPECT_EQ(
      0, statistics_->GetVariable(CurlStats::kCurlFetchTimeDurationMs)->Get());
}

TEST_F(CurlUrlAsyncFetcherTest, SequentialFetcherCreateDestroy) {
  for (int i = 0; i < 3; ++i) {
    CurlUrlAsyncFetcher extra("", thread_system_.get(), nullptr /* statistics */,
                              timer_.get(), fetcher_timeout_ms_,
                              &message_handler_);
    CurlTestFetch fetch(
        RequestContext::NewTestRequestContext(thread_system_.get()),
        mutex_.get());
    extra.Fetch(StrCat("http://", test_host_, "/get"), &message_handler_,
                &fetch);
    int64 deadline_ms = timer_->NowMs() + fetcher_timeout_ms_ * 2;
    while (!fetch.IsDone() && timer_->NowMs() < deadline_ms) {
      usleep(1000);
    }
    ASSERT_TRUE(fetch.IsDone());
    EXPECT_TRUE(fetch.success());
    // `extra` is destroyed at the end of each iteration, while the fixture's
    // fetcher stays live throughout.
  }
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
}

TEST_F(CurlUrlAsyncFetcherTest, ConcurrentFetcherCreateDestroy) {
  // Races the refcounted global init/cleanup across threads.  No fetches are
  // issued, so the (shared, unsynchronized) message handler is never touched.
  std::vector<std::thread> threads;
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back([this]() {
      CurlUrlAsyncFetcher extra("", thread_system_.get(),
                                nullptr /* statistics */, timer_.get(), 1000,
                                &message_handler_);
      extra.ShutDown();
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
}

// ---- Proxy tests (matching Serf) ----

class CurlUrlAsyncFetcherTestWithProxy : public CurlUrlAsyncFetcherTest {
 protected:
  void SetUp() override {
    // Non-working proxy, just for covering crash bugs.
    SetUpWithProxy("127.0.0.1:8080");
  }
};

TEST_F(CurlUrlAsyncFetcherTestWithProxy, TestBlankUrl) {
  int index = AddTestUrl("", "");
  StartFetches(index, index);
  ASSERT_EQ(WaitTillDone(index, index), 1);
  ASSERT_TRUE(fetches_[index]->IsDone());
  EXPECT_EQ(HttpStatus::kNotFound, response_headers(index)->status_code());
  ValidateMonitoringStats(0, 1);
}

// FetchPinned() connects to the given address while the URL's host name
// stays the TLS server name. pagespeed.test is a reserved name (RFC 6761)
// that does not resolve, so the fetch can only succeed over the pin. It does
// not need https to be enabled with SetHttpsOptions().
TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchConnectsToPinnedAddress) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  ASSERT_TRUE(server.StartAndWait());
  curl_fetcher_->SetSslCertificatesFile(
      WritePem("curl_test_pinned_name.pem", kTestHostNameCertPem));
  int index = AddTestUrl(StrCat("https://pagespeed.test:",
                                IntegerToString(server.port()), "/html"),
                         "<!DOCTYPE html>");
  StartPinnedFetch(index, "127.0.0.1");
  ExpectHttpsSucceeds(index);
  server.ShutDown();
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchConnectsToPinnedIpv6Address) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  CurlTestServer server(CurlTestServer::kHttps, CurlTestServer::kHostName,
                        thread_system_.get());
  server.set_ipv6(true);
  if (!server.StartAndWait()) {
    server.ShutDown();
    GTEST_SKIP() << "no IPv6 loopback on this host";
  }
  curl_fetcher_->SetSslCertificatesFile(
      WritePem("curl_test_pinned_name_v6.pem", kTestHostNameCertPem));
  int index = AddTestUrl(StrCat("https://pagespeed.test:",
                                IntegerToString(server.port()), "/html"),
                         "<!DOCTYPE html>");
  StartPinnedFetch(index, "::1");
  ExpectHttpsSucceeds(index);
  server.ShutDown();
}

// Every FetchHttps setting, each relaxation included, leaves a pinned fetch
// with full certificate and host-name checks.
const char* const kPinnedHttpsSettings[] = {
    "enable",
    "enable,allow_self_signed",
    "enable,allow_unknown_certificate_authority",
    "enable,allow_certificate_not_yet_valid",
    ("enable,allow_self_signed,allow_unknown_certificate_authority,"
     "allow_certificate_not_yet_valid"),
};

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchChecksHostName) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  // The trusted server's certificate names localhost and 127.0.0.1 only.
  GoogleString url = StrCat("https://pagespeed.test:",
                            IntegerToString(https_ca_server_->port()), "/html");
  for (const char* setting : kPinnedHttpsSettings) {
    SCOPED_TRACE(setting);
    ASSERT_TRUE(curl_fetcher_->SetHttpsOptions(setting));
    int index = AddTestUrl(url, "");
    StartPinnedFetch(index, "127.0.0.1");
    ExpectPinnedFetchFails(index);
  }
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchChecksCertificateIssuer) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  GoogleString url = StrCat(
      "https://localhost:", IntegerToString(https_self_signed_server_->port()),
      "/html");
  for (const char* setting : kPinnedHttpsSettings) {
    SCOPED_TRACE(setting);
    ASSERT_TRUE(curl_fetcher_->SetHttpsOptions(setting));
    int index = AddTestUrl(url, "");
    StartPinnedFetch(index, "127.0.0.1");
    ExpectPinnedFetchFails(index);
  }
  // The same setting does apply to an ordinary fetch.
  ASSERT_TRUE(curl_fetcher_->SetHttpsOptions("enable,allow_self_signed"));
  int index = AddTestUrl(url, "<!DOCTYPE html>");
  StartFetches(index, index);
  ASSERT_EQ(1, WaitTillDone(index, index));
  EXPECT_EQ(HttpStatus::kOK, response_headers(index)->status_code());
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchDoesNotFollowRedirect) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  int index = AddTestUrl(
      StrCat("https://localhost:", IntegerToString(https_ca_server_->port()),
             "/redirect"),
      "");
  StartPinnedFetch(index, "127.0.0.1");
  ASSERT_EQ(1, WaitTillDone(index, index));
  EXPECT_EQ(HttpStatus::kFound, response_headers(index)->status_code());
  EXPECT_STREQ("moved\n", contents(index));
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchNeedsHttpsAndAnAddress) {
  GoogleString port = IntegerToString(https_ca_server_->port());
  struct Case {
    GoogleString url;
    const char* address;
  };
  const Case cases[] = {
      {StrCat("http://", test_host_, "/html"), "127.0.0.1"},
      {StrCat("https://localhost:", port, "/html"), "localhost"},
      {StrCat("https://localhost:", port, "/html"), ""},
      {StrCat("https://localhost:", port, "/html"), "[::1]"},
      {StrCat("https://127.0.0.1:", port, "/html"), "127.0.0.2"},
      {StrCat("https://[::1]:", port, "/html"), "127.0.0.1"},
      {"not a url", "127.0.0.1"},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(StrCat(c.url, " -> ", c.address));
    int index = AddTestUrl(c.url, "");
    StartPinnedFetch(index, c.address);
    ExpectPinnedFetchFails(index);
  }
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchAcceptsMatchingAddressUrl) {
  ScopedNoEnvironmentProxy no_environment_proxy;
  int index =
      AddTestUrl(StrCat("https://", https_host_, "/html"), "<!DOCTYPE html>");
  StartPinnedFetch(index, "127.0.0.1");
  ExpectHttpsSucceeds(index);
}

TEST_F(CurlUrlAsyncFetcherTest, PinnedFetchIgnoresEnvironmentProxy) {
  // A proxy nothing listens on: a fetch through it would fail.
  ScopedEnv https_proxy("https_proxy", "http://127.0.0.1:1");
  ScopedEnv https_proxy_upper("HTTPS_PROXY", "http://127.0.0.1:1");
  ScopedEnv all_proxy("all_proxy", "http://127.0.0.1:1");
  int index = AddTestUrl(
      StrCat("https://localhost:", IntegerToString(https_ca_server_->port()),
             "/html"),
      "<!DOCTYPE html>");
  StartPinnedFetch(index, "127.0.0.1");
  ExpectHttpsSucceeds(index);
}

// Fetches through CurlTestServer's CONNECT proxy, set as the fetcher's proxy
// the way ModPagespeedFetchProxy does.
class CurlUrlAsyncFetcherTestWithTunnel : public CurlUrlAsyncFetcherTest {
 protected:
  void SetUp() override {
    // libcurl applies no_proxy from the environment to a configured proxy
    // too, and a common default such as 127.0.0.1 would bypass the tunnel.
    no_proxy_ = std::make_unique<ScopedEnv>("no_proxy", "example.invalid");
    tunnel_ = std::make_unique<CurlTestServer>(CurlTestServer::kHttpProxy,
                                               CurlTestServer::kTrustedCa,
                                               thread_system_.get());
    ASSERT_TRUE(tunnel_->StartAndWait());
    SetUpWithProxy(tunnel_->host_port().c_str());
  }

  void TearDown() override {
    CurlUrlAsyncFetcherTest::TearDown();
    tunnel_->ShutDown();
    no_proxy_.reset();
  }

  std::unique_ptr<ScopedEnv> no_proxy_;
  std::unique_ptr<CurlTestServer> tunnel_;
};

TEST_F(CurlUrlAsyncFetcherTestWithTunnel, TestHttpsThroughProxy) {
  // The proxy's "200 Connection established" must not be taken for the
  // origin's response.
  curl_fetcher_->SetHttpsOptions("enable");
  TestHttpsSucceeds(StrCat("https://", https_host_, "/html"),
                    "<!DOCTYPE html>");
  ValidateMonitoringStats(1, 0);
  EXPECT_EQ(1, tunnel_->tunnels());
}

TEST_F(CurlUrlAsyncFetcherTestWithTunnel, PinnedFetchIgnoresConfiguredProxy) {
  int index = AddTestUrl(
      StrCat("https://localhost:", IntegerToString(https_ca_server_->port()),
             "/html"),
      "<!DOCTYPE html>");
  StartPinnedFetch(index, "127.0.0.1");
  ExpectHttpsSucceeds(index);
  EXPECT_EQ(0, tunnel_->tunnels());
}

TEST_F(CurlUrlAsyncFetcherTestWithTunnel,
       TestHttpsKeepsUrlHostWithConfiguredProxy) {
  // With a configured proxy the URL's host is not replaced by the Host
  // header's name (the proxy sees the URL's address in CONNECT): the fetch of
  // an IP URL with another name in the Host header goes through the tunnel and
  // is checked against the certificate for the URL's address.
  curl_fetcher_->SetHttpsOptions("enable");
  int index =
      AddTestUrl(StrCat("https://", https_host_, "/html"), "<!DOCTYPE html>");
  request_headers(index)->Add(
      HttpAttributes::kHost,
      StrCat("pagespeed.test:", IntegerToString(https_ca_server_->port())));
  StartFetches(index, index);
  ExpectHttpsSucceeds(index);
  ValidateMonitoringStats(1, 0);
  EXPECT_EQ(1, tunnel_->tunnels());
}

// ---- Fake web server tests (matching Serf, using POSIX sockets) ----

class CurlUrlAsyncFetcherTestFakeWebServer : public CurlUrlAsyncFetcherTest {
 public:
  class FakeWebServerThread : public PosixTcpServerThread {
   public:
    FakeWebServerThread(int desired_listen_port, ThreadSystem* thread_system)
        : PosixTcpServerThread(desired_listen_port, "fake_webserver",
                               thread_system) {}
    ~FakeWebServerThread() override { ShutDown(); }

    void HandleClientConnection(int client_fd) override {
      char request_buffer[kStackBufferSize];
      ssize_t n = read(client_fd, request_buffer, sizeof(request_buffer) - 1);
      (void)n;  // Don't care about the request content

      static const char kResponse[] =
          "HTTP/1.0 282 Fake Status Code\r\n"
          "Content-Length: 500\r\n"
          "Connection: close\r\n"
          "Content-Type: text/plain\r\n"
          "\r\n"
          "This text is less than 500 bytes.\n";

      ssize_t written = write(client_fd, kResponse, strlen(kResponse));
      (void)written;
      // Wait for well over the timeout to make really sure it times out.
      // 4x stays above WaitTillDone's 3x deadline, so a fetcher that never
      // times out fails the wait's own assert.
      WaitForHangupOrTimeout(client_fd, FetcherTimeoutMs() * 1000 * 4);
    }
  };

  static void SetUpTestSuite() {
    PosixTcpServerThread::PickListenPortOnce(&desired_listen_port_);
  }

  void SetUp() override {
    thread_ = std::make_unique<FakeWebServerThread>(desired_listen_port_,
                                                    thread_system_.get());
    ASSERT_TRUE(thread_->Start());
    int port = thread_->GetListeningPort();
    GoogleString proxy_address = StrCat("127.0.0.1:", IntegerToString(port));
    SetUpWithProxy(proxy_address.c_str());
  }

  std::unique_ptr<FakeWebServerThread> thread_;

 private:
  static int desired_listen_port_;
};

int CurlUrlAsyncFetcherTestFakeWebServer::desired_listen_port_ = 0;

TEST_F(CurlUrlAsyncFetcherTestFakeWebServer, TestHangingGet) {
  Variable* timeouts =
      statistics_->GetVariable(CurlStats::kCurlFetchTimeoutCount);
  EXPECT_EQ(0, timeouts->Get());
  int index = AddTestUrl(StrCat("http://", test_host_, "/never_fetched"), "");
  StartFetches(index, index);
  ASSERT_EQ(WaitTillDone(index, index), 1);
  ASSERT_TRUE(fetches_[index]->IsDone());
  EXPECT_EQ(1, timeouts->Get());
  EXPECT_EQ(282, response_headers(index)->status_code());
  EXPECT_STREQ("This text is less than 500 bytes.\n", contents(index));
}

// ---- Idle connection cap (set_idle_connection_timeout_ms) ----
//
// The fetcher keeps a finished fetch's connection for reuse. With a cap it
// closes a connection that has been idle that long, so the origin's side is
// freed (on an Apache prefork origin, a whole child process).

class CurlIdleConnectionTest : public CurlUrlAsyncFetcherTest {
 protected:
  // Answers every request on one keep-alive connection, and records when
  // the client closed it.
  class KeepAliveServerThread : public PosixTcpServerThread {
   public:
    KeepAliveServerThread(ThreadSystem* thread_system, Timer* timer)
        : PosixTcpServerThread(0, "keepalive_server", thread_system),
          timer_(timer),
          mutex_(thread_system->NewMutex()) {}
    ~KeepAliveServerThread() override { ShutDown(); }

    void HandleClientConnection(int client_fd) override {
      static const char kResponse[] =
          "HTTP/1.1 200 OK\r\n"
          "Content-Type: text/plain\r\n"
          "Content-Length: 2\r\n"
          "\r\n"
          "ok";
      GoogleString pending;
      char buffer[kStackBufferSize];
      while (true) {
        struct pollfd pfd;
        pfd.fd = client_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        // A client that never closes is reported by the tests through
        // ClosedAtMs(); this bound only keeps ShutDown() from hanging.
        if (poll(&pfd, 1, kMaxConnectionMs) <= 0) {
          return;
        }
        ssize_t n = read(client_fd, buffer, sizeof(buffer));
        if (n <= 0) {
          ScopedMutex lock(mutex_.get());
          closed_at_ms_ = timer_->NowMonotonicMs();
          return;
        }
        pending.append(buffer, n);
        size_t end;
        while ((end = pending.find("\r\n\r\n")) != GoogleString::npos) {
          pending.erase(0, end + 4);
          {
            ScopedMutex lock(mutex_.get());
            ++requests_;
          }
          ssize_t written = write(client_fd, kResponse, strlen(kResponse));
          (void)written;
        }
      }
    }

    // When the client closed the connection (monotonic ms), or -1.
    int64 ClosedAtMs() const {
      ScopedMutex lock(mutex_.get());
      return closed_at_ms_;
    }

    int Requests() const {
      ScopedMutex lock(mutex_.get());
      return requests_;
    }

   private:
    static const int kMaxConnectionMs = 10 * 1000;

    Timer* timer_;
    std::unique_ptr<AbstractMutex> mutex_;
    int64 closed_at_ms_ = -1;
    int requests_ = 0;
  };

  void SetUp() override {
    CurlUrlAsyncFetcherTest::SetUp();
    server_ = std::make_unique<KeepAliveServerThread>(thread_system_.get(),
                                                      timer_.get());
    ASSERT_TRUE(server_->Start());
    int port = server_->GetListeningPort();
    first_ = AddTestUrl(
        StrCat("http://127.0.0.1:", IntegerToString(port), "/first"), "ok");
    second_ = AddTestUrl(
        StrCat("http://127.0.0.1:", IntegerToString(port), "/second"), "ok");
  }

  void TearDown() override {
    // The fetcher goes first: it holds the server's one connection.
    if (curl_fetcher_ != nullptr) {
      curl_fetcher_->ShutDown();
      curl_fetcher_.reset();
    }
    server_.reset();
    CurlUrlAsyncFetcherTest::TearDown();
  }

  void FetchAndValidate(int index) {
    StartFetch(index);
    ASSERT_EQ(1, WaitTillDone(index, index));
    ValidateFetches(index, index);
  }

  // Waits up to `budget_ms` for the client to close, and returns when it
  // did, or -1.
  int64 WaitForClose(int64 budget_ms) {
    int64 deadline_ms = timer_->NowMonotonicMs() + budget_ms;
    while (server_->ClosedAtMs() < 0 &&
           timer_->NowMonotonicMs() < deadline_ms) {
      usleep(1000);
    }
    return server_->ClosedAtMs();
  }

  std::unique_ptr<KeepAliveServerThread> server_;
  int first_ = -1;
  int second_ = -1;
};

TEST_F(CurlIdleConnectionTest, IdleConnectionClosedAfterCap) {
  const int64 kCapMs = 300;
  curl_fetcher_->set_idle_connection_timeout_ms(kCapMs);
  // Taken before the fetch starts: the fetcher's own clock for the cap starts
  // when the fetch finishes, which is later, so closing at least kCapMs after
  // this holds however late this thread notices the fetch is done.
  int64 start_ms = timer_->NowMonotonicMs();
  FetchAndValidate(first_);

  int64 closed_ms = WaitForClose(5 * 1000);
  ASSERT_LE(0, closed_ms) << "the idle connection was never closed";
  // Not before the cap, and well before libcurl's own two minutes.
  EXPECT_LE(start_ms + kCapMs, closed_ms);
  EXPECT_GT(start_ms + 5 * 1000, closed_ms);
  EXPECT_EQ(1, server_->Requests());
}

TEST_F(CurlIdleConnectionTest, ConnectionReusedWithinCap) {
  // The server accepts a single connection, so the second fetch only
  // succeeds on the first one's connection.
  curl_fetcher_->set_idle_connection_timeout_ms(5 * 1000);
  FetchAndValidate(first_);
  FetchAndValidate(second_);
  EXPECT_EQ(2, server_->Requests());
  EXPECT_GT(0, server_->ClosedAtMs());
}

TEST_F(CurlIdleConnectionTest, IdleConnectionKeptWithoutCap) {
  // The default leaves libcurl's policy alone: the connection outlives a
  // second of idleness, and is closed when the fetcher goes.
  EXPECT_EQ(0, curl_fetcher_->idle_connection_timeout_ms());
  FetchAndValidate(first_);
  EXPECT_GT(0, WaitForClose(1500));

  curl_fetcher_->ShutDown();
  curl_fetcher_.reset();
  EXPECT_LE(0, WaitForClose(5 * 1000));
}

TEST_F(CurlIdleConnectionTest, FetchesWorkAfterIdleClose) {
  // After the cap closed the cached connections the fetcher starts afresh:
  // fetches, and cancelling them, still work.
  curl_fetcher_->set_idle_connection_timeout_ms(100);
  FetchAndValidate(first_);
  ASSERT_LE(0, WaitForClose(5 * 1000));

  EXPECT_TRUE(TestFetch(kModpagespeedSite, kModpagespeedSite));
  usleep(400 * 1000);
  EXPECT_TRUE(TestFetch(kGoogleFavicon, kGoogleFavicon));

  StartFetch(kCgiSlowJs);
  curl_fetcher_->CancelActiveFetches();
  ASSERT_EQ(1, WaitTillDone(kCgiSlowJs, kCgiSlowJs));
  EXPECT_FALSE(fetches_[kCgiSlowJs]->success());
}

// The origin closes a kept connection at the moment the next request goes out
// on it: the fetcher asks again on a new connection, and the fetch succeeds.
TEST_F(CurlUrlAsyncFetcherTest, KeptConnectionClosedUnderARequest) {
  const int listener = socket(AF_INET, SOCK_STREAM, 0);
  ASSERT_LE(0, listener);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof(addr);
  ASSERT_EQ(0, bind(listener, reinterpret_cast<struct sockaddr*>(&addr),
                    sizeof(addr)));
  ASSERT_EQ(0, listen(listener, 5));
  ASSERT_EQ(0, getsockname(listener, reinterpret_cast<struct sockaddr*>(&addr),
                           &length));
  std::atomic<int> requests{0};
  std::thread server([listener, &requests] {
    static const char kResponse[] =
        "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n"
        "Content-Length: 2\r\n\r\nok";
    char buffer[kStackBufferSize];
    // Answers the first request of each connection, and closes at the second.
    for (int i = 0; i < 2; ++i) {
      struct pollfd waiting = {listener, POLLIN, 0};
      if (poll(&waiting, 1, 10 * 1000) <= 0) return;
      const int client = accept(listener, nullptr, nullptr);
      if (client < 0) return;
      if (read(client, buffer, sizeof(buffer)) > 0) {
        ++requests;
        EXPECT_LT(0, write(client, kResponse, strlen(kResponse)));
        struct pollfd next = {client, POLLIN, 0};
        if (poll(&next, 1, 10 * 1000) > 0 &&
            read(client, buffer, sizeof(buffer)) > 0) {
          ++requests;
        }
      }
      close(client);
    }
  });
  const GoogleString url =
      StrCat("http://127.0.0.1:", IntegerToString(ntohs(addr.sin_port)), "/");
  for (int i = 0; i < 2; ++i) {
    const int index = AddTestUrl(url, "ok");
    StartFetch(index);
    EXPECT_EQ(1, WaitTillDone(index, index));
    EXPECT_TRUE(fetches_[index]->success());
    EXPECT_STREQ("ok", contents(index));
  }
  // The second fetch was sent twice: on the kept connection, then on its own.
  EXPECT_EQ(3, requests);
  curl_fetcher_->ShutDown();
  curl_fetcher_.reset();
  server.join();
  close(listener);
}

// ---- What the fetcher records as the original content length ----
//
// With length tracking on, the fetcher adds X-Original-Content-Length when
// the fetch completes, unless the origin sent one.  The value is the number
// of body bytes handed to the fetch, so what it means depends on who decodes
// the content coding: the cases below pin it for a plain and a
// gzip-compressed origin, sized and chunked, with the fetcher's own gzip
// handling on and off.  The native fetcher of the nginx port records something
// else for the same responses (see ngx_fetch_original_length_pin_test.cc);
// the difference between the fetchers is tracked in issue #892.

class CurlOriginalContentLengthTest : public CurlUrlAsyncFetcherTest {
 protected:
  // Answers one connection with a fixed response.
  class CannedResponseThread : public PosixTcpServerThread {
   public:
    CannedResponseThread(const GoogleString& response,
                         ThreadSystem* thread_system)
        : PosixTcpServerThread(0, "canned_response", thread_system),
          response_(response) {}
    ~CannedResponseThread() override { ShutDown(); }

    void HandleClientConnection(int client_fd) override {
      char buffer[kStackBufferSize];
      while (request_.find("\r\n\r\n") == GoogleString::npos) {
        ssize_t n = read(client_fd, buffer, sizeof(buffer));
        if (n <= 0) {
          break;
        }
        request_.append(buffer, n);
      }
      size_t offset = 0;
      while (offset < response_.size()) {
        ssize_t n = write(client_fd, response_.data() + offset,
                          response_.size() - offset);
        if (n <= 0) {
          break;
        }
        offset += n;
      }
    }

    // The request as received.  Only read this after ShutDown().
    const GoogleString& request() const { return request_; }

   private:
    GoogleString response_;
    GoogleString request_;
  };

  struct Case {
    const char* name;
    bool gzip_origin;      // The origin sends Content-Encoding: gzip.
    bool chunked;          // Chunked instead of Content-Length.
    bool fetch_with_gzip;  // The fetcher's own gzip handling.
    bool request_gzip;     // The caller asks for gzip itself.
    const char* origin_original_length;  // Header sent by the origin, or null.
    bool wrong_length = false;           // With chunked: a Content-Length too.
  };

  static GoogleString PlainBody() {
    GoogleString body;
    for (int i = 0; i < 40; ++i) {
      StrAppend(&body, ".rule", IntegerToString(i),
                " { color: blue; margin: 0 auto; }\n");
    }
    return body;
  }

  static GoogleString GzipBody() {
    GoogleString gzipped;
    StringWriter writer(&gzipped);
    EXPECT_TRUE(
        GzipInflater::Deflate(PlainBody(), GzipInflater::kGzip, &writer));
    return gzipped;
  }

  static GoogleString DeflateBody() {
    GoogleString deflated;
    StringWriter writer(&deflated);
    EXPECT_TRUE(
        GzipInflater::Deflate(PlainBody(), GzipInflater::kDeflate, &writer));
    return deflated;
  }

  // For a case with gzip_origin set, the coding the origin uses instead of
  // gzip when deflate_origin_ is set, or the body it sends instead of the
  // compressed one when corrupt_origin_body_ is set.
  GoogleString BuildResponse(const Case& c) const {
    GoogleString body = PlainBody();
    if (c.gzip_origin) {
      if (!corrupt_origin_body_.empty()) {
        body = corrupt_origin_body_;
      } else {
        body = deflate_origin_ ? DeflateBody() : GzipBody();
      }
    }
    GoogleString response =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: text/css\r\n"
        "Connection: close\r\n";
    if (c.gzip_origin) {
      StrAppend(&response,
                "Content-Encoding: ", deflate_origin_ ? "deflate" : "gzip",
                "\r\n");
    }
    if (c.origin_original_length != nullptr) {
      StrAppend(&response,
                "X-Original-Content-Length: ", c.origin_original_length,
                "\r\n");
    }
    if (c.chunked) {
      // Two chunks and the terminator.
      const size_t half = body.size() / 2;
      if (c.wrong_length) {
        StrAppend(&response, "Content-Length: 5\r\n");
      }
      StrAppend(&response, "Transfer-Encoding: chunked\r\n\r\n");
      StrAppend(&response, absl::StrFormat("%zx\r\n", half));
      response.append(body, 0, half);
      StrAppend(&response, absl::StrFormat("\r\n%zx\r\n", body.size() - half));
      response.append(body, half, GoogleString::npos);
      StrAppend(&response, "\r\n0\r\n\r\n");
    } else {
      StrAppend(&response, "Content-Length: ",
                IntegerToString(static_cast<int>(body.size())), "\r\n\r\n");
      response.append(body);
    }
    return response;
  }

  // Fetches the canned response for 'c' with length tracking on and sets
  // '*fetch_index' to the index of the completed fetch.  Call it through
  // ASSERT_NO_FATAL_FAILURE.
  void FetchCase(const Case& c, int* fetch_index) {
    CannedResponseThread server(BuildResponse(c), thread_system_.get());
    ASSERT_TRUE(server.Start());
    const int port = server.GetListeningPort();
    curl_fetcher_->set_track_original_content_length(true);
    curl_fetcher_->set_fetch_with_gzip(c.fetch_with_gzip);
    int index = AddTestUrl(
        StrCat("http://127.0.0.1:", IntegerToString(port), "/style.css"), ".");
    if (c.request_gzip) {
      request_headers(index)->Add(HttpAttributes::kAcceptEncoding,
                                  HttpAttributes::kGzip);
    }
    if (fetcher_for_fetch_case_ != nullptr) {
      fetches_[index]->Reset();
      fetcher_for_fetch_case_->Fetch(urls_[index], &message_handler_,
                                     fetches_[index]);
    } else {
      StartFetch(index);
    }
    EXPECT_EQ(1, WaitTillDone(index, index));
    server.ShutDown();
    last_request_ = server.request();
    *fetch_index = index;
  }

  // The value of the request header 'name' in the last request the canned
  // server received, or "" when it was not sent.
  GoogleString LastRequestHeader(StringPiece name) const {
    StringPieceVector lines;
    SplitStringPieceToVector(last_request_, "\r\n", &lines, true);
    for (StringPiece line : lines) {
      const size_t colon = line.find(':');
      if (colon != StringPiece::npos &&
          StringCaseEqual(line.substr(0, colon), name)) {
        StringPiece value = line.substr(colon + 1);
        TrimWhitespace(&value);
        return value.as_string();
      }
    }
    return "";
  }

  GoogleString last_request_;
  bool deflate_origin_ = false;
  GoogleString corrupt_origin_body_;

  // When set, FetchCase fetches through this fetcher instead of the curl
  // fetcher directly.
  UrlAsyncFetcher* fetcher_for_fetch_case_ = nullptr;

  // The recorded original content length, or -1 when there is none.
  int64 RecordedOriginalLength(int index) {
    const char* header = response_headers(index)->Lookup1(
        HttpAttributes::kXOriginalContentLength);
    int64 value = -1;
    if (header == nullptr || !StringToInt64(header, &value)) {
      return -1;
    }
    return value;
  }
};

// A plain origin: the recorded length is the size of the body, whether the
// response is sized or chunked.
TEST_F(CurlOriginalContentLengthTest, PlainOriginRecordsBodySize) {
  const int64 plain_size = PlainBody().size();
  const Case cases[] = {
      {"sized", false, false, false, false, nullptr},
      {"chunked", false, true, false, false, nullptr},
      {"sized, fetcher gzip on", false, false, true, false, nullptr},
      {"chunked, fetcher gzip on", false, true, true, false, nullptr},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    int index = -1;
    ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
    ASSERT_TRUE(fetches_[index]->success());
    EXPECT_EQ(PlainBody(), contents(index));
    EXPECT_EQ(plain_size, RecordedOriginalLength(index));
  }
}

// A gzip-compressed origin fetched with the fetcher's own gzip handling on
// (issue #894): the fetcher asks for gzip and the body is inflated exactly
// once, by the inflater the same setting installs in front of the fetch.  The
// caller receives the uncompressed body without a Content-Encoding header.
// The bytes counted are the compressed transfer, as in the next test, so the
// recorded length is the compressed size either way.
TEST_F(CurlOriginalContentLengthTest,
       CompressedOriginWithFetcherGzipIsInflatedOnce) {
  const int64 plain_size = PlainBody().size();
  const int64 gzip_size = GzipBody().size();
  ASSERT_LT(gzip_size, plain_size);
  const Case cases[] = {
      {"sized", true, false, true, false, nullptr},
      {"chunked", true, true, true, false, nullptr},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    int index = -1;
    ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
    EXPECT_STREQ("gzip", LastRequestHeader("Accept-Encoding"));
    ASSERT_TRUE(fetches_[index]->success());
    EXPECT_EQ(200, response_headers(index)->status_code());
    EXPECT_FALSE(response_headers(index)->IsGzipped());
    EXPECT_FALSE(
        response_headers(index)->Has(HttpAttributes::kContentEncoding));
    EXPECT_EQ(PlainBody(), contents(index));
    EXPECT_EQ(gzip_size, RecordedOriginalLength(index));
  }
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  EXPECT_EQ(GoogleString::npos, text.find("inflation failure")) << text;
}

// A gzip-compressed origin fetched with the fetcher's own gzip handling on, by
// a caller that asked for gzip itself: the caller receives the compressed
// bytes exactly as the origin sent them, still labelled gzip, and they
// inflate to the plain body.  Nothing in the fetch path decodes them.
TEST_F(CurlOriginalContentLengthTest,
       CompressedOriginWithFetcherGzipAndCallerGzipKeepsLabelledBytes) {
  const GoogleString gzipped = GzipBody();
  const Case cases[] = {
      {"sized", true, false, true, true, nullptr},
      {"chunked", true, true, true, true, nullptr},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    int index = -1;
    ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
    EXPECT_STREQ("gzip", LastRequestHeader("Accept-Encoding"));
    ASSERT_TRUE(fetches_[index]->success());
    EXPECT_TRUE(response_headers(index)->IsGzipped());
    EXPECT_EQ(gzipped, contents(index));
    GoogleString inflated;
    StringWriter inflated_writer(&inflated);
    ASSERT_TRUE(GzipInflater::Inflate(contents(index), GzipInflater::kGzip,
                                      &inflated_writer));
    EXPECT_EQ(PlainBody(), inflated);
    EXPECT_EQ(static_cast<int64>(gzipped.size()),
              RecordedOriginalLength(index));
  }
}

// Passes every fetch on to another fetcher and has no gzip handling of its
// own, like the rate-controlling fetcher that sits between the statistics
// wrapper and the curl fetcher in the default configuration.
class ForwardingFetcher : public UrlAsyncFetcher {
 public:
  explicit ForwardingFetcher(UrlAsyncFetcher* base) : base_(base) {}
  bool SupportsHttps() const override { return base_->SupportsHttps(); }
  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* fetch) override {
    base_->Fetch(url, message_handler, fetch);
  }

 private:
  UrlAsyncFetcher* base_;
};

// The same as the two tests above, with the fetcher wrapped the way it is
// when per-virtual-host statistics are on: the statistics wrapper has the
// gzip handling and does the inflating.  The server context turns the gzip
// handling off on the fetcher it wraps.  With fetch rate limiting off that is
// the curl fetcher itself; with it on (the default) it is the rate-limiting
// wrapper, and the curl fetcher keeps the setting.  Both are covered: the
// results are the same as with the curl fetcher alone.
TEST_F(CurlOriginalContentLengthTest,
       CompressedOriginThroughStatsFetcherMatchesFetcherGzip) {
  const GoogleString gzipped = GzipBody();
  UrlAsyncFetcherStats::InitStats("test_", statistics_.get());
  for (const bool curl_keeps_gzip : {false, true}) {
    SCOPED_TRACE(curl_keeps_gzip ? "curl fetcher keeps gzip handling"
                                 : "curl fetcher gzip handling off");
    ForwardingFetcher forwarding_fetcher(curl_fetcher_.get());
    UrlAsyncFetcherStats stats_fetcher("test_", &forwarding_fetcher,
                                       timer_.get(), statistics_.get());
    stats_fetcher.set_fetch_with_gzip(true);
    fetcher_for_fetch_case_ = &stats_fetcher;
    const Case cases[] = {
        {"sized", true, false, curl_keeps_gzip, false, nullptr},
        {"chunked", true, true, curl_keeps_gzip, false, nullptr},
        {"sized, caller gzip", true, false, curl_keeps_gzip, true, nullptr},
        {"chunked, caller gzip", true, true, curl_keeps_gzip, true, nullptr},
    };
    for (const Case& c : cases) {
      SCOPED_TRACE(c.name);
      int index = -1;
      ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
      EXPECT_STREQ("gzip", LastRequestHeader("Accept-Encoding"));
      ASSERT_TRUE(fetches_[index]->success());
      EXPECT_EQ(c.request_gzip, response_headers(index)->IsGzipped());
      EXPECT_EQ(c.request_gzip ? gzipped : PlainBody(), contents(index));
      EXPECT_EQ(static_cast<int64>(gzipped.size()),
                RecordedOriginalLength(index));
    }
    fetcher_for_fetch_case_ = nullptr;
  }
}

// A deflate-compressed origin, fetched with the fetcher's own gzip handling
// on, is inflated once as well; a caller that asked for compression gets the
// deflate bytes, labelled deflate.
TEST_F(CurlOriginalContentLengthTest, DeflateOriginWithFetcherGzip) {
  const GoogleString deflated = DeflateBody();
  deflate_origin_ = true;
  const Case cases[] = {
      {"sized", true, false, true, false, nullptr},
      {"chunked", true, true, true, false, nullptr},
      {"sized, caller gzip", true, false, true, true, nullptr},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    int index = -1;
    ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
    ASSERT_TRUE(fetches_[index]->success());
    if (c.request_gzip) {
      EXPECT_STREQ("deflate", response_headers(index)->Lookup1(
                                  HttpAttributes::kContentEncoding));
      EXPECT_EQ(deflated, contents(index));
    } else {
      EXPECT_FALSE(
          response_headers(index)->Has(HttpAttributes::kContentEncoding));
      EXPECT_EQ(PlainBody(), contents(index));
    }
  }
}

// An origin that labels a body gzip which is not: with the fetcher's own gzip
// handling on, the inflater rejects it and the fetch fails.
TEST_F(CurlOriginalContentLengthTest, CorruptGzipOriginWithFetcherGzipFails) {
  corrupt_origin_body_ = PlainBody();
  const Case c = {"corrupt", true, false, true, false, nullptr};
  int index = -1;
  ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
  EXPECT_FALSE(fetches_[index]->success());
  GoogleString text;
  StringWriter text_writer(&text);
  message_handler_.Dump(&text_writer);
  EXPECT_NE(GoogleString::npos, text.find("inflation failure")) << text;
}

// A gzip-compressed origin fetched with the fetcher's own gzip handling off,
// by a caller that asked for gzip itself and inflates afterwards (this is how
// the fetcher is set up when another layer does the inflating): the bytes
// counted are the compressed transfer, so the recorded "original" length is
// the COMPRESSED size.  It is not the size of the resource before
// optimization, and a caller that needs that must not take it from this
// header.
TEST_F(CurlOriginalContentLengthTest,
       CompressedOriginWithoutFetcherGzipRecordsCompressedSize) {
  const GoogleString gzipped = GzipBody();
  const int64 plain_size = PlainBody().size();
  const int64 gzip_size = gzipped.size();
  ASSERT_LT(gzip_size, plain_size);
  const Case cases[] = {
      {"sized", true, false, false, true, nullptr},
      {"chunked", true, true, false, true, nullptr},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.name);
    int index = -1;
    ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
    ASSERT_TRUE(fetches_[index]->success());
    EXPECT_TRUE(response_headers(index)->IsGzipped());
    EXPECT_EQ(gzipped, contents(index));
    EXPECT_EQ(gzip_size, RecordedOriginalLength(index));
  }
}

// A length the origin states itself is kept as it is.
TEST_F(CurlOriginalContentLengthTest, OriginSuppliedLengthIsKept) {
  const Case c = {"origin header", false, false, false, false, "12345"};
  int index = -1;
  ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
  ASSERT_TRUE(fetches_[index]->success());
  EXPECT_EQ(12345, RecordedOriginalLength(index));
}

// Transfer-Encoding overrides a Content-Length, which is not kept then: the
// body that is passed on has another length.
TEST_F(CurlOriginalContentLengthTest, ChunkedBodyDropsContentLength) {
  Case c = {"chunked", false, true, false, false, nullptr};
  c.wrong_length = true;
  int index = -1;
  ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
  ASSERT_TRUE(fetches_[index]->success());
  EXPECT_EQ(PlainBody(), fetches_[index]->buffer());
  EXPECT_FALSE(response_headers(index)->Has(HttpAttributes::kContentLength));
}

// Every request the fetcher sends carries the module's marker in its
// User-Agent, appended to whatever the caller supplied or to the fetcher's
// own name when the caller supplied none.  A server uses it to recognize the
// module's own fetches.
TEST_F(CurlOriginalContentLengthTest, EveryRequestCarriesTheModuleMarker) {
  const Case c = {"plain", false, false, false, false, nullptr};
  int index = -1;
  ASSERT_NO_FATAL_FAILURE(FetchCase(c, &index));
  ASSERT_TRUE(fetches_[index]->success());
  const GoogleString default_user_agent = LastRequestHeader("User-Agent");
  EXPECT_TRUE(strings::StartsWith(default_user_agent, "CurlPagespeed ("))
      << default_user_agent;
  EXPECT_NE(GoogleString::npos,
            default_user_agent.find(kModPagespeedSubrequestUserAgent))
      << default_user_agent;

  CannedResponseThread server(BuildResponse(c), thread_system_.get());
  ASSERT_TRUE(server.Start());
  index = AddTestUrl(
      StrCat("http://127.0.0.1:", IntegerToString(server.GetListeningPort()),
             "/style.css"),
      ".");
  request_headers(index)->Add(HttpAttributes::kUserAgent, "VisitorBrowser/1.0");
  StartFetch(index);
  ASSERT_EQ(1, WaitTillDone(index, index));
  server.ShutDown();
  last_request_ = server.request();
  const GoogleString passed_user_agent = LastRequestHeader("User-Agent");
  EXPECT_TRUE(strings::StartsWith(passed_user_agent, "VisitorBrowser/1.0 ("))
      << passed_user_agent;
  EXPECT_NE(GoogleString::npos,
            passed_user_agent.find(kModPagespeedSubrequestUserAgent))
      << passed_user_agent;
}

// With the fetcher's own gzip handling on it asks for gzip itself; with it
// off it adds no Accept-Encoding of its own.
TEST_F(CurlOriginalContentLengthTest, FetcherGzipDecidesAcceptEncoding) {
  const Case off = {"off", false, false, false, false, nullptr};
  int index = -1;
  ASSERT_NO_FATAL_FAILURE(FetchCase(off, &index));
  EXPECT_STREQ("", LastRequestHeader("Accept-Encoding"));
  const Case on = {"on", false, false, true, false, nullptr};
  ASSERT_NO_FATAL_FAILURE(FetchCase(on, &index));
  EXPECT_STREQ("gzip", LastRequestHeader("Accept-Encoding"));
}

// Without tracking nothing is recorded.
TEST_F(CurlOriginalContentLengthTest, NothingRecordedWithoutTracking) {
  StartFetch(kModpagespeedSite);
  ASSERT_EQ(1, WaitTillDone(kModpagespeedSite, kModpagespeedSite));
  EXPECT_FALSE(response_headers(kModpagespeedSite)
                   ->Has(HttpAttributes::kXOriginalContentLength));
}

}  // namespace net_instaweb

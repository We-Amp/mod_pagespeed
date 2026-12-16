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

// Unit tests for CircuitBreakerFetcher: what it passes through to the
// fetcher it wraps.

#include "pagespeed/system/circuit_breaker_fetcher.h"

#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/opt/http/request_context.h"
#include "pagespeed/system/circuit_breaker.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {

namespace {

// Records the calls the wrapper forwards. The wrapper owns this fetcher, so
// the counts live in the test fixture.
class RecordingFetcher : public UrlAsyncFetcher {
 public:
  RecordingFetcher(int* shutdown_calls, int64 timeout_ms, bool https)
      : shutdown_calls_(shutdown_calls),
        timeout_ms_(timeout_ms),
        https_(https) {}

  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* fetch) override {
    fetch->Done(false);
  }

  bool SupportsHttps() const override { return https_; }
  int64 timeout_ms() override { return timeout_ms_; }
  void ShutDown() override { ++*shutdown_calls_; }

 private:
  int* shutdown_calls_;
  int64 timeout_ms_;
  bool https_;
};

// Answers every fetch with 'status' (and success), or fails it when status
// is 0, counting the fetches that reach it.
class ScriptedFetcher : public UrlAsyncFetcher {
 public:
  ScriptedFetcher(int* status, int* fetch_calls)
      : status_(status), fetch_calls_(fetch_calls) {}

  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* fetch) override {
    ++*fetch_calls_;
    if (*status_ == 0) {
      fetch->Done(false);
      return;
    }
    fetch->response_headers()->SetStatusAndReason(
        static_cast<HttpStatus::Code>(*status_));
    fetch->HeadersComplete();
    fetch->Done(true);
  }

 private:
  int* status_;
  int* fetch_calls_;
};

// A fetch made while rewriting a page, to optimize what it references.
class BackgroundFetch : public StringAsyncFetch {
 public:
  using StringAsyncFetch::StringAsyncFetch;
  bool IsBackgroundFetch() const override { return true; }
};

class CircuitBreakerFetcherTest : public testing::Test {
 protected:
  CircuitBreakerFetcherTest()
      : timer_(thread_system_.NewMutex(), MockTimer::kApr_5_2010_ms),
        breaker_(CircuitBreaker::Config(), &timer_) {}

  std::unique_ptr<CircuitBreakerFetcher> MakeFetcher(int64 timeout_ms,
                                                     bool https) {
    return std::make_unique<CircuitBreakerFetcher>(
        new RecordingFetcher(&shutdown_calls_, timeout_ms, https), &breaker_);
  }

  NullThreadSystem thread_system_;
  MockTimer timer_;
  CircuitBreaker breaker_;
  GoogleMessageHandler handler_;
  int shutdown_calls_ = 0;
};

// Without this the wrapped fetcher, and any background thread it runs, keeps
// going after the server shuts its fetchers down.
TEST_F(CircuitBreakerFetcherTest, ShutDownReachesWrappedFetcher) {
  std::unique_ptr<CircuitBreakerFetcher> fetcher = MakeFetcher(1000, true);
  EXPECT_EQ(0, shutdown_calls_);
  fetcher->ShutDown();
  EXPECT_EQ(1, shutdown_calls_);
}

TEST_F(CircuitBreakerFetcherTest, TimeoutIsWrappedFetchers) {
  EXPECT_EQ(1234, MakeFetcher(1234, true)->timeout_ms());
  EXPECT_EQ(
      UrlAsyncFetcher::kUnspecifiedTimeout,
      MakeFetcher(UrlAsyncFetcher::kUnspecifiedTimeout, true)->timeout_ms());
}

TEST_F(CircuitBreakerFetcherTest, HttpsSupportIsWrappedFetchers) {
  EXPECT_TRUE(MakeFetcher(1000, true)->SupportsHttps());
  EXPECT_FALSE(MakeFetcher(1000, false)->SupportsHttps());
}

// The breaker opens after failure_threshold failures, skips fetches while
// open, lets a test fetch through once timeout_ms has passed, and closes
// again after success_threshold successes.  It logs each state change once,
// and nothing for single fetches.
TEST_F(CircuitBreakerFetcherTest, OpensSkipsAndRecovers) {
  CircuitBreaker::Config config;
  config.failure_threshold = 2;
  config.success_threshold = 2;
  config.timeout_ms = 1000;
  MockMessageHandler log(thread_system_.NewMutex());
  CircuitBreaker breaker(config, &timer_, &log);
  int status = 0;
  int fetch_calls = 0;
  CircuitBreakerFetcher fetcher(new ScriptedFetcher(&status, &fetch_calls),
                                &breaker);
  auto fetch_once = [this, &fetcher]() {
    BackgroundFetch fetch(
        RequestContext::NewTestRequestContext(&thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler_, &fetch);
    EXPECT_TRUE(fetch.done());
    return fetch.response_headers()->status_code();
  };

  // A 4xx answer is the client's error and does not count.
  status = HttpStatus::kNotFound;
  fetch_once();
  status = 0;
  fetch_once();
  EXPECT_EQ(CircuitBreaker::State::CLOSED, breaker.GetState());
  EXPECT_EQ(0, log.TotalMessages());
  fetch_once();
  EXPECT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());
  EXPECT_EQ(3, fetch_calls);
  EXPECT_EQ(1, log.MessagesOfType(kWarning));

  // Open: skipped with a 503, the origin is not asked, nothing is logged.
  EXPECT_EQ(HttpStatus::kUnavailable, fetch_once());
  EXPECT_EQ(HttpStatus::kUnavailable, fetch_once());
  EXPECT_EQ(3, fetch_calls);
  EXPECT_EQ(1, log.TotalMessages());

  // After the timeout a test fetch goes through; a failure opens it again.
  timer_.AdvanceMs(1000);
  fetch_once();
  EXPECT_EQ(4, fetch_calls);
  EXPECT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());

  // Next time two successes close it.
  timer_.AdvanceMs(1000);
  status = HttpStatus::kOK;
  fetch_once();
  EXPECT_EQ(CircuitBreaker::State::HALF_OPEN, breaker.GetState());
  fetch_once();
  EXPECT_EQ(CircuitBreaker::State::CLOSED, breaker.GetState());
  EXPECT_EQ(6, fetch_calls);
  // Open, half-open, open, half-open, closed: five changes, five lines.
  EXPECT_EQ(2, log.MessagesOfType(kWarning));
  EXPECT_EQ(5, log.TotalMessages());
}

// While the breaker is open, a user-facing fetch (the input of an optimized
// resource URL a client asks for) still reaches the origin, and does not
// move the breaker on, even once timeout_ms has passed.
TEST_F(CircuitBreakerFetcherTest, UserFacingFetchGoesThroughWhileOpen) {
  CircuitBreaker::Config config;
  config.failure_threshold = 1;
  config.timeout_ms = 1000;
  CircuitBreaker breaker(config, &timer_);
  int status = 0;
  int fetch_calls = 0;
  CircuitBreakerFetcher fetcher(new ScriptedFetcher(&status, &fetch_calls),
                                &breaker);
  {
    BackgroundFetch failing(
        RequestContext::NewTestRequestContext(&thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler_, &failing);
  }
  ASSERT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());

  status = HttpStatus::kOK;
  for (int64 advance_ms : {0, 1000}) {
    timer_.AdvanceMs(advance_ms);
    StringAsyncFetch user_facing(
        RequestContext::NewTestRequestContext(&thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler_, &user_facing);
    EXPECT_TRUE(user_facing.done());
    EXPECT_TRUE(user_facing.success());
    EXPECT_EQ(HttpStatus::kOK, user_facing.response_headers()->status_code());
    EXPECT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());
  }
  EXPECT_EQ(3, fetch_calls);
}

// User-facing fetches never feed the breaker: failures from outside
// requests do not open it, and in HALF_OPEN they neither reopen it nor count
// toward closing it.
TEST_F(CircuitBreakerFetcherTest, UserFacingResultsDoNotMoveTheBreaker) {
  CircuitBreaker::Config config;
  config.failure_threshold = 2;
  config.success_threshold = 2;
  config.timeout_ms = 1000;
  CircuitBreaker breaker(config, &timer_);
  int status = 0;
  int fetch_calls = 0;
  CircuitBreakerFetcher fetcher(new ScriptedFetcher(&status, &fetch_calls),
                                &breaker);
  auto user_facing_fetch = [this, &fetcher]() {
    StringAsyncFetch fetch(
        RequestContext::NewTestRequestContext(&thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler_, &fetch);
    EXPECT_TRUE(fetch.done());
  };
  auto background_fetch = [this, &fetcher]() {
    BackgroundFetch fetch(
        RequestContext::NewTestRequestContext(&thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler_, &fetch);
    EXPECT_TRUE(fetch.done());
  };

  // Closed: failing user-facing fetches, as many as the threshold and more.
  for (int i = 0; i < 3; ++i) {
    user_facing_fetch();
  }
  EXPECT_EQ(CircuitBreaker::State::CLOSED, breaker.GetState());
  EXPECT_EQ(0, breaker.GetFailureCount());

  // Open it with background failures, then let one test fetch succeed.
  background_fetch();
  background_fetch();
  ASSERT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());
  timer_.AdvanceMs(1000);
  status = HttpStatus::kOK;
  background_fetch();
  ASSERT_EQ(CircuitBreaker::State::HALF_OPEN, breaker.GetState());

  // Half-open: a failing user-facing fetch does not reopen it, and a
  // succeeding one does not count toward closing it.
  status = 0;
  user_facing_fetch();
  EXPECT_EQ(CircuitBreaker::State::HALF_OPEN, breaker.GetState());
  status = HttpStatus::kOK;
  user_facing_fetch();
  EXPECT_EQ(CircuitBreaker::State::HALF_OPEN, breaker.GetState());
  EXPECT_EQ(1, breaker.GetSuccessCount());

  // The second background success closes it.
  background_fetch();
  EXPECT_EQ(CircuitBreaker::State::CLOSED, breaker.GetState());
  EXPECT_EQ(9, fetch_calls);
}

// A skipped fetch is marked as load shedding, so the HTTP cache remembers it
// as dropped, not as the origin failing: briefly, and a user-facing fetch of
// the same input tries again.
TEST_F(CircuitBreakerFetcherTest, SkippedFetchIsRememberedAsDropped) {
  CircuitBreaker::Config config;
  config.failure_threshold = 1;
  CircuitBreaker breaker(config, &timer_);
  breaker.RecordFailure();
  ASSERT_EQ(CircuitBreaker::State::OPEN, breaker.GetState());
  int status = HttpStatus::kOK;
  int fetch_calls = 0;
  CircuitBreakerFetcher fetcher(new ScriptedFetcher(&status, &fetch_calls),
                                &breaker);
  BackgroundFetch skipped(
      RequestContext::NewTestRequestContext(&thread_system_));
  fetcher.Fetch("http://origin.example.com/a.css", &handler_, &skipped);
  EXPECT_EQ(0, fetch_calls);
  ASSERT_TRUE(skipped.done());
  EXPECT_FALSE(skipped.success());
  EXPECT_STREQ(
      "1", skipped.response_headers()->Lookup1(HttpAttributes::kXPsaLoadShed));
  EXPECT_EQ(kFetchStatusDropped,
            HttpCacheFailure::ClassifyFailure(*skipped.response_headers(), "",
                                              false /* physical success */,
                                              true /* cacheable */));
}

}  // namespace

}  // namespace net_instaweb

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
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/system/circuit_breaker.h"
#include "test/pagespeed/kernel/base/gtest.h"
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

class CircuitBreakerFetcherTest : public testing::Test {
 protected:
  CircuitBreakerFetcherTest()
      : timer_(thread_system_.NewMutex(), MockTimer::kApr_5_2010_ms),
        breaker_(CircuitBreaker::Config(), &timer_) {}

  std::unique_ptr<CircuitBreakerFetcher> MakeFetcher(int64 timeout_ms,
                                                     bool https) {
    return std::make_unique<CircuitBreakerFetcher>(
        new RecordingFetcher(&shutdown_calls_, timeout_ms, https), &breaker_,
        &handler_);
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

}  // namespace

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// What an Apache child does before it frees its memory: the tick threads of
// all its server contexts and the purge refresher stop within one shared
// deadline, and a thread that is still at work is reported.

#include <chrono>
#include <cstring>
#include <functional>
#include <future>
#include <memory>
#include <vector>

#include "httpd.h"  // NOLINT
#include "net/instaweb/rewriter/public/process_context.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/apache/apache_server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/system/daemon_file_purge_refresher.h"
#include "pagespeed/system/daemon_html_tick_runner.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

using Tick = DaemonHtmlTickRunner::Tick;

// Work that runs until it is let go.
class HeldWork {
 public:
  std::function<void()> Work() {
    return [this] {
      started_.set_value();
      release_.get_future().wait();
    };
  }
  void WaitUntilStarted() { started_.get_future().wait(); }
  void Release() { release_.set_value(); }

 private:
  std::promise<void> started_;
  std::promise<void> release_;
};

class ApacheStopBackgroundThreadsTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();
    ApacheRewriteDriverFactory::Initialize();
    memset(&server_, 0, sizeof(server_));
    server_.server_hostname = const_cast<char*>("www.example.test");
    server_.port = 80;
    factory_ = std::make_unique<ApacheRewriteDriverFactory>(process_context_,
                                                            &server_, "test");
    factory_->Init();
    for (int i = 0; i < 3; ++i) {
      // The factory owns them.
      contexts_.push_back(factory_->MakeApacheServerContext(&server_));
    }
  }

  void TearDown() override {
    factory_.reset();
    ApacheRewriteDriverFactory::Terminate();
    MockApache::Terminate();
  }

  DaemonHtmlTickRunner* runner(int i) {
    return contexts_[i]->daemon_html_tick_runner_for_testing();
  }

  bool Stop(int64 timeout_ms) {
    const auto start = std::chrono::steady_clock::now();
    const bool stopped = ApacheRewriteDriverFactory::StopBackgroundThreadsOf(
        contexts_, &refresher_, timeout_ms);
    took_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - start)
                   .count();
    return stopped;
  }

  ProcessContext process_context_;
  server_rec server_;
  DaemonFilePurgeRefresher refresher_;
  std::unique_ptr<ApacheRewriteDriverFactory> factory_;
  std::vector<ApacheServerContext*> contexts_;
  int64 took_ms_ = 0;
};

TEST_F(ApacheStopBackgroundThreadsTest, NothingRunning) {
  EXPECT_TRUE(Stop(60 * 1000));
  EXPECT_LT(took_ms_, 30 * 1000);
  // No tick starts after the stop.
  EXPECT_FALSE(runner(0)->Post(Tick::kPurgePoll, [] {}));
}

TEST_F(ApacheStopBackgroundThreadsTest, WaitsForATickThatEnds) {
  HeldWork tick;
  ASSERT_TRUE(runner(1)->Post(Tick::kPurgePoll, tick.Work()));
  tick.WaitUntilStarted();
  std::future<bool> stopped =
      std::async(std::launch::async, [this] { return Stop(60 * 1000); });
  EXPECT_EQ(std::future_status::timeout,
            stopped.wait_for(std::chrono::milliseconds(100)));
  tick.Release();
  EXPECT_TRUE(stopped.get());
}

TEST_F(ApacheStopBackgroundThreadsTest, OneDeadlineForAll) {
  HeldWork ticks[3];
  HeldWork refresh;
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(runner(i)->Post(Tick::kPurgePoll, ticks[i].Work()));
    ticks[i].WaitUntilStarted();
  }
  ASSERT_TRUE(refresher_.Post(this, refresh.Work()));
  refresh.WaitUntilStarted();
  EXPECT_FALSE(Stop(1000));
  EXPECT_GE(took_ms_, 900);
  // Four threads at work, each with a limit of its own, would take 4 s.
  EXPECT_LT(took_ms_, 3000);
  // The ones after the first that did not stop were asked too.
  EXPECT_FALSE(runner(2)->Post(Tick::kStatistics, [] {}));
  for (HeldWork& tick : ticks) tick.Release();
  refresh.Release();
}

TEST_F(ApacheStopBackgroundThreadsTest, ARefreshThatTheLastTickPosted) {
  HeldWork tick;
  HeldWork refresh;
  ASSERT_TRUE(runner(0)->Post(Tick::kPurgePoll, [&] {
    tick.Work()();
    EXPECT_TRUE(refresher_.Post(this, refresh.Work()));
  }));
  tick.WaitUntilStarted();
  tick.Release();
  refresh.WaitUntilStarted();
  EXPECT_FALSE(Stop(200));
  refresh.Release();
  EXPECT_TRUE(Stop(60 * 1000));
}

}  // namespace
}  // namespace net_instaweb

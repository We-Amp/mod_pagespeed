// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The resource fetcher closes its idle connections also on a threaded MPM:
// an event child that is told to stop waits for them.

#include <cstring>
#include <memory>

#include "ap_mpm.h"  // NOLINT
#include "httpd.h"   // NOLINT
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "net/instaweb/rewriter/public/process_context.h"
#include "pagespeed/apache/apache_mpm_detection.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/curl_url_async_fetcher.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

class TestFactory : public ApacheRewriteDriverFactory {
 public:
  using ApacheRewriteDriverFactory::AllocateFetcher;
  using ApacheRewriteDriverFactory::ApacheRewriteDriverFactory;
};

TEST(ApacheFetcherIdleConnectionTest, ClosesIdleConnectionsOnAThreadedMpm) {
  MockApache::Initialize();
  ApacheRewriteDriverFactory::Initialize();
  ASSERT_EQ(AP_MPMQ_STATIC, QueryMpmThreadInfo().is_threaded);
  {
    server_rec server;
    memset(&server, 0, sizeof(server));
    server.server_hostname = const_cast<char*>("www.example.test");
    server.port = 80;
    ProcessContext process_context;
    std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
    SimpleStats statistics(threads.get());
    ApacheRewriteDriverFactory::InitStats(&statistics);
    TestFactory factory(process_context, &server, "test");
    factory.SetStatistics(&statistics);
    factory.Init();
    factory.ChildInit();  // Lets the fetcher start its thread.
    SystemRewriteOptions options(threads.get());
    std::unique_ptr<UrlAsyncFetcher> fetcher(factory.AllocateFetcher(&options));
    auto* const curl = dynamic_cast<CurlUrlAsyncFetcher*>(fetcher.get());
    ASSERT_NE(nullptr, curl);
    EXPECT_EQ(1000, curl->idle_connection_timeout_ms());
    fetcher->ShutDown();
  }
  ApacheRewriteDriverFactory::Terminate();
  MockApache::Terminate();
}

}  // namespace
}  // namespace net_instaweb

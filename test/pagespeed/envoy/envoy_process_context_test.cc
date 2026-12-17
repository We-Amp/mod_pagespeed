// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/envoy/envoy_process_context.h"

#include "envoy/event/dispatcher.h"
#include "gtest/gtest.h"
// EnvoyProcessContext's inline destructor destroys these members.
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/envoy/envoy_rewrite_driver_factory.h"
#include "source/common/thread_local/thread_local_impl.h"
#include "test/test_common/utility.h"

namespace net_instaweb {
namespace {

// The exit hook runs once, on the main thread, when Envoy tears down the
// main thread's thread-local storage at exit; that is after the workers have
// stopped, which Envoy does between the two calls below.
TEST(CallOnMainThreadExitTest, RunsWhenTheMainThreadTearsDownItsStorage) {
  Envoy::Api::ApiPtr api = Envoy::Api::createApiForTest();
  Envoy::Event::DispatcherPtr dispatcher = api->allocateDispatcher("main");
  Envoy::ThreadLocal::InstanceImpl tls;
  tls.registerThread(*dispatcher, /* main_thread= */ true);

  int calls = 0;
  CallOnMainThreadExit(tls, *dispatcher, [&calls]() { ++calls; });
  EXPECT_EQ(0, calls);

  // Server exit: global threading stops first, then the workers stop, and
  // only then does the main thread release its thread-local objects.
  tls.shutdownGlobalThreading();
  EXPECT_EQ(0, calls);
  tls.shutdownThread();
  EXPECT_EQ(1, calls);
}

// The process context shuts down from that hook: once, and a second call
// changes nothing.
TEST(CallOnMainThreadExitTest, ShutsTheProcessContextDownOnce) {
  Envoy::Api::ApiPtr api = Envoy::Api::createApiForTest();
  Envoy::Event::DispatcherPtr dispatcher = api->allocateDispatcher("main");
  Envoy::ThreadLocal::InstanceImpl tls;
  tls.registerThread(*dispatcher, /* main_thread= */ true);

  EnvoyProcessContext process_context;
  CallOnMainThreadExit(tls, *dispatcher,
                       [&process_context]() { process_context.ShutDown(); });
  EXPECT_FALSE(process_context.is_shut_down());
  tls.shutdownGlobalThreading();
  tls.shutdownThread();
  EXPECT_TRUE(process_context.is_shut_down());
  // The proxy fetch factory outlives the shutdown: filters hold it.
  EXPECT_NE(nullptr, process_context.proxy_fetch_factory());
  process_context.ShutDown();
  EXPECT_TRUE(process_context.is_shut_down());
}

}  // namespace
}  // namespace net_instaweb

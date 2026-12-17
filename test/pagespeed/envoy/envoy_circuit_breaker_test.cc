// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The filter's circuit_breaker setting: read from the proto, and in effect
// on the fetcher the process context makes.

#include <memory>

#include "gtest/gtest.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/rewriter/public/process_context.h"
// EnvoyProcessContext's inline destructor destroys these members.
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/envoy/envoy_process_context.h"
#include "pagespeed/envoy/envoy_rewrite_driver_factory.h"
#include "pagespeed/envoy/envoy_server_context.h"
#include "pagespeed/envoy/http_filter.h"
#include "pagespeed/envoy/http_filter.pb.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/opt/http/request_context.h"
#include "pagespeed/system/circuit_breaker.h"

namespace net_instaweb {
namespace {

TEST(CircuitBreakerConfigFromProtoTest, NoBlockLeavesTheBreakerOff) {
  pagespeed::Decoder proto_config;
  EXPECT_FALSE(
      Envoy::Http::CircuitBreakerConfigFromProto(proto_config).enabled);
}

TEST(CircuitBreakerConfigFromProtoTest, BlockWithoutEnabledTurnsItOn) {
  pagespeed::Decoder proto_config;
  proto_config.mutable_circuit_breaker()->set_failure_threshold(3);
  proto_config.mutable_circuit_breaker()->set_success_threshold(4);
  proto_config.mutable_circuit_breaker()->set_timeout_ms(5000);
  EnvoyCircuitBreakerConfig config =
      Envoy::Http::CircuitBreakerConfigFromProto(proto_config);
  EXPECT_TRUE(config.enabled);
  EXPECT_EQ(3, config.failure_threshold);
  EXPECT_EQ(4, config.success_threshold);
  EXPECT_EQ(5000, config.timeout_ms);
}

TEST(CircuitBreakerConfigFromProtoTest, EnabledFalseTurnsItOff) {
  pagespeed::Decoder proto_config;
  proto_config.mutable_circuit_breaker()->set_enabled(false);
  EXPECT_FALSE(
      Envoy::Http::CircuitBreakerConfigFromProto(proto_config).enabled);
}

TEST(CircuitBreakerConfigFromProtoTest, EnabledTrueTurnsItOn) {
  pagespeed::Decoder proto_config;
  proto_config.mutable_circuit_breaker()->set_enabled(true);
  EXPECT_TRUE(Envoy::Http::CircuitBreakerConfigFromProto(proto_config).enabled);
}

// A fetch made while rewriting a page, to optimize what it references: the
// only kind the circuit breaker skips.
class BackgroundFetch : public StringAsyncFetch {
 public:
  using StringAsyncFetch::StringAsyncFetch;
  bool IsBackgroundFetch() const override { return true; }
};

UrlAsyncFetcher* ProcessFetcher(EnvoyProcessContext* process_context) {
  // The fetcher the server context took at start-up; asking again with the
  // same options returns that same fetcher.
  return process_context->driver_factory()->GetFetcher(
      process_context->server_context()->global_system_rewrite_options());
}

// With the breaker configured, the process's resource fetcher goes through
// it: once the breaker is open, a background fetch fails at once with a 503
// and never reaches the network.
TEST(EnvoyProcessContextCircuitBreakerTest, ConfiguredBreakerWrapsTheFetcher) {
  EnvoyCacheConfig cache_config;
  cache_config.circuit_breaker.enabled = true;
  cache_config.circuit_breaker.failure_threshold = 1;
  cache_config.circuit_breaker.timeout_ms = 60000;
  // Declared before the context, so it outlives any fetch still running.
  std::unique_ptr<BackgroundFetch> fetch;
  EnvoyProcessContext process_context(cache_config);

  CircuitBreaker* breaker = process_context.driver_factory()->circuit_breaker();
  ASSERT_NE(nullptr, breaker);
  breaker->RecordFailure();
  ASSERT_EQ(CircuitBreaker::State::OPEN, breaker->GetState());

  fetch =
      std::make_unique<BackgroundFetch>(RequestContext::NewTestRequestContext(
          process_context.driver_factory()->thread_system()));
  ProcessFetcher(&process_context)
      ->Fetch("http://127.0.0.1:1/style.css", process_context.message_handler(),
              fetch.get());
  ASSERT_TRUE(fetch->done());
  EXPECT_FALSE(fetch->success());
  EXPECT_EQ(HttpStatus::kUnavailable, fetch->response_headers()->status_code());
  EXPECT_STREQ("open", fetch->response_headers()->Lookup1(
                           "X-PageSpeed-Circuit-Breaker"));
}

TEST(EnvoyProcessContextCircuitBreakerTest, NoBreakerByDefault) {
  EnvoyProcessContext process_context{EnvoyCacheConfig()};
  EXPECT_EQ(nullptr, process_context.driver_factory()->circuit_breaker());
}

TEST(EnvoyProcessContextCircuitBreakerTest, DisabledBreakerIsNotMade) {
  EnvoyCacheConfig cache_config;
  cache_config.circuit_breaker.enabled = false;
  cache_config.circuit_breaker.failure_threshold = 1;
  EnvoyProcessContext process_context(cache_config);
  EXPECT_EQ(nullptr, process_context.driver_factory()->circuit_breaker());
}

}  // namespace
}  // namespace net_instaweb

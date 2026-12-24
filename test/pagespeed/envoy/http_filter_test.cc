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

// Unit tests for HttpPageSpeedDecoderFilter request-header handling.
// Integration testing of the full request path requires the system tests.

#include "pagespeed/envoy/http_filter.h"

#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "net/instaweb/rewriter/public/process_context.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/envoy/envoy_admin_fetch.h"
#include "pagespeed/envoy/envoy_async_fetch.h"
#include "pagespeed/envoy/envoy_base_fetch.h"
#include "pagespeed/envoy/envoy_rewrite_driver_factory.h"
#include "pagespeed/envoy/envoy_rewrite_options.h"
#include "pagespeed/envoy/envoy_server_context.h"
#include "pagespeed/envoy/header_utils.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/time_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/opt/http/request_context.h"
#include "pagespeed/system/circuit_breaker.h"
#include "pagespeed/system/circuit_breaker_fetcher.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/system_request_context.h"
#include "pagespeed/system/system_server_context.h"
#include "pagespeed/system/system_thread_system.h"
#include "source/common/network/address_impl.h"
#include "source/common/stats/isolated_store_impl.h"
#include "test/mocks/ssl/mocks.h"
#include "test/pagespeed/envoy/mocks.h"

namespace net_instaweb {
namespace {

using Envoy::Http::FilterHeadersStatus;

// Test fixture with a real EnvoyServerContext, mirroring
// envoy_server_context_test.cc.
class HttpFilterTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() { EnvoyRewriteOptions::Initialize(); }
  static void TearDownTestSuite() { EnvoyRewriteOptions::Terminate(); }

  void SetUp() override {
    thread_system_ = new SystemThreadSystem();
    factory_ = std::make_unique<EnvoyRewriteDriverFactory>(
        ProcessContext(), thread_system_, "test.example.com", 8080);
    factory_->Init();
    server_context_ =
        factory_->MakeEnvoyServerContext("test.example.com", 8080);

    pagespeed::Decoder proto_config;
    config_ = std::make_shared<Envoy::Http::HttpPageSpeedDecoderFilterConfig>(
        proto_config, *stats_scope_);
    filter_ = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter_->setDecoderFilterCallbacks(decoder_callbacks_);
    // Every base fetch takes the request's dispatcher when it is made.
    EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
    // Every request asks for the connection it came in on.
    EXPECT_CALL(decoder_callbacks_, streamInfo()).Times(::testing::AnyNumber());
  }

  void TearDown() override {
    filter_.reset();
    server_context_ = nullptr;
    factory_->ShutDown();
    factory_.reset();
    // thread_system_ is owned by the factory.
  }

  SystemThreadSystem* thread_system_;
  std::unique_ptr<EnvoyRewriteDriverFactory> factory_;
  EnvoyServerContext* server_context_;
  Envoy::Stats::IsolatedStoreImpl stats_store_;
  Envoy::Stats::ScopeSharedPtr stats_scope_ = stats_store_.rootScope();
  Envoy::Http::HttpPageSpeedDecoderFilterConfigSharedPtr config_;
  std::unique_ptr<Envoy::Http::HttpPageSpeedDecoderFilter> filter_;
  testing::MockStreamDecoderFilterCallbacks decoder_callbacks_;
};

// Brings the server context up as a running server has it: resource and
// HTML handling need the decoding driver and the statistics.
void InitializeServerContext(EnvoyRewriteDriverFactory* factory,
                             EnvoyServerContext* server_context) {
  std::vector<SystemServerContext*> server_contexts{server_context};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory->PostConfig(server_contexts, &error_message, &error_index,
                      &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory->RootInit();
  factory->ChildInit();
}

// A request that carries no path header matches none of the filter's routes
// and is passed on to the rest of the filter chain.
TEST_F(HttpFilterTest, RequestWithoutPathHeaderPassesThrough) {
  Envoy::Http::TestRequestHeaderMapImpl headers{{":method", "GET"},
                                                {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(headers, true));
}

// The same holds when the request carries neither a host nor a path header.
TEST_F(HttpFilterTest, RequestWithoutHostOrPathHeaderPassesThrough) {
  Envoy::Http::TestRequestHeaderMapImpl headers{{":method", "GET"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(headers, true));
}

// A fetch of our own that comes back through the listener is passed on
// untouched: no in-place lookup or recording, no admin page and no rewrite of
// the response.
TEST_F(HttpFilterTest, OwnFetchesPassThrough) {
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);
  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(::testing::_, ::testing::_, ::testing::_,
                             ::testing::_, ::testing::_))
      .Times(0);
  for (const char* path :
       {"/static/a.css", "/page.html", "/pagespeed_admin/config"}) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"},
        {":path", path},
        {":authority", "example.com"},
        {"user-agent", "Browser (mod_pagespeed/2.0-0)"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true))
        << path;
    EXPECT_EQ(nullptr, filter->base_fetch_for_testing()) << path;
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"}, {"content-type", "text/html"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, false))
        << path;
  }
}

// The URL of a request that arrived over TLS is an https URL: the page's
// resources are fetched with its scheme.
TEST_F(HttpFilterTest, RequestOverTlsHasHttpsUrl) {
  const auto url_of_request = [this]() -> GoogleString {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"},
        {":path", "/page.html"},
        {":authority", "example.com"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    EnvoyBaseFetch* fetch = filter->base_fetch_for_testing();
    return fetch == nullptr ? GoogleString() : fetch->url();
  };
  InitializeServerContext(factory_.get(), server_context_);
  EXPECT_EQ("http://example.com/page.html", url_of_request());
  decoder_callbacks_.stream_info().downstream_connection_info_provider_
      ->setSslConnection(std::make_shared<
                         ::testing::NiceMock<Envoy::Ssl::MockConnectionInfo>>());
  EXPECT_EQ("https://example.com/page.html", url_of_request());
}

// The admin pages of a host show and use the options of its virtual host,
// and the ones set in the request.
TEST_F(HttpFilterTest, AdminPagesUseTheRequestsOptions) {
  auto host_options = std::make_unique<EnvoyRewriteOptions>(thread_system_);
  host_options->set_css_flatten_max_bytes(54321);
  server_context_->vhost_config_manager()->AddVHost("site.example.com", 1,
                                                    std::move(host_options));
  server_context_->vhost_config_manager()->SortByPriority();
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_allow_all_request_options(true);
  server_context_->ComputeSignature(options);

  GoogleString body;
  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(Envoy::Http::Code::OK, ::testing::_, ::testing::_,
                             ::testing::_, ::testing::_))
      .Times(5)
      .WillRepeatedly(
          [&body](Envoy::Http::Code, absl::string_view reply,
                  std::function<void(Envoy::Http::ResponseHeaderMap&)>,
                  const absl::optional<Envoy::Grpc::Status::GrpcStatus>,
                  absl::string_view) { body = GoogleString(reply); });
  const auto config_page = [&](const char* host, const char* method,
                               const char* query = "") {
    body.clear();
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    const bool has_body = StringPiece(method) == "POST";
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", method},
        {":path", StrCat("/pagespeed_admin/config", query)},
        {":authority", host}};
    EXPECT_EQ(FilterHeadersStatus::StopIteration,
              filter->decodeHeaders(request, !has_body));
    if (has_body) {
      Envoy::Buffer::OwnedImpl data("x=1");
      filter->decodeData(data, true);
    }
    return body;
  };
  EXPECT_EQ(GoogleString::npos,
            config_page("other.example.com", "GET").find("54321"));
  EXPECT_NE(GoogleString::npos,
            config_page("site.example.com:8080", "GET").find("54321"));
  // A request with a body is answered once the body is in.
  EXPECT_NE(GoogleString::npos,
            config_page("site.example.com", "POST").find("54321"));
  // A lookup in the cache needs the options the page was rewritten with.
  const char* kQuery = "?PageSpeedImageInlineMaxBytes=1234";
  EXPECT_NE(GoogleString::npos,
            config_page("other.example.com", "GET", kQuery).find("1234"));
  EXPECT_NE(GoogleString::npos,
            config_page("other.example.com", "POST", kQuery).find("1234"));
}

// A conditional that carries an entity tag this module minted never reaches
// the router: every If-None-Match and If-Modified-Since entry is removed in
// decodeHeaders, before any route is chosen, and the fields as they arrived
// are kept for the filter.
TEST_F(HttpFilterTest, ModuleEntityTagConditionalsAreRemoved) {
  Envoy::Http::TestRequestHeaderMapImpl headers{
      {":method", "GET"},
      {":authority", "example.com"},
      {"if-none-match", "\"v1\""},
      {"if-none-match", "W/\"psm-0123456789abcdef\""},
      {"if-modified-since", "Sun, 15 Nov 2026 11:00:00 GMT"},
      {"accept", "text/markdown"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(headers, true));
  EXPECT_TRUE(headers.get(Envoy::Http::LowerCaseString("if-none-match"))
                  .empty());
  EXPECT_TRUE(headers.get(Envoy::Http::LowerCaseString("if-modified-since"))
                  .empty());
  EXPECT_EQ("text/markdown", headers.get_("accept"));
  const ClientConditionalStash& stash = filter_->clientConditionals();
  EXPECT_TRUE(stash.stripped);
  EXPECT_EQ("\"v1\", W/\"psm-0123456789abcdef\"", stash.if_none_match);
  EXPECT_EQ("Sun, 15 Nov 2026 11:00:00 GMT", stash.if_modified_since);
}

TEST_F(HttpFilterTest, ModuleHtmlTagIsRemovedWithoutIfModifiedSince) {
  Envoy::Http::TestRequestHeaderMapImpl headers{
      {":method", "GET"},
      {":authority", "example.com"},
      {"if-none-match", "\"psh-0123456789abcdef\""}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(headers, true));
  EXPECT_TRUE(headers.get(Envoy::Http::LowerCaseString("if-none-match"))
                  .empty());
  EXPECT_TRUE(filter_->clientConditionals().stripped);
  EXPECT_FALSE(filter_->clientConditionals().has_if_modified_since);
}

// Any other validator, weak or strong, is the origin's: forwarded untouched,
// and If-Modified-Since with it.
TEST_F(HttpFilterTest, ForeignConditionalsAreForwarded) {
  Envoy::Http::TestRequestHeaderMapImpl headers{
      {":method", "GET"},
      {":authority", "example.com"},
      {"if-none-match", "W/\"v1\", \"xpsm-1\""},
      {"if-modified-since", "Sun, 15 Nov 2026 11:00:00 GMT"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(headers, true));
  EXPECT_EQ("W/\"v1\", \"xpsm-1\"", headers.get_("if-none-match"));
  EXPECT_EQ("Sun, 15 Nov 2026 11:00:00 GMT",
            headers.get_("if-modified-since"));
  EXPECT_FALSE(filter_->clientConditionals().stripped);
  EXPECT_TRUE(filter_->clientConditionals().has_if_none_match);
}

// The request method of the Envoy request is carried into the PageSpeed
// request headers.
TEST(HeaderUtilsTest, PropagatesRequestMethod) {
  const struct {
    const char* name;
    RequestHeaders::Method method;
  } kCases[] = {
      {"GET", RequestHeaders::kGet},       {"HEAD", RequestHeaders::kHead},
      {"POST", RequestHeaders::kPost},     {"PUT", RequestHeaders::kPut},
      {"DELETE", RequestHeaders::kDelete},
  };
  for (const auto& test_case : kCases) {
    Envoy::Http::TestRequestHeaderMapImpl headers{{":method", test_case.name},
                                                  {":path", "/a.css"}};
    std::unique_ptr<RequestHeaders> request_headers =
        HeaderUtils::toPageSpeedRequestHeaders(headers);
    EXPECT_EQ(test_case.method, request_headers->method()) << test_case.name;
  }
}

// Only GET and HEAD are served from the cache; only GET is stored.
TEST(HeaderUtilsTest, ServesOnlyGetAndHeadFromCache) {
  EXPECT_TRUE(HeaderUtils::MayServeFromCache(RequestHeaders::kGet));
  EXPECT_TRUE(HeaderUtils::MayServeFromCache(RequestHeaders::kHead));
  EXPECT_TRUE(HeaderUtils::MayStoreInCache(RequestHeaders::kGet));
  EXPECT_FALSE(HeaderUtils::MayStoreInCache(RequestHeaders::kHead));
  for (RequestHeaders::Method method :
       {RequestHeaders::kPost, RequestHeaders::kPut, RequestHeaders::kDelete,
        RequestHeaders::kOptions, RequestHeaders::kPatch,
        RequestHeaders::kError}) {
    EXPECT_FALSE(HeaderUtils::MayServeFromCache(method));
    EXPECT_FALSE(HeaderUtils::MayStoreInCache(method));
  }
}

// With in-place optimization on, an in-place eligible URL is looked up in the
// cache for GET requests only; a POST is passed on to the rest of the chain
// untouched.
TEST_F(HttpFilterTest, InPlaceLookupServesOnlyGetAndHead) {
  // Resource URL decoding needs the decoding driver of an initialized server
  // context.
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  // The lookup's miss is reported through the dispatcher; collect the posted
  // callbacks instead of running them.
  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  Envoy::Http::TestRequestHeaderMapImpl post_headers{
      {":method", "POST"}, {":path", "/a.css"}, {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(post_headers, true));
  EXPECT_EQ(0u, fake_dispatcher.pendingCallbackCount());

  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());
  auto wait_for_posted_callback = [&fake_dispatcher]() {
    for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0;
         ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return fake_dispatcher.pendingCallbackCount();
  };
  auto new_filter = [&]() {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    return filter;
  };

  // A HEAD request is looked up too, but a miss starts no recording.
  auto head_filter = new_filter();
  Envoy::Http::TestRequestHeaderMapImpl head_headers{
      {":method", "HEAD"}, {":path", "/a.css"}, {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::StopIteration,
            head_filter->decodeHeaders(head_headers, true));
  EXPECT_EQ(1u, wait_for_posted_callback());
  fake_dispatcher.runAllPendingCallbacks();
  EXPECT_EQ(0, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());

  // A GET request is looked up, and a miss starts a recording.
  auto get_filter = new_filter();
  Envoy::Http::TestRequestHeaderMapImpl get_headers{
      {":method", "GET"}, {":path", "/a.css"}, {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::StopIteration,
            get_filter->decodeHeaders(get_headers, true));
  EXPECT_EQ(1u, wait_for_posted_callback());
  fake_dispatcher.runAllPendingCallbacks();
  EXPECT_EQ(1, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());
}

// A recorded response is stored only when its own Cache-Control lets a
// shared cache keep it; a value with several directives is judged whole.
TEST_F(HttpFilterTest, InPlaceRecordingHonoursEveryCacheControlDirective) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());

  Statistics* stats = server_context_->statistics();
  struct Case {
    const char* path;
    const char* cache_control;
    bool stored;
  };
  const Case kCases[] = {
      {"/private.css", "private, max-age=600", false},
      {"/no-store.css", "no-store, max-age=0", false},
      {"/no-cache.css", "no-cache, must-revalidate", false},
      {"/shared.css", "public, max-age=600", true},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.cache_control);
    const int64 inserted_before =
        stats->GetVariable("ipro_recorder_inserted_into_cache")->Get();
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"}, {":path", c.path}, {":authority", "example.com"}};
    ASSERT_EQ(FilterHeadersStatus::StopIteration,
              filter->decodeHeaders(request, true));
    for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0;
         ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(1u, fake_dispatcher.pendingCallbackCount());
    fake_dispatcher.runAllPendingCallbacks();

    GoogleString date;
    ASSERT_TRUE(ConvertTimeToString(server_context_->timer()->NowMs(), &date));
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"},
        {"content-type", "text/css"},
        {"date", date},
        {"cache-control", c.cache_control}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, false));
    Envoy::Buffer::OwnedImpl body("a{color:red}");
    EXPECT_EQ(Envoy::Http::FilterDataStatus::Continue,
              filter->encodeData(body, true));
    EXPECT_EQ(c.stored ? 1 : 0,
              stats->GetVariable("ipro_recorder_inserted_into_cache")->Get() -
                  inserted_before);
  }
}

// Envoy routes on and forwards the path header as sent; the cache is keyed
// on the module's canonical parse of it.  A path header that is not already
// that canonical form is neither looked up nor recorded, and is passed on to
// the rest of the chain untouched; the canonical spelling still is.
TEST_F(HttpFilterTest, InPlaceLookupNeedsTheCanonicalPath) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());
  auto new_filter = [&]() {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    return filter;
  };

  for (const char* path :
       {"/other/../static/a.css", "/other/%2e%2e/static/a.css",
        "/static/./a.css", "/static\\a.css", "/static/a%2Ecss",
        "/static/a.css#frag", "/static/a.css?x=<y>", "/static/a.css?x=\"y\""}) {
    auto filter = new_filter();
    Envoy::Http::TestRequestHeaderMapImpl headers{
        {":method", "GET"}, {":path", path}, {":authority", "example.com"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(headers, true))
        << path;
    EXPECT_EQ(path, headers.get_(":path"));
  }
  EXPECT_EQ(0u, fake_dispatcher.pendingCallbackCount());
  EXPECT_EQ(0, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());

  // The canonical spelling, with a query, is looked up and its miss starts a
  // recording.
  auto filter = new_filter();
  Envoy::Http::TestRequestHeaderMapImpl headers{{":method", "GET"},
                                                {":path", "/static/a.css?v=1"},
                                                {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::StopIteration,
            filter->decodeHeaders(headers, true));
  for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(1u, fake_dispatcher.pendingCallbackCount());
  fake_dispatcher.runAllPendingCallbacks();
  EXPECT_EQ(1, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());
}

// Where the configuration has the module off, a request's PageSpeed=on does
// not turn it on: an in-place eligible URL is passed on untouched, with no
// cache lookup.  On standby the same request still turns it on.
TEST_F(HttpFilterTest, RequestCannotTurnConfiguredOffBackOn) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOff);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());
  auto new_filter = [&]() {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    return filter;
  };

  auto off_filter = new_filter();
  Envoy::Http::TestRequestHeaderMapImpl off_headers{
      {":method", "GET"},
      {":path", "/a.css?PageSpeed=on"},
      {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            off_filter->decodeHeaders(off_headers, true));
  EXPECT_EQ(0u, fake_dispatcher.pendingCallbackCount());
  EXPECT_EQ(0, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());

  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledStandby);
  server_context_->ComputeSignature(options);
  auto standby_filter = new_filter();
  Envoy::Http::TestRequestHeaderMapImpl standby_headers{
      {":method", "GET"},
      {":path", "/a.css?PageSpeed=on"},
      {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::StopIteration,
            standby_filter->decodeHeaders(standby_headers, true));
  for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(1u, fake_dispatcher.pendingCallbackCount());
  fake_dispatcher.runAllPendingCallbacks();
  EXPECT_EQ(1, server_context_->rewrite_stats()->ipro_not_in_cache()->Get());
}

// A request with its own options (here from a query parameter) keeps them
// for the whole request: the response after an in-place lookup miss is
// handled with them.
TEST_F(HttpFilterTest, RequestOptionsLastPastTheInPlaceLookup) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());

  for (int i = 0; i < 3; ++i) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"},
        {":path", "/static/a.css?PageSpeedFilters=-combine_css"},
        {":authority", "example.com"}};
    EXPECT_EQ(FilterHeadersStatus::StopIteration,
              filter->decodeHeaders(request, true));
    for (int j = 0; j < 500 && fake_dispatcher.pendingCallbackCount() == 0;
         ++j) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(1u, fake_dispatcher.pendingCallbackCount());
    fake_dispatcher.runAllPendingCallbacks();

    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"}, {"content-type", "text/css"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, true));
  }
}

// The fetch of a request with its own options keeps those options after the
// filter is gone: a cached response is still checked against them.
TEST_F(HttpFilterTest, InPlaceLookupOutlivesTheFilter) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();

  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());

  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, nullptr /* proxy_fetch_factory */);
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  Envoy::Http::TestRequestHeaderMapImpl request{
      {":method", "GET"},
      {":path", "/static/a.css?PageSpeedFilters=-combine_css"},
      {":authority", "example.com"}};
  EXPECT_EQ(FilterHeadersStatus::StopIteration,
            filter->decodeHeaders(request, true));
  EnvoyBaseFetch* fetch = filter->base_fetch_for_testing();
  ASSERT_NE(nullptr, fetch);
  fetch->IncrementRefCount();  // As a pending cache callback holds it.
  filter.reset();

  ResponseHeaders cached;
  cached.SetStatusAndReason(HttpStatus::kOK);
  cached.Add(HttpAttributes::kContentType, "text/css");
  cached.SetDateAndCaching(server_context_->timer()->NowMs(), 300 * 1000);
  cached.ComputeCaching();
  EXPECT_TRUE(fetch->IsCachedResultValid(cached));

  for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  fake_dispatcher.runAllPendingCallbacks();
  fetch->DecrementRefCount();
}

// DaemonHtmlCache has no recording on this server: the serving modes count
// each HTML response the report would cover as unavailable and change
// nothing about it; off (the default) and report-only (quiet here as on the
// other servers without a library that can report) count nothing.
TEST_F(HttpFilterTest, DaemonHtmlCacheModesAreInert) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  Variable* unavailable =
      server_context_->statistics()->GetVariable("daemon_html_unavailable");
  ASSERT_NE(nullptr, unavailable);

  // Off is the default.
  EXPECT_EQ(RewriteOptions::kDaemonHtmlCacheOff,
            server_context_->global_options()->daemon_html_cache());
  const struct {
    RewriteOptions::DaemonHtmlCacheMode mode;
    int64 counted;
  } kCases[] = {
      {RewriteOptions::kDaemonHtmlCacheOff, 0},
      {RewriteOptions::kDaemonHtmlCacheReportOnly, 0},
      {RewriteOptions::kDaemonHtmlCacheServeVariants, 1},
      {RewriteOptions::kDaemonHtmlCacheServeCachedHtml, 1},
  };
  for (const auto& c : kCases) {
    RewriteOptions* options = server_context_->global_options();
    options->ClearSignatureForTesting();
    options->set_enabled(RewriteOptions::kEnabledOn);
    options->set_in_place_rewriting_enabled(false);
    options->set_daemon_html_cache(c.mode);
    server_context_->ComputeSignature(options);

    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                  {":path", "/page.html"},
                                                  {":authority", "example.com"},
                                                  {"accept", "text/markdown"}};
    ASSERT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    const Envoy::Http::TestResponseHeaderMapImpl sent{
        {":status", "200"},
        {"content-type", "text/html"},
        {"cache-control", "max-age=300"},
        {"etag", "W/\"v1\""}};
    Envoy::Http::TestResponseHeaderMapImpl response = sent;
    const int64 before = unavailable->Get();
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, true));
    EXPECT_EQ(c.counted, unavailable->Get() - before)
        << static_cast<int>(c.mode);
    // Not a header added, removed or changed: no Vary, no validator taken.
    EXPECT_EQ(sent, response) << static_cast<int>(c.mode);
  }
}

// Agent-class counting is on by default and needs no HTML cache: an HTML
// 200 counts once by the client's User-Agent, any other response not at all,
// and no HTML cache evaluation happens.
TEST_F(HttpFilterTest, AgentClassCountsHtmlPagesByDefault) {
  EXPECT_TRUE(server_context_->global_options()->agent_class_counters());
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  ASSERT_NE(nullptr, server_context_->agent_class_counters());
  Statistics* stats = server_context_->statistics();
  Variable* c3 = stats->GetVariable(kDaemonHtmlAgentClassC3);
  Variable* c4 = stats->GetVariable(kDaemonHtmlAgentClassC4);
  Variable* evaluated = stats->GetVariable("daemon_html_evaluated");
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(false);
  // An explicit off still counts.
  options->set_daemon_html_cache(RewriteOptions::kDaemonHtmlCacheOff);
  server_context_->ComputeSignature(options);

  const char kGptBot[] =
      "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)";
  const struct {
    const char* method;
    const char* user_agent;
    const char* status;
    const char* content_type;
    int64 c3;
    int64 c4;
  } kCases[] = {
      {"GET", kGptBot, "200", "text/html; charset=utf-8", 1, 0},
      {"GET", "Mozilla/5.0 (X11; Linux x86_64) Firefox/133.0", "200",
       "text/html", 0, 1},
      {"GET", kGptBot, "200", "image/png", 0, 0},
      {"GET", kGptBot, "404", "text/html", 0, 0},
      {"GET", kGptBot, "304", "text/html", 0, 0},
      // A HEAD is not a page view.
      {"HEAD", kGptBot, "200", "text/html", 0, 0},
  };
  for (const auto& c : kCases) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{{":method", c.method},
                                                  {":path", "/page.html"},
                                                  {":authority", "example.com"},
                                                  {"user-agent", c.user_agent}};
    ASSERT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", c.status}, {"content-type", c.content_type}};
    const int64 c3_before = c3->Get();
    const int64 c4_before = c4->Get();
    filter->encodeHeaders(response, true);
    EXPECT_EQ(c.c3, c3->Get() - c3_before)
        << c.method << " " << c.status << " " << c.content_type;
    EXPECT_EQ(c.c4, c4->Get() - c4_before)
        << c.method << " " << c.status << " " << c.content_type;
  }
  EXPECT_EQ(0, evaluated->Get());

  // AgentClassCounters off in the request's options (a virtual host's
  // custom_options): nothing is counted.
  options->ClearSignatureForTesting();
  options->set_agent_class_counters(false);
  server_context_->ComputeSignature(options);
  {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                  {":path", "/page.html"},
                                                  {":authority", "example.com"},
                                                  {"user-agent", kGptBot}};
    ASSERT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"}, {"content-type", "text/html"}};
    const int64 c3_before = c3->Get();
    filter->encodeHeaders(response, true);
    EXPECT_EQ(0, c3->Get() - c3_before);
  }
  options->ClearSignatureForTesting();
  options->set_agent_class_counters(true);
  server_context_->ComputeSignature(options);

  // PageSpeed off: nothing is counted.
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOff);
  server_context_->ComputeSignature(options);
  auto off = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, nullptr /* proxy_fetch_factory */);
  off->setDecoderFilterCallbacks(decoder_callbacks_);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"},
                                                {"user-agent", kGptBot}};
  ASSERT_EQ(FilterHeadersStatus::Continue, off->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  const int64 c3_before = c3->Get();
  off->encodeHeaders(response, true);
  EXPECT_EQ(0, c3->Get() - c3_before);
}

// Envoy does not verify Web Bot Auth signatures yet. With every WebBotAuth*
// option on, a signed request goes through the filter exactly as it does
// with them off: the same filter status, its request and response headers
// left as they are, classed by its User-Agent alone (never as a signed
// agent, no signature counter moved), and no counter endpoint served.
TEST_F(HttpFilterTest, WebBotAuthOptionsAreInert) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  Statistics* stats = server_context_->statistics();
  const char* const kCounters[] = {
      kDaemonHtmlAgentClassC1, kDaemonHtmlAgentClassC3, kDaemonHtmlAgentClassC4,
      kDaemonHtmlAgentClassC1NotReady, kDaemonHtmlAgentClassSignatureFailed};
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(false);
  server_context_->ComputeSignature(options);

  struct Outcome {
    FilterHeadersStatus decode;
    FilterHeadersStatus encode;
    Envoy::Http::TestRequestHeaderMapImpl request;
    Envoy::Http::TestResponseHeaderMapImpl response;
    std::vector<int64> counted;
  };
  auto run = [&](const char* path) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Outcome out;
    out.request = Envoy::Http::TestRequestHeaderMapImpl{
        {":method", "GET"},
        {":path", path},
        {":authority", "example.com"},
        {"user-agent", "Mozilla/5.0 (X11; Linux x86_64) Firefox/133.0"},
        {"signature-agent", "\"https://agent.example.com\""},
        {"signature-input",
         "sig1=(\"@authority\" \"signature-agent\");created=1700000000;"
         "expires=4102444800;keyid=\"k1\";tag=\"web-bot-auth\""},
        {"signature", "sig1=:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=:"}};
    out.response = Envoy::Http::TestResponseHeaderMapImpl{
        {":status", "200"}, {"content-type", "text/html"}};
    std::vector<int64> before;
    for (const char* name : kCounters) {
      before.push_back(stats->GetVariable(name)->Get());
    }
    out.decode = filter->decodeHeaders(out.request, true);
    out.encode = filter->encodeHeaders(out.response, true);
    for (size_t i = 0; i < before.size(); ++i) {
      out.counted.push_back(stats->GetVariable(kCounters[i])->Get() -
                            before[i]);
    }
    return out;
  };

  const char* const kPaths[] = {"/page.html",
                                "/.well-known/webbotauth-counter"};
  std::vector<Outcome> off;
  for (const char* path : kPaths) {
    off.push_back(run(path));
  }

  const char* const kWebBotAuthOptions[][2] = {
      {"WebBotAuth", "on"},
      {"WebBotAuthTelemetry", "on"},
      {"WebBotAuthBotDetection", "on"},
      {"WebBotAuthPublicCounter", "public"},
      {"WebBotAuthDirectoryHost", "agent.example.com"},
      {"WebBotAuthVerifiedBots", "k1=ExampleBot"},
      {"WebBotAuthKeyDirectoryFile", "/etc/pagespeed/keys.json"},
      {"WebBotAuthKeyDirectoryUrl", "https://agent.example.com/jwks"},
      {"WebBotAuthKeyDirectoryAllowlist", "https://agent.example.com"},
      {"WebBotAuthKeyDirectoryRefreshSec", "600"},
  };
  options->ClearSignatureForTesting();
  for (const auto& option : kWebBotAuthOptions) {
    GoogleString msg;
    NullMessageHandler handler;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              options->ParseAndSetOptionFromName1(option[0], option[1], &msg,
                                                  &handler))
        << option[0] << ": " << msg;
  }
  server_context_->ComputeSignature(options);

  for (size_t i = 0; i < off.size(); ++i) {
    const Outcome on = run(kPaths[i]);
    EXPECT_EQ(off[i].decode, on.decode) << kPaths[i];
    EXPECT_EQ(off[i].encode, on.encode) << kPaths[i];
    EXPECT_EQ(off[i].request, on.request) << kPaths[i];
    EXPECT_EQ(off[i].response, on.response) << kPaths[i];
    EXPECT_EQ(off[i].counted, on.counted) << kPaths[i];
    // Classed by the User-Agent alone: an HTML page from a browser is c4.
    EXPECT_EQ((std::vector<int64>{0, 0, 1, 0, 0}), on.counted) << kPaths[i];
  }
}

// AgentClassCounters off: no counter set, nothing counted.
TEST_F(HttpFilterTest, AgentClassCountersOffCountsNothing) {
  server_context_->global_options()->set_agent_class_counters(false);
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  EXPECT_EQ(nullptr, server_context_->agent_class_counters());
  Variable* c4 =
      server_context_->statistics()->GetVariable(kDaemonHtmlAgentClassC4);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(false);
  server_context_->ComputeSignature(options);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"},
                                                {"user-agent", "curl/8.5.0"}};
  ASSERT_EQ(FilterHeadersStatus::Continue,
            filter_->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  filter_->encodeHeaders(response, true);
  EXPECT_EQ(0, c4->Get());
}

// Completes an admin fetch the way an AdminSite handler does.
void CompleteAdminFetch(AsyncFetch* fetch, const char* body) {
  NullMessageHandler handler;
  fetch->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  fetch->Write(body, &handler);
  fetch->Done(true);
}

// An admin fetch completed on the request's own worker thread replies at
// once, as it always did.
TEST_F(HttpFilterTest, AdminReplyOnDispatcherThreadIsSentDirectly) {
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(Envoy::Http::Code::OK, "own-thread reply",
                             ::testing::_, ::testing::_, ::testing::_))
      .Times(1);
  auto* fetch = new EnvoyAdminFetch(server_context_, filter_.get());
  CompleteAdminFetch(fetch, "own-thread reply");
}

// An admin fetch completed on another thread (a fetcher, cache or scheduler
// thread) never writes the reply there: the reply is posted to the request's
// dispatcher and sent when that callback runs.
TEST_F(HttpFilterTest, AdminReplyFromOtherThreadIsPostedToDispatcher) {
  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, isThreadSafe()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());

  auto* fetch = new EnvoyAdminFetch(server_context_, filter_.get());
  {
    // Nothing may be sent from the completing thread.
    EXPECT_CALL(decoder_callbacks_, sendLocalReply(::testing::_, ::testing::_,
                                                   ::testing::_, ::testing::_,
                                                   ::testing::_))
        .Times(0);
    std::thread completer([fetch]() {
      CompleteAdminFetch(fetch, "posted reply");
    });
    completer.join();
    ::testing::Mock::VerifyAndClearExpectations(&decoder_callbacks_);
  }
  ASSERT_EQ(1u, fake_dispatcher.pendingCallbackCount());

  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(Envoy::Http::Code::OK, "posted reply",
                             ::testing::_, ::testing::_, ::testing::_))
      .Times(1);
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  fake_dispatcher.runAllPendingCallbacks();
}

// A reply that completes after the filter is gone, or that was posted before
// the filter went away, is dropped without touching the filter.
TEST_F(HttpFilterTest, AdminReplyAfterFilterDestroyedIsDropped) {
  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, isThreadSafe()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, sendLocalReply(::testing::_, ::testing::_,
                                                 ::testing::_, ::testing::_,
                                                 ::testing::_))
      .Times(0);

  auto new_filter = [&]() {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    return filter;
  };

  // The filter is destroyed before the fetch completes.
  auto early_filter = new_filter();
  auto* early_fetch = new EnvoyAdminFetch(server_context_, early_filter.get());
  early_filter.reset();
  std::thread late_completer([early_fetch]() {
    CompleteAdminFetch(early_fetch, "reply after the filter is gone");
  });
  late_completer.join();

  // The fetch completes and posts its reply, then the filter is destroyed
  // before the posted reply runs.
  auto racing_filter = new_filter();
  auto* racing_fetch =
      new EnvoyAdminFetch(server_context_, racing_filter.get());
  std::thread racing_completer([racing_fetch]() {
    CompleteAdminFetch(racing_fetch, "reply racing the filter");
  });
  racing_completer.join();
  racing_filter.reset();

  fake_dispatcher.runAllPendingCallbacks();
}

// Every request gets a base fetch.  One that is answered or passed on
// without handing the fetch to PageSpeed must not keep it once the filter is
// gone: a probe reference taken before the filter is destroyed is then the
// last one.
TEST_F(HttpFilterTest, BaseFetchIsReleasedOnEveryExitThatKeepsIt) {
  InitializeServerContext(factory_.get(), server_context_);
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(::testing::_, ::testing::_, ::testing::_,
                             ::testing::_, ::testing::_))
      .Times(::testing::AnyNumber());

  const GoogleString static_prefix = factory_->static_asset_prefix();
  struct Case {
    const char* name;
    GoogleString path;
    bool pagespeed_on;
    FilterHeadersStatus status;
  };
  const Case kCases[] = {
      {"page passed on", "/index.html", true, FilterHeadersStatus::Continue},
      {"page passed on, request options",
       "/index.html?PageSpeedFilters=-combine_css", true,
       FilterHeadersStatus::Continue},
      {"page passed on, pagespeed off", "/index.html", false,
       FilterHeadersStatus::Continue},
      {"static asset served", StrCat(static_prefix, "js_defer.0.js"), true,
       FilterHeadersStatus::StopIteration},
      {"static asset not found", StrCat(static_prefix, "nonexistent.js"), true,
       FilterHeadersStatus::StopIteration},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.name);
    RewriteOptions* options = server_context_->global_options();
    options->ClearSignatureForTesting();
    options->set_enabled(c.pagespeed_on ? RewriteOptions::kEnabledOn
                                        : RewriteOptions::kEnabledOff);
    server_context_->ComputeSignature(options);

    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"}, {":path", c.path}, {":authority", "example.com"}};
    EXPECT_EQ(c.status, filter->decodeHeaders(request, true));
    EnvoyBaseFetch* fetch = filter->base_fetch_for_testing();
    ASSERT_NE(nullptr, fetch);
    fetch->IncrementRefCount();  // The probe.
    filter.reset();
    EXPECT_EQ(0, fetch->DecrementRefCount());
  }
}

// A fetch handed to PageSpeed (an in-place lookup, or a .pagespeed.
// resource) is released by PageSpeed when it completes, and by the filter
// when it is gone; neither releases the other's reference.
TEST_F(HttpFilterTest, BaseFetchHandedToPageSpeedIsReleasedOnce) {
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_,
              sendLocalReply(::testing::_, ::testing::_, ::testing::_,
                             ::testing::_, ::testing::_))
      .Times(::testing::AnyNumber());

  struct Case {
    const char* name;
    const char* authority;
    const char* path;
  };
  // The resource's origin refuses connections, so its fetch fails at once.
  const Case kCases[] = {
      {"in-place lookup", "example.com", "/a.css"},
      {"pagespeed resource", "127.0.0.1:1", "/a.css.pagespeed.ce.0.css"},
  };
  for (const Case& c : kCases) {
    SCOPED_TRACE(c.name);
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"}, {":path", c.path}, {":authority", c.authority}};
    EXPECT_EQ(FilterHeadersStatus::StopIteration,
              filter->decodeHeaders(request, true));
    EnvoyBaseFetch* fetch = filter->base_fetch_for_testing();
    ASSERT_NE(nullptr, fetch);
    fetch->IncrementRefCount();  // The probe.
    // The fetch reports its outcome through the dispatcher.
    ASSERT_TRUE(
        fake_dispatcher.waitForPendingCallback(std::chrono::seconds(10)));
    fake_dispatcher.runAllPendingCallbacks();
    filter->onDestroy();
    filter.reset();
    // PageSpeed completes the fetch on its own thread and signals nothing
    // the test could wait on; once it has, the probe is the only reference
    // left.
    int references = -1;
    for (int i = 0; i < 1000; ++i) {
      fake_dispatcher.runAllPendingCallbacks();
      references = fetch->IncrementRefCount() - 1;
      fetch->DecrementRefCount();
      if (references == 1) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(1, references);
    EXPECT_EQ(0, fetch->DecrementRefCount());
  }
}

// The server's own address, port and scheme come from the client's
// connection, for the request itself and for the rewrite of its response.
TEST_F(HttpFilterTest, OwnAddressComesFromTheConnection) {
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  testing::MockStreamEncoderFilterCallbacks encoder_callbacks;
  ON_CALL(encoder_callbacks, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(encoder_callbacks, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());
  auto proxy_fetch_factory =
      std::make_unique<ProxyFetchFactory>(server_context_);

  const auto expect_own_address = [&](const char* ip, int port,
                                      const char* scheme) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, proxy_fetch_factory.get());
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    filter->setEncoderFilterCallbacks(encoder_callbacks);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"},
        {":path", "/page.html"},
        {":authority", "example.com:1234"}};
    ASSERT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    ASSERT_NE(nullptr, filter->base_fetch_for_testing());
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"}, {"content-type", "text/html"}};
    ASSERT_EQ(FilterHeadersStatus::StopIteration,
              filter->encodeHeaders(response, false));
    ASSERT_NE(nullptr, filter->envoy_async_fetch_for_testing());
    for (const RequestContextPtr& context :
         {filter->base_fetch_for_testing()->request_context(),
          filter->envoy_async_fetch_for_testing()->request_context()}) {
      SystemRequestContext* own =
          SystemRequestContext::DynamicCast(context.get());
      ASSERT_NE(nullptr, own);
      EXPECT_EQ(ip, own->local_ip());
      EXPECT_EQ(port, own->local_port());
      EXPECT_EQ(scheme, own->local_scheme());
    }
    filter->onDestroy();
  };

  auto connection =
      decoder_callbacks_.stream_info().downstream_connection_info_provider_;
  // What a listener filter reports is not this server's own address.
  connection->setLocalAddress(
      std::make_shared<Envoy::Network::Address::Ipv4Instance>("198.51.100.9",
                                                              99));
  connection->setDirectLocalAddressForTest(
      std::make_shared<Envoy::Network::Address::Ipv4Instance>("192.0.2.7",
                                                              8080));
  expect_own_address("192.0.2.7", 8080, "http");
  connection->setDirectLocalAddressForTest(
      std::make_shared<Envoy::Network::Address::Ipv6Instance>("2001:db8::7",
                                                              8080));
  expect_own_address("[2001:db8::7]", 8080, "http");
  // No address to go by, as with an in-process connection.
  connection->setDirectLocalAddressForTest(nullptr);
  expect_own_address("127.0.0.1", 80, "http");
  connection->setDirectLocalAddressForTest(
      std::make_shared<Envoy::Network::Address::Ipv4Instance>("192.0.2.7",
                                                              8443));
  connection->setSslConnection(
      std::make_shared<::testing::NiceMock<Envoy::Ssl::MockConnectionInfo>>());
  expect_own_address("192.0.2.7", 8443, "https");
}

// A stream that ends before the HTML response body did (the client went
// away) still finishes its rewrite: the fetch that receives the rewritten
// page is released, and nothing is sent.
TEST_F(HttpFilterTest, HtmlRewriteIsFinishedWhenTheStreamEndsEarly) {
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  testing::MockStreamEncoderFilterCallbacks encoder_callbacks;
  ON_CALL(encoder_callbacks, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(encoder_callbacks, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(encoder_callbacks, addEncodedData(::testing::_, ::testing::_))
      .Times(0);
  EXPECT_CALL(encoder_callbacks, continueEncoding()).Times(0);
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());

  auto proxy_fetch_factory =
      std::make_unique<ProxyFetchFactory>(server_context_);
  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, proxy_fetch_factory.get());
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  filter->setEncoderFilterCallbacks(encoder_callbacks);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"}};
  ASSERT_EQ(FilterHeadersStatus::Continue,
            filter->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  ASSERT_EQ(FilterHeadersStatus::StopIteration,
            filter->encodeHeaders(response, false));
  std::weak_ptr<EnvoyAsyncFetch> async_fetch =
      filter->envoy_async_fetch_for_testing();
  ASSERT_FALSE(async_fetch.expired());
  Envoy::Buffer::OwnedImpl body("<html><body><p>first part</p>");
  EXPECT_EQ(Envoy::Http::FilterDataStatus::StopIterationAndBuffer,
            filter->encodeData(body, false));

  // The stream ends here; the rest of the body never arrives.
  filter->onDestroy();
  filter.reset();
  // The rewrite completes on a PageSpeed thread and posts the release of
  // the fetch that received it.
  EXPECT_TRUE(fake_dispatcher.waitForPendingCallback(std::chrono::seconds(10)));
  fake_dispatcher.runAllPendingCallbacks();
  EXPECT_TRUE(async_fetch.expired());
  if (!async_fetch.expired()) {
    // The rewrite is still outstanding; the factory must outlive it.
    [[maybe_unused]] ProxyFetchFactory* outstanding =
        proxy_fetch_factory.release();
  }
}

// Runs each posted callback at once on a thread of its own, the way a
// worker's dispatcher may run it before the posting thread has returned.
// post() waits a little for the callback to finish, so a callback that does
// not wait for the poster finishes first.
class ThreadedDispatcher : public Envoy::Event::MockDispatcher {
 public:
  ThreadedDispatcher() {
    ON_CALL(*this, post(::testing::_))
        .WillByDefault([this](Envoy::Event::PostCb callback) {
          if (before_run_) before_run_();
          auto finished = std::make_shared<std::promise<void>>();
          std::future<void> done = finished->get_future();
          threads_.emplace_back(
              [callback = std::move(callback), finished]() mutable {
                callback();
                callback = nullptr;  // Release what it holds on this thread.
                finished->set_value();
              });
          if (done.wait_for(std::chrono::milliseconds(200)) ==
              std::future_status::ready) {
            ++finished_inside_post_;
          }
        });
  }
  ~ThreadedDispatcher() override { JoinAll(); }

  void JoinAll() {
    for (std::thread& thread : threads_) thread.join();
    threads_.clear();
  }
  // Runs in post(), before the callback starts.
  void set_before_run(std::function<void()> fn) { before_run_ = std::move(fn); }
  // How many callbacks finished before the post() that queued them returned.
  int finished_inside_post() const { return finished_inside_post_; }

 private:
  std::function<void()> before_run_;
  int finished_inside_post_ = 0;
  std::vector<std::thread> threads_;
};

// The fetch that receives a rewritten page may hold the last reference to
// itself when it completes.  The callback it posts may run on the
// dispatcher before HandleDone() has returned and released the fetch's
// mutex; the fetch must still be freed only after that.  Covers the filter
// gone before the rewrite completed, and the filter going away between the
// completion and the callback.  Meant to be run under ASan and TSan too.
TEST_F(HttpFilterTest, AsyncFetchIsReleasedAfterHandleDoneReturns) {
  for (bool filter_gone_before_done : {true, false}) {
    SCOPED_TRACE(filter_gone_before_done ? "filter gone before completion"
                                         : "filter gone after completion");
    ThreadedDispatcher dispatcher;
    EXPECT_CALL(dispatcher, post(::testing::_)).Times(1);
    RequestContextPtr request_context(server_context_->NewRequestContext());
    request_context->set_options(
        server_context_->global_options()->ComputeHttpOptions());
    auto fetch = std::make_shared<EnvoyAsyncFetch>(
        request_context, nullptr /* filter: never used once marked */,
        dispatcher);
    fetch->StartHtmlRewriting();
    EnvoyAsyncFetch* raw = fetch.get();
    if (filter_gone_before_done) {
      fetch->MarkFilterDestroyed();
    } else {
      dispatcher.set_before_run([raw]() { raw->MarkFilterDestroyed(); });
    }
    std::weak_ptr<EnvoyAsyncFetch> watch = fetch;
    fetch.reset();  // The filter's reference; the fetch now holds the last.
    ASSERT_FALSE(watch.expired());

    std::thread completer([raw]() {
      NullMessageHandler handler;
      raw->response_headers()->SetStatusAndReason(HttpStatus::kOK);
      raw->Write("<html></html>", &handler);
      raw->Done(true);
    });
    completer.join();
    dispatcher.JoinAll();
    // The callback waited for HandleDone(), which posted it from inside its
    // locked section, so it cannot have finished before post() returned.
    EXPECT_EQ(0, dispatcher.finished_inside_post());
    EXPECT_TRUE(watch.expired());
  }
}

// An HTML response that ends with trailers is rewritten like any other: the
// rewritten body is sent, and the trailers, held until then, follow it.
TEST_F(HttpFilterTest, HtmlResponseWithTrailersKeepsItsBody) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  testing::MockStreamEncoderFilterCallbacks encoder_callbacks;
  ON_CALL(encoder_callbacks, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(encoder_callbacks, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  std::string sent_body;
  bool continued = false;
  {
    // The body goes out first; continuing then releases the held trailers.
    ::testing::InSequence in_order;
    EXPECT_CALL(encoder_callbacks, addEncodedData(::testing::_, false))
        .WillOnce([&sent_body](Envoy::Buffer::Instance& data, bool) {
          sent_body = data.toString();
        });
    EXPECT_CALL(encoder_callbacks, continueEncoding()).WillOnce([&continued]() {
      continued = true;
    });
  }

  ProxyFetchFactory proxy_fetch_factory(server_context_);
  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, &proxy_fetch_factory);
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  filter->setEncoderFilterCallbacks(encoder_callbacks);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"}};
  ASSERT_EQ(FilterHeadersStatus::Continue,
            filter->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  ASSERT_EQ(FilterHeadersStatus::StopIteration,
            filter->encodeHeaders(response, false));
  Envoy::Buffer::OwnedImpl body(
      "<html><body><p>a page with trailers</p></body></html>");
  EXPECT_EQ(Envoy::Http::FilterDataStatus::StopIterationAndBuffer,
            filter->encodeData(body, false));
  Envoy::Http::TestResponseTrailerMapImpl trailers{{"x-checksum", "abc"}};
  // The trailers are held until the rewritten body has been sent.
  EXPECT_EQ(Envoy::Http::FilterTrailersStatus::StopIteration,
            filter->encodeTrailers(trailers));

  // The rewrite completes on a PageSpeed thread and posts the reply.
  for (int i = 0; i < 1000 && !continued; ++i) {
    fake_dispatcher.runAllPendingCallbacks();
    if (!continued) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(continued);
  EXPECT_NE(std::string::npos, sent_body.find("a page with trailers"))
      << sent_body;
  // Sent without a length, so an HTTP/1.1 client gets it chunked, with the
  // trailers.
  EXPECT_TRUE(response.getContentLengthValue().empty());
  EXPECT_EQ("abc", trailers.get_("x-checksum"));
  filter.reset();
}

// A response recorded in place that ends with trailers is stored when the
// trailers arrive, not dropped when the filter goes away.
TEST_F(HttpFilterTest, InPlaceRecordingCompletesAtTrailers) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());

  Statistics* stats = server_context_->statistics();
  const int64 inserted_before =
      stats->GetVariable("ipro_recorder_inserted_into_cache")->Get();
  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, nullptr /* proxy_fetch_factory */);
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/trailers.css"},
                                                {":authority", "example.com"}};
  ASSERT_EQ(FilterHeadersStatus::StopIteration,
            filter->decodeHeaders(request, true));
  for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_EQ(1u, fake_dispatcher.pendingCallbackCount());
  fake_dispatcher.runAllPendingCallbacks();

  GoogleString date;
  ASSERT_TRUE(ConvertTimeToString(server_context_->timer()->NowMs(), &date));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"},
      {"content-type", "text/css"},
      {"date", date},
      {"cache-control", "public, max-age=600"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter->encodeHeaders(response, false));
  Envoy::Buffer::OwnedImpl body("a{color:red}");
  EXPECT_EQ(Envoy::Http::FilterDataStatus::Continue,
            filter->encodeData(body, false));
  Envoy::Http::TestResponseTrailerMapImpl trailers{{"x-checksum", "abc"}};
  EXPECT_EQ(Envoy::Http::FilterTrailersStatus::Continue,
            filter->encodeTrailers(trailers));
  // Stored before the filter goes away.
  EXPECT_EQ(1, stats->GetVariable("ipro_recorder_inserted_into_cache")->Get() -
                   inserted_before);
  filter.reset();
}

// A response to HEAD is passed through, not rewritten, even when its headers
// do not end the stream.
TEST_F(HttpFilterTest, HeadResponseIsNotRewritten) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  testing::MockStreamEncoderFilterCallbacks encoder_callbacks;
  ON_CALL(encoder_callbacks, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(encoder_callbacks, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  // Nothing is buffered or sent in place of the upstream response.
  EXPECT_CALL(encoder_callbacks, addEncodedData(::testing::_, ::testing::_))
      .Times(0);
  EXPECT_CALL(encoder_callbacks, continueEncoding()).Times(0);

  ProxyFetchFactory proxy_fetch_factory(server_context_);
  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, &proxy_fetch_factory);
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  filter->setEncoderFilterCallbacks(encoder_callbacks);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "HEAD"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"}};
  ASSERT_EQ(FilterHeadersStatus::Continue,
            filter->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  EXPECT_EQ(FilterHeadersStatus::Continue,
            filter->encodeHeaders(response, false));
  Envoy::Buffer::OwnedImpl empty;
  EXPECT_EQ(Envoy::Http::FilterDataStatus::Continue,
            filter->encodeData(empty, true));
  filter.reset();
}

// The answer to a HEAD of a page names the request headers the rewritten
// page varies on, next to what the origin sent.
TEST_F(HttpFilterTest, HeadOfHtmlVariesLikeThePage) {
  InitializeServerContext(factory_.get(), server_context_);
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->EnableFilter(RewriteOptions::kInlineImages);
  options->Disallow("*/private/*");
  server_context_->ComputeSignature(options);

  const auto vary = [&](const char* path, const char* content_type,
                        const char* origin_vary) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "HEAD"}, {":path", path}, {":authority", "example.com"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->decodeHeaders(request, true));
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"}, {"content-type", content_type}};
    if (*origin_vary != '\0') {
      response.addCopy(Envoy::Http::LowerCaseString("vary"), origin_vary);
    }
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, true));
    std::vector<GoogleString> values;
    const auto entries = response.get(Envoy::Http::LowerCaseString("vary"));
    for (size_t i = 0; i < entries.size(); ++i) {
      values.emplace_back(entries[i]->value().getStringView());
    }
    return values;
  };
  using ::testing::ElementsAre;
  EXPECT_THAT(vary("/page.html", "text/html", ""),
              ElementsAre("Accept", "Save-Data", "User-Agent"));
  EXPECT_THAT(vary("/page.html", "text/html", "Cookie"),
              ElementsAre("Cookie", "Accept", "Save-Data", "User-Agent"));
  EXPECT_THAT(vary("/page.html", "text/html", "user-agent"),
              ElementsAre("user-agent", "Accept", "Save-Data"));
  EXPECT_THAT(vary("/page.html", "text/html", "*"), ElementsAre("*"));
  // Not a page that would be rewritten.
  EXPECT_THAT(vary("/data", "text/plain", ""), ElementsAre());
  EXPECT_THAT(vary("/private/page.html", "text/html", ""), ElementsAre());
  EXPECT_THAT(vary("/page.html?PageSpeed=off", "text/html", ""),
              ElementsAre());
}

// A resource URL the origin answers with an HTML page (a soft 404, a
// single-page-app fallback) ends its recording; recordings that follow
// still happen once more of those than the concurrent-recordings limit
// have been seen.
TEST_F(HttpFilterTest, HtmlAnswerToResourceUrlEndsItsRecording) {
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  options->set_in_place_rewriting_enabled(true);
  const int kMaxRecordings = 2;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options->SetOptionFromName("IproMaxConcurrentRecordings",
                                       IntegerToString(kMaxRecordings)));
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  ON_CALL(decoder_callbacks_, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, continueDecoding())
      .Times(::testing::AnyNumber());

  GoogleString date;
  ASSERT_TRUE(ConvertTimeToString(server_context_->timer()->NowMs(), &date));
  // Runs one cache-miss GET through the filter, answered with 'type'.
  auto run = [&](const GoogleString& path, const char* type) {
    auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
        config_, server_context_, nullptr /* proxy_fetch_factory */);
    filter->setDecoderFilterCallbacks(decoder_callbacks_);
    Envoy::Http::TestRequestHeaderMapImpl request{
        {":method", "GET"}, {":path", path}, {":authority", "example.com"}};
    ASSERT_EQ(FilterHeadersStatus::StopIteration,
              filter->decodeHeaders(request, true));
    for (int i = 0; i < 500 && fake_dispatcher.pendingCallbackCount() == 0;
         ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(1u, fake_dispatcher.pendingCallbackCount());
    fake_dispatcher.runAllPendingCallbacks();
    Envoy::Http::TestResponseHeaderMapImpl response{
        {":status", "200"},
        {"content-type", type},
        {"date", date},
        {"cache-control", "public, max-age=600"}};
    EXPECT_EQ(FilterHeadersStatus::Continue,
              filter->encodeHeaders(response, false));
    Envoy::Buffer::OwnedImpl body("a{color:red}");
    EXPECT_EQ(Envoy::Http::FilterDataStatus::Continue,
              filter->encodeData(body, true));
    filter.reset();
  };

  Statistics* stats = server_context_->statistics();
  const int64 failed_before = stats->GetVariable("ipro_recorder_failed")->Get();
  for (int i = 0; i <= kMaxRecordings; ++i) {
    SCOPED_TRACE(i);
    run(StrCat("/missing-", IntegerToString(i), ".css"), "text/html");
  }
  // An HTML answer is not a recording malfunction.
  EXPECT_EQ(failed_before, stats->GetVariable("ipro_recorder_failed")->Get());
  const int64 inserted_before =
      stats->GetVariable("ipro_recorder_inserted_into_cache")->Get();
  run("/present.css", "text/css");
  EXPECT_EQ(1, stats->GetVariable("ipro_recorder_inserted_into_cache")->Get() -
                   inserted_before);
}

// A fetch made while rewriting a page, to optimize what it references: the
// only kind the circuit breaker skips.
class BackgroundFetch : public StringAsyncFetch {
 public:
  using StringAsyncFetch::StringAsyncFetch;
  bool IsBackgroundFetch() const override { return true; }
};

// Runs 'send', which makes the filter send one local reply with body "reply",
// and returns that reply's X-PageSpeed-Degraded header ("" when it has none).
std::string DegradedHeaderOfReply(
    testing::MockStreamDecoderFilterCallbacks& callbacks,
    const std::function<void()>& send) {
  callbacks.SetupResponseHeaderCapture(
      Envoy::Http::ResponseHeaderMapImpl::create());
  EXPECT_CALL(callbacks, sendLocalReply(::testing::_, "reply", ::testing::_,
                                        ::testing::_, ::testing::_))
      .WillOnce(::testing::Invoke(
          &callbacks,
          &testing::MockStreamDecoderFilterCallbacks::CaptureLocalReply));
  send();
  ::testing::Mock::VerifyAndClearExpectations(&callbacks);
  EXPECT_CALL(callbacks, dispatcher()).Times(::testing::AnyNumber());
  const auto entries = callbacks.captured_response_headers()->get(
      Envoy::Http::LowerCaseString("x-pagespeed-degraded"));
  return entries.empty() ? ""
                         : std::string(entries[0]->value().getStringView());
}

// After failure_threshold failed fetches through the breaker it opens: the
// next fetch fails at once without reaching the origin, and the filter marks
// its admin replies, and only those, as degraded.
TEST_F(HttpFilterTest, CircuitBreakerOpensAfterTheConfiguredFailures) {
  // Configured after the fixture's set-up, which makes no fetcher; that the
  // process context applies the setting before it makes its fetcher is
  // tested in envoy_circuit_breaker_test.cc.
  factory_->SetCircuitBreakerConfig(true, 2 /* failure_threshold */,
                                    1 /* success_threshold */,
                                    60000 /* timeout_ms */);
  CircuitBreaker* breaker = factory_->circuit_breaker();
  ASSERT_NE(nullptr, breaker);
  NullMessageHandler handler;
  auto* origin = new testing::MockUrlAsyncFetcher;
  CircuitBreakerFetcher fetcher(origin, breaker);
  EXPECT_CALL(*origin, Fetch(::testing::_, ::testing::_, ::testing::_))
      .Times(2)
      .WillRepeatedly([](const GoogleString&, MessageHandler*,
                         AsyncFetch* fetch) { fetch->Done(false); });
  auto admin_reply = [this]() {
    CompleteAdminFetch(new EnvoyAdminFetch(server_context_, filter_.get()),
                       "reply");
  };
  // A reply PageSpeed builds for a resource (an optimized resource, an
  // in-place hit, a static asset) is sent the same way, without the admin
  // headers.
  auto resource_reply = [this]() {
    ResponseHeaders headers;
    headers.SetStatusAndReason(HttpStatus::kOK);
    headers.Add(HttpAttributes::kContentType, "text/css");
    headers.Add(HttpAttributes::kCacheControl, "max-age=31536000");
    filter_->sendReply(&headers, "reply");
  };

  EXPECT_EQ("", DegradedHeaderOfReply(decoder_callbacks_, admin_reply));
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(CircuitBreaker::State::CLOSED, breaker->GetState());
    BackgroundFetch fetch(
        RequestContext::NewTestRequestContext(thread_system_));
    fetcher.Fetch("http://origin.example.com/a.css", &handler, &fetch);
    EXPECT_FALSE(fetch.success());
  }
  EXPECT_EQ(CircuitBreaker::State::OPEN, breaker->GetState());

  BackgroundFetch skipped(
      RequestContext::NewTestRequestContext(thread_system_));
  fetcher.Fetch("http://other.example.com/b.css", &handler, &skipped);
  EXPECT_TRUE(skipped.done());
  EXPECT_EQ(HttpStatus::kUnavailable,
            skipped.response_headers()->status_code());

  EXPECT_EQ("circuit-breaker-open",
            DegradedHeaderOfReply(decoder_callbacks_, admin_reply));
  EXPECT_EQ("", DegradedHeaderOfReply(decoder_callbacks_, resource_reply));
}

// A rewritten HTML page sent while the breaker is open carries no
// X-PageSpeed-Degraded header: a cache downstream would keep it after the
// breaker closes.
TEST_F(HttpFilterTest, RewrittenHtmlIsNotMarkedWhileTheBreakerIsOpen) {
  factory_->SetCircuitBreakerConfig(true, 1 /* failure_threshold */,
                                    1 /* success_threshold */,
                                    60000 /* timeout_ms */);
  factory_->circuit_breaker()->RecordFailure();
  ASSERT_EQ(CircuitBreaker::State::OPEN,
            factory_->circuit_breaker()->GetState());
  std::vector<SystemServerContext*> server_contexts{server_context_};
  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  factory_->PostConfig(server_contexts, &error_message, &error_index,
                       &global_statistics);
  ASSERT_EQ(-1, error_index) << error_message;
  EnvoyRewriteDriverFactory::InitStats(global_statistics);
  factory_->RootInit();
  factory_->ChildInit();
  RewriteOptions* options = server_context_->global_options();
  options->ClearSignatureForTesting();
  options->set_enabled(RewriteOptions::kEnabledOn);
  server_context_->ComputeSignature(options);

  testing::FakeDispatcher fake_dispatcher;
  testing::MockStreamEncoderFilterCallbacks encoder_callbacks;
  ON_CALL(encoder_callbacks, dispatcher())
      .WillByDefault(::testing::ReturnRef(fake_dispatcher));
  EXPECT_CALL(encoder_callbacks, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, dispatcher()).Times(::testing::AnyNumber());
  EXPECT_CALL(decoder_callbacks_, requestHeaders())
      .Times(::testing::AnyNumber());
  EXPECT_CALL(fake_dispatcher, post(::testing::_))
      .Times(::testing::AnyNumber());
  std::string sent_body;
  bool continued = false;
  EXPECT_CALL(encoder_callbacks, addEncodedData(::testing::_, false))
      .WillOnce([&sent_body](Envoy::Buffer::Instance& data, bool) {
        sent_body = data.toString();
      });
  EXPECT_CALL(encoder_callbacks, continueEncoding()).WillOnce([&continued]() {
    continued = true;
  });

  ProxyFetchFactory proxy_fetch_factory(server_context_);
  auto filter = std::make_unique<Envoy::Http::HttpPageSpeedDecoderFilter>(
      config_, server_context_, &proxy_fetch_factory);
  filter->setDecoderFilterCallbacks(decoder_callbacks_);
  filter->setEncoderFilterCallbacks(encoder_callbacks);
  Envoy::Http::TestRequestHeaderMapImpl request{{":method", "GET"},
                                                {":path", "/page.html"},
                                                {":authority", "example.com"}};
  ASSERT_EQ(FilterHeadersStatus::Continue,
            filter->decodeHeaders(request, true));
  Envoy::Http::TestResponseHeaderMapImpl response{
      {":status", "200"}, {"content-type", "text/html"}};
  ASSERT_EQ(FilterHeadersStatus::StopIteration,
            filter->encodeHeaders(response, false));
  Envoy::Buffer::OwnedImpl body("<html><body><p>a page</p></body></html>");
  filter->encodeData(body, true);

  // The rewrite completes on a PageSpeed thread and posts the reply.
  for (int i = 0; i < 1000 && !continued; ++i) {
    fake_dispatcher.runAllPendingCallbacks();
    if (!continued) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_TRUE(continued);
  EXPECT_NE(std::string::npos, sent_body.find("a page")) << sent_body;
  EXPECT_TRUE(response.get(Envoy::Http::LowerCaseString("x-pagespeed-degraded"))
                  .empty());
  filter.reset();
}

}  // namespace
}  // namespace net_instaweb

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
#include <memory>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "net/instaweb/rewriter/public/process_context.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/envoy/envoy_admin_fetch.h"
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
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/system_server_context.h"
#include "pagespeed/system/system_thread_system.h"
#include "source/common/stats/isolated_store_impl.h"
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

}  // namespace
}  // namespace net_instaweb

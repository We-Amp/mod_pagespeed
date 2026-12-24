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

// Unit-test the server context

#include "net/instaweb/rewriter/public/server_context.h"

#include <algorithm>
#include <cstddef>  // for size_t
#include <memory>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/rewriter/input_info.pb.h"
#include "net/instaweb/rewriter/public/beacon_critical_images_finder.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/critical_images_finder.h"
#include "net/instaweb/rewriter/public/critical_selector_finder.h"
#include "net/instaweb/rewriter/public/css_outline_filter.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/file_load_policy.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/page_work_budget.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/rendered_image.pb.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_hash.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"
#include "pagespeed/kernel/util/url_escaper.h"
#include "test/net/instaweb/http/mock_url_fetcher.h"
#include "test/net/instaweb/rewriter/mock_resource_callback.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mem_file_system.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace {

const char kResourceUrl[] = "http://example.com/image.png";
const char kResourceUrlBase[] = "http://example.com";
const char kResourceUrlPath[] = "/image.png";
const char kOptionsHash[] = "1234";

const char kUrlPrefix[] = "http://www.example.com/";

}  // namespace

namespace net_instaweb {

class VerifyContentsCallback : public Resource::AsyncCallback {
 public:
  VerifyContentsCallback(const ResourcePtr& resource,
                         const GoogleString& contents)
      : Resource::AsyncCallback(resource),
        contents_(contents),
        called_(false) {}
  VerifyContentsCallback(const OutputResourcePtr& resource,
                         const GoogleString& contents)
      : Resource::AsyncCallback(ResourcePtr(resource)),
        contents_(contents),
        called_(false) {}
  void Done(bool lock_failure, bool resource_ok) override {
    EXPECT_FALSE(lock_failure);
    EXPECT_STREQ(contents_, resource()->ExtractUncompressedContents());
    called_ = true;
  }
  void AssertCalled() { EXPECT_TRUE(called_); }
  GoogleString contents_;
  bool called_;
};

class ServerContextTest : public RewriteTestBase {
 protected:
  // Fetches data (which is expected to exist) for given resource,
  // but making sure to go through the path that checks for its
  // non-existence and potentially doing locking, too.
  // Note: resource must have hash set.
  bool FetchExtantOutputResourceHelper(const OutputResourcePtr& resource,
                                       StringAsyncFetch* async_fetch) {
    async_fetch->set_response_headers(resource->response_headers());
    RewriteFilter* null_filter = nullptr;  // We want to test the cache only.
    EXPECT_TRUE(rewrite_driver()->FetchOutputResource(resource, null_filter,
                                                      async_fetch));
    rewrite_driver()->WaitForCompletion();
    EXPECT_TRUE(async_fetch->done());
    return async_fetch->success();
  }

  // Helper for testing of FetchOutputResource. Assumes that output_resource
  // is to be handled by the filter with 2-letter code filter_id, and
  // verifies result to match expect_success and expect_content.
  void TestFetchOutputResource(const OutputResourcePtr& output_resource,
                               const char* filter_id, bool expect_success,
                               StringPiece expect_content) {
    ASSERT_TRUE(output_resource.get());
    RewriteFilter* filter = rewrite_driver()->FindFilter(filter_id);
    ASSERT_TRUE(filter != nullptr);
    StringAsyncFetch fetch_result(CreateRequestContext());
    EXPECT_TRUE(rewrite_driver()->FetchOutputResource(output_resource, filter,
                                                      &fetch_result));
    rewrite_driver()->WaitForCompletion();
    EXPECT_TRUE(fetch_result.done());
    EXPECT_EQ(expect_success, fetch_result.success());
    EXPECT_EQ(expect_content, fetch_result.buffer());
  }

  GoogleString GetOutputResource(const OutputResourcePtr& resource) {
    StringAsyncFetch fetch(RequestContext::NewTestRequestContext(
        server_context()->thread_system()));
    EXPECT_TRUE(FetchExtantOutputResourceHelper(resource, &fetch));
    return fetch.buffer();
  }

  // Returns whether there was an existing copy of data for the resource.
  // If not, makes sure the resource is wrapped.
  bool TryFetchExtantOutputResource(const OutputResourcePtr& resource) {
    StringAsyncFetch dummy_fetch(CreateRequestContext());
    return FetchExtantOutputResourceHelper(resource, &dummy_fetch);
  }

  // Asserts that the given url starts with an appropriate prefix;
  // then cuts off that prefix.
  virtual void RemoveUrlPrefix(const GoogleString& prefix, GoogleString* url) {
    EXPECT_TRUE(StringPiece(*url).starts_with(prefix));
    url->erase(0, prefix.length());
  }

  OutputResourcePtr CreateOutputResourceForFetch(const StringPiece& url) {
    RewriteFilter* dummy;
    rewrite_driver()->SetBaseUrlForFetch(url);
    GoogleUrl gurl(url);
    return rewrite_driver()->DecodeOutputResource(gurl, &dummy);
  }

  ResourcePtr CreateInputResourceAndReadIfCached(const StringPiece& url) {
    rewrite_driver()->SetBaseUrlForFetch(url);
    GoogleUrl resource_url(url);
    bool unused;
    ResourcePtr resource(rewrite_driver()->CreateInputResource(
        resource_url, RewriteDriver::InputRole::kUnknown, &unused));
    if ((resource.get() != nullptr) && !ReadIfCached(resource)) {
      resource.clear();
    }
    return resource;
  }

  // Tests for the lifecycle and various flows of a named output resource.
  void TestNamed() {
    const char* filter_prefix = RewriteOptions::kCssFilterId;
    const char* name = "I.name";  // valid name for CSS filter.
    const char* contents = "contents";
    GoogleString failure_reason;
    OutputResourcePtr output(rewrite_driver()->CreateOutputResourceWithPath(
        kUrlPrefix, filter_prefix, name, kRewrittenResource, &failure_reason));
    ASSERT_TRUE(output.get() != nullptr);
    EXPECT_EQ("", failure_reason);
    // Check name_key against url_prefix/fp.name
    GoogleString name_key = output->name_key();
    RemoveUrlPrefix(kUrlPrefix, &name_key);
    EXPECT_EQ(output->full_name().EncodeIdName(), name_key);
    // Make sure the resource hasn't already been created. We do need to give it
    // a hash for fetching to do anything.
    output->SetHash("42");
    EXPECT_FALSE(TryFetchExtantOutputResource(output));
    EXPECT_FALSE(output->IsWritten());

    {
      // Check that a non-blocking attempt to create another resource
      // with the same name returns quickly. We don't need a hash in this
      // case since we're just trying to create the resource, not fetch it.
      OutputResourcePtr output1(rewrite_driver()->CreateOutputResourceWithPath(
          kUrlPrefix, filter_prefix, name, kRewrittenResource,
          &failure_reason));
      ASSERT_TRUE(output1.get() != nullptr);
      EXPECT_EQ("", failure_reason);
      EXPECT_FALSE(output1->IsWritten());
    }

    {
      // Here we attempt to create the object with the hash and fetch it.
      // The fetch fails as there is no active filter to resolve it.
      ResourceNamer namer;
      namer.CopyFrom(output->full_name());
      namer.set_hash("0");
      namer.set_ext("txt");
      GoogleString name = StrCat(kUrlPrefix, namer.Encode());
      OutputResourcePtr output1(CreateOutputResourceForFetch(name));
      ASSERT_TRUE(output1.get() != nullptr);

      // blocking but stealing
      EXPECT_FALSE(TryFetchExtantOutputResource(output1));
    }

    // Write some data
    ASSERT_TRUE(output->has_hash());
    EXPECT_EQ(kRewrittenResource, output->kind());
    EXPECT_TRUE(rewrite_driver()->Write(
        ResourceVector(), contents, &kContentTypeText, "utf-8", output.get()));
    EXPECT_TRUE(output->IsWritten());
    // Check that hash and ext are correct.
    EXPECT_EQ("0", output->hash());
    EXPECT_EQ("txt", output->extension());
    EXPECT_STREQ("utf-8", output->charset());

    // With the URL (which contains the hash), we can retrieve it
    // from the http_cache.
    OutputResourcePtr output4(CreateOutputResourceForFetch(output->url()));
    EXPECT_EQ(output->url(), output4->url());
    EXPECT_EQ(contents, GetOutputResource(output4));
  }

  bool ResourceIsCached() {
    ResourcePtr resource(CreateResource(kResourceUrlBase, kResourceUrlPath));
    return ReadIfCached(resource);
  }

  void StartRead() {
    ResourcePtr resource(CreateResource(kResourceUrlBase, kResourceUrlPath));
    InitiateResourceRead(resource);
  }

  GoogleString MakeEvilUrl(const StringPiece& host, const StringPiece& name) {
    GoogleString escaped_abs;
    UrlEscaper::EncodeToUrlSegment(name, &escaped_abs);
    // Do not use Encode, which will make the URL non-evil.
    // TODO(matterbury):  Rewrite this for a non-standard UrlNamer?
    return StrCat("http://", host, "/dir/123/", escaped_abs,
                  ".pagespeed.jm.0.js");
  }

  // Accessor for ServerContext field; also cleans up
  // deferred_release_rewrite_drivers_.
  void EnableRewriteDriverCleanupMode(bool s) {
    server_context()->trying_to_cleanup_rewrite_drivers_ = s;
    server_context()->deferred_release_rewrite_drivers_.clear();
  }

  // Creates a response with given ttl and extra cache control under given URL.
  void SetCustomCachingResponse(const StringPiece& url, int ttl_ms,
                                const StringPiece& extra_cache_control) {
    ResponseHeaders response_headers;
    DefaultResponseHeaders(kContentTypeCss, ttl_ms, &response_headers);
    response_headers.SetDateAndCaching(http_cache()->timer()->NowMs(),
                                       ttl_ms * Timer::kSecondMs,
                                       extra_cache_control);
    response_headers.ComputeCaching();
    SetFetchResponse(AbsolutifyUrl(url), response_headers, "payload");
  }

  // Creates a resource with given ttl and extra cache control under given URL.
  ResourcePtr CreateCustomCachingResource(
      const StringPiece& url, int ttl_ms,
      const StringPiece& extra_cache_control) {
    SetCustomCachingResponse(url, ttl_ms, extra_cache_control);
    GoogleUrl gurl(AbsolutifyUrl(url));
    rewrite_driver()->SetBaseUrlForFetch(kTestDomain);
    bool unused;
    ResourcePtr resource(rewrite_driver()->CreateInputResource(
        gurl, RewriteDriver::InputRole::kUnknown, &unused));
    VerifyContentsCallback callback(resource, "payload");
    resource->LoadAsync(Resource::kLoadEvenIfNotCacheable,
                        rewrite_driver()->request_context(), &callback);
    callback.AssertCalled();
    return resource;
  }

  void RefererTest(const RequestHeaders* headers, bool is_background_fetch) {
    GoogleString url = "test.jpg";
    rewrite_driver()->SetBaseUrlForFetch(kTestDomain);
    SetCustomCachingResponse(url, 100, "foo");
    GoogleUrl gurl(AbsolutifyUrl(url));
    bool unused;
    ResourcePtr resource(rewrite_driver()->CreateInputResource(
        gurl, RewriteDriver::InputRole::kImg, &unused));
    if (!is_background_fetch) {
      rewrite_driver()->SetRequestHeaders(*headers);
    }
    resource->set_is_background_fetch(is_background_fetch);
    VerifyContentsCallback callback(resource, "payload");
    resource->LoadAsync(Resource::kLoadEvenIfNotCacheable,
                        rewrite_driver()->request_context(), &callback);
    callback.AssertCalled();
  }

  void DefaultHeaders(ResponseHeaders* headers) {
    SetDefaultLongCacheHeaders(&kContentTypeCss, headers);
  }

  const RewriteDriver* decoding_driver() {
    return server_context()->decoding_driver_;
  }

  RewriteOptions* GetCustomOptions(const StringPiece& url,
                                   RequestHeaders* request_headers,
                                   RewriteOptions* domain_options) {
    // The default url_namer does not yield any name-derived options, and we
    // have not specified any URL params or request-headers, so there will be
    // no custom options, and no errors.
    GoogleUrl gurl(url);
    RewriteOptions* copy_options =
        domain_options != nullptr ? domain_options->Clone() : nullptr;
    RewriteQuery rewrite_query;
    RequestContextPtr null_request_context;
    EXPECT_TRUE(server_context()->GetQueryOptions(null_request_context, nullptr,
                                                  &gurl, request_headers,
                                                  nullptr, &rewrite_query));
    RewriteOptions* options = server_context()->GetCustomOptions(
        request_headers, copy_options, rewrite_query.ReleaseOptions());
    return options;
  }

  // Lets requests set every query-scope option, as an operator can, for the
  // tests of what a request may not change even then.
  void AllowAllRequestOptions() {
    RewriteOptions* global_options = server_context()->global_options();
    global_options->ClearSignatureForTesting();
    global_options->set_allow_all_request_options(true);
    global_options->ComputeSignature();
  }

  void CheckExtendCache(RewriteOptions* options, bool x) {
    EXPECT_EQ(x, options->Enabled(RewriteOptions::kExtendCacheCss));
    EXPECT_EQ(x, options->Enabled(RewriteOptions::kExtendCacheImages));
    EXPECT_EQ(x, options->Enabled(RewriteOptions::kExtendCacheScripts));
  }
};

// Where the configuration has the module off or unplugged, a request's
// PageSpeed=on (query parameter or request header) leaves it that way; on
// standby it still turns the module on.
TEST_F(ServerContextTest, RequestCannotTurnConfiguredOffBackOn) {
  RewriteOptions configured(factory()->thread_system());
  configured.set_enabled(RewriteOptions::kEnabledOff);
  RequestHeaders query_only;
  std::unique_ptr<RewriteOptions> options(GetCustomOptions(
      "http://example.com/?PageSpeed=on", &query_only, &configured));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_FALSE(options->enabled());
  EXPECT_FALSE(options->unplugged());

  // The scan takes the option headers out of the request, so each case
  // gets its own.
  RequestHeaders header_on;
  header_on.Add("PageSpeed", "on");
  options.reset(
      GetCustomOptions("http://example.com/", &header_on, &configured));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_FALSE(options->enabled());

  configured.set_enabled(RewriteOptions::kEnabledUnplugged);
  RequestHeaders header_standby;
  header_standby.Add("PageSpeed", "standby");
  options.reset(GetCustomOptions("http://example.com/?PageSpeed=on",
                                 &header_standby, &configured));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->unplugged());

  configured.set_enabled(RewriteOptions::kEnabledStandby);
  options.reset(GetCustomOptions("http://example.com/?PageSpeed=on",
                                 &query_only, &configured));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
}

TEST_F(ServerContextTest, CustomOptionsWithNoUrlNamerOptions) {
  // The default url_namer does not yield any name-derived options, and we
  // have not specified any URL params or request-headers, so there will be
  // no custom options, and no errors.
  RequestHeaders request_headers;
  std::unique_ptr<RewriteOptions> options(
      GetCustomOptions("http://example.com/", &request_headers, nullptr));
  ASSERT_TRUE(options.get() == nullptr);

  // Now put a query-param in, just turning on PageSpeed.  The core filters
  // should be enabled.
  options.reset(GetCustomOptions("http://example.com/?PageSpeed=on",
                                 &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), true);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDeferJavascript));

  // Now explicitly enable a filter, which should disable others.
  options.reset(
      GetCustomOptions("http://example.com/?PageSpeedFilters=extend_cache",
                       &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  CheckExtendCache(options.get(), true);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDeferJavascript));

  // Now put a request-header in, turning off pagespeed.  request-headers get
  // priority over query-params.
  request_headers.Add("PageSpeed", "off");
  options.reset(GetCustomOptions("http://example.com/?PageSpeed=on",
                                 &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_FALSE(options->enabled());

  // Now explicitly enable a bogus filter, which should will cause the
  // options to be uncomputable.
  GoogleUrl gurl("http://example.com/?PageSpeedFilters=bogus_filter");
  RewriteQuery rewrite_query;
  RequestContextPtr null_request_context;
  EXPECT_FALSE(server_context()->GetQueryOptions(
      null_request_context, options.get(), &gurl, &request_headers, nullptr,
      &rewrite_query));

  // The default url_namer does not yield any name-derived options, and we
  // have not specified any URL params or request-headers, and kXRequestedWith
  // header is set with bogus value, so there will be no custom options, and no
  // errors.
  request_headers.Add(HttpAttributes::kXRequestedWith, "bogus");
  options.reset(
      GetCustomOptions("http://example.com/", &request_headers, nullptr));
  ASSERT_TRUE(options.get() == nullptr);

  // The default url_namer does not yield any name-derived options, and we
  // have not specified any URL params or request-headers, but kXRequestedWith
  // header is set to 'XmlHttpRequest', so there will be custom options with
  // all js inserting filters disabled.
  request_headers.RemoveAll(HttpAttributes::kXRequestedWith);
  request_headers.Add(HttpAttributes::kXRequestedWith,
                      HttpAttributes::kXmlHttpRequest);
  options.reset(
      GetCustomOptions("http://example.com/", &request_headers, nullptr));
  // Disable DelayImages for XmlHttpRequests.
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDelayImages));
  // As kDelayImages filter is present in the disabled list, so it will not get
  // enabled even if it is enabled via EnableFilter().
  options->EnableFilter(RewriteOptions::kDelayImages);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDelayImages));

  options->EnableFilter(RewriteOptions::kDeferJavascript);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDeferJavascript));
  options->EnableFilter(RewriteOptions::kLazyloadImages);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLazyloadImages));
  options->EnableFilter(RewriteOptions::kLocalStorageCache);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLocalStorageCache));
  options->EnableFilter(RewriteOptions::kPrioritizeCriticalCss);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kPrioritizeCriticalCss));
}

TEST_F(ServerContextTest, CustomOptionsWithUrlNamerOptions) {
  // Inject a url-namer that will establish a domain configuration.
  RewriteOptions namer_options(factory()->thread_system());
  namer_options.EnableFilter(RewriteOptions::kCombineJavascript);
  namer_options.EnableFilter(RewriteOptions::kDelayImages);

  RequestHeaders request_headers;
  std::unique_ptr<RewriteOptions> options(GetCustomOptions(
      "http://example.com/", &request_headers, &namer_options));
  // Even with no query-params or request-headers, we get the custom
  // options as domain options provided as argument.
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineJavascript));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kDelayImages));

  // Now combine with query params, which turns core-filters on.
  options.reset(GetCustomOptions("http://example.com/?PageSpeed=on",
                                 &request_headers, &namer_options));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), true);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineJavascript));

  // Explicitly enable a filter in query-params, which will turn off
  // the core filters that have not been explicitly enabled.  Note
  // that explicit filter-setting in query-params overrides completely
  // the options provided as a parameter.
  options.reset(
      GetCustomOptions("http://example.com/?PageSpeedFilters=combine_css",
                       &request_headers, &namer_options));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), false);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineJavascript));

  // Now explicitly enable a bogus filter, which should will cause the
  // options to be uncomputable.
  GoogleUrl gurl("http://example.com/?PageSpeedFilters=bogus_filter");
  RewriteQuery rewrite_query;
  RequestContextPtr null_request_context;
  EXPECT_FALSE(server_context()->GetQueryOptions(
      null_request_context, options.get(), &gurl, &request_headers, nullptr,
      &rewrite_query));

  request_headers.Add(HttpAttributes::kXRequestedWith, "bogus");
  options.reset(GetCustomOptions("http://example.com/", &request_headers,
                                 &namer_options));
  // Don't disable DelayImages for Non-XmlHttpRequests.
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineJavascript));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kDelayImages));

  request_headers.RemoveAll(HttpAttributes::kXRequestedWith);
  request_headers.Add(HttpAttributes::kXRequestedWith,
                      HttpAttributes::kXmlHttpRequest);
  options.reset(GetCustomOptions("http://example.com/", &request_headers,
                                 &namer_options));
  // Disable DelayImages for XmlHttpRequests.
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(options.get(), false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineJavascript));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDelayImages));
}

// The configured size thresholds are the most a request can ask for. Each
// value below is one byte past the configured (default) bound, the smallest
// request that would loosen it, and each comes back as the configured value.
TEST_F(ServerContextTest, RequestCannotRaiseSizeThresholds) {
  AllowAllRequestOptions();
  RequestHeaders request_headers;
  auto one_past = [](int64 bound) { return Integer64ToString(bound + 1); };
  std::unique_ptr<RewriteOptions> options(GetCustomOptions(
      StrCat("http://example.com/"
             "?PageSpeedFilters=inline_images,inline_css,inline_javascript",
             "&PageSpeedImageInlineMaxBytes=",
             one_past(RewriteOptions::kDefaultImageInlineMaxBytes),
             "&PageSpeedCssImageInlineMaxBytes=",
             one_past(RewriteOptions::kDefaultCssImageInlineMaxBytes),
             "&PageSpeedCssInlineMaxBytes=",
             one_past(RewriteOptions::kDefaultCssInlineMaxBytes),
             "&PageSpeedJsInlineMaxBytes=",
             one_past(RewriteOptions::kDefaultJsInlineMaxBytes),
             "&PageSpeedGoogleFontCssInlineMaxBytes=",
             one_past(RewriteOptions::kDefaultGoogleFontCssInlineMaxBytes),
             "&PageSpeedCssFlattenMaxBytes=",
             one_past(RewriteOptions::kDefaultCssFlattenMaxBytes)),
      &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultImageInlineMaxBytes,
            options->ImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssImageInlineMaxBytes,
            options->CssImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssInlineMaxBytes,
            options->css_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultJsInlineMaxBytes,
            options->js_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultGoogleFontCssInlineMaxBytes,
            options->google_font_css_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssFlattenMaxBytes,
            options->css_flatten_max_bytes());

  // Nor can it lift a bound with a value that a filter reads as no bound at
  // all: a negative size turns into the largest size_t in the inline filters,
  // and a flatten threshold of zero means unlimited.
  options.reset(GetCustomOptions(
      StrCat("http://example.com/"
             "?PageSpeedFilters=inline_images,inline_css,inline_javascript"
             "&PageSpeedImageInlineMaxBytes=-1"
             "&PageSpeedCssImageInlineMaxBytes=-1",
             "&PageSpeedCssInlineMaxBytes=",
             Integer64ToString(-RewriteOptions::kDefaultCssInlineMaxBytes),
             "&PageSpeedJsInlineMaxBytes=",
             Integer64ToString(-RewriteOptions::kDefaultJsInlineMaxBytes),
             "&PageSpeedGoogleFontCssInlineMaxBytes=",
             Integer64ToString(
                 -RewriteOptions::kDefaultGoogleFontCssInlineMaxBytes),
             "&PageSpeedCssFlattenMaxBytes=0"),
      &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultImageInlineMaxBytes,
            options->ImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssImageInlineMaxBytes,
            options->CssImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssInlineMaxBytes,
            options->css_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultJsInlineMaxBytes,
            options->js_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultGoogleFontCssInlineMaxBytes,
            options->google_font_css_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultCssFlattenMaxBytes,
            options->css_flatten_max_bytes());

  // A negative flatten threshold is unlimited as well. Zero for an inline
  // threshold means inline nothing, which only lowers the bound and stays.
  options.reset(GetCustomOptions(
      "http://example.com/"
      "?PageSpeedFilters=inline_css&PageSpeedCssFlattenMaxBytes=-1"
      "&PageSpeedCssInlineMaxBytes=0",
      &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultCssFlattenMaxBytes,
            options->css_flatten_max_bytes());
  EXPECT_EQ(0, options->css_inline_max_bytes());

  // Lowering a threshold is what a request may do, and the lower value stays.
  const int64 lowered = RewriteOptions::kDefaultCssInlineMaxBytes / 2;
  options.reset(
      GetCustomOptions(StrCat("http://example.com/?PageSpeedFilters=inline_css"
                              "&PageSpeedCssInlineMaxBytes=",
                              Integer64ToString(lowered)),
                       &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(lowered, options->css_inline_max_bytes());
}

// The document image inlining budget is capped like the other thresholds,
// from a query parameter or a request header.
TEST_F(ServerContextTest, RequestCannotRaiseDocumentImageInlineBudget) {
  AllowAllRequestOptions();
  RequestHeaders request_headers;
  const GoogleString above_budget = Integer64ToString(
      RewriteOptions::kDefaultDocumentImageInlineMaxBytes + 1);
  std::unique_ptr<RewriteOptions> options(GetCustomOptions(
      StrCat("http://example.com/?PageSpeedDocumentImageInlineMaxBytes=",
             above_budget),
      &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultDocumentImageInlineMaxBytes,
            options->document_image_inline_max_bytes());

  request_headers.Add("PageSpeedDocumentImageInlineMaxBytes", above_budget);
  options.reset(
      GetCustomOptions("http://example.com/", &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultDocumentImageInlineMaxBytes,
            options->document_image_inline_max_bytes());

  RequestHeaders lowering_headers;
  options.reset(GetCustomOptions(
      "http://example.com/?PageSpeedDocumentImageInlineMaxBytes=10",
      &lowering_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(10, options->document_image_inline_max_bytes());

  // A negative budget is capped too; zero, which inlines no image, stays.
  options.reset(GetCustomOptions(
      "http://example.com/?PageSpeedDocumentImageInlineMaxBytes=-1",
      &lowering_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultDocumentImageInlineMaxBytes,
            options->document_image_inline_max_bytes());
  options.reset(GetCustomOptions(
      "http://example.com/?PageSpeedDocumentImageInlineMaxBytes=0",
      &lowering_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_EQ(0, options->document_image_inline_max_bytes());
}

// A page viewed with the debug filter added by the request has the options
// signature of the plain page, and with it the same property cache entry, so
// the debug view reports on the data that plain views use.
TEST_F(ServerContextTest, DebugRequestKeepsTheOptionsSignature) {
  AllowAllRequestOptions();
  std::unique_ptr<RewriteOptions> plain(server_context()->NewOptions());
  plain->Merge(*server_context()->global_options());
  server_context()->ComputeSignature(plain.get());
  RequestHeaders request_headers;
  std::unique_ptr<RewriteOptions> options(
      GetCustomOptions("http://example.com/?PageSpeedFilters=+debug",
                       &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kDebug));
  server_context()->ComputeSignature(options.get());
  EXPECT_EQ(plain->signature(), options->signature());
}

// While an experiment runs, a request with its own options is left out of it
// and does not share the experiment's entries.
TEST_F(ServerContextTest, DebugRequestLeavesARunningExperiment) {
  AllowAllRequestOptions();
  RewriteOptions* global_options = server_context()->global_options();
  global_options->ClearSignatureForTesting();
  global_options->set_running_experiment(true);
  global_options->ComputeSignature();
  RequestHeaders request_headers;
  std::unique_ptr<RewriteOptions> options(
      GetCustomOptions("http://example.com/?PageSpeedFilters=+debug",
                       &request_headers, nullptr));
  ASSERT_TRUE(options.get() != nullptr);
  EXPECT_FALSE(options->running_experiment());
  std::unique_ptr<RewriteOptions> plain(server_context()->NewOptions());
  plain->Merge(*global_options);
  server_context()->ComputeSignature(plain.get());
  server_context()->ComputeSignature(options.get());
  EXPECT_NE(plain->signature(), options->signature());
}

// The debug output budget is set in the server configuration only: a request
// that turns debug on cannot change it, up or down, from a query parameter or
// a request header.
TEST_F(ServerContextTest, RequestCannotChangeDebugOutputBudget) {
  AllowAllRequestOptions();
  const char* id = nullptr;
  bool was_set = false;
  GoogleString value;
  for (const char* requested : {"0", "-1", "1", "1048577", "1000000000"}) {
    RequestHeaders request_headers;
    std::unique_ptr<RewriteOptions> options(
        GetCustomOptions(StrCat("http://example.com/?PageSpeedFilters=debug"
                                "&PageSpeedDebugOutputMaxBytes=",
                                requested),
                         &request_headers, nullptr));
    ASSERT_TRUE(options.get() != nullptr) << requested;
    EXPECT_TRUE(options->Enabled(RewriteOptions::kDebug)) << requested;
    ASSERT_TRUE(
        options->OptionValue("DebugOutputMaxBytes", &id, &was_set, &value))
        << requested;
    EXPECT_FALSE(was_set) << requested;
    EXPECT_EQ("1048576", value) << requested;

    RequestHeaders header_request;
    header_request.Add("PageSpeedFilters", "debug");
    header_request.Add("PageSpeedDebugOutputMaxBytes", requested);
    options.reset(
        GetCustomOptions("http://example.com/", &header_request, nullptr));
    ASSERT_TRUE(options.get() != nullptr) << requested;
    EXPECT_TRUE(options->Enabled(RewriteOptions::kDebug)) << requested;
    ASSERT_TRUE(
        options->OptionValue("DebugOutputMaxBytes", &id, &was_set, &value))
        << requested;
    EXPECT_FALSE(was_set) << requested;
    EXPECT_EQ("1048576", value) << requested;
  }
}

// Likewise from a cookie, where cookies may set options.
TEST_F(ServerContextTest, CookieCannotChangeDebugOutputBudget) {
  RewriteOptions* global_options = server_context()->global_options();
  global_options->ClearSignatureForTesting();
  global_options->set_allow_options_to_be_set_by_cookies(true);
  global_options->set_allow_all_request_options(true);
  global_options->ComputeSignature();
  const char* id = nullptr;
  bool was_set = false;
  GoogleString value;
  for (const char* requested : {"0", "-1", "1", "1048577", "1000000000"}) {
    RequestHeaders request_headers;
    request_headers.Add(HttpAttributes::kCookie,
                        StrCat("PageSpeedFilters=debug;"
                               "PageSpeedDebugOutputMaxBytes=",
                               requested));
    std::unique_ptr<RewriteOptions> options(
        GetCustomOptions("http://example.com/", &request_headers, nullptr));
    ASSERT_TRUE(options.get() != nullptr) << requested;
    EXPECT_TRUE(options->Enabled(RewriteOptions::kDebug)) << requested;
    ASSERT_TRUE(
        options->OptionValue("DebugOutputMaxBytes", &id, &was_set, &value))
        << requested;
    EXPECT_FALSE(was_set) << requested;
    EXPECT_EQ("1048576", value) << requested;
  }
}

// The work one page may cause is bounded by fixed limits. Options a request
// sets, from a query parameter, a request header or a cookie, do not change
// them.
TEST_F(ServerContextTest, RequestCannotChangePageWorkBudget) {
  RewriteOptions* global_options = server_context()->global_options();
  global_options->ClearSignatureForTesting();
  global_options->set_allow_options_to_be_set_by_cookies(true);
  global_options->set_allow_all_request_options(true);
  global_options->ComputeSignature();
  const PageWorkBudget::Limits defaults;
  const char kSettings[] =
      "PageSpeedFilters=debug"
      "&PageSpeedMaxCacheableContentLength=1000000000"
      "&PageSpeedMaxCombinedCssBytes=1000000000"
      "&PageSpeedRewriteDeadlinePerFlushMs=100000";
  for (int source = 0; source < 3; ++source) {
    RequestHeaders request_headers;
    GoogleString url = "http://example.com/";
    if (source == 0) {
      StrAppend(&url, "?", kSettings);
    } else {
      StringPieceVector settings;
      SplitStringPieceToVector(kSettings, "&", &settings, true);
      GoogleString cookie;
      for (StringPiece setting : settings) {
        StringPiece::size_type eq = setting.find('=');
        if (source == 1) {
          request_headers.Add(setting.substr(0, eq), setting.substr(eq + 1));
        } else {
          StrAppend(&cookie, cookie.empty() ? "" : ";", setting);
        }
      }
      if (source == 2) {
        request_headers.Add(HttpAttributes::kCookie, cookie);
      }
    }
    RewriteOptions* options = GetCustomOptions(url, &request_headers, nullptr);
    ASSERT_TRUE(options != nullptr) << source;
    EXPECT_TRUE(options->Enabled(RewriteOptions::kDebug)) << source;
    RewriteDriver* driver = server_context()->NewCustomRewriteDriver(
        options, CreateRequestContext());
    const PageWorkBudget::Limits& limits = driver->page_work_budget()->limits();
    EXPECT_EQ(defaults.input_bytes, limits.input_bytes) << source;
    EXPECT_EQ(defaults.input_loads_in_flight, limits.input_loads_in_flight)
        << source;
    EXPECT_EQ(defaults.contexts, limits.contexts) << source;
    EXPECT_EQ(defaults.partition_entries, limits.partition_entries) << source;
    EXPECT_EQ(128 * 1024 * 1024, limits.input_bytes);
    EXPECT_EQ(4, limits.input_loads_in_flight);
    EXPECT_EQ(32768, limits.contexts);
    EXPECT_EQ(256 * 1024, limits.partition_entries);
    EXPECT_EQ(defaults.repeated_inline_bytes, limits.repeated_inline_bytes)
        << source;
    EXPECT_EQ(16 * 1024 * 1024, limits.repeated_inline_bytes);
    EXPECT_EQ(defaults.csp_source_matches, limits.csp_source_matches) << source;
    EXPECT_EQ(4 * 1024 * 1024, limits.csp_source_matches);
    driver->Cleanup();
  }
}

TEST_F(ServerContextTest, QueryOptionsWithInvalidUrl) {
  RequestHeaders request_headers;
  GoogleUrl gurl("bogus");
  ASSERT_FALSE(gurl.IsWebValid());
  RewriteQuery rewrite_query;
  RequestContextPtr null_request_context;
  EXPECT_FALSE(server_context()->GetQueryOptions(
      null_request_context, options(), &gurl, &request_headers, nullptr,
      &rewrite_query));
}

TEST_F(ServerContextTest, TestNamed) { TestNamed(); }

// The same path for the size record of the output: the entry stored again
// carries it, and neither the response nor the resource's own headers do.
TEST_F(ServerContextTest,
       WrittenOutputServedOutsideTheCacheKeepsItsSizeRecord) {
  SetResponseWithDefaultHeaders("in.css", kContentTypeCss, " in ", 100);
  ResourcePtr input(CreateResource(kTestDomain, "in.css"));
  ASSERT_TRUE(input.get() != nullptr);
  ASSERT_TRUE(ReadIfCached(input));

  GoogleString failure_reason;
  OutputResourcePtr output(rewrite_driver()->CreateOutputResourceWithPath(
      kUrlPrefix, RewriteOptions::kCssFilterId, "I.name", kRewrittenResource,
      &failure_reason));
  ASSERT_TRUE(output.get() != nullptr);
  ASSERT_TRUE(rewrite_driver()->Write(ResourceVector(1, input), "contents",
                                      &kContentTypeCss, "utf-8", output.get()));
  ASSERT_TRUE(output->IsWritten());
  lru_cache()->Clear();
  HTTPValue stored;
  ResponseHeaders stored_headers;
  ASSERT_EQ(kNotFoundResult,
            HttpBlockingFind(output->HttpCacheKey(), http_cache(), &stored,
                             &stored_headers));

  StringAsyncFetch fetch(CreateRequestContext());
  ResponseHeaders served;
  fetch.set_response_headers(&served);
  EXPECT_TRUE(rewrite_driver()->FetchOutputResource(output, nullptr, &fetch));
  rewrite_driver()->WaitForCompletion();
  ASSERT_TRUE(fetch.done());
  EXPECT_TRUE(fetch.success());
  EXPECT_EQ("contents", fetch.buffer());
  EXPECT_FALSE(served.HasSizeRecord());
  EXPECT_FALSE(output->response_headers()->HasSizeRecord());

  ASSERT_EQ(kFoundResult, HttpBlockingFind(output->HttpCacheKey(), http_cache(),
                                           &stored, &stored_headers));
  ResponseHeaders::SizeRecord record;
  ASSERT_TRUE(stored_headers.GetSizeRecord(&record));
  EXPECT_EQ(4, record.original_size);   // " in "
  EXPECT_EQ(8, record.optimized_size);  // "contents"
  EXPECT_STREQ(RewriteOptions::kCssFilterId, record.filter_id);

  // The response was an optimized stylesheet and is counted as one.
  RewriteStats* stats = server_context()->rewrite_stats();
  EXPECT_EQ(4, stats->css_served_original_bytes()->Get());
  EXPECT_EQ(8, stats->css_served_optimized_bytes()->Get());
  EXPECT_EQ(0, stats->image_served_original_bytes()->Get());
}

// An optimized resource that was written but is no longer in the HTTP cache is
// served from the written copy and stored again.  The cache's internal stamp
// goes on the stored copy only, never on the response the client gets.
TEST_F(ServerContextTest, WrittenOutputServedOutsideTheCacheIsNotStamped) {
  GoogleString failure_reason;
  OutputResourcePtr output(rewrite_driver()->CreateOutputResourceWithPath(
      kUrlPrefix, RewriteOptions::kCssFilterId, "I.name", kRewrittenResource,
      &failure_reason));
  ASSERT_TRUE(output.get() != nullptr);
  ASSERT_TRUE(rewrite_driver()->Write(ResourceVector(), "contents",
                                      &kContentTypeCss, "utf-8", output.get()));
  ASSERT_TRUE(output->IsWritten());
  lru_cache()->Clear();

  StringAsyncFetch fetch(CreateRequestContext());
  ResponseHeaders served;
  fetch.set_response_headers(&served);
  EXPECT_TRUE(rewrite_driver()->FetchOutputResource(output, nullptr, &fetch));
  rewrite_driver()->WaitForCompletion();
  ASSERT_TRUE(fetch.done());
  EXPECT_TRUE(fetch.success());
  EXPECT_EQ("contents", fetch.buffer());
  EXPECT_FALSE(served.Has(HTTPValue::kClientEntryHeader));
  EXPECT_FALSE(output->response_headers()->Has(HTTPValue::kClientEntryHeader));

  HTTPValue stored;
  ResponseHeaders stored_headers;
  ASSERT_EQ(kFoundResult, HttpBlockingFind(output->HttpCacheKey(), http_cache(),
                                           &stored, &stored_headers));
  EXPECT_TRUE(stored.IsCurrentClientEntry());
  EXPECT_FALSE(stored_headers.Has(HTTPValue::kClientEntryHeader));
}

TEST_F(ServerContextTest, TestOutputInputUrl) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver()->AddFilters();

  GoogleString url =
      Encode("http://example.com/dir/123/", RewriteOptions::kJavascriptMinId,
             "0", "orig", "js");
  SetResponseWithDefaultHeaders("http://example.com/dir/123/orig",
                                kContentTypeJavascript, "foo() /*comment */;",
                                100);

  OutputResourcePtr output_resource(CreateOutputResourceForFetch(url));
  TestFetchOutputResource(output_resource, RewriteOptions::kJavascriptMinId,
                          true, "foo();");
}

// Test to make sure we do not let a crafted output resource URL to get us to
// fetch and host things from a non-lawyer permitted external host; which could
// lead to XSS vulnerabilities or a firewall bypass.
TEST_F(ServerContextTest, TestOutputInputUrlEvil) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver()->AddFilters();

  GoogleString url = MakeEvilUrl("example.com", "http://www.evil.com");
  SetResponseWithDefaultHeaders("http://www.evil.com/", kContentTypeJavascript,
                                "foo() /*comment */;", 100);

  OutputResourcePtr output_resource(CreateOutputResourceForFetch(url));
  TestFetchOutputResource(output_resource, RewriteOptions::kJavascriptMinId,
                          false, "");
}

TEST_F(ServerContextTest, TestOutputInputUrlBusy) {
  EXPECT_TRUE(options()->WriteableDomainLawyer()->AddOriginDomainMapping(
      "www.busy.com", "example.com", "", message_handler()));
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver()->AddFilters();

  GoogleString url = MakeEvilUrl("example.com", "http://www.busy.com");
  SetResponseWithDefaultHeaders("http://www.busy.com/", kContentTypeJavascript,
                                "foo() /*comment */;", 100);

  OutputResourcePtr output_resource(CreateOutputResourceForFetch(url));
  TestFetchOutputResource(output_resource, RewriteOptions::kJavascriptMinId,
                          false, "");
}

// Check that we can origin-map a domain referenced from an HTML file
// to 'localhost', but rewrite-map it to 'cdn.com'.  This was not working
// earlier because RewriteDriver::CreateInputResource was mapping to the
// rewrite domain, preventing us from finding the origin-mapping when
// fetching the URL.
TEST_F(ServerContextTest, TestMapRewriteAndOrigin) {
  ASSERT_TRUE(options()->WriteableDomainLawyer()->AddOriginDomainMapping(
      "localhost", kTestDomain, "", message_handler()));
  EXPECT_TRUE(options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      "cdn.com", kTestDomain, message_handler()));

  ResourcePtr input(
      CreateResource(StrCat(kTestDomain, "index.html"), "style.css"));
  ASSERT_TRUE(input.get() != nullptr);
  EXPECT_EQ(StrCat(kTestDomain, "style.css"), input->url());

  // The absolute input URL is in test.com, but we will only be
  // able to serve it from localhost, per the origin mapping above.
  static const char kStyleContent[] = "style content";
  const int kOriginTtlSec = 300;
  SetResponseWithDefaultHeaders("http://localhost/style.css", kContentTypeCss,
                                kStyleContent, kOriginTtlSec);
  EXPECT_TRUE(ReadIfCached(input));

  // When we rewrite the resource as an ouptut, it will show up in the
  // CDN per the rewrite mapping.
  GoogleString failure_reason;
  OutputResourcePtr output(rewrite_driver()->CreateOutputResourceFromResource(
      RewriteOptions::kCacheExtenderId, rewrite_driver()->default_encoder(),
      nullptr, input, kRewrittenResource, &failure_reason));
  ASSERT_TRUE(output.get() != nullptr);
  EXPECT_EQ("", failure_reason);

  // We need to 'Write' an output resource before we can determine its
  // URL.
  rewrite_driver()->Write(ResourceVector(), StringPiece(kStyleContent),
                          &kContentTypeCss, StringPiece(), output.get());
  EXPECT_EQ(Encode("http://cdn.com/", "ce", "0", "style.css", "css"),
            output->url());
}

class MockRewriteFilter : public RewriteFilter {
 public:
  explicit MockRewriteFilter(RewriteDriver* driver) : RewriteFilter(driver) {}
  ~MockRewriteFilter() override {}
  const char* id() const override { return "mk"; }
  const char* Name() const override { return "mock_filter"; }
  void StartDocumentImpl() override {}
  void StartElementImpl(HtmlElement* element) override {}
  void EndElementImpl(HtmlElement* element) override {}

 private:
  MockRewriteFilter(const MockRewriteFilter&) = delete;
  MockRewriteFilter& operator=(const MockRewriteFilter&) = delete;
};

class CreateMockRewriterCallback
    : public TestRewriteDriverFactory::CreateRewriterCallback {
 public:
  CreateMockRewriterCallback() {}
  ~CreateMockRewriterCallback() override {}
  RewriteFilter* Done(RewriteDriver* driver) override {
    return new MockRewriteFilter(driver);
  }

 private:
  CreateMockRewriterCallback(const CreateMockRewriterCallback&) = delete;
  CreateMockRewriterCallback& operator=(const CreateMockRewriterCallback&) = delete;
};

class MockPlatformConfigCallback
    : public TestRewriteDriverFactory::PlatformSpecificConfigurationCallback {
 public:
  explicit MockPlatformConfigCallback(RewriteDriver** result_ptr)
      : result_ptr_(result_ptr) {}

  void Done(RewriteDriver* driver) override { *result_ptr_ = driver; }

 private:
  RewriteDriver** result_ptr_;
  MockPlatformConfigCallback(const MockPlatformConfigCallback&) = delete;
  MockPlatformConfigCallback& operator=(const MockPlatformConfigCallback&) = delete;
};

// Tests that platform-specific configuration hook runs for various
// factory methods.
TEST_F(ServerContextTest, TestPlatformSpecificConfiguration) {
  RewriteDriver* rec_normal_driver = nullptr;
  RewriteDriver* rec_custom_driver = nullptr;

  MockPlatformConfigCallback normal_callback(&rec_normal_driver);
  MockPlatformConfigCallback custom_callback(&rec_custom_driver);

  factory()->AddPlatformSpecificConfigurationCallback(&normal_callback);
  RewriteDriver* normal_driver = server_context()->NewRewriteDriver(
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  EXPECT_EQ(normal_driver, rec_normal_driver);
  factory()->ClearPlatformSpecificConfigurationCallback();
  normal_driver->Cleanup();

  factory()->AddPlatformSpecificConfigurationCallback(&custom_callback);
  RewriteDriver* custom_driver = server_context()->NewCustomRewriteDriver(
      new RewriteOptions(factory()->thread_system()),
      RequestContext::NewTestRequestContext(server_context()->thread_system()));
  EXPECT_EQ(custom_driver, rec_custom_driver);
  custom_driver->Cleanup();
}

// Tests that platform-specific rewriters are used for decoding fetches.
TEST_F(ServerContextTest, TestPlatformSpecificRewritersDecoding) {
  GoogleString url =
      Encode("http://example.com/dir/123/", "mk", "0", "orig", "js");
  GoogleUrl gurl(url);
  RewriteFilter* dummy;

  // Without the mock rewriter enabled, this URL should not be decoded.
  OutputResourcePtr bad_output(
      decoding_driver()->DecodeOutputResource(gurl, &dummy));
  ASSERT_TRUE(bad_output.get() == nullptr);

  // With the mock rewriter enabled, this URL should be decoded.
  CreateMockRewriterCallback callback;
  factory()->AddCreateRewriterCallback(&callback);
  factory()->set_add_platform_specific_decoding_passes(true);
  factory()->RebuildDecodingDriverForTests(server_context());
  // TODO(sligocki): Do we still want to expose decoding_driver() for
  // platform-specific rewriters? Or should we just use IsPagespeedResource()
  // in these tests?
  OutputResourcePtr good_output(
      decoding_driver()->DecodeOutputResource(gurl, &dummy));
  ASSERT_TRUE(good_output.get() != nullptr);
  EXPECT_EQ(url, good_output->url());
}

// Tests that platform-specific rewriters are used for decoding fetches even
// if they are only added in AddPlatformSpecificRewritePasses, not
// AddPlatformSpecificDecodingPasses.  Required for backwards compatibility.
TEST_F(ServerContextTest, TestPlatformSpecificRewritersImplicitDecoding) {
  GoogleString url =
      Encode("http://example.com/dir/123/", "mk", "0", "orig", "js");
  GoogleUrl gurl(url);
  RewriteFilter* dummy;

  // The URL should be decoded even if AddPlatformSpecificDecodingPasses is
  // suppressed.
  CreateMockRewriterCallback callback;
  factory()->AddCreateRewriterCallback(&callback);
  factory()->set_add_platform_specific_decoding_passes(false);
  factory()->RebuildDecodingDriverForTests(server_context());
  OutputResourcePtr good_output(
      decoding_driver()->DecodeOutputResource(gurl, &dummy));
  ASSERT_TRUE(good_output.get() != nullptr);
  EXPECT_EQ(url, good_output->url());
}

// DecodeOutputResource should drop query
TEST_F(ServerContextTest, TestOutputResourceFetchQuery) {
  GoogleString url =
      Encode("http://example.com/dir/123/", "jm", "0", "orig", "js");
  RewriteFilter* dummy;
  GoogleUrl gurl(StrCat(url, "?query"));
  OutputResourcePtr output_resource(
      rewrite_driver()->DecodeOutputResource(gurl, &dummy));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ(url, output_resource->url());
}

// Input resources and corresponding output resources should keep queries
TEST_F(ServerContextTest, TestInputResourceQuery) {
  const char kUrl[] = "test?param";
  ResourcePtr resource(CreateResource(kResourceUrlBase, kUrl));
  ASSERT_TRUE(resource.get() != nullptr);
  EXPECT_EQ(StrCat(GoogleString(kResourceUrlBase), "/", kUrl), resource->url());
  GoogleString failure_reason;
  OutputResourcePtr output(rewrite_driver()->CreateOutputResourceFromResource(
      "sf", rewrite_driver()->default_encoder(), nullptr, resource,
      kRewrittenResource, &failure_reason));
  ASSERT_TRUE(output.get() != nullptr);
  EXPECT_EQ("", failure_reason);

  GoogleString included_name;
  EXPECT_TRUE(UrlEscaper::DecodeFromUrlSegment(output->name(), &included_name));
  EXPECT_EQ(GoogleString(kUrl), included_name);
}

TEST_F(ServerContextTest, TestRemember404) {
  // Make sure our resources remember that a page 404'd, for limited time.
  http_cache()->set_failure_caching_ttl_sec(kFetchStatusUncacheableError,
                                            10000);
  http_cache()->set_failure_caching_ttl_sec(kFetchStatus4xxError, 100);

  ResponseHeaders not_found;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &not_found);
  not_found.SetStatusAndReason(HttpStatus::kNotFound);
  SetFetchResponse("http://example.com/404", not_found, "");

  ResourcePtr resource(
      CreateInputResourceAndReadIfCached("http://example.com/404"));
  EXPECT_EQ(nullptr, resource.get());

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(
      HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatus4xxError),
      HttpBlockingFind("http://example.com/404", http_cache(), &value_out,
                       &headers_out));
  AdvanceTimeMs(150 * Timer::kSecondMs);

  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind("http://example.com/404", http_cache(), &value_out,
                             &headers_out));
}

TEST_F(ServerContextTest, TestRememberDropped) {
  // Fake resource being dropped by adding the appropriate header to the
  // resource proper.
  ResponseHeaders not_found;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &not_found);
  not_found.SetStatusAndReason(HttpStatus::kNotFound);
  not_found.Add(HttpAttributes::kXPsaLoadShed, "1");
  SetFetchResponse("http://example.com/404", not_found, "");

  ResourcePtr resource(
      CreateInputResourceAndReadIfCached("http://example.com/404"));
  EXPECT_EQ(nullptr, resource.get());

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(
      HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusDropped),
      HttpBlockingFind("http://example.com/404", http_cache(), &value_out,
                       &headers_out));

  AdvanceTimeMs(11 * Timer::kSecondMs);
  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind("http://example.com/404", http_cache(), &value_out,
                             &headers_out));
}

TEST_F(ServerContextTest, TestNonCacheable) {
  const char kContents[] = "ok";

  // Make sure that when we get non-cacheable resources
  // we mark the fetch as not cacheable in the cache.
  ResponseHeaders no_cache;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &no_cache);
  no_cache.Replace(HttpAttributes::kCacheControl, "no-cache");
  no_cache.ComputeCaching();
  SetFetchResponse("http://example.com/", no_cache, kContents);

  ResourcePtr resource(CreateResource("http://example.com/", "/"));
  ASSERT_TRUE(resource.get() != nullptr);

  VerifyContentsCallback callback(resource, kContents);
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback);
  callback.AssertCalled();

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure,
                                  kFetchStatusUncacheable200),
            HttpBlockingFind("http://example.com/", http_cache(), &value_out,
                             &headers_out));
}

TEST_F(ServerContextTest, TestNonCacheableReadResultPolicy) {
  // Make sure we report the success/failure for non-cacheable resources
  // depending on the policy. (TestNonCacheable also covers the value).

  ResponseHeaders no_cache;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &no_cache);
  no_cache.Replace(HttpAttributes::kCacheControl, "no-cache");
  no_cache.ComputeCaching();
  SetFetchResponse("http://example.com/", no_cache, "stuff");

  ResourcePtr resource1(CreateResource("http://example.com/", "/"));
  ASSERT_TRUE(resource1.get() != nullptr);
  MockResourceCallback callback1(resource1, factory()->thread_system());
  resource1->LoadAsync(Resource::kReportFailureIfNotCacheable,
                       rewrite_driver()->request_context(), &callback1);
  EXPECT_TRUE(callback1.done());
  EXPECT_FALSE(callback1.success());

  ResourcePtr resource2(CreateResource("http://example.com/", "/"));
  ASSERT_TRUE(resource2.get() != nullptr);
  MockResourceCallback callback2(resource2, factory()->thread_system());
  resource2->LoadAsync(Resource::kLoadEvenIfNotCacheable,
                       rewrite_driver()->request_context(), &callback2);
  EXPECT_TRUE(callback2.done());
  EXPECT_TRUE(callback2.success());
}

TEST_F(ServerContextTest, TestRememberEmpty) {
  // Make sure our resources remember that a page is empty, for limited time.
  http_cache()->set_failure_caching_ttl_sec(kFetchStatusEmpty, 100);

  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &headers);
  headers.SetStatusAndReason(HttpStatus::kOK);
  static const char kUrl[] = "http://example.com/empty.html";
  SetFetchResponse(kUrl, headers, "");

  ResourcePtr resource(CreateInputResourceAndReadIfCached(kUrl));
  EXPECT_EQ(nullptr, resource.get());

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusEmpty),
            HttpBlockingFind(kUrl, http_cache(), &value_out, &headers_out));

  AdvanceTimeMs(150 * Timer::kSecondMs);
  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind(kUrl, http_cache(), &value_out, &headers_out));
}

TEST_F(ServerContextTest, TestNotRememberEmptyRedirect) {
  // Parallel to TestRememberEmpty for empty 301 redirect.
  http_cache()->set_failure_caching_ttl_sec(kFetchStatusEmpty, 100);

  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &headers);
  headers.SetStatusAndReason(HttpStatus::kMovedPermanently);
  headers.Add(HttpAttributes::kLocation, "http://example.com/destination.html");
  static const char kUrl[] = "http://example.com/redirect.html";
  SetFetchResponse(kUrl, headers, "");

  ResourcePtr resource(CreateInputResourceAndReadIfCached(kUrl));
  EXPECT_EQ(nullptr, resource.get());

  HTTPValue value_out;
  ResponseHeaders headers_out;
  // Currently we are remembering 301 as not cacheable, but in the future if
  // that changes the important thing here is that we don't remember non-200
  // as empty (and thus fail to use them.
  EXPECT_NE(HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusEmpty),
            HttpBlockingFind(kUrl, http_cache(), &value_out, &headers_out));

  AdvanceTimeMs(150 * Timer::kSecondMs);
  EXPECT_NE(HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusEmpty),
            HttpBlockingFind(kUrl, http_cache(), &value_out, &headers_out));
}

TEST_F(ServerContextTest, TestVaryOption) {
  // Make sure that when we get non-cacheable resources
  // we mark the fetch as not-cacheable in the cache.
  options()->set_respect_vary(true);
  ResponseHeaders no_cache;
  const char kContents[] = "ok";
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &no_cache);
  no_cache.Add(HttpAttributes::kVary, HttpAttributes::kAcceptEncoding);
  no_cache.Add(HttpAttributes::kVary, HttpAttributes::kUserAgent);
  no_cache.ComputeCaching();
  SetFetchResponse("http://example.com/", no_cache, kContents);

  ResourcePtr resource(CreateResource("http://example.com/", "/"));
  ASSERT_TRUE(resource.get() != nullptr);

  VerifyContentsCallback callback(resource, kContents);
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback);
  callback.AssertCalled();
  EXPECT_FALSE(resource->IsValidAndCacheable());

  HTTPValue valueOut;
  ResponseHeaders headersOut;
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure,
                                  kFetchStatusUncacheable200),
            HttpBlockingFind("http://example.com/", http_cache(), &valueOut,
                             &headersOut));
}

TEST_F(ServerContextTest, TestOutlined) {
  // Outliner resources should not produce extra cache traffic
  // due to rname/ entries we can't use anyway.
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
  GoogleString failure_reason;
  OutputResourcePtr output_resource(
      rewrite_driver()->CreateOutputResourceWithPath(
          kUrlPrefix, CssOutlineFilter::kFilterId, "_", kOutlinedResource,
          &failure_reason));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ("", failure_reason);
  EXPECT_EQ(nullptr, output_resource->cached_result());
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());

  rewrite_driver()->Write(ResourceVector(), "foo", &kContentTypeCss,
                          StringPiece(), output_resource.get());
  EXPECT_EQ(nullptr, output_resource->cached_result());
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(1, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());

  // Now try fetching again. It should not get a cached_result either.
  output_resource.reset(rewrite_driver()->CreateOutputResourceWithPath(
      kUrlPrefix, CssOutlineFilter::kFilterId, "_", kOutlinedResource,
      &failure_reason));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ("", failure_reason);
  EXPECT_EQ(nullptr, output_resource->cached_result());
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(1, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
}

TEST_F(ServerContextTest, TestOnTheFly) {
  // Test to make sure that an on-fly insert does not insert the data,
  // just the rname/

  // For derived resources we can and should use the rewrite
  // summary/metadata cache
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
  GoogleString failure_reason;
  OutputResourcePtr output_resource(
      rewrite_driver()->CreateOutputResourceWithPath(
          kUrlPrefix, RewriteOptions::kCssFilterId, "_", kOnTheFlyResource,
          &failure_reason));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ("", failure_reason);
  EXPECT_EQ(nullptr, output_resource->cached_result());
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());

  rewrite_driver()->Write(ResourceVector(), "foo", &kContentTypeCss,
                          StringPiece(), output_resource.get());
  EXPECT_TRUE(output_resource->cached_result() != nullptr);
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
}

TEST_F(ServerContextTest, TestNotGenerated) {
  // For derived resources we can and should use the rewrite
  // summary/metadata cache
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
  GoogleString failure_reason;
  OutputResourcePtr output_resource(
      rewrite_driver()->CreateOutputResourceWithPath(
          kUrlPrefix, RewriteOptions::kCssFilterId, "_", kRewrittenResource,
          &failure_reason));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ("", failure_reason);
  EXPECT_EQ(nullptr, output_resource->cached_result());
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());

  rewrite_driver()->Write(ResourceVector(), "foo", &kContentTypeCss,
                          StringPiece(), output_resource.get());
  EXPECT_TRUE(output_resource->cached_result() != nullptr);
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(1, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
}

TEST_F(ServerContextTest, TestHandleBeaconNoLoadParam) {
  EXPECT_FALSE(server_context()->HandleBeacon(
      "", UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeaconInvalidLoadParam) {
  EXPECT_FALSE(server_context()->HandleBeacon(
      "ets=asd", UserAgentMatcherTestBase::kChromeUserAgent,
      CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeaconNoUrl) {
  EXPECT_FALSE(server_context()->HandleBeacon(
      "ets=load:34", UserAgentMatcherTestBase::kChromeUserAgent,
      CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeaconInvalidUrl) {
  EXPECT_FALSE(server_context()->HandleBeacon(
      "url=%2f%2finvalidurl&ets=load:34",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeaconRejectedValueEscapedInLog) {
  // A rejected beacon is quoted in a warning.  Control characters from the
  // client are escaped, so each warning stays one message line.
  EXPECT_FALSE(server_context()->HandleBeacon(
      "url=not-a-url%0Asecond&ets=load:34",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_FALSE(server_context()->HandleBeacon(
      "ets=load:34\nsecond", UserAgentMatcherTestBase::kChromeUserAgent,
      CreateRequestContext()));

  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_NE(
      GoogleString::npos,
      messages.find("Invalid URL parameter in beacon: not-a-url\\nsecond"))
      << messages;
  EXPECT_NE(
      GoogleString::npos,
      messages.find("Missing URL parameter in beacon: ets=load:34\\nsecond"))
      << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("\nWsecond")) << messages;
}

TEST_F(ServerContextTest, TestHandleBeaconMissingValue) {
  EXPECT_FALSE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeacon) {
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:34",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
}

TEST_F(ServerContextTest, TestHandleBeaconOverflowFlag) {
  // A beacon carrying of=1 reports that the client truncated its payload;
  // the loss is counted so it is observable server-side.
  Variable* overflow_count =
      server_context()->rewrite_stats()->beacon_overflow_count();
  EXPECT_EQ(0, overflow_count->Get());
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:34&of=1",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(1, overflow_count->Get());
  // Anything other than "1" doesn't count.
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:34&of=0",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(1, overflow_count->Get());
}

TEST_F(ServerContextTest, TestHandleBeaconCwvParams) {
  // Each Core Web Vitals param lands in its own histogram.  CLS arrives in
  // fixed-point milli-units.  (SimpleStats histograms only record counts,
  // so values themselves cannot be asserted here.)
  RewriteStats* stats = server_context()->rewrite_stats();
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html"
      "&lcp=1234&cls=100&inp=250&c_ttfb=90",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(1, stats->beacon_lcp_ms_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_cls_milli_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_inp_ms_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_ttfb_ms_histogram()->Count());
}

TEST_F(ServerContextTest, TestHandleBeaconCwvAndLegacyCoexist) {
  RewriteStats* stats = server_context()->rewrite_stats();
  // An old-JS GET beacon (full legacy grammar, including params the new
  // client no longer sends) is still accepted and feeds the legacy stats.
  // Its ttfb param carried a different semantic (responseStart -
  // requestStart) and must NOT feed the new TTFB histogram, which only
  // accepts the new c_ttfb param.
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:34&rload=30"
      "&nav=5&dns=2&connect=3&req_start=10&ttfb=12&dwld=8&dom_c=20&nt=0"
      "&fp=25&ifr=0&dpr=2",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(1, stats->page_load_count()->Get());
  EXPECT_EQ(34, stats->total_page_load_ms()->Get());
  EXPECT_EQ(0, stats->beacon_ttfb_ms_histogram()->Count());
  EXPECT_EQ(0, stats->beacon_lcp_ms_histogram()->Count());
  EXPECT_EQ(0, stats->beacon_cls_milli_histogram()->Count());
  EXPECT_EQ(0, stats->beacon_inp_ms_histogram()->Count());

  // A combined new-style beacon feeds both the legacy stats and the CWV
  // histograms.
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html&ets=load:56"
      "&lcp=800&cls=0&inp=40&c_ttfb=70",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(2, stats->page_load_count()->Get());
  EXPECT_EQ(34 + 56, stats->total_page_load_ms()->Get());
  EXPECT_EQ(1, stats->beacon_lcp_ms_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_cls_milli_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_inp_ms_histogram()->Count());
  EXPECT_EQ(1, stats->beacon_ttfb_ms_histogram()->Count());
}

TEST_F(ServerContextTest, TestHandleBeaconCwvInvalidValues) {
  // Malformed, negative, or absurdly large values are dropped per-param
  // without failing the beacon.
  RewriteStats* stats = server_context()->rewrite_stats();
  EXPECT_TRUE(server_context()->HandleBeacon(
      "url=http%3A%2F%2Flocalhost%3A8080%2Findex.html"
      "&lcp=abc&cls=-5&inp=999999999&c_ttfb=15",
      UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  EXPECT_EQ(0, stats->beacon_lcp_ms_histogram()->Count());
  EXPECT_EQ(0, stats->beacon_cls_milli_histogram()->Count());
  EXPECT_EQ(0, stats->beacon_inp_ms_histogram()->Count());
  // A valid param in the same beacon is still recorded.
  EXPECT_EQ(1, stats->beacon_ttfb_ms_histogram()->Count());
}

class BeaconTest : public ServerContextTest {
 protected:
  BeaconTest() : property_cache_(nullptr) {}
  ~BeaconTest() override {}

  void SetUp() override {
    ServerContextTest::SetUp();

    property_cache_ = server_context()->page_property_cache();
    property_cache_->set_enabled(true);
    SetupBeaconCohorts(property_cache_);
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChromeUserAgent);
    AddRequestAttribute("Sec-Fetch-Dest", "document");
    server_context()->set_critical_images_finder(new BeaconCriticalImagesFinder(
        server_context()->image_beacon_cohorts(), factory()->nonce_generator(),
        statistics()));
    server_context()->set_critical_selector_finder(
        new BeaconCriticalSelectorFinder(server_context()->css_beacon_cohorts(),
                                         factory()->nonce_generator(),
                                         statistics()));
    ResetDriver();
    candidates_.insert("#foo");
    candidates_.insert(".bar");
    candidates_.insert("img");
  }

  void ResetDriver() {
    rewrite_driver()->Clear();
    SetDriverRequestHeaders();
  }

  MockPropertyPage* MockPageForUA(StringPiece user_agent) {
    UserAgentMatcher::DeviceType device_type =
        server_context()->user_agent_matcher()->GetDeviceTypeForUA(user_agent);
    MockPropertyPage* page = NewMockPage(kUrlPrefix, kOptionsHash, device_type);
    property_cache_->Read(page);
    return page;
  }

  void InsertCssBeacon(StringPiece user_agent) {
    // Simulate effects on pcache of CSS beacon insertion.
    rewrite_driver()->set_property_page(MockPageForUA(user_agent));
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs);
    last_beacon_metadata_ =
        server_context()->critical_selector_finder()->PrepareForBeaconInsertion(
            candidates_, rewrite_driver());
    ASSERT_EQ(kBeaconWithNonce, last_beacon_metadata_.status);
    ASSERT_FALSE(last_beacon_metadata_.nonce.empty());
  }

  void InsertImageBeacon(StringPiece user_agent) {
    // Simulate effects on pcache of image beacon insertion.
    rewrite_driver()->set_property_page(MockPageForUA(user_agent));
    // Some of the critical image tests send enough beacons with the same set of
    // images that we can go into low frequency beaconing mode, so advance time
    // by the low frequency rebeacon interval.
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs *
        kLowFreqBeaconMult);
    last_beacon_metadata_ =
        server_context()->critical_images_finder()->PrepareForBeaconInsertion(
            rewrite_driver());
    ASSERT_EQ(kBeaconWithNonce, last_beacon_metadata_.status);
    ASSERT_FALSE(last_beacon_metadata_.nonce.empty());
    // Register the page's images, as CriticalImagesBeaconFilter does at the end
    // of an instrumented document.
    server_context()
        ->critical_images_finder()
        ->UpdateCandidateImagesForBeaconing(
            candidate_image_hashes_, rewrite_driver(), true /* beaconing */);
  }

  // Send a beacon through ServerContext::HandleBeacon and verify that the
  // property cache entries for critical images, critical selectors and rendered
  // dimensions of images were updated correctly.
  void TestBeacon(const StringSet* critical_image_hashes,
                  const StringSet* critical_css_selectors,
                  const GoogleString* rendered_images_json_map,
                  StringPiece user_agent) {
    ASSERT_EQ(kBeaconWithNonce, last_beacon_metadata_.status)
        << "Remember to insert a beacon!";
    // Setup the beacon_url and pass to HandleBeacon.
    GoogleString beacon_url = StrCat(
        "url=http%3A%2F%2Fwww.example.com"
        "&oh=",
        kOptionsHash, "&n=", last_beacon_metadata_.nonce);
    if (critical_image_hashes != nullptr) {
      StrAppend(&beacon_url, "&ci=");
      AppendJoinCollection(&beacon_url, *critical_image_hashes, ",");
    }
    if (critical_css_selectors != nullptr) {
      StrAppend(&beacon_url, "&cs=");
      AppendJoinCollection(&beacon_url, *critical_css_selectors, ",");
    }
    if (rendered_images_json_map != nullptr) {
      StrAppend(&beacon_url, "&rd=", *rendered_images_json_map);
    }
    EXPECT_TRUE(server_context()->HandleBeacon(beacon_url, user_agent,
                                               CreateRequestContext()));

    // Read the property cache value for critical images, and verify that it has
    // the expected value.
    ResetDriver();
    std::unique_ptr<MockPropertyPage> page(MockPageForUA(user_agent));
    rewrite_driver()->set_property_page(page.release());
    if (critical_image_hashes != nullptr) {
      critical_html_images_ =
          server_context()->critical_images_finder()->GetHtmlCriticalImages(
              rewrite_driver());
    }
    if (critical_css_selectors != nullptr) {
      critical_css_selectors_ =
          server_context()->critical_selector_finder()->GetCriticalSelectors(
              rewrite_driver());
    }

    if (rendered_images_json_map != nullptr) {
      rendered_images_.reset(
          server_context()
              ->critical_images_finder()
              ->ExtractRenderedImageDimensionsFromCache(rewrite_driver()));
    }
  }

  PropertyCache* property_cache_;
  // These fields hold data deserialized from the pcache after TestBeacon.
  StringSet critical_html_images_;
  StringSet critical_css_selectors_;
  // This field holds the data deserialized from pcache after a BeaconTest call.
  std::unique_ptr<RenderedImages> rendered_images_;
  // This field holds candidate critical css selectors.
  StringSet candidates_;
  // This field holds the hashes of the images on the page.
  StringSet candidate_image_hashes_;
  BeaconMetadata last_beacon_metadata_;
};

TEST_F(BeaconTest, BasicPcacheSetup) {
  const PropertyCache::Cohort* cohort =
      property_cache_->GetCohort(RewriteDriver::kBeaconImagesCohort);
  UserAgentMatcher::DeviceType device_type =
      server_context()->user_agent_matcher()->GetDeviceTypeForUA(
          UserAgentMatcherTestBase::kChromeUserAgent);
  std::unique_ptr<MockPropertyPage> page(
      NewMockPage(kUrlPrefix, kOptionsHash, device_type));
  property_cache_->Read(page.get());
  PropertyValue* property = page->GetProperty(cohort, "critical_images");
  EXPECT_FALSE(property->has_value());
}

TEST_F(BeaconTest, HandleBeaconRenderedDimensionsofImages) {
  GoogleString img1 = "http://www.example.com/img1.png";
  GoogleString hash1 = IntegerToString(
      HashString<CasePreserve, unsigned>(img1.c_str(), img1.size()));
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  RenderedImages rendered_images;
  RenderedImages_Image* images = rendered_images.add_image();
  images->set_src(hash1);
  images->set_rendered_width(40);
  images->set_rendered_height(50);
  GoogleString json_map_rendered_dimensions = StrCat(
      "{\"", hash1, "\":{\"rw\":40,", "\"rh\":50,\"ow\":160,\"oh\":200}}");
  candidate_image_hashes_.insert(hash1);
  InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  TestBeacon(nullptr, nullptr, &json_map_rendered_dimensions,
             UserAgentMatcherTestBase::kChromeUserAgent);
  ASSERT_FALSE(rendered_images_.get() == nullptr);
  EXPECT_EQ(1, rendered_images_->image_size());
  EXPECT_STREQ(hash1, rendered_images_->image(0).src());
  EXPECT_EQ(40, rendered_images_->image(0).rendered_width());
  EXPECT_EQ(50, rendered_images_->image(0).rendered_height());
}

TEST_F(BeaconTest, HandleBeaconCritImages) {
  GoogleString img1 = "http://www.example.com/img1.png";
  GoogleString img2 = "http://www.example.com/img2.png";
  GoogleString hash1 = IntegerToString(
      HashString<CasePreserve, unsigned>(img1.c_str(), img1.size()));
  GoogleString hash2 = IntegerToString(
      HashString<CasePreserve, unsigned>(img2.c_str(), img2.size()));

  candidate_image_hashes_.insert(hash1);
  candidate_image_hashes_.insert(hash2);
  StringSet critical_image_hashes;
  critical_image_hashes.insert(hash1);
  InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  TestBeacon(&critical_image_hashes, nullptr, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ(hash1, JoinCollection(critical_html_images_, ","));

  // Beacon both images as critical.  Since we require 80% support, img2 won't
  // show as critical until we've beaconed four times.  It doesn't require five
  // beacon results because we weight recent beacon values more heavily and
  // beacon support decays over time.
  critical_image_hashes.insert(hash2);
  for (int i = 0; i < 3; ++i) {
    InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
    TestBeacon(&critical_image_hashes, nullptr, nullptr,
               UserAgentMatcherTestBase::kChromeUserAgent);
    EXPECT_STREQ(hash1, JoinCollection(critical_html_images_, ","));
  }
  GoogleString expected = StrCat(hash1, ",", hash2);
  InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  TestBeacon(&critical_image_hashes, nullptr, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ(expected, JoinCollection(critical_html_images_, ","));

  // Test with a different user agent, providing support only for img1.
  critical_image_hashes.clear();
  critical_image_hashes.insert(hash1);
  InsertImageBeacon(UserAgentMatcherTestBase::kIPhoneUserAgent);
  TestBeacon(&critical_image_hashes, nullptr, nullptr,
             UserAgentMatcherTestBase::kIPhoneUserAgent);
  EXPECT_STREQ(hash1, JoinCollection(critical_html_images_, ","));

  // Beacon once more with the original user agent and with only img1; img2
  // loses 80% support again.
  InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  TestBeacon(&critical_image_hashes, nullptr, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ(hash1, JoinCollection(critical_html_images_, ","));
}

// A beacon only counts for the images the page was instrumented with.
TEST_F(BeaconTest, HandleBeaconKeepsOnlyPageImages) {
  GoogleString img1 = "http://www.example.com/img1.png";
  GoogleString hash1 = IntegerToString(
      HashString<CasePreserve, unsigned>(img1.c_str(), img1.size()));
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  candidate_image_hashes_.insert(hash1);
  StringSet critical_image_hashes;
  critical_image_hashes.insert(hash1);
  critical_image_hashes.insert("12345");
  GoogleString json_map_rendered_dimensions =
      StrCat("{\"", hash1, "\":{\"rw\":40,\"rh\":50,\"ow\":160,\"oh\":200},",
             "\"12345\":{\"rw\":40,\"rh\":50,\"ow\":160,\"oh\":200}}");
  InsertImageBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  TestBeacon(&critical_image_hashes, nullptr, &json_map_rendered_dimensions,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ(hash1, JoinCollection(critical_html_images_, ","));
  ASSERT_FALSE(rendered_images_.get() == nullptr);
  ASSERT_EQ(1, rendered_images_->image_size());
  EXPECT_STREQ(hash1, rendered_images_->image(0).src());
}

TEST_F(BeaconTest, HandleBeaconCriticalCss) {
  InsertCssBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  StringSet critical_css_selector;
  critical_css_selector.insert("%23foo");
  critical_css_selector.insert(".bar");
  critical_css_selector.insert("%23noncandidate");
  TestBeacon(nullptr, &critical_css_selector, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ("#foo,.bar", JoinCollection(critical_css_selectors_, ","));

  // Send another beacon response, and make sure we are storing a history of
  // responses.
  InsertCssBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  critical_css_selector.clear();
  critical_css_selector.insert(".bar");
  critical_css_selector.insert("img");
  critical_css_selector.insert("%23noncandidate");
  TestBeacon(nullptr, &critical_css_selector, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ("#foo,.bar,img", JoinCollection(critical_css_selectors_, ","));
}

TEST_F(BeaconTest, EmptyCriticalCss) {
  InsertCssBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  StringSet empty_critical_selectors;
  TestBeacon(nullptr, &empty_critical_selectors, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_TRUE(critical_css_selectors_.empty());
}

// The browser marks a report it had to cut short with of=1. Such a report
// reaches the stored data as "not current": the selectors it names are not
// counted, and what was known before stays.
TEST_F(BeaconTest, ATruncatedCriticalCssReportIsNotCurrent) {
  CriticalSelectorFinder* finder = server_context()->critical_selector_finder();
  InsertCssBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  StringSet critical_css_selector;
  critical_css_selector.insert(".bar");
  TestBeacon(nullptr, &critical_css_selector, nullptr,
             UserAgentMatcherTestBase::kChromeUserAgent);
  EXPECT_STREQ(".bar", JoinCollection(critical_css_selectors_, ","));
  EXPECT_TRUE(finder->HasCurrentBeaconData(rewrite_driver()));

  InsertCssBeacon(UserAgentMatcherTestBase::kChromeUserAgent);
  GoogleString beacon_url =
      StrCat("url=http%3A%2F%2Fwww.example.com&oh=", kOptionsHash,
             "&n=", last_beacon_metadata_.nonce, "&cs=img&of=1");
  EXPECT_TRUE(server_context()->HandleBeacon(
      beacon_url, UserAgentMatcherTestBase::kChromeUserAgent,
      CreateRequestContext()));

  ResetDriver();
  rewrite_driver()->set_property_page(
      MockPageForUA(UserAgentMatcherTestBase::kChromeUserAgent));
  EXPECT_STREQ(".bar",
               JoinCollection(finder->GetCriticalSelectors(rewrite_driver()),
                              ","));
  EXPECT_FALSE(finder->HasCurrentBeaconData(rewrite_driver()));
}

// The tests below have a report arrive while a page view is under way: the
// view has read the property cache, and writes to it later.
class ConcurrentBeaconTest : public BeaconTest {
 protected:
  // Starts a view of the page that will be asked, and has it read its data.
  void StartView() {
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs);
    Read();
  }

  void Read() {
    ResetDriver();
    rewrite_driver()->set_property_page(
        MockPageForUA(UserAgentMatcherTestBase::kChromeUserAgent));
    selectors()->GetCriticalSelectors(rewrite_driver());
    images()->GetHtmlCriticalImages(rewrite_driver());
  }

  GoogleString AskForCss() {
    return selectors()
        ->PrepareForBeaconInsertion(candidates_, rewrite_driver())
        .nonce;
  }

  void Report(const GoogleString& nonce, StringPiece params) {
    EXPECT_TRUE(server_context()->HandleBeacon(
        StrCat("url=http%3A%2F%2Fwww.example.com&oh=", kOptionsHash,
               "&n=", nonce, params),
        UserAgentMatcherTestBase::kChromeUserAgent, CreateRequestContext()));
  }

  GoogleString StoredSelectors() {
    Read();
    return JoinCollection(selectors()->GetCriticalSelectors(rewrite_driver()),
                          ",");
  }

  CriticalSelectorFinder* selectors() {
    return server_context()->critical_selector_finder();
  }
  CriticalImagesFinder* images() {
    return server_context()->critical_images_finder();
  }
};

TEST_F(ConcurrentBeaconTest, APageViewKeepsAReportThatArrivesMeanwhile) {
  StartView();
  const GoogleString nonce = AskForCss();
  StartView();
  Report(nonce, "&cs=%23foo");
  EXPECT_FALSE(AskForCss().empty());
  EXPECT_STREQ("#foo", StoredSelectors());
  EXPECT_TRUE(selectors()->HasCurrentBeaconData(rewrite_driver()));
}

TEST_F(ConcurrentBeaconTest, APageViewKeepsACutShortReport) {
  StartView();
  Report(AskForCss(), "&cs=%23foo");
  StartView();
  const GoogleString nonce = AskForCss();
  StartView();
  Report(nonce, "&cs=img&of=1");
  EXPECT_FALSE(AskForCss().empty());
  EXPECT_STREQ("#foo", StoredSelectors());
  EXPECT_FALSE(selectors()->HasCurrentBeaconData(rewrite_driver()));
}

TEST_F(ConcurrentBeaconTest, TheImagesOfAPageViewKeepACssReport) {
  StartView();
  const GoogleString nonce = AskForCss();
  StartView();
  Report(nonce, "&cs=%23foo");
  candidate_image_hashes_.insert("1234");
  images()->UpdateCandidateImagesForBeaconing(
      candidate_image_hashes_, rewrite_driver(), false /* beaconing */);
  EXPECT_STREQ("#foo", StoredSelectors());
}

// A report on selectors that a page view meanwhile replaced by a larger set is
// not current, although it is written last.
TEST_F(ConcurrentBeaconTest, AReportOnAnOlderSetIsNotCurrent) {
  StartView();
  const GoogleString nonce = AskForCss();
  std::unique_ptr<MockPropertyPage> report(
      MockPageForUA(UserAgentMatcherTestBase::kChromeUserAgent));
  StartView();
  candidates_.insert(".new");
  AskForCss();
  StringSet matched;
  matched.insert("#foo");
  const BeaconCohorts& cohorts = server_context()->css_beacon_cohorts();
  EXPECT_TRUE(BeaconCriticalSelectorFinder::
                  WriteCriticalSelectorsToPropertyCacheFromBeacon(
                      matched, nonce, false /* truncated */, property_cache_,
                      cohorts, report.get(), timer()));
  report->WriteCohort(cohorts.reports);
  Read();
  EXPECT_FALSE(selectors()->HasCurrentBeaconData(rewrite_driver()));
}

// The two scripts report separately, often at the same time.
TEST_F(ConcurrentBeaconTest, CssAndImageReportsDoNotUndoEachOther) {
  candidate_image_hashes_.insert("1234");
  StartView();
  const GoogleString css_nonce = AskForCss();
  const GoogleString image_nonce =
      images()->PrepareForBeaconInsertion(rewrite_driver()).nonce;
  images()->UpdateCandidateImagesForBeaconing(
      candidate_image_hashes_, rewrite_driver(), true /* beaconing */);
  std::unique_ptr<MockPropertyPage> css_page(
      MockPageForUA(UserAgentMatcherTestBase::kChromeUserAgent));
  std::unique_ptr<MockPropertyPage> image_page(
      MockPageForUA(UserAgentMatcherTestBase::kChromeUserAgent));
  StringSet matched;
  matched.insert("#foo");
  const BeaconCohorts& css = server_context()->css_beacon_cohorts();
  EXPECT_TRUE(BeaconCriticalSelectorFinder::
                  WriteCriticalSelectorsToPropertyCacheFromBeacon(
                      matched, css_nonce, false /* truncated */,
                      property_cache_, css, css_page.get(), timer()));
  const BeaconCohorts& image = server_context()->image_beacon_cohorts();
  EXPECT_TRUE(BeaconCriticalImagesFinder::UpdateCriticalImagesCacheEntry(
      &candidate_image_hashes_, nullptr, nullptr, image_nonce, image,
      image_page.get(), timer()));
  css_page->WriteCohort(css.reports);
  image_page->WriteCohort(image.reports);
  EXPECT_STREQ("#foo", StoredSelectors());
  EXPECT_STREQ(
      "1234",
      JoinCollection(images()->GetHtmlCriticalImages(rewrite_driver()), ","));
}

// Reports are only stored when they match an open request.
TEST_F(ConcurrentBeaconTest, OnlyReportsThatMatchARequestAreStored) {
  candidate_image_hashes_.insert("1234");
  StartView();
  const GoogleString css_nonce = AskForCss();
  const GoogleString image_nonce =
      images()->PrepareForBeaconInsertion(rewrite_driver()).nonce;
  images()->UpdateCandidateImagesForBeaconing(
      candidate_image_hashes_, rewrite_driver(), true /* beaconing */);
  const int inserts = lru_cache()->num_inserts();
  const int identical = lru_cache()->num_identical_reinserts();
  Report("unknown", "&cs=%23foo");
  Report("unknown", "&ci=1234");
  Report("", "&cs=%23foo&ci=1234");
  // A request for one kind of data does not allow the other.
  Report(image_nonce, "&cs=%23foo");
  Report(css_nonce, "&ci=1234");
  EXPECT_EQ(inserts, lru_cache()->num_inserts());
  EXPECT_EQ(identical, lru_cache()->num_identical_reinserts());
  EXPECT_STREQ("", StoredSelectors());

  Report(css_nonce, "&cs=%23foo");
  EXPECT_EQ(inserts + 1, lru_cache()->num_inserts());
  EXPECT_STREQ("#foo", StoredSelectors());
}

// A page only looks up the records that its filters use.
TEST_F(ConcurrentBeaconTest, OnlyRecordsInUseAreRead) {
  factory()->set_use_beacon_results_in_filters(true);
  auto uses = [&](const BeaconCohorts& cohorts) {
    const PropertyCache::CohortVector list = RewriteDriver::GetCohortList(
        property_cache_, options(), server_context());
    const int64 found = std::count(list.begin(), list.end(), cohorts.requests) +
                        std::count(list.begin(), list.end(), cohorts.reports);
    EXPECT_NE(1, found);
    return found == 2;
  };
  const BeaconCohorts& css = server_context()->css_beacon_cohorts();
  const BeaconCohorts& image = server_context()->image_beacon_cohorts();
  EXPECT_FALSE(uses(css));
  EXPECT_FALSE(uses(image));
  options()->EnableFilter(RewriteOptions::kInlineImages);
  EXPECT_FALSE(uses(css));
  EXPECT_TRUE(uses(image));
  options()->EnableFilter(RewriteOptions::kPrioritizeCriticalCss);
  EXPECT_TRUE(uses(css));
  factory()->set_use_beacon_results_in_filters(false);
  EXPECT_FALSE(uses(css));
  EXPECT_FALSE(uses(image));

  // A page that was read without them has no data and stores none.
  PropertyCache::CohortVector dom;
  dom.push_back(SetupCohort(property_cache_, RewriteDriver::kDomCohort));
  MockPropertyPage* page =
      NewMockPage(kUrlPrefix, kOptionsHash, UserAgentMatcher::kDesktop);
  property_cache_->ReadWithCohorts(dom, page);
  ResetDriver();
  rewrite_driver()->set_property_page(page);
  EXPECT_FALSE(selectors()->HasCurrentBeaconData(rewrite_driver()));
  EXPECT_FALSE(images()->IsHtmlCriticalImage("1234", rewrite_driver()));
  const int inserts = lru_cache()->num_inserts();
  AskForCss();
  images()->PrepareForBeaconInsertion(rewrite_driver());
  EXPECT_EQ(inserts, lru_cache()->num_inserts());
}

class ResourceFreshenTest : public ServerContextTest {
 protected:
  void SetUp() override {
    ServerContextTest::SetUp();
    HTTPCache::InitStats(statistics());
    expirations_ = statistics()->GetVariable(HTTPCache::kCacheExpirations);
    CHECK(expirations_ != nullptr);
    SetDefaultLongCacheHeaders(&kContentTypePng, &response_headers_);
    response_headers_.SetStatusAndReason(HttpStatus::kOK);
    response_headers_.RemoveAll(HttpAttributes::kCacheControl);
    response_headers_.RemoveAll(HttpAttributes::kExpires);
  }

  Variable* expirations_;
  ResponseHeaders response_headers_;
};

// Many resources expire in 5 minutes, because that is our default for
// when caching headers are not present.  This test ensures that iff
// we ask for the resource when there's just a minute left, we proactively
// fetch it rather than allowing it to expire.
TEST_F(ResourceFreshenTest, TestFreshenImminentlyExpiringResources) {
  SetupWaitFetcher();
  FetcherUpdateDateHeaders();

  // Make sure we don't try to insert non-cacheable resources
  // into the cache wastefully, but still fetch them well.
  int max_age_sec =
      RewriteOptions::kDefaultImplicitCacheTtlMs / Timer::kSecondMs;
  response_headers_.Add(HttpAttributes::kCacheControl,
                        absl::StrFormat("max-age=%d", max_age_sec));
  SetFetchResponse(kResourceUrl, response_headers_, "foo");

  // The test here is not that the ReadIfCached will succeed, because
  // it's a fake url fetcher.
  StartRead();
  CallFetcherCallbacks();
  EXPECT_TRUE(ResourceIsCached());

  // Now let the time expire with no intervening fetches to freshen the cache.
  // This is because we do not proactively initiate refreshes for all resources;
  // only the ones that are actually asked for on a regular basis.  So a
  // completely inactive site will not see its resources freshened.
  AdvanceTimeMs((max_age_sec + 1) * Timer::kSecondMs);
  expirations_->Clear();
  StartRead();
  EXPECT_EQ(1, expirations_->Get());
  expirations_->Clear();
  CallFetcherCallbacks();
  EXPECT_TRUE(ResourceIsCached());

  // But if we have just a little bit of traffic then when we get a request
  // for a soon-to-expire resource it will auto-freshen.
  AdvanceTimeMs((1 + (max_age_sec * 4) / 5) * Timer::kSecondMs);
  EXPECT_TRUE(ResourceIsCached());
  CallFetcherCallbacks();  // freshens cache.
  AdvanceTimeMs((max_age_sec / 5) * Timer::kSecondMs);
  EXPECT_TRUE(ResourceIsCached());  // Yay, no cache misses after 301 seconds
  EXPECT_EQ(0, expirations_->Get());
}

// Tests that freshining will not be performed when we have caching
// forced.  Nothing will ever be evicted due to time, so there is no
// need to freshen.
TEST_F(ResourceFreshenTest, NoFreshenOfForcedCachedResources) {
  http_cache()->set_force_caching(true);
  FetcherUpdateDateHeaders();

  response_headers_.Add(HttpAttributes::kCacheControl, "max-age=0");
  SetFetchResponse(kResourceUrl, response_headers_, "foo");

  // We should get just 1 fetch.  If we were aggressively freshening
  // we would get 2.
  EXPECT_TRUE(ResourceIsCached());
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());

  // There should be no extra fetches required because our cache is
  // still active.  We shouldn't have needed an extra fetch to freshen,
  // either, because the cache expiration time is irrelevant -- we are
  // forcing caching so we consider the resource to always be fresh.
  // So even after an hour we should have no expirations.
  AdvanceTimeMs(1 * Timer::kHourMs);
  EXPECT_TRUE(ResourceIsCached());
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());

  // Nothing expires with force-caching on.
  EXPECT_EQ(0, expirations_->Get());
}

// Tests that freshining will not occur for short-lived resources,
// which could impact the performance of the server.
TEST_F(ResourceFreshenTest, NoFreshenOfShortLivedResources) {
  FetcherUpdateDateHeaders();

  int max_age_sec =
      RewriteOptions::kDefaultImplicitCacheTtlMs / Timer::kSecondMs - 1;
  response_headers_.Add(HttpAttributes::kCacheControl,
                        absl::StrFormat("max-age=%d", max_age_sec));
  SetFetchResponse(kResourceUrl, response_headers_, "foo");

  EXPECT_TRUE(ResourceIsCached());
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());

  // There should be no extra fetches required because our cache is
  // still active.  We shouldn't have needed an extra fetch to freshen,
  // either.
  AdvanceTimeMs((max_age_sec - 1) * Timer::kSecondMs);
  EXPECT_TRUE(ResourceIsCached());
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());
  EXPECT_EQ(0, expirations_->Get());

  // Now let the resource expire.  We'll need another fetch since we did not
  // freshen.
  AdvanceTimeMs(2 * Timer::kSecondMs);
  EXPECT_TRUE(ResourceIsCached());
  EXPECT_EQ(2, counting_url_async_fetcher()->fetch_count());
  EXPECT_EQ(1, expirations_->Get());
}

class ServerContextShardedTest : public ServerContextTest {
 protected:
  void SetUp() override {
    ServerContextTest::SetUp();
    EXPECT_TRUE(options()->WriteableDomainLawyer()->AddShard(
        "example.com", "shard0.com,shard1.com", message_handler()));
  }
};

TEST_F(ServerContextShardedTest, TestNamed) {
  GoogleString url =
      Encode("http://example.com/dir/123/", "jm", "0", "orig", "js");
  GoogleString failure_reason;
  OutputResourcePtr output_resource(
      rewrite_driver()->CreateOutputResourceWithPath(
          "http://example.com/dir/", "jm", "orig.js", kRewrittenResource,
          &failure_reason));
  ASSERT_TRUE(output_resource.get());
  EXPECT_EQ("", failure_reason);
  ASSERT_TRUE(rewrite_driver()->Write(ResourceVector(), "alert('hello');",
                                      &kContentTypeJavascript, StringPiece(),
                                      output_resource.get()));

  // This always gets mapped to shard0 because we are using the mock
  // hasher for the content hash.  Note that the sharding sensitivity
  // to the hash value is tested in DomainLawyerTest.Shard, and will
  // also be covered in a system test.
  EXPECT_EQ(Encode("http://shard0.com/dir/", "jm", "0", "orig.js", "js"),
            output_resource->url());
}

TEST_F(ServerContextTest, TestMergeNonCachingResponseHeaders) {
  ResponseHeaders input, output;
  input.Add("X-Extra-Header", "Extra Value");  // should be copied to output
  input.Add(HttpAttributes::kCacheControl, "max-age=300");  // should not be
  server_context()->MergeNonCachingResponseHeaders(input, &output);
  ConstStringStarVector v;
  EXPECT_FALSE(output.Lookup(HttpAttributes::kCacheControl, &v));
  ASSERT_TRUE(output.Lookup("X-Extra-Header", &v));
  ASSERT_EQ(1, v.size());
  EXPECT_EQ("Extra Value", *v[0]);
}

class ServerContextCacheControlTest : public ServerContextTest {
 protected:
  void SetUp() override {
    ServerContextTest::SetUp();
    implicit_public_100_ = CreateCustomCachingResource("ipub_100", 100, "");
    implicit_public_200_ = CreateCustomCachingResource("ipub_200", 200, "");
    explicit_public_200_ =
        CreateCustomCachingResource("epub_200", 200, ",public");
    private_300_ = CreateCustomCachingResource("pri_300", 300, ",private");
    private_400_ = CreateCustomCachingResource("pri_400", 400, ",private");
    no_cache_150_ = CreateCustomCachingResource("noc_150", 400, ",no-cache");
    no_store_200_ = CreateCustomCachingResource("nos_200", 200, ",no-store");
    DefaultHeaders(&response_headers_);
  }

  GoogleString LongCacheTtl() const {
    return StrCat("max-age=",
                  Integer64ToString(ServerContext::kGeneratedMaxAgeMs /
                                    Timer::kSecondMs));
  }

  bool HasCacheControl(StringPiece value) {
    return response_headers_.HasValue(HttpAttributes::kCacheControl, value);
  }

  ResourcePtr implicit_public_100_;
  ResourcePtr implicit_public_200_;
  ResourcePtr explicit_public_200_;
  ResourcePtr private_300_;
  ResourcePtr private_400_;
  ResourcePtr no_cache_150_;
  ResourcePtr no_store_200_;
  ResourceVector resources_;
  ResponseHeaders response_headers_;
};

TEST_F(ServerContextCacheControlTest, ImplicitPublic) {
  // If we feed in just implicitly public resources, we should get
  // something with ultra-long TTL, regardless of how soon they
  // expire.
  resources_.push_back(implicit_public_100_);
  resources_.push_back(implicit_public_200_);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_STREQ(LongCacheTtl(),
               response_headers_.Lookup1(HttpAttributes::kCacheControl));
}

TEST_F(ServerContextCacheControlTest, ExplicitPublic) {
  // An explicit 'public' gets reflected in the output.
  resources_.push_back(explicit_public_200_);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_TRUE(HasCacheControl("public"));
  EXPECT_FALSE(HasCacheControl("private"));
  EXPECT_TRUE(HasCacheControl(LongCacheTtl()));
}

TEST_F(ServerContextCacheControlTest, Private) {
  // If an input is private, however, we must mark output appropriately
  // and not cache-extend.
  resources_.push_back(implicit_public_100_);
  resources_.push_back(private_300_);
  resources_.push_back(private_400_);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_FALSE(HasCacheControl("public"));
  EXPECT_TRUE(HasCacheControl("private"));
  EXPECT_TRUE(HasCacheControl("max-age=100"));
}

TEST_F(ServerContextCacheControlTest, NoCache) {
  // Similarly no-cache should be incorporated --- but then we also need
  // to have 0 ttl.
  resources_.push_back(implicit_public_100_);
  resources_.push_back(private_300_);
  resources_.push_back(private_400_);
  resources_.push_back(no_cache_150_);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_FALSE(HasCacheControl("public"));
  EXPECT_TRUE(HasCacheControl("no-cache"));
  EXPECT_TRUE(HasCacheControl("max-age=0"));
}

TEST_F(ServerContextCacheControlTest, NoStore) {
  // Make sure we save no-store as well.
  resources_.push_back(implicit_public_100_);
  resources_.push_back(private_300_);
  resources_.push_back(private_400_);
  resources_.push_back(no_cache_150_);
  resources_.push_back(no_store_200_);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_FALSE(HasCacheControl("public"));
  EXPECT_TRUE(HasCacheControl("no-cache"));
  EXPECT_TRUE(HasCacheControl("no-store"));
  EXPECT_TRUE(HasCacheControl("max-age=0"));
}

TEST_F(ServerContextCacheControlTest, NoStoreMixedCase) {
  // A mixed-case No-Store on an input must propagate exactly like the
  // lowercase spelling: Cache-Control directive names are case-insensitive
  // (RFC 7234 5.2).
  ResourcePtr mixed_no_store_200 =
      CreateCustomCachingResource("nos_mixed_200", 200, ",No-Store");
  resources_.push_back(implicit_public_100_);
  resources_.push_back(private_300_);
  resources_.push_back(private_400_);
  resources_.push_back(no_cache_150_);
  resources_.push_back(mixed_no_store_200);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_FALSE(HasCacheControl("public"));
  EXPECT_TRUE(HasCacheControl("no-cache"));
  EXPECT_TRUE(HasCacheControl("no-store"));
  EXPECT_TRUE(HasCacheControl("max-age=0"));
}

TEST_F(ServerContextCacheControlTest, NoStoreJoinedToAnotherDirective) {
  // A no-store an origin joined to another directive with a semicolon still
  // propagates to the output.
  ResourcePtr joined_no_store_200 =
      CreateCustomCachingResource("nos_joined_200", 200, ",x-ext; no-store");
  resources_.push_back(implicit_public_100_);
  resources_.push_back(joined_no_store_200);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_FALSE(HasCacheControl("public"));
  EXPECT_TRUE(HasCacheControl("no-store"));
}

TEST_F(ServerContextCacheControlTest, ExplicitPublicMixedCase) {
  // A mixed-case Public on every input still marks the output public.
  ResourcePtr mixed_public_200 =
      CreateCustomCachingResource("epub_mixed_200", 200, ",Public");
  resources_.push_back(mixed_public_200);
  server_context()->ApplyInputCacheControl(resources_, &response_headers_);
  EXPECT_TRUE(HasCacheControl("public"));
  EXPECT_FALSE(HasCacheControl("private"));
  EXPECT_TRUE(HasCacheControl(LongCacheTtl()));
}

TEST_F(ServerContextTest, WriteChecksInputVector) {
  // Make sure ->Write incorporates the cache control info from inputs,
  // and doesn't cache a private resource improperly. Also make sure
  // we get the charset right (including quoting).
  ResourcePtr private_400(
      CreateCustomCachingResource("pri_400", 400, ",private"));
  // Should have the 'it's not cacheable!' entry here; see also below.
  EXPECT_EQ(1, http_cache()->cache_inserts()->Get());
  GoogleString failure_reason;
  OutputResourcePtr output_resource(
      rewrite_driver()->CreateOutputResourceFromResource(
          "cf", rewrite_driver()->default_encoder(), nullptr /* no context*/,
          private_400, kRewrittenResource, &failure_reason));
  ASSERT_TRUE(output_resource.get() != nullptr);
  EXPECT_EQ("", failure_reason);

  rewrite_driver()->Write(ResourceVector(1, private_400), "boo!",
                          &kContentTypeText,
                          "\"\\koi8-r\"",  // covers escaping behavior, too.
                          output_resource.get());
  ResponseHeaders* headers = output_resource->response_headers();
  EXPECT_FALSE(headers->HasValue(HttpAttributes::kCacheControl, "public"));
  // Stored output headers never carry 'immutable' -- the
  // 'public, immutable' upgrade is applied only when serving a
  // hash-committed URL (ServerContext::ApplyRewrittenUrlCacheControl), and
  // a private input must never yield it anywhere.
  EXPECT_FALSE(headers->HasValue(HttpAttributes::kCacheControl, "immutable"));
  EXPECT_TRUE(headers->HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_TRUE(headers->HasValue(HttpAttributes::kCacheControl, "max-age=400"));
  EXPECT_STREQ("text/plain; charset=\"\\koi8-r\"",
               headers->Lookup1(HttpAttributes::kContentType));

  // Make sure nothing extra in the cache at this point.
  EXPECT_EQ(1, http_cache()->cache_inserts()->Get());
}

TEST_F(ServerContextTest, IsPagespeedResource) {
  GoogleUrl rewritten(
      Encode("http://shard0.com/dir/", "jm", "0", "orig.js", "js"));
  EXPECT_TRUE(server_context()->IsPagespeedResource(rewritten));

  GoogleUrl normal("http://jqueryui.com/jquery-1.6.2.js");
  EXPECT_FALSE(server_context()->IsPagespeedResource(normal));
}

TEST_F(ServerContextTest, PartlyFailedFetch) {
  // Regression test for invalid Resource state when the fetch physically
  // succeeds but does not get added to cache due to invalid cacheability.
  // In that case, we would end up with headers claiming successful fetch,
  // but an HTTPValue without headers set (which would also crash on
  // access if no data was emitted by fetcher via Write).
  static const char kCssName[] = "a.css";
  GoogleString abs_url = AbsolutifyUrl(kCssName);
  ResponseHeaders non_cacheable;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &non_cacheable);
  non_cacheable.SetDateAndCaching(start_time_ms() /* date */, 0 /* ttl */,
                                  "private, no-cache");
  non_cacheable.ComputeCaching();
  SetFetchResponse(abs_url, non_cacheable, "foo");

  // We tell the fetcher to quash the zero-bytes writes, as that behavior
  // (which some fetchers exhibit) made the bug more severe, with not only
  // loaded() and HttpStatusOk() lying, but also contents() crashing.
  mock_url_fetcher()->set_omit_empty_writes(true);

  // We tell the fetcher to output the headers and then immediately fail.
  mock_url_fetcher()->set_fail_after_headers(true);

  GoogleUrl gurl(abs_url);
  SetBaseUrlForFetch(abs_url);
  bool is_authorized;
  ResourcePtr resource = rewrite_driver()->CreateInputResource(
      gurl, RewriteDriver::InputRole::kStyle, &is_authorized);
  ASSERT_TRUE(resource.get() != nullptr);
  EXPECT_TRUE(is_authorized);
  MockResourceCallback callback(resource, factory()->thread_system());
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback);
  EXPECT_TRUE(callback.done());
  EXPECT_FALSE(callback.success());
  EXPECT_FALSE(resource->IsValidAndCacheable());
  EXPECT_FALSE(resource->loaded());
  EXPECT_FALSE(resource->HttpStatusOk())
      << " Unexpectedly got access to resource contents:"
      << resource->ExtractUncompressedContents();
}

TEST_F(ServerContextTest, LoadFromFileReadAsync) {
  // This reads a resource twice, to make sure that there is no misbehavior
  // (read: check failures or crashes) when cache invalidation logic tries to
  // deal with FileInputResource.
  const char kContents[] = "lots of bits of data";
  options()->file_load_policy()->Associate("http://test.com/", "/test/");

  GoogleUrl test_url("http://test.com/a.css");

  // Init file resources.
  WriteFile("/test/a.css", kContents);

  SetBaseUrlForFetch("http://test.com");
  bool unused;
  ResourcePtr resource(rewrite_driver()->CreateInputResource(
      test_url, RewriteDriver::InputRole::kStyle, &unused));
  VerifyContentsCallback callback(resource, kContents);
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback);
  callback.AssertCalled();

  resource = rewrite_driver()->CreateInputResource(
      test_url, RewriteDriver::InputRole::kStyle, &unused);
  VerifyContentsCallback callback2(resource, kContents);
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback2);
  callback2.AssertCalled();
}

namespace {

// An input file that adds the bytes read from it to a counter.
class CountingInputFile : public FileSystem::InputFile {
 public:
  CountingInputFile(FileSystem* file_system, FileSystem::InputFile* file,
                    int64* bytes_read)
      : file_system_(file_system), file_(file), bytes_read_(bytes_read) {}

  int Read(char* buf, int size, MessageHandler* handler) override {
    int nread = file_->Read(buf, size, handler);
    *bytes_read_ += nread;
    return nread;
  }

  bool ReadFile(GoogleString* buf, int64 max_file_size,
                MessageHandler* handler) override {
    bool ret = file_->ReadFile(buf, max_file_size, handler);
    if (ret) {
      *bytes_read_ += buf->size();
    }
    return ret;
  }

  const char* filename() override { return file_->filename(); }

 protected:
  bool Close(MessageHandler* handler) override {
    return file_system_->Close(file_, handler);
  }

 private:
  FileSystem* file_system_;
  FileSystem::InputFile* file_;
  int64* bytes_read_;
};

// A MemFileSystem that counts the bytes read from its input files.
class CountingFileSystem : public MemFileSystem {
 public:
  CountingFileSystem(ThreadSystem* threads, Timer* timer)
      : MemFileSystem(threads, timer), bytes_read_(0) {}

  InputFile* OpenInputFile(const char* filename,
                           MessageHandler* handler) override {
    InputFile* file = MemFileSystem::OpenInputFile(filename, handler);
    if (file == nullptr) {
      return nullptr;
    }
    return new CountingInputFile(this, file, &bytes_read_);
  }

  int64 bytes_read() const { return bytes_read_; }

 private:
  int64 bytes_read_;
};

}  // namespace

TEST_F(ServerContextTest, LoadFromFileDoesNotReadOversizedFile) {
  // A file over MaxCacheableContentLength is not loaded. It is refused by its
  // size, without any of it being read.
  const char kSmallContents[] = "0123456789";
  const char kLargeContents[] = "0123456789a";
  options()->set_max_cacheable_response_content_length(
      STATIC_STRLEN(kSmallContents));
  options()->file_load_policy()->Associate("http://test.com/", "/test/");

  CountingFileSystem file_system(factory()->thread_system(), timer());
  ASSERT_TRUE(file_system.WriteFile("/test/small.css", kSmallContents,
                                    message_handler()));
  ASSERT_TRUE(file_system.WriteFile("/test/large.css", kLargeContents,
                                    message_handler()));

  SetBaseUrlForFetch("http://test.com");
  bool unused;
  GoogleUrl small_url("http://test.com/small.css");
  ResourcePtr small(rewrite_driver()->CreateInputResource(
      small_url, RewriteDriver::InputRole::kStyle, &unused));
  ASSERT_TRUE(small.get() != nullptr);
  GoogleUrl large_url("http://test.com/large.css");
  ResourcePtr large(rewrite_driver()->CreateInputResource(
      large_url, RewriteDriver::InputRole::kStyle, &unused));
  ASSERT_TRUE(large.get() != nullptr);

  FileSystem* saved_file_system = server_context()->file_system();
  server_context()->set_file_system(&file_system);

  VerifyContentsCallback small_callback(small, kSmallContents);
  small->LoadAsync(Resource::kReportFailureIfNotCacheable,
                   rewrite_driver()->request_context(), &small_callback);
  small_callback.AssertCalled();
  EXPECT_TRUE(small->loaded());
  EXPECT_EQ(STATIC_STRLEN(kSmallContents), file_system.bytes_read());

  MockResourceCallback large_callback(large, factory()->thread_system());
  large->LoadAsync(Resource::kReportFailureIfNotCacheable,
                   rewrite_driver()->request_context(), &large_callback);
  EXPECT_TRUE(large_callback.done());
  EXPECT_FALSE(large_callback.success());
  EXPECT_FALSE(large->loaded());
  EXPECT_EQ(STATIC_STRLEN(kSmallContents), file_system.bytes_read());

  server_context()->set_file_system(saved_file_system);
}

namespace {

void CheckMatchesHeaders(const ResponseHeaders& headers,
                         const InputInfo& input) {
  ASSERT_TRUE(input.has_type());
  EXPECT_EQ(InputInfo::CACHED, input.type());

  EXPECT_EQ(headers.has_last_modified_time_ms(),
            input.has_last_modified_time_ms());
  EXPECT_EQ(headers.last_modified_time_ms(), input.last_modified_time_ms());

  ASSERT_TRUE(input.has_expiration_time_ms());
  EXPECT_EQ(headers.CacheExpirationTimeMs(), input.expiration_time_ms());

  ASSERT_TRUE(input.has_date_ms());
  EXPECT_EQ(headers.date_ms(), input.date_ms());
}

}  // namespace

TEST_F(ServerContextTest, FillInPartitionInputInfo) {
  // Test for Resource::FillInPartitionInputInfo.
  const char kUrl[] = "http://example.com/page.html";
  const char kContents[] = "bits";
  SetBaseUrlForFetch("http://example.com/");

  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &headers);
  headers.ComputeCaching();
  SetFetchResponse(kUrl, headers, kContents);
  GoogleUrl gurl(kUrl);
  bool unused;
  ResourcePtr resource(rewrite_driver()->CreateInputResource(
      gurl, RewriteDriver::InputRole::kUnknown, &unused));
  VerifyContentsCallback callback(resource, kContents);
  resource->LoadAsync(Resource::kReportFailureIfNotCacheable,
                      rewrite_driver()->request_context(), &callback);
  callback.AssertCalled();

  InputInfo with_hash, without_hash;
  resource->FillInPartitionInputInfo(Resource::kIncludeInputHash, &with_hash);
  resource->FillInPartitionInputInfo(Resource::kOmitInputHash, &without_hash);

  CheckMatchesHeaders(headers, with_hash);
  CheckMatchesHeaders(headers, without_hash);
  ASSERT_TRUE(with_hash.has_input_content_hash());
  EXPECT_STREQ("zEEebBNnDlISRim4rIP30", with_hash.input_content_hash());
  EXPECT_FALSE(without_hash.has_input_content_hash());

  resource->response_headers()->RemoveAll(HttpAttributes::kLastModified);
  resource->response_headers()->ComputeCaching();
  EXPECT_FALSE(resource->response_headers()->has_last_modified_time_ms());
  InputInfo without_last_modified;
  resource->FillInPartitionInputInfo(Resource::kOmitInputHash,
                                     &without_last_modified);
  CheckMatchesHeaders(*resource->response_headers(), without_last_modified);
}

// Test of referer for BackgroundFetch: When the resource fetching request
// header misses referer, we set the driver base url's origin as its referer.
TEST_F(ServerContextTest, TestRefererBackgroundFetch) {
  RefererTest(nullptr, true);
  EXPECT_EQ(StrCat(rewrite_driver()->base_url().Origin(), "/"),
            mock_url_fetcher()->last_referer());
}

// Test of referer for NonBackgroundFetch: When the resource fetching request
// header misses referer and the original request referer header misses, the
// base url's origin is sent.
TEST_F(ServerContextTest, TestRefererNonBackgroundFetch) {
  RequestHeaders headers;
  RefererTest(&headers, false);
  EXPECT_EQ(StrCat(rewrite_driver()->base_url().Origin(), "/"),
            mock_url_fetcher()->last_referer());
}

// Test of referer for NonBackgroundFetch: When the resource fetching request
// header misses referer but the original request header has referer set, the
// visitor's referer is not forwarded; the base url's origin is sent.
TEST_F(ServerContextTest, TestRefererNonBackgroundFetchWithDriverRefer) {
  RequestHeaders headers;
  const char kReferer[] = "http://other.com/";
  headers.Add(HttpAttributes::kReferer, kReferer);
  RefererTest(&headers, false);
  EXPECT_EQ(StrCat(rewrite_driver()->base_url().Origin(), "/"),
            mock_url_fetcher()->last_referer());
}

// Regression test for RewriteTestBase::DefaultResponseHeaders, which is based
// on ServerContext methods. It used to not set 'Expires' correctly.
TEST_F(ServerContextTest, RewriteTestBaseDefaultResponseHeaders) {
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 100 /* ttl_sec */, &headers);
  int64 expire_time_ms = 0;
  ASSERT_TRUE(
      headers.ParseDateHeader(HttpAttributes::kExpires, &expire_time_ms));
  EXPECT_EQ(timer()->NowMs() + 100 * Timer::kSecondMs, expire_time_ms);
}

TEST_F(ServerContextTest, CharsetOfRewrittenResourceIsPlain) {
  ResponseHeaders headers;
  for (const char* charset : {"utf-8", "\"utf-8\"", "Shift_JIS"}) {
    server_context()->SetDefaultLongCacheHeaders(&kContentTypeText, charset, "",
                                                 &headers);
    EXPECT_STREQ(StrCat("text/plain; charset=", charset),
                 headers.Lookup1(HttpAttributes::kContentType));
  }
  for (const char* charset : {"", "x, text/html", "\"x"}) {
    server_context()->SetDefaultLongCacheHeaders(&kContentTypeText, charset, "",
                                                 &headers);
    EXPECT_STREQ("text/plain", headers.Lookup1(HttpAttributes::kContentType));
  }
}

}  // namespace net_instaweb

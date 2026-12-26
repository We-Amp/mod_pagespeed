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

//     and sligocki@google.com (Shawn Ligocki)

#include "net/instaweb/rewriter/public/css_filter.h"

#include <iterator>
#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/logging_proto.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/data_url_input_resource.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/inline_resource_slot.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/abstract_mutex.h"  // for ScopedMutex
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/cache/delay_cache.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/inline_style_text.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/data_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/rewriter/css_rewrite_test_base.h"
#include "test/net/instaweb/rewriter/prepared_style_text_recorder.h"
#include "test/net/instaweb/rewriter/mock_resource_callback.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/net/instaweb/rewriter/test_url_namer.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "third_party/css_parser/src/webutil/css/parser.h"

namespace net_instaweb {

namespace {

const char kInputStyle[] =
    ".background_blue { background-color: #f00; }\n"
    ".foreground_yellow { color: yellow; }\n";
const char kOutputStyle[] =
    ".background_blue{background-color:red}"
    ".foreground_yellow{color:#ff0}";
const char kPuzzleJpgFile[] = "Puzzle.jpg";
const char kBikePngFile[] = "BikeCrashIcn.png";

class CssFilterTest : public CssRewriteTestBase {
 protected:
  void TestUrlAbsolutification(const StringPiece id,
                               const StringPiece css_input,
                               const StringPiece expected_output,
                               bool expect_unparseable_section,
                               bool enable_image_rewriting,
                               bool enable_proxy_mode,
                               bool enable_mapping_and_sharding) {
    options()->ClearSignatureForTesting();
    options()->EnableFilter(RewriteOptions::kDebug);
    options()->EnableFilter(RewriteOptions::kRewriteCss);
    if (!enable_image_rewriting) {
      options()->DisableFilter(RewriteOptions::kRecompressJpeg);
      options()->DisableFilter(RewriteOptions::kRecompressPng);
      options()->DisableFilter(RewriteOptions::kRecompressWebp);
      options()->DisableFilter(RewriteOptions::kConvertPngToJpeg);
      options()->DisableFilter(RewriteOptions::kConvertJpegToWebp);
      options()->DisableFilter(RewriteOptions::kConvertGifToPng);
      options()->DisableFilter(RewriteOptions::kConvertToWebpLossless);
      options()->DisableFilter(RewriteOptions::kLeftTrimUrls);
      options()->DisableFilter(RewriteOptions::kExtendCacheImages);
      options()->DisableFilter(RewriteOptions::kSpriteImages);
    }

    // Set things up so that RewriteDriver::ShouldAbsolutifyUrl returns true
    // even though we are not proxying (but skip it if it has already been
    // set up by a previous call to this method).
    if (enable_mapping_and_sharding &&
        !options()->domain_lawyer()->can_rewrite_domains()) {
      DomainLawyer* domain_lawyer = options()->WriteableDomainLawyer();
      MessageHandler* handler = message_handler();
      ASSERT_TRUE(domain_lawyer->AddDomain("http://cdn.com/", handler));
      ASSERT_TRUE(domain_lawyer->AddDomain("http://test.com/", handler));
      ASSERT_TRUE(
          domain_lawyer->AddShard("cdn.com", "cdn1.com,cdn2.com", handler));
      EXPECT_FALSE(
          domain_lawyer->DoDomainsServeSameContent("cdn.com", "test.com"));
      ASSERT_TRUE(domain_lawyer->AddRewriteDomainMapping(
          "http://cdn.com", "http://test.com", handler));
      EXPECT_TRUE(
          domain_lawyer->DoDomainsServeSameContent("cdn.com", "test.com"));
      EXPECT_TRUE(domain_lawyer->can_rewrite_domains());
      GoogleUrl src_base("http://test.com/foo.css");
      bool proxying = true;  // to ensure it's set to false.
      EXPECT_TRUE(
          rewrite_driver()->ShouldAbsolutifyUrl(src_base, src_base, &proxying));
      EXPECT_FALSE(proxying);
      GoogleUrl dst_base("http://cdn.com/foo.css");
      proxying = true;  // again to ensure it's set to false.
      EXPECT_TRUE(
          rewrite_driver()->ShouldAbsolutifyUrl(src_base, dst_base, &proxying));
      EXPECT_FALSE(proxying);
    }
    server_context()->ComputeSignature(options());

    // By default TestUrlNamer doesn't proxy but we might need it for this test.
    TestUrlNamer::SetProxyMode(enable_proxy_mode
                                   ? UrlNamer::ProxyExtent::kFull
                                   : UrlNamer::ProxyExtent::kNone);

    SetResponseWithDefaultHeaders("foo.css", kContentTypeCss, css_input, 100);

    // Ensure that the input CSS has/has-not parse errors, as specified by the
    // expect_unparseable_section parameter, to cater for future improvements
    // in the CSS parser.
    // XXX(oschaaf): css
    CssStringPiece tmp(css_input.data(), css_input.size());
    Css::Parser parser(tmp);
    parser.set_preservation_mode(true);
    parser.set_quirks_mode(false);
    std::unique_ptr<Css::Stylesheet> stylesheet(parser.ParseRawStylesheet());
    EXPECT_TRUE(parser.errors_seen_mask() == Css::Parser::kNoError);
    EXPECT_EQ(expect_unparseable_section,
              parser.unparseable_sections_seen_mask() != Css::Parser::kNoError);

    Parse(id, CssLinkHref("foo.css"));

    // Check for CSS files in the rewritten page.
    StringVector css_urls;
    CollectCssLinks(StrCat(id, "_collect"), output_buffer_, &css_urls);
    ASSERT_LE(1UL, css_urls.size());
    StringPiece prefix;
    if (enable_mapping_and_sharding) {
      prefix = "http://cdn1.com/";
    } else if (factory()->use_test_url_namer()) {
      prefix = kTestDomain;
    } else {
      prefix = "";
    }
    EXPECT_EQ(Encode(prefix, "cf", "0", "foo.css", "css"), css_urls[0]);

    // Get absolute CSS URL.
    GoogleUrl base_url(kTestDomain);
    GoogleUrl css_url(base_url, css_urls[0]);

    // Check the content of the CSS file.
    GoogleString actual_output;
    EXPECT_TRUE(FetchResourceUrl(css_url.Spec(), &actual_output));
    EXPECT_STREQ(expected_output, actual_output);
  }

  // A helper function for webp tests. Note that we require
  // image_content_type independently of any filename extension in
  // input_image_name. The parameters output_image_name_template and
  // output_css_name_template should both include a single "%s" token
  // which is replaced by the input_image_name and the original CSS
  // resource name, respectively.
  void TestWebpRewriting(const char* input_image_name,
                         const net_instaweb::ContentType image_content_type,
                         const char* output_image_name_template,
                         const char* output_css_name_template) {
    static const char kInputCssName[] = "foo.css";
    GoogleString image_out = absl::StrFormat(
        *absl::ParsedFormat<'s'>::New(output_image_name_template),
        input_image_name);
    GoogleString css_input =
        absl::StrFormat("body{background:url(%s)}", input_image_name);
    GoogleString css_output =
        absl::StrFormat("body{background:url(%s)}", image_out.c_str());
    GoogleString expected_url = absl::StrFormat(
        *absl::ParsedFormat<'s'>::New(output_css_name_template), kInputCssName);
    AddFileToMockFetcher(StrCat(kTestDomain, input_image_name),
                         input_image_name, image_content_type, 100);

    SetResponseWithDefaultHeaders(kInputCssName, kContentTypeCss, css_input,
                                  100);
    Parse("webp", CssLinkHref(kInputCssName));
    // Check for CSS files in the rewritten page.
    StringVector css_urls;
    CollectCssLinks("collect", output_buffer_, &css_urls);
    ASSERT_EQ(1, css_urls.size());
    EXPECT_EQ(expected_url, css_urls[0]);

    // Check the content of the CSS file.
    GoogleString actual_output;
    EXPECT_TRUE(
        FetchResourceUrl(StrCat(kTestDomain, css_urls[0]), &actual_output));
    EXPECT_STREQ(css_output, actual_output);
  }

  void TestFallbackFetch(const GoogleString& url, StringPiece expected_output) {
    GoogleString content;
    StringAsyncFetch async_fetch(rewrite_driver_->request_context(), &content);
    bool fetched = rewrite_driver_->FetchResource(url, &async_fetch);
    ASSERT_TRUE(fetched);
    rewrite_driver_->WaitForShutDown();
    ClearRewriteDriver();
    EXPECT_TRUE(async_fetch.done());
    EXPECT_TRUE(async_fetch.success());

    EXPECT_STREQ(expected_output, content);
    if (async_fetch.content_length_known()) {
      EXPECT_EQ(content.size(), async_fetch.content_length());
    }
  }
};

TEST_F(CssFilterTest, SimpleRewriteCssTest) {
  ValidateRewrite("rewrite_css", kInputStyle, kOutputStyle, kExpectSuccess);
}

TEST_F(CssFilterTest, SimpleRewriteCssTestExternalUnhealthy) {
  DebugWithMessage("");  // TODO(jmaessen): Needs debug feedback.
  lru_cache()->set_is_healthy(false);
  ValidateRewriteExternalCss("rewrite_css", kInputStyle, kOutputStyle,
                             kExpectNoChange);
}

TEST_F(CssFilterTest, CssRewriteRandomDropAll) {
  // Test that randomized optimization doesn't rewrite when drop % set to 100
  options()->ClearSignatureForTesting();
  options()->set_rewrite_random_drop_percentage(100);
  server_context()->ComputeSignature(options());
  DebugWithMessage("");  // TODO(jmaessen): Needs debug feedback.
  for (int i = 0; i < 100; ++i) {
    ValidateRewriteExternalCss("rewrite_css", kInputStyle, kOutputStyle,
                               kExpectNoChange);
    lru_cache()->Clear();
    ClearStats();
  }
}

TEST_F(CssFilterTest, CssRewriteRandomDropNone) {
  // Test that randomized optimization always rewrites when drop % set to 0.
  options()->ClearSignatureForTesting();
  options()->set_rewrite_random_drop_percentage(0);
  server_context()->ComputeSignature(options());
  DebugWithMessage("");  // Shouldn't see debug feedback.
  for (int i = 0; i < 100; ++i) {
    ValidateRewriteExternalCss("rewrite_css", kInputStyle, kOutputStyle,
                               kExpectSuccess);
    lru_cache()->Clear();
    ClearStats();
  }
}

TEST_F(CssFilterTest, RewriteCss404) {
  // Test to make sure that a missing input is handled well.
  DebugWithMessage(
      "<!--4xx status code, preventing rewriting of"
      " http://test.com/404.css-->");

  SetFetchResponse404("404.css");

  const char input[] = "<link rel=stylesheet href='404.css'>";
  GoogleString expected_output = StrCat(input, debug_message_);

  ValidateExpected("404", input, expected_output);
  // Second time, to make sure caching doesn't break it.
  ValidateExpected("404", input, expected_output);
}

// A file the origin labels text/plain is not rewritten.
TEST_F(CssFilterTest, NotRewrittenWhenOriginTypeIsNotCss) {
  SetResponseWithDefaultHeaders("note.txt", kContentTypeText, kInputStyle, 100);
  ValidateNoChanges("origin_type_not_css",
                    "<link rel=stylesheet href='note.txt'>");
  GoogleString content;
  EXPECT_FALSE(FetchResource(kTestDomain, RewriteOptions::kCssFilterId,
                             "note.txt", "css", &content));
}

class CssFilterTestCustomOptions : public CssFilterTest {
 protected:
  // Derived classes should add their options and then call
  // CssFilterTest::SetUp.
  void SetUp() override {}
};

// A stylesheet carrying integrity= pins its bytes: rewriting it would make
// the browser refuse to apply it. The attribute name match is
// ASCII-case-insensitive; the same link without integrity is still rewritten.
TEST_F(CssFilterTest, IntegrityLinkNotRewritten) {
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);
  ValidateNoChanges("sri_lower",
                    "<link rel=stylesheet href=a.css integrity=\"sha384-x\">");
  ValidateNoChanges("sri_upper",
                    "<link rel=stylesheet href=a.css INTEGRITY=\"sha384-x\">");
  ValidateExpected("sri_absent", "<link rel=stylesheet href=a.css>",
                   "<link rel=stylesheet href=A.a.css.pagespeed.cf.0.css>");
}

TEST_F(CssFilterTestCustomOptions, CssPreserveUrls) {
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineCss);
  options()->SoftEnableFilterForTesting(RewriteOptions::kRewriteCss);
  options()->set_css_preserve_urls(true);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  // Verify that preserve had a chance to forbid some filters.
  EXPECT_FALSE(options()->Enabled(RewriteOptions::kInlineCss));
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);

  // The URL shouldn't change.
  ValidateNoChanges("css_preserve_urls_on", "<link rel=StyleSheet href=a.css>");

  // We should have the optimized CSS even though we didn't render the URL.
  ClearStats();
  GoogleString out_css_url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString out_css;
  EXPECT_TRUE(FetchResourceUrl(out_css_url, &out_css));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the CSS minified?
  EXPECT_EQ(kOutputStyle, out_css);
}

namespace {

const char kDirCss[] = ".a { background: url(b.png) }";
const char kDirCssMinified[] = ".a{background:url(b.png)}";

// An optimized URL for dir/a.css that is named under another directory.
GoogleString RootNamedDirCssUrl(const GoogleString& root_encoded_url) {
  GoogleString url = root_encoded_url;
  url.replace(url.find("a.css"), STATIC_STRLEN("a.css"), "dir,_a.css");
  return url;
}

}  // namespace

// A stylesheet reconstructed under a name that puts it in another directory
// is served, while pages keep using the optimized stylesheet from the input's
// own directory, whose references resolve to the same absolute URLs as the
// original's.
TEST_F(CssFilterTest, FetchFromOtherDirectoryKeepsPageStylesheet) {
  SetResponseWithDefaultHeaders("dir/a.css", kContentTypeCss, kDirCss, 100);
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(
      RootNamedDirCssUrl(Encode(kTestDomain, "cf", "0", "a.css", "css")),
      &content));

  const GoogleString page_css = Encode("dir/", "cf", "0", "a.css", "css");
  ValidateExpected("other_dir", CssLinkHref("dir/a.css"),
                   CssLinkHref(page_css));
  content.clear();
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, page_css), &content));
  EXPECT_EQ(kDirCssMinified, content);
}

// The stylesheet served in place at its own URL is the one optimized for that
// URL, also after its optimized URL was requested under a name that puts it
// in another directory.
TEST_F(CssFilterTestCustomOptions, InPlaceUnaffectedByFetchFromOtherDirectory) {
  options()->set_in_place_rewriting_enabled(true);
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SetResponseWithDefaultHeaders("dir/a.css", kContentTypeCss, kDirCss, 100);
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(
      RootNamedDirCssUrl(Encode(kTestDomain, "cf", "0", "a.css", "css")),
      &content));

  // The first in-place request serves the original and optimizes it; the
  // next one serves the optimized stylesheet.
  const GoogleString in_place_url = StrCat(kTestDomain, "dir/a.css");
  content.clear();
  EXPECT_TRUE(FetchResourceUrl(in_place_url, &content));
  EXPECT_EQ(kDirCss, content);
  content.clear();
  EXPECT_TRUE(FetchResourceUrl(in_place_url, &content));
  EXPECT_EQ(kDirCssMinified, content);
}

TEST_F(CssFilterTestCustomOptions, CssPreserveUrlsOverridingExtend) {
  std::unique_ptr<RewriteOptions> global_options(options()->NewOptions());
  global_options->EnableFilter(RewriteOptions::kExtendCacheCss);

  std::unique_ptr<RewriteOptions> vhost_options(options()->NewOptions());
  vhost_options->EnableFilter(RewriteOptions::kRewriteCss);
  vhost_options->SoftEnableFilterForTesting(RewriteOptions::kInlineCss);
  vhost_options->SoftEnableFilterForTesting(RewriteOptions::kRewriteCss);
  vhost_options->set_css_preserve_urls(true);  // This will win over ExtendCache
  options()->Merge(*global_options);
  options()->Merge(*vhost_options);

  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  // Verify that preserve had a chance to forbid some filters.
  EXPECT_FALSE(options()->Enabled(RewriteOptions::kInlineCss));
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);

  // The URL shouldn't change.
  ValidateNoChanges("css_preserve_urls_on", "<link rel=StyleSheet href=a.css>");

  // We should have the optimized CSS even though we didn't render the URL.
  ClearStats();
  GoogleString out_css_url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString out_css;
  EXPECT_TRUE(FetchResourceUrl(out_css_url, &out_css));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the CSS minified?
  EXPECT_EQ(kOutputStyle, out_css);
}

TEST_F(CssFilterTestCustomOptions, CssPreserveUrlsWithMergedCacheExtend) {
  std::unique_ptr<RewriteOptions> global_options(options()->NewOptions());
  global_options->EnableFilter(RewriteOptions::kRewriteCss);
  global_options->set_css_preserve_urls(true);

  // Because we set extend_cache at a "lower level", it takes priority
  // over preserve_css_urls and enables URL-rewriting for CSS.
  std::unique_ptr<RewriteOptions> vhost_options(options()->NewOptions());
  vhost_options->EnableFilter(RewriteOptions::kExtendCacheCss);
  options()->Merge(*global_options);
  options()->Merge(*vhost_options);

  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);

  GoogleString out_css_url = Encode(kTestDomain, "cf", "0", "a.css", "css");

  // The URL should be updated since by specifying "extend_cache_css" the user
  // has signaled its OK to change the URLS.
  ValidateExpected("css_preserve_urls_on", "<link rel=StyleSheet href=a.css>",
                   StrCat("<link rel=StyleSheet href=",
                          ExpectedUrlForCss("a", kOutputStyle), ">"));

  // We should have the optimized CSS even though we didn't render the URL.
  ClearStats();
  GoogleString out_css;
  EXPECT_TRUE(FetchResourceUrl(out_css_url, &out_css));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the CSS minified?
  EXPECT_EQ(kOutputStyle, out_css);
}

TEST_F(CssFilterTestCustomOptions, CssPreserveUrlsNoPreemptiveRewrite) {
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineCss);
  options()->set_css_preserve_urls(true);
  options()->set_in_place_preemptive_rewrite_css(false);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  // Verify that preserve had a chance to forbid some filters.
  EXPECT_FALSE(options()->Enabled(RewriteOptions::kInlineCss));
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);

  // The URL shouldn't change.
  ValidateNoChanges("css_preserve_urls_on_no_preemptive",
                    "<link rel=StyleSheet href=a.css>");

  // We should not have attempted any rewriting.
  EXPECT_EQ(0, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // But, if we fetch the optimized CSS directly, we should receive the
  // optimized version.
  ClearStats();
  GoogleString out_css_url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString out_css;
  EXPECT_TRUE(FetchResourceUrl(out_css_url, &out_css));
  EXPECT_EQ(kOutputStyle, out_css);
}

TEST_F(CssFilterTestCustomOptions, FallbackWithGzipData) {
  const char kCss[] = " hello { display: block; border: 1px solid fuchsia; }";
  options()->set_http_cache_compression_level(6);
  // Force the fallback since rewrite is taking too long" path.
  options()->set_test_instant_fetch_rewrite_deadline(true);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();

  // Store a gzipped version of the resource in the cache, through the
  // module's own fetch of it (only such entries are used as inputs).
  ResponseHeaders headers;
  DefaultResponseHeaders(kContentTypeCss, 5000, &headers);
  SetFetchResponse("http://test.com/a.css", headers, kCss);
  {
    ResourcePtr input(
        rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
            "http://test.com/a.css"));
    MockResourceCallback callback(input, server_context()->thread_system());
    input->LoadAsync(Resource::kReportFailureIfNotCacheable,
                     rewrite_driver()->request_context(), &callback);
    ASSERT_TRUE(callback.done());
    ASSERT_TRUE(callback.success());
  }
  ClearRewriteDriver();

  // Fetch with deadline exceeded. Should get uncompressed bits with proper
  // content-length. (Consistency of compression, Content-Encoding and
  // Content-Length is what's important here).
  GoogleString out_css_url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString out_css;
  ResponseHeaders out_headers;
  EXPECT_TRUE(FetchResourceUrl(out_css_url, &out_css, &out_headers));
  EXPECT_EQ(kCss, out_css);
  int64 content_length = 0;
  EXPECT_TRUE(out_headers.FindContentLength(&content_length));
  EXPECT_EQ(STATIC_STRLEN(kCss), content_length);
  EXPECT_FALSE(out_headers.IsGzipped());
  // The original went out, so no optimized response is counted.
  RewriteStats* stats = server_context()->rewrite_stats();
  EXPECT_EQ(0, stats->css_served_original_bytes()->Get());
  EXPECT_EQ(0, stats->css_served_optimized_bytes()->Get());
}

// With the HTTP cache storing compressed copies (HttpCacheCompressionLevel
// above zero), .pagespeed. stylesheets requested by a client that accepts
// gzip must come back consistent: the declared coding is the body's coding,
// a Content-Length is the number of bytes sent, and the decoded body is the
// stylesheet.
class CssFilterGzipConsistencyTest : public CssFilterTestCustomOptions {
 protected:
  // Fetches `url` as a client that sends "Accept-Encoding: gzip" (or, with
  // `accept_gzip` false, no Accept-Encoding), checks the response is
  // consistent, and returns the decoded body in `decoded` and whether the
  // body was gzip in `gzipped`. Returns whether the fetch succeeded.
  bool FetchConsistent(const GoogleString& url, bool accept_gzip,
                       GoogleString* decoded, bool* gzipped = nullptr) {
    RequestHeaders request_headers;
    PopulateRequestHeaders(&request_headers);
    if (accept_gzip) {
      request_headers.Replace(HttpAttributes::kAcceptEncoding,
                              HttpAttributes::kGzip);
    } else {
      request_headers.RemoveAll(HttpAttributes::kAcceptEncoding);
    }
    rewrite_driver()->SetRequestHeaders(request_headers);
    GoogleString raw;
    StringAsyncFetch async_fetch(rewrite_driver()->request_context(), &raw);
    async_fetch.set_request_headers(&request_headers);
    ResponseHeaders response;
    async_fetch.set_response_headers(&response);
    bool fetched = rewrite_driver()->FetchResource(url, &async_fetch);
    rewrite_driver()->WaitForShutDown();
    ClearRewriteDriver();
    EXPECT_EQ(fetched, async_fetch.done());
    if (!fetched || !async_fetch.success()) {
      return false;
    }
    int64 content_length = 0;
    if (response.FindContentLength(&content_length)) {
      EXPECT_EQ(static_cast<int64>(raw.size()), content_length)
          << "Content-Length is not the number of bytes sent for " << url;
    }
    // Some servers frame the response with this length instead.
    if (async_fetch.content_length_known()) {
      EXPECT_EQ(static_cast<int64>(raw.size()), async_fetch.content_length())
          << "the length passed on is not the number of bytes sent for " << url;
    }
    decoded->clear();
    if (gzipped != nullptr) {
      *gzipped = response.IsGzipped();
    }
    if (response.IsGzipped()) {
      EXPECT_TRUE(accept_gzip) << "gzip sent to a client without gzip";
      StringWriter writer(decoded);
      EXPECT_TRUE(GzipInflater::Inflate(raw, GzipInflater::kGzip, &writer))
          << "labelled gzip but the body is not gzip for " << url;
    } else {
      *decoded = raw;
    }
    return true;
  }

  bool FetchAcceptingGzip(const GoogleString& url, GoogleString* decoded) {
    return FetchConsistent(url, true, decoded);
  }

  // How many times a rewrite of a stylesheet was attempted and found it over
  // CssParseMaxBytes; flat once the failure is remembered.
  int64 ParseMaxBytesExceeded() {
    return statistics()->GetVariable(CssFilter::kParseMaxBytesExceeded)->Get();
  }

  static GoogleString WithoutWhitespace(StringPiece in) {
    GoogleString out;
    for (char c : in) {
      if (!IsHtmlSpace(c)) {
        out.push_back(c);
      }
    }
    return out;
  }

  // Puts `css` at `url` and loads it once, so the HTTP cache holds the
  // compressed copy the module's own fetch stores.
  void SeedCompressedInput(const GoogleString& url, StringPiece css) {
    ResponseHeaders headers;
    DefaultResponseHeaders(kContentTypeCss, 5000, &headers);
    SetFetchResponse(url, headers, css);
    ResourcePtr input(
        rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
            url));
    MockResourceCallback callback(input, server_context()->thread_system());
    input->LoadAsync(Resource::kReportFailureIfNotCacheable,
                     rewrite_driver()->request_context(), &callback);
    ASSERT_TRUE(callback.done());
    ASSERT_TRUE(callback.success());
    ClearRewriteDriver();
  }
};

// The rewrite fails (here: the stylesheet is over CssParseMaxBytes), so the
// original stylesheet is served in its place, from the compressed cache
// entry, on the first request and on the requests after it.
TEST_F(CssFilterGzipConsistencyTest, FailedRewriteServesAConsistentOriginal) {
  GoogleString css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { color: red; }\n");
  }
  options()->set_http_cache_compression_level(6);
  options()->set_css_parse_max_bytes(64);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css);

  const GoogleString url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    GoogleString decoded;
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded));
    EXPECT_EQ(css, decoded);
  }
  // Only the first request tried the rewrite; the others served the
  // remembered failure's original from the cache.
  EXPECT_EQ(1, ParseMaxBytesExceeded());
}

TEST(LargeStylesheetShareTest, OnlySoManyBytesAtOnce) {
  using Share = CssFilter::LargeStylesheetShare;
  {
    Share huge, large, small;
    EXPECT_TRUE(huge.Take(3 * Share::kMaxBytesAtOnce));  // It is alone.
    EXPECT_FALSE(large.Take(Share::kMinBytes));
    EXPECT_TRUE(small.Take(Share::kMinBytes - 1));
  }
  Share half, other_half, one_more;
  EXPECT_TRUE(half.Take(Share::kMaxBytesAtOnce / 2));
  EXPECT_TRUE(other_half.Take(Share::kMaxBytesAtOnce / 2));
  EXPECT_FALSE(one_more.Take(Share::kMinBytes));
}

// While other requests rewrite as many large stylesheets as may be in memory,
// one more is served complete as it is. That is not remembered.
TEST_F(CssFilterTest, LargeStylesheetWaitsForOthers) {
  GoogleString css;
  for (int i = 0; css.size() < CssFilter::LargeStylesheetShare::kMinBytes;
       ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), "  { color: red; }\n");
  }
  SetResponseWithDefaultHeaders("large.css", kContentTypeCss, css, 100);
  SetResponseWithDefaultHeaders("small.css", kContentTypeCss,
                                "a  { color: red; }", 100);
  const GoogleString large = Encode(kTestDomain, "cf", "0", "large.css", "css");
  const GoogleString small = Encode(kTestDomain, "cf", "0", "small.css", "css");
  GoogleString content;
  {
    CssFilter::LargeStylesheetShare others;
    ASSERT_TRUE(others.Take(CssFilter::LargeStylesheetShare::kMaxBytesAtOnce));
    for (int i = 0; i < 2; ++i) {
      EXPECT_TRUE(FetchResourceUrl(large, &content));
      EXPECT_TRUE(css == content) << content.size();
    }
    EXPECT_TRUE(FetchResourceUrl(small, &content));
    EXPECT_EQ("a{color:red}", content);
  }
  Variable* put_off = statistics()->GetVariable(CssFilter::kLargePutOff);
  EXPECT_EQ(2, put_off->Get());
  // Each request gives its share back.
  for (int i = 0; i < 2; ++i) {
    EXPECT_TRUE(FetchResourceUrl(large, &content));
    EXPECT_TRUE(content.starts_with(".rule0{color:red}.rule1{color:red}"));
  }
  EXPECT_EQ(2, put_off->Get());
}

// As above, but the stylesheet's resources are mapped to another domain, so
// its relative URLs are corrected on the way out and the body is longer than
// the stored original. Gzip and plain clients get the same stylesheet.
TEST_F(CssFilterGzipConsistencyTest,
       FailedRewriteWithCorrectedUrlsIsConsistent) {
  GoogleString css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { background: url(i",
              IntegerToString(i), ".png); }\n");
  }
  GoogleString expected;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&expected, ".rule", IntegerToString(i),
              " { background: url(http://cdn.example.com/i", IntegerToString(i),
              ".png); }\n");
  }
  options()->set_http_cache_compression_level(6);
  options()->set_css_parse_max_bytes(64);
  options()->EnableFilter(RewriteOptions::kRewriteDomains);
  options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      "http://cdn.example.com", kTestDomain, message_handler());
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css);

  const GoogleString url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    GoogleString decoded;
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded));
    EXPECT_EQ(expected, decoded);
  }
}

// With a URL naming scheme that serves resources under another host and
// path, the original's relative URLs are made absolute on the way out. After
// the first request the failed rewrite is remembered and the original is
// served from the compressed cache entry; gzip and plain clients still get
// the same corrected stylesheet, with headers that describe it.
class CssFilterGzipConsistencyUrlNamerTest
    : public CssFilterGzipConsistencyTest {
 public:
  CssFilterGzipConsistencyUrlNamerTest() { SetUseTestUrlNamer(true); }
};

TEST_F(CssFilterGzipConsistencyUrlNamerTest,
       RememberedFailureServesCorrectedUrlsToEveryClient) {
  GoogleString css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { background: url(i",
              IntegerToString(i), ".png); }\n");
  }
  options()->set_http_cache_compression_level(6);
  options()->set_css_parse_max_bytes(64);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css);

  const GoogleString url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString first;
  for (int i = 0; i < 5; ++i) {
    SCOPED_TRACE(i);
    GoogleString decoded;
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded));
    if (i == 0) {
      first = decoded;
      EXPECT_NE(css, first);
      for (int j = 0; j < 64; ++j) {
        EXPECT_TRUE(StringPiece(first).find(
                        StrCat("url(http://test.com/i", IntegerToString(j),
                               ".png)")) != StringPiece::npos)
            << j;
      }
    } else {
      EXPECT_EQ(first, decoded);
    }
  }
  // Only the first request tried the rewrite.
  EXPECT_EQ(1, ParseMaxBytesExceeded());
}

// A minified combination of two stylesheets, requested under a combination
// hash that is not the current one, repeatedly, with both inputs in the
// compressed cache.
TEST_F(CssFilterGzipConsistencyTest, MismatchedCombinationIsConsistent) {
  GoogleString css_a;
  GoogleString css_b;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css_a, ".a", IntegerToString(i), " { color: red; }\n");
    StrAppend(&css_b, ".b", IntegerToString(i), " { color: blue; }\n");
  }
  options()->set_http_cache_compression_level(6);
  options()->EnableFilter(RewriteOptions::kCombineCss);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css_a);
  SeedCompressedInput("http://test.com/b.css", css_b);

  GoogleString expected;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&expected, ".a", IntegerToString(i), "{color:red}");
  }
  for (int i = 0; i < 64; ++i) {
    StrAppend(&expected, ".b", IntegerToString(i), "{color:#00f}");
  }
  const GoogleString url =
      Encode(kTestDomain, "cf", "0",
             Encode("", "cc", "1", MultiUrl("a.css", "b.css"), "css"), "css");
  for (int i = 0; i < 3; ++i) {
    SCOPED_TRACE(i);
    GoogleString decoded;
    ASSERT_TRUE(FetchAcceptingGzip(url, &decoded));
    // Minified or not, the content is the two stylesheets, in order.
    if (decoded != expected) {
      EXPECT_EQ(WithoutWhitespace(StrCat(css_a, css_b)),
                WithoutWhitespace(decoded));
    }
  }
}

// A stylesheet requested under a hash that is not the current one, and under
// a name that puts it one directory above its input, is answered from what
// the cache holds, with its relative URLs corrected for the directory it is
// served from, so the body is longer than the stored one. The response
// declares, and passes on, the length of the body it sends: for clients with
// and without gzip, both for a stylesheet the filter optimized and for one it
// could not.
TEST_F(CssFilterGzipConsistencyTest,
       OtherDirectoryFallbackDeclaresTheSentLength) {
  const GoogleString small_css = ".a { background: url(i.png) }\n";
  GoogleString large_css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&large_css, ".r", IntegerToString(i), " { background: url(i",
              IntegerToString(i), ".png) }\n");
  }
  options()->set_http_cache_compression_level(6);
  // The small stylesheet is optimized; the large one is over the limit, so
  // its original is served in its place.
  options()->set_css_parse_max_bytes(256);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();

  const struct {
    const char* leaf;
    const GoogleString* css;
  } kCases[] = {{"small.css", &small_css}, {"large.css", &large_css}};
  for (const auto& c : kCases) {
    SCOPED_TRACE(c.leaf);
    SeedCompressedInput(StrCat(kTestDomain, "dir/", c.leaf), *c.css);
    // Its own optimized URL first, so the cache holds the outcome.
    GoogleString decoded;
    ASSERT_TRUE(FetchAcceptingGzip(
        StrCat(kTestDomain, Encode("dir/", "cf", "0", c.leaf, "css")),
        &decoded));

    const GoogleString leaf = c.leaf;
    GoogleString url = Encode(kTestDomain, "cf", "1", leaf, "css");
    url.replace(url.find(leaf), leaf.size(), StrCat("dir,_", leaf));
    for (int i = 0; i < 4; ++i) {
      SCOPED_TRACE(i);
      ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded));
      EXPECT_NE(StringPiece::npos, StringPiece(decoded).find("url(dir/i"))
          << decoded;
      EXPECT_EQ(StringPiece::npos, StringPiece(decoded).find("url(i"))
          << decoded;
    }
  }
}

// The sizes of optimized stylesheets sent (css_served_original_bytes and
// css_served_optimized_bytes) for responses that leave through the
// stylesheet's own fallback write, which may correct URLs on the way out.
class CssServedSavingsFallbackTest : public CssFilterGzipConsistencyTest {
 protected:
  struct Served {
    int64 original;
    int64 optimized;
  };

  Served CssServed() {
    RewriteStats* stats = server_context()->rewrite_stats();
    // Nothing here is an image or a script.
    EXPECT_EQ(0, stats->image_served_original_bytes()->Get());
    EXPECT_EQ(0, stats->javascript_served_original_bytes()->Get());
    return Served{stats->css_served_original_bytes()->Get(),
                  stats->css_served_optimized_bytes()->Get()};
  }
};

// A stylesheet requested under a hash that is not the current one, and under
// a name that puts it one directory above its input, has its relative URLs
// corrected on the way out, so the body sent is longer than the optimized
// one in the cache.  The optimized side of what is counted is the body that
// was sent; the original side is the size of the file it was made from.  A
// stylesheet the filter could not optimize is answered with its original,
// corrected the same way, and adds nothing.
TEST_F(CssServedSavingsFallbackTest, CorrectedUrlsCountTheBodySent) {
  const GoogleString small_css = ".a { background: url(i.png) }\n";
  GoogleString large_css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&large_css, ".r", IntegerToString(i), " { background: url(i",
              IntegerToString(i), ".png) }\n");
  }
  options()->set_http_cache_compression_level(6);
  options()->set_css_parse_max_bytes(256);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();

  // The optimized one.
  SeedCompressedInput(StrCat(kTestDomain, "dir/small.css"), small_css);
  GoogleString optimized;
  ASSERT_TRUE(FetchAcceptingGzip(
      StrCat(kTestDomain, Encode("dir/", "cf", "0", "small.css", "css")),
      &optimized));
  const int64 original_size = small_css.size();
  Served served = CssServed();
  EXPECT_EQ(original_size, served.original);
  EXPECT_EQ(static_cast<int64>(optimized.size()), served.optimized);

  GoogleString url = Encode(kTestDomain, "cf", "1", "small.css", "css");
  url.replace(url.find("small.css"), strlen("small.css"), "dir,_small.css");
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    GoogleString sent;
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &sent));
    EXPECT_NE(StringPiece::npos, StringPiece(sent).find("url(dir/i")) << sent;
    EXPECT_GT(sent.size(), optimized.size());
    const Served now = CssServed();
    EXPECT_EQ(original_size, now.original - served.original);
    EXPECT_EQ(static_cast<int64>(sent.size()),
              now.optimized - served.optimized);
    served = now;
  }

  // The one that is not optimized.
  SeedCompressedInput(StrCat(kTestDomain, "dir/large.css"), large_css);
  GoogleString decoded;
  ASSERT_TRUE(FetchAcceptingGzip(
      StrCat(kTestDomain, Encode("dir/", "cf", "0", "large.css", "css")),
      &decoded));
  url = Encode(kTestDomain, "cf", "1", "large.css", "css");
  url.replace(url.find("large.css"), strlen("large.css"), "dir,_large.css");
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded));
    EXPECT_NE(StringPiece::npos, StringPiece(decoded).find("url(dir/i"))
        << decoded;
  }
  const Served after = CssServed();
  EXPECT_EQ(served.original, after.original);
  EXPECT_EQ(served.optimized, after.optimized);
}

// A stylesheet requested under a hash that is not the current one, with no
// URL to correct, is answered with the optimized output as the cache holds
// it: the compressed copy for a client that accepts gzip.  Both sides of
// what is counted are sizes before compression, whichever copy went out.
TEST_F(CssServedSavingsFallbackTest, StoredCopyCountsSizesBeforeCompression) {
  GoogleString css;
  GoogleString minified;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { color: red; }\n");
    StrAppend(&minified, ".rule", IntegerToString(i), "{color:red}");
  }
  options()->set_http_cache_compression_level(6);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css);

  // Its own URL first, so the cache holds the optimized output.
  GoogleString decoded;
  ASSERT_TRUE(FetchAcceptingGzip(Encode(kTestDomain, "cf", "0", "a.css", "css"),
                                 &decoded));
  EXPECT_EQ(minified, decoded);
  const int64 original_size = css.size();
  const int64 optimized_size = minified.size();
  Served served = CssServed();
  EXPECT_EQ(original_size, served.original);
  EXPECT_EQ(optimized_size, served.optimized);

  const GoogleString url = Encode(kTestDomain, "cf", "1", "a.css", "css");
  bool sent_gzip = false;
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(i);
    bool gzipped = false;
    ASSERT_TRUE(FetchConsistent(url, (i % 2) == 0, &decoded, &gzipped));
    EXPECT_EQ(minified, decoded);
    sent_gzip |= gzipped;
    const Served now = CssServed();
    EXPECT_EQ(original_size, now.original - served.original);
    EXPECT_EQ(optimized_size, now.optimized - served.optimized);
    served = now;
  }
  // The case this test is for was among them.
  EXPECT_TRUE(sent_gzip);
}

// A compressed copy that cannot be inflated is sent as the cache holds it,
// with the headers that describe it.  The response is still the stored
// optimized output, and it counts with the sizes stored with it.
TEST_F(CssServedSavingsFallbackTest, CopyThatCannotBeInflatedCountsAsStored) {
  GoogleString css;
  GoogleString minified;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { color: red; }\n");
    StrAppend(&minified, ".rule", IntegerToString(i), "{color:red}");
  }
  options()->set_http_cache_compression_level(6);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  SeedCompressedInput("http://test.com/a.css", css);

  const GoogleString own_url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString decoded;
  ASSERT_TRUE(FetchAcceptingGzip(own_url, &decoded));
  EXPECT_EQ(minified, decoded);

  // Replace the body of the stored output with bytes that start like gzip
  // and are not, keeping the size record.
  HTTPValue value;
  ResponseHeaders stored;
  ASSERT_EQ(HTTPCache::kFound,
            HttpBlockingFind(own_url, http_cache(), &value, &stored).status);
  ASSERT_TRUE(stored.HasSizeRecord());
  GoogleString broken("\x1f\x8b");
  broken.append(40, 'x');
  stored.Replace(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  stored.SetContentLength(broken.size());
  stored.ComputeCaching();
  http_cache()->Put(own_url, rewrite_driver()->CacheFragment(),
                    RequestHeaders::Properties(),
                    ResponseHeaders::GetVaryOption(options()->respect_vary()),
                    &stored, broken, message_handler());
  const Served before = CssServed();

  RequestHeaders request_headers;
  PopulateRequestHeaders(&request_headers);
  request_headers.Replace(HttpAttributes::kAcceptEncoding,
                          HttpAttributes::kGzip);
  rewrite_driver()->SetRequestHeaders(request_headers);
  GoogleString raw;
  StringAsyncFetch async_fetch(rewrite_driver()->request_context(), &raw);
  async_fetch.set_request_headers(&request_headers);
  ResponseHeaders response;
  async_fetch.set_response_headers(&response);
  ASSERT_TRUE(rewrite_driver()->FetchResource(
      Encode(kTestDomain, "cf", "1", "a.css", "css"), &async_fetch));
  rewrite_driver()->WaitForShutDown();
  ClearRewriteDriver();
  ASSERT_TRUE(async_fetch.success());
  EXPECT_EQ(broken, raw);
  EXPECT_TRUE(response.IsGzipped());

  const Served after = CssServed();
  EXPECT_EQ(static_cast<int64>(css.size()), after.original - before.original);
  EXPECT_EQ(static_cast<int64>(minified.size()),
            after.optimized - before.optimized);
}

// When a rewrite is remembered as not applicable, its input is looked up in
// the cache and sent in its place.  That entry is counted exactly when it
// carries a size record, under the record's filter and with its sizes: this
// is how an input that is itself an optimized output would count there, and
// why an ordinary original, which has no record, does not.  The record is
// planted here; no filter writes one for a plain input.
TEST_F(CssServedSavingsFallbackTest, RememberedOriginalCountsOnlyWithARecord) {
  GoogleString css;
  for (int i = 0; i < 64; ++i) {
    StrAppend(&css, ".rule", IntegerToString(i), " { color: red; }\n");
  }
  options()->set_css_parse_max_bytes(64);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssFilterTest::SetUp();
  const GoogleString input_url = "http://test.com/a.css";
  SeedCompressedInput(input_url, css);

  const GoogleString url = Encode(kTestDomain, "cf", "0", "a.css", "css");
  GoogleString decoded;
  // The first request tries the rewrite; the ones after it are answered
  // from the cache with the original.  None of them counts.
  for (int i = 0; i < 3; ++i) {
    ASSERT_TRUE(FetchConsistent(url, false, &decoded));
    EXPECT_EQ(css, decoded);
  }
  EXPECT_EQ(1, ParseMaxBytesExceeded());
  Served served = CssServed();
  EXPECT_EQ(0, served.original);
  EXPECT_EQ(0, served.optimized);

  // The same entry with a size record.
  HTTPValue value;
  ResponseHeaders stored;
  ASSERT_EQ(HTTPCache::kFound,
            HttpBlockingFind(input_url, http_cache(), &value, &stored).status);
  ASSERT_FALSE(stored.HasSizeRecord());
  ResponseHeaders::SizeRecord record;
  record.original_size = css.size() + 1000;
  record.optimized_size = css.size();
  record.filter_id = RewriteOptions::kCssFilterId;
  stored.SetSizeRecord(record);
  StringPiece stored_body;
  ASSERT_TRUE(value.ExtractContents(&stored_body));
  HTTPValue with_record;
  with_record.SetHeaders(&stored);
  with_record.Write(stored_body, message_handler());
  http_cache()->PutFetchedInput(
      input_url, rewrite_driver()->CacheFragment(),
      RequestHeaders::Properties(),
      rewrite_driver()->options()->ComputeHttpOptions(), &with_record,
      message_handler());

  ASSERT_TRUE(FetchConsistent(url, false, &decoded));
  EXPECT_EQ(css, decoded);
  EXPECT_EQ(1, ParseMaxBytesExceeded());
  served = CssServed();
  EXPECT_EQ(record.original_size, served.original);
  EXPECT_EQ(record.optimized_size, served.optimized);
}

// A stylesheet built for a request that names another hash, with its URLs
// mapped to another domain: the response counts with the size of the body
// sent, when it is built and when it comes from the cache.
TEST_F(CssFilterTest, ServingFallbackCountsTheBodySent) {
  const char css_input[] =
      "@import url(x.ss);\n"
      "body { background: url(a.png); }\n";
  const char expected_output[] =
      "@import url(http://cdn.example.com/x.ss);"
      "body{background:url(http://cdn.example.com/a.png)}";

  UseMd5Hasher();
  options()->ClearSignatureForTesting();
  options()->SetRewriteLevel(RewriteOptions::kPassThrough);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kRewriteDomains);
  options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      "http://cdn.example.com", kTestDomain, message_handler());
  server_context()->ComputeSignature(options());
  SetResponseWithDefaultHeaders("foo.css", kContentTypeCss, css_input, 100);

  const GoogleString url =
      Encode(kTestDomain, "cf", "0" /* wrong hash */, "foo.css", "css");
  RewriteStats* stats = server_context()->rewrite_stats();
  for (int i = 1; i <= 2; ++i) {
    SCOPED_TRACE(i);
    TestFallbackFetch(url, expected_output);
    EXPECT_EQ(i * static_cast<int64>(STATIC_STRLEN(css_input)),
              stats->css_served_original_bytes()->Get());
    EXPECT_EQ(i * static_cast<int64>(STATIC_STRLEN(expected_output)),
              stats->css_served_optimized_bytes()->Get());
  }
}

// Builds a stylesheet of exactly `size` bytes out of numbered rulesets and
// trailing whitespace, and stores its minified form in `minified`.
GoogleString MakeCssOfSize(int64 size, GoogleString* minified) {
  GoogleString css;
  minified->clear();
  for (int i = 0;; ++i) {
    const GoogleString name = StrCat(".r", IntegerToString(i));
    const GoogleString rule = StrCat(name, " { color: red }\n");
    if (static_cast<int64>(css.size() + rule.size()) > size) {
      break;
    }
    StrAppend(&css, rule);
    StrAppend(minified, name, "{color:red}");
  }
  css.append(size - css.size(), ' ');
  CHECK_EQ(size, static_cast<int64>(css.size()));
  return css;
}

class CssFilterParseMaxBytesTest : public CssFilterTest {
 protected:
  static constexpr int64 kParseMaxBytes = 4096;

  void SetUp() override {
    CssFilterTest::SetUp();
    options()->ClearSignatureForTesting();
    options()->set_css_parse_max_bytes(kParseMaxBytes);
    server_context()->ComputeSignature(options());
    num_parse_max_bytes_exceeded_ =
        statistics()->GetVariable(CssFilter::kParseMaxBytesExceeded);
  }

  Variable* num_parse_max_bytes_exceeded_;
};

TEST_F(CssFilterParseMaxBytesTest, DefaultIsTwoMebibytes) {
  EXPECT_EQ(2 * 1024 * 1024, RewriteOptions::kDefaultCssParseMaxBytes);
  RewriteOptions defaults(factory()->thread_system());
  EXPECT_EQ(RewriteOptions::kDefaultCssParseMaxBytes,
            defaults.css_parse_max_bytes());
}

TEST_F(CssFilterParseMaxBytesTest, ExternalOverBoundIsLeftAlone) {
  GoogleString minified;
  const GoogleString css = MakeCssOfSize(kParseMaxBytes + 1, &minified);
  ValidateRewriteExternalCss("over_bound", css, css, kExpectNoChange);
  EXPECT_EQ(1, num_parse_max_bytes_exceeded_->Get());
}

TEST_F(CssFilterParseMaxBytesTest, ExternalAtBoundIsRewritten) {
  GoogleString minified;
  const GoogleString css = MakeCssOfSize(kParseMaxBytes, &minified);
  ValidateRewriteExternalCss("at_bound", css, minified, kExpectSuccess);
  EXPECT_EQ(0, num_parse_max_bytes_exceeded_->Get());
}

TEST_F(CssFilterParseMaxBytesTest, InlineOverBoundIsLeftAlone) {
  GoogleString minified;
  const GoogleString css = MakeCssOfSize(kParseMaxBytes + 1, &minified);
  ValidateRewriteInlineCss("over_bound", css, css, kExpectNoChange);
  EXPECT_EQ(1, num_parse_max_bytes_exceeded_->Get());
}

TEST_F(CssFilterParseMaxBytesTest, InlineAtBoundIsRewritten) {
  GoogleString minified;
  const GoogleString css = MakeCssOfSize(kParseMaxBytes, &minified);
  ValidateRewriteInlineCss("at_bound", css, minified, kExpectSuccess);
  EXPECT_EQ(0, num_parse_max_bytes_exceeded_->Get());
}

// A style attribute of `size` bytes: a declaration then spaces.
static GoogleString MakeDeclarationsOfSize(int64 size) {
  GoogleString decls = "color: red;";
  decls.append(size - decls.size(), ' ');
  return decls;
}

TEST_F(CssFilterParseMaxBytesTest, StyleAttributeOverBoundIsLeftAlone) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());
  const GoogleString html =
      StrCat("<div style='", MakeDeclarationsOfSize(kParseMaxBytes + 1), "'/>");
  ValidateNoChanges("attribute_over_bound", html);
  EXPECT_EQ(1, num_parse_max_bytes_exceeded_->Get());
  EXPECT_EQ(0, num_blocks_rewritten_->Get());
  EXPECT_EQ(0, num_parse_failures_->Get());
}

TEST_F(CssFilterParseMaxBytesTest, StyleAttributeAtBoundIsRewritten) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());
  const GoogleString html =
      StrCat("<div style='", MakeDeclarationsOfSize(kParseMaxBytes), "'/>");
  ValidateExpected("attribute_at_bound", html, "<div style='color:red'/>");
  EXPECT_EQ(0, num_parse_max_bytes_exceeded_->Get());
  EXPECT_EQ(1, num_blocks_rewritten_->Get());
}

TEST_F(CssFilterParseMaxBytesTest, OverBoundSkipsFallbackRewriting) {
  // Unparseable CSS would normally have its URLs rewritten by the fallback
  // path; over the bound it is not looked at at all.
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kFallbackRewriteCssUrls);
  server_context()->ComputeSignature(options());
  GoogleString minified;
  const GoogleString css =
      StrCat(MakeCssOfSize(kParseMaxBytes - 4, &minified), " div{");
  ASSERT_EQ(kParseMaxBytes + 1, static_cast<int64>(css.size()));
  ValidateRewriteExternalCss("over_bound_fallback", css, css, kExpectNoChange);
  EXPECT_EQ(1, num_parse_max_bytes_exceeded_->Get());
}

TEST_F(CssFilterTest, DefaultBoundLeavesLargeStylesheetAlone) {
  Variable* exceeded =
      statistics()->GetVariable(CssFilter::kParseMaxBytesExceeded);
  GoogleString minified;
  const GoogleString css =
      MakeCssOfSize(RewriteOptions::kDefaultCssParseMaxBytes + 1, &minified);
  ValidateRewriteExternalCss("over_default", css, css, kExpectNoChange);
  EXPECT_EQ(1, exceeded->Get());
}

TEST_F(CssFilterTest, LinkHrefCaseInsensitive) {
  // Make sure we check rel value case insensitively.
  // http://github.com/apache/incubator-pagespeed-mod/issues/354
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss, kInputStyle, 100);
  ValidateExpected("case_insensitive", "<link rel=StyleSheet href=a.css>",
                   StrCat("<link rel=StyleSheet href=",
                          ExpectedUrlForCss("a", kOutputStyle), ">"));
}

TEST_F(CssFilterTest, UrlTooLong) {
  DebugWithMessage("<!--Rewritten URL segment too long.-->");

  // Make the filename maximum size, so we cannot rewrite it.
  // -4 because .css will be appended.
  GoogleString filename(options()->max_url_segment_size() - 4, 'z');
  // If filename wasn't too long, this would be rewritten (like in
  // SimpleRewriteCssTest).
  ValidateRewriteExternalCss(filename, kInputStyle, kInputStyle,
                             kExpectNoChange);
}

// Make sure we can deal with 0 character nodes between open and close of style.
TEST_F(CssFilterTest, RewriteEmptyCssTest) {
  // Note: We must check stats ourselves because, for technical reasons,
  // empty inline styles are not treated as being rewritten at all.
  ValidateRewriteInlineCss("rewrite_empty_css-inline", "", "",
                           kExpectSuccess | kNoStatCheck);
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
  EXPECT_EQ(0, num_blocks_rewritten_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
  EXPECT_EQ(0, num_parse_failures_->Get());

  ValidateRewriteExternalCss("rewrite_empty_css-external", "", "",
                             kExpectFailure | kNoStatCheck);
  EXPECT_EQ(0, total_bytes_saved_->Get());
  EXPECT_EQ(0, num_parse_failures_->Get());
}

// Regression test for a "</style>" breakout XSS. When rewrite_css minifies an
// inline <style>, the CSS parser decodes hex escapes ("\3C" -> '<') and the
// serializer (Css::EscapeString) does not re-escape '<', '>' or '/'. A crafted
// content string such as "\3C/style\3E\3Cscript\3E..." -- inert as authored --
// would otherwise serialize to a literal "</style><script>...", breaking out of
// the inline <style> element (stored/reflected XSS). The inline optimization
// must be abandoned (element left unchanged) so the escaped text stays inert.
TEST_F(CssFilterTest, DoesNotBreakOutOfInlineStyleViaEscapedClosingTag) {
  const char kEvilCss[] =
      "a::after{content:\"\\3C/style\\3E\\3Cscript\\3Ealert(1)"
      "\\3C/script\\3E\"}";
  GoogleString html = StrCat("<head><style>", kEvilCss, "</style></head>");
  Parse("escaped_style_breakout", html);
  // The rewritten HTML must not contain a live </style> breakout, nor a bare
  // <script> materialized from the decoded CSS content string.
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("</style><script"))
      << output_buffer_;
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("<script>alert"))
      << output_buffer_;
}

// CSS that could read as markup after a rewrite is left as it was.
TEST_F(CssFilterTest, InlineStyleDoesNotGainLiteralMarkup) {
  ValidateNoChanges("selector",
                    "<style>li[title=\"1\\3C 2\\3E 0\"]{color:blue}</style>");
  ValidateExpected("charset", "<style>@charset \"\\3Cpre\";</style>",
                   "<style></style>");
  ValidateNoChanges("id_start_escape", "<style>#\\3Cnav{margin:2px}</style>");
}

// Browsers ignore an @charset that is not written exactly as it should be.
TEST_F(CssFilterTest, CharsetWithoutEffectIsDropped) {
  ValidateRewrite("no_quotes", "@charset utf-8;", "", kExpectSuccess);
  ValidateRewrite("single_quotes", "@charset 'utf-8'", "", kExpectSuccess);
}

// An inline <style> without markup characters is still minified.
TEST_F(CssFilterTest, InlineStyleWithoutMarkupIsMinified) {
  ValidateExpected("plain",
                   "<style>\tp ,\n\nem\t{\tmargin :\t0 ;\n\n}\t</style>",
                   "<style>p,em{margin:0}</style>");
}

// Browsers end a <noscript> (when they run scripts), <noembed> or
// <noframes> at an end tag of its name inside a <style> or a style
// attribute, so that CSS is not CSS to them.  The parser passes it and the
// rest of the page through as text, unchanged; a <style> before it is still
// minified.
TEST_F(CssFilterTest, CssHoldingANoscriptEndTagStays) {
  static const char kCss[] = "\tp ,\n\nem\t{\tmargin :\t0 ;\n\n}\t";
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    const GoogleString rest = StrCat(
        "<", tag, "><style>", kCss, "/*</", tag, "><textarea>*/</style></",
        tag, StrCat("><base href=x></textarea><style>", kCss, "</style>"));
    ValidateExpected(StrCat("hidden_end_style_", tag),
                     StrCat("<style>", kCss, "</style>", rest),
                     StrCat("<style>p,em{margin:0}</style>", rest));
    ValidateNoChanges(StrCat("hidden_end_style_attribute_", tag),
                      StrCat("<", tag, "><div style='margin : 0 ;/*</", tag,
                             "><textarea>*/'></div></", tag,
                             "><base href=x></textarea>"));
  }
}

// An SVG or MathML style element is not an HTML style element, so its text is
// not rewritten as CSS; an HTML style inside an integration point is.
TEST_F(CssFilterTest, ForeignStyleIsNotRewrittenAsCss) {
  static const char kCss[] = "\tp ,\n\nem\t{\tmargin :\t0 ;\n\n}\t";
  ValidateNoChanges("svg", StrCat("<svg><style>", kCss, "</style></svg>"));
  ValidateNoChanges("math", StrCat("<math><style>", kCss, "</style></math>"));
  ValidateExpected("foreign_object",
                   StrCat("<svg><foreignObject><style>", kCss,
                          "</style></foreignObject></svg>"),
                   "<svg><foreignObject><style>p,em{margin:0}</style></"
                   "foreignObject></svg>");
}

// Make sure we allow rewriting to empty output (ex: input all commented out).
TEST_F(CssFilterTest, EmptyOutput) {
  ValidateRewrite("empty_output", "/* body { background: blue; } */\n", "",
                  kExpectSuccess);
}

TEST_F(CssFilterTest, TransitionTimeUnits) {
  // TODO(jmarantz): the 'after' CSS is not well minified.  We should strip
  // the spaces around the comma.
  ValidateRewrite("transition_time", "foo {  -moz-transition-delay: 0s, 0s; }",
                  "foo{-moz-transition-delay:0s , 0s}", kExpectSuccess);
}

// Make sure we do not recompute external CSS when re-processing an already
// handled page.
TEST_F(CssFilterTest, RewriteRepeated) {
  // ValidateRewriteExternalCssUrl calls FetchResourceUrl, which resets
  // the request context on rewrite_driver_. So we can test changes to the log
  // record, we keep a (ref counted) pointer to the request context before
  // running the validate.
  // TODO(marq): Make this not necessary by folding log validation into
  // ValidateWithStats().
  RequestContextPtr rctx = rewrite_driver()->request_context();
  rctx->log_record()->SetAllowLoggingUrls(true);
  ValidateRewriteExternalCss("rep", " div { } ", "div{}", kExpectSuccess);
  int inserts_before = lru_cache()->num_inserts();
  EXPECT_EQ(1, num_blocks_rewritten_->Get());  // for factory_
  EXPECT_EQ(1, num_uses_->Get());
  {
    ScopedMutex lock(rctx->log_record()->mutex());
    EXPECT_STREQ("cf", rctx->log_record()->AppliedRewritersString());
  }
  VerifyRewriterInfoEntry(rctx->log_record(), "cf", 0, 0, 1, 1,
                          "http://test.com/rep.css");
  ResetStats();

  rctx.reset(rewrite_driver()->request_context());
  rctx->log_record()->SetAllowLoggingUrls(true);
  ValidateRewriteExternalCss("rep", " div { } ", "div{}",
                             kExpectSuccess | kNoStatCheck);
  int inserts_after = lru_cache()->num_inserts();
  EXPECT_EQ(0, lru_cache()->num_identical_reinserts());
  EXPECT_EQ(inserts_before, inserts_after);
  EXPECT_EQ(0, num_blocks_rewritten_->Get());
  EXPECT_EQ(1, num_uses_->Get());
  {
    ScopedMutex lock(rctx->log_record()->mutex());
    EXPECT_STREQ("cf", rctx->log_record()->AppliedRewritersString());
  }
  VerifyRewriterInfoEntry(rctx->log_record(), "cf", 0, 0, 1, 1,
                          "http://test.com/rep.css");
}

// Make sure we do not reparse external CSS when we know it already has
// a parse error.
TEST_F(CssFilterTest, RewriteRepeatedParseError) {
  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  const char kInvalidCss[] = "@media }}";
  // Note: It is important that these both have the same id so that the
  // generated CSS file names are identical.
  // TODO(sligocki): This is sort of annoying for error reporting which
  // is suposed to use id to uniquely distinguish which test was running.
  ValidateRewriteExternalCss("rep_fail", kInvalidCss, "", kExpectFailure);
  // First time, we fail to parse.
  EXPECT_EQ(1, num_parse_failures_->Get());
  ValidateRewriteExternalCss("rep_fail", kInvalidCss, "",
                             kExpectFailure | kNoStatCheck);
  // Second time, we remember failure and so don't try to reparse.
  EXPECT_EQ(0, num_parse_failures_->Get());
}

// Deal nicely with non-UTF8 encodings.
TEST_F(CssFilterTest, NonUtf8) {
  // Distilled examples.
  // gb2312 (Not valid UTF-8, multi-byte).
  ValidateRewrite("font", "a { font-family: \"\xCB\xCE\xCC\xE5\"; }",
                  "a{font-family: \"\xCB\xCE\xCC\xE5\"}", kExpectSuccess);
  // Windows-1252 (Not valid UTF-8, single-byte).
  ValidateRewrite("string", ".foo { content: \"r\xE9sum\xE9\"; }",
                  ".foo{content: \"r\xE9sum\xE9\"}", kExpectSuccess);
  // Shift_JIS (Not valid UTF-8, multi-byte, second byte may not set high bit).
  ValidateRewrite(
      "ident_value", ".foo { -moz-charset: \x83\x56\x83\x74\x83\x67\x83\x57; }",
      ".foo{-moz-charset: \x83\x56\x83\x74\x83\x67\x83\x57}", kExpectSuccess);
  // KOI8-R (Not valid UTF-8, single-byte).
  ValidateRewrite("ident_param", ".foo { \xEB\xEF\xE9-8: standard; }",
                  ".foo{\xEB\xEF\xE9-8: standard}", kExpectSuccess);
  // EUC-KR (Not valid UTF-8, multi-byte).
  ValidateRewrite("ident_selector", ".\xB8\xC0 { color: red; }",
                  ".\xB8\xC0 {color:red}", kExpectSuccess);

  // Verbatim example from http://www.baidu.com/
  ValidateRewrite("baidu", "#lk span {font:14px \"\xCB\xCE\xCC\xE5\"}",
                  "#lk span{font:14px \"\xCB\xCE\xCC\xE5\"}", kExpectSuccess);
}

// In UTF-8, all multi-byte characters have high bit set. This is not true in
// other common web encodings.
TEST_F(CssFilterTest, Non8BitEncoding) {
  // Shift_JIS can have second bytes in range 0x40-0x7F,
  // which includes ASCII chars: @ A-Z [/]^_` a-z {|}~

  // 0x83 0x7D == KATAKANA LETTER MA
  // 0x7D == RIGHT CURLY BRACKET }
  DebugWithMessage("");
  ValidateRewrite("string-ma", ".foo { font-family: \"\x83\x7D\"; color: red }",
                  ".foo{font-family: \"\x83\x7D\";color:red}", kExpectSuccess);
  // 0x83 0x7B == KATAKANA LETTER BO
  // 0x7B == LEFT CURLY BRACKET {
  ValidateRewrite("string-bo", ".foo { font-family: \"\x83\x7B\"; color: red }",
                  ".foo{font-family: \"\x83\x7B\";color:red}", kExpectSuccess);

  // Note: This text currently fails to be parsed. But if that changes,
  // update this test to the correct golden rewrite.
  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  ValidateFailParse("ident-ma", ".foo { -win-magic: bar\x83\x7D; color: red }");
  // Note: This text currently fails to be parsed. But if that changes,
  // update this test to the correct golden rewrite.
  ValidateFailParse("ident-bo", ".foo { -win-magic: bar\x83\x7B; color: red }");
}

// Make sure bad requests do not corrupt our extension.
TEST_F(CssFilterTest, NoExtensionCorruption) { TestCorruptUrl(".css%22"); }

TEST_F(CssFilterTest, NoQueryCorruption) { TestCorruptUrl(".css?query"); }

TEST_F(CssFilterTest, NoWrongExtCorruption) { TestCorruptUrl(".html"); }

TEST_F(CssFilterTest, RewriteVariousCss) {
  // TODO(sligocki): Get these tests to pass with setlocale.
  // EXPECT_TRUE(setlocale(LC_ALL, "tr_TR.utf8"));
  // Distilled examples.
  const char* good_examples[] = {
      "a.b #c.d e#d,f:g>h+i>j{color:red}",  // .#,>+: in selectors
      "a{border:solid 1px #ccc}",           // Multiple values declaration
      "a{border:none!important}",           // !important
      "a{background-image:url(foo.png)}",   // url
      "a{background-position:-19px 60%}",   // negative position
      "a{margin:0}",                        // 0 w/ no units
      "a{padding:.01em -.25em}",            // fractions, negative and em
      "a{-moz-border-radius-topleft:0}",    // Browser-specific (-moz)
      ".ds{display:-moz-inline-box}",
      "a{background:none}",  // CSS Parser used to expand this.
      // http://github.com/apache/incubator-pagespeed-mod/issues/121
      "a{color:inherit}",
      // Added for code coverage.
      "@import url(http://www.example.com);",
      "@media a,b{a{color:red}}",
      "@charset \"foobar\";",
      "@font-face{font-family:'Ubuntu';font-style:normal}",
      // Unescaped string: Odd chars: \(\)\,\"\'
      "a{content:\"Odd chars: \\(\\)\\,\\\"\\\'\"}",
      // Unescaped string: Unicode: \A0\A0
      "a{content:\"Unicode: \\A0\\A0\"}",
      "img{clip:rect(0,60px,200px,0)}",
      // CSS3-style pseudo-elements.
      "p.normal::selection{background:#c00;color:#fff}",
      "::-moz-focus-inner{border:0}",
      "input::-webkit-input-placeholder{color:#ababab}"
      // http://github.com/apache/incubator-pagespeed-mod/issues/51
      "a{box-shadow:-1px -2px 2px rgba(0,0,0,.15)}",  // CSS3 rgba
      // http://github.com/apache/incubator-pagespeed-mod/issues/66
      "a{-moz-transform:rotate(7deg)}",
      // Microsoft syntax values.
      "a{filter:progid:DXImageTransform.Microsoft.Alpha(Opacity=80)}",
      // Make sure we keep "\," distinguished from ",".
      "body{font-family:font\\,1,font\\,2}",
      // Distinguish \. from ., etc.
      // http://github.com/apache/incubator-pagespeed-mod/issues/574
      "#MyForm\\.myfield{property:value}",
      "\\*{color:red}",
      "a{property\\:more:value\\;more}"
      // Found in the wild:
      "a{width:overflow:hidden}",
      // IE hack: \9
      "div{margin:100px\\9 }",
      "div{margin\\9 :100px}",
      "div\\9 {margin:100px}",
      "a{color:red\\9 }",
      "a{background:none\\9 }",

      // Don't replace system color names with defaults.
      "a{color:WindowText}",
      "a{color:FooBar}",

      // Recovered parse errors:
      // Slashes in value list.
      ".border8{border-radius: 36px / 12px }",

      // http://github.com/apache/incubator-pagespeed-mod/issues/220
      // See https://developer.mozilla.org/en/CSS/-moz-transition-property
      // and http://www.webkit.org/blog/138/css-animation/
      // TODO(sligocki): rm spaces around COMMA token.
      "a{-webkit-transition-property:opacity , -webkit-transform}",

      // IE8 Hack \0/
      // See http://dimox.net/personal-css-hacks-for-ie6-ie7-ie8/
      "a{color: red\\0/ ;background-color:green}",
      "a{font-family: font\\0  ;color:red}",
      "@media screen and (min-width:0 \\\\0){.foo{color:red}}",

      "a{font:bold verdana 10px }",
      "a{color: rgb(foo,+,) }",

      // Malformed @import statements.
      "@import styles.css;a{color:red}",
      "@import \"styles.css\", \"other.css\";a{color:red}",
      "@import url(styles.css), url(other.css);a{color:red}",
      "@import \"styles.css\"...;a{color:red}",

      // CSS3 media queries.
      // http://github.com/apache/incubator-pagespeed-mod/issues/50
      "@media screen and (max-width:290px){a{color:red}}",
      "@media only print and (color){a{color:red}}",

      // Malformed @media statements.
      // Important: Don't "fix" by adding space between 'and' and '('.
      "@media only screen and(min-resolution:240dpi){ .bar{ background: red; "
      "}}",
      // Unexpected space in media feature name: a general-enclosed raw
      // expression (MQ4), so the block minifies; the bytes inside the
      // parens stay verbatim. The spaced form is pinned separately below.
      "@media (max-de vice-width: 850px){.pm-thumb-106{width:80px}}",
      // Unexpected \0 in various places. Common browser hack.
      "@media screen\\0{ .select:before { width: 18px; } }",
      "@media screen and (min-width:0 \\0) { .foo { color: red; } }",
      // Empty media queries.
      "@media , { a { color: red; } }",

      // Unexpected @-statements
      "@keyframes wiggle { 0% { transform: rotate(6deg); } }",

      // Invalid font declaration.
      "a{font: menu foobar }",

      // Do not remove . between 1 and em, this needs to be lexed as:
      // INT(1) DELIM(.) IDENT(em)
      "a{padding-top: 1.em }",

      // Unexpected ! uses in declarations.
      "a{color: red !ie }",
      "a{color: !important red }",
      "a{color: red !important blue }",

      // Things from Alexa-100 that we get parsing errors for. Most are illegal
      // syntax/typos. Some are CSS3 constructs.

      // kDeclarationError from Alexa-100
      // Comma in values
      "a{webkit-transition-property:color , background-color}",
      // Special chars in property
      "a{//display: inline-block }",
      ".ad_300x250{/margin-top:-120px }",
      // Properties with no value
      "a{background-repeat;no-repeat }",
      // Typos
      "a{margin-right:0;width:113px;*/ }",
      "a{z-i ndex:19 }",
      "a{width:352px;height62px ;display:block}",
      "a{color: #5552 }",
      "a{1font-family:Tahoma , Arial , sans-serif}",
      "a{text align:center }",

      // kSelectorError from Alexa-100
      // Selector list ends in comma
      ".hp .col ul, {display:inline}",
      // Typos
      "# new_results_notification{font-size:12px}",
      ".bold: {font-weight:bold}",

      // kFunctionError from Alexa-100
      // Expression
      "a{_top: expression(0+((e=document.documen))) }",
      "a{width: expression(this.width > 120 ? 120:tr) }",
      "a{_height: expression((parentNode.offsetHeight-17))}",
      // Equals in function
      "a{progid:DXImageTransform.Microsoft.AlphaImageLoader"
      "(src=/images/lb/internet_e) }",
      "a{progid:DXImageTransform.Microsoft.AlphaImageLoader"
      "(src=\"/images/lb/internet_e\") }",
      "a{progid:DXImageTransform.Microsoft.AlphaImageLoader"
      "(src='/images/lb/internet_e') }",

      // Mismatched {}s that are acceptable because they do not fail to close
      // {s, but instead have stray }s that would not be parsed as closing
      // previous {s
      "a[}]{color:red}",

      // Don't "fix" font properties.
      "a{font:12px,clean}",

      // Various other Alexa results.
      "@-moz-document url-prefix() { input[type=\"file\"] {border:none}}",
      ".foo{background-image: (/i.png);width:10px}",
      ".bigAd{background:14url(http://himg2.huanqiu.com/bigAd.jpg) center}",
      ".foo{background: url\n\n(../images/btn_login_min.gif) }",
      "@-webkit-keyframes \"foo\" { 0 { transform: scale (.85) } }",
  };

  for (size_t i = 0; i < std::size(good_examples); ++i) {
    GoogleString id = absl::StrFormat("distilled_css_good%d", i);
    ValidateRewrite(id, good_examples[i], good_examples[i], kExpectSuccess);
  }

  // An @media range comparison survives an external stylesheet rewrite
  // unchanged; an inline <style> block holding the same character is left
  // alone by the filter instead.
  const char kRangeComparisonQuery[] =
      "@media not (-moz-dimension-constraints:20 < width < 300 and 45 < height "
      "< 1000){a{color:red}}";
  ValidateRewriteExternalCss("range_comparison_query", kRangeComparisonQuery,
                             kRangeComparisonQuery, kExpectSuccess);

  // A '+' not directly attached to a number now lexes as an OPERATOR value
  // (for calc() addition), so this invalid declaration parses and minifies
  // instead of round-tripping verbatim; the joined values gain a space the
  // original did not have. Browsers drop the declaration either way.
  ValidateRewrite("plus_operator_value", "a{foo: +bar }", "a{foo:+ bar}",
                  kExpectSuccess);

  // Functional pseudo-class arguments now round-trip (opaque
  // pass-through) instead of failing the selector parse, so these rulesets
  // parse and minify — arguments retained — rather than round-tripping
  // byte-exact as preserved unparsed-selectors regions.
  ValidateRewrite("functional_pseudo_nth_child",
                  "div:nth-child(1n) {color:red}",
                  "div:nth-child(1n){color:red}", kExpectSuccess);
  ValidateRewrite("functional_pseudo_not_target",
                  "body:not(:target) {color:red}",
                  "body:not(:target){color:red}", kExpectSuccess);
  ValidateRewrite("functional_pseudo_not_hover",
                  "a:not(.button):hover {color:red}",
                  "a:not(.button):hover{color:red}", kExpectSuccess);

  // A space inside a media feature name makes the expression
  // general-enclosed; it used to fail the media-query parse and preserve
  // the whole block verbatim. As a raw expression the block now minifies —
  // with the expression bytes untouched, so browsers still evaluate the
  // query to unknown/false exactly as before.
  ValidateRewrite("media_feature_name_space",
                  "@media (max-de vice-width: 850px) "
                  "{ .pm-thumb-106 { width: 80px; } }",
                  "@media (max-de vice-width: 850px)"
                  "{.pm-thumb-106{width:80px}}",
                  kExpectSuccess);

  const char* fail_examples[] = {
      // Unclosed at-rules.
      // These are technically valid, but we consider them a parsing errors
      // because combining is invalid for them.
      "@import url(styles.css)",
      "@import url(styles.css) screen",
      "@media print",
      "@media print ",
      "@media print {",
      "@media print { .a { color: red",
      "@media print { .a { color: red; }",
      "@font-face",
      "@font-face ",
      "@font-face {",
      "@media screen { @font-face",
      "@media screen { @font-face {",
      "@media screen { @font-face { src: url(foo.woff)",
      "@media screen { @font-face {}",
      "@media screen { @font-face { src: url(foo.woff); }",
      "@foobar",
      "@foobar ",
      // Mismatch in unparseable at-rule.
      "@foobar {",
      "@foobar }",

      // Should fail, mismatched {}s.
      "{",
      "}",
      "}{",
      "a { color: red; }}}",
      // Mismatch in unparseable selector.
      "a[{] { color: red; }",
      "a {",
      "a }",
      // Mismatch in unparseable declaration.
      "a { *color{: red; }",
      "a { *color}: red; }",
      "a { filter: progid:DXImageTransform.Microsoft.AlphaImageLoader"
      "(src=/images/{lb/internet_e); }",
      // Missing end }s.
      "a { color: red",
      "a { color: red;\n .foo { margin: 10px; }",
      "a { color: red;\n h1 { margin: 10px; }",
      // Unclosed comment.
      "/*",
      "a { color: red; }/*",
      "a { color/*: red; }",
      "a { color: /*red; }",

      // Parsing failures from Alexa-1000.

      // UTF-16
      "\xFF\xFE"   // UTF-16 byte-order marker.
      "\x2F\x00"   // /
      "\x2A\x00"   // *
      "\x2A\x00"   // *
      "\x2F\x00",  // /

      // Various Typos.
      // TODO(sligocki):  We should pass these through as unparsed regions.
      "</foobar>",
      "-ms-filter:\"progid:DXImageTransform.Microsoft.Alpha\"(Opacity=70)",

      // Trailing gibberish.
      // Note: we are depending upon these failing to indicate to
      // CssCombineFilter
      // that they cannot be combined.
      "a",
      "a { color: red }\n */",
      "a { color: red }\n // Comment",
      "a { color: red } .foo",
      "<!--\n\n // -->",
      "<!-- 让四张图片都可以重叠在一起 -->",
      "---------------------------",
  };

  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  for (size_t i = 0; i < std::size(fail_examples); ++i) {
    GoogleString id = absl::StrFormat("distilled_css_fail%d", i);
    ValidateFailParse(id, fail_examples[i]);
  }
}

TEST_F(CssFilterTest, EmbeddedTag) {
  // We can only test this with ExternalCss, because inline it actually works :)
  const char input[] = "a { color: red } </style><style>.foo { color: green }";
  ValidateRewriteExternalCss("embedded_tag", input, input, kExpectFailure);
}

// Things we could be optimizing.
// This test will fail when we start optimizing these thing.
TEST_F(CssFilterTest, ToOptimize) {
  const char* examples[][2] = {
      // Noticed from YUI minification.
      {
          ".gb1, .gb3 {}",
          // Could be: "" (Completely removed since it's empty).
          ".gb1,.gb3{}",
      },
      {
          "@media screen and (color) { .foo {} .bar {} }",
          // Could be: "" (Completely removed since it's empty).
          "@media screen and (color){.foo{}.bar{}}",
      },
      {
          ".lst:focus { outline:none; }",
          // Could be: ".lst:focus{outline:0}"
          ".lst:focus{outline:none}",
      },
  };

  for (size_t i = 0; i < std::size(examples); ++i) {
    GoogleString id = absl::StrFormat("to_optimize_%d", i);
    ValidateRewrite(id, examples[i][0], examples[i][1], kExpectSuccess);
  }
}

// Test more complicated CSS.
TEST_F(CssFilterTest, ComplexCssTest) {
  // Real-world examples. Picked out of Wikipedia's CSS.
  const char* examples[][2] = {
      {"#userlogin, #userloginForm {\n"
       "  border: solid 1px #cccccc;\n"
       "  padding: 1.2em;\n"
       "  float: left;\n"
       "}\n",

       "#userlogin,#userloginForm{border:solid 1px #ccc;padding:1.2em;"
       "float:left}"},

      {"h3 .editsection { font-size: 76%; font-weight: normal; }\n",
       "h3 .editsection{font-size:76%;font-weight:normal}"},

      {"div.magnify a, div.magnify img {\n"
       "  display: block;\n"
       "  border: none !important;\n"
       "  background: none !important;\n"
       "}\n",

       "div.magnify a,div.magnify img{display:block;border:none!important;"
       "background:none!important}"},

      {"#ca-watch.icon a:hover {\n"
       "  background-image: url('images/watch-icons.png?1');\n"
       "  background-position: -19px 60%;\n"
       "}\n",

       "#ca-watch.icon a:hover{background-image:url(images/watch-icons.png?1);"
       "background-position:-19px 60%}"},

      {"body {\n"
       "  background: White;\n"
       "  /*font-size: 11pt !important;*/\n"
       "  color: Black;\n"
       "  margin: 0;\n"
       "  padding: 0;\n"
       "}\n",

       "body{background:#fff;color:#000;margin:0;padding:0}"},

      {".suggestions-result{\n"
       "  color:black;\n"
       "  color:WindowText;\n"
       "  padding:0.01em 0.25em;\n"
       "}\n",

       ".suggestions-result{color:#000;color:WindowText;padding:.01em .25em}"},

      {".ui-corner-tl { -moz-border-radius-topleft: 0; -webkit-border-top-left"
       "-radius: 0; }\n",

       ".ui-corner-tl{-moz-border-radius-topleft:0;-webkit-border-top-left"
       "-radius:0}"},

      {".ui-tabs .ui-tabs-nav li.ui-tabs-selected a, .ui-tabs .ui-tabs-nav li."
       "ui-state-disabled a, .ui-tabs .ui-tabs-nav li.ui-state-processing a { "
       "cursor: pointer; }\n",

       ".ui-tabs .ui-tabs-nav li.ui-tabs-selected a,.ui-tabs .ui-tabs-nav "
       "li.ui-state-disabled a,.ui-tabs .ui-tabs-nav li.ui-state-processing a{"
       "cursor:pointer}"},

      {".ui-datepicker-cover {\n"
       "  display: none; /*sorry for IE5*/\n"
       "  display/**/: block; /*sorry for IE5*/\n"
       "  position: absolute; /*must have*/\n"
       "  z-index: -1; /*must have*/\n"
       "  filter: mask(); /*must have*/\n"
       "  top: -4px; /*must have*/\n"
       "  left: -4px; /*must have*/\n"
       "  width: 200px; /*must have*/\n"
       "  height: 200px; /*must have*/\n"
       "}\n",

       // TODO(sligocki): Should we preserve the display/**/:?
       //".ui-datepicker-cover{display:none;display/**/:block;position:absolute;"
       //"z-index:-1;filter:mask();top:-4px;left:-4px;width:200px;height:200px}"

       ".ui-datepicker-cover{display:none;display:block;position:absolute;"
       "z-index:-1;filter:mask();top:-4px;left:-4px;width:200px;height:200px}"},

      {".shift {\n"
       "  -moz-transform: rotate(7deg);\n"
       "  -webkit-transform: rotate(7deg);\n"
       "  -moz-transform: skew(-25deg);\n"
       "  -webkit-transform: skew(-25deg);\n"
       "  -moz-transform: scale(0.5);\n"
       "  -webkit-transform: scale(0.5);\n"
       "  -moz-transform: translate(3em, 0);\n"
       "  -webkit-transform: translate(3em, 0);\n"
       "}\n",

       ".shift{-moz-transform:rotate(7deg);-webkit-transform:rotate(7deg);"
       "-moz-transform:skew(-25deg);-webkit-transform:skew(-25deg);"
       "-moz-transform:scale(.5);-webkit-transform:scale(.5);"
       "-moz-transform:translate(3em,0);-webkit-transform:translate(3em,0)}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/5
      // Keep space between trebuchet and ms.
      // TODO(sligocki): Print as font-family:"trebuchet ms" instead.
      // According to the CSS spec:
      //   To avoid mistakes in escaping, it is recommended to quote font
      //   family names that contain white space, digits, or punctuation
      //   characters other than hyphens.
      // It also seems more likely that a bad browser would be more likely
      // to fail to read the escaped space than a proper string.
      {"a { font-family: trebuchet ms; }", "a{font-family:trebuchet\\ ms}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/121
      {"body { font: 2em sans-serif; }", "body{font:2em sans-serif}"},
      {"body { font: 0.75em sans-serif; }", "body{font:.75em sans-serif}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/128
      {"#breadcrumbs ul { list-style-type: none; }",
       "#breadcrumbs ul{list-style-type:none}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/126
      // Extra spaces assure that we actually rewrite the first arg even if
      // font: is expanded by parser.
      {".menu { font: menu; }               ", ".menu{font:menu}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/211
      {"#some_id {\n"
       "background: #cccccc url(images/picture.png) 50% 50% repeat-x;\n"
       "}\n",

       "#some_id{background:#ccc url(images/picture.png) 50% 50% repeat-x}"},

      {".gac_od { border-color: -moz-use-text-color #E7E7E7 #E7E7E7 "
       "-moz-use-text-color; }",

       ".gac_od{border-color:-moz-use-text-color #e7e7e7 #e7e7e7 "
       "-moz-use-text-color}"},

      // Star/Underscore hack
      // See: http://developer.yahoo.com/yui/compressor/css.html
      {"a { *padding-bottom: 0px; }", "a{*padding-bottom: 0px}"},

      {"#element { width: 1px; _width: 3px; }",
       "#element{width:1px;_width:3px}"},

      // Complex nested functions
      {"body {\n"
       "  background-image:-webkit-gradient(linear, 50% 0%, 50% 100%,"
       " from(rgb(232, 237, 240)), to(rgb(252, 252, 253)));\n"
       "  color: red;\n"
       "}\n"
       ".foo { color: rgba(1, 2, 3, 0.4); }\n",

       "body{background-image:-webkit-gradient(linear,50% 0%,50% 100%,"
       "from(#e8edf0),to(#fcfcfd));color:red}.foo{color:rgba(1,2,3,.4)}"},

      // Counters
      // http://www.w3schools.com/CSS/tryit.asp?filename=trycss_gen_counter-reset
      {"body {counter-reset:section;}\n"
       "h1 {counter-reset:subsection;}\n"
       "h1:before\n"
       "{\n"
       "counter-increment:section;\n"
       "content:\"Section \" counter(section) \". \";\n"
       "}\n"
       "h2:before \n"
       "{\n"
       "counter-increment:subsection;\n"
       "content:counter(section) \".\" counter(subsection) \" \";\n"
       "}\n",

       "body{counter-reset:section}"
       "h1{counter-reset:subsection}"
       "h1:before{counter-increment:section;"
       "content:\"Section \" counter(section) \". \"}"
       "h2:before{counter-increment:subsection;"
       "content:counter(section) \".\" counter(subsection) \" \"}"},

      // Don't lowercase font names.
      {"a { font-family: Arial; }", "a{font-family:Arial}"},

      // Don't drop precision on large integers (this is 2^31 + 1 which is
      // just larger than larges z-index accepted by chrome, 2^31 - 1).
      {"#foo { z-index: 2147483649; }",
       // Not "#foo{z-index:2.14748e+09}"
       "#foo{z-index:2147483649}"},

      {"#foo { z-index: 123456789012345678901234567890; }",
       "#foo{z-index:123456789012345678901234567890}"},

      // Don't drop precision on long floating point numbers.
      {".ad-contain .ad-jump {\n"
       "  color: #000;\n"
       "  font: bold 1.54545455em/0.823529412 \"Benton Sans Bold\", Arial, "
       "Helvetica, sans-serif;   /* 17px / 11px; 14px / 17px */\n"
       "  margin-bottom: 1em;\n"
       "}",

       // Note: we drop the leading 0 from 0.823... but not any of the
       // digits of precision.
       ".ad-contain .ad-jump{color:#000;font:bold 1.54545455em/.823529412 "
       "\"Benton Sans Bold\",Arial,Helvetica,sans-serif;margin-bottom:1em}"},

      // Parse and serialize "\n" correctly as "n" and "\A " correctly as
      // newline. But leave the original string without messing with escaping.
      {"a { content: \"Special chars: \\n\\r\\t\\A \\D \\9\" }",
       "a{content:\"Special chars: \\n\\r\\t\\A \\D \\9\"}"},

      // Test some interesting combinations of @media.
      {
          "@media screen {"
          "  body { counter-reset:section }"
          "  h1 { counter-reset:subsection }"
          "}"
          "@media screen,printer { a { color:red } }"
          "@media screen,printer { b { color:green } }"
          "@media screen,printer { c { color:blue } }"
          "@media screen         { d { color:black } }"
          "@media screen,printer { e { color:white } }",

          "@media screen{"
          "body{counter-reset:section}"
          "h1{counter-reset:subsection}"
          "}"
          "@media screen,printer{"
          "a{color:red}"
          "b{color:green}"
          "c{color:#00f}"
          "}"
          "@media screen{d{color:#000}}"
          "@media screen,printer{e{color:#fff}}",
      },

      // Charsets
      {"@charset \"UTF-8\";\n"
       "a { color: red }\n",

       "@charset \"UTF-8\";a{color:red}"},

      // Recovered parse errors:
      // http://github.com/apache/incubator-pagespeed-mod/issues/220
      {".mui-navbar-wrap, .mui-navbar-clone {"
       "opacity:1;-webkit-transform:translateX(0);"
       "-webkit-transition-property:opacity,-webkit-transform;"
       "-webkit-transition-duration:400ms;}",

       ".mui-navbar-wrap,.mui-navbar-clone{"
       "opacity:1;-webkit-transform:translateX(0);"
       "-webkit-transition-property:opacity , -webkit-transform;"
       "-webkit-transition-duration:400ms}"},

      // IE 8 hack \0/.
      {".gbxms{background-color:#ccc;display:block;position:absolute;"
       "z-index:1;top:-1px;left:-2px;right:-2px;bottom:-2px;opacity:.4;"
       "-moz-border-radius:3px;"
       "filter:progid:DXImageTransform.Microsoft.Blur(pixelradius=5);"
       "*opacity:1;*top:-2px;*left:-5px;*right:5px;*bottom:4px;"
       "-ms-filter:\"progid:DXImageTransform.Microsoft.Blur(pixelradius=5)\";"
       "opacity:1\\0/;top:-4px\\0/;left:-6px\\0/;right:5px\\0/;bottom:4px\\0/}",

       ".gbxms{background-color:#ccc;display:block;position:absolute;"
       "z-index:1;top:-1px;left:-2px;right:-2px;bottom:-2px;opacity:.4;"
       "-moz-border-radius:3px;"
       "filter:progid:DXImageTransform.Microsoft.Blur(pixelradius=5);"
       "*opacity:1;*top:-2px;*left:-5px;*right:5px;*bottom:4px;"
       "-ms-filter:\"progid:DXImageTransform.Microsoft.Blur(pixelradius=5)\";"
       "opacity:1\\0/;top:-4px\\0/;left:-6px\\0/;right:5px\\0/;bottom:4px\\0/"
       "}"},

      // Alexa-100 with parse errors (illegal syntax or CSS3).
      // Comma in values
      {".cnn_html_slideshow_controls > .cnn_html_slideshow_pager_container >"
       " .cnn_html_slideshow_pager > li\n"
       "{\n"
       "  font-size: 16px;\n"
       "  -webkit-transition-property: color, background-color;\n"
       "  -webkit-transition-duration: 0.5s;\n"
       "}\n",

       ".cnn_html_slideshow_controls>.cnn_html_slideshow_pager_container>"
       ".cnn_html_slideshow_pager>li{"
       "font-size:16px;-webkit-transition-property:color , background-color;"
       "-webkit-transition-duration:.5s}"},

      {"a.login,a.home{position:absolute;right:15px;top:15px;display:block;"
       "float:right;height:29px;line-height:27px;font-size:15px;"
       "font-weight:bold;color:rgba(255,255,255,0.7)!important;color:#fff;"
       "text-shadow:0 -1px 0 rgba(0,0,0,0.2);background:#607890;padding:0 12px;"
       "opacity:.9;text-decoration:none;border:1px solid #2e4459;"
       "-moz-border-radius:6px;-webkit-border-radius:6px;border-radius:6px;"
       "-moz-box-shadow:0 1px 0 rgba(255,255,255,0.15),0 1px 0"
       " rgba(255,255,255,0.15) inset;-webkit-box-shadow:0 1px 0 "
       "rgba(255,255,255,0.15),0 1px 0 rgba(255,255,255,0.15) inset;"
       "box-shadow:0 1px 0 rgba(255,255,255,0.15),0 1px 0 "
       "rgba(255,255,255,0.15) inset}",

       // Note: We do not strip leading 0s from 0.15s below because those
       // sections are passed through verbatim rather than being parsed as
       // decimal numbers.
       "a.login,a.home{position:absolute;right:15px;top:15px;display:block;"
       "float:right;height:29px;line-height:27px;font-size:15px;"
       "font-weight:bold;color:rgba(255,255,255,.7)!important;color:#fff;"
       "text-shadow:0 -1px 0 rgba(0,0,0,.2);background:#607890;padding:0 12px;"
       "opacity:.9;text-decoration:none;border:1px solid #2e4459;"
       "-moz-border-radius:6px;-webkit-border-radius:6px;border-radius:6px;"
       "-moz-box-shadow:0 1px 0 rgba(255,255,255,.15) , 0 1px 0"
       " rgba(255,255,255,.15) inset;-webkit-box-shadow:0 1px 0 "
       "rgba(255,255,255,.15) , 0 1px 0 rgba(255,255,255,.15) inset;"
       "box-shadow:0 1px 0 rgba(255,255,255,.15) , 0 1px 0 "
       "rgba(255,255,255,.15) inset}"},

      // Special chars in property
      {".authorization .mail .login input, .authorization .pswd input {"
       "float: left; width: 100%; font-size: 75%; -moz-box-sizing: border-box; "
       "-webkit-box-sizing: border-box; box-sizing: border-box; height: 21px; "
       "padding: 2px; #height: 13px}\n"
       ".authorization .mail .domain select {float: right; width: 97%; "
       "#width: 88%; font-size: 75%; height: 21px; -moz-box-sizing: "
       "border-box; "
       "-webkit-box-sizing: border-box; box-sizing: border-box}\n"
       ".weather_review .main img.attention {position: absolute; z-index: 5; "
       "left: -10px; top: 6px; width: 29px; height: 26px; \n"
       "background: url('http://limg3.imgsmail.ru/r/weather_new/ico_attention."
       "png'); \n"
       "//background-image: none; \n"
       "filter: progid:DXImageTransform.Microsoft.AlphaImageLoader("
       "src=\"http://limg3.imgsmail.ru/r/weather_new/ico_attention.png\", "
       "sizingMethod=\"crop\"); \n"
       "} \n"
       ".rb_body {font-size: 12px; padding: 0 0 0 10px; overflow: hidden; "
       "text-align: left; //display: inline-block;}\n"
       ".rb_h4 {border-bottom: 1px solid #0857A6; color: #0857A6; "
       "font-size: 17px; font-weight: bold; text-decoration: none;}\n",

       ".authorization .mail .login input,.authorization .pswd input{"
       "float:left;width:100%;font-size:75%;-moz-box-sizing:border-box;"
       "-webkit-box-sizing:border-box;box-sizing:border-box;height:21px;"
       "padding:2px;#height: 13px}"
       ".authorization .mail .domain select{float:right;width:97%;"
       "#width: 88%;font-size:75%;height:21px;-moz-box-sizing:border-box;"
       "-webkit-box-sizing:border-box;box-sizing:border-box}"
       ".weather_review .main img.attention{position:absolute;z-index:5;"
       "left:-10px;top:6px;width:29px;height:26px;"
       "background:url(http://limg3.imgsmail.ru/r/weather_new/ico_attention."
       "png);"
       "//background-image: none;"
       "filter: progid:DXImageTransform.Microsoft.AlphaImageLoader("
       "src=\"http://limg3.imgsmail.ru/r/weather_new/ico_attention.png\", "
       "sizingMethod=\"crop\")}"
       ".rb_body{font-size:12px;padding:0 0 0 10px;overflow:hidden;"
       "text-align:left;//display: inline-block}"
       ".rb_h4{border-bottom:1px solid #0857a6;color:#0857a6;"
       "font-size:17px;font-weight:bold;text-decoration:none}"},

      // Expression
      {".file_manager .loading { _position: absolute;_top: expression(0+((e=doc"
       "ument.documentElement.scrollTop)?e:document.body.scrollTop)+'px'); "
       "color: red; }\n"
       ".connect_widget .page_stream img{max-width:120px;"
       "width:expression(this.width > 120 ? 120:true); color: red; }\n",

       ".file_manager .loading{_position:absolute;_top: expression(0+((e=doc"
       "ument.documentElement.scrollTop)?e:document.body.scrollTop)+'px');"
       "color:red}"
       ".connect_widget .page_stream img{max-width:120px;"
       "width:expression(this.width > 120 ? 120:true);color:red}"},

      {"#fancybox-loading.fancybox-ie6 {\n"
       "        position: absolute; margin-top: 0;\n"
       "        top: expression( (-20 + (document.documentElement.clientHeight "
       "? document.documentElement.clientHeight/2 : document.body.clientHeight/"
       "2 ) + ( ignoreMe = document.documentElement.scrollTop ? document.docume"
       "ntElement.scrollTop : document.body.scrollTop )) + 'px');\n"
       "}\n",

       "#fancybox-loading.fancybox-ie6{position:absolute;margin-top:0;"
       "top: expression( (-20 + (document.documentElement.clientHeight "
       "? document.documentElement.clientHeight/2 : document.body.clientHeight/"
       "2 ) + ( ignoreMe = document.documentElement.scrollTop ? document.docume"
       "ntElement.scrollTop : document.body.scrollTop )) + 'px')}"},

      // Equals in function
      {".imdb_lb .header{width:726px;width=728px;height:12px;padding:1px;"
       "border-bottom:1px #000000 solid;background:#eeeeee;font-size:10px;"
       "text-align:left;}"
       ".cboxIE #cboxTopLeft{background:transparent;filter:progid:"
       "DXImageTransform.Microsoft.AlphaImageLoader(src=/images/lb/"
       "internet_explorer/borderTopLeft.png, sizingMethod='scale');}",

       ".imdb_lb .header{width:726px;width=728px;height:12px;padding:1px;"
       "border-bottom:1px #000 solid;background:#eee;font-size:10px;"
       "text-align:left}"
       ".cboxIE #cboxTopLeft{background:transparent;filter:progid:"
       "DXImageTransform.Microsoft.AlphaImageLoader(src=/images/lb/"
       "internet_explorer/borderTopLeft.png, sizingMethod='scale')}"},

      // Special chars in values
      {".login-form .input-text{ width:144px;padding:6px 3px; "
       "background-color:#fff;background-position:0 -170px;"
       "background-repeat;no-repeat}"
       "td.pop_content .dialog_body{padding:10px;border-bottom:1px# solid "
       "#ccc}",

       ".login-form .input-text{width:144px;padding:6px 3px;"
       "background-color:#fff;background-position:0 -170px;"
       "background-repeat;no-repeat}"
       "td.pop_content .dialog_body{padding:10px;border-bottom:1px# solid "
       "#ccc}"},

      // kSelectorError from Alexa-100
      // Selector list ends in comma
      {".hp .col ul, {\n"
       "  display: inline !important;\n"
       "  zoom: 1;\n"
       "  vertical-align: top;\n"
       "  margin-left: -10px;\n"
       "  position: relative;\n"
       "}\n",

       ".hp .col ul, {display:inline!important;zoom:1;vertical-align:top;"
       "margin-left:-10px;position:relative}"},

      // Invalid comment type ("//").
      {".ciuNoteEditBox .topLeft\n"
       "{\n"
       "        background-position:left top;\n"
       "\tbackground-repeat:no-repeat;\n"
       "\tfont-size:4px;\n"
       "\t\n"
       "\t\n"
       "\tpadding: 0px 0px 0px 1px; \n"
       "\t\n"
       "\twidth:7px;\n"
       "}\n"
       "\n"
       "// css hack to make font-size 0px in only ff2.0 and older "
       "(http://pornel.net/firefoxhack)\n"
       ".ciuNoteBox .topLeft,\n"
       ".ciuNoteEditBox .topLeft, x:-moz-any-link {\n"
       "\tfont-size: 0px;\n"
       "}\n",

       ".ciuNoteEditBox .topLeft{background-position:left top;"
       "background-repeat:no-repeat;font-size:4px;padding:0 0 0 1px;"
       "width:7px}// css hack to make font-size 0px in only ff2.0 and older "
       "(http://pornel.net/firefoxhack)\n"
       ".ciuNoteBox .topLeft,\n"
       ".ciuNoteEditBox .topLeft, x:-moz-any-link {font-size:0}"},

      // Parameters for pseudoclass. Functional
      // pseudo-class arguments now parse (opaque pass-through), so these
      // selectors are no longer preserved byte-exact as unparsed-selectors
      // regions: the arguments are retained verbatim, but the selector-list
      // joins now minify (", "/",\n" -> ",").
      {"/* Opera（＋Firefox、Safari） */\n"
       "body:not(:target) .sh_heading_main_b, body:not(:target) "
       ".sh_heading_main_b_wide{\n"
       "  background:url(\"data:image/png;base64,"
       "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAoCAYAAAA/tpB3AAAAQ0lEQVR42k3EMQLAIAg"
       "EMP//WkRQVMB2YLgMae/XMhOLCMzdq3svds7B9t6VmWFrLWzOWakqJiLYGKNiZqz3jh"
       "HR+wBZbpvd95zR6QAAAABJRU5ErkJggg==\") repeat-x left top;\n"
       "}\n"
       "/* Firefox（＋Google Chrome2） */\n"
       "html:not([lang*="
       "]) .sh_heading_main_b,\n"
       "html:not([lang*="
       "]) .sh_heading_main_b_wide{\n"
       "\t/* For Mozilla/Gecko (Firefox etc) */\n"
       "\tbackground:-moz-linear-gradient(top, #FFFFFF, #F0F0F0);\n"
       "\t/* For WebKit (Safari, Google Chrome etc) */\n"
       "\tbackground:-webkit-gradient(linear, left top, left bottom, "
       "from(#FFFFFF), to(#F0F0F0));\n"
       "}\n"
       "/* Safari */\n"
       "html:not(:only-child:only-child) .sh_heading_main_b,\n"
       "html:not(:only-child:only-child) .sh_heading_main_b_wide{\n"
       "\t/* For WebKit (Safari, Google Chrome etc) */\n"
       "\tbackground: -webkit-gradient(linear, left top, left bottom, "
       "from(#FFFFFF), to(#F0F0F0));\n"
       "}\n",

       "body:not(:target) .sh_heading_main_b,body:not(:target) "
       ".sh_heading_main_b_wide{background:url(data:image/png;base64,"
       "iVBORw0KGgoAAAANSUhEUgAAAAEAAAAoCAYAAAA/tpB3AAAAQ0lEQVR42k3EMQLAIAg"
       "EMP//WkRQVMB2YLgMae/XMhOLCMzdq3svds7B9t6VmWFrLWzOWakqJiLYGKNiZqz3jh"
       "HR+wBZbpvd95zR6QAAAABJRU5ErkJggg==) repeat-x left top}"
       "html:not([lang*="
       "]) .sh_heading_main_b,html:not([lang*="
       "]) .sh_heading_main_b_wide{"
       "background:-moz-linear-gradient(top,#fff,#f0f0f0);"
       "background:-webkit-gradient(linear,left top,left bottom,"
       "from(#fff),to(#f0f0f0))}"
       "html:not(:only-child:only-child) .sh_heading_main_b,"
       "html:not(:only-child:only-child) .sh_heading_main_b_wide{"
       "background:-webkit-gradient(linear,left top,left bottom,"
       "from(#fff),to(#f0f0f0))}"},

      // @import stuff
      {"@import \"styles.css\"foo; a { color: red; }",
       "@import url(styles.css) foo;a{color:red}"},

      // @media with no contents
      {"@media; a { color: red; }", "a{color:red}"},
      {"@media screen, print; a { color: red; }", "a{color:red}"},

      // Unexpected @-statements
      {"@-webkit-keyframes wiggle {\n"
       "  0% {-webkit-transform:rotate(6deg);}\n"
       "  50% {-webkit-transform:rotate(-6deg);}\n"
       "  100% {-webkit-transform:rotate(6deg);}\n"
       "}\n"
       "@-moz-keyframes wiggle {\n"
       "  0% {-moz-transform:rotate(6deg);}\n"
       "  50% {-moz-transform:rotate(-6deg);}\n"
       "  100% {-moz-transform:rotate(6deg);}\n"
       "}\n"
       "@keyframes wiggle {\n"
       "  0% {transform:rotate(6deg);}\n"
       "  50% {transform:rotate(-6deg);}\n"
       "  100% {transform:rotate(6deg);}\n"
       "}\n",

       // Rewritten version only has newlines stripped between @-rules.
       "@-webkit-keyframes wiggle {\n"
       "  0% {-webkit-transform:rotate(6deg);}\n"
       "  50% {-webkit-transform:rotate(-6deg);}\n"
       "  100% {-webkit-transform:rotate(6deg);}\n"
       "}"
       "@-moz-keyframes wiggle {\n"
       "  0% {-moz-transform:rotate(6deg);}\n"
       "  50% {-moz-transform:rotate(-6deg);}\n"
       "  100% {-moz-transform:rotate(6deg);}\n"
       "}"
       "@keyframes wiggle {\n"
       "  0% {transform:rotate(6deg);}\n"
       "  50% {transform:rotate(-6deg);}\n"
       "  100% {transform:rotate(6deg);}\n"
       "}"},

      // @font-face
      // TODO(sligocki): src: attributes with multiple attributes are not
      // parsed.
      {"@font-face {font-family:'Ubuntu';font-style:normal;font-weight:normal;"
       "src:local('Ubuntu'), url('http://themes.googleusercontent.com/static/"
       "fonts/ubuntu/v2/2Q-AW1e_taO6pHwMXcXW5w.ttf') format('truetype')}"
       "@font-face{font-family:'Ubuntu';font-style:normal;font-weight:bold;"
       "src:local('Ubuntu Bold'), local('Ubuntu-Bold'), url('http://themes."
       "googleusercontent.com/static/fonts/ubuntu/v2/0ihfXUL2emPh0ROJezvraKCWc"
       "ynf_cDxXwCLxiixG1c.ttf') format('truetype')}",

       "@font-face{font-family:'Ubuntu';font-style:normal;font-weight:normal;"
       "src:local('Ubuntu') , url(http://themes.googleusercontent.com/static/"
       "fonts/ubuntu/v2/2Q-AW1e_taO6pHwMXcXW5w.ttf) format('truetype')}"
       "@font-face{font-family:'Ubuntu';font-style:normal;font-weight:bold;"
       "src:local('Ubuntu Bold') , local('Ubuntu-Bold') , url(http://themes."
       "googleusercontent.com/static/fonts/ubuntu/v2/0ihfXUL2emPh0ROJezvraKCWc"
       "ynf_cDxXwCLxiixG1c.ttf) format('truetype')}"},

      {"@font-face { font-family: 'Roboto Condensed'; font-style: normal; "
       "font-weight: 400; src: local('Roboto Condensed Regular'), "
       "local('RobotoCondensed-Regular'), url(http://stc.v3.news.zing.vn/css/"
       "fonts/Roboto-Condensed.woff) format('woff'); }\n",

       "@font-face{font-family:'Roboto Condensed';font-style:normal;"
       "font-weight:400;src:local('Roboto Condensed Regular') , "
       "local('RobotoCondensed-Regular') , url(http://stc.v3.news.zing.vn/css/"
       "fonts/Roboto-Condensed.woff) format('woff')}"},

      // Multiple src properties.
      {"@font-face {\n"
       "  font-family: 'BebasNeueRegular';\n"
       "  src: url('fonts/BebasNeue-webfont.eot');\n"
       "  src: url('fonts/BebasNeue-webfont.eot?#iefix') "
       "format('embedded-opentype'),\n"
       "    url('fonts/BebasNeue-webfont.woff') format('woff'),\n"
       "    url('fonts/BebasNeue-webfont.ttf') format('truetype'),\n"
       "    url('fonts/BebasNeue-webfont.svg#BebasNeueRegular') "
       "format('svg');\n"
       "  font-weight: normal;\n"
       "  font-style: normal;\n"
       "}\n",

       "@font-face{font-family:'BebasNeueRegular';"
       "src:url(fonts/BebasNeue-webfont.eot);"
       "src:url(fonts/BebasNeue-webfont.eot?#iefix) "
       "format('embedded-opentype') , "
       "url(fonts/BebasNeue-webfont.woff) format('woff') , "
       "url(fonts/BebasNeue-webfont.ttf) format('truetype') , "
       "url(fonts/BebasNeue-webfont.svg#BebasNeueRegular) format('svg');"
       "font-weight:normal;font-style:normal}"},

      // @font-face inside @media
      {"@media screen and (-webkit-min-device-pixel-ratio:0) {\n"
       "  @font-face {\n"
       "    font-family: 'tiefontello';\n"
       "    src: url('fonts/tiefontello.svg?88026028#fontello') "
       "format('svg');\n"
       "  }\n"
       "}\n",

       "@media screen and (-webkit-min-device-pixel-ratio:0){"
       "@font-face{font-family:'tiefontello';"
       "src:url(fonts/tiefontello.svg?88026028#fontello) format('svg')}}"},

      // CSS3 media queries.
      // http://github.com/apache/incubator-pagespeed-mod/issues/50
      {"@media only screen and (min-device-width: 320px) and"
       " (max-device-width: 480px) {\n"
       "        body {"
       "                padding: 0;\n"
       "        }\n"
       "        #page {\n"
       "                margin-top: 0;\n"
       "        }\n"
       "        #branding {\n"
       "                border-top: none;\n"
       "        }\n"
       "\n"
       "}\n",

       "@media only screen and (min-device-width:320px) and (max-device-width:"
       "480px){body{padding:0}#page{margin-top:0}#branding{border-top:none}}"},

      // Make sure we distinguish similar media queries.
      {"@media screen { .a { color: red; } }\n"
       "@media screen and (color) { .b { color: green; } }\n"
       "@media not screen { .c { color: blue; } }\n"
       "@media only screen { .d { color: cyan; } }\n",

       "@media screen{.a{color:red}}"
       "@media screen and (color){.b{color:green}}"
       "@media not screen{.c{color:#00f}}"
       "@media only screen{.d{color:#0ff}}"},

      // http://github.com/apache/incubator-pagespeed-mod/issues/575
      {"[class^=\"icon-\"],[class*=\" icon-\"] { color: red }",
       "[class^=\"icon-\"],[class*=\" icon-\"]{color:red}"},

      // Don't "fix" quirks-mode colors.
      // Note: DECAFB is not converted to a more correct #decafb.
      {"body { color: DECAFB }", "body{color: DECAFB }"},

      {"#post_content, #post_content p{\n"
       " font-family:Helvetica;\n"
       " font-size:16px;\n"
       " color:333;\n"
       " line-height:24px;\n"
       " margin-bottom:15px;\n"
       "}",

       // Note: 333 is not converted to a more correct #333.
       "#post_content,#post_content p{font-family:Helvetica;font-size:16px;"
       "color:333;line-height:24px;margin-bottom:15px}"},

      // Properly deal with space in URL.
      {"#ac { background:url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgA"
       "AAG4AAAAfCAA AAAAjTqdDAAAAGXRFWHRTb2Z0d2FyZQBBZG9iZS\") no-repeat; }",

       // Note we unquote the url() and escape the space with a backslash.
       // It's fine if we choose a different strategy in the future. We just
       // need to make sure that the space is not left verbatim in the
       // unquoted url().
       "#ac{background:url(data:image/png;base64,iVBORw0KGgoAAAANSUhEUgA"
       "AAG4AAAAfCAA\\ AAAAjTqdDAAAAGXRFWHRTb2Z0d2FyZQBBZG9iZS) no-repeat}"},

      // Noticed from YUI minification.
      // https://github.com/apache/incubator-pagespeed-mod/issues/614
      {"td { line-height: 0.8em; margin: -0.9in; }",
       "td{line-height:.8em;margin:-.9in}"},

      // ::- in selectors
      {"::-moz-selection {background: #f36921 ; color: #fff ; "
       "text-shadow:none}",
       "::-moz-selection{background:#f36921;color:#fff;text-shadow:none}"},

      // Sloppy color syntax
      // Note that according to the CSS spec: 0000ff should be parsed as
      // DIM(0, ff) and then serialized as 0ff, but browsers will parse both
      // of these values as quirks-mode colors and thus we would be changing
      // the links from blue to cyan.
      // https://github.com/apache/incubator-pagespeed-mod/issues/639
      {"A:link, A:visited { color: 0000ff }",
       "A:link,A:visited{color: 0000ff }"},

      // Unexpected ! uses in declarations.
      {".filehistory a img,#file img:hover{background:white url(data:image/png;"
       "base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAAAAAA6mKC9AAAAGElEQVQYV2N4DwX/"
       "oYBhgARgDJjEAAkAAEC99wFuu0VFAAAAAElFTkSuQmCC) repeat;"
       "background:white url(http://static.uncyc.org/skins/common/images/Checke"
       "r-16x16.png?2012-02-15T12:25:00Z) repeat!ie}",

       ".filehistory a img,#file img:hover{background:#fff url(data:image/png;"
       "base64,iVBORw0KGgoAAAANSUhEUgAAABAAAAAQCAAAAAA6mKC9AAAAGElEQVQYV2N4DwX/"
       "oYBhgARgDJjEAAkAAEC99wFuu0VFAAAAAElFTkSuQmCC) repeat;"
       "background:white url(http://static.uncyc.org/skins/common/images/Checke"
       "r-16x16.png?2012-02-15T12:25:00Z) repeat!ie}"},

      {"body{font:13px/1.231,clean;*font-size:small;*font:x-small;"
       "font-family:Arial !important}",

       "body{font:13px/1.231,clean;*font-size:small;*font:x-small;"
       "font-family:Arial!important}"},

      // https://github.com/apache/incubator-pagespeed-mod/issues/722
      {".a { color: red; }\n"
       "@import url('foo.css');\n"
       ".b { color: blue; }\n",

       ".a{color:red}@import url('foo.css');.b{color:#00f}"},

      // Ignoring chars at end of function.
      {"* html #profilePhoto {\n"
       "  height: expression((this.flag == undefined) ? (this.scrollHeight > "
       "500) ? this.flag = '500px' : 'auto' : '');\n"
       "}",

       "* html #profilePhoto{height: expression((this.flag == undefined) ? "
       "(this.scrollHeight > 500) ? this.flag = '500px' : 'auto' : '')}"},

      // Nonsense: (rgba(...)) (last line).
      // From http://yandex.st/www/1.473/touch-bem/pages-touch/index/_index.css
      {".b-search__button{position:relative;min-width:50px;margin:0 0 0 -1px;"
       "padding:1px 0 1px 1px;-webkit-border-top-left-radius:2px;"
       "border-top-left-radius:2px;-webkit-border-bottom-left-radius:2px;"
       "border-bottom-left-radius:2px;background:-webkit-gradient(linear,0 0,"
       "0 100%,from(rgba(192,192,192,.6)),to(rgba(49,49,49,.3)));"
       "background:-o-linear-gradient(top,(rgba(192,192,192,.6)),"
       "(rgba(49,49,49,.3)))}",

       ".b-search__button{position:relative;min-width:50px;margin:0 0 0 -1px;"
       "padding:1px 0 1px 1px;-webkit-border-top-left-radius:2px;"
       "border-top-left-radius:2px;-webkit-border-bottom-left-radius:2px;"
       "border-bottom-left-radius:2px;background:-webkit-gradient(linear,0 0,"
       "0 100%,from(rgba(192,192,192,.6)),to(rgba(49,49,49,.3)));"
       "background:-o-linear-gradient(top,(rgba(192,192,192,.6)),"
       "(rgba(49,49,49,.3)))}"},

      // Malformed: media type, "screen", must be first.
      {"@media (color) and screen { .a { color: red; } }",

       "@media (color) and screen { .a { color: red; } }"},

      // Do not "fix" by putting a space between 'and' and '('.
      {"@media only screen and(-webkit-min-device-pixel-ratio:1.5),"
       "only screen and(min--moz-device-pixel-ratio:1.5),"
       "only screen and(min-resolution:240dpi){"
       ".ui-icon-plus,.ui-icon-minus,.ui-icon-delete,.ui-icon-arrow-r,"
       ".ui-icon-arrow-l,.ui-icon-arrow-u,.ui-icon-arrow-d,.ui-icon-check,"
       ".ui-icon-gear,.ui-icon-refresh,.ui-icon-forward,.ui-icon-back,"
       ".ui-icon-grid,.ui-icon-star,.ui-icon-alert,.ui-icon-info,.ui-icon-home,"
       ".ui-icon-search,.ui-icon-searchfield:after,.ui-icon-checkbox-off,"
       ".ui-icon-checkbox-on,.ui-icon-radio-off,.ui-icon-radio-on{"
       "background-image:url(images/icons-36-white.png);"
       "-moz-background-size:776px 18px;-o-background-size:776px 18px;"
       "-webkit-background-size:776px 18px;background-size:776px 18px;}"
       ".ui-icon-alt{background-image:url(images/icons-36-black.png);}}",

       "@media only screen and(-webkit-min-device-pixel-ratio:1.5),"
       "only screen and(min--moz-device-pixel-ratio:1.5),"
       "only screen and(min-resolution:240dpi){"
       ".ui-icon-plus,.ui-icon-minus,.ui-icon-delete,.ui-icon-arrow-r,"
       ".ui-icon-arrow-l,.ui-icon-arrow-u,.ui-icon-arrow-d,.ui-icon-check,"
       ".ui-icon-gear,.ui-icon-refresh,.ui-icon-forward,.ui-icon-back,"
       ".ui-icon-grid,.ui-icon-star,.ui-icon-alert,.ui-icon-info,.ui-icon-home,"
       ".ui-icon-search,.ui-icon-searchfield:after,.ui-icon-checkbox-off,"
       ".ui-icon-checkbox-on,.ui-icon-radio-off,.ui-icon-radio-on{"
       "background-image:url(images/icons-36-white.png);"
       "-moz-background-size:776px 18px;-o-background-size:776px 18px;"
       "-webkit-background-size:776px 18px;background-size:776px 18px;}"
       ".ui-icon-alt{background-image:url(images/icons-36-black.png);}}"},

      // No space between "and" and "(".
      {"@media all and(-webkit-max-device-pixel-ratio:10000),\n"
       "   not all and(-webkit-min-device-pixel-ratio:0) {\n"
       "\n"
       "\t:root .RadTreeView_rtl .rtPlus,\n"
       "\t:root .RadTreeView_rtl .rtMinus\n"
       "\t{\n"
       "\t\tposition: relative;\n"
       "\t\tmargin-left: 2px;\n"
       "\t\tmargin-right: -13px;\n"
       "\t\tright: -15px;\n"
       "\t}\n"
       "}\n",

       "@media all and(-webkit-max-device-pixel-ratio:10000),\n"
       "   not all and(-webkit-min-device-pixel-ratio:0) {\n"
       "\n"
       "\t:root .RadTreeView_rtl .rtPlus,\n"
       "\t:root .RadTreeView_rtl .rtMinus\n"
       "\t{\n"
       "\t\tposition: relative;\n"
       "\t\tmargin-left: 2px;\n"
       "\t\tmargin-right: -13px;\n"
       "\t\tright: -15px;\n"
       "\t}\n"
       "}"},

      {"@media screen and (min-width: 0 \\0){.ending-actions li a .icon-top,.en"
       "ding-actions li a .icon-feed{vertical-align:text-bottom}.nav-previous{m"
       "argin:20px auto 0}}",

       "@media screen and (min-width: 0 \\0){.ending-actions li a .icon-top,.en"
       "ding-actions li a .icon-feed{vertical-align:text-bottom}.nav-previous{m"
       "argin:20px auto 0}}"},

      {"@media screen {\n"
       "  .foo { color: red; }\n"
       "  @font-face { font-family: 'Cibric'; }\n"
       "}\n",

       // Note: It is safe to pull @font-face above Rulesets:
       //   http://lists.w3.org/Archives/Public/www-style/2014Sep/0272.html
       // Note: We could combine these both into the same @media block, but
       // I (sligocki) am not convinced it's worth the effort.
       "@media screen{@font-face{font-family:'Cibric'}}"
       "@media screen{.foo{color:red}}"},
  };

  for (size_t i = 0; i < std::size(examples); ++i) {
    GoogleString id = absl::StrFormat("complex_css%d", i);
    ValidateRewrite(id, examples[i][0], examples[i][1], kExpectSuccess);
  }

  const char* parse_fail_examples[] = {
      // Bad syntax
      "}}",
      "@foobar this is totally wrong CSS syntax }",

      // Unclosed @media block.
      "@media screen and (max-width: 478px) {\n"
      "  .main-header h2 {\n"
      "    height: auto;\n"
      "    margin-top: 2px;\n"
      "    width: 70px;\n",

      // Things discovered in the wild by shanemc:

      // Zero width space <U+200B> = \xE2\x80\x8B
      // http://zenpencils.com/wp-content/plugins/zpcustomselectmenu/ddSlick.css
      "   .dd-container { \n"
      "           position:relative; \n"
      "           margin:0px;\n"
      "   }\xE2\x80\x8B \n"
      "   .dd-selected-text { \n"
      "           font-weight:bold;\n"
      "           cursor:pointer !important;\n"
      "   }\xE2\x80\x8B",

      // !important in selectors.
      // From http://mstatic.allegrostatic.pl/allegro/touch/css/style.min.css
      "-moz-appearance:none!important;html{height:100%}",
      "-moz-foo { -webkit-bar: -ie-quuz }",
  };

  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  for (size_t i = 0; i < std::size(parse_fail_examples); ++i) {
    GoogleString id = absl::StrFormat("complex_css_parse_fail%d", i);
    ValidateFailParse(id, parse_fail_examples[i]);
  }
}

// Most tests are run with set_always_rewrite_css(true),
// but all production use has set_always_rewrite_css(false).
// This test makes sure that setting to false still does what we intend.
TEST_F(CssFilterTest, NoAlwaysRewriteCss) {
  // When we force always_rewrite_css, we can expand some statements.
  // Note: when this example is fixed in the minifier, this test will break :/
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(true);
  DebugWithMessage("");
  server_context()->ComputeSignature(options());
  ValidateRewrite("expanding_example", "@import 'http://www.example.com';",
                  "@import url(http://www.example.com);", kExpectSuccess);

  // With it set false, we do not expand CSS (as long as we didn't do anything
  // else, like rewrite sub-resources.
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(false);
  DebugWithMessage("<!--CSS rewrite failed: Cannot improve %url%-->");
  server_context()->ComputeSignature(options());
  ValidateRewrite("non_expanding_example", "@import 'http://www.example.com';",
                  "@import 'http://www.example.com';", kExpectNoChange);

  // When we force always_rewrite_css, we allow rewriting something to nothing.
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(true);
  DebugWithMessage("");
  server_context()->ComputeSignature(options());
  ValidateRewrite("contracting_example", "  ", "", kExpectSuccess);

  // We still contract it with set_always_rewrite_css(false).
  // Note: In the past we did not allow rewrites that resulted in empty output.
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(false);
  server_context()->ComputeSignature(options());
  ValidateRewrite("contracting_example2", "  ", "", kExpectSuccess);
}

TEST_F(CssFilterTest, GroupRuleSheetPassesBytesGate) {
  // Production runs with always_rewrite_css(false): a rewrite is only used
  // when it saves bytes. A sheet wrapped whole in @layer used to be one
  // opaque verbatim region — zero bytes saved, dropped as "Cannot improve".
  // Minification inside the group body must flip that gate.
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(false);
  server_context()->ComputeSignature(options());
  ValidateRewrite("group_rule_bytes_gate",
                  "@layer base {\n  .a { top: 0px; }\n}\n",
                  "@layer base{.a{top:0}}", kExpectSuccess);
}

TEST_F(CssFilterTest, MediaRangeSyntaxMinified) {
  // MQ4 range syntax is captured as a raw media expression: the block
  // minifies with the expression bytes verbatim.
  ValidateRewrite("media_range_syntax",
                  "@media (width >= 768px) { .a { color: red; } }",
                  "@media (width >= 768px){.a{color:red}}", kExpectSuccess);
}

TEST_F(CssFilterTest, MediaStraySemicolonMinified) {
  // A trailing stray ';' inside an @media block used to fail the whole sheet,
  // so it was served unchanged. It now parses and minifies like any other.
  ValidateRewrite("media_stray_semicolon",
                  "@media screen { .a { color: red }; }",
                  "@media screen{.a{color:red}}", kExpectSuccess);
}

TEST_F(CssFilterTest, StraySemicolonWithoutBlockFallsBack) {
  // What follows the ';' has no block of its own, so there is nothing that
  // can be kept on its own: the original bytes must be served unchanged.
  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  ValidateFailParse("stray_semicolon_without_block",
                    "@media screen { .a { color: red }; .b } .c { top: 0px }");
}

TEST_F(CssFilterTest, BrokenGroupRuleFallsBack) {
  // EOF inside a group body preserves the parse error; with no fallback
  // configured the original bytes must be served unchanged.
  DebugWithMessage("<!--CSS rewrite failed: Parse error in %url%-->");
  ValidateFailParse("broken_group_rule",
                    "@supports (display: grid) { .a { color: red }");
}

TEST_F(CssFilterTest, RemoveComments) {
  ValidateRewrite("remove_comments", " /* This comment will be removed. */ ",
                  "", kExpectSuccess);
  ValidateRewrite("remove_comments_in_rule",
                  "a { /* gone */ color: red } /** doc comment */ b { }",
                  "a{color:red}b{}", kExpectSuccess);
}

TEST_F(CssFilterTest, KeepBangComment) {
  ValidateRewrite("keep_bang_comment",
                  "/*! Example 1.0 | (c) Someone | MIT */\n"
                  "  a  {  color : red  }\n",
                  "/*! Example 1.0 | (c) Someone | MIT */\na{color:red}",
                  kExpectSuccess);
}

TEST_F(CssFilterTest, KeepLicenseComment) {
  ValidateRewrite("keep_license_comment",
                  "/**\n * @license MIT\n * (c) Someone\n */\n"
                  "  a  {  color : red  }\n",
                  "/**\n * @license MIT\n * (c) Someone\n */\na{color:red}",
                  kExpectSuccess);
}

TEST_F(CssFilterTest, KeepPreserveComment) {
  ValidateRewrite("keep_preserve_comment",
                  "a { color : red }\n/* @preserve Attribution */\n",
                  "/* @preserve Attribution */\na{color:red}", kExpectSuccess);
}

TEST_F(CssFilterTest, KeepOnlyLicenseComments) {
  // Qualifying comments are kept in order, ordinary ones are dropped, and a
  // comment-like sequence inside a string or url() is not a comment.
  ValidateRewrite(
      "keep_only_license_comments",
      "/* ordinary */ /*! first */ a { content: \"/*! not a comment */\"; "
      "background: url(x/*! y */.png) } /* also ordinary */ "
      "/* @license second */ b { color : blue }",
      "/*! first */\n/* @license second */\n"
      "a{content:\"/*! not a comment */\";background: url(x/*! y */.png) }"
      "b{color:#00f}",
      kExpectSuccess);
}

TEST_F(CssFilterTest, KeepLicenseCommentAfterCharset) {
  // @charset must remain the first thing in the stylesheet.
  ValidateRewrite("keep_license_after_charset",
                  "@charset \"utf-8\";\n/*! Keep me */\na { color : red }\n",
                  "@charset \"utf-8\";/*! Keep me */\na{color:red}",
                  kExpectSuccess);
}

TEST_F(CssFilterTest, KeepLicenseCommentInsideAtRule) {
  // A licence comment inside a rule's prelude is kept too, hoisted to the top.
  ValidateRewrite("keep_license_in_at_rule",
                  "@media /*! m */ screen { a { color : red } }",
                  "/*! m */\n@media screen{a{color:red}}", kExpectSuccess);
}

TEST_F(CssFilterTest, InlineCssOptimizedFromCache) {
  const char in_css[] = "body {color:DECAFB}";
  const char out_css[] = "body{color:DECAFB}";
  ValidateRewrite("css_html", in_css, out_css, kExpectSuccess);
  ValidateRewrite("css_html", in_css, out_css, kExpectSuccess | kNoStatCheck);
}

TEST_F(CssFilterTest, NoQuirksModeFixes) {
  const char in_css[] = "body {color:DECAFB}";
  const char out_css[] = "body{color:DECAFB}";

  // Test that we don't parse the CSS in quirks-mode in HTML.
  ValidateRewrite("quirks_html", in_css, out_css, kExpectSuccess);

  // Test that the same thing happens in XHTML.
  SetDoctype(kXhtmlDtd);
  ValidateRewrite("quirks_xhtml", in_css, out_css,
                  kExpectSuccess | kNoStatCheck);
  // Note: We must use kNoStatCheck, because this will use the cached result
  // from the HTML case and thus not record accurate savings.
}

// http://github.com/apache/incubator-pagespeed-mod/issues/324
TEST_F(CssFilterTest, RetainExtraHeaders) {
  GoogleString url = StrCat(kTestDomain, "retain.css");
  SetResponseWithDefaultHeaders(url, kContentTypeCss, kInputStyle, 300);
  TestRetainExtraHeaders("retain.css", "cf", "css");
}

TEST_F(CssFilterTest, RewriteStyleAttribute) {
  // Test that nothing happens if rewriting is disabled (default).
  ValidateNoChanges("RewriteStyleAttribute",
                    "<div style='background-color: #f00; color: yellow;'/>");

  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  // Test no rewriting.
  ValidateNoChanges("no-rewriting",
                    "<div style='background-color:red;color:#ff0'/>");

  // Test successful rewriting.
  ValidateExpected("rewrite-simple",
                   "<div style='background-color: #f00; color: yellow;'/>",
                   "<div style='background-color:red;color:#ff0'/>");
  // Rewritten elements with style attributes don't have any log entries.
  EXPECT_EQ(0, rewrite_driver()
                   ->request_context()
                   ->log_record()
                   ->logging_info()
                   ->rewriter_info()
                   .size());

  SetFetchResponse404("404.css");
  static const char kMixedInput[] =
      "<div style=\""
      "  background-image: url('images/watch-icons.png?1');\n"
      "  background-position: -19px 60%;\""
      ">\n"
      "<link rel=stylesheet href='404.css'>\n"
      "<span style=\"font-family: Verdana\">Verdana</span>\n"
      "</div>";
  static const char kMixedOutput[] =
      "<div style=\""
      "background-image:url(images/watch-icons.png?1);"
      "background-position:-19px 60%\""
      ">\n"
      "<link rel=stylesheet href='404.css'>"
      "<!--4xx status code, preventing rewriting of"
      " http://test.com/404.css-->\n"
      "<span style=\"font-family:Verdana\">Verdana</span>\n"
      "</div>";
  ValidateExpected("rewrite-mixed", kMixedInput, kMixedOutput);

  // Test that nothing happens if we have a style attribute on a style element,
  // which is actually invalid.
  ValidateNoChanges(
      "rewrite-style-with-style",
      "<style style='background-color: #f00; color: yellow;'></style>");
}

TEST_F(CssFilterTest, RewriteStyleAttributeDifferentDirsNoUrl) {
  // Make sure we don't pointlessly produce different cache keys for
  // attribute CSS w/o URLs in different directories.
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  const char kCss[] = "color : yellow;  ";
  const char kMinCss[] = "color:#ff0";

  ValidateExpected("main_page", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  ValidateExpected("subdir/file", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  EXPECT_EQ(1, statistics()->GetVariable(CssFilter::kBlocksRewritten)->Get());
}

TEST_F(CssFilterTest, RewriteStyleAttributeDifferentDirsAbsUrl) {
  // Make sure we don't pointlessly produce different cache keys for
  // attribute CSS with same absolute URLs in different directories.
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  const char kCss[] = "background : url(http://example.com/artful.png); ";
  const char kMinCss[] = "background:url(http://example.com/artful.png)";

  ValidateExpected("main_page", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  ValidateExpected("subdir/file", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  EXPECT_EQ(1, statistics()->GetVariable(CssFilter::kBlocksRewritten)->Get());
}

TEST_F(CssFilterTest, RewriteStyleAttributeDifferentDirsRelUrl) {
  // When URLs inside the inline CSS are relative (and resolve to different
  // bases) we should get 2 separate rewrites.
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  const char kCss[] = "background : url(artful.png); ";
  const char kMinCss[] = "background:url(artful.png)";

  ValidateExpected("main_page", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  ValidateExpected("subdir/file", StrCat("<div style='", kCss, "'/>"),
                   StrCat("<div style='", kMinCss, "'/>"));

  EXPECT_EQ(2, statistics()->GetVariable(CssFilter::kBlocksRewritten)->Get());
}

TEST_F(CssFilterTest, RewriteStyleAttributeDifferentDirsManyUrls) {
  // The cache key of attribute CSS resolves its URLs against the base up to a
  // bound. Past it the base is part of the key instead: the same
  // absolute URLs as in RewriteStyleAttributeDifferentDirsAbsUrl then give 2
  // separate rewrites.
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  const char kCss[] = "background : url(http://example.com/artful.png); ";
  const char kMinCss[] = "background:url(http://example.com/artful.png)";
  const int kNumUrls = 4096;  // Times the length of either base: over 64k.
  GoogleString css, min_css;
  for (int i = 0; i < kNumUrls; ++i) {
    StrAppend(&css, kCss);
    StrAppend(&min_css, i == 0 ? "" : ";", kMinCss);
  }

  ValidateExpected("main_page", StrCat("<div style='", css, "'/>"),
                   StrCat("<div style='", min_css, "'/>"));

  ValidateExpected("subdir/file", StrCat("<div style='", css, "'/>"),
                   StrCat("<div style='", min_css, "'/>"));

  EXPECT_EQ(2, statistics()->GetVariable(CssFilter::kBlocksRewritten)->Get());
}

TEST_F(CssFilterTest, DontAbsolutifyCssImportUrls) {
  // Since we are not using a proxy URL namer (TestUrlNamer) nor any
  // domain rewriting/sharding, we expect the relative URLs in
  // the @import's to be passed though untouched.
  const char styles_filename[] = "styles.css";
  const char styles_css[] =
      ".background_red{background-color:red}"
      ".foreground_yellow{color:#ff0}";
  const GoogleString css_in =
      StrCat("@import url(media/print.css) print;",
             "@import url(media/screen.css) screen;", styles_css);
  SetResponseWithDefaultHeaders(styles_filename, kContentTypeCss, css_in, 100);

  static const char html_prefix[] =
      "<head>\n"
      "  <title>Example style outline</title>\n"
      "  <!-- Style starts here -->\n"
      "  <style type='text/css'>";
  static const char html_suffix[] =
      "</style>\n"
      "  <!-- Style ends here -->\n"
      "</head>";

  GoogleString html = StrCat(html_prefix, css_in, html_suffix);

  ValidateNoChanges("dont_absolutify_css_import_urls", html);
}

TEST_F(CssFilterTest, DontAbsolutifyEmptyUrl) {
  // Ensure that an empty URL is left as-is and is not absolutified.
  const char kEmptyUrlRule[] = "#gallery { list-style: none outside url(''); }";
  const char kNoUrlRule[] = "#gallery{list-style:none outside url()}";
  ValidateRewrite("empty_url_in_rule", kEmptyUrlRule, kNoUrlRule,
                  kExpectSuccess);

  const char kEmptyUrlImport[] = "@import url('');";
  const char kNoUrlImport[] = "@import url();";
  ValidateRewrite("empty_url_in_import", kEmptyUrlImport, kNoUrlImport,
                  kExpectSuccess);
}

TEST_F(CssFilterTest, WebpRewriting) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebp();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

// With mismatched hashes served publicly, a stylesheet under a stale hash is
// public only as rewritten for a client with no image capabilities.  Rewritten
// for a client that accepts WebP it points at ".webp" images, and stays
// private.
TEST_F(CssFilterTest, PublicMismatchedHashCssForWebpClientIsPrivate) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  options()->set_image_jpeg_quality_for_save_data(35);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);
  server_context()->ComputeSignature(options());
  UseMd5Hasher();

  // Lifetimes longer than the implicit one, so the shorter one shows.
  AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFile), kPuzzleJpgFile,
                       kContentTypeJpeg, 1000);
  SetResponseWithDefaultHeaders(
      "foo.css", kContentTypeCss,
      StrCat("body{background:url(", kPuzzleJpgFile, ")}"), 1000);
  const GoogleString stale_css =
      StrCat(kTestDomain, "A.foo.css.pagespeed.cf.0.css");

  GoogleString content;
  ResponseHeaders headers;
  // Each case runs twice: rebuilt, then answered from the stored result.
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    content.clear();
    headers.Clear();
    ClearRewriteDriver();
    SetCurrentUserAgent("null");
    SetDriverRequestHeaders();
    ASSERT_TRUE(FetchResourceUrl(stale_css, &content, &headers));
    EXPECT_TRUE(StringPiece(content).ends_with(".jpg)}")) << content;
    EXPECT_TRUE(headers.IsProxyCacheable());
    EXPECT_FALSE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
    EXPECT_LT(RewriteOptions::kDefaultImplicitCacheTtlMs,
              headers.cache_ttl_ms());

    content.clear();
    headers.Clear();
    ClearRewriteDriver();
    SetupForWebp();
    SetDriverRequestHeaders();
    ASSERT_TRUE(FetchResourceUrl(stale_css, &content, &headers));
    EXPECT_TRUE(StringPiece(content).ends_with(".webp)}")) << content;
    EXPECT_FALSE(headers.IsProxyCacheable());
    EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
    EXPECT_EQ(RewriteOptions::kDefaultImplicitCacheTtlMs,
              headers.cache_ttl_ms());

    // A client that asks for the Save-Data quality: JPEG images, private.
    content.clear();
    headers.Clear();
    ClearRewriteDriver();
    SetCurrentUserAgent("null");
    AddRequestAttribute(HttpAttributes::kSaveData, "on");
    SetDriverRequestHeaders();
    ASSERT_TRUE(FetchResourceUrl(stale_css, &content, &headers));
    EXPECT_TRUE(StringPiece(content).ends_with(".jpg)}")) << content;
    EXPECT_FALSE(headers.IsProxyCacheable());
    EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
    EXPECT_EQ(RewriteOptions::kDefaultImplicitCacheTtlMs,
              headers.cache_ttl_ms());
  }
}

// With image inlining in CSS on, a stylesheet is rewritten differently for a
// client that supports inlined images, so its answer under a stale hash is
// private.
TEST_F(CssFilterTest, PublicMismatchedHashCssForInliningClientIsPrivate) {
  static const char kInliningUserAgent[] =
      "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/535.19 "
      "(KHTML, like Gecko) Chrome/18.0.1025.151 Safari/535.19";
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->set_css_image_inline_max_bytes(1);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);
  server_context()->ComputeSignature(options());
  UseMd5Hasher();

  SetResponseWithDefaultHeaders("foo.css", kContentTypeCss,
                                "body { color: red }", 1000);
  const GoogleString stale_css =
      StrCat(kTestDomain, "A.foo.css.pagespeed.cf.0.css");

  GoogleString content;
  ResponseHeaders headers;
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    content.clear();
    headers.Clear();
    ClearRewriteDriver();
    SetCurrentUserAgent("null");
    SetDriverRequestHeaders();
    ASSERT_TRUE(FetchResourceUrl(stale_css, &content, &headers));
    EXPECT_EQ("body{color:red}", content);
    EXPECT_TRUE(headers.IsProxyCacheable());
    EXPECT_LT(RewriteOptions::kDefaultImplicitCacheTtlMs,
              headers.cache_ttl_ms());

    content.clear();
    headers.Clear();
    ClearRewriteDriver();
    SetCurrentUserAgent(kInliningUserAgent);
    SetDriverRequestHeaders();
    ASSERT_TRUE(FetchResourceUrl(stale_css, &content, &headers));
    EXPECT_EQ("body{color:red}", content);
    EXPECT_FALSE(headers.IsProxyCacheable());
    EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
    EXPECT_EQ(RewriteOptions::kDefaultImplicitCacheTtlMs,
              headers.cache_ttl_ms());
  }
}

TEST_F(CssFilterTest, WebpLaRewriting) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, WebpLaWithFlagRewriting) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, NoWebpRewritingFromJpgIfDisabled) {
  options()->ClearSignatureForTesting();
  options()->DisableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebp();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.jpg",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, WebpRewritingFromJpgWithWebpFlagWebpLaUa) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, WebpRewritingFromJpgWithWebpFlagWebpUa) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebp();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, NoWebpLaRewritingFromJpgIfDisabled) {
  options()->ClearSignatureForTesting();
  options()->DisableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kPuzzleJpgFile, kContentTypeJpeg, "x%s.pagespeed.ic.0.jpg",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, NoWebpRewritingFromPngIfDisabled) {
  options()->ClearSignatureForTesting();
  options()->DisableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebp();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kBikePngFile, kContentTypePng, "x%s.pagespeed.ic.0.png",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, WebpRewritingFromPngWithWebpFlagWebpLaUa) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kBikePngFile, kContentTypePng, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, WebpRewritingFromPngWithWebpFlagWebpUa) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_recompress_quality(85);
  SetupForWebp();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kBikePngFile, kContentTypePng, "x%s.pagespeed.ic.0.webp",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, NoWebpLaRewritingFromPngIfDisabled) {
  options()->ClearSignatureForTesting();
  options()->DisableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_jpeg_recompress_quality(85);
  SetupForWebpLossless();
  server_context()->ComputeSignature(options());

  TestWebpRewriting(kBikePngFile, kContentTypePng, "x%s.pagespeed.ic.0.png",
                    "A.%s.pagespeed.cf.0.css");
}

TEST_F(CssFilterTest, DontAbsolutifyUrlsIfNoDomainMapping) {
  // We are not using a proxy URL namer (TestUrlNamer) nor any domain
  // rewriting/sharding, so relative URLs can stay relative.
  const char css_input[] =
      "body{background:url(a.png)}"
      "@foobar {background: url(a.png), url( http://test.com/b.png ), "
      "url('sub/c.png'), url( \"/sub/d.png\"  )}";
  // with image rewriting
  TestUrlAbsolutification(
      "dont_absolutify_unparseable_urls_etc_with", css_input, css_input,
      true /* expect_unparseable_section */, true /* enable_image_rewriting */,
      false /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "dont_absolutify_unparseable_urls_etc_without", css_input, css_input,
      true /* expect_unparseable_section */, false /* enable_image_rewriting */,
      false /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, AbsolutifyUnparseableUrlsWithDomainMapping) {
  // We are not using a proxy URL namer (TestUrlNamer) but we ARE mapping and
  // sharding domains, so we expect the relative URLs to be absolutified.
  const char css_input[] =
      "body{background:url(a.png)}"
      "@foobar {background: url(a.png), url( http://test.com/b.png ), "
      "url('sub/c.png'), url( \"/sub/d.png\"  )}";
  const char css_output[] =
      "body{background:url(http://cdn2.com/a.png)}"
      "@foobar {background: url(http://cdn2.com/a.png), "
      "url(http://cdn1.com/b.png), "
      "url('http://cdn1.com/sub/c.png'), "
      "url(\"http://cdn2.com/sub/d.png\")}";
  // with image rewriting
  TestUrlAbsolutification(
      "absolutify_unparseable_urls_etc_with", css_input, css_output,
      true /* expect_unparseable_section */, true /* enable_image_rewriting */,
      false /* enable_proxy_mode */, true /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "absolutify_unparseable_urls_etc_without", css_input, css_output,
      true /* expect_unparseable_section */, false /* enable_image_rewriting */,
      false /* enable_proxy_mode */, true /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, AbsolutifyGroupRuleUrlsWithDomainMapping) {
  // url()s inside @supports/@layer bodies are parsed declarations, so the
  // textual unparseable-section path never sees them: absolutification must
  // recurse into group bodies (both plain rulesets and body @font-face) or
  // domain-mapped/proxied CSS keeps broken relative url()s. Note the group
  // sheet parses cleanly — no unparseable section.
  const char css_input[] =
      "@supports (display: grid) { body { background: url(a.png) } }"
      "@layer base { @font-face { src: url(sub/c.png) } }";
  const char css_output[] =
      "@supports (display: grid)"
      "{body{background:url(http://cdn2.com/a.png)}}"
      "@layer base{@font-face{src:url(http://cdn1.com/sub/c.png)}}";
  TestUrlAbsolutification(
      "absolutify_group_rule_urls", css_input, css_output,
      false /* expect_unparseable_section */,
      false /* enable_image_rewriting */, false /* enable_proxy_mode */,
      true /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, AbsolutifyGroupRulePreludeUrlWithDomainMapping) {
  // A url() in a group-rule prelude is invisible to the parsed-declaration
  // walk: the prelude is opaque bytes. This sheet parses cleanly, so
  // unparseable_detected() is false and the textual absolutify pass must be
  // enabled by the group rule's presence alone -- pre-777f36421 the
  // @supports block itself was an UnparsedRegion, which set the
  // unparseable-section mask and got its prelude urls absolutified.
  const char css_input[] =
      "@supports (background: image-set(url(a.png) 1x)) {"
      " body { background: url(sub/c.png) } }";
  const char css_output[] =
      "@supports (background: image-set(url(http://cdn2.com/a.png) 1x))"
      "{body{background:url(http://cdn1.com/sub/c.png)}}";
  TestUrlAbsolutification(
      "absolutify_group_rule_prelude_url", css_input, css_output,
      false /* expect_unparseable_section */,
      false /* enable_image_rewriting */, false /* enable_proxy_mode */,
      true /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, AbsolutifyMediaStraySemicolonUrlWithDomainMapping) {
  // The rule after a stray ';' in a block is kept verbatim together with the
  // ';', as an unparseable section. Its url()s must still be absolutified, by
  // the textual pass.
  const char css_input[] =
      "@media screen { .x { color: red }; .y { background: url(a.png) } }";
  const char css_output[] =
      "@media screen{.x{color:red}; "
      ".y { background: url(http://cdn2.com/a.png) }}";
  TestUrlAbsolutification("absolutify_media_stray_semicolon_url", css_input,
                          css_output, true /* expect_unparseable_section */,
                          false /* enable_image_rewriting */,
                          false /* enable_proxy_mode */,
                          true /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, DontAbsolutifyCursorUrlsWithoutDomainMapping) {
  // Ensure that cursor URLs are left alone when there's nothing to do.
  const char css_input[] =
      ":link,:visited { cursor: url(example.svg) pointer }";
  const char expected_output[] =
      ":link,:visited{cursor:url(example.svg) pointer}";
  // with image rewriting
  TestUrlAbsolutification(
      "dont_absolutify_cursor_urls_etc_with", css_input, expected_output,
      false /* expect_unparseable_section */, true /* enable_image_rewriting */,
      false /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "dont_absolutify_cursor_urls_etc_without", css_input, expected_output,
      false /* expect_unparseable_section */,
      false /* enable_image_rewriting */, false /* enable_proxy_mode */,
      false /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, AbsolutifyCursorUrlsWithDomainMapping) {
  // Ensure that cursor URLs are correctly absolutified.
  const char css_input[] =
      ":link,:visited { cursor: url(example.svg) pointer }";
  const char expected_output[] =
      ":link,:visited{cursor:url(http://cdn2.com/example.svg) pointer}";
  TestUrlAbsolutification(
      "absolutify_cursor_urls_with_domain_mapping", css_input, expected_output,
      false /* expect_unparseable_section */, true /* enable_image_rewriting */,
      false /* enable_proxy_mode */, true /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTest, SimpleFetch) {
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "style.css"),
                                kContentTypeCss, kInputStyle, 100);
  GoogleString output;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "cf", "0", "style.css", "css"), &output));
  EXPECT_EQ(kOutputStyle, output);
}

TEST_F(CssFilterTest, SimpleFetchUnhealthy) {
  lru_cache()->set_is_healthy(false);
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "style.css"),
                                kContentTypeCss, kInputStyle, 100);
  GoogleString output;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "cf", "0", "style.css", "css"), &output));
  EXPECT_EQ(kOutputStyle, output);
}

// The leading letter of a legacy CSS URL is accepted so that such URLs still
// resolve; it no longer carries meaning, so the result is the one built for
// the requesting client, as for the A. form.
TEST_F(CssFilterTest, LegacyLetterUrlStillFetches) {
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "style.css"),
                                kContentTypeCss, kInputStyle, 100);
  for (const char* leaf :
       {"W.style.css.pagespeed.cf.0.css", "V.style.css.pagespeed.cf.0.css"}) {
    GoogleString output;
    ASSERT_TRUE(FetchResourceUrl(StrCat(kTestDomain, leaf), &output)) << leaf;
    EXPECT_EQ(kOutputStyle, output) << leaf;
  }
}

// Make sure we correctly decode the previously unexpected I.. format.
// http://github.com/apache/incubator-pagespeed-mod/issues/427
TEST_F(CssFilterTest, EmptyLeafFetch) {
  // CSS URL ends in /
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "style/"), kContentTypeCss,
                                kInputStyle, 100);

  GoogleString output;
  // Note: We intentionally do not use Encode() to make this test as explicit
  // as possible. We just want to test that we correctly deal with the
  // unexpected I.. format. EmptyLeafFull tests the full flow and thus
  // will continue to test the right thing if the encoding changes.
  ASSERT_TRUE(FetchResourceUrl(
      StrCat(kTestDomain, "style/I..pagespeed.cf.Hash.css"), &output));
  EXPECT_EQ(kOutputStyle, output);
}

// Make sure we correctly rewrite, encode and decode a CSS URL with empty leaf.
// http://github.com/apache/incubator-pagespeed-mod/issues/427
TEST_F(CssFilterTest, EmptyLeafFull) {
  // CSS URL ends in /
  ValidateRewriteExternalCssUrl("empty_leaf", StrCat(kTestDomain, "style/"),
                                kInputStyle, kOutputStyle, kExpectSuccess);
}

TEST_F(CssFilterTest, UnauthorizedCssResource) {
  GoogleUrl gurl("http://unauth.example.com/style.css");
  DebugWithMessage(
      StrCat("<!--",
             rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
                 gurl, RewriteDriver::InputRole::kStyle),
             "-->"));
  ValidateRewriteExternalCssUrl("unauth", gurl.Spec(), kInputStyle, kInputStyle,
                                kExpectNoChange);
}

TEST_F(CssFilterTest, FlushInInlineCss) {
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<html><body><style>.a { co");
  // Flush in middle of inline CSS.
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("lor: red; }</style></body></html>");
  rewrite_driver()->FinishParse();

  // Expect text to be rewritten because it is coalesced.
  // HtmlParse will send events like this to filter:
  //   StartElement style
  //   Flush
  //   Characters ...
  //   EndElement style
  EXPECT_EQ("<html><body><style>.a{color:red}</style></body></html>",
            output_buffer_);
  // Inlined rewritten css don't have any log entries.
  EXPECT_EQ(0, rewrite_driver()
                   ->request_context()
                   ->log_record()
                   ->logging_info()
                   ->rewriter_info()
                   .size());
}

TEST_F(CssFilterTest, InlineCssWithExternalUrlAndDelayCache) {
  GoogleString img_url = StrCat(kTestDomain, "a.jpg");
  AddFileToMockFetcher(img_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  server_context()->ComputeSignature(options());

  // Delay the http cache lookup for the image so that it is not rewritten.
  delay_cache()->DelayKey(HttpCacheKey(img_url));

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html><body>"
      "<style>body{background:url(a.jpg)}</style>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("</body></html>");
  delay_cache()->ReleaseKey(HttpCacheKey(img_url));
  rewrite_driver()->FinishParse();

  EXPECT_EQ(
      "<html><body><style>body{background:url(a.jpg)}</style>"
      "<!--deadline_exceeded for filter CssFilter--></body></html>",
      output_buffer_);

  // There was previously a bug where we were logging this as a successful
  // application of the css filter. Make sure that this case isn't logged.
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
}

TEST_F(CssFilterTest, FlushInEndTag) {
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<html><body><style>.a { color: red; }</st");
  // Flush in middle of closing </style> tag.
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("yle></body></html>");
  rewrite_driver()->FinishParse();

  // Expect text to be rewritten because it is coalesced.
  // HtmlParse will send events like this to filter:
  //   StartElement style
  //   Characters ...
  //   Flush
  //   EndElement style
  EXPECT_EQ("<html><body><style>.a{color:red}</style></body></html>",
            output_buffer_);
}

// See: http://www.alistapart.com/articles/alternate/
//  and http://www.w3.org/TR/html4/present/styles.html#h-14.3.1
TEST_F(CssFilterTest, AlternateStylesheet) {
  SetResponseWithDefaultHeaders("foo.css", kContentTypeCss, kInputStyle, 100);

  const char html_format[] = "<link rel='%s' href='%s' title='foo'>";
  const GoogleString new_url = Encode("", "cf", "0", "foo.css", "css");

  ValidateExpected("preferred_stylesheet",
                   absl::StrFormat(html_format, "stylesheet", "foo.css"),
                   absl::StrFormat(html_format, "stylesheet", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet",
      absl::StrFormat(html_format, "alternate stylesheet", "foo.css"),
      absl::StrFormat(html_format, "alternate stylesheet", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet2",
      absl::StrFormat(html_format, " StyleSheet alterNATE  ", "foo.css"),
      absl::StrFormat(html_format, " StyleSheet alterNATE  ", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet_and_more",
      absl::StrFormat(html_format, "  foo stylesheet alternate bar ",
                      "foo.css"),
      absl::StrFormat(html_format, "  foo stylesheet alternate bar ",
                      new_url.c_str()));

  ValidateNoChanges(
      "alternate_not_stylesheet",
      absl::StrFormat(html_format, "alternate snowflake", "foo.css"));
}

TEST_F(CssFilterTest, AbsolutifyServingFallback) {
  const char css_input[] =
      "@import url(x.ss);\n"
      "body { background: url(a.png); }\n";
  const char expected_output[] =
      "@import url(http://cdn.example.com/x.ss);"
      "body{background:url(http://cdn.example.com/a.png)}";

  UseMd5Hasher();
  options()->ClearSignatureForTesting();
  options()->SetRewriteLevel(RewriteOptions::kPassThrough);
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kRewriteDomains);
  DomainLawyer* domain_lawyer = options()->WriteableDomainLawyer();
  domain_lawyer->AddRewriteDomainMapping("http://cdn.example.com", kTestDomain,
                                         message_handler());
  server_context()->ComputeSignature(options());
  SetResponseWithDefaultHeaders("foo.css", kContentTypeCss, css_input, 100);

  GoogleString url =
      Encode(kTestDomain, "cf", "0" /* wrong hash */, "foo.css", "css");

  TestFallbackFetch(url, expected_output);
  TestFallbackFetch(url, expected_output);
}

TEST_F(CssFilterTest, BasicCsp) {
  EnableDebug();
  SetResponseWithDefaultHeaders("styles/a.css", kContentTypeCss, kInputStyle,
                                100);
  SetResponseWithDefaultHeaders("uploads/sneaky.png", kContentTypeCss,
                                kInputStyle, 100);

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src */styles/ \">";
  ValidateExpected(
      "basic_csp",
      StrCat(kCsp, CssLinkHref("styles/a.css"),
             CssLinkHref("uploads/sneaky.png")),
      StrCat(kCsp, CssLinkHref(Encode("styles/", "cf", "0", "a.css", "css")),
             CssLinkHref("uploads/sneaky.png"),
             "<!--The preceding resource was not rewritten "
             "because CSP disallows its fetch-->"));
}

TEST_F(CssFilterTest, InlineCsp) {
  EnableDebug();
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src */styles/ \">";
  static const char kCss[] = "<style>* { display: stylish; }</style>";
  static const char kStyledDiv[] = "<div style='background-color: #f00; '/>";

  ValidateExpected(
      "inline_css", StrCat(kCsp, kCss, kStyledDiv),
      StrCat(kCsp, kCss,
             "<!--Avoiding modifying inline style with CSP present-->",
             kStyledDiv,
             "<!--Avoiding modifying inline style with CSP present-->"));
}

TEST_F(CssFilterTest, InlineCspNonceOrUnsafeInlineMinifies) {
  EnableDebug();

  static const char kCss[] =
      "<style nonce=\"abc123\">* { display: stylish; }</style>";
  static const char kMinCss[] =
      "<style nonce=\"abc123\">*{display:stylish}</style>";
  static const char kNonceCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src 'nonce-abc123'\">";
  ValidateExpected("inline_css_nonce", StrCat(kNonceCsp, kCss),
                   StrCat(kNonceCsp, kMinCss));

  static const char kUnsafeInlineCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src 'unsafe-inline'\">";
  ValidateExpected("inline_css_unsafe_inline", StrCat(kUnsafeInlineCsp, kCss),
                   StrCat(kUnsafeInlineCsp, kMinCss));
}

TEST_F(CssFilterTest, InlineCspHashLeavesStyleUnchanged) {
  EnableDebug();

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src 'sha256-abc123' 'nonce-abc123'\">";
  static const char kCss[] =
      "<style nonce=\"abc123\">* { display: stylish; }</style>";
  ValidateExpected(
      "inline_css_hash", StrCat(kCsp, kCss),
      StrCat(kCsp, kCss,
             "<!--Avoiding modifying inline style with CSP present-->"));
}

TEST_F(CssFilterTest, RenderCsp) {
  EnableDebug();
  SetResponseWithDefaultHeaders("styles/a.css", kContentTypeCss, kInputStyle,
                                100);
  SetResponseWithDefaultHeaders("uploads/sneaky.png", kContentTypeCss,
                                kInputStyle, 100);

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"style-src */styles/a.css \">";

  // No CSP -> fine.
  ValidateExpected("no_csp", CssLinkHref("styles/a.css"),
                   CssLinkHref(Encode("styles/", "cf", "0", "a.css", "css")));

  // CSP applied at render time, from cached result.
  ValidateExpected(
      "render_csp", StrCat(kCsp, CssLinkHref("styles/a.css")),
      StrCat(kCsp, CssLinkHref("styles/a.css"),
             "<!--PageSpeed output (by CssFilter) not permitted by "
             "Content Security Policy-->"));
}

TEST_F(CssFilterTest, InlineCspIrrelevant) {
  EnableDebug();
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());

  // We don't worry about not-style, not-default CSP.
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src */images/ \">";

  static const char kCss[] = "<style>* { display: stylish; }</style>";
  static const char kMinCss[] = "<style>*{display:stylish}</style>";
  static const char kStyledDiv[] = "<div style='background-color: #f00; '/>";
  static const char kMinStyledDiv[] = "<div style='background-color:red'/>";

  ValidateExpected("inline_css", StrCat(kCsp, kCss, kStyledDiv),
                   StrCat(kCsp, kMinCss, kMinStyledDiv));
}

class CssFilterTestUrlNamer : public CssFilterTest {
 public:
  CssFilterTestUrlNamer() {
    // We need a subclass to do this because of the timing of construction
    // and SetUp calls, and doing it after all that doesn't inject it in all
    // right places.
    SetUseTestUrlNamer(true);
  }
};

TEST_F(CssFilterTestUrlNamer, AbsolutifyUnparseableUrls) {
  // Here we ARE using a proxy URL namer (TestUrlNamer) so the URLs in
  // unparseable CSS must be absolutified.
  const char css_input[] =
      "@foobar { background: url(a.png), url( http://test.com/b.png ), "
      "url('sub/c.png'), url( \"/sub/d.png\"  ); }\n";
  const char expected_output[] =
      "@foobar { background: "
      "url(http://test.com/a.png), "
      "url( http://test.com/b.png ), "  // already absolute means no change
      "url('http://test.com/sub/c.png'), "
      "url(\"http://test.com/sub/d.png\"); }";
  // with image rewriting
  TestUrlAbsolutification(
      "absolutify_unparseable_urls_with", css_input, expected_output,
      true /* expect_unparseable_section */, true /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "do_absolutify_unparseable_urls_without", css_input, expected_output,
      true /* expect_unparseable_section */, false /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTestUrlNamer, AbsolutifyParseableUrls) {
  // Here we are using a proxy URL namer (TestUrlNamer) but the URLs in the
  // CSS isn't rewritten by the image rewriter, but we still must absolutify.
  const char css_input[] = "body { background: url(a.png); }\n";
  const char expected_output[] = "body{background:url(http://test.com/a.png)}";
  // with image rewriting
  TestUrlAbsolutification(
      "absolutify_parseable_urls_with", css_input, expected_output,
      false /* expect_unparseable_section */, true /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "absolutify_parseable_urls_without", css_input, expected_output,
      false /* expect_unparseable_section */,
      false /* enable_image_rewriting */, true /* enable_proxy_mode */,
      false /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTestUrlNamer, AbsolutifyOtherUrlsWithProxy) {
  // Ensure that non-rewritten URLs are correctly absolutified.
  const char css_input[] =
      ":link,:visited { cursor: url(example.svg) pointer }\n"
      ".png .itab_prev { behavior: url(/js/iepngfix.htc) }\n"
      ".foo { bar: url('baz.ext'); }";
  const char expected_output[] =
      ":link,:visited{cursor:url(http://test.com/example.svg) pointer}"
      ".png .itab_prev{behavior:url(http://test.com/js/iepngfix.htc)}"
      ".foo{bar:url(http://test.com/baz.ext)}";
  TestUrlAbsolutification(
      "absolutify_other_urls_with_proxy", css_input, expected_output,
      false /* expect_unparseable_section */, true /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
}

TEST_F(CssFilterTestUrlNamer, AbsolutifyWithBom) {
  // We ARE using a proxy URL namer (TestUrlNamer) so the URLs in unparseable
  // CSS must be absolutified. The CSS is unparseable because of the BOM.
  const char css_input[] =
      "\xEF\xBB\xBF"
      "@import url(x.ss);\n"
      "body { background: url(a.png); }\n";
  const char expected_output[] =
      "\xEF\xBB\xBF"
      "@import url(http://test.com/x.ss);"
      "body{background:url(http://test.com/a.png)}";
  // with image rewriting
  TestUrlAbsolutification(
      "absolutify_with_bom_with", css_input, expected_output,
      true /* expect_unparseable_section */, true /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
  // without image rewriting
  TestUrlAbsolutification(
      "do_absolutify_with_bom_without", css_input, expected_output,
      true /* expect_unparseable_section */, false /* enable_image_rewriting */,
      true /* enable_proxy_mode */, false /* enable_mapping_and_sharding */);
}

// On an HTML page an inline <style> whose rewritten text would hold markup is
// left alone, wherever it is.
TEST_F(CssFilterTest, InlineStyleThatWouldHoldMarkupIsLeftAlone) {
  SetHtmlMimetype();
  ValidateNoChanges("noscript",
                    "<noscript><style>*[title=\"\\3C/noscript\\3E\"] "
                    "{ color : red }</style></noscript>");
  ValidateNoChanges("select",
                    "<select><style>*[title=\"\\3C input\\3E\"] "
                    "{ color : red }</style></select>");
  ValidateNoChanges("frameset",
                    "<frameset><style>*[title=\"\\3C frame\\3E\"] "
                    "{ color : red }</style></frameset>");
}

// Inline <style> elements holding a '<' that cannot be read as markup, on
// HTML pages that declare a supported charset.
class CssFilterLessThanTest : public CssFilterTest {
 protected:
  void SetPageType(StringPiece content_type) {
    rewrite_driver()->set_response_headers_ptr(&response_headers_);
    response_headers_.Replace(HttpAttributes::kContentType, content_type);
    response_headers_.ComputeCaching();
  }

  // The text of the first <style> after rewriting `html`.
  GoogleString StyleText(StringPiece id, StringPiece html) {
    Parse(id, html);
    const size_t start = output_buffer_.find("<style>");
    const size_t end = output_buffer_.find("</style>");
    if (start == GoogleString::npos || end == GoogleString::npos) {
      ADD_FAILURE() << output_buffer_;
      return "";
    }
    return output_buffer_.substr(start + 7, end - start - 7);
  }
};

const char kInlineLessThanCss[] =
    "@property --x { syntax: \"<length>\"; inherits: false; "
    "initial-value: 0px }\n@media (width < 600px) { p { margin: 0 } }";

TEST_F(CssFilterLessThanTest, InlineStyleWithLessThanSign) {
  SetPageType("text/html; charset=utf-8");
  ValidateExpected(
      "html", StrCat("<style>", kInlineLessThanCss, "</style>"),
      "<style>@property --x { syntax: \"\\3c length>\"; inherits: false; "
      "initial-value: 0px }@media (width < 600px){p{margin:0}}</style>");
}

TEST_F(CssFilterLessThanTest, LessThanSignNeedsADeclaredSupportedCharset) {
  SetPageType("text/html");
  ValidateNoChanges("undeclared",
                    StrCat("<style>", kInlineLessThanCss, "</style>"));
  SetPageType("text/html; charset=gbk");
  ValidateNoChanges("gbk", StrCat("<style>", kInlineLessThanCss, "</style>"));
  SetPageType("text/html");
  ValidateNoChanges("meta_after",
                    StrCat("<style>", kInlineLessThanCss,
                           "</style><meta charset=\"utf-8\">"));
  ValidateExpected(
      "meta_before",
      StrCat("<meta charset=\"utf-8\"><style>", kInlineLessThanCss,
             "</style>"),
      "<meta charset=\"utf-8\"><style>@property --x { syntax: "
      "\"\\3c length>\"; inherits: false; initial-value: 0px }"
      "@media (width < 600px){p{margin:0}}</style>");
}

TEST_F(CssFilterLessThanTest, XhtmlWithLessThanSignIsNotRewritten) {
  SetPageType("application/xhtml+xml; charset=utf-8");
  ValidateNoChanges("xhtml", StrCat("<style>", kInlineLessThanCss, "</style>"));
}

// What the serializer decodes is prepared again on the way out.
TEST_F(CssFilterLessThanTest, DecodedEscapesArePreparedAgain) {
  SetPageType("text/html; charset=utf-8");
  ValidateExpected("selector",
                   "<style>li[title=\"1\\3C 2\\3E 0\"]{color:blue}</style>",
                   "<style>li[title=\"1\\3c 2>0\"]{color:#00f}</style>");
  ValidateExpected("id_start_escape", "<style>#\\3Cnav{margin:2px}</style>",
                   "<style>#\\3c nav{margin:2px}</style>");
}

// An escaped '<' in an identifier, before a digit. Pinned as it is written
// today.
TEST_F(CssFilterLessThanTest, EscapedIdentifierBeforeDigitIsPinned) {
  SetPageType("text/html; charset=utf-8");
  const GoogleString text =
      StyleText("ident_digit", "<style>.a\\3c 1 { color : red }</style>");
  EXPECT_EQ(".a\\3c 1{color:red}", text);
  EXPECT_TRUE(IsSafeInlineStyleText(text, InlineStyleMode::kHtml));
}

// Escaping that costs more than minifying saves leaves the style alone.
TEST_F(CssFilterLessThanTest, EscapedSizeCountsForTheGain) {
  options()->ClearSignatureForTesting();
  options()->set_always_rewrite_css(false);
  server_context()->ComputeSignature(options());
  SetPageType("text/html; charset=utf-8");
  ValidateNoChanges("no_gain", "<style>a{content:\"<<<<\"} </style>");
  ValidateExpected("gain", "<style>a{content:\"<\"}         </style>",
                   "<style>a{content:\"\\3c \"}</style>");
}

// A style attribute keeps any '<' out, as before.
TEST_F(CssFilterLessThanTest, StyleAttributeWithLessThanSignIsLeftAlone) {
  SetPageType("text/html; charset=utf-8");
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  server_context()->ComputeSignature(options());
  ValidateNoChanges("attribute",
                    "<div style='content: \"<b>\" ; color: red'/>");
}

// Where a link or style can be, and text that would be markup there. Covers
// every placement and payload of the markup placement tests of inline_css,
// prioritize_critical_css and rewrite_css.
struct MarkupPlacement {
  const char* id;
  const char* before;
  const char* after;
  const char* end_tag;  // its own end tag, as a payload
};
const MarkupPlacement kMarkupPlacements[] = {
    {"top", "", "", "</head>"},
    {"noembed", "<noembed>", "</noembed>", "</noembed>"},
    {"noframes", "<noframes>", "</noframes>", "</noframes>"},
    {"textarea", "<textarea/>", "", "</textarea>"},
    {"select", "<select>", "</select>", "</select>"},
    {"frameset", "<frameset>", "</frameset>", "</frameset>"},
    {"noscript", "<noscript>", "</noscript>", "</noscript>"},
};
const char* const kMarkupPayloads[] = {"", "</style>", "</STYLE >", "<input>",
                                       "<frame>", "<!--"};

// On a page that declares UTF-8: a payload in a string is written so it is no
// longer markup, wherever the style is; the same payload outside a string
// leaves the style as it is.
TEST_F(CssFilterLessThanTest, MarkupPlacementsAreRewrittenSafelyOrLeftAlone) {
  SetPageType("text/html; charset=utf-8");
  int n = 0;
  for (const MarkupPlacement& p : kMarkupPlacements) {
    for (const char* payload_or_empty : kMarkupPayloads) {
      const StringPiece payload =
          *payload_or_empty == '\0' ? p.end_tag : payload_or_empty;
      // The payload as the style's text holds it: escaped in a string (the
      // serializer decodes it), and as a raw '<' in a string.
      GoogleString escaped(payload.data(), payload.size());
      GlobalReplaceSubstring("<", "\\3C ", &escaped);
      const GoogleString kept[] = {
          StrCat("*[title=\"", escaped, "\"] { color : red }"),
          StrCat("*[title=\"", payload, "\"] { color : red }"),
      };
      // A raw closing style tag would end the element in the source.
      const bool raw_ok = !StringCaseStartsWith(payload, "</style");
      for (const GoogleString& css : kept) {
        if (!raw_ok && css.find(payload) != GoogleString::npos) {
          continue;
        }
        if (StringPiece(p.id) == "textarea") {
          // After <textarea/> the style is the textarea's text: left as it is.
          ValidateNoChanges(
              StrCat("k", IntegerToString(n++)),
              StrCat(p.before, "<style>", css, "</style>", p.after));
          continue;
        }
        const StringPiece id(p.id);
        if (id == "noembed" || id == "noframes" || id == "noscript") {
          // Browsers may read the style as the element's text, so it is left
          // as it is (and with the raw end tag, the parser passes the style
          // and the rest through as they are).
          ValidateNoChanges(
              StrCat("k", IntegerToString(n++)),
              StrCat(p.before, "<style>", css, "</style>", p.after));
          continue;
        }
        Parse(StrCat("k", IntegerToString(n++)),
              StrCat(p.before, "<style>", css, "</style>", p.after));
        const size_t start = output_buffer_.find("<style>");
        const size_t end = output_buffer_.find("</style>", start);
        ASSERT_NE(GoogleString::npos, start) << output_buffer_;
        ASSERT_NE(GoogleString::npos, end) << output_buffer_;
        const GoogleString text =
            output_buffer_.substr(start + 7, end - start - 7);
        EXPECT_TRUE(IsSafeInlineStyleText(text, InlineStyleMode::kHtml))
            << p.id << ": " << text;
        EXPECT_EQ(GoogleString::npos, text.find('<')) << p.id << ": " << text;
        EXPECT_NE(GoogleString::npos, text.find("color:red")) << p.id << ": "
                                                              << text;
      }
      const StringPiece pid(p.id);
      if (payload == "<!--" &&
          (pid == "textarea" || pid == "noembed" || pid == "noframes" ||
           pid == "noscript")) {
        // After <textarea/> the style is the textarea's text; in the other
        // three, browsers may read it as the element's text.
        ValidateNoChanges(StrCat("b", IntegerToString(n++)),
                          StrCat(p.before, "<style>* { color : red }", payload,
                                 "</style>", p.after));
      } else if (payload == "<!--") {
        // Outside a string this is a CSS token the parser drops, as it did
        // before.
        ValidateExpected(StrCat("b", IntegerToString(n++)),
                         StrCat(p.before, "<style>* { color : red }", payload,
                                "</style>", p.after),
                         StrCat(p.before, "<style>*{color:red}</style>",
                                p.after));
      } else if (raw_ok) {
        // The same payload outside a string.
        ValidateNoChanges(StrCat("b", IntegerToString(n++)),
                          StrCat(p.before, "<style>* { color : red }", payload,
                                 "</style>", p.after));
      }
      if (raw_ok) {
        ValidateNoChanges(StrCat("b", IntegerToString(n++)),
                          StrCat(p.before, "<style>@huh { a: ", payload,
                                 "; }* { color : red }</style>", p.after));
      }
    }
  }
}

// Outside a string, a comment opener in an inline style is a CSS token the
// parser drops: it is not in the text written.
TEST_F(CssFilterLessThanTest, CommentOpenerOutsideAStringIsDropped) {
  SetPageType("text/html; charset=utf-8");
  ValidateExpected("cdo", "<style><!-- * { color : red } --></style>",
                   "<style>*{color:red}</style>");
  ValidateExpected("cdo_after", "<style>* { color : red }<!--</style>",
                   "<style>*{color:red}</style>");
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("<!--")) << output_buffer_;
}

// The text written into an inline style is exactly what InlineStyleText
// prepared.
TEST_F(CssFilterLessThanTest, WrittenTextIsPreparedText) {
  SetPageType("text/html; charset=utf-8");
  const char* const kCss[] = {
      "a { margin : 0 }",
      ("@property --x { syntax: \"<length>\"; inherits: false; "
       "initial-value: 0px }"),
      "@media (width < 600px) { a { margin : 0 } }",
      "a { content : \"\\3C/style\\3E\\3C b\\3E\" }",
      ".a\\3C b { color : red }",
      "a { content : '<' } b { color : red }",
  };
  int n = 0;
  for (const char* css : kCss) {
    PreparedStyleTextRecorder recorder;
    const GoogleString text =
        StyleText(StrCat("p", IntegerToString(n++)),
                  StrCat("<style>", css, "</style>"));
    EXPECT_TRUE(recorder.WasPrepared(text)) << css << ": " << text;
    EXPECT_TRUE(IsSafeInlineStyleText(text, InlineStyleMode::kHtml)) << text;
    EXPECT_NE(GoogleString(css), text) << "not rewritten";
  }
}

// The output of Tailwind CSS 4 as an inline style.
TEST_F(CssFilterLessThanTest, TailwindV4InlineStyleIsRewritten) {
  StdioFileSystem stdio_file_system;
  GoogleString css;
  ASSERT_TRUE(stdio_file_system.ReadFile(
      StrCat(GTestSrcDir(), kTestData, "tailwind_v4.css").c_str(), &css,
      message_handler()));
  SetPageType("text/html; charset=utf-8");
  PreparedStyleTextRecorder recorder;
  const GoogleString text =
      StyleText("tailwind", StrCat("<style>", css, "</style>"));
  EXPECT_NE(css, text);
  EXPECT_TRUE(recorder.WasPrepared(text));
  EXPECT_TRUE(IsSafeInlineStyleText(text, InlineStyleMode::kHtml));
  EXPECT_NE(GoogleString::npos, text.find("\\3c percentage>")) << text;
}

// All var() references in css, in order and without white space. A nested one
// is also a part of the one around it.
StringVector VarReferences(StringPiece css) {
  StringVector references;
  for (size_t pos = css.find("var("); pos != StringPiece::npos;
       pos = css.find("var(", pos + 1)) {
    GoogleString reference;
    int depth = 0;
    for (size_t i = pos; i < css.size(); ++i) {
      if (!IsHtmlSpace(css[i])) {
        reference.push_back(css[i]);
      }
      if (css[i] == '(') {
        ++depth;
      } else if (css[i] == ')' && --depth == 0) {
        break;
      }
    }
    references.push_back(reference);
  }
  return references;
}

// Every var() reference in the output of Tailwind CSS 4 is served with the
// fallback it has in the source, also when that is empty.
TEST_F(CssFilterLessThanTest, TailwindV4VarFallbacksAreKept) {
  StdioFileSystem stdio_file_system;
  GoogleString css;
  ASSERT_TRUE(stdio_file_system.ReadFile(
      StrCat(GTestSrcDir(), kTestData, "tailwind_v4.css").c_str(), &css,
      message_handler()));
  ASSERT_NE(GoogleString::npos, css.find("filter: var(--tw-blur, ) var("));
  SetPageType("text/html; charset=utf-8");
  const GoogleString text =
      StyleText("tailwind_var", StrCat("<style>", css, "</style>"));
  EXPECT_NE(css, text);
  EXPECT_EQ(VarReferences(css), VarReferences(text));
  EXPECT_NE(GoogleString::npos,
            text.find("{--tw-blur:blur(var(--blur-sm));"
                      "filter:var(--tw-blur,) var(--tw-brightness,) "))
      << text;
}

TEST_F(CssFilterTest, EmptyVarFallbackInStyleAttribute) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
  options()->ComputeSignature();
  ValidateExpected("style_attribute",
                   "<div style=\"filter: var(--a, ) var(--b,)\"></div>",
                   "<div style=\"filter:var(--a,) var(--b,)\"></div>");
}

// The url() next to an empty fallback is still found and rewritten.
TEST_F(CssFilterTest, EmptyVarFallbackNextToUrl) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kExtendCacheImages);
  options()->ComputeSignature();
  SetResponseWithDefaultHeaders("a.png", kContentTypePng, "image", 100);
  const GoogleString image = Encode("", "ce", "0", "a.png", "png");
  ValidateExpected(
      "url",
      "<style>.a { background: var(--a, ) url( a.png ) }</style>",
      StrCat("<style>.a{background:var(--a,) url(", image, ")}</style>"));
}

// The text a slot writes into a style element must pass the check for the
// document; otherwise the element keeps its text.
TEST_F(CssFilterLessThanTest, SlotWritesOnlyTextThatPassesTheCheck) {
  struct Case {
    const char* css;
    InlineStyleMode mode;
    bool written;
  };
  const Case kCases[] = {
      {"a{b:c}", InlineStyleMode::kStrict, true},
      {"@media (a < 1px){b{c:d}}", InlineStyleMode::kHtml, true},
      {"@media (a < 1px){b{c:d}}", InlineStyleMode::kStrict, false},
      {"a{b:c}</style>", InlineStyleMode::kHtml, false},
      {"a{b:\"<c\"}", InlineStyleMode::kHtml, false},
  };
  for (const Case& c : kCases) {
    GoogleString data_url;
    DataUrl(kContentTypeCss, PLAIN, c.css, &data_url);
    ResourcePtr resource(DataUrlInputResource::Make(data_url, rewrite_driver()));
    ASSERT_TRUE(resource.get() != nullptr);
    resource->response_headers()->ComputeCaching();
    HtmlCharactersNode* node =
        rewrite_driver()->NewCharactersNode(nullptr, "original");
    InlineResourceSlotPtr slot(
        new InlineResourceSlot(resource, node, "test", c.mode));
    slot->Render();
    EXPECT_EQ(c.written ? GoogleString(c.css) : GoogleString("original"),
              node->contents())
        << c.css;
  }
}

// Which URLs in a stylesheet may be rewritten depends on the origin of the
// page, so pages on other origins do not share the result.
class CssFilterPageOriginTest : public CssFilterTestCustomOptions {
 protected:
  void SetUp() override {
    ASSERT_TRUE(options()->WriteableDomainLawyer()->AddDomain(
        "http://cdn.com/", message_handler()));
    options()->EnableFilter(RewriteOptions::kExtendCacheImages);
    options()->EnableFilter(RewriteOptions::kFlattenCssImports);
    options()->EnableFilter(RewriteOptions::kRewriteStyleAttributes);
    CssFilterTest::SetUp();
    SetResponseWithDefaultHeaders("http://test.com/i.png", kContentTypePng,
                                  "image", 100);
    SetResponseWithDefaultHeaders("http://third.com/i.png", kContentTypePng,
                                  "image", 100);
    SetResponseWithDefaultHeaders(
        "http://cdn.com/a.css", kContentTypeCss,
        "a  {  background: url(http://third.com/i.png)  }", 100);
    SetResponseWithDefaultHeaders("http://cdn.com/b.css", kContentTypeCss,
                                  "@import url(a.css) ;", 100);
  }

  // Rewrites html on the origin of the image, and then on another one. Returns
  // what the second page got, with the stylesheet it links to, if any.
  GoogleString RewriteOnOtherOriginFirst(StringPiece html) {
    ParseUrl("http://third.com/page.html", html);
    EXPECT_NE(GoogleString::npos, WithLinkedCss().find("i.png.pagespeed."))
        << output_buffer_;
    ParseUrl("http://test.com/page.html", html);
    return WithLinkedCss();
  }

  GoogleString WithLinkedCss() {
    GoogleString all = output_buffer_;
    StringVector css_urls;
    CollectCssLinks("links", output_buffer_, &css_urls);
    for (const GoogleString& url : css_urls) {
      GoogleString content;
      EXPECT_TRUE(FetchResourceUrl(url, &content)) << url;
      StrAppend(&all, content);
    }
    return all;
  }
};

TEST_F(CssFilterPageOriginTest, StyleAttribute) {
  const GoogleString out = RewriteOnOtherOriginFirst(
      "<div style=\"background :  url(http://third.com/i.png)\"></div>");
  EXPECT_EQ(GoogleString::npos, out.find("i.png.pagespeed.")) << out;
}

TEST_F(CssFilterPageOriginTest, ExternalStylesheet) {
  const GoogleString out =
      RewriteOnOtherOriginFirst(CssLinkHref("http://cdn.com/a.css"));
  EXPECT_EQ(GoogleString::npos, out.find("i.png.pagespeed.")) << out;
}

TEST_F(CssFilterPageOriginTest, ImportedStylesheet) {
  const GoogleString out =
      RewriteOnOtherOriginFirst(CssLinkHref("http://cdn.com/b.css"));
  EXPECT_EQ(GoogleString::npos, out.find("i.png.pagespeed.")) << out;
}

TEST_F(CssFilterPageOriginTest, PagesOfOneOriginShareTheResult) {
  const GoogleString html =
      StrCat(CssLinkHref("http://cdn.com/a.css"),
             "<div style=\"background :  url(/i.png)\"></div>");
  ParseUrl("http://test.com/one/page.html", html);
  const int64 rewritten = num_blocks_rewritten_->Get();
  EXPECT_EQ(2, rewritten);
  ParseUrl("http://test.com/two/page.html", html);
  EXPECT_EQ(rewritten, num_blocks_rewritten_->Get());
}

}  // namespace

}  // namespace net_instaweb

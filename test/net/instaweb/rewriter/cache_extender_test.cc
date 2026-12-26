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

// Unit-test the cache extender.

#include "net/instaweb/rewriter/public/cache_extender.h"

#include <cstdint>
#include <vector>

#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/http/public/logging_proto.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/css_outline_filter.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_url_namer.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

namespace {

const char kCssFormat[] = "<link rel='stylesheet' href='%s' type='text/css'>\n";
const char kHtmlFormat[] =
    "<link rel='stylesheet' href='%s' type='text/css'>%s\n"
    "<img src='%s'/>%s\n"
    "<script type='text/javascript' src='%s'></script>%s\n";

// See Issue 295: cache_extender, which only rewrites content on
// fetch, failed to recognize a cache-extended CSS file specified with
// a query-param as CSS.  It failed to recognize it because its
// file-extension was obscured by a query-param.  Moreover, we should
// not be dependent on input resource extensions to determine
// content-type.  Thus it did not run its absolutification pass.
//
// Instead we must ensure that the content-type is discovered from the
// input resource response headers.
const char kCssFile[] = "sub/a.css?v=1";
const char kCssTail[] = "a.css?v=1";
const char kCssSubdir[] = "sub/";
const char kCssDataFormat[] = ".blue {color: blue; src: url(%sembedded.png);}";
const char kFilterId[] = "ce";
const char kImageData[] = "Not really JPEG but irrelevant for this test";
const char kJsData[] = "alert('hello, world!')";
const char kJsDataIntrospective[] = "$('script')";
const char kNewDomain[] = "http://new.com/";
const int kShortTtlSec = 100;
const int kMediumTtlSec = 100000;
const int kLongTtlSec = 100000000;

class CacheExtenderTest : public RewriteTestBase {
 protected:
  enum InputOrOutput : std::uint8_t { kInput, kOutput, kBoth };

  CacheExtenderTest()
      : kCssData(CssData("")),
        kCssPath(StrCat(kTestDomain, kCssSubdir)),
        last_modified_on_origin_(true) {
    num_cache_extended_ =
        statistics()->GetVariable(CacheExtender::kCacheExtensions);
  }

  // TODO(matterbury): Delete this method as it should be redundant.
  void SetUp() override { RewriteTestBase::SetUp(); }

  void InitTest(int64 ttl) {
    options()->EnableExtendCacheFilters();
    InitTestWithoutFilters(ttl);
  }

  // Initializes a resource for mock fetching.  Similar to
  // RewriteTestBase::SetResponseWithDefaultHeaders(), but
  // retains Last-Modified header as that will propagate to the output.
  void InitResource(StringPiece resource_name, const ContentType& content_type,
                    StringPiece content, int64 ttl_sec) {
    if (last_modified_on_origin_) {
      GoogleString url = AbsolutifyUrl(resource_name);
      ResponseHeaders response_headers;
      DefaultResponseHeaders(content_type, ttl_sec, &response_headers);
      SetFetchResponse(url, response_headers, content);
    } else {
      SetResponseWithDefaultHeaders(resource_name, content_type, content,
                                    ttl_sec);
    }
  }

  void InitTestWithoutFilters(int64 ttl) {
    rewrite_driver()->AddFilters();
    InitResource(kCssFile, kContentTypeCss, kCssData, ttl);
    InitResource("b.jpg", kContentTypeJpeg, kImageData, ttl);
    InitResource("c.js", kContentTypeJavascript, kJsData, ttl);
    InitResource("introspective.js", kContentTypeJavascript,
                 kJsDataIntrospective, ttl);
    // Reset stats.
    num_cache_extended_->Clear();
  }

  // Generate HTML loading 3 resources with the specified URLs
  GoogleString GenerateHtml(const GoogleString& a, const GoogleString& b,
                            const GoogleString& c,
                            InputOrOutput input_or_output) {
    GoogleString a_debug, b_debug, c_debug;
    if (input_or_output == kOutput) {
      // We never generate debug messages on input html!
      a_debug = DebugMessage(a);
      b_debug = DebugMessage(b);
      c_debug = DebugMessage(c);
    }
    return absl::StrFormat(kHtmlFormat, a.c_str(), a_debug.c_str(), b.c_str(),
                           b_debug.c_str(), c.c_str(), c_debug.c_str());
  }

  // Helper to test for how we handle trailing junk in URLs
  void TestCorruptUrl(StringPiece junk, bool append_junk) {
    InitTest(kShortTtlSec);
    GoogleString a_ext = Encode(kCssSubdir, kFilterId, "0", kCssTail, "css");
    GoogleString b_ext = Encode("", kFilterId, "0", "b.jpg", "jpg");
    GoogleString c_ext = Encode("", kFilterId, "0", "c.js", "js");

    ValidateExpected("no_ext_corrupt_fetched",
                     GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
                     GenerateHtml(a_ext, b_ext, c_ext, kOutput));
    GoogleString output;
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(StrCat(kTestDomain, a_ext), append_junk, ".css", junk),
        &output));
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(StrCat(kTestDomain, b_ext), append_junk, ".jpg", junk),
        &output));
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(StrCat(kTestDomain, c_ext), append_junk, ".js", junk),
        &output));
    ValidateExpected("no_ext_corrupt_cached",
                     GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
                     GenerateHtml(a_ext, b_ext, c_ext, kOutput));
  }

  static GoogleString CssData(StringPiece url) {
    return absl::StrFormat(kCssDataFormat, url.as_string().c_str());
  }

  void TestExtendFromHtml() {
    InitTest(kShortTtlSec);
    for (int i = 0; i < 3; i++) {
      const GoogleString input_html =
          GenerateHtml(kCssFile, "b.jpg", "c.js", kInput);
      if (lru_cache()->IsHealthy()) {
        AbstractLogRecord* log_record =
            rewrite_driver()->request_context()->log_record();
        log_record->SetAllowLoggingUrls(true);
        ValidateExpected(
            "do_extend", input_html,
            GenerateHtml(Encode(kCssSubdir, kFilterId, "0", kCssTail, "css"),
                         Encode("", kFilterId, "0", "b.jpg", "jpg"),
                         Encode("", kFilterId, "0", "c.js", "js"), kOutput));
        EXPECT_EQ((i + 1) * 3, num_cache_extended_->Get())
            << "Number of cache extended resources is wrong";
        EXPECT_STREQ("ec,ei,es", AppliedRewriterStringFromLog());
        VerifyRewriterInfoEntry(log_record, "ec", 0, (i * 3), (i + 1) * 3, 3,
                                "http://test.com/sub/a.css?v=1");
        VerifyRewriterInfoEntry(log_record, "ei", 1, 1 + (i * 3), (i + 1) * 3,
                                3, "http://test.com/b.jpg");
        VerifyRewriterInfoEntry(log_record, "es", 2, 2 + (i * 3), (i + 1) * 3,
                                3, "http://test.com/c.js");
      } else {
        ValidateNoChanges("unhealthy", input_html);
        EXPECT_EQ(0, num_cache_extended_->Get())
            << "Number of cache extended resources is wrong";
        EXPECT_STREQ("", AppliedRewriterStringFromLog());
      }
    }
  }

  void TestServeFiles() {
    GoogleString content;

    InitTest(kShortTtlSec);
    int64 expected_last_modified_time_ms =
        last_modified_on_origin_ ? timer()->NowMs() : 0;

    // To ensure there's no absolutification (below) of embedded.png's URL in
    // the served CSS file, we have to serve it from test.com and not from
    // cdn.com which TestUrlNamer does when it's being used.
    ResponseHeaders headers;
    AdvanceTimeMs(10 * Timer::kSecondMs);
    ASSERT_TRUE(FetchResourceUrl(
        EncodeNormal(kCssPath, kFilterId, "0", kCssTail, "css"), &content,
        &headers));
    int64 fetch1_time_ms = timer()->NowMs();
    EXPECT_EQ(expected_last_modified_time_ms, headers.last_modified_time_ms());
    EXPECT_EQ(last_modified_on_origin_,
              headers.Has(HttpAttributes::kLastModified));
    EXPECT_GT(fetch1_time_ms, expected_last_modified_time_ms);
    // No canonical on .css
    EXPECT_FALSE(headers.Has(HttpAttributes::kLink));

    AdvanceTimeMs(10 * Timer::kSecondMs);

    EXPECT_EQ(kCssData, content);  // no absolutification
    headers.Clear();
    ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "b.jpg", "jpg", &content,
                              &headers));
    const char* link = headers.Lookup1(HttpAttributes::kLink);
    ASSERT_TRUE(link != nullptr);
    // .jpg should get a canonical link.
    EXPECT_STREQ("<http://test.com/b.jpg>; rel=\"canonical\"", link);
    int64 fetch2_time_ms = timer()->NowMs();
    EXPECT_GT(fetch2_time_ms, fetch1_time_ms);
    EXPECT_EQ(expected_last_modified_time_ms, headers.last_modified_time_ms());
    EXPECT_EQ(last_modified_on_origin_,
              headers.Has(HttpAttributes::kLastModified));
    headers.Clear();
    EXPECT_EQ(GoogleString(kImageData), content);
    ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "c.js", "js", &content,
                              &headers));
    EXPECT_EQ(expected_last_modified_time_ms, headers.last_modified_time_ms());
    EXPECT_EQ(last_modified_on_origin_,
              headers.Has(HttpAttributes::kLastModified));
    // No canonical on .js
    EXPECT_FALSE(headers.Has(HttpAttributes::kLink));
    headers.Clear();

    EXPECT_EQ(GoogleString(kJsData), content);
  }

  void VerifyUnauthorizedResourcesNotExtended() {
    EnableDebug();
    SetResponseWithDefaultHeaders("http://unauth.example.com/unauth.js",
                                  kContentTypeJavascript, kJsData,
                                  kShortTtlSec);
    SetResponseWithDefaultHeaders("http://unauth.example.com/unauth.css",
                                  kContentTypeCss, kCssData, kShortTtlSec);
    const char kJsReference[] =
        "<script src='http://unauth.example.com/unauth.js'></script>";
    GoogleUrl gurl("http://unauth.example.com/unauth.xxx");
    const GoogleString kDebugMessage =
        StrCat("<!--",
               rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
                   gurl, RewriteDriver::InputRole::kScript),
               "-->");
    const char kCssReference[] =
        "<link rel=stylesheet href='http://unauth.example.com/unauth.css'>";
    ValidateExpected(
        "dont_extend_unauth_js", StrCat(kJsReference, kCssReference),
        StrCat(kJsReference, kDebugMessage, kCssReference, kDebugMessage));
    EXPECT_EQ(0, num_cache_extended_->Get())
        << "Number of cache extended resources is wrong";
    EXPECT_STREQ("", AppliedRewriterStringFromLog());
  }

  void TestCanonicalOnFallback(bool fallback_to_pagespeed_resource);

  Variable* num_cache_extended_;
  const GoogleString kCssData;
  const GoogleString kCssPath;
  bool last_modified_on_origin_;
};

TEST_F(CacheExtenderTest, DoExtend) {
  TestExtendFromHtml();
  EXPECT_EQ(6, lru_cache()->num_hits()) << "3 metadata * 2 cached iterations";
  EXPECT_EQ(6, lru_cache()->num_misses()) << "3 metadata + 3 input resources";
  EXPECT_EQ(6, lru_cache()->num_inserts()) << "3 metadata + 3 input resources";
  EXPECT_EQ(3, counting_url_async_fetcher()->fetch_count());
}

// A valid gzip body that inflates past the largest response we are willing
// to handle must not be cache-extended: the extender copies the resource
// bytes verbatim under a fresh URL with fresh headers, so the still
// compressed bytes would be served as if they were plain content.
TEST_F(CacheExtenderTest, DoNotExtendOversizedGzip) {
  options()->EnableExtendCacheFilters();

  // Inflates one byte past the largest handled response; compresses to a
  // tiny body that is comfortably cacheable at its compressed size.
  GoogleString js(RewriteOptions::kDefaultMaxCacheableResponseContentLength + 1,
                  'a');
  GoogleString compressed;
  {
    StringWriter writer(&compressed);
    ASSERT_TRUE(GzipInflater::Deflate(js, GzipInflater::kGzip, &writer));
  }
  ASSERT_LT(compressed.size(), js.size() / 100);  // Compresses well.

  ResponseHeaders response_headers;
  DefaultResponseHeaders(kContentTypeJavascript, kMediumTtlSec,
                         &response_headers);
  response_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  SetFetchResponse(AbsolutifyUrl("c.js"), response_headers, compressed);
  rewrite_driver()->AddFilters();

  ValidateNoChanges("no_extend_oversized_gzip",
                    "<script type='text/javascript' src='c.js'></script>\n");
  EXPECT_EQ(0, num_cache_extended_->Get());
}

TEST_F(CacheExtenderTest, ExtendUnhealthy) {
  lru_cache()->set_is_healthy(false);
  TestExtendFromHtml();
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
  EXPECT_EQ(0, lru_cache()->num_inserts());
  EXPECT_EQ(0, counting_url_async_fetcher()->fetch_count());
}

class CacheExtenderTestPreserveURLs : public CacheExtenderTest {
 public:
  void SetUp() override {}

  // This function should only be called once, as it sets the filters
  // and options.
  void TestExtend(bool img_extend, bool css_extend, bool js_extend) {
    options()->SoftEnableFilterForTesting(RewriteOptions::kExtendCacheCss);
    options()->SoftEnableFilterForTesting(RewriteOptions::kExtendCacheImages);
    options()->SoftEnableFilterForTesting(RewriteOptions::kExtendCacheScripts);
    if (!img_extend) {
      options()->set_image_preserve_urls(true);
    }
    if (!css_extend) {
      options()->set_css_preserve_urls(true);
    }
    if (!js_extend) {
      options()->set_js_preserve_urls(true);
    }
    CacheExtenderTest::SetUp();
    InitTestWithoutFilters(kShortTtlSec);

    GoogleString expected_img_html = "b.jpg";
    GoogleString expected_css_html = kCssFile;
    GoogleString expected_js_html = "c.js";

    if (img_extend) {
      expected_img_html = Encode("", kFilterId, "0", "b.jpg", "jpg");
    }
    if (css_extend) {
      expected_css_html = Encode(kCssSubdir, kFilterId, "0", kCssTail, "css");
    }
    if (js_extend) {
      expected_js_html = Encode("", kFilterId, "0", "c.js", "js");
    }
    ValidateExpected("do_extend",
                     GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
                     GenerateHtml(expected_css_html, expected_img_html,
                                  expected_js_html, kOutput));
  }
};

TEST_F(CacheExtenderTestPreserveURLs, CacheExtenderPreserveImageURLsOn) {
  TestExtend(false,  // img_extend
             true,   // css_extend
             true);  // js_extend
}

TEST_F(CacheExtenderTestPreserveURLs, CacheExtenderPreserveCssURLsOn) {
  TestExtend(true,   // img_extend
             false,  // css_extend
             true);  // js_extend
}

TEST_F(CacheExtenderTestPreserveURLs, CacheExtenderPreserveJsURLsOn) {
  TestExtend(true,    // img_extend
             true,    // css_extend
             false);  // js_extend
}

TEST_F(CacheExtenderTestPreserveURLs, CacheExtenderPreserveAllURLsOn) {
  TestExtend(false,   // img_extend
             false,   // css_extend
             false);  // js_extend
}

TEST_F(CacheExtenderTest, DoNotExtendUnauthorizedResources) {
  InitTest(kShortTtlSec);
  VerifyUnauthorizedResourcesNotExtended();
}

TEST_F(CacheExtenderTest, DoNotExtendUnauthorizedResourcesWithUnauthEnabled) {
  InitTest(kShortTtlSec);
  options()->ClearSignatureForTesting();
  options()->AddInlineUnauthorizedResourceType(semantic_type::kStylesheet);
  options()->AddInlineUnauthorizedResourceType(semantic_type::kScript);
  server_context()->ComputeSignature(options());
  VerifyUnauthorizedResourcesNotExtended();
}

TEST_F(CacheExtenderTest, DontExtendIntrospectiveDefault) {
  InitTest(kShortTtlSec);
  const char kJsTemplate[] = "<script src=\"%s\"></script>";
  ValidateExpected("dont_extend_introspective_js",
                   absl::StrFormat(kJsTemplate, "introspective.js"),
                   absl::StrFormat(kJsTemplate, "introspective.js"));
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
}

TEST_F(CacheExtenderTest, DontExtendIntrospectiveDebug) {
  options()->EnableFilter(RewriteOptions::kDebug);
  InitTest(kShortTtlSec);
  const char kJsTemplate[] = "<script src=\"%s\"></script>";
  GoogleString kInsertComment(
      StrCat(absl::StrFormat(kJsTemplate, "introspective.js"), "<!--",
             JavascriptCodeBlock::kIntrospectionComment, "-->"));
  Parse("dont_extend_introspective_js",
        absl::StrFormat(kJsTemplate, "introspective.js"));
  EXPECT_THAT(output_buffer_, ::testing::HasSubstr(kInsertComment));
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
}

TEST_F(CacheExtenderTest, DoExtendIntrospectiveJavascript) {
  options()->ClearSignatureForTesting();
  options()->set_avoid_renaming_introspective_javascript(false);
  InitTest(kShortTtlSec);
  const char kJsTemplate[] = "<script src=\"%s\"></script>";
  ValidateExpected(
      "do_extend_introspective_js",
      absl::StrFormat(kJsTemplate, "introspective.js"),
      absl::StrFormat(
          kJsTemplate,
          Encode("", kFilterId, "0", "introspective.js", "js").c_str()));
}

// Only combining and inlining take away the address that such a script reads.
TEST_F(CacheExtenderTest, ExtendScriptThatReadsItsAddress) {
  InitTest(kShortTtlSec);
  InitResource("own_address.js", kContentTypeJavascript,
               "var u = document.currentScript.src;", kShortTtlSec);
  const char kJsTemplate[] = "<script src=\"%s\"></script>";
  ValidateExpected(
      "own_address", absl::StrFormat(kJsTemplate, "own_address.js"),
      absl::StrFormat(
          kJsTemplate,
          Encode("", kFilterId, "0", "own_address.js", "js").c_str()));
}

TEST_F(CacheExtenderTest, DoExtendLinkRelCaseInsensitive) {
  InitTest(kShortTtlSec);
  const char kMixedCaseTemplate[] = "<link rel=StyleSheet href='%s'>";
  ValidateExpected(
      "extend_ci", absl::StrFormat(kMixedCaseTemplate, kCssFile),
      absl::StrFormat(
          kMixedCaseTemplate,
          Encode(kCssSubdir, kFilterId, "0", kCssTail, "css").c_str()));
}

TEST_F(CacheExtenderTest, DoExtendForImagesOnly) {
  AddFilter(RewriteOptions::kExtendCacheImages);
  SetResponseWithDefaultHeaders(kCssFile, kContentTypeCss, kCssData,
                                kShortTtlSec);
  SetResponseWithDefaultHeaders("b.jpg", kContentTypeJpeg, kImageData,
                                kShortTtlSec);
  SetResponseWithDefaultHeaders("c.js", kContentTypeJavascript, kJsData,
                                kShortTtlSec);

  for (int i = 0; i < 3; i++) {
    ValidateExpected(
        "do_extend", GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
        GenerateHtml(kCssFile, Encode("", kFilterId, "0", "b.jpg", "jpg"),
                     "c.js", kOutput));
    EXPECT_EQ((i + 1), num_cache_extended_->Get())
        << "Number of cache extended resources is wrong";
    EXPECT_STREQ("ei", AppliedRewriterStringFromLog());
  }
}

// SVG is XML, not an image, so the image filters leave it alone, but cache
// extension covers it: a hashed URL with a long lifetime and the same bytes
// under its stored image/svg+xml content type, served with a
// Content-Security-Policy: sandbox header.
class CacheExtenderSvgTest : public CacheExtenderTest {
 protected:
  static constexpr char kSvgData[] =
      "<svg xmlns='http://www.w3.org/2000/svg' width='1' height='1'/>";

  void InitSvg() {
    InitTest(kShortTtlSec);
    const ContentType* svg = MimeTypeToContentType("image/svg+xml");
    ASSERT_TRUE(svg != nullptr);
    InitResource("d.svg", *svg, kSvgData, kShortTtlSec);
  }
};

TEST_F(CacheExtenderSvgTest, ExtendSvgImage) {
  InitSvg();
  GoogleString svg_ext = Encode("", kFilterId, "0", "d.svg", "svg");
  for (int i = 0; i < 2; i++) {
    ValidateExpected("extend_svg", "<img src='d.svg'/>",
                     StrCat("<img src='", svg_ext, "'/>"));
  }
  EXPECT_STREQ("ei", AppliedRewriterStringFromLog());

  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "d.svg", "svg", &content,
                            &headers));
  EXPECT_EQ(GoogleString(kSvgData), content);
  EXPECT_STREQ("image/svg+xml", headers.Lookup1(HttpAttributes::kContentType));
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  EXPECT_TRUE(headers.IsProxyCacheable());
  EXPECT_STREQ("sandbox",
               headers.Lookup1(HttpAttributes::kContentSecurityPolicy));

  // Other image types do not get the sandbox header.
  GoogleString jpg_content;
  ResponseHeaders jpg_headers;
  ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "b.jpg", "jpg",
                            &jpg_content, &jpg_headers));
  EXPECT_EQ(nullptr,
            jpg_headers.Lookup1(HttpAttributes::kContentSecurityPolicy));
}

TEST_F(CacheExtenderSvgTest, SvgKeepsOriginContentSecurityPolicy) {
  InitTest(kShortTtlSec);
  ResponseHeaders origin_headers;
  DefaultResponseHeaders(*MimeTypeToContentType("image/svg+xml"), kShortTtlSec,
                         &origin_headers);
  origin_headers.Add(HttpAttributes::kContentSecurityPolicy,
                     "default-src 'none'");
  SetFetchResponse(AbsolutifyUrl("d.svg"), origin_headers, kSvgData);
  ValidateExpected(
      "svg_keeps_csp", "<img src='d.svg'/>",
      StrCat("<img src='", Encode("", kFilterId, "0", "d.svg", "svg"), "'/>"));

  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "d.svg", "svg", &content,
                            &headers));
  ConstStringStarVector values;
  ASSERT_TRUE(headers.Lookup(HttpAttributes::kContentSecurityPolicy, &values));
  ASSERT_EQ(2, values.size());
  EXPECT_THAT(std::vector<GoogleString>({*values[0], *values[1]}),
              ::testing::UnorderedElementsAre("default-src 'none'", "sandbox"));
}

TEST_F(CacheExtenderSvgTest, SvgNotInlinedOrRewrittenByImageFilters) {
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_inline_max_bytes(10000);
  InitSvg();
  ValidateExpected(
      "svg_not_inlined", "<img src='d.svg' width='1' height='1'/>",
      StrCat("<img src='", Encode("", kFilterId, "0", "d.svg", "svg"),
             "' width='1' height='1'/>"));
}

TEST_F(CacheExtenderSvgTest, SvgNotExtendedWhenImageExtensionDisabled) {
  AddFilter(RewriteOptions::kExtendCacheCss);
  const ContentType* svg = MimeTypeToContentType("image/svg+xml");
  ASSERT_TRUE(svg != nullptr);
  SetResponseWithDefaultHeaders("d.svg", *svg, kSvgData, kShortTtlSec);
  ValidateNoChanges("svg_css_only", "<img src='d.svg'/>");
}

TEST_F(CacheExtenderTest, Handle404) {
  // Test to make sure that a missing input is handled well.
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  DebugWithMessage("<!--4xx status code, preventing rewriting of %url%-->");
  SetFetchResponse404("404.css");
  static const char kLink[] = "<link rel=stylesheet href='404.css'>";
  for (int i = 0; i < 2; ++i) {
    // Validate twice to make sure caching doesn't break it.
    ValidateExpected("404", kLink, StrCat(kLink, DebugMessage("404.css")));
  }

  // Check with metadata cache flushed but not http cache.
  lru_cache()->DeleteWithPrefixForTesting(
      ServerContext::kCacheKeyResourceNamePrefix);
  ValidateExpected("404", kLink, StrCat(kLink, DebugMessage("404.css")));
}

TEST_F(CacheExtenderTest, Handle503) {
  // Test to make sure that a missing input is handled well.
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  DebugWithMessage("<!--Fetch failure, preventing rewriting of %url%-->");
  GoogleString url = AbsolutifyUrl("503.css");
  ResponseHeaders response_headers;
  response_headers.SetStatusAndReason(HttpStatus::kUnavailable);
  SetFetchResponse(url, response_headers, StringPiece());
  static const char kLink[] = "<link rel=stylesheet href='503.css'>";
  for (int i = 0; i < 2; ++i) {
    // Validate twice to make sure caching doesn't break it.
    ValidateExpected("503", kLink, StrCat(kLink, DebugMessage(url)));
  }

  // Check with metadata cache flushed but not http cache.
  lru_cache()->DeleteWithPrefixForTesting(
      ServerContext::kCacheKeyResourceNamePrefix);
  ValidateExpected("503", kLink, StrCat(kLink, DebugMessage(url)));
}

TEST_F(CacheExtenderTest, UrlTooLong) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();

  // Make the filename too long.
  GoogleString long_string(options()->max_url_segment_size() + 1, 'z');

  GoogleString css_name = StrCat("style.css?z=", long_string);
  GoogleString jpg_name = StrCat("image.jpg?z=", long_string);
  GoogleString js_name = StrCat("script.js?z=", long_string);
  SetResponseWithDefaultHeaders(css_name, kContentTypeCss, kCssData,
                                kShortTtlSec);
  SetResponseWithDefaultHeaders(jpg_name, kContentTypeJpeg, kImageData,
                                kShortTtlSec);
  SetResponseWithDefaultHeaders(js_name, kContentTypeJavascript, kJsData,
                                kShortTtlSec);

  // If filename wasn't too long, this would be rewritten (like in DoExtend).
  ValidateNoChanges("url_too_long",
                    GenerateHtml(css_name, jpg_name, js_name, kBoth));
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, NoInputResource) {
  InitTest(kShortTtlSec);
  // Test for not crashing on bad/disallowed URL.
  ValidateNoChanges("bad url", GenerateHtml("swly://example.com/sub/a.css",
                                            "http://evil.com/b.jpg",
                                            "http://moreevil.com/c.js", kBoth));
}

TEST_F(CacheExtenderTest, NoExtendAlreadyCachedProperly) {
  InitTest(kLongTtlSec);  // cached for a long time to begin with
  ValidateNoChanges("no_extend_cached_properly",
                    GenerateHtml(kCssFile, "b.jpg", "c.js", kBoth));
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ExtendIfSharded) {
  InitTest(kLongTtlSec);  // cached for a long time to begin with
  EXPECT_TRUE(AddShard(kTestDomain, "shard0.com,shard1.com"));
  // shard0 is always selected in the test because of our mock hasher
  // that always returns 0.
  ValidateExpected(
      "extend_if_sharded", GenerateHtml(kCssFile, "b.jpg", "c.js", kOutput),
      GenerateHtml(Encode(StrCat("http://shard0.com/", kCssSubdir), kFilterId,
                          "0", kCssTail, "css"),
                   Encode("http://shard0.com/", kFilterId, "0", "b.jpg", "jpg"),
                   Encode("http://shard0.com/", kFilterId, "0", "c.js", "js"),
                   kOutput));
}

// A fragment-only reference stays as written in a stylesheet that is
// cache-extended onto a rewrite domain.
TEST_F(CacheExtenderTest, FragmentReferenceKeptOnRewriteDomain) {
  InitTest(kLongTtlSec);
  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));
  const char kFragmentCss[] = ".m { mask: url(#m) } .n { mask: url('#n') }";
  InitResource("sub/f.css", kContentTypeCss, kFragmentCss, kLongTtlSec);
  const GoogleString out_css =
      Encode("http://cdn.com/sub/", kFilterId, "0", "f.css", "css");
  ValidateExpected("fragment", CssLinkHref("sub/f.css"), CssLinkHref(out_css));
  // The extended stylesheet is built on request; ask for it on the origin
  // host, where its input is.
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(
      Encode(StrCat(kTestDomain, "sub/"), kFilterId, "0", "f.css", "css"),
      &content));
  EXPECT_EQ(kFragmentCss, content);
}

// MaxUrlSize bounds the path of a .pagespeed. URL that is requested, not its
// host: a resource extended onto a rewrite domain with a short host name is
// also served where it is requested under the origin's longer one, though
// that URL as a whole is longer than MaxUrlSize.
TEST_F(CacheExtenderTest, RewriteDomainUrlNearLimitServedUnderLongerHost) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  const GoogleString origin =
      StrCat("http://", GoogleString(100, 'o'), ".test/");
  ASSERT_TRUE(AddRewriteDomainMapping("http://cdn.com/", origin));
  const GoogleString path =
      StrCat(GoogleString(options()->max_url_size() - 80, 'd'), "/");
  const char kCss[] = ".a { color: red }";
  SetResponseWithDefaultHeaders(StrCat(origin, path, "x.css"), kContentTypeCss,
                                kCss, kShortTtlSec);

  ParseUrl(StrCat(origin, path, "index.html"), CssLinkHref("x.css"));
  const GoogleString on_cdn =
      Encode(StrCat("http://cdn.com/", path), kFilterId, "0", "x.css", "css");
  EXPECT_HAS_SUBSTR(on_cdn, output_buffer_);
  EXPECT_GE(options()->max_url_size(), static_cast<int>(on_cdn.size()));

  const GoogleString on_origin =
      Encode(StrCat(origin, path), kFilterId, "0", "x.css", "css");
  EXPECT_LT(options()->max_url_size(), static_cast<int>(on_origin.size()));
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(on_origin, &content));
  EXPECT_EQ(kCss, content);
}

TEST_F(CacheExtenderTest, ExtendIfOriginMappedHttps) {
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddOriginDomainMapping(kTestDomain, "https://cdn.com"));
  ValidateExpected(
      "extend_if_origin_mapped_https",
      GenerateHtml("https://cdn.com/sub/a.css?v=1", "https://cdn.com/b.jpg",
                   "https://cdn.com/c.js", kInput),
      GenerateHtml(
          Encode("https://cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("https://cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("https://cdn.com/", kFilterId, "0", "c.js", "js"), kOutput));
}

TEST_F(CacheExtenderTest, ExtendIfRewritten) {
  InitTest(kLongTtlSec);  // cached for a long time to begin with

  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));
  ValidateExpected(
      "extend_if_rewritten", GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
      GenerateHtml(
          Encode("http://cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("http://cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("http://cdn.com/", kFilterId, "0", "c.js", "js"), kOutput));
  EXPECT_EQ(3, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
  EXPECT_STREQ("ec,ei,es", AppliedRewriterStringFromLog());
}

TEST_F(CacheExtenderTest, NoLinkCanonicalIfDomainMapComplexity) {
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));
  EXPECT_TRUE(AddOriginDomainMapping(kTestDomain, "http://cdn.com"));

  ValidateExpected(
      "extend_if_rewritten", GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
      GenerateHtml(
          Encode("http://cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("http://cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("http://cdn.com/", kFilterId, "0", "c.js", "js"), kOutput));

  // Make sure the resource doesn't get a link header, due to
  // the rewrite mapping.
  ResponseHeaders headers;
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, kFilterId, "0", "b.jpg", "jpg"), &content, &headers));
  EXPECT_FALSE(headers.Has(HttpAttributes::kLink));

  // Likewise for reconstruction.
  lru_cache()->Clear();
  ASSERT_TRUE(FetchResourceUrl(
      Encode("http://cdn.com/", kFilterId, "0", "b.jpg", "jpg"), &content,
      &headers));
  EXPECT_FALSE(headers.Has(HttpAttributes::kLink));
}

// https://github.com/apache/incubator-pagespeed-ngx/issues/1535
// ModifyCachingHeaders off leaves a page's own caching headers alone; a
// cache-extended resource is still served with the long-lived public
// headers, from the first fetch and after it is rebuilt from the origin.
// (The nginx port's side of this is in ngx_caching_header_policy_test.)
TEST_F(CacheExtenderTest, ExtendedResourceKeepsLongCacheWithoutModifyHeaders) {
  options()->ClearSignatureForTesting();
  options()->set_modify_caching_headers(false);
  options()->set_critical_images_beacon_enabled(false);
  InitTest(kShortTtlSec);
  ValidateExpected(
      "extend_without_modify_caching_headers",
      GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
      GenerateHtml(Encode(kCssSubdir, kFilterId, "0", kCssTail, "css"),
                   Encode("", kFilterId, "0", "b.jpg", "jpg"),
                   Encode("", kFilterId, "0", "c.js", "js"), kOutput));
  for (bool rebuilt : {false, true}) {
    SCOPED_TRACE(rebuilt ? "rebuilt" : "cached");
    if (rebuilt) {
      lru_cache()->Clear();
    }
    GoogleString content;
    ResponseHeaders headers;
    ASSERT_TRUE(FetchResource(kTestDomain, kFilterId, "b.jpg", "jpg", &content,
                              &headers));
    EXPECT_EQ(kImageData, content);
    EXPECT_STREQ("max-age=31536000, public, immutable",
                 headers.LookupJoined(HttpAttributes::kCacheControl));
  }
}

// https://github.com/apache/incubator-pagespeed-ngx/issues/1709
// An image on another host, proxied under a path of the site with
// MapProxyDomain, is rewritten to a .pagespeed. URL under that path. The URL
// keeps answering 200 with the image after its cache entries are gone and
// after the origin's TTL has run out: it is fetched again from the origin.
// Scope: the module-side rebuild path with a mock fetcher and an in-process
// cache only; a shared memcache and a slow origin are not covered here.
TEST_F(CacheExtenderTest, ProxiedResourceIsRebuiltAfterCacheLoss) {
  const char kOrigin[] = "http://images.example.org/";
  const GoogleString proxy_path = StrCat(kTestDomain, "shared_img/");
  options()->ClearSignatureForTesting();
  ASSERT_TRUE(options()->WriteableDomainLawyer()->AddProxyDomainMapping(
      proxy_path, kOrigin, StringPiece(), message_handler()));
  InitTest(kShortTtlSec);
  const GoogleString origin_url = StrCat(kOrigin, "256/photo.jpg");
  InitResource(origin_url, kContentTypeJpeg, kImageData, kShortTtlSec);

  const GoogleString rewritten =
      Encode(StrCat(proxy_path, "256/"), kFilterId, "0", "photo.jpg", "jpg");
  ValidateExpected("proxied_image", StrCat("<img src='", origin_url, "'/>"),
                   StrCat("<img src='", rewritten, "'/>"));

  struct Step {
    const char* name;
    int64 advance_ms;
    bool clear_cache;
  };
  const Step kSteps[] = {
      {"cached", 0, false},
      {"cache cleared", 0, true},
      {"origin ttl expired and cache cleared",
       2 * kShortTtlSec * Timer::kSecondMs, true},
  };
  for (const Step& step : kSteps) {
    SCOPED_TRACE(step.name);
    AdvanceTimeMs(step.advance_ms);
    if (step.clear_cache) {
      lru_cache()->Clear();
    }
    GoogleString content;
    ResponseHeaders headers;
    ASSERT_TRUE(FetchResourceUrl(rewritten, &content, &headers));
    EXPECT_EQ(HttpStatus::kOK, headers.status_code());
    EXPECT_EQ(kImageData, content);
  }
}

// A LoadFromFile prefix that also covers a MapProxyDomain path must not make
// the proxied resource be read from local disk when it is rebuilt: the file
// does not exist there, the content lives on the proxied origin.
TEST_F(CacheExtenderTest, ProxiedResourceIsRebuiltAfterCacheLossWithFileLoad) {
  const char kOrigin[] = "http://images.example.org/";
  const GoogleString proxy_path = StrCat(kTestDomain, "shared_img/");
  options()->ClearSignatureForTesting();
  ASSERT_TRUE(options()->WriteableDomainLawyer()->AddProxyDomainMapping(
      proxy_path, kOrigin, StringPiece(), message_handler()));
  options()->file_load_policy()->Associate(kTestDomain, "/nonexistent-dir/");
  InitTest(kShortTtlSec);
  const GoogleString origin_url = StrCat(kOrigin, "256/photo.jpg");
  InitResource(origin_url, kContentTypeJpeg, kImageData, kShortTtlSec);

  const GoogleString rewritten =
      Encode(StrCat(proxy_path, "256/"), kFilterId, "0", "photo.jpg", "jpg");
  ValidateExpected("proxied_image", StrCat("<img src='", origin_url, "'/>"),
                   StrCat("<img src='", rewritten, "'/>"));

  lru_cache()->Clear();
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(rewritten, &content, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_EQ(kImageData, content);
}

// A LoadFromFile rule written for the proxied (external) origin applies when a
// proxied resource is rebuilt, as it does while the HTML is rewritten. The
// docroot mirror under the proxy path is not read: the proxied origin wins.
TEST_F(CacheExtenderTest, ProxiedResourceRebuildHonorsOriginLoadFromFile) {
  const char kOrigin[] = "http://images.example.org/";
  const GoogleString proxy_path = StrCat(kTestDomain, "shared_img/");
  options()->ClearSignatureForTesting();
  ASSERT_TRUE(options()->WriteableDomainLawyer()->AddProxyDomainMapping(
      proxy_path, kOrigin, StringPiece(), message_handler()));
  options()->file_load_policy()->Associate(kTestDomain, "/docroot/");
  options()->file_load_policy()->Associate(kOrigin, "/origin-files/");
  InitTest(kShortTtlSec);
  // Deliberately no InitResource: the origin cannot be fetched.
  WriteFile("/origin-files/256/photo.jpg", kImageData);
  WriteFile("/docroot/shared_img/256/photo.jpg", "docroot mirror");
  const GoogleString origin_url = StrCat(kOrigin, "256/photo.jpg");

  const GoogleString rewritten =
      Encode(StrCat(proxy_path, "256/"), kFilterId, "0", "photo.jpg", "jpg");
  ValidateExpected("proxied_image", StrCat("<img src='", origin_url, "'/>"),
                   StrCat("<img src='", rewritten, "'/>"));

  lru_cache()->Clear();
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(rewritten, &content, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_EQ(kImageData, content);
}

// Control for the test above: in the same setup, a URL that is not proxied is
// still loaded from file.
TEST_F(CacheExtenderTest, UnproxiedResourceStillLoadsFromFileWithProxyMapping) {
  const char kOrigin[] = "http://images.example.org/";
  const GoogleString proxy_path = StrCat(kTestDomain, "shared_img/");
  options()->ClearSignatureForTesting();
  ASSERT_TRUE(options()->WriteableDomainLawyer()->AddProxyDomainMapping(
      proxy_path, kOrigin, StringPiece(), message_handler()));
  options()->file_load_policy()->Associate(kTestDomain, "/docroot/");
  options()->file_load_policy()->Associate(kOrigin, "/origin-files/");
  InitTest(kShortTtlSec);
  WriteFile("/docroot/local.jpg", kImageData);
  const GoogleString local_url = StrCat(kTestDomain, "local.jpg");

  const GoogleString rewritten =
      Encode(kTestDomain, kFilterId, "0", "local.jpg", "jpg");
  ValidateExpected("local_image", StrCat("<img src='", local_url, "'/>"),
                   StrCat("<img src='", rewritten, "'/>"));

  lru_cache()->Clear();
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(rewritten, &content, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_EQ(kImageData, content);
}

void CacheExtenderTest::TestCanonicalOnFallback(
    bool fallback_to_pagespeed_resource) {
  // Make sure canonical header is correct if we have to go through fallback
  // path. The fallback can be one of two things:
  // 1) Another .pagespeed. resource. We get there by requesting the wrong
  //    hash. In this case, the test is looking that we don't mess things up
  //    (by e.g. duplicating the header)
  // 2) The input. We get there by setting the resources to long TTL, so the
  //    cache extender rewrite fails (as no extension is needed). In this case
  //    this makes sure we add the proper header (since input doesn't have any).
  InitTest(fallback_to_pagespeed_resource ? kShortTtlSec : kLongTtlSec);
  const char* hash = fallback_to_pagespeed_resource ? "1" : "0";

  GoogleString out_css_url(Encode(StrCat(kTestDomain, kCssSubdir), kFilterId,
                                  hash, kCssTail, "css"));
  GoogleString out_jpeg_url(
      Encode(kTestDomain, kFilterId, hash, "b.jpg", "jpg"));

  GoogleString content;
  ResponseHeaders headers;

  EXPECT_TRUE(
      RewriteTestBase::FetchResourceUrl(out_css_url, &content, &headers));

  // CSS isn't expected to get a Link: header.
  EXPECT_FALSE(headers.Has(HttpAttributes::kLink));

  EXPECT_TRUE(
      RewriteTestBase::FetchResourceUrl(out_jpeg_url, &content, &headers));

  // JPEG should get a Link: header.
  EXPECT_STREQ(
      ResponseHeaders::RelCanonicalHeaderValue(StrCat(kTestDomain, "b.jpg")),
      headers.Lookup1(HttpAttributes::kLink));

  // Should also propagate existing ones (and not add incompatible ones).
  lru_cache()->Clear();
  AddToResponse(StrCat(kTestDomain, "b.jpg"), HttpAttributes::kLink,
                ResponseHeaders::RelCanonicalHeaderValue(
                    StrCat(kTestDomain, "notb.jpg")));
  EXPECT_TRUE(
      RewriteTestBase::FetchResourceUrl(out_jpeg_url, &content, &headers));

  EXPECT_STREQ(
      ResponseHeaders::RelCanonicalHeaderValue(StrCat(kTestDomain, "notb.jpg")),
      headers.Lookup1(HttpAttributes::kLink));
}

// Fetching a cache-extended URL for an input that already has a long
// lifetime is not a failed rewrite: the input is served with a long lifetime,
// and nothing is logged as a warning.
TEST_F(CacheExtenderTest, FetchOfLongLivedInputKeepsTheLongLifetime) {
  InitTest(kLongTtlSec);
  GoogleString out_jpeg_url(
      Encode(kTestDomain, kFilterId, "0", "b.jpg", "jpg"));
  GoogleString content;
  ResponseHeaders headers;
  const int warnings_before = message_handler()->MessagesOfType(kWarning);
  EXPECT_TRUE(
      RewriteTestBase::FetchResourceUrl(out_jpeg_url, &content, &headers));
  EXPECT_EQ(warnings_before, message_handler()->MessagesOfType(kWarning));
  EXPECT_EQ(kImageData, content);
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  EXPECT_TRUE(headers.IsProxyCacheable());
}

TEST_F(CacheExtenderTest, CanonicalOnFallbackToOtherPageSpeed) {
  TestCanonicalOnFallback(true);
}

TEST_F(CacheExtenderTest, CanonicalOnFallbackToInput) {
  TestCanonicalOnFallback(false);
}

TEST_F(CacheExtenderTest, ExtendIfShardedAndRewritten) {
  InitTest(kLongTtlSec);  // cached for a long time to begin with

  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));

  // Domain-rewriting is performed first.  Then we shard.
  EXPECT_TRUE(AddShard("cdn.com", "shard0.com,shard1.com"));
  // shard0 is always selected in the test because of our mock hasher
  // that always returns 0.
  ValidateExpected(
      "extend_if_sharded_and_rewritten",
      GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
      GenerateHtml(
          Encode("http://shard0.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("http://shard0.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("http://shard0.com/", kFilterId, "0", "c.js", "js"), kOutput));
}

TEST_F(CacheExtenderTest, ModuleScriptNotRelocatedByMapRewriteDomain) {
  // A cache-extended URL is encoded with UrlNamer::kSharded, so with
  // MapRewriteDomain configured the module would be relocated to the CDN
  // host. Module fetches are CORS-mode: the fetch fails outright without
  // Access-Control-Allow-Origin and relative imports re-resolve against the
  // wrong host, so the src must be left untouched.
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));
  ValidateNoChanges("module_map_rewrite_domain",
                    "<script type=\"module\" src=\"c.js\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ModuleScriptNotRelocatedByShardDomain) {
  // Same relocation hazard via ShardDomain: the cache-extended URL would be
  // encoded onto one of the shard hosts, so the module src must stay on the
  // origin host.
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddShard(kTestDomain, "shard0.com,shard1.com"));
  ValidateNoChanges("module_shard_domain",
                    "<script type=\"module\" src=\"c.js\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ModuleScriptNotRenamedOnSameHost) {
  // Browsers key modules by URL, and lazy chunks import the entry by its
  // original name. A renamed entry would be fetched and evaluated a second
  // time, so even on the origin host a module keeps its src.
  InitTest(kShortTtlSec);
  ValidateNoChanges("module_same_host",
                    "<script type=\"module\" src=\"c.js\"></script>"
                    "<script type=\"module\" async src=\"c.js\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";

  // Control: a classic script with the same src is still extended.
  ValidateExpected(
      "classic_same_host", "<script src=\"c.js\"></script>",
      StrCat("<script src=\"", Encode("", kFilterId, "0", "c.js", "js"),
             "\"></script>"));
  EXPECT_EQ(1, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, IntegrityScriptNotRelocatedByShardDomain) {
  // A no-cors classic script fetch yields an opaque response on a shard
  // host, and the browser blocks a subresource whose integrity cannot be
  // enforced — even when the bytes match. A script carrying integrity=
  // must therefore stay on the origin host.
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddShard(kTestDomain, "shard0.com,shard1.com"));
  ValidateNoChanges("integrity_shard_domain",
                    "<script src=\"c.js\" integrity=\"sha384-x\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, IntegrityScriptNotRelocatedByMapRewriteDomain) {
  // Same relocation hazard via MapRewriteDomain.
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddRewriteDomainMapping("cdn.com", kTestDomain));
  ValidateNoChanges("integrity_map_rewrite_domain",
                    "<script src=\"c.js\" integrity=\"sha384-x\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, IntegrityScriptExtendedOnSameHost) {
  // Control: a same-host cache extension keeps the fetch same-origin, so
  // the browser still enforces integrity= against the unchanged bytes and
  // the rewrite is safe.
  InitTest(kShortTtlSec);
  const char kIntegrityScript[] =
      "<script src=\"c.js\" integrity=\"sha384-x\"></script>";
  ValidateExpected(
      "integrity_extended_same_host", kIntegrityScript,
      StrCat("<script src=\"", Encode("", kFilterId, "0", "c.js", "js"),
             "\" integrity=\"sha384-x\"></script>"));
  EXPECT_EQ(1, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

// An element with integrity= is extended whatever the lifetime of its file:
// the extended URL has the origin's bytes, while the plain URL can answer with
// a minified copy. The file without integrity= keeps its URL.
TEST_F(CacheExtenderTest, IntegrityExtendedDespiteLongLifetime) {
  UseMd5Hasher();
  InitTest(kLongTtlSec);
  const GoogleString js_url =
      Encode("", kFilterId, hasher()->Hash(kJsData), "c.js", "js");
  const GoogleString css_url =
      Encode(kCssSubdir, kFilterId, hasher()->Hash(kCssData), kCssTail, "css");
  const char kPlain[] =
      "<script src=\"c.js\"></script>"
      "<link rel=\"stylesheet\" href=\"sub/a.css?v=1\">";
  const char kFormat[] =
      "<script src=\"%s\" integrity=\"sha384-x\"></script>"
      "<link rel=\"stylesheet\" href=\"%s\" integrity=\"sha384-y\">";
  const GoogleString in = absl::StrFormat(kFormat, "c.js", kCssFile);
  const GoogleString out =
      absl::StrFormat(kFormat, js_url.c_str(), css_url.c_str());
  // The two kinds of elements do not share an answer, in either order.
  ValidateNoChanges("plain_first", kPlain);
  ValidateExpected("integrity", in, out);
  ValidateNoChanges("plain_again", kPlain);
  ValidateExpected("both", StrCat(kPlain, in), StrCat(kPlain, out));

  // The extended URLs answer with the origin's bytes and a long lifetime,
  // also on a server that never saw the page.
  lru_cache()->Clear();
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, js_url), &content, &headers));
  EXPECT_EQ(kJsData, content);
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  EXPECT_TRUE(headers.IsProxyCacheable());
  headers.Clear();
  ASSERT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, css_url), &content, &headers));
  EXPECT_EQ(kCssData, content);
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  EXPECT_TRUE(headers.IsProxyCacheable());
}

// Anybody can request an extended URL. What that fetch stores must not change
// how pages name a file that already has a long lifetime.
TEST_F(CacheExtenderTest, FetchDoesNotExtendPlainElements) {
  UseMd5Hasher();
  InitTest(kLongTtlSec);
  const GoogleString js_url =
      Encode("", kFilterId, hasher()->Hash(kJsData), "c.js", "js");
  const char kPlain[] = "<script src=\"c.js\"></script>";
  const char kFormat[] = "<script src=\"%s\" integrity=\"sha384-x\"></script>";
  const GoogleString in = absl::StrFormat(kFormat, "c.js");
  const GoogleString out = absl::StrFormat(kFormat, js_url.c_str());

  // The fetch comes first.
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, js_url), &content, &headers));
  EXPECT_EQ(kJsData, content);
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  ValidateNoChanges("plain_after_fetch", kPlain);
  ValidateExpected("integrity_after_fetch", in, out);

  // The page with the plain element comes first.
  lru_cache()->Clear();
  ValidateNoChanges("plain_before_fetch", kPlain);
  content.clear();
  headers.Clear();
  ASSERT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, js_url), &content, &headers));
  EXPECT_EQ(kJsData, content);
  EXPECT_GE(headers.cache_ttl_ms(), Timer::kMonthMs);
  ValidateNoChanges("plain_after_page_and_fetch", kPlain);
  ValidateExpected("integrity_after_page_and_fetch", in, out);
}

TEST_F(CacheExtenderTest, IntegrityNotExtendedWhenUrlsArePreserved) {
  // The default filters, not extend_cache by name, which overrides these.
  options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  options()->DisableFilter(RewriteOptions::kAddHead);
  options()->set_js_preserve_urls(true);
  options()->set_css_preserve_urls(true);
  InitTestWithoutFilters(kLongTtlSec);
  ValidateNoChanges("integrity_preserve_urls",
                    "<script src=\"c.js\" integrity=\"sha384-x\"></script>"
                    "<link rel=\"stylesheet\" href=\"sub/a.css?v=1\" "
                    "integrity=\"sha384-y\">");
}

// A resource on another host of the site is fetched in CORS mode, which the
// extended URL is not known to allow.
TEST_F(CacheExtenderTest, IntegrityOnSecondHostNotExtended) {
  ASSERT_TRUE(AddDomain("http://static.example.org/"));
  InitTest(kShortTtlSec);
  InitResource("http://static.example.org/s.js", kContentTypeJavascript,
               kJsData, kShortTtlSec);
  ValidateNoChanges("integrity_second_host",
                    "<script src=\"http://static.example.org/s.js\" "
                    "crossorigin integrity=\"sha384-x\"></script>");
  // Control: without integrity= it is extended.
  ValidateExpected("plain_second_host",
                   "<script src=\"http://static.example.org/s.js\"></script>",
                   StrCat("<script src=\"",
                          Encode("http://static.example.org/", kFilterId, "0",
                                 "s.js", "js"),
                          "\"></script>"));
}

// With an unknown base URL the extender writes the URLs in a stylesheet
// absolute. A stylesheet with integrity= must keep its bytes, so it is left
// alone.
TEST_F(CacheExtenderTest, IntegrityStylesheetNotExtendedWithChangedBytes) {
  UseMd5Hasher();
  InitTest(kShortTtlSec);
  GoogleString long_base = "http://example.com/?";
  long_base.append(options()->max_url_size() + 1 - long_base.size(), 'a');
  const GoogleString base = StrCat("<base href=\"", long_base, "\">");
  const GoogleString css = StrCat(kCssPath, kCssTail);
  ValidateNoChanges("integrity_changed_bytes",
                    StrCat(base, "<link rel=\"stylesheet\" href=\"", css,
                           "\" integrity=\"sha384-x\">"));
}

// Same for a proxy that puts every extended URL on its own host.
TEST_F(CacheExtenderTest, IntegrityNotExtendedInFullProxyMode) {
  InitTest(kShortTtlSec);
  SetUseTestUrlNamer(true);
  TestUrlNamer::SetProxyMode(UrlNamer::ProxyExtent::kFull);
  ValidateNoChanges("integrity_full_proxy",
                    "<script src=\"c.js\" integrity=\"sha384-x\"></script>"
                    "<link rel=\"stylesheet\" href=\"sub/a.css?v=1\" "
                    "integrity=\"sha384-y\">");
}

TEST_F(CacheExtenderTest, IntegrityStylesheetNotRelocatedByShardDomain) {
  // Stylesheets with integrity= are blocked on opaque responses just like
  // scripts, so a stylesheet carrying integrity= must not be relocated
  // either.
  InitTest(kShortTtlSec);
  EXPECT_TRUE(AddShard(kTestDomain, "shard0.com,shard1.com"));
  ValidateNoChanges("integrity_css_shard_domain",
                    "<link rel=\"stylesheet\" href=\"sub/a.css?v=1\" "
                    "type=\"text/css\" integrity=\"sha384-x\">");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ScriptSrcAttributeWithoutValue) {
  // A src attribute with no value has no URL to resolve; the element must be
  // left untouched.
  InitTest(kShortTtlSec);
  ValidateNoChanges("valueless_script_src", "<script src></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, IntegrityScriptSrcAttributeWithoutValue) {
  // Same, with integrity= present: there is no URL to consider for
  // relocation, so the element must be left untouched.
  InitTest(kShortTtlSec);
  ValidateNoChanges("valueless_integrity_script_src",
                    "<script src integrity=\"sha384-x\"></script>");
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ExtendIfShardedToHttps) {
  InitTest(kLongTtlSec);

  // This Origin Mapping ensures any fetches are converted to http so work.
  EXPECT_TRUE(AddOriginDomainMapping(kTestDomain, "https://test.com"));

  EXPECT_TRUE(
      AddShard("https://test.com", "https://shard0.com,https://shard1.com"));
  // shard0 is always selected in the test because of our mock hasher
  // that always returns 0.
  ValidateExpected(
      "extend_if_sharded_to_https",
      GenerateHtml("https://test.com/sub/a.css?v=1", "https://test.com/b.jpg",
                   "https://test.com/c.js", kInput),
      GenerateHtml(
          Encode("https://shard0.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("https://shard0.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("https://shard0.com/", kFilterId, "0", "c.js", "js"),
          kOutput));
}

TEST_F(CacheExtenderTest, ExtendIfShardedAndRewritingAndMappingHttps) {
  // This test started out trying to reproduce a user-reported sharded
  // rewrite-and-map-https configuration by
  // replicating the settings the poster used. They didn't work, basically
  // because the wildcard directive for *test.com conflicted with the later
  // non-wildcard ones. After much experimentation we came up with these
  // settings (without wildcards) that seem to do what the poster wants.
  InitTest(kLongTtlSec);
  SetResponseWithDefaultHeaders(StrCat("http://www.test.com/", kCssFile),
                                kContentTypeCss, kCssData, kLongTtlSec);
  SetResponseWithDefaultHeaders("http://www.test.com/b.jpg", kContentTypeJpeg,
                                kImageData, kLongTtlSec);
  SetResponseWithDefaultHeaders("http://www.test.com/c.js",
                                kContentTypeJavascript, kJsData, kLongTtlSec);

  // Set up the mappings that -should- work for issue 400.
  ASSERT_TRUE(AddRewriteDomainMapping("http://cdn.com",
                                      "http://test.com,http://www.test.com"));
  ASSERT_TRUE(AddRewriteDomainMapping("https://cdn.com",
                                      "https://test.com,https://www.test.com"));
  ASSERT_TRUE(
      AddShard("http://cdn.com", "http://s1.cdn.com,http://s2.cdn.com"));
  ASSERT_TRUE(
      AddShard("https://cdn.com", "https://s1.cdn.com,https://s2.cdn.com"));
  ASSERT_TRUE(AddOriginDomainMapping("http://test.com", "https://test.com"));
  ASSERT_TRUE(
      AddOriginDomainMapping("http://test.com", "https://www.test.com"));

  // shard0 is always selected in the test because of our mock hasher
  // that always returns 0.
  ValidateExpected(
      "extend_if_sharded_rewriting_mapping_bare_domain_http",
      GenerateHtml("http://test.com/sub/a.css?v=1", "http://test.com/b.jpg",
                   "http://test.com/c.js", kInput),
      GenerateHtml(
          Encode("http://s1.cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("http://s1.cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("http://s1.cdn.com/", kFilterId, "0", "c.js", "js"), kOutput));
  ValidateExpected(
      "extend_if_sharded_rewriting_mapping_bare_domain_https",
      GenerateHtml("https://test.com/sub/a.css?v=1", "https://test.com/b.jpg",
                   "https://test.com/c.js", kInput),
      GenerateHtml(
          Encode("https://s1.cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("https://s1.cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("https://s1.cdn.com/", kFilterId, "0", "c.js", "js"),
          kOutput));
  ValidateExpected(
      "extend_if_sharded_rewriting_mapping_www_domain_http",
      GenerateHtml("http://www.test.com/sub/a.css?v=1",
                   "http://www.test.com/b.jpg", "http://www.test.com/c.js",
                   kInput),
      GenerateHtml(
          Encode("http://s1.cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("http://s1.cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("http://s1.cdn.com/", kFilterId, "0", "c.js", "js"), kOutput));
  ValidateExpected(
      "extend_if_sharded_rewriting_mapping_www_domain_https",
      GenerateHtml("https://www.test.com/sub/a.css?v=1",
                   "https://www.test.com/b.jpg", "https://www.test.com/c.js",
                   kInput),
      GenerateHtml(
          Encode("https://s1.cdn.com/sub/", kFilterId, "0", kCssTail, "css"),
          Encode("https://s1.cdn.com/", kFilterId, "0", "b.jpg", "jpg"),
          Encode("https://s1.cdn.com/", kFilterId, "0", "c.js", "js"),
          kOutput));
}

// TODO(jmarantz): consider implementing and testing the sharding and
// domain-rewriting of uncacheable resources -- just don't sign the URLs.

TEST_F(CacheExtenderTest, NoExtendOriginUncacheable) {
  InitTest(0);  // origin not cacheable
  DebugWithMessage("<!--Uncacheable content, preventing rewriting of %url%-->");
  ValidateExpected("no_extend_origin_not_cacheable",
                   GenerateHtml(kCssFile, "b.jpg", "c.js", kInput),
                   GenerateHtml(kCssFile, "b.jpg", "c.js", kOutput));
  EXPECT_EQ(0, num_cache_extended_->Get())
      << "Number of cache extended resources is wrong";
}

TEST_F(CacheExtenderTest, ServeFiles) {
  last_modified_on_origin_ = true;
  TestServeFiles();
}

TEST_F(CacheExtenderTest, ServeFilesNoLastModifiedOnOrigin) {
  last_modified_on_origin_ = false;
  TestServeFiles();
}

TEST_F(CacheExtenderTest, ServeFilesUnhealthy) {
  lru_cache()->set_is_healthy(false);
  TestServeFiles();
}

TEST_F(CacheExtenderTest, ConsistentHashWithRewrite) {
  // Since CacheExtend is an on-the-fly filter, ServeFilesWithRewrite, above,
  // verifies that we can decode a cache-extended CSS file and properly
  // domain-rewrite embedded images.  However, we go through the exercise
  // of generating the rewritten content in the HTML path too -- we just
  // don't cache it.  However, what we must do is generate the correct hash
  // code.  To test that we need to use the real hasher.
  UseMd5Hasher();
  AddRewriteDomainMapping(kNewDomain, kTestDomain);
  InitTest(kShortTtlSec);

  // First do the HTML rewrite.
  GoogleString hash = hasher()->Hash(kCssData);
  GoogleString extended_css =
      Encode(StrCat(kNewDomain, kCssSubdir), kFilterId, hash, kCssTail, "css");
  ValidateExpected("consistent_hash", absl::StrFormat(kCssFormat, kCssFile),
                   absl::StrFormat(kCssFormat, extended_css.c_str()));

  // Note that the only output that gets cached is the MetaData insert, not
  // the rewritten content, because this is an on-the-fly filter and we
  // elect not to add cache pressure. We do of course also cache the original,
  // and under traditional flow also get it from the cache.
  EXPECT_EQ(2, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_hits());

  // TODO(jmarantz): To make this test pass we need to set up the mock
  // fetcher so it can find the resource in new.com, not just
  // test.com.  Functionally, this wouldn't be needed with a
  // functional installation where both test.com and new.com are the
  // same physical server.  However it does indicate that we are going
  // to fetch the resource using its original resolved name while
  // rewriting HTML, but then when we serve the cache-extended
  // resource we will not have it in our cache; we will have to fetch
  // it again using the new name.  We ought to be canonicalizing the
  // URLs we write into the cache so we don't need this.  This also
  // applies to sharding.
  SetResponseWithDefaultHeaders(StrCat(kNewDomain, kCssFile), kContentTypeCss,
                                kCssData, kShortTtlSec);

  // Now serve the resource, as in ServeFilesWithRewrite above.
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(extended_css, &content));
  EXPECT_EQ(kCssData, content);
}

TEST_F(CacheExtenderTest, ConsistentHashWithShard) {
  // Similar to ConsistentHashWithRewrite, except that we've added sharding,
  // and the shard computed for the embedded image is (luckily for the test)
  // different than that for the .css file, thus the references within the
  // css file are rewritten as absolute.
  UseMd5Hasher();
  AddRewriteDomainMapping(kNewDomain, kTestDomain);
  AddShard(kNewDomain, "shard1.com,shard2.com");
  InitTest(kShortTtlSec);

  // First do the HTML rewrite.
  const char kHash[] = "MnXHB3ChUY";
  GoogleString extended_css =
      Encode("http://shard2.com/sub/", kFilterId, kHash, kCssTail, "css");
  ValidateExpected("consistent_hash", absl::StrFormat(kCssFormat, kCssFile),
                   absl::StrFormat(kCssFormat, extended_css.c_str()));

  // Note that the only output that gets cached is the MetaData insert, not
  // the rewritten content, because this is an on-the-fly filter and we
  // elect not to add cache pressure. We do of course also cache the original,
  // and under traditional flow also get it from the cache.
  EXPECT_EQ(2, lru_cache()->num_inserts());
  EXPECT_EQ(0, lru_cache()->num_hits());

  // TODO(jmarantz): eliminate this when we canonicalize URLs before caching.
  SetResponseWithDefaultHeaders(StrCat("http://shard2.com/", kCssFile),
                                kContentTypeCss, kCssData, kShortTtlSec);

  // Now serve the resource, as in ServeFilesWithRewrite above.
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(extended_css, &content));

  // Note that, through the luck of hashes, we've sharded the embedded
  // image differently than the css file.
  EXPECT_EQ(CssData("http://shard1.com/sub/"), content);
  EXPECT_EQ(kHash, hasher()->Hash(content));
}

TEST_F(CacheExtenderTest, ServeFilesWithRewriteDomainsEnabled) {
  GoogleString content;
  AddRewriteDomainMapping(kNewDomain, kTestDomain);
  InitTest(kShortTtlSec);
  ASSERT_TRUE(FetchResource(kCssPath, kFilterId, kCssTail, "css", &content));
  EXPECT_EQ(CssData("http://new.com/sub/"), content);
}

TEST_F(CacheExtenderTest, ServeFilesWithRewriteDomainAndPathEnabled) {
  GoogleString content;
  AddRewriteDomainMapping("http://new.com/test/", kTestDomain);
  InitTest(kShortTtlSec);
  ASSERT_TRUE(FetchResource(kCssPath, kFilterId, kCssTail, "css", &content));
  EXPECT_EQ(CssData("http://new.com/test/sub/"), content);
}

TEST_F(CacheExtenderTest, ServeFilesWithShard) {
  GoogleString content;
  AddRewriteDomainMapping(kNewDomain, kTestDomain);
  AddShard(kNewDomain, "shard1.com,shard2.com");
  InitTest(kShortTtlSec);
  ASSERT_TRUE(FetchResource(kCssPath, kFilterId, kCssTail, "css", &content));
  EXPECT_EQ(CssData("http://shard1.com/sub/"), content);
}

TEST_F(CacheExtenderTest, ServeFilesFromDelayedFetch) {
  InitTest(kShortTtlSec);
  // To ensure there's no absolutification (below) of embedded.png's URL in
  // the served CSS file, we have to serve it from test.com and not from
  // cdn.com which TestUrlNamer does when it's being used.
  ServeResourceFromManyContexts(
      EncodeNormal(kCssPath, kFilterId, "0", kCssTail, "css"), kCssData);
  ServeResourceFromManyContexts(
      Encode(kTestDomain, kFilterId, "0", "b.jpg", "jpg"), kImageData);
  ServeResourceFromManyContexts(
      Encode(kTestDomain, kFilterId, "0", "c.js", "js"), kJsData);

  // TODO(jmarantz): make ServeResourceFromManyContexts check:
  //  1. Gets the data from the cache, with no mock fetchers, null file system
  //  2. Gets the data from the file system, with no cache, no mock fetchers.
  //  3. Gets the data from the mock fetchers: no cache, no file system.
}

TEST_F(CacheExtenderTest, MinimizeCacheHits) {
  options()->EnableFilter(RewriteOptions::kOutlineCss);
  options()->EnableFilter(RewriteOptions::kExtendCacheCss);
  options()->set_css_outline_min_bytes(1);
  rewrite_driver()->AddFilters();
  GoogleString html_input = StrCat("<style>", kCssData, "</style>");
  GoogleString html_output = absl::StrFormat(
      "<link rel=\"stylesheet\" href=\"%s\">",
      Encode(kTestDomain, CssOutlineFilter::kFilterId, "0", "_", "css")
          .c_str());
  ValidateExpected("no_extend_origin_not_cacheable", html_input, html_output);

  // The key thing about this test is that the CacheExtendFilter should
  // not pound the cache looking to see if it's already rewritten this
  // resource.  If we try, in the cache extend filter, to this already-optimized
  // resource from the cache, then we'll get a cache-hit and decide that
  // it's already got a long cache lifetime.  But we should know, just from
  // the name of the resource, that it should not be cache extended.
  // The CSS outliner also should not produce any cache misses, as it currently
  // does not cache.
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_EQ(0, lru_cache()->num_misses());
}

TEST_F(CacheExtenderTest, NoExtensionCorruption) {
  TestCorruptUrl("%22", true /* append %22 */);
}

TEST_F(CacheExtenderTest, NoQueryCorruption) {
  TestCorruptUrl("?query", true /* append ?query*/);
}

TEST_F(CacheExtenderTest, NoWrongExtCorruption) {
  TestCorruptUrl(".html", false /* replace ext with .html */);
}

TEST_F(CacheExtenderTest, MadeOnTheFly) {
  // Make sure our fetches go through on-the-fly construction and not the cache.
  InitTest(kMediumTtlSec);

  GoogleString b_ext = Encode("", kFilterId, "0", "b.jpg", "jpg");
  ValidateExpected("and_img", "<img src=\"b.jpg\">",
                   StrCat("<img src=\"", b_ext, "\">"));

  RewriteStats* stats = server_context()->rewrite_stats();
  EXPECT_EQ(0, stats->cached_resource_fetches()->Get());
  EXPECT_EQ(0, stats->succeeded_filter_resource_fetches()->Get());
  GoogleString out;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, b_ext), &out));
  EXPECT_EQ(0, stats->cached_resource_fetches()->Get());
  EXPECT_EQ(1, stats->succeeded_filter_resource_fetches()->Get());
}

// http://github.com/apache/incubator-pagespeed-mod/issues/324
TEST_F(CacheExtenderTest, RetainExtraHeaders) {
  GoogleString url = StrCat(kTestDomain, "retain.css");
  SetResponseWithDefaultHeaders(url, kContentTypeCss, kCssData, 300);
  // We must explicitly call ComputeSignature here because we are not
  // calling InitTest in this test.
  server_context()->ComputeSignature(options());
  TestRetainExtraHeaders("retain.css", kFilterId, "css");
}

TEST_F(CacheExtenderTest, TrimUrlInteraction) {
  options()->EnableFilter(RewriteOptions::kLeftTrimUrls);
  InitTest(kMediumTtlSec);

  // Force all URL encoding to use normal encoding so that the relative URL
  // trimming logic can work and give us a relative URL result as expected.
  TestUrlNamer::UseNormalEncoding(true);

  GoogleString a_ext = Encode(kCssSubdir, kFilterId, "0", kCssTail, "css");
  ValidateExpected("ce_then_trim", absl::StrFormat(kCssFormat, kCssFile),
                   absl::StrFormat(kCssFormat, a_ext.c_str()));
}

TEST_F(CacheExtenderTest, DefangHtml) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  // Make sure that we downgrade HTML and similar executable types
  // to text/plain if we cache extend them. This closes off XSS
  // vectors if the domain lawyer is (mis)configured too loosely.
  SetResponseWithDefaultHeaders("a.html", kContentTypeHtml, "boo!",
                                kShortTtlSec);
  SetResponseWithDefaultHeaders("a.xhtml", kContentTypeXhtml, "bwahahaha!",
                                kShortTtlSec);
  SetResponseWithDefaultHeaders("a.xml", kContentTypeXml, "boo!", kShortTtlSec);

  const GoogleString css_before = StrCat(
      CssLinkHref("a.html"), CssLinkHref("a.xhtml"), CssLinkHref("a.xml"));
  ValidateNoChanges("defang", css_before);
}

// A Content-Type we don't recognize is still the origin's statement of what
// the resource is: no extension in the URL, in the path or after it, turns
// it into a script or stylesheet that gets cache-extended.
TEST_F(CacheExtenderTest, UnrecognizedContentTypeIsNotGuessedFromUrl) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  ResponseHeaders response_headers;
  DefaultResponseHeaders(kContentTypeJavascript, kMediumTtlSec,
                         &response_headers);
  response_headers.Replace(HttpAttributes::kContentType,
                           "application/x-unlisted-type");
  response_headers.ComputeCaching();
  SetFetchResponse(AbsolutifyUrl("data.bin?format=.js"), response_headers,
                   kJsData);
  SetFetchResponse(AbsolutifyUrl("data.bin?format=.css"), response_headers,
                   kJsData);
  SetFetchResponse(AbsolutifyUrl("files/named.js"), response_headers, kJsData);

  ValidateNoChanges("unrecognized_type",
                    "<script src='data.bin?format=.js'></script>"
                    "<link rel=stylesheet href='data.bin?format=.css'>"
                    "<script src='files/named.js'></script>");
  EXPECT_EQ(0, num_cache_extended_->Get());

  GoogleString content;
  EXPECT_FALSE(FetchResourceUrl(
      Encode(kTestDomain, kFilterId, "0", "data.bin?format=.js", "js"),
      &content));
  EXPECT_FALSE(FetchResourceUrl(
      Encode(kTestDomain, kFilterId, "0", "data.bin?format=.css", "css"),
      &content));
  EXPECT_FALSE(FetchResourceUrl(
      Encode(StrCat(kTestDomain, "files/"), kFilterId, "0", "named.js", "js"),
      &content));
  EXPECT_EQ(0, num_cache_extended_->Get());
}

// Without any Content-Type the type may be guessed from the extension of the
// URL's path, never from text after the path.
TEST_F(CacheExtenderTest, MissingContentTypeIsGuessedFromPathOnly) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  ResponseHeaders response_headers;
  DefaultResponseHeaders(kContentTypeJavascript, kMediumTtlSec,
                         &response_headers);
  response_headers.RemoveAll(HttpAttributes::kContentType);
  response_headers.ComputeCaching();
  SetFetchResponse(AbsolutifyUrl("data.bin?format=.js"), response_headers,
                   kJsData);
  SetFetchResponse(AbsolutifyUrl("named.js?format=.bin"), response_headers,
                   kJsData);

  GoogleString content;
  EXPECT_FALSE(FetchResourceUrl(
      Encode(kTestDomain, kFilterId, "0", "data.bin?format=.js", "js"),
      &content));
  EXPECT_EQ(0, num_cache_extended_->Get());

  ResponseHeaders fetched_headers;
  EXPECT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, kFilterId, "0", "named.js?format=.bin", "js"),
      &content, &fetched_headers));
  EXPECT_EQ(GoogleString(kJsData), content);
  EXPECT_EQ(&kContentTypeJavascript, fetched_headers.DetermineContentType());
}

// Negative test to ensure we do not cache-extend CSS that was already
// minified (and thus has a long cache lifetime).
TEST_F(CacheExtenderTest, DoNotExtendRewrittenCss) {
  static const char kRewriteDomain[] = "http://rewrite.example.com/";
  static const char kShard1Domain[] = "http://shard1.example.com/";
  static const char kShard2Domain[] = "http://shard2.example.com/";
  DomainLawyer* lawyer = options()->WriteableDomainLawyer();
  lawyer->AddRewriteDomainMapping(kRewriteDomain, kTestDomain,
                                  message_handler());
  lawyer->AddShard(kRewriteDomain, StrCat(kShard1Domain, ",", kShard2Domain),
                   message_handler());
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  InitTest(kShortTtlSec);
  ValidateExpected(
      "do_not_extend_rewritten_css", absl::StrFormat(kCssFormat, kCssFile),
      absl::StrFormat(kCssFormat,
                      Encode(StrCat(kShard1Domain, kCssSubdir),
                             RewriteOptions::kCssFilterId, "0", kCssTail, "css")
                          .c_str()));

  // Also we shouldn't have bumped our stat mistakenly just because
  // the CSS filter optimized the slot.
  EXPECT_EQ(0, rewrite_driver()
                   ->statistics()
                   ->GetVariable(CacheExtender::kCacheExtensions)
                   ->Get());
}

// See: http://www.alistapart.com/articles/alternate/
//  and http://www.w3.org/TR/html4/present/styles.html#h-14.3.1
TEST_F(CacheExtenderTest, AlternateStylesheet) {
  InitTest(kMediumTtlSec);

  const char html_format[] = "<link rel='%s' href='%s' title='foo'>";
  const GoogleString new_url =
      Encode(kCssSubdir, kFilterId, "0", kCssTail, "css");

  ValidateExpected("preferred_stylesheet",
                   absl::StrFormat(html_format, "stylesheet", kCssFile),
                   absl::StrFormat(html_format, "stylesheet", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet",
      absl::StrFormat(html_format, "alternate stylesheet", kCssFile),
      absl::StrFormat(html_format, "alternate stylesheet", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet2",
      absl::StrFormat(html_format, " StyleSheet alterNATE  ", kCssFile),
      absl::StrFormat(html_format, " StyleSheet alterNATE  ", new_url.c_str()));

  ValidateExpected(
      "alternate_stylesheet_and_more",
      absl::StrFormat(html_format, "  foo stylesheet alternate bar ", kCssFile),
      absl::StrFormat(html_format, "  foo stylesheet alternate bar ",
                      new_url.c_str()));
  ValidateNoChanges(
      "alternate_not_stylesheet",
      absl::StrFormat(html_format, "alternate snowflake", kCssFile));
}

TEST_F(CacheExtenderTest, PreserveUrlRelativity) {
  options()->set_preserve_url_relativity(true);
  InitTest(kMediumTtlSec);

  ValidateExpected("preserve_url_relativity", "<img src=b.jpg>",
                   "<img src=b.jpg.pagespeed.ce.0.jpg>");
}

TEST_F(CacheExtenderTest, NoPreserveUrlRelativity) {
  options()->set_preserve_url_relativity(false);
  InitTest(kMediumTtlSec);

  ValidateExpected("preserve_url_relativity", "<img src=b.jpg>",
                   "<img src=http://test.com/b.jpg.pagespeed.ce.0.jpg>");
}

TEST_F(CacheExtenderTest, ContentTypeValidation) {
  ValidateFallbackHeaderSanitization("ce");
}

TEST_F(CacheExtenderTest, SrcSet) {
  InitTest(100);
  InitResource("a.jpg", kContentTypeJpeg, kImageData, 100);
  InitResource("b.jpg", kContentTypeJpeg, kImageData, 100);

  const GoogleString a_url = Encode("", kFilterId, "0", "a.jpg", "jpg");
  const GoogleString b_url = Encode("", kFilterId, "0", "b.jpg", "jpg");

  ValidateExpected("srcset", "<img src=a.jpg srcset=\"a.jpg 1x, b.jpg 2x\">",
                   StrCat("<img src=", a_url, " srcset=\"", a_url, " 1x, ",
                          b_url, " 2x\">"));
}

TEST_F(CacheExtenderTest, DataSrcSet) {
  InitTest(100);
  InitResource("a.jpg", kContentTypeJpeg, kImageData, 100);

  const GoogleString a_url = Encode("", kFilterId, "0", "a.jpg", "jpg");
  ValidateExpected("data-srcset", "<img data-srcset=\"a.jpg 1x\">",
                   StrCat("<img data-srcset=\"", a_url, " 1x\">"));
  ValidateNoChanges("template", "<img data-srcset=\"a.jpg 1x,{b}.jpg 2x\">");
  ValidateNoChanges(
      "no_transform",
      "<img data-srcset=\"a.jpg 1x\" data-pagespeed-no-transform>");
}

TEST_F(CacheExtenderTest, DataSrcSetSwitchedOff) {
  options()->set_rewrite_data_srcset(false);
  InitTest(100);
  InitResource("a.jpg", kContentTypeJpeg, kImageData, 100);
  ValidateNoChanges("data-srcset", "<img data-srcset=\"a.jpg 1x\">");
}

TEST_F(CacheExtenderTest, VaryOrigin) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();

  GoogleString url = AbsolutifyUrl("a.css");
  ResponseHeaders response_headers;
  DefaultResponseHeaders(kContentTypeCss, 100 /* ttl */, &response_headers);
  response_headers.Add("Vary", "Origin");
  SetFetchResponse(url, response_headers, "css file");

  GoogleString cache_extended_css = Encode("", kFilterId, "0", "a.css", "css");
  ValidateExpected("vary origin", absl::StrFormat(kCssFormat, "a.css"),
                   absl::StrFormat(kCssFormat, cache_extended_css.c_str()));
}

TEST_F(CacheExtenderTest, RenderCsp) {
  InitTest(kShortTtlSec);
  EnableDebug();

  InitResource("a.jpg", kContentTypeJpeg, kImageData, kShortTtlSec);
  InitResource("b.js", kContentTypeJavascript, kJsData, kShortTtlSec);
  InitResource("c.css", kContentTypeCss, "* {display:   block; }",
               kShortTtlSec);

  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src *; script-src */b.js; style-src */c.css;\">";

  // First rewrite w/o CSP, everything is expanded.
  ValidateExpected("no_csp",
                   "<img src=a.jpg><script src=b.js></script>"
                   "<link rel=stylesheet href=c.css>",
                   "<img src=a.jpg.pagespeed.ce.0.jpg>"
                   "<script src=b.js.pagespeed.ce.0.js></script>"
                   "<link rel=stylesheet href=c.css.pagespeed.ce.0.css>");

  // Now with CSP, script and style are blocked by it at render time
  ValidateExpected(
      "render_csp",
      StrCat(kCsp,
             "<img src=a.jpg><script src=b.js></script>"
             "<link rel=stylesheet href=c.css>"),
      StrCat(kCsp,
             "<img src=a.jpg.pagespeed.ce.0.jpg>"
             "<script src=b.js></script>"
             "<!--PageSpeed output (by CacheExtender) not permitted by Content "
             "Security Policy-->"
             "<link rel=stylesheet href=c.css>"
             "<!--PageSpeed output (by CacheExtender) not permitted by Content "
             "Security Policy"
             "-->"));
}

// A <base> inside a <template> does not set the page's base URL; browsers
// ignore it. A relative image after it is the page's own: only the page's
// host serves b.jpg here, so it is extended only when resolved against it.
TEST_F(CacheExtenderTest, TemplateBaseDoesNotRedirectAnImage) {
  InitTest(kShortTtlSec);
  SetFetchResponse404("http://other.example.org/b.jpg");
  const char kTemplateBase[] =
      "<template><base href=\"http://other.example.org/\"></template>";
  ValidateExpected("template_base_image",
                   StrCat(kTemplateBase, "<img src=\"b.jpg\">"),
                   StrCat(kTemplateBase, "<img src=\"",
                          Encode("", kFilterId, "0", "b.jpg", "jpg"), "\">"));
}

}  // namespace

}  // namespace net_instaweb

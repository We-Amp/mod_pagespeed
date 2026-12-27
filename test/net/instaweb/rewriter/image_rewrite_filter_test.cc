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

#include "net/instaweb/rewriter/public/image_rewrite_filter.h"

#include <cstdint>
#include <cstring>
#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/logging_proto.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/wait_url_async_fetcher.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/css_filter.h"
#include "net/instaweb/rewriter/public/dom_stats_filter.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/image.h"
#include "net/instaweb/rewriter/public/image_data_lookup.h"
#include "net/instaweb/rewriter/public/image_url_encoder.h"
#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/resource_tag_scanner.h"
#include "net/instaweb/rewriter/public/rewrite_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/work_bound_expensive_operation_controller.h"
#include "net/instaweb/rewriter/rendered_image.pb.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/md5_hasher.h"  // for MD5Hasher
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"  // for Timer, etc
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/html/empty_html_filter.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_parse.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/data_url.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/kernel/image/avif_optimizer.h"
#include "pagespeed/kernel/image/image_util.h"
#include "pagespeed/kernel/image/read_image.h"
#include "pagespeed/opt/logging/enums.pb.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/http/log_record_test_helper.h"
#include "test/net/instaweb/http/mock_callback.h"
#include "test/net/instaweb/rewriter/image_testing_peer.h"
#include "test/net/instaweb/rewriter/mock_critical_images_finder.h"
#include "test/net/instaweb/rewriter/image_test_base.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"
#include "test/pagespeed/kernel/image/test_utils.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

using net_instaweb::ImageRewriteFilter;
using pagespeed::image_compression::kMessagePatternPixelFormat;
using pagespeed::image_compression::kMessagePatternStats;
using pagespeed::image_compression::kMessagePatternWritingToWebp;
using ::testing::HasSubstr;

namespace {

// Filenames of resource files.
const char kAnimationGifFile[] = "PageSpeedAnimationSmall.gif";
const char kBikePngFile[] = "BikeCrashIcn.png";  // photo; no alpha
const char kChromium24[] = "chromium-24.webp";
const char kChefGifFile[] = "IronChef2.gif";  // photo; no alpha
const char kCradleAnimation[] = "CradleAnimation.gif";
const char kCuppaPngFile[] = "Cuppa.png";    // graphic; no alpha
const char kCuppaOPngFile[] = "CuppaO.png";  // graphic; no alpha; no opt
const char kCuppaTPngFile[] = "CuppaT.png";  // graphic; alpha; no opt
const char kEmptyScreenGifFile[] = "red_empty_screen.gif";  // Empty screen
const char kLargePngFile[] = "Large.png";    // blank image; gray scale
const char kPuzzleJpgFile[] = "Puzzle.jpg";  // photo; no alpha
const char kPuzzleUrl[] = "http://rewrite_image.test/Puzzle.jpg";
const char kRedbrushAlphaPngFile[] = "RedbrushAlpha-0.5.png";  // photo; alpha
const char kSmallDataFile[] = "small-data.png";                // not an image
const char k1x1GifFile[] = "o.gif";  // unoptimizable gif
const char kResolutionLimitPngFile[] = "ResolutionLimit.png";
const char kResolutionLimitJpegFile[] = "ResolutionLimit.jpg";

// Both ResolutionLimit.png and ResolutionLimit.jpg have 4096 x 2048 pixels.
// We assume that each pixel has 4 bytes when we check whether the images are
// within the limit, so
//   width * height * pixel_depth = 4096 x 2048 x 4 = 33554432 =
//       kResolutionLimitBytes.
// 33554432 is also the default resolution limit (in bytes) in mod_pagespeed.
const int kResolutionLimitBytes = 33554432;

const char kChefDims[] = " width=\"192\" height=\"256\"";

// Size of a 1x1 image.
const char kPixelDims[] = " width='1' height='1'";

// If the expected value of a size is set to -1, this size will be ignored in
// the test.
const int kIgnoreSize = -1;

// Message to ignore.
const char kMessagePatternFailedToEncodeWebp[] = "*Could not encode webp data*";
const char kMessagePatternRecompressing[] = "*Recompressing image*";
const char kMessagePatternResizedImage[] = "*Resized image*";
const char kMessagePatternShrinkingImage[] = "*Shrinking image*";
const char kMessagePatternWebpTimeOut[] = "*WebP conversion timed out*";

// A callback for HTTP cache that stores body and string representation
// of headers into given strings.
class HTTPCacheStringCallback : public OptionsAwareHTTPCacheCallback {
 public:
  HTTPCacheStringCallback(const RewriteOptions* options,
                          const RequestContextPtr& request_ctx,
                          GoogleString* body_out, GoogleString* headers_out)
      : OptionsAwareHTTPCacheCallback(options, request_ctx),
        body_out_(body_out),
        headers_out_(headers_out),
        found_(false) {}

  ~HTTPCacheStringCallback() override {}

  void Done(HTTPCache::FindResult find_result) override {
    StringPiece contents;
    if ((find_result.status == HTTPCache::kFound) &&
        http_value()->ExtractContents(&contents)) {
      found_ = true;
      contents.CopyToString(body_out_);
      *headers_out_ = response_headers()->ToString();
    }
  }

  void ExpectFound() { EXPECT_TRUE(found_); }

 private:
  GoogleString* body_out_;
  GoogleString* headers_out_;
  bool found_;
  HTTPCacheStringCallback(const HTTPCacheStringCallback&) = delete;
  HTTPCacheStringCallback& operator=(const HTTPCacheStringCallback&) = delete;
};

}  // namespace

// TODO(huibao): Move CopyOnWriteLogRecord and TestRequestContext to a shared
// file.

// RequestContext that overrides NewSubordinateLogRecord to return a
// CopyOnWriteLogRecord that copies to a logging_info given at construction
// time.
class TestRequestContext : public RequestContext {
 public:
  TestRequestContext(LoggingInfo* logging_info, AbstractMutex* mutex)
      : RequestContext(kDefaultHttpOptionsForTests, mutex, nullptr),
        logging_info_copy_(logging_info) {}

  AbstractLogRecord* NewSubordinateLogRecord(
      AbstractMutex* logging_mutex) override {
    return new CopyOnWriteLogRecord(logging_mutex, logging_info_copy_);
  }

 private:
  LoggingInfo* logging_info_copy_;

  TestRequestContext(const TestRequestContext&) = delete;
  TestRequestContext& operator=(const TestRequestContext&) = delete;
};
using TestRequestContextPtr = RefCountedPtr<TestRequestContext>;

class ImageRewriteTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    PropertyCache* pcache = page_property_cache();
    server_context_->set_enable_property_cache(true);
    const PropertyCache::Cohort* cohort =
        SetupCohort(pcache, RewriteDriver::kDomCohort);
    server_context()->set_dom_cohort(cohort);
    RewriteTestBase::SetUp();
    MockPropertyPage* page = NewMockPage(kTestDomain);
    pcache->set_enabled(true);
    rewrite_driver()->set_property_page(page);
    pcache->Read(page);

    // Ignore trivial message.
    MockMessageHandler* handler = message_handler();
    handler->AddPatternToSkipPrinting(kMessagePatternFailedToEncodeWebp);
    handler->AddPatternToSkipPrinting(kMessagePatternPixelFormat);
    handler->AddPatternToSkipPrinting(kMessagePatternRecompressing);
    handler->AddPatternToSkipPrinting(kMessagePatternResizedImage);
    handler->AddPatternToSkipPrinting(kMessagePatternShrinkingImage);
    handler->AddPatternToSkipPrinting(kMessagePatternStats);
    handler->AddPatternToSkipPrinting(kMessagePatternWebpTimeOut);
    handler->AddPatternToSkipPrinting(kMessagePatternWritingToWebp);
  }

  void RewriteImageFromHtml(const GoogleString& tag_string,
                            const ContentType& content_type,
                            GoogleString* img_src) {
    options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
    AddRecompressImageFilters();
    options()->set_image_inline_max_bytes(2000);
    rewrite_driver()->AddFilters();

    // URLs and content for HTML document and resources.
    const GoogleUrl domain(EncodeWithBase("http://rewrite_image.test/",
                                          "http://rewrite_image.test/", "x",
                                          "0", "x", "x"));
    static const char kHtmlUrl[] =
        "http://rewrite_image.test/RewriteImage.html";

    const GoogleString kImageHtml =
        StrCat("<head/><body><", tag_string, " src=\"Puzzle.jpg\"/></body>");

    ParseUrl(kHtmlUrl, kImageHtml);
    StringVector img_srcs;
    CollectImgSrcs("RewriteImage/collect_sources", output_buffer_, &img_srcs);
    // output_buffer_ should have exactly one image file (Puzzle.jpg).
    EXPECT_EQ(1UL, img_srcs.size());
    const GoogleUrl img_gurl(html_gurl(), img_srcs[0]);
    EXPECT_TRUE(img_gurl.IsWebValid());
    EXPECT_EQ(domain.AllExceptLeaf(), img_gurl.AllExceptLeaf());
    EXPECT_TRUE(
        img_gurl.LeafSansQuery().ends_with(content_type.file_extension()));
    *img_src = img_srcs[0];
  }

  // Simple image rewrite test to check resource fetching functionality.
  void RewriteImage(const GoogleString& tag_string,
                    const ContentType& content_type) {
    static const char kCacheFragment[] = "a-cache-fragment";
    options()->set_cache_fragment(kCacheFragment);

    // Store image contents into fetcher.
    AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);

    // Capture normal headers for comparison. We need to do it now
    // since the clock -after- rewrite is non-deterministic, but it must be
    // at the initial value at the time of the rewrite. This first
    // comparison is against the raw STORED cache entry, which does not
    // carry the serving-time 'public, immutable' upgrade.
    GoogleString expect_headers;
    AppendDefaultHeadersWithCanonical(content_type, kPuzzleUrl, &expect_headers,
                                      false /* served */);

    GoogleString src_string;

    Histogram* rewrite_latency_ok = statistics()->GetHistogram(
        ImageRewriteFilter::kImageRewriteLatencyOkMs);
    Histogram* rewrite_latency_failed = statistics()->GetHistogram(
        ImageRewriteFilter::kImageRewriteLatencyFailedMs);
    rewrite_latency_ok->Clear();
    rewrite_latency_failed->Clear();

    RewriteImageFromHtml(tag_string, content_type, &src_string);

    EXPECT_EQ(1, rewrite_latency_ok->Count());
    EXPECT_EQ(0, rewrite_latency_failed->Count());

    const GoogleString expected_output =
        StrCat("<head/><body><", tag_string, " src=\"", src_string,
               "\" width=\"1023\" height=\"766\"/></body>");
    EXPECT_EQ(AddHtmlBody(expected_output), output_buffer_);

    GoogleUrl img_gurl(html_gurl(), src_string);

    // Fetch the version we just put into the cache, so we can
    // make sure we produce it consistently.
    GoogleString rewritten_image;
    GoogleString rewritten_headers;
    HTTPCacheStringCallback cache_callback(
        options(), rewrite_driver()->request_context(), &rewritten_image,
        &rewritten_headers);
    http_cache()->Find(img_gurl.Spec().as_string(), kCacheFragment,
                       message_handler(), &cache_callback);
    cache_callback.ExpectFound();

    // Make sure the headers produced make sense.
    EXPECT_STREQ(expect_headers, rewritten_headers);

    // Also fetch the resource to ensure it can be created dynamically
    ExpectStringAsyncFetch expect_callback(true, CreateRequestContext());
    lru_cache()->Clear();

    // New time --- new timestamp. This comparison is against a SERVED
    // response, which carries the serving-time 'public, immutable' upgrade.
    expect_headers.clear();
    AppendDefaultHeadersWithCanonical(content_type, kPuzzleUrl, &expect_headers,
                                      true /* served */);

    EXPECT_TRUE(
        rewrite_driver()->FetchResource(img_gurl.Spec(), &expect_callback));
    rewrite_driver()->WaitForCompletion();
    EXPECT_EQ(HttpStatus::kOK,
              expect_callback.response_headers()->status_code())
        << "Looking for " << src_string;
    EXPECT_STREQ(rewritten_image, expect_callback.buffer());
    EXPECT_STREQ(expect_headers,
                 expect_callback.response_headers()->ToString());
    // Try to fetch from an independent server.
    ServeResourceFromManyContextsWithUA(img_gurl.Spec().as_string(),
                                        rewritten_image,
                                        rewrite_driver()->user_agent());

    // Check that filter application was logged.
    EXPECT_STREQ("ic", AppliedRewriterStringFromLog());
  }

  void TestInlining(bool convert_to_webp, const char* user_agent,
                    const StringPiece& file_name, const ContentType& input_type,
                    const ContentType& output_type, bool expect_inline) {
    ClearRewriteDriver();

    SetCurrentUserAgent(user_agent);
    if (convert_to_webp) {
      options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
      options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
      AddRequestAttribute(HttpAttributes::kAccept, "image/webp");
    }
    SetDriverRequestHeaders();

    options()->set_image_inline_max_bytes(1000000);
    options()->EnableFilter(RewriteOptions::kInlineImages);
    options()->EnableFilter(RewriteOptions::kConvertGifToPng);
    options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
    options()->EnableFilter(RewriteOptions::kRecompressJpeg);
    options()->EnableFilter(RewriteOptions::kRecompressPng);
    rewrite_driver()->AddFilters();

    TestSingleRewrite(file_name, input_type, output_type, "", "",
                      true /*expect_rewritten*/, expect_inline);
  }

  void SetupIproTests() {
    EXPECT_TRUE(options()->EnableFiltersByCommaSeparatedList(
        "recompress_images,convert_to_webp_lossless,convert_to_webp_animated,"
        "convert_png_to_jpeg,in_place_optimize_for_browser",
        message_handler()));

    GoogleString puzzleUrl = StrCat(kTestDomain, kPuzzleJpgFile);
    GoogleString bikeUrl = StrCat(kTestDomain, kBikePngFile);
    GoogleString cuppaUrl = StrCat(kTestDomain, kCuppaPngFile);
    GoogleString animationUrl = StrCat(kTestDomain, kAnimationGifFile);
    AddFileToMockFetcher(puzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
    AddFileToMockFetcher(bikeUrl, kBikePngFile, kContentTypePng, 100);
    AddFileToMockFetcher(cuppaUrl, kCuppaPngFile, kContentTypePng, 100);
    AddFileToMockFetcher(animationUrl, kAnimationGifFile, kContentTypeGif, 100);

    UseMd5Hasher();
    options()->set_image_preserve_urls(true);
    options()->set_in_place_rewriting_enabled(true);
    options()->set_in_place_wait_for_optimized(true);
    options()->set_image_recompress_quality(90);
    options()->set_image_jpeg_recompress_quality(75);
    options()->set_image_jpeg_recompress_quality_for_small_screens(55);
    options()->set_image_jpeg_quality_for_save_data(35);
    options()->set_image_webp_recompress_quality(70);
    options()->set_image_webp_recompress_quality_for_small_screens(50);
    options()->set_image_webp_quality_for_save_data(30);
  }

  // Helper class to collect image srcs.
  class ImageCollector : public EmptyHtmlFilter {
   public:
    ImageCollector(HtmlParse* html_parse, StringVector* img_srcs)
        : img_srcs_(img_srcs) {}

    void StartElement(HtmlElement* element) override {
      resource_tag_scanner::UrlCategoryVector attributes;
      NullThreadSystem thread_system;
      RewriteOptions options(&thread_system);
      resource_tag_scanner::ScanElement(element, &options, &attributes);
      for (auto& attribute : attributes) {
        if (attribute.category == semantic_type::kImage) {
          img_srcs_->push_back(attribute.url->DecodedValueOrNull());
        }
      }
    }

    const char* Name() const override { return "ImageCollector"; }

   private:
    StringVector* img_srcs_;

    ImageCollector(const ImageCollector&) = delete;
    ImageCollector& operator=(const ImageCollector&) = delete;
  };

  // Fills `img_srcs` with the urls in img src attributes in `html`
  void CollectImgSrcs(const StringPiece& id, const StringPiece& html,
                      StringVector* img_srcs) {
    HtmlParse html_parse(&message_handler_);
    ImageCollector collector(&html_parse, img_srcs);
    html_parse.AddFilter(&collector);
    GoogleString dummy_url = StrCat("http://collect.css.links/", id, ".html");
    html_parse.StartParse(dummy_url);
    html_parse.ParseText(html.data(), html.size());
    html_parse.FinishParse();
  }

  // Rewrites a page holding one <img src="leaf"> served from `file` for the
  // current client and returns the absolute URL in the rewritten src.
  GoogleString RewriteOneImagePage(StringPiece leaf, StringPiece file,
                                   const ContentType& type) {
    AddFileToMockFetcher(StrCat(kTestDomain, leaf), file, type, 100);
    rewrite_driver()->AddFilters();
    ParseUrl(StrCat(kTestDomain, "one_image.html"),
             StrCat("<head/><body><img src=\"", leaf, "\"/></body>"));
    StringVector srcs;
    CollectImgSrcs("one_image", output_buffer_, &srcs);
    EXPECT_EQ(1UL, srcs.size());
    if (srcs.empty()) {
      return "";
    }
    return GoogleUrl(html_gurl(), srcs[0]).Spec().as_string();
  }

  void DataUrlResource() {
    static const char* kCuppaData =
        "data:image/png;base64,"
        "iVBORw0KGgoAAAANSUhEUgAAAEEAAABGCAAAAAC2maYhAAAC00lEQVQY0+3PTUhUYR"
        "QG4HdmMhUaC6FaKSqEZS2MsEJEsaKSwMKgot2QkkKFUFBYWgSpGIhSZH+0yAgLDQ3p"
        "ByoLRS2DjCjEfm0MzQhK08wZ5/Sde12kc8f5DrXLs3lfPs55uBf0t4MZ4X8QLjeY2X"
        "C80cieUq9M6MB6I7tDcMgoRWgVCb5VyDLKFuCK8RCHMpFwEzjA+coGdHJ5COwRCSnA"
        "Jc4cwOnlshs4KhFeA+jib48A1hovK4A6iXADiOB8oyQXF28Y0CIRKgDHsMoeJaTyw6"
        "gDOC0RGtXlPS5RQOgAlwQgWSK4lZDDZacqxVyOqNIpECgSiBxTeVsdRo/z/9iBXImw"
        "TV3eUemLU6WRXzYCziGB0KAOs7kUqLKZS40qVwVCr9qP4vJElblc3KocFAi+cMD2U5"
        "VBdYhPqgyp3CcQKEYdDHCZDYT/mviYa5JvCANiubxTh2u4XAAcfQLhgzrM51KjSjmX"
        "FGAvCYRTQGgvlwwggX/iGbDwm0RIAwo439tga+biAqpJIHy2I36Uyxkgl7MnBJkkEV"
        "4AtUbJQvwP86/m94uE71juM8piPDayDOdJJNDKFjMzNpl5fcmYUPBMZIfbzBE3CQXB"
        "TBIuHtaYwo5phHToTMk0QqaWUNxUUXrui7XggvZEFI9YCfu1AQeQbiWc0LrOe9D11Z"
        "cNtFsIVVpCG696YrHVQqjVAezDxm4hEi2ElzpCvLl7EkkWwliIhrDD3K1EsoVASzWE"
        "UnM1DbushO0aQpux2Qw8shJKggPzvLzYl4BYn5XQHVzI4r2Pi4CzZCVQUlChimi0cg"
        "GQR9ZCRVDhbl1RtIoNngBC/yzozLJqLwUQqCjotTPR1fTnxVTBs3ra89T6/ikHfgK9"
        "dQa+t1eS//gJVB8WUCgnLYHaYwIAeaQp0GC25S8cG9cWiOrm+AHrnhMJBLplmwLkE8"
        "kEenp/8oyIBf2ZEWaEfyv8BsICdAZ/XeTCAAAAAElFTkSuQmCC";
    GoogleString cuppa_string(kCuppaData);
    ResourcePtr cuppa_resource(
        rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
            cuppa_string));
    ASSERT_TRUE(cuppa_resource.get() != nullptr);
    EXPECT_TRUE(ReadIfCached(cuppa_resource));
    GoogleString cuppa_contents;
    cuppa_resource->ExtractUncompressedContents().CopyToString(&cuppa_contents);
    // Now make sure axing the original cuppa_string doesn't affect the
    // internals of the cuppa_resource.
    ResourcePtr other_resource(
        rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
            cuppa_string));
    ASSERT_TRUE(other_resource.get() != nullptr);
    cuppa_string.clear();
    EXPECT_TRUE(ReadIfCached(other_resource));
    GoogleString other_contents;
    cuppa_resource->ExtractUncompressedContents().CopyToString(&other_contents);
    ASSERT_EQ(cuppa_contents, other_contents);
  }

  // Helper to test for how we handle trailing junk in URLs
  void TestCorruptUrl(StringPiece junk, bool append_junk) {
    const char kHtml[] =
        "<img src=\"a.jpg\"><img src=\"b.png\"><img src=\"c.gif\">";
    AddFileToMockFetcher(StrCat(kTestDomain, "a.jpg"), kPuzzleJpgFile,
                         kContentTypeJpeg, 100);

    AddFileToMockFetcher(StrCat(kTestDomain, "b.png"), kBikePngFile,
                         kContentTypePng, 100);

    AddFileToMockFetcher(StrCat(kTestDomain, "c.gif"), kChefGifFile,
                         kContentTypeGif, 100);

    options()->EnableFilter(RewriteOptions::kConvertGifToPng);
    options()->EnableFilter(RewriteOptions::kRecompressPng);
    options()->EnableFilter(RewriteOptions::kRecompressJpeg);
    rewrite_driver()->AddFilters();

    StringVector img_srcs;
    ImageCollector image_collect(rewrite_driver(), &img_srcs);
    rewrite_driver()->AddFilter(&image_collect);

    ParseUrl(kTestDomain, kHtml);
    ASSERT_EQ(3, img_srcs.size());
    GoogleString normal_output = output_buffer_;
    GoogleString url1 = img_srcs[0];
    GoogleString url2 = img_srcs[1];
    GoogleString url3 = img_srcs[2];

    GoogleUrl gurl1(html_gurl(), url1);
    GoogleUrl gurl2(html_gurl(), url2);
    GoogleUrl gurl3(html_gurl(), url3);

    // Fetch messed up versions. Currently image rewriter doesn't actually
    // fetch them.
    GoogleString out;
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(gurl1.Spec(), append_junk, ".jpg", junk), &out));
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(gurl2.Spec(), append_junk, ".png", junk), &out));
    // This actually has .png in the output since we convert gif -> png.
    EXPECT_TRUE(FetchResourceUrl(
        ChangeSuffix(gurl3.Spec(), append_junk, ".png", junk), &out));

    // Now run through again to make sure we didn't cache the messed up URL
    img_srcs.clear();
    ParseUrl(kTestDomain, kHtml);
    EXPECT_EQ(normal_output, output_buffer_);
    ASSERT_EQ(3, img_srcs.size());
    EXPECT_EQ(url1, img_srcs[0]);
    EXPECT_EQ(url2, img_srcs[1]);
    EXPECT_EQ(url3, img_srcs[2]);
  }

  // Fetch a simple document referring to an image with filename "name" on a
  // mock domain.  Check that final dimensions are as expected, that rewriting
  // occurred as expected, and that inlining occurred if that was anticipated.
  // Assumes rewrite_driver has already been appropriately configured for the
  // image rewrites under test.
  void TestSingleRewrite(const StringPiece& name, const ContentType& input_type,
                         const ContentType& output_type,
                         const char* initial_attributes,
                         const char* final_attributes, bool expect_rewritten,
                         bool expect_inline) {
    GoogleString initial_url = StrCat(kTestDomain, name);
    TestSingleRewriteWithoutAbs(initial_url, name, input_type, output_type,
                                initial_attributes, final_attributes,
                                expect_rewritten, expect_inline);
  }

  void TestSingleRewriteWithoutAbs(const GoogleString& initial_url,
                                   const StringPiece& name,
                                   const ContentType& input_type,
                                   const ContentType& output_type,
                                   const char* initial_attributes,
                                   const char* final_attributes,
                                   bool expect_rewritten, bool expect_inline) {
    GoogleString page_url = StrCat(kTestDomain, "test.html");
    AddFileToMockFetcher(initial_url, name, input_type, 100);

    const char html_boilerplate[] = "<img src='%s'%s>";
    GoogleString html_input = absl::StrFormat(
        html_boilerplate, initial_url.c_str(), initial_attributes);

    ParseUrl(page_url, html_input);

    // Check for single image file in the rewritten page.
    StringVector image_urls;
    CollectImgSrcs(initial_url, output_buffer_, &image_urls);
    EXPECT_EQ(1, image_urls.size());
    const GoogleString& rewritten_url = image_urls[0];
    const GoogleUrl rewritten_gurl(rewritten_url);
    EXPECT_TRUE(rewritten_gurl.IsWebOrDataValid()) << rewritten_url;

    if (expect_inline) {
      EXPECT_TRUE(rewritten_gurl.SchemeIs("data"))
          << rewritten_gurl.spec_c_str();
      GoogleString expected_start =
          StrCat("data:", output_type.mime_type(), ";base64,");
      EXPECT_TRUE(rewritten_gurl.Spec().starts_with(expected_start))
          << "expected " << expected_start << " got " << rewritten_url;
    } else if (expect_rewritten) {
      EXPECT_NE(initial_url, rewritten_url);
      EXPECT_TRUE(rewritten_gurl.LeafSansQuery().ends_with(
          output_type.file_extension()))
          << "expected end " << output_type.file_extension() << " got "
          << rewritten_gurl.LeafSansQuery();
    } else {
      EXPECT_EQ(initial_url, rewritten_url);
      EXPECT_TRUE(rewritten_gurl.LeafSansQuery().ends_with(
          output_type.file_extension()))
          << "expected end " << output_type.file_extension() << " got "
          << rewritten_gurl.LeafSansQuery();
    }

    GoogleString html_expected_output = absl::StrFormat(
        html_boilerplate, rewritten_url.c_str(), final_attributes);
    EXPECT_EQ(AddHtmlBody(html_expected_output), output_buffer_);
  }

  // Returns the property cache value for kInlinableImageUrlsPropertyName,
  // or nullptr if it is not present.
  const PropertyValue* FetchInlinablePropertyCacheValue() {
    PropertyCache* pcache = page_property_cache();
    if (pcache == nullptr) {
      return nullptr;
    }
    const PropertyCache::Cohort* cohort =
        pcache->GetCohort(RewriteDriver::kDomCohort);
    if (cohort == nullptr) {
      return nullptr;
    }
    PropertyPage* property_page = rewrite_driver()->property_page();
    if (property_page == nullptr) {
      return nullptr;
    }
    return property_page->GetProperty(
        cohort, ImageRewriteFilter::kInlinableImageUrlsPropertyName);
  }

  // Rewrites "<img src=FILE ATTRIBUTES>" and returns the src it ends up with.
  // When the src was rewritten to a .pagespeed. URL, also checks that the
  // bytes the HTML rewrite stored for that URL and the bytes a fresh fetch of
  // the URL makes (with every cache cleared) are the same, and returns the
  // dimensions of the served image in *served_dims.
  GoogleString RewriteForDensity(StringPiece file, const ContentType& type,
                                 StringPiece attributes,
                                 ImageDim* served_dims) {
    const GoogleString initial_url = StrCat(kTestDomain, file);
    AddFileToMockFetcher(initial_url, file, type, 100);
    ParseUrl(StrCat(kTestDomain, "density.html"),
             StrCat("<img src='", initial_url, "'", attributes, ">"));
    StringVector image_urls;
    CollectImgSrcs(initial_url, output_buffer_, &image_urls);
    EXPECT_EQ(1, image_urls.size());
    if (image_urls.size() != 1) {
      return "";
    }
    const GoogleString src = image_urls[0];
    served_dims->Clear();
    if (src == initial_url || StringPiece(src).starts_with("data:")) {
      return src;
    }
    GoogleString from_html;
    EXPECT_TRUE(FetchResourceUrl(src, &from_html)) << src;
    lru_cache()->Clear();
    GoogleString from_fetch;
    EXPECT_TRUE(FetchResourceUrl(src, &from_fetch)) << src;
    EXPECT_TRUE(from_html == from_fetch)
        << "HTML-path and fetch-path bytes differ for " << src;
    std::unique_ptr<Image> image(
        NewImage(from_fetch, src, server_context_->filename_prefix(),
                 new Image::CompressionOptions(), timer(), &message_handler_));
    image->Dimensions(served_dims);
    return src;
  }

  // Test dimensions of an optimized image by fetching it.
  void TestDimensionRounding(StringPiece leaf, int expected_width,
                             int expected_height) {
    GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
    GoogleString fetch_url = StrCat(kTestDomain, leaf);
    AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
    // Set up resizing
    options()->EnableFilter(RewriteOptions::kResizeImages);
    rewrite_driver()->AddFilters();
    // Perform resource fetch
    ExpectStringAsyncFetch expect_callback(true, CreateRequestContext());
    EXPECT_TRUE(rewrite_driver()->FetchResource(fetch_url, &expect_callback));
    rewrite_driver()->WaitForCompletion();
    EXPECT_EQ(HttpStatus::kOK,
              expect_callback.response_headers()->status_code())
        << "Looking for " << fetch_url;
    // Look up dimensions of resulting image
    std::unique_ptr<Image> image(NewImage(
        expect_callback.buffer(), fetch_url, server_context_->filename_prefix(),
        new Image::CompressionOptions(), timer(), &message_handler_));
    ImageDim image_dim;
    image->Dimensions(&image_dim);
    EXPECT_EQ(expected_width, image_dim.width());
    EXPECT_EQ(expected_height, image_dim.height());
  }

  void TestTranscodeAndOptimizePng(bool expect_rewritten,
                                   const char* width_height_tags,
                                   const ContentType& expected_type) {
    // Make sure we convert png to jpeg if we requested that.
    // We lower compression quality to ensure the jpeg is smaller.
    options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
    options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
    options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
    options()->set_image_jpeg_recompress_quality(85);
    rewrite_driver()->AddFilters();
    TestSingleRewrite(kBikePngFile, kContentTypePng, expected_type, "",
                      width_height_tags, expect_rewritten, false);
  }

  void TestConversionVariables(
      int gif_webp_timeout, int gif_webp_success, int gif_webp_failure,

      int png_webp_timeout, int png_webp_success, int png_webp_failure,

      int jpeg_webp_timeout, int jpeg_webp_success, int jpeg_webp_failure,

      int gif_webp_animated_timeout, int gif_webp_animated_success,
      int gif_webp_animated_failure,

      bool is_opaque) {
    EXPECT_EQ(gif_webp_timeout,
              statistics()
                  ->GetVariable(ImageRewriteFilter::kImageWebpFromGifTimeouts)
                  ->Get());
    EXPECT_EQ(gif_webp_success,
              statistics()
                  ->GetHistogram(ImageRewriteFilter::kImageWebpFromGifSuccessMs)
                  ->Count());
    EXPECT_EQ(gif_webp_failure,
              statistics()
                  ->GetHistogram(ImageRewriteFilter::kImageWebpFromGifFailureMs)
                  ->Count());

    EXPECT_EQ(png_webp_timeout,
              statistics()
                  ->GetVariable(ImageRewriteFilter::kImageWebpFromPngTimeouts)
                  ->Get());
    EXPECT_EQ(png_webp_success,
              statistics()
                  ->GetHistogram(ImageRewriteFilter::kImageWebpFromPngSuccessMs)
                  ->Count());
    EXPECT_EQ(png_webp_failure,
              statistics()
                  ->GetHistogram(ImageRewriteFilter::kImageWebpFromPngFailureMs)
                  ->Count());

    EXPECT_EQ(jpeg_webp_timeout,
              statistics()
                  ->GetVariable(ImageRewriteFilter::kImageWebpFromJpegTimeouts)
                  ->Get());
    EXPECT_EQ(
        jpeg_webp_success,
        statistics()
            ->GetHistogram(ImageRewriteFilter::kImageWebpFromJpegSuccessMs)
            ->Count());
    EXPECT_EQ(
        jpeg_webp_failure,
        statistics()
            ->GetHistogram(ImageRewriteFilter::kImageWebpFromJpegFailureMs)
            ->Count());

    EXPECT_EQ(
        gif_webp_animated_timeout,
        statistics()
            ->GetVariable(ImageRewriteFilter::kImageWebpFromGifAnimatedTimeouts)
            ->Get());
    EXPECT_EQ(gif_webp_animated_success,
              statistics()
                  ->GetHistogram(
                      ImageRewriteFilter::kImageWebpFromGifAnimatedSuccessMs)
                  ->Count());
    EXPECT_EQ(gif_webp_animated_failure,
              statistics()
                  ->GetHistogram(
                      ImageRewriteFilter::kImageWebpFromGifAnimatedFailureMs)
                  ->Count());

    int total_timeout = gif_webp_timeout + png_webp_timeout +
                        jpeg_webp_timeout + gif_webp_animated_timeout;
    int total_success = gif_webp_success + png_webp_success +
                        jpeg_webp_success + gif_webp_animated_success;
    int total_failure = gif_webp_failure + png_webp_failure +
                        jpeg_webp_failure + gif_webp_animated_failure;

    EXPECT_EQ(
        total_timeout,
        statistics()
            ->GetVariable(is_opaque
                              ? ImageRewriteFilter::kImageWebpOpaqueTimeouts
                              : ImageRewriteFilter::kImageWebpWithAlphaTimeouts)
            ->Get());
    EXPECT_EQ(
        total_success,
        statistics()
            ->GetHistogram(
                is_opaque ? ImageRewriteFilter::kImageWebpOpaqueSuccessMs
                          : ImageRewriteFilter::kImageWebpWithAlphaSuccessMs)
            ->Count());
    EXPECT_EQ(
        total_failure,
        statistics()
            ->GetHistogram(
                is_opaque ? ImageRewriteFilter::kImageWebpOpaqueFailureMs
                          : ImageRewriteFilter::kImageWebpWithAlphaFailureMs)
            ->Count());
  }

  // Verify log for background image rewriting. To skip url, pass in an empty
  // string. To skip original_size or optimized_size,  pass in kIgnoreSize.
  void TestBackgroundRewritingLog(int rewrite_info_size, int rewrite_info_index,
                                  RewriterApplication::Status status,
                                  const char* id, const GoogleString& url,
                                  ImageType original_type,
                                  ImageType optimized_type, int original_size,
                                  int optimized_size, bool is_recompressed,
                                  bool is_resized, int original_width,
                                  int original_height,
                                  bool is_resized_using_rendered_dimensions,
                                  int resized_width, int resized_height) {
    // Check URL.
    net_instaweb::ResourceUrlInfo* url_info =
        logging_info_.mutable_resource_url_info();
    if (!url.empty()) {
      EXPECT_LT(0, url_info->url_size());
      if (url_info->url_size() > 0) {
        EXPECT_EQ(url, url_info->url(0));
      }
    } else {
      EXPECT_EQ(0, url_info->url_size());
    }

    EXPECT_EQ(rewrite_info_size, logging_info_.rewriter_info_size());
    const RewriterInfo& rewriter_info =
        logging_info_.rewriter_info(rewrite_info_index);
    EXPECT_EQ(id, rewriter_info.id());
    EXPECT_EQ(status, rewriter_info.status());

    ASSERT_TRUE(rewriter_info.has_rewrite_resource_info());
    const RewriteResourceInfo& resource_info =
        rewriter_info.rewrite_resource_info();

    if (original_size != kIgnoreSize) {
      EXPECT_EQ(original_size, resource_info.original_size());
    }
    if (optimized_size != kIgnoreSize) {
      // Allow small differences in optimized size across platforms
      // (e.g., ARM vs x86 produce slightly different image encodings).
      EXPECT_NEAR(optimized_size, resource_info.optimized_size(), 2);
    }
    EXPECT_EQ(is_recompressed, resource_info.is_recompressed());

    ASSERT_TRUE(rewriter_info.has_image_rewrite_resource_info());
    const ImageRewriteResourceInfo& image_info =
        rewriter_info.image_rewrite_resource_info();
    EXPECT_EQ(original_type, image_info.original_image_type());
    EXPECT_EQ(optimized_type, image_info.optimized_image_type());
    EXPECT_EQ(is_resized, image_info.is_resized());
    EXPECT_EQ(original_width, image_info.original_width());
    EXPECT_EQ(original_height, image_info.original_height());
    EXPECT_EQ(is_resized_using_rendered_dimensions,
              image_info.is_resized_using_rendered_dimensions());
    EXPECT_EQ(resized_width, image_info.resized_width());
    EXPECT_EQ(resized_height, image_info.resized_height());
  }

  void TestForRenderedDimensions(MockCriticalImagesFinder* finder, int width,
                                 int height, int expected_width,
                                 int expected_height,
                                 const char* dimensions_attribute,
                                 const GoogleString& expected_rewritten_url,
                                 int num_rewrites_using_rendered_dimensions) {
    RenderedImages* rendered_images = new RenderedImages;
    RenderedImages_Image* images = rendered_images->add_image();
    images->set_src(StrCat(kTestDomain, kChefGifFile));
    if (width != 0) {
      images->set_rendered_width(width);
    }
    if (height != 0) {
      images->set_rendered_height(height);
    }

    // Original size of kChefGifFile is 192x256
    finder->set_rendered_images(rendered_images);
    TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                      dimensions_attribute, dimensions_attribute, true, false);

    // Check for single image file in the rewritten page.
    StringVector image_urls;
    CollectImgSrcs(kChefGifFile, output_buffer_, &image_urls);
    EXPECT_EQ(1, image_urls.size());
    const GoogleString& rewritten_url = image_urls[0];

    EXPECT_STREQ(rewritten_url, expected_rewritten_url);
    GoogleString output_png;
    EXPECT_TRUE(FetchResourceUrl(rewritten_url, &output_png));
    // Check if we resized to rendered dimensions.
    std::unique_ptr<Image> image(
        NewImage(output_png, rewritten_url, server_context_->filename_prefix(),
                 new Image::CompressionOptions(), timer(), &message_handler_));
    ImageDim image_dim;
    image->Dimensions(&image_dim);
    EXPECT_EQ(expected_width, image_dim.width());
    EXPECT_EQ(expected_height, image_dim.height());
    Variable* resized_using_rendered_dimensions = statistics()->GetVariable(
        ImageRewriteFilter::kImageResizedUsingRenderedDimensions);
    EXPECT_EQ(num_rewrites_using_rendered_dimensions,
              resized_using_rendered_dimensions->Get());
    resized_using_rendered_dimensions->Clear();
  }

  // Override CreateRequestContext so that we are always pointing it at
  // LoggingInfo structure that we retain across request lifetime.
  RequestContextPtr CreateRequestContext() override {
    return RequestContextPtr(new TestRequestContext(
        &logging_info_, factory()->thread_system()->NewMutex()));
  }

  // Fetches a URL for the given user-agent, returning success-status,
  // and modifying content and response if successful.  Statistics are
  // cleared on each call.
  bool FetchWebp(StringPiece url, StringPiece user_agent, GoogleString* content,
                 ResponseHeaders* response) {
    content->clear();
    response->Clear();
    ClearStats();
    if (user_agent == "webp") {
      ResetForWebp();
    } else {
      ResetUserAgent(user_agent);
    }
    return FetchResourceUrl(url, content, response);
  }

  // Like FetchWebp, but "avif" selects a BOTH-capable client (webp-lossless
  // UA plus Accept: image/avif) -- the population that mints ".avif" URLs.
  bool FetchAvif(StringPiece url, StringPiece user_agent, GoogleString* content,
                 ResponseHeaders* response) {
    content->clear();
    response->Clear();
    ClearStats();
    if (user_agent == "avif") {
      ResetForAvif();
    } else {
      ResetUserAgent(user_agent);
    }
    return FetchResourceUrl(url, content, response);
  }

  // Configures the current request as a both-capable (WebP-lossless + AVIF)
  // client: the canonical minting population for committed ".avif" URLs.
  void ResetForAvif() {
    ClearRewriteDriver();
    SetupForWebpLossless();
    AddRequestAttribute(HttpAttributes::kAccept, "image/avif");
    SetDriverRequestHeaders();
  }

  // Runs the fetch-path capability encode -- the exact
  // SetWebpAndMobileUserAgent + SetAvifCapability pair
  // ImageRewriteFilter::EncodeUserAgentIntoResourceContext runs -- against the
  // CURRENT driver state and returns the resulting context.
  ResourceContext ReconciledResourceContext() {
    ResourceContext context;
    ImageUrlEncoder::SetWebpAndMobileUserAgent(*rewrite_driver(), &context);
    ImageUrlEncoder::SetAvifCapability(*rewrite_driver(), &context);
    return context;
  }

  // The capability context the CURRENT client derives naturally (no committed
  // URL in play) -- i.e. the metadata key this client MINTS under.
  ResourceContext MintingResourceContext() {
    ResourceContext context;
    ImageUrlEncoder::SetLibWebpLevel(
        *options(), *rewrite_driver()->request_properties(), &context);
    ImageUrlEncoder::SetAvifLevel(
        *options(), *rewrite_driver()->request_properties(), &context);
    return context;
  }

  void IProFetchAndValidate(StringPiece url, StringPiece user_agent,
                            StringPiece accept, ResponseHeaders* response) {
    ClearRewriteDriver();
    if (!user_agent.empty()) {
      SetCurrentUserAgent(user_agent);
    }
    if (!accept.empty()) {
      AddRequestAttribute(HttpAttributes::kAccept, accept);
    }
    GoogleString content_ignored;
    response->Clear();
    EXPECT_TRUE(FetchResourceUrl(url, &content_ignored, response));
    const char* etag = response->Lookup1(HttpAttributes::kEtag);
    EXPECT_EQ(0, GoogleString(etag).find("W/\"PSA-aj-")) << etag;
  }

  void TestResolutionLimit(int resolution, const char* image_file,
                           const ContentType& content_type, bool try_webp,
                           bool try_resize, bool expect_rewritten) {
    SetupForWebpLossless();
    options()->set_image_resolution_limit_bytes(resolution);
    options()->set_image_jpeg_recompress_quality(85);
    options()->EnableFilter(RewriteOptions::kRecompressPng);
    options()->EnableFilter(RewriteOptions::kRecompressJpeg);

    ContentType rewritten_type = content_type;
    if (try_webp) {
      options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
      options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
      if (expect_rewritten) {
        rewritten_type = kContentTypeWebp;
      }
    }

    const char* dimension = nullptr;
    if (try_resize) {
      options()->EnableFilter(RewriteOptions::kResizeImages);
      dimension = " width=4000 height=2000";
    } else {
      dimension = "";
    }
    rewrite_driver()->AddFilters();

    TestSingleRewrite(image_file, content_type, rewritten_type, dimension,
                      dimension, expect_rewritten, false);

    Variable* image_rewrites =
        statistics()->GetVariable(ImageRewriteFilter::kImageRewrites);
    Variable* no_rewrites = statistics()->GetVariable(
        ImageRewriteFilter::kImageNoRewritesHighResolution);
    if (expect_rewritten) {
      EXPECT_EQ(1, image_rewrites->Get());
      EXPECT_EQ(0, no_rewrites->Get());
    } else {
      EXPECT_EQ(0, image_rewrites->Get());
      EXPECT_EQ(1, no_rewrites->Get());
    }
  }

  void ResetUserAgent(StringPiece user_agent) {
    ClearRewriteDriver();
    SetCurrentUserAgent(user_agent);
    SetDriverRequestHeaders();
  }

  void ResetForWebp() {
    ClearRewriteDriver();
    SetupForWebp();
    SetDriverRequestHeaders();
  }

  void MarkTooBusyToWork() {
    // Set the current # of rewrites very high, so we stop doing more
    // due to "load".
    UpDownCounter* ongoing_rewrites = statistics()->GetUpDownCounter(
        WorkBoundExpensiveOperationController::kCurrentExpensiveOperations);
    ongoing_rewrites->Set(100);
  }

  void UnMarkTooBusyToWork() {
    UpDownCounter* ongoing_rewrites = statistics()->GetUpDownCounter(
        WorkBoundExpensiveOperationController::kCurrentExpensiveOperations);
    ongoing_rewrites->Set(0);
  }

 private:
  LoggingInfo logging_info_;
};

TEST_F(ImageRewriteTest, ImgTag) { RewriteImage("img", kContentTypeJpeg); }

// An image reconstructed under a name that puts it in another directory is
// served, while pages keep using the optimized image from the input's own
// directory.
TEST_F(ImageRewriteTest, FetchFromOtherDirectoryKeepsPageUrl) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "dir/", kBikePngFile), kBikePngFile,
                       kContentTypePng, 100);
  // An optimized URL for the same input, named under another directory.
  GoogleString root_named = Encode(kTestDomain, "ic", "0", kBikePngFile, "png");
  root_named.replace(root_named.find(kBikePngFile), strlen(kBikePngFile),
                     StrCat("dir,_", kBikePngFile));
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(root_named, &content));
  EXPECT_FALSE(content.empty());

  const GoogleString page_png = Encode("dir/", "ic", "0", kBikePngFile, "png");
  ValidateExpected("other_dir", StrCat("<img src=\"dir/", kBikePngFile, "\">"),
                   StrCat("<img src=\"", page_png, "\">"));
}

// Archived reports:
//   https://github.com/apache/incubator-pagespeed-ngx/issues/1319
//   https://github.com/apache/incubator-pagespeed-ngx/issues/1686
// Optimized image URLs (.pagespeed.ic.) answered 404 and kept answering 404
// after the origin had recovered: one failed fetch of the original image was
// remembered as if the image were missing. A fetch that fails, or that the
// origin answers 5xx, is now retried after a short window, so the optimized
// URL is served again once the origin is back.
TEST_F(ImageRewriteTest, OptimizedImageRecoversAfterTheOriginFails) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  const GoogleString original = StrCat(kTestDomain, kBikePngFile);
  const GoogleString optimized =
      Encode(kTestDomain, "ic", "0", kBikePngFile, "png");
  const int64 kTransientTtlMs =
      http_cache()->failure_caching_ttl_sec(kFetchStatusTransientError) *
      Timer::kSecondMs;
  ASSERT_LT(kTransientTtlMs, options()->metadata_input_errors_cache_ttl_ms());

  for (const bool times_out : {true, false}) {
    SCOPED_TRACE(times_out ? "fetch fails" : "origin answers 503");
    lru_cache()->Clear();
    ResponseHeaders failed;
    SetDefaultLongCacheHeaders(&kContentTypePng, &failed);
    if (times_out) {
      // What the fetcher hands back when it gives up: a 404 it made up,
      // no body, and Done(false).
      failed.SetStatusAndReason(HttpStatus::kNotFound);
      SetFetchResponse(original, failed, "");
      mock_url_fetcher()->SetResponseFailure(original);
    } else {
      failed.SetStatusAndReason(HttpStatus::kUnavailable);
      SetFetchResponse(original, failed, "");
    }
    GoogleString content;
    EXPECT_FALSE(FetchResourceUrl(optimized, &content));

    // The origin recovers. Past the short window the optimized URL is
    // served, long before a genuinely missing image would be looked at
    // again.
    AddFileToMockFetcher(original, kBikePngFile, kContentTypePng, 100);
    AdvanceTimeMs(kTransientTtlMs + Timer::kSecondMs);
    content.clear();
    ResponseHeaders response;
    EXPECT_TRUE(FetchResourceUrl(optimized, &content, &response));
    EXPECT_EQ(HttpStatus::kOK, response.status_code());
    EXPECT_FALSE(content.empty());
  }
}

TEST_F(ImageRewriteTest, ImgSrcSet) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  ValidateExpected(
      "srcset", "<img src=\"a.png\" srcset=\"a.png 1x, b.png 2x\">",
      "<img src=\"xa.png.pagespeed.ic.0.png\" "
      "srcset=\"xa.png.pagespeed.ic.0.png 1x, xb.png.pagespeed.ic.0.png 2x\">");
}

TEST_F(ImageRewriteTest, ImgDataSrcSet) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  ValidateExpected("data-srcset",
                   "<img src=\"a.png\" data-srcset=\"a.png 1x, b.png 2x\">",
                   "<img src=\"xa.png.pagespeed.ic.0.png\" "
                   "data-srcset=\"xa.png.pagespeed.ic.0.png 1x, "
                   "xb.png.pagespeed.ic.0.png 2x\">");
}

TEST_F(ImageRewriteTest, ImgSrcSetWithoutSrc) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  // The size on the element is not the size of any one candidate.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();

  ValidateExpected(
      "srcset_only",
      "<img srcset=\"a.png 1x, b.png 2x\" width=10 height=10>",
      "<img srcset=\"xa.png.pagespeed.ic.0.png 1x, "
      "xb.png.pagespeed.ic.0.png 2x\" width=10 height=10>");
  ValidateNoChanges("other_element", "<div srcset=\"a.png 1x\"></div>");
  ValidateNoChanges("template", "<img srcset=\"a.png  1x,img-{w}.png 2x\">");
}

TEST_F(ImageRewriteTest, ImgSrcSetAndDataSrcSet) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  ValidateExpected("both",
                   "<img src=\"a.png\" srcset=\"a.png 1x\" "
                   "data-srcset=\"a.png 1x, b.png 2x\">",
                   "<img src=\"xa.png.pagespeed.ic.0.png\" "
                   "srcset=\"xa.png.pagespeed.ic.0.png 1x\" "
                   "data-srcset=\"xa.png.pagespeed.ic.0.png 1x, "
                   "xb.png.pagespeed.ic.0.png 2x\">");
  ValidateExpected("data_only", "<img data-srcset=\"a.png 1x, b.png 2x\">",
                   "<img data-srcset=\"xa.png.pagespeed.ic.0.png 1x, "
                   "xb.png.pagespeed.ic.0.png 2x\">");
  ValidateNoChanges("json", "<img data-srcset='{\"1x\":  \"a.png\"}'>");
}

TEST_F(ImageRewriteTest, DataSrcSetSwitchedOff) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  options()->set_rewrite_data_srcset(false);
  rewrite_driver()->AddFilters();

  ValidateExpected("both",
                   "<img src=\"a.png\" srcset=\"a.png 1x\" "
                   "data-srcset=\"a.png 1x\">",
                   "<img src=\"xa.png.pagespeed.ic.0.png\" "
                   "srcset=\"xa.png.pagespeed.ic.0.png 1x\" "
                   "data-srcset=\"a.png 1x\">");
  ValidateNoChanges("data_only", "<img data-srcset=\"a.png 1x\">");
  ValidateExpected("with_src", "<img src=\"a.png\" data-srcset=\"a.png 1x\">",
                   "<img src=\"xa.png.pagespeed.ic.0.png\" "
                   "data-srcset=\"a.png 1x\">");
}

TEST_F(ImageRewriteTest, DataSrcSetNoTransform) {
  // The image filter removes the attribute; the cache extender, which runs
  // later, has to leave the data-srcset alone too.
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();

  ValidateExpected(
      "no_transform",
      "<img data-srcset=\"a.png 1x\" data-pagespeed-no-transform>",
      "<img data-srcset=\"a.png 1x\">");
}

class PictureSourceTest : public ImageRewriteTest {
 protected:
  void SetUp() override {
    ImageRewriteTest::SetUp();
    AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
    AddFileToMockFetcher("j.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  }
  static GoogleString Picture(StringPiece source_attributes,
                              StringPiece list) {
    return StrCat("<picture><source ", source_attributes,
                  source_attributes.empty() ? "" : " ", "srcset=\"", list,
                  "\"><img alt=\"\"></picture>");
  }
};

TEST_F(PictureSourceTest, SourcesAreRewrittenInPicturesOnly) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();

  const char kOut[] = "xa.png.pagespeed.ic.0.png";
  ValidateExpected("picture",
                   Picture("media=\"(min-width: 9px)\" sizes=\"9px\" "
                           "width=9 height=9 type=\"IMAGE/PNG; q=1\"",
                           "a.png 9w"),
                   Picture("media=\"(min-width: 9px)\" sizes=\"9px\" "
                           "width=9 height=9 type=\"IMAGE/PNG; q=1\"",
                           StrCat(kOut, " 9w")));
  ValidateExpected(
      "data_srcset",
      "<picture><source srcset=\"a.png\" data-srcset=\"a.png 2x\"></picture>",
      StrCat("<picture><source srcset=\"", kOut, "\" data-srcset=\"", kOut,
             " 2x\"></picture>"));
  ValidateNoChanges("video", "<video><source srcset=\"a.png\"></video>");
  ValidateNoChanges("alone", "<source srcset=\"a.png\">");
  ValidateNoChanges("template", Picture("", "a.png  1x, i-{w}.png 2x"));
  ValidateNoChanges("svg", Picture("type=\"image/svg+xml\"", "a.png"));
  ValidateNoChanges("unknown", Picture("type=\"image/jxl\"", "a.png"));
}

TEST_F(PictureSourceTest, DeclaredTypeIsKeptForPng) {
  // This image becomes a JPEG where nothing declares its type.
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->set_image_jpeg_recompress_quality(85);
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();

  ValidateExpected("no_type", Picture("", "a.png"),
                   Picture("", "xa.png.pagespeed.ic.0.jpg"));
  ValidateNoChanges("png", Picture("type=\"image/png\"", "a.png"));
}

TEST_F(PictureSourceTest, DeclaredTypeAndWebp) {
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  rewrite_driver()->AddFilters();
  SetupForWebp();

  ValidateExpected("no_type", Picture("", "j.jpg"),
                   Picture("", "xj.jpg.pagespeed.ic.0.webp"));
  ValidateExpected("jpeg", Picture("type=\"image/jpeg\"", "j.jpg"),
                   Picture("type=\"image/jpeg\"", "xj.jpg.pagespeed.ic.0.jpg"));
  // The declared type is wrong already; a WebP makes it right.
  ValidateExpected("webp", Picture("type=\"image/webp\"", "j.jpg"),
                   Picture("type=\"image/webp\"", "xj.jpg.pagespeed.ic.0.webp"));
  ValidateNoChanges("avif", Picture("type=\"image/avif\"", "j.jpg"));
}

TEST_F(PictureSourceTest, NoTransformCoversThePicture) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();

  const char kOut[] = "xa.png.pagespeed.ic.0.png";
  for (const char* mark :
       {"data-pagespeed-no-transform", "pagespeed_no_transform"}) {
    SCOPED_TRACE(mark);
    ValidateExpected(
        StrCat("on_img_", mark),
        StrCat("<picture><source srcset=\"a.png\"><img srcset=\"a.png 1x\" ",
               mark, "></picture><picture><source srcset=\"a.png\"></picture>"),
        StrCat("<picture><source srcset=\"a.png\"><img srcset=\"",
               Encode("", "ce", "0", "a.png", "png"),
               " 1x\"></picture><picture><source srcset=\"", kOut,
               "\"></picture>"));
    ValidateExpected(
        StrCat("on_picture_", mark),
        StrCat("<picture ", mark,
               "><source srcset=\"a.png\"><img data-srcset=\"a.png 1x\">"
               "</picture>"),
        "<picture><source srcset=\"a.png\"><img data-srcset=\"a.png 1x\">"
        "</picture>");
    ValidateExpected(
        StrCat("on_source_", mark),
        StrCat("<picture><source srcset=\"a.png\" ", mark,
               "><source srcset=\"a.png\"></picture>"),
        StrCat("<picture><source srcset=\"a.png\"><source srcset=\"", kOut,
               "\"></picture>"));
  }
}

TEST_F(PictureSourceTest, NoTransformOnPictureAcrossFlush) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "windows.html"));
  rewrite_driver()->ParseText(
      "<picture data-pagespeed-no-transform><source srcset=\"a.png\">");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<source srcset=\"a.png\"><img src=\"a.png\"></picture>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(
      "<picture><source srcset=\"a.png\"><source srcset=\"a.png\">"
      "<img src=\"a.png\"></picture>",
      output_buffer_);
}

TEST_F(PictureSourceTest, CacheExtensionOnly) {
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  ValidateExpected(
      "extend", Picture("type=\"image/png\"", "a.png 1x"),
      Picture("type=\"image/png\"",
              StrCat(Encode("", "ce", "0", "a.png", "png"), " 1x")));
  ValidateNoChanges("video", "<video><source srcset=\"a.png\"></video>");
  ValidateNoChanges("marked",
                    "<picture><source srcset=\"a.png\">"
                    "<img alt=\"\" data-pagespeed-no-transform></picture>");
}

TEST_F(PictureSourceTest, SwitchedOff) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  options()->set_rewrite_picture_sources(false);
  rewrite_driver()->AddFilters();
  ValidateNoChanges("off", Picture("", "a.png"));
  ValidateNoChanges("off_data",
                    "<picture><source data-srcset=\"a.png\"></picture>");
  // The images of an <img> have an option of their own.
  ValidateExpected("img", "<img data-srcset=\"a.png 1x\">",
                   "<img data-srcset=\"xa.png.pagespeed.ic.0.png 1x\">");
}

TEST_F(PictureSourceTest, DataSrcSetSwitchedOff) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  options()->set_rewrite_data_srcset(false);
  rewrite_driver()->AddFilters();
  ValidateExpected(
      "data_off",
      "<picture><source srcset=\"a.png\" data-srcset=\"a.png 2x\"></picture>",
      "<picture><source srcset=\"xa.png.pagespeed.ic.0.png\" "
      "data-srcset=\"a.png 2x\"></picture>");
}

TEST_F(ImageRewriteTest, SrcSetCandidateLimit) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  PageWorkBudget::Limits limits;
  limits.srcset_candidates = 3;
  rewrite_driver()->page_work_budget()->set_limits_for_testing(limits);

  const char kTwoIn[] = "<img data-srcset=\"a.png 1x, a.png 2x\">";
  const char kTwoOut[] =
      "<img data-srcset=\"xa.png.pagespeed.ic.0.png 1x, "
      "xa.png.pagespeed.ic.0.png 2x\">";
  const char kOneIn[] = "<img data-srcset=\"a.png 1x\">";
  const char kOneOut[] = "<img data-srcset=\"xa.png.pagespeed.ic.0.png 1x\">";
  // Whole attributes only: the second pair does not fit, the single one after
  // it does, and nothing after that. The next document starts afresh.
  ValidateExpected("limit", StrCat(kTwoIn, kTwoIn, kOneIn, kOneIn),
                   StrCat(kTwoOut, kTwoIn, kOneOut, kOneIn));
  ValidateExpected("next_document", kTwoIn, kTwoOut);
}

TEST_F(ImageRewriteTest, SrcSetOverLimitIsStillCacheExtended) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableExtendCacheFilters();
  rewrite_driver()->AddFilters();
  PageWorkBudget::Limits limits;
  limits.srcset_candidates = 1;
  rewrite_driver()->page_work_budget()->set_limits_for_testing(limits);

  // Without a src. The limit is on recompression only.
  const GoogleString extended = Encode("", "ce", "0", "a.png", "png");
  ValidateExpected(
      "over", "<img srcset=\"a.png 1x, a.png 2x\">",
      StrCat("<img srcset=\"", extended, " 1x, ", extended, " 2x\">"));
  ValidateExpected("within", "<img srcset=\"a.png 1x\">",
                   "<img srcset=\"xa.png.pagespeed.ic.0.png 1x\">");
}

TEST_F(ImageRewriteTest, ImgAmpSrcSet) {
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->AddUrlValuedAttribute("amp-img", "src", semantic_type::kImage);
  rewrite_driver()->AddFilters();

  ValidateExpected(
      "srcset", "<amp-img src=\"a.png\" srcset=\"a.png 1x, b.png 2x\">",
      "<amp-img src=\"xa.png.pagespeed.ic.0.png\" "
      "srcset=\"xa.png.pagespeed.ic.0.png 1x, xb.png.pagespeed.ic.0.png 2x\">");
}

TEST_F(ImageRewriteTest, ImgSrcSetWithCacheExtender) {
  // Makes sure cache extender properly shares the slot.
  options()->EnableExtendCacheFilters();
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  ValidateExpected(
      "srcset", "<img src=\"a.png\" srcset=\"a.png 1x, b.png 2x\">",
      "<img src=\"xa.png.pagespeed.ic.0.png\" "
      "srcset=\"xa.png.pagespeed.ic.0.png 1x, xb.png.pagespeed.ic.0.png 2x\">");
}

TEST_F(ImageRewriteTest, ImgSrcSetRewrittenOncePerElement) {
  // The srcset is scheduled once for the element, however many image-valued
  // attributes the element has.
  AddFileToMockFetcher("a.png", kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher("b.png", kCuppaPngFile, kContentTypePng, 100);

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<img src=\"a.png\" src=\"a.png\" data-src=\"a.png\" "
      "srcset=\"a.png 1x, b.png 2x\">");
  rewrite_driver()->Flush();
  // Two image-valued attributes (the second src does not count) plus two
  // srcset candidates.
  EXPECT_EQ(4, rewrite_driver()->num_initiated_rewrites());
  rewrite_driver()->FinishParse();
}

TEST_F(ImageRewriteTest, ImageUrlValuedAttributeWithFlush) {
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->AddUrlValuedAttribute("li", "data-thumb", semantic_type::kImage);
  rewrite_driver()->AddFilters();

  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<html><body><ul><li data-thumb='Puzzle.jpg'>");
  // Flush in middle of parent and child element
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<img src='Puzzle.jpg'/></li></ul></body></html>");
  rewrite_driver()->FinishParse();

  // Check output with optimized parent, child image nodes
  EXPECT_STREQ(
      "<html><body><ul><li data-thumb='xPuzzle.jpg.pagespeed.ic.0.jpg'>"
      "<img src='xPuzzle.jpg.pagespeed.ic.0.jpg'/></li></ul></body></html>",
      output_buffer_);
}

TEST_F(ImageRewriteTest, ImgTagWithComputeStatistics) {
  options()->EnableFilter(RewriteOptions::kComputeStatistics);
  RewriteImage("img", kContentTypeJpeg);
  EXPECT_EQ(1, rewrite_driver()->dom_stats_filter()->num_img_tags());
  EXPECT_EQ(0, rewrite_driver()->dom_stats_filter()->num_inlined_img_tags());
}

TEST_F(ImageRewriteTest, ImgTagWebp) {
  // We use the webp testing user agent; real webp-capable user agents are
  // tested as part of user_agent_matcher_test and are likely to remain in flux
  // over time.
  SetupForWebp();
  RewriteImage("img", kContentTypeWebp);
}

TEST_F(ImageRewriteTest, ImgTagWebpLa) {
  // We use the webp testing user agent; real webp-capable user agents are
  // tested as part of user_agent_matcher_test and are likely to remain in flux
  // over time.
  SetupForWebpLossless();
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);

  RewriteImage("img", kContentTypeWebp);
}

TEST_F(ImageRewriteTest, InputTag) {
  RewriteImage("input type=\"image\"", kContentTypeJpeg);
}

TEST_F(ImageRewriteTest, InputTagWebp) {
  // We use the webp testing user agent; real webp-capable user agents are
  // tested as part of user_agent_matcher_test and are likely to remain in flux
  // over time.
  SetupForWebp();
  RewriteImage("input type=\"image\"", kContentTypeWebp);
}

TEST_F(ImageRewriteTest, InputTagWebpLa) {
  // We use the webp-la testing user agent; real webp-capable user agents are
  // tested as part of user_agent_matcher_test and are likely to remain in flux
  // over time.
  SetupForWebpLossless();

  // Note that, currently, images that are originally jpegs are
  // converted to webp lossy regardless of this filter below.
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);

  RewriteImage("input type=\"image\"", kContentTypeWebp);
}

TEST_F(ImageRewriteTest, DataUrlTest) { DataUrlResource(); }

TEST_F(ImageRewriteTest, AddDimTest) {
  Histogram* rewrite_latency_ok =
      statistics()->GetHistogram(ImageRewriteFilter::kImageRewriteLatencyOkMs);
  Histogram* rewrite_latency_failed = statistics()->GetHistogram(
      ImageRewriteFilter::kImageRewriteLatencyFailedMs);
  rewrite_latency_ok->Clear();
  rewrite_latency_failed->Clear();

  // Make sure optimizable image isn't optimized, but
  // dimensions are inserted.
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng, "",
                    " width=\"100\" height=\"100\"", false, false);
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());
  EXPECT_EQ(0, rewrite_latency_ok->Count());
  EXPECT_EQ(1, rewrite_latency_failed->Count());

  // Force any image read to be a fetch.
  lru_cache()->Delete(HttpCacheKey(StrCat(kTestDomain, kBikePngFile)));

  // .. Now make sure we cached dimension insertion properly, and can do it
  // without re-fetching the image.
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng, "",
                    " width=\"100\" height=\"100\"", false, false);
  EXPECT_EQ(1, counting_url_async_fetcher()->fetch_count());
}

// What an earlier version stored about an image is not used after an upgrade: it
// is stored under a signature that starts with that version's kOptionsVersion.
TEST_F(ImageRewriteTest, MetadataOfOlderOptionsVersionNotUsed) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  const GoogleString url = StrCat(kTestDomain, kBikePngFile);
  AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
  const GoogleString html = StrCat("<img src=\"", url, "\">");
  const GoogleString real_size =
      StrCat("<img src=\"", url, "\" width=\"100\" height=\"100\">");
  ValidateExpected("computed", html, real_size);

  // The key of the entry for a signature.  This mirrors
  // RewriteContext::SetPartitionKey(); the ASSERT below fails if that changes.
  const auto key_for = [this, &url](StringPiece signature) {
    const ResourceContext context;
    const StringVector no_url(1, "");
    GoogleString encoding;
    ImageUrlEncoder().Encode(no_url, &context, &encoding);
    return StrCat(
        StrCat(ServerContext::kCacheKeyResourceNamePrefix, "ic_",
               server_context()->lock_hasher()->Hash(signature), "/", url),
        "@", encoding, "@",
        ImageUrlEncoder::CacheKeyFromResourceContext(context), "_");
  };
  const GoogleString signature = rewrite_driver()->options()->signature();
  const GoogleString key = key_for(signature);
  CacheInterface::SynchronousCallback entry;
  lru_cache()->Get(key, &entry);
  ASSERT_TRUE(entry.called());
  ASSERT_EQ(CacheInterface::kAvailable, entry.state()) << key;

  // The same entry with another size, to recognize it by.
  OutputPartitions partitions;
  const StringPiece stored = entry.value_as_string_piece();
  ASSERT_TRUE(partitions.ParseFromArray(stored.data(), stored.size()));
  ASSERT_EQ(1, partitions.partition_size());
  partitions.mutable_partition(0)->mutable_image_file_dims()->set_width(77);
  GoogleString changed;
  ASSERT_TRUE(partitions.SerializeToString(&changed));

  // Under the key of this version it is used ...
  lru_cache()->Put(key, SharedString(changed));
  ValidateExpected(
      "this_version", html,
      StrCat("<img src=\"", url, "\" width=\"77\" height=\"100\">"));

  // ... and under the key of version 20 it is not.
  const GoogleString version =
      IntegerToString(static_cast<int>(RewriteOptions::kOptionsVersion));
  ASSERT_TRUE(StringPiece(signature).starts_with(version));
  lru_cache()->Delete(key);
  lru_cache()->Put(key_for(StrCat("20", signature.substr(version.size()))),
                   SharedString(changed));
  ValidateExpected("older_version", html, real_size);
}

TEST_F(ImageRewriteTest, NoDimsInNonImg) {
  // As above, only with an icon.  See:
  // https://github.com/apache/incubator-pagespeed-mod/issues/629
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kBikePngFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kBikePngFile, kContentTypePng, 100);

  const char html_boilerplate[] =
      "<link rel='apple-touch-icon-precomposed' sizes='100x100' href='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());

  ParseUrl(page_url, html_input);

  GoogleString html_expected_output =
      absl::StrFormat(html_boilerplate, initial_url.c_str());
  EXPECT_EQ(AddHtmlBody(html_expected_output), output_buffer_);
}

TEST_F(ImageRewriteTest, PngToJpeg) {
  TestTranscodeAndOptimizePng(true, " width=\"100\" height=\"100\"",
                              kContentTypeJpeg);
}

TEST_F(ImageRewriteTest, PngToJpegUnhealthy) {
  lru_cache()->set_is_healthy(false);
  TestTranscodeAndOptimizePng(false, "", kContentTypePng);
}

TEST_F(ImageRewriteTest, PngToWebpWithWebpUa) {
  // Make sure we convert png to webp if user agent permits.
  // We lower compression quality to ensure the webp is smaller.
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebp();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypeWebp, "",
                    " width=\"100\" height=\"100\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 1, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

TEST_F(ImageRewriteTest, PngToWebpWithWebpLaUa) {
  // Make sure we convert png to webp if user agent permits.
  // We lower compression quality to ensure the webp is smaller.
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypeWebp, "",
                    " width=\"100\" height=\"100\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 1, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

TEST_F(ImageRewriteTest, PngToWebpWithWebpLaUaAndFlag) {
  // Make sure we convert png to webp if user agent permits.
  // We lower compression quality to ensure the webp is smaller.
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_allow_logging_urls_in_log_record(true);
  options()->set_image_recompress_quality(85);
  options()->set_log_background_rewrites(true);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();

  TestSingleRewrite(kRedbrushAlphaPngFile, kContentTypePng, kContentTypeWebp,
                    "", " width=\"512\" height=\"480\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 1, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          false);

  // Imge is recompressed but not resized.
  rewrite_driver()->Clear();
  TestBackgroundRewritingLog(1, /* rewrite_info_size */
                             0, /* rewrite_info_index */
                             RewriterApplication::APPLIED_OK, /* status */
                             "ic",                            /* rewrite ID */
                             "",                              /* URL */
                             IMAGE_PNG,                    /* original_type */
                             IMAGE_WEBP_LOSSLESS_OR_ALPHA, /* optimized_type */
                             115870,                       /* original_size */
                             kIgnoreSize,                  /* optimized_size */
                             true,                         /* is_recompressed */
                             false,                        /* is_resized */
                             512,                          /* original width */
                             480,                          /* original height */
                             false, /* is_resized_using_rendered_dimensions */
                             -1,    /* resized_width */
                             -1 /* resized_height */);
}

// The settings are the same as "PngToWebpWithWebpLaUaAndFlag" except
// WebP lossless user agent. So conversion falls back to PNG.
TEST_F(ImageRewriteTest, PngFallbackToPngLackOfWebpLaUa) {
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_allow_logging_urls_in_log_record(true);
  options()->set_image_recompress_quality(85);
  options()->set_log_background_rewrites(true);
  rewrite_driver()->AddFilters();

  TestSingleRewrite(kRedbrushAlphaPngFile, kContentTypePng, kContentTypePng, "",
                    " width=\"512\" height=\"480\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          false);
}

TEST_F(ImageRewriteTest, PngToWebpWithWebpLaUaAndFlagTimesOut) {
  // Make sure we convert png to webp if user agent permits.
  // We lower compression quality to ensure the webp is smaller.
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_recompress_quality(85);
  options()->set_image_webp_timeout_ms(0);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypeJpeg, "",
                    " width=\"100\" height=\"100\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          1, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

TEST_F(ImageRewriteTest, ImageRewritePreserveURLsOnSoftEnable) {
  // Make sure that the image URL stays the same when optimization is enabled
  // due to core filters.
  options()->SoftEnableFilterForTesting(RewriteOptions::kRecompressPng);
  options()->SoftEnableFilterForTesting(RewriteOptions::kResizeImages);
  options()->set_image_preserve_urls(true);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    " width=10 height=10",  // initial_dims,
                    " width=10 height=10",  // final_dims,
                    false,                  // expect_rewritten
                    false);                 // expect_inline
  // The URL wasn't changed but the image should have been compressed and cached
  // anyway (prefetching for IPRO).
  ClearStats();
  GoogleString out_png_url(Encode(kTestDomain, "ic", "0", kBikePngFile, "png"));
  GoogleString out_png;
  EXPECT_TRUE(FetchResourceUrl(out_png_url, &out_png));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Make sure that we didn't resize (original image is 100x100).
  std::unique_ptr<Image> image(
      NewImage(out_png, out_png_url, server_context_->filename_prefix(),
               new Image::CompressionOptions(), timer(), &message_handler_));
  ImageDim image_dim;
  image->Dimensions(&image_dim);
  EXPECT_EQ(100, image_dim.width());
  EXPECT_EQ(100, image_dim.height());
}

TEST_F(ImageRewriteTest, ImageRewritePreserveURLsExplicitResizeOn) {
  // Explicitly enabling resize_images is a strong signal from the user that
  // it's OK to rename image URLs, so go ahead and do it in the image rewriter.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_image_preserve_urls(true);  // Explicit filters override.
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    " width=10 height=10",  // initial_dims,
                    " width=10 height=10",  // final_dims,
                    true,    // expect_rewritten: explicit cache_extend_images
                    false);  // expect_inline
  ClearStats();
  GoogleString out_png_url(
      StrCat(kTestDomain, EncodeImage(10, 10, kBikePngFile, "0", "png")));

  GoogleString out_png;
  EXPECT_TRUE(FetchResourceUrl(out_png_url, &out_png));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Make sure that we did the resize to 10x10 from 100x100.
  std::unique_ptr<Image> image(
      NewImage(out_png, out_png_url, server_context_->filename_prefix(),
               new Image::CompressionOptions(), timer(), &message_handler_));
  ImageDim image_dim;
  image->Dimensions(&image_dim);
  EXPECT_EQ(10, image_dim.width());
  EXPECT_EQ(10, image_dim.height());
}

TEST_F(ImageRewriteTest, ImageRewritePreserveURLsDisablePreemptiveRewrite) {
  // Make sure that the image URL stays the same.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_preserve_urls(true);
  options()->set_in_place_preemptive_rewrite_images(false);
  rewrite_driver()->AddFilters();
  ClearStats();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    " width=10 height=10",  // initial_dims,
                    " width=10 height=10",  // final_dims,
                    false,                  // expect_rewritten
                    false);                 // expect_inline

  // We should not have attempted any rewriting.
  EXPECT_EQ(0, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // But, a direct fetch should work.
  ClearStats();
  GoogleString out_png_url(Encode(kTestDomain, "ic", "0", kBikePngFile, "png"));
  GoogleString out_png;
  EXPECT_TRUE(FetchResourceUrl(out_png_url, &out_png));
  // Make sure that we didn't resize (original image is 100x100).
  std::unique_ptr<Image> image(
      NewImage(out_png, out_png_url, server_context_->filename_prefix(),
               new Image::CompressionOptions(), timer(), &message_handler_));
  ImageDim image_dim;
  image->Dimensions(&image_dim);
  EXPECT_EQ(100, image_dim.width());
  EXPECT_EQ(100, image_dim.height());
}

TEST_F(ImageRewriteTest, ImageRewriteInlinePreserveURLsOnSoftEnable) {
  // Willing to inline large files.
  options()->set_image_inline_max_bytes(1000000);
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineImages);
  options()->SoftEnableFilterForTesting(RewriteOptions::kInsertImageDimensions);
  options()->SoftEnableFilterForTesting(RewriteOptions::kConvertGifToPng);
  options()->DisableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->set_image_preserve_urls(true);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=48 height=64";
  // File would be inlined without preserve urls, make sure it's not,
  // because turning on image_preserve_urls overrides the implicit filter
  // selection from Core filters.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif,
                    kResizedDims, kResizedDims,
                    false,   // expect_rewritten
                    false);  // expect_inline
  // The optimized file should be in the cache now.
  ClearStats();
  GoogleString out_gif_url =
      Encode(kTestDomain, "ic", "0", kChefGifFile, "png");
  GoogleString out_gif;
  EXPECT_TRUE(FetchResourceUrl(out_gif_url, &out_gif));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));
}

TEST_F(ImageRewriteTest, ImageRewriteInlinePreserveURLsExplicit) {
  // Willing to inline large files.
  options()->set_image_inline_max_bytes(1000000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_image_preserve_urls(true);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=48 height=64";
  // In this case, since we have explicitly requested inline images,
  // we will get them despite the preserve URLs setting.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                    kResizedDims, kResizedDims,
                    true,   // expect_rewritten
                    true);  // expect_inline
  // The optimized file should be in the cache now.
  ClearStats();
  GoogleString out_gif_url =
      Encode(kTestDomain, "ic", "0", kChefGifFile, "png");
  GoogleString out_gif;
  EXPECT_TRUE(FetchResourceUrl(out_gif_url, &out_gif));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));
}

TEST_F(ImageRewriteTest, NoTransform) {
  // Make sure that the image stays the same and that the attribute is stripped.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    " pagespeed_no_transform",  // initial attributes
                    "",                         // final attributes
                    false,                      // expect_rewritten
                    false);                     // expect_inline
}

TEST_F(ImageRewriteTest, DataNoTransform) {
  // Make sure that the image stays the same and that the attribute is stripped.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    " data-pagespeed-no-transform",  // initial attributes
                    "",                              // final attributes
                    false,                           // expect_rewritten
                    false);                          // expect_inline
}

TEST_F(ImageRewriteTest, NoTransformWithDims) {
  // Make sure that the image stays the same and that the attribute is stripped.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                    // initial attributes
                    " width=10 height=10 data-pagespeed-no-transform",
                    " width=10 height=10",  // final attributes
                    false,                  // expect_rewritten
                    false);                 // expect_inline
}

TEST_F(ImageRewriteTest, ImageRewriteDropAll) {
  // Test that randomized optimization doesn't rewrite when drop % set to 100
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_rewrite_random_drop_percentage(100);
  rewrite_driver()->AddFilters();

  for (int i = 0; i < 100; ++i) {
    TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                      "",      // initial attributes
                      "",      // final attributes
                      false,   // expect_rewritten
                      false);  // expect_inline
    lru_cache()->Clear();
    ClearStats();
  }
  // Try some rewrites without clearing the cache to make sure that that
  // works too.
  for (int i = 0; i < 100; ++i) {
    TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                      "",      // initial attributes
                      "",      // final attributes
                      false,   // expect_rewritten
                      false);  // expect_inline
  }
}

TEST_F(ImageRewriteTest, ImageRewriteDropNone) {
  // Test that randomized optimization always rewrites when drop % set to 0.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_rewrite_random_drop_percentage(0);
  rewrite_driver()->AddFilters();

  for (int i = 0; i < 100; ++i) {
    TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                      "",      // initial attributes
                      "",      // final attributes
                      true,    // expect_rewritten
                      false);  // expect_inline
    lru_cache()->Clear();
    ClearStats();
  }
  // Try some rewrites without clearing the cache to make sure that that
  // works too.
  for (int i = 0; i < 5; ++i) {
    TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng,
                      "",      // initial attributes
                      "",      // final attributes
                      true,    // expect_rewritten
                      false);  // expect_inline
  }
}

TEST_F(ImageRewriteTest, ImageRewriteDropSometimes) {
  // Test that randomized optimization sometimes rewrites and sometimes doesn't.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_rewrite_random_drop_percentage(50);
  rewrite_driver()->AddFilters();

  bool found_rewritten = false;
  bool found_not_rewritten = false;

  // Boiler-plate fetching stuff.
  GoogleString initial_url = StrCat(kTestDomain, kBikePngFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kBikePngFile, kContentTypePng, 100);
  const char html_boilerplate[] = "<img src='%s'%s>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str(), "");

  // Note that this could flake, but for it to flake we'd have to have 100
  // heads or 100 tails in a row, a probability of 1.6e-30 when
  // image_rewrite_percentage is 50.
  for (int i = 0; i < 100; i++) {
    ParseUrl(page_url, html_input);

    // Check for single image file in the rewritten page.
    StringVector image_urls;
    CollectImgSrcs(initial_url, output_buffer_, &image_urls);
    EXPECT_EQ(1, image_urls.size());
    const GoogleString& rewritten_url = image_urls[0];
    const GoogleUrl rewritten_gurl(rewritten_url);
    EXPECT_TRUE(rewritten_gurl.IsWebValid());

    if (initial_url == rewritten_url) {
      found_not_rewritten = true;
    } else {
      found_rewritten = true;
    }

    if (found_rewritten && found_not_rewritten) {
      break;
    }
  }
}

// For Issue 748 where duplicate images in the same document with RandomDrop on
// caused the duplicate urls to be removed if the first image is not optimized.
// NOTE: This test only works if the first image is deterministically dropped.
// We set the drop_percentage to 100 to guarantee that.
TEST_F(ImageRewriteTest, ImageRewriteRandomDropRepeatedImages) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_rewrite_random_drop_percentage(100);
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kBikePngFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kBikePngFile, kContentTypePng, 100);
  const char html_boilerplate[] =
      "<img src='%s'> <img src='%s'> <img src='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str(),
                      initial_url.c_str(), initial_url.c_str());
  ParseUrl(page_url, html_input);
  StringVector image_urls;
  CollectImgSrcs(initial_url, output_buffer_, &image_urls);
  EXPECT_EQ(3, image_urls.size());
  EXPECT_EQ(initial_url, image_urls[0]);
  EXPECT_EQ(initial_url, image_urls[1]);
  EXPECT_EQ(initial_url, image_urls[2]);
}

TEST_F(ImageRewriteTest, ResizeTest) {
  // Make sure we resize images, but don't optimize them in place.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  // Without explicit resizing, we leave the image alone.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, "", "",
                    false, false);
  // With resizing, we optimize.
  const char kResizedDims[] = " width=\"256\" height=\"192\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedDims, kResizedDims, true, false);
}

TEST_F(ImageRewriteTest, ResizeIsReallyPrefetch) {
  // Make sure we don't resize a large image to 1x1, as it's
  // really an image prefetch request.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kPixelDims, kPixelDims, false, false);
}

TEST_F(ImageRewriteTest, OptimizeRequestedPrefetch) {
  // We shouldn't resize this image, but we should optimize it.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kPixelDims, kPixelDims, true, false);
}

TEST_F(ImageRewriteTest, ResizeHigherDimensionTest) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kOriginalDims[] = " width=\"100000\" height=\"100000\"";
  TestSingleRewrite(kLargePngFile, kContentTypePng, kContentTypePng,
                    kOriginalDims, kOriginalDims, false, false);
  Variable* no_rewrites = statistics()->GetVariable(
      ImageRewriteFilter::kImageNoRewritesHighResolution);
  EXPECT_EQ(1, no_rewrites->Get());
}

TEST_F(ImageRewriteTest, DimensionParsingOK) {
  // First some tests that should succeed.
  int value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("5", &value));
  EXPECT_EQ(value, 5);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute(" 341  ", &value));
  EXPECT_EQ(value, 341);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute(" 000743  ", &value));
  EXPECT_EQ(value, 743);
  value = -34;
  EXPECT_TRUE(
      ImageRewriteFilter::ParseDimensionAttribute("\n\r\t \f62", &value));
  EXPECT_EQ(value, 62);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("+40", &value));
  EXPECT_EQ(value, 40);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute(" +41", &value));
  EXPECT_EQ(value, 41);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("54px", &value));
  EXPECT_EQ(value, 54);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("  70.", &value));
  EXPECT_EQ(value, 70);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("71.3", &value));
  EXPECT_EQ(value, 71);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("71.523", &value));
  EXPECT_EQ(value, 72);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute(
      "73.4999990982589729048572938579287459874", &value));
  EXPECT_EQ(value, 73);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("75.px", &value));
  EXPECT_EQ(value, 75);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("75.6 px", &value));
  EXPECT_EQ(value, 76);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("77.34px", &value));
  EXPECT_EQ(value, 77);
  value = -34;
  EXPECT_TRUE(ImageRewriteFilter::ParseDimensionAttribute("78px ", &value));
  EXPECT_EQ(value, 78);
}

TEST_F(ImageRewriteTest, DimensionParsingFail) {
  int value = -34;
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("0", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("+0", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "+0.9", &value));  // Bizarrely not allowed!
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("  0  ", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("junk5", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("  junk10", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("junk  50", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("-43", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("+ 43", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("21px%", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(
      ImageRewriteFilter::ParseDimensionAttribute("21px junk", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "9123948572038209720561049018365037891046", &value));
  EXPECT_EQ(-34, value);
  // We don't handle percentages because we can't resize them.
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("73%", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("43.2 %", &value));
  EXPECT_EQ(-34, value);
  // Trailing junk OK according to spec, but older browsers flunk / treat
  // inconsistently
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "5junk", &value));  // Doesn't ignore
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "25p%x", &value));  // 25% on FF9!
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "26px%", &value));  // 25% on FF9!
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "45 643", &value));  // 45 today
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("21%px", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("59 .", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "60 . 9", &value));  // 60 today
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "+61. 9", &value));  // 61 today
  EXPECT_EQ(-34, value);
  // Some other units that some old browsers treat as px, but we just ignore
  // to avoid confusion / inconsistency.
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("29in", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("30cm", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute("43pt", &value));
  EXPECT_EQ(-34, value);
  EXPECT_FALSE(ImageRewriteFilter::ParseDimensionAttribute(
      "99em", &value));  // FF9 screws this up
  EXPECT_EQ(-34, value);
}

TEST_F(ImageRewriteTest, ResizeWidthOnly) {
  // Make sure we resize images, but don't optimize them in place.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  // Without explicit resizing, we leave the image alone.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, "", "",
                    false, false);
  // With resizing, we optimize.
  const char kResizedDims[] = " width=\"256\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedDims, kResizedDims, true, false);
}

TEST_F(ImageRewriteTest, ResizeHeightOnly) {
  // Make sure we resize images, but don't optimize them in place.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  // Without explicit resizing, we leave the image alone.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, "", "",
                    false, false);
  // With resizing, we optimize.
  const char kResizedDims[] = " height=\"192\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedDims, kResizedDims, true, false);
}

TEST_F(ImageRewriteTest, ResizeHeightRounding) {
  // Make sure fractional heights are rounded.  We used to truncate, but this
  // didn't match WebKit's behavior.  To check this we need to fetch the resized
  // image and verify its dimensions.  The original image is 1023 x 766.
  const char kLeafNoHeight[] = "256xNxPuzzle.jpg.pagespeed.ic.0.jpg";
  TestDimensionRounding(kLeafNoHeight, 256, 192);
}

TEST_F(ImageRewriteTest, ResizeWidthRounding) {
  // Make sure fractional widths are rounded, as above (with the same image).
  const char kLeafNoWidth[] = "Nx383xPuzzle.jpg.pagespeed.ic.0.jpg";
  TestDimensionRounding(kLeafNoWidth, 512, 383);
}

// ImageResizeTargetDensityPercent: resized images keep up to that multiple of
// the displayed size, never more than the original has.

TEST_F(ImageRewriteTest, ResizeTargetDensityDoublesDisplayedSize) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // Puzzle.jpg is 1023x766, displayed at 256x192.
  const GoogleString src = RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                                             " width=256 height=192", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/512x384xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(512, dims.width());
  EXPECT_EQ(384, dims.height());
  // The element keeps its displayed size.
  EXPECT_THAT(output_buffer_, testing::HasSubstr(" width=256 height=192>"));
}

TEST_F(ImageRewriteTest, ResizeTargetDensityDefaultKeepsDisplayedSize) {
  // The default (100) sizes images to their displayed size, as before the
  // option existed.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  const GoogleString src = RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                                             " width=256 height=192", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/256x192xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(256, dims.width());
  EXPECT_EQ(192, dims.height());
}

TEST_F(ImageRewriteTest, ResizeTargetDensityKeysApartFromSameSizeAt1x) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  const GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  // Both ask for 1364x1022 of the 1023x766 original. The first stays at 1x
  // (its srcset supplies the 2x candidate), so it is not resized. The second
  // is displayed at 682x511 and gets as much of 2x as the original has.
  const GoogleString exempt =
      StrCat("<img src='", initial_url, "' width=1364 height=1022 srcset='",
             initial_url, " 2x'>");
  const GoogleString scaled =
      StrCat("<img src='", initial_url, "' width=682 height=511>");
  const char kScaled[] = "/1022x766xPuzzle.jpg.pagespeed.ic.";
  int page = 0;
  auto src_of = [&](StringPiece html) -> GoogleString {
    ParseUrl(StrCat(kTestDomain, "density", page++, ".html"), html);
    StringVector srcs;
    CollectImgSrcs("density", output_buffer_, &srcs);
    EXPECT_EQ(1, srcs.size());
    return srcs.empty() ? "" : srcs[0];
  };
  // Each order, with the other's result already cached.
  EXPECT_EQ(initial_url, src_of(exempt));
  EXPECT_THAT(src_of(scaled), testing::HasSubstr(kScaled));
  lru_cache()->Clear();
  EXPECT_THAT(src_of(scaled), testing::HasSubstr(kScaled));
  EXPECT_EQ(initial_url, src_of(exempt));
}

TEST_F(ImageRewriteTest, ResizeTargetDensityNeverUpscales) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // Displayed at 600 wide, the original (1023 wide) is within twice that, so
  // it is not resized at all; resize_images alone does not recompress, so the
  // src is left as it is.
  const GoogleString src =
      RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg, " width=600", &dims);
  EXPECT_EQ(StrCat(kTestDomain, kPuzzleJpgFile), src);
}

TEST_F(ImageRewriteTest, ResizeTargetDensityCapsAtOriginalOnOneAxis) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // A 256x700 box over a 1023x766 image: the height allows only
  // 766/700 = 1.094x, so the target is 280x766 (the box's aspect ratio, as
  // at 100%), never taller than the original.
  const GoogleString src = RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                                             " width=256 height=700", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/280x766xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(280, dims.width());
  EXPECT_EQ(766, dims.height());
}

TEST_F(ImageRewriteTest, ResizeTargetDensity100KeepsLegacyAspectStretch) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(100);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // Unchanged behaviour at 100: the image takes the box's size and shape.
  const GoogleString src = RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                                             " width=256 height=700", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/256x700xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(256, dims.width());
  EXPECT_EQ(700, dims.height());
}

TEST_F(ImageRewriteTest, ResizeTargetDensityImageSmallerThanBox) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  const GoogleString src = RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                                             " width=2000 height=1500", &dims);
  EXPECT_EQ(StrCat(kTestDomain, kPuzzleJpgFile), src);
}

TEST_F(ImageRewriteTest, ResizeTargetDensityStyleOnlyDimensions) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  const GoogleString src =
      RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                        " style='width:256px;height:192px'", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/512x384xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(512, dims.width());
  // insert_image_dimensions adds nothing: the style sets the size.
  EXPECT_THAT(output_buffer_, testing::Not(testing::HasSubstr("width=")));
}

TEST_F(ImageRewriteTest, ResizeTargetDensitySkipsSrcWithWidthSrcset) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // The browser picks from the width candidates; src is only a fallback.
  const GoogleString src = RewriteForDensity(
      kPuzzleJpgFile, kContentTypeJpeg,
      " width=256 height=192 srcset='http://test.com/Puzzle.jpg 1023w'", &dims);
  EXPECT_EQ(StrCat(kTestDomain, kPuzzleJpgFile), src);
}

TEST_F(ImageRewriteTest, ResizeTargetDensitySkipsSrcWithSizes) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  const GoogleString src =
      RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                        " width=256 height=192 sizes='50vw'", &dims);
  EXPECT_EQ(StrCat(kTestDomain, kPuzzleJpgFile), src);
}

TEST_F(ImageRewriteTest, ResizeTargetDensity100StillResizesWithWidthSrcset) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(100);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  const GoogleString src = RewriteForDensity(
      kPuzzleJpgFile, kContentTypeJpeg,
      " width=256 height=192 srcset='http://test.com/Puzzle.jpg 1023w'", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/256x192xPuzzle.jpg.pagespeed.ic."));
}

TEST_F(ImageRewriteTest, ResizeTargetDensityKeepsSrcAt1xWithDensitySrcset) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // src is the implicit 1x candidate; the author supplies the 2x one.
  const GoogleString src = RewriteForDensity(
      kPuzzleJpgFile, kContentTypeJpeg,
      " width=256 height=192 srcset='http://test.com/Puzzle.jpg 2x'", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/256x192xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(256, dims.width());
  EXPECT_EQ(192, dims.height());
}

TEST_F(ImageRewriteTest, ResizeTargetDensityKeepsResponsiveImagesAt1x) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  ImageDim dims;
  // responsive_images marks the images it sizes per density.
  const GoogleString src =
      RewriteForDensity(kPuzzleJpgFile, kContentTypeJpeg,
                        " width=256 height=192 data-pagespeed-responsive-temp="
                        "'nonInlinableVirtualImage'",
                        &dims);
  EXPECT_THAT(src, testing::HasSubstr("/256x192xPuzzle.jpg.pagespeed.ic."));
  EXPECT_EQ(256, dims.width());
}

TEST_F(ImageRewriteTest, ResizeTargetDensityRenderedSizeWithoutAttributes) {
  MockCriticalImagesFinder* finder = new MockCriticalImagesFinder(statistics());
  server_context()->set_critical_images_finder(finder);
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  // No size on the element: the measured size is used at 1x, so whatever the
  // resize writes back into the element cannot change the layout.
  TestForRenderedDimensions(
      finder, 60, 80, 60, 80, "",
      StrCat(kTestDomain, "60x80x", kChefGifFile, ".pagespeed.ic.0.png"), 1);
}

TEST_F(ImageRewriteTest, ResizeTargetDensityRenderedSizeBelowAttributes) {
  MockCriticalImagesFinder* finder = new MockCriticalImagesFinder(statistics());
  server_context()->set_critical_images_finder(finder);
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  // The element has a size; the smaller measured size takes the multiplier.
  TestForRenderedDimensions(
      finder, 30, 40, 60, 80, " width=\"100\" height=\"133\"",
      StrCat(kTestDomain, "60x80x", kChefGifFile, ".pagespeed.ic.0.png"), 1);
}

TEST_F(ImageRewriteTest, ResizeTargetDensityLargerImageMayStopInlining) {
  options()->set_image_inline_max_bytes(10000);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_image_resize_target_density_percent(200);
  rewrite_driver()->AddFilters();
  // At 100 this image is resized to 48x64 and inlined
  // (InlineTestWithResizeWithOptimize). At 200 it is 96x128, which is over
  // the 10 KB inline limit, so it is served as a resized file instead.
  ImageDim dims;
  const GoogleString src = RewriteForDensity(kChefGifFile, kContentTypeGif,
                                             " width=48 height=64", &dims);
  EXPECT_THAT(src, testing::HasSubstr("/96x128xIronChef2.gif.pagespeed.ic."));
  EXPECT_EQ(96, dims.width());
  EXPECT_EQ(128, dims.height());
}

TEST_F(ImageRewriteTest, ResizeStyleTest) {
  // Make sure we resize images, but don't optimize them in place.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " style=\"width:256px;height:192px;\"";
  // Without explicit resizing, we leave the image alone.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, "", "",
                    false, false);
  // With resizing, we optimize.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedDims, kResizedDims, true, false);

  const char kMixedDims[] = " width=\"256\" style=\"height:192px;\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kMixedDims, kMixedDims, true, false);

  const char kMoreMixedDims[] =
      " height=\"197\" style=\"width:256px;broken:true;\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kMoreMixedDims, kMoreMixedDims, true, false);

  const char kNonPixelDims[] = " style=\"width:256cm;height:192cm;\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kNonPixelDims, kNonPixelDims, false, false);

  const char kNoDims[] = " style=\"width:256;height:192;\"";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, kNoDims,
                    kNoDims, false, false);
}

// The style attribute of an image is read for its dimensions only up to
// CssParseMaxBytes; a longer one is not parsed and gives no dimensions.
TEST_F(ImageRewriteTest, ResizeStyleOverParseBoundIsIgnored) {
  const int64 kBound = 256;
  options()->set_css_parse_max_bytes(kBound);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  Variable* exceeded =
      statistics()->GetVariable(CssFilter::kParseMaxBytesExceeded);

  GoogleString at_bound = "width:256px;height:192px;";
  at_bound.append(kBound - at_bound.size(), ' ');
  const GoogleString kAtBound = StrCat(" style=\"", at_bound, "\"");
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kAtBound.c_str(), kAtBound.c_str(), true, false);
  EXPECT_EQ(0, exceeded->Get());

  // Over the bound the style value counts as one that cannot be processed:
  // no resizing, and no dimensions are added to the tag. It is counted once.
  const GoogleString kOver = StrCat(" style=\"", at_bound, " \"");
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kOver.c_str(), kOver.c_str(), false, false);
  EXPECT_EQ(1, exceeded->Get());
}

TEST_F(ImageRewriteTest, ResizeWithPxInHtml) {
  // Make sure we resize images if the html width and/or height specifies px.
  // We rely on ImageRewriteTest.DimensionParsing above to test all the
  // corner cases we might encounter and to cross-check the numbers.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  // Things that ought to work (ie result in resizing)
  const char kResizedPx[] = " width='256px' height='192px'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedPx, kResizedPx, true, false);
  const char kResizedWidthDot[] = " width='256.'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedWidthDot, kResizedWidthDot, true, false);
  const char kResizedWidthDec[] = " width='255.536'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedWidthDec, kResizedWidthDec, true, false);
  const char kResizedWidthPx[] = " width='256px'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedWidthPx, kResizedWidthPx, true, false);
  const char kResizedWidthPxDot[] = " width='256.px'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedWidthPxDot, kResizedWidthPxDot, true, false);
  const char kResizedWidthPxDec[] = " width='255.5px'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedWidthPxDec, kResizedWidthPxDec, true, false);
  const char kResizedSpacePx[] = " width='256  px'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedSpacePx, kResizedSpacePx, true, false);
  // Things that ought not to work (ie not result in resizing)
  const char kResizedJunk[] = " width='256earths' height='192earths'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedJunk, kResizedJunk, false, false);
  const char kResizedPercent[] = " width='20%' height='20%'";
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    kResizedPercent, kResizedPercent, false, false);
}

TEST_F(ImageRewriteTest, NullResizeTest) {
  // Make sure we don't crash on a value-less style attribute.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg,
                    " style", " style", false, false);
}

TEST_F(ImageRewriteTest, DebugResizeTest) {
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=\"256\" height=\"192\"";
  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char html_boilerplate[] = "<img src='%s'%s>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str(), kResizedDims);
  ParseUrl(page_url, html_input);
  EXPECT_THAT(output_buffer_,
              testing::HasSubstr("<!--Resized image http://test.com/Puzzle.jpg "
                                 "from 1023x766 to 256x192-->"));
}

TEST_F(ImageRewriteTest, DebugNoResizeTest) {
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char html_boilerplate[] = "<img src='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());
  ParseUrl(page_url, html_input);
  EXPECT_THAT(output_buffer_,
              testing::HasSubstr("<!--Image http://test.com/Puzzle.jpg "
                                 "does not appear to need resizing.-->"));
}

// With debug off, the image filter keeps no debug messages: a later request
// with debug on, served from the same cached rewrite, has none to show.
TEST_F(ImageRewriteTest, NoDebugMessagesStoredWithDebugOff) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kChefGifFile);
  AddFileToMockFetcher(initial_url, kChefGifFile, kContentTypeGif, 100);
  GoogleString html_input = StrCat("<img src='", initial_url, "'>");
  ParseUrl(StrCat(kTestDomain, "debug_off.html"), html_input);
  EXPECT_THAT(output_buffer_, HasSubstr(".pagespeed.ic."));
  EXPECT_EQ(0, CountSubstring(output_buffer_, "<!--"));
  Variable* image_rewrites =
      statistics()->GetVariable(ImageRewriteFilter::kImageRewrites);
  const int64 rewrites = image_rewrites->Get();
  EXPECT_LT(0, rewrites);

  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());
  ParseUrl(StrCat(kTestDomain, "debug_on.html"), html_input);
  // Served from the cached rewrite, not rewritten again.
  EXPECT_EQ(rewrites, image_rewrites->Get());
  EXPECT_THAT(output_buffer_, HasSubstr(".pagespeed.ic."));
  EXPECT_EQ(0, CountSubstring(output_buffer_, "does not appear to need"));
  EXPECT_EQ(0, CountSubstring(output_buffer_, "has no transparent pixels"));
}

// A page of many images with long URLs, with debug on, gets debug comments
// up to the document's budget and one comment saying the rest was cut.
TEST_F(ImageRewriteTest, DebugMessagesBoundedPerDocument) {
  // Few enough images that none is shed as too busy; each has a few hundred
  // bytes of debug messages, several times the budget in all.
  const int64 kBudget = 512;
  const int kImages = 8;
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options()->SetOptionFromName("DebugOutputMaxBytes",
                                         Integer64ToString(kBudget)));
  rewrite_driver()->AddFilters();
  GoogleString html_input;
  for (int i = 0; i < kImages; ++i) {
    GoogleString url = StrCat(kTestDomain, GoogleString(150, 'p'), "/",
                              IntegerToString(i), ".png");
    AddFileToMockFetcher(url, kCuppaPngFile, kContentTypePng, 100);
    StrAppend(&html_input, "<img src='", url, "'>");
  }
  ParseUrl(StrCat(kTestDomain, "many_images.html"), html_input);
  const GoogleString truncated =
      StrCat("<!--Debug output truncated at DebugOutputMaxBytes=",
             Integer64ToString(kBudget), "-->");
  EXPECT_EQ(1, CountSubstring(output_buffer_, truncated));
  EXPECT_EQ(1, CountSubstring(output_buffer_, "Debug output truncated"));
  int64 comment_bytes = 0;
  for (size_t pos = output_buffer_.find("<!--"); pos != GoogleString::npos;
       pos = output_buffer_.find("<!--", pos)) {
    size_t end = output_buffer_.find("-->", pos);
    ASSERT_NE(GoogleString::npos, end);
    comment_bytes += end + 3 - pos;
    pos = end + 3;
  }
  EXPECT_LE(comment_bytes, kBudget + static_cast<int64>(truncated.size()));
  EXPECT_LT(0, CountSubstring(output_buffer_, "does not appear to need"));
  EXPECT_EQ(kImages, CountSubstring(output_buffer_, "<img "));
}

TEST_F(ImageRewriteTest, DelayImagesLowResResizeMessageDims) {
  // The info message logged when a low-quality mobile image is resized must
  // report the resized height, not the width twice.  Puzzle.jpg is 1023x766,
  // so a 320px-wide mobile resize yields 320x239.
  options()->EnableFilter(RewriteOptions::kDelayImages);
  options()->EnableFilter(RewriteOptions::kResizeMobileImages);
  rewrite_driver()->AddFilters();
  SetCurrentUserAgent(UserAgentMatcherTestBase::kAndroidICSUserAgent);
  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char html_boilerplate[] = "<img src='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());
  ParseUrl(page_url, html_input);
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(messages, testing::HasSubstr("to 320x239("));
}

TEST_F(ImageRewriteTest, DebugWithMapRewriteDomain) {
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kRewriteDomains);
  options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      "external.example.com", kTestDomain, message_handler());
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char html_boilerplate[] = "<img src='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());
  ParseUrl(page_url, html_input);
  EXPECT_THAT(output_buffer_,
              testing::HasSubstr(
                  "<img src='http://external.example.com/Puzzle.jpg'>"
                  "<!--Image http://external.example.com/Puzzle.jpg does "
                  "not appear to need resizing.-->"));
}

TEST_F(ImageRewriteTest, DebugWithMapRewriteDomainOptOnly) {
  // w/o rewrite_domains we don't touch the URLs in comments, as they can be
  // left as such in the page source proper anyway.
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      "external.example.com", kTestDomain, message_handler());
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kPuzzleJpgFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char html_boilerplate[] = "<img src='%s'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());
  ParseUrl(page_url, html_input);
  EXPECT_THAT(output_buffer_,
              testing::HasSubstr("<img src='http://test.com/Puzzle.jpg'>"
                                 "<!--Image http://test.com/Puzzle.jpg does "
                                 "not appear to need resizing.-->"));
}

TEST_F(ImageRewriteTest, TestLoggingWithoutOptimize) {
  // Make sure we don't resize, if we don't optimize.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  SetMockLogRecord();
  MockLogRecord* log = mock_log_record();
  EXPECT_CALL(
      *log,
      MockLogImageRewriteActivity(LogImageRewriteActivityMatcher(
          StrEq("ic"), StrEq("http://test.com/IronChef2.gif"),
          RewriterApplication::NOT_APPLIED, false /* is_image_inlined */,
          true /* is_critical_image */, false /* is_url_rewritten */,
          24941 /* original size */, false /* try_low_res_src_insertion */,
          false /* low_res_src_inserted */,
          IMAGE_UNKNOWN /* low res image type */, _ /* low_res_data_size */)));
  // Without resize, it's not optimizable.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "",
                    kChefDims, false, false);
}

TEST_F(ImageRewriteTest, TestLoggingWithOptimize) {
  options()->set_image_inline_max_bytes(10000);
  options()->set_log_url_indices(true);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_log_background_rewrites(true);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=48 height=64";
  SetMockLogRecord();
  MockLogRecord* log = mock_log_record();
  EXPECT_CALL(
      *log,
      MockLogImageRewriteActivity(LogImageRewriteActivityMatcher(
          StrEq("ic"), StrEq("http://test.com/IronChef2.gif"),
          RewriterApplication::APPLIED_OK, true /* is_image_inlined */,
          true /* is_critical_image */, true /* is_url_rewritten */,
          5735 /* rewritten size */, false /* try_low_res_src_insertion */,
          false /* low_res_src_inserted */,
          IMAGE_UNKNOWN /* low res image type */, _ /* low_res_data_size */)));
  // Without resize, it's not optimizable.
  // With resize, the image shrinks quite a bit, and we can inline it
  // given the 10K threshold explicitly set above.  The size
  // attributes are kept so the browser can reserve layout space.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                    kResizedDims, kResizedDims, true, true);
}

TEST_F(ImageRewriteTest, InlineTestWithoutOptimize) {
  // Make sure we don't resize, if we don't optimize.
  options()->set_allow_logging_urls_in_log_record(true);
  options()->set_image_inline_max_bytes(10000);
  options()->set_log_background_rewrites(true);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  // Without resize, it's not optimizable.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "",
                    kChefDims, false, false);

  // No optimization has been applied. Image type and size are not changed,
  // so the optimzied image does not have these values logged.
  rewrite_driver()->Clear();
  TestBackgroundRewritingLog(1, /* rewrite_info_size */
                             0, /* rewrite_info_index */
                             RewriterApplication::NOT_APPLIED, /* status */
                             "ic",                             /* ID */
                             "http://test.com/IronChef2.gif",  /* URL */
                             IMAGE_GIF,     /* original_type */
                             IMAGE_UNKNOWN, /* optimized_type */
                             24941,         /* original_size */
                             0,             /* optimized_size */
                             false,         /* is_recompressed */
                             false,         /* is_resized */
                             192,           /* original width */
                             256,           /* original height */
                             false, /* is_resized_using_rendered_dimensions */
                             -1,    /* resized_width */
                             -1 /* resized_height */);
}

TEST_F(ImageRewriteTest, InlineTestWithResizeWithOptimize) {
  options()->set_image_inline_max_bytes(10000);
  options()->set_log_url_indices(true);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_log_background_rewrites(true);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=48 height=64";
  // Without resize, it's not optimizable.
  // With resize, the image shrinks quite a bit, and we can inline it
  // given the 10K threshold explicitly set above.  The size
  // attributes are kept so the browser can reserve layout space.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                    kResizedDims, kResizedDims, true, true);

  // After optimization, the GIF image is converted to a PNG image.
  rewrite_driver()->Clear();
  TestBackgroundRewritingLog(1, /* rewrite_info_size */
                             0, /* rewrite_info_index */
                             RewriterApplication::APPLIED_OK, /* status */
                             "ic",                            /* ID */
                             "",                              /* URL */
                             IMAGE_GIF, /* original_type */
                             IMAGE_PNG, /* optimized_type */
                             24941,     /* original_size */
                             5735,      /* optimized_size */
                             true,      /* is_recompressed */
                             true,      /* is_resized */
                             192,       /* original width */
                             256,       /* original height */
                             false, /* is_resized_using_rendered_dimensions */
                             48,    /* resized_width */
                             64 /* resized_height */);
}

TEST_F(ImageRewriteTest, InlineTestWithResizeKeepDims) {
  // Non-image elements should retain dimensions when we inline.
  options()->set_image_inline_max_bytes(10000);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kDebug);
  rewrite_driver()->AddFilters();

  GoogleString initial_url = StrCat(kTestDomain, kChefGifFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kChefGifFile, kContentTypeGif, 100);
  const char kResizedDims[] = " width=48 height=64";
  const char html_boilerplate[] = "<td background='%s'%s></td>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str(), kResizedDims);
  ParseUrl(page_url, html_input);
  // Image should have been resized
  EXPECT_THAT(
      output_buffer_,
      testing::HasSubstr("<!--Resized image http://test.com/IronChef2.gif "
                         "from 192x256 to 48x64-->"));
  // And inlined
  EXPECT_THAT(output_buffer_, testing::HasSubstr("<td background='data:"));
  // But dimensions should still be there.
  EXPECT_THAT(output_buffer_, testing::HasSubstr(kResizedDims));
}

TEST_F(ImageRewriteTest, InlineTestWithResizeWithOptimizeAndUrlLogging) {
  options()->set_image_inline_max_bytes(10000);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_allow_logging_urls_in_log_record(true);
  rewrite_driver()->AddFilters();

  const char kResizedDims[] = " width=48 height=64";
  // Without resize, it's not optimizable.
  // With resize, the image shrinks quite a bit, and we can inline it
  // given the 10K threshold explicitly set above.  The size
  // attributes are kept so the browser can reserve layout space.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                    kResizedDims, kResizedDims, true, true);
  TestSingleRewriteWithoutAbs(kChefGifFile, kChefGifFile, kContentTypeGif,
                              kContentTypePng, kResizedDims, kResizedDims, true, true);
}

TEST_F(ImageRewriteTest, DimensionStripAfterInline) {
  options()->set_image_inline_max_bytes(100000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  const char kChefWidth[] = " width=192";
  const char kChefHeight[] = " height=256";
  // With all specified dimensions matching, dims are kept after inlining.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefDims,
                    kChefDims, false, true);
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefWidth,
                    kChefWidth, false, true);
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefHeight,
                    kChefHeight, false, true);
  // If we stretch the image in either dimension, we keep the dimensions.
  const char kChefWider[] = " width=384 height=256";
  const char kChefTaller[] = " width=192 height=512";
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefWider,
                    kChefWider, false, true);
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefTaller,
                    kChefTaller, false, true);

  const char kChefWidthWithPercentage[] = " width=100% height=1";
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif,
                    kChefWidthWithPercentage, kChefWidthWithPercentage, false,
                    true);
  const char kChefHeightWithPercentage[] = " width=1 height=%";
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif,
                    kChefHeightWithPercentage, kChefHeightWithPercentage, false,
                    true);
}

TEST_F(ImageRewriteTest, InlineCriticalOnly) {
  MockCriticalImagesFinder* finder = new MockCriticalImagesFinder(statistics());
  server_context()->set_critical_images_finder(finder);
  options()->set_image_inline_max_bytes(30000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  // With no critical images registered, no images are candidates for inlining.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "", "",
                    false, false);
  // Here and below, -1 results mean "no critical image data reported".
  EXPECT_EQ(-1, logging_info()->num_html_critical_images());
  EXPECT_EQ(-1, logging_info()->num_css_critical_images());

  // Image not present in critical set should not be inlined.
  StringSet* critical_images = new StringSet;
  critical_images->insert(StrCat(kTestDomain, "other_image.png"));
  finder->set_critical_images(critical_images);

  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "", "",
                    false, false);
  EXPECT_EQ(-1, logging_info()->num_html_critical_images());
  EXPECT_EQ(-1, logging_info()->num_css_critical_images());

  // Image present in critical set should be inlined.
  critical_images->insert(StrCat(kTestDomain, kChefGifFile));
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "", "",
                    false, true);
  EXPECT_EQ(-1, logging_info()->num_html_critical_images());
  EXPECT_EQ(-1, logging_info()->num_css_critical_images());
}

TEST_F(ImageRewriteTest, InlineNoRewrite) {
  // Make sure we inline an image that isn't otherwise altered in any way.
  options()->set_image_inline_max_bytes(30000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  // This image is just small enough to inline; dimension attributes are kept.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefDims,
                    kChefDims, false, true);
  // This image is too big to inline, and we don't insert missing
  // dimension information because that is not explicitly enabled.
  TestSingleRewrite(kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, "", "",
                    false, false);
}

namespace {

// A 1x1 two-colour GIF, built from the format's fixed fields.
GoogleString OnePixelGif() {
  static const char kGif[] =
      "GIF89a\x01\x00\x01\x00"                 // header, 1x1
      "\x80\x00\x00"                           // two-colour table follows
      "\x00\x00\x00\xff\xff\xff"               // black, white
      ",\x00\x00\x00\x00\x01\x00\x01\x00\x00"  // image descriptor
      "\x02\x02\x44\x01\x00"                   // LZW data
      ";";                                     // trailer
  return GoogleString(kGif, sizeof(kGif) - 1);
}

GoogleString RepeatString(StringPiece s, int n) {
  GoogleString out;
  for (int i = 0; i < n; ++i) {
    StrAppend(&out, s);
  }
  return out;
}

}  // namespace

TEST_F(ImageRewriteTest, ImagesInlinedUpToDocumentBudget) {
  const GoogleString gif = OnePixelGif();
  options()->set_image_inline_max_bytes(1000);
  options()->set_document_image_inline_max_bytes(3 * gif.size());
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.gif", kContentTypeGif, gif, 100);
  GoogleString data_url;
  DataUrl(kContentTypeGif, BASE64, gif, &data_url);

  // The budget holds exactly three copies: three are inlined, the fourth
  // stays a link, whether the image's result is fresh or from the cache.
  for (int i = 0; i < 2; ++i) {
    Parse(StrCat("budget_at_", i), RepeatString("<img src=\"a.gif\">", 4));
    EXPECT_EQ(3, CountSubstring(output_buffer_, data_url)) << output_buffer_;
    EXPECT_EQ(1, CountSubstring(output_buffer_, "<img src=\"a.gif\">"));
  }
}

TEST_F(ImageRewriteTest, ImageOverDocumentBudgetIsNotInlined) {
  const GoogleString gif = OnePixelGif();
  options()->set_image_inline_max_bytes(1000);
  options()->set_document_image_inline_max_bytes(3 * gif.size() - 1);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kDebug);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.gif", kContentTypeGif, gif, 100);
  GoogleString data_url;
  DataUrl(kContentTypeGif, BASE64, gif, &data_url);

  // One byte short of three copies: the third would go over, so two are
  // inlined and the other two stay links.
  for (int i = 0; i < 2; ++i) {
    Parse(StrCat("budget_over_", i), RepeatString("<img src=\"a.gif\">", 4));
    EXPECT_EQ(2, CountSubstring(output_buffer_, data_url)) << output_buffer_;
    EXPECT_EQ(2, CountSubstring(output_buffer_, "<img src=\"a.gif\">"));
    EXPECT_EQ(2, CountSubstring(output_buffer_,
                                "the document already holds the most inlined "
                                "image bytes allowed"));
  }
}

TEST_F(ImageRewriteTest, CssInlinedImagesCountTowardDocumentBudget) {
  const GoogleString gif = OnePixelGif();
  options()->set_image_inline_max_bytes(1000);
  options()->set_css_image_inline_max_bytes(1000);
  options()->set_document_image_inline_max_bytes(2 * gif.size());
  options()->set_always_rewrite_css(true);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.gif", kContentTypeGif, gif, 100);
  GoogleString data_url;
  DataUrl(kContentTypeGif, BASE64, gif, &data_url);
  const char kStyle[] = "<style>.a{background:url(a.gif)}</style>";

  // Identical style blocks share one rewrite, and later parses take it from
  // the cache; each block that shows the image still counts, and so does the
  // image element. The page holds two copies; the other two keep their
  // original reference.
  for (int i = 0; i < 2; ++i) {
    Parse(StrCat("css_budget_", i),
          StrCat(RepeatString(kStyle, 3), "<img src=\"a.gif\">"));
    EXPECT_EQ(2, CountSubstring(output_buffer_, data_url)) << output_buffer_;
    EXPECT_EQ(2, CountSubstring(output_buffer_, kStyle) +
                     CountSubstring(output_buffer_, "<img src=\"a.gif\">"));
  }
}

TEST_F(ImageRewriteTest, FlattenedImportImagesCountTowardDocumentBudget) {
  const GoogleString gif = OnePixelGif();
  options()->set_image_inline_max_bytes(1000);
  options()->set_css_image_inline_max_bytes(1000);
  options()->set_document_image_inline_max_bytes(2 * gif.size());
  options()->set_always_rewrite_css(true);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kFlattenCssImports);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.gif", kContentTypeGif, gif, 100);
  SetResponseWithDefaultHeaders("b.css", kContentTypeCss,
                                ".a{background:url(a.gif)}", 100);
  GoogleString data_url;
  DataUrl(kContentTypeGif, BASE64, gif, &data_url);

  // An image inlined into an imported stylesheet counts toward the style
  // block it is flattened into.
  for (int i = 0; i < 2; ++i) {
    Parse(StrCat("import_budget_", i),
          RepeatString("<style>@import url(b.css);</style>", 3));
    EXPECT_EQ(2, CountSubstring(output_buffer_, data_url)) << output_buffer_;
  }
}

TEST_F(ImageRewriteTest, StylesheetInlinedImagesStopAtDocumentBudget) {
  const GoogleString gif = OnePixelGif();
  options()->set_css_image_inline_max_bytes(1000);
  options()->set_document_image_inline_max_bytes(2 * gif.size());
  options()->set_always_rewrite_css(true);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.gif", kContentTypeGif, gif, 100);
  SetResponseWithDefaultHeaders(
      "a.css", kContentTypeCss,
      ".a{background:url(a.gif)}.b{background:url(a.gif)}"
      ".c{background:url(a.gif)}",
      100);
  GoogleString data_url;
  DataUrl(kContentTypeGif, BASE64, gif, &data_url);

  GoogleString css;
  ASSERT_TRUE(FetchResourceUrl(
      StrCat(kTestDomain, Encode("", "cf", "0", "a.css", "css")), &css));
  EXPECT_EQ(2, CountSubstring(css, data_url)) << css;
  EXPECT_EQ(3, CountSubstring(css, "url("));
}

TEST_F(ImageRewriteTest, InlineNoResize) {
  // Make sure we inline an image if it meets the inlining threshold but can't
  // be resized.  Make sure we retain sizing information when this happens.
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressWebp);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kOrigDims[] = " width=24 height=24";
  const char kResizedDims[] = " width=20 height=12";
  // At natural size, we should inline and keep dimensions.
  TestSingleRewrite(kChromium24, kContentTypeWebp, kContentTypeWebp, kOrigDims,
                    kOrigDims, false, true);
  // Image is inlined but not resized, so preserve dimensions.
  TestSingleRewrite(kChromium24, kContentTypeWebp, kContentTypeWebp,
                    kResizedDims, kResizedDims, false, true);
}

TEST_F(ImageRewriteTest, InlineLargerResize) {
  // Make sure we inline an image if it meets the inlining threshold before
  // resize, resizing succeeds, but the resulting image is larger than the
  // original.  Make sure we retain sizing information when this happens.
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kOrigDims[] = " width=65 height=70";
  const char kResizedDims[] = " width=64 height=69";
  // At natural size, we should inline and keep dimensions.
  TestSingleRewrite(kCuppaOPngFile, kContentTypePng, kContentTypePng, kOrigDims,
                    kOrigDims, false, true);
  // Image is inlined but not resized, so preserve dimensions.
  TestSingleRewrite(kCuppaOPngFile, kContentTypePng, kContentTypePng,
                    kResizedDims, kResizedDims, false, true);
}

TEST_F(ImageRewriteTest, TotalBytesSavedNoUnderflowWhenOutputLarger) {
  // Regression test: the image_rewrite_total_bytes_saved statistic must not be
  // corrupted when the optimized output is LARGER than the input.
  //
  // If an operator sets ImageLimitOptimizedPercent above 100, an optimized
  // image that is bigger than the input can still pass the "keep it?" gate and
  // reach the stats path. The saving was computed as
  // input_size() - output_size() in size_t, which wraps to a huge value when
  // output > input (and violates Variable::Add's non-negative-delta contract),
  // corrupting the counter. The fix only Adds a positive signed delta.
  //
  // We reproduce "optimized output larger than input" exactly as
  // InlineLargerResize does: resize CuppaO (an already-optimal graphic) down by
  // one pixel, which re-encodes to an image larger than the tiny original.
  // Raising the limit to 1000% lets that larger output through the gate so the
  // stats-update path actually runs.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->set_image_limit_optimized_percent(1000);
  rewrite_driver()->AddFilters();

  Variable* total_bytes_saved =
      statistics()->GetVariable("image_rewrite_total_bytes_saved");
  ASSERT_TRUE(total_bytes_saved != nullptr);
  EXPECT_EQ(0, total_bytes_saved->Get());

  const char kResizedDims[] = " width=64 height=69";
  TestSingleRewrite(kCuppaOPngFile, kContentTypePng, kContentTypePng,
                    kResizedDims, kResizedDims, true, false);

  // With the guard the larger-output path records no (negative/underflowed)
  // saving, so the counter stays 0. Without the guard this Add would corrupt
  // the counter (and DCHECK-fail on a debug build).
  EXPECT_EQ(0, total_bytes_saved->Get());
}

TEST_F(ImageRewriteTest, ResizeTransparentImage) {
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=26 height=28";
  // Image is resized and inlined.
  TestSingleRewrite(kCuppaTPngFile, kContentTypePng, kContentTypePng,
                    kResizedDims, kResizedDims, true, true);
}

TEST_F(ImageRewriteTest, InlineEnlargedImage) {
  // Make sure we inline an image that meets the inlining threshold,
  // but retain its sizing information if the image has been enlarged.
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  const char kDoubledDims[] = " width=130 height=140";
  TestSingleRewrite(kCuppaOPngFile, kContentTypePng, kContentTypePng,
                    kDoubledDims, kDoubledDims, false, true);
}

TEST_F(ImageRewriteTest, RespectsBaseUrl) {
  // Put original files into our fetcher.
  static const char kHtmlUrl[] = "http://image.test/base_url.html";
  static const char kPngUrl[] = "http://other_domain.test/foo/bar/a.png";
  static const char kJpegUrl[] = "http://other_domain.test/baz/b.jpeg";
  static const char kGifUrl[] = "http://other_domain.test/foo/c.gif";

  AddFileToMockFetcher(kPngUrl, kBikePngFile, kContentTypePng, 100);
  AddFileToMockFetcher(kJpegUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher(kGifUrl, kChefGifFile, kContentTypeGif, 100);

  // First two images are on base domain.  Last is on origin domain.
  const char html_format[] =
      "<head>\n"
      "  <base href='http://other_domain.test/foo/'>\n"
      "</head>\n"
      "<body>\n"
      "  <img src='%s'>\n"
      "  <img src='%s'>\n"
      "  <img src='%s'>\n"
      "</body>";

  GoogleString html_input =
      absl::StrFormat(html_format, "bar/a.png", "/baz/b.jpeg", "c.gif");

  // Rewrite
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  ParseUrl(kHtmlUrl, html_input);

  // Check for image files in the rewritten page.
  StringVector image_urls;
  CollectImgSrcs("base_url-links", output_buffer_, &image_urls);
  EXPECT_EQ(3UL, image_urls.size());
  const GoogleString& new_png_url = image_urls[0];
  const GoogleString& new_jpeg_url = image_urls[1];
  const GoogleString& new_gif_url = image_urls[2];

  // Sanity check that we changed the URL.
  EXPECT_NE("bar/a.png", new_png_url);
  EXPECT_NE("/baz/b.jpeg", new_jpeg_url);
  EXPECT_NE("c.gif", new_gif_url);

  GoogleString expected_output =
      absl::StrFormat(html_format, new_png_url.c_str(), new_jpeg_url.c_str(),
                      new_gif_url.c_str());

  EXPECT_EQ(AddHtmlBody(expected_output), output_buffer_);

  GoogleUrl base_gurl("http://other_domain.test/foo/");
  GoogleUrl new_png_gurl(base_gurl, new_png_url);
  EXPECT_TRUE(new_png_gurl.IsWebValid());
  GoogleUrl encoded_png_gurl(EncodeWithBase("http://other_domain.test/",
                                            "http://other_domain.test/foo/bar/",
                                            "x", "0", "a.png", "x"));
  EXPECT_EQ(encoded_png_gurl.AllExceptLeaf(), new_png_gurl.AllExceptLeaf());

  GoogleUrl new_jpeg_gurl(base_gurl, new_jpeg_url);
  EXPECT_TRUE(new_jpeg_gurl.IsWebValid());
  GoogleUrl encoded_jpeg_gurl(EncodeWithBase("http://other_domain.test/",
                                             "http://other_domain.test/baz/",
                                             "x", "0", "b.jpeg", "x"));
  EXPECT_EQ(encoded_jpeg_gurl.AllExceptLeaf(), new_jpeg_gurl.AllExceptLeaf());

  GoogleUrl new_gif_gurl(base_gurl, new_gif_url);
  EXPECT_TRUE(new_gif_gurl.IsWebValid());
  GoogleUrl encoded_gif_gurl(EncodeWithBase("http://other_domain.test/",
                                            "http://other_domain.test/foo/",
                                            "x", "0", "c.gif", "x"));
  EXPECT_EQ(encoded_gif_gurl.AllExceptLeaf(), new_gif_gurl.AllExceptLeaf());
}

TEST_F(ImageRewriteTest, FetchInvalid) {
  // Make sure that fetching invalid URLs cleanly reports a problem by
  // calling Done(false).
  AddFilter(RewriteOptions::kRecompressJpeg);
  GoogleString out;

  // We are trying to test with an invalid encoding. By construction,
  // Encode cannot make an invalid encoding.  However we can make one
  // using a PlaceHolder string and then mutating it.
  const char kPlaceholder[] = "PlaceHolder";
  GoogleString encoded_url = Encode("http://www.example.com/", "ic",
                                    "ABCDEFGHIJ", kPlaceholder, "jpg");
  GlobalReplaceSubstring(kPlaceholder, "70x53x,", &encoded_url);
  EXPECT_FALSE(FetchResourceUrl(encoded_url, &out));
}

TEST_F(ImageRewriteTest, UnresizedFetchFromOtherDirectoryStillNamesItsInput) {
  // The name in a fetched URL may place the input in a directory other than
  // the fetched URL's own (",_" in a name stands for "/"). When the image is
  // recompressed but not resized, the output is renamed to drop the dimension
  // prefix. That renamed URL is recorded for the input and later emitted into
  // pages, so it must still decode to the input it was made from.
  AddFilter(RewriteOptions::kRecompressJpeg);
  GoogleString image_url = StrCat(kTestDomain, "images/photo.jpg");
  AddFileToMockFetcher(image_url, kPuzzleJpgFile, kContentTypeJpeg, 100);
  GoogleString out;
  EXPECT_TRUE(FetchResourceUrl(
      StrCat(kTestDomain, "assets/x,_images,_photo.jpg.pagespeed.ic.0.jpg"),
      &out));

  Parse("other_directory", "<img src='images/photo.jpg'>");
  StringVector image_urls;
  CollectImgSrcs("other_directory", output_buffer_, &image_urls);
  ASSERT_EQ(1UL, image_urls.size());
  GoogleUrl rewritten_gurl(html_gurl(), image_urls[0]);
  StringVector decoded_urls;
  ASSERT_TRUE(rewrite_driver()->DecodeUrl(rewritten_gurl, &decoded_urls));
  ASSERT_EQ(1UL, decoded_urls.size());
  EXPECT_EQ(image_url, decoded_urls[0]);
}

TEST_F(ImageRewriteTest, UnresizedRewriteDropsDimensionPrefix) {
  // With resize_images on, the page's width and height go into the output
  // name before the image is looked at. Here they equal the image's own size,
  // so it is recompressed but not resized, and the name it ends up with must
  // carry no dimension prefix.
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFile), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);
  Parse("natural_size",
        StrCat("<img src='", kPuzzleJpgFile, "' width='1023' height='766'>"));
  StringVector image_urls;
  CollectImgSrcs("natural_size", output_buffer_, &image_urls);
  ASSERT_EQ(1UL, image_urls.size());
  GoogleUrl rewritten_gurl(html_gurl(), image_urls[0]);
  EXPECT_TRUE(rewritten_gurl.LeafSansQuery().starts_with(
      StrCat("x", kPuzzleJpgFile, ".pagespeed.ic.")))
      << image_urls[0];
}

TEST_F(ImageRewriteTest, Rewrite404) {
  // Make sure we don't fail when rewriting with invalid input.
  SetFetchResponse404("404.jpg");
  AddFilter(RewriteOptions::kRecompressJpeg);
  DebugWithMessage("<!--4xx status code, preventing rewriting of %url%-->");
  for (int i = 0; i < 2; ++i) {
    // Try twice to exercise the cached case.
    ValidateExpected("404", "<img src='404.jpg'>",
                     StrCat("<img src='404.jpg'>", DebugMessage("404.jpg")));
  }
}

TEST_F(ImageRewriteTest, CanonicalOnTimeout) {
  options()->ClearSignatureForTesting();
  options()->set_test_instant_fetch_rewrite_deadline(true);
  server_context()->ComputeSignature(options());

  AddFileToMockFetcher(StrCat(kTestDomain, "a.jpg"), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);

  GoogleString out_url(Encode(kTestDomain, "ic", "0", "a.jpg", "jpg"));
  GoogleString content;
  ResponseHeaders headers;

  EXPECT_EQ(0, statistics()
                   ->GetVariable(RewriteContext::kNumDeadlineAlarmInvocations)
                   ->Get());
  EXPECT_TRUE(RewriteTestBase::FetchResourceUrl(out_url, &content, &headers));
  EXPECT_EQ(1, statistics()
                   ->GetVariable(RewriteContext::kNumDeadlineAlarmInvocations)
                   ->Get());

  EXPECT_STREQ(
      ResponseHeaders::RelCanonicalHeaderValue(StrCat(kTestDomain, "a.jpg")),
      headers.Lookup1(HttpAttributes::kLink));

  // Now try with an existing canonical header. That should be preserved
  lru_cache()->Clear();
  AddToResponse(StrCat(kTestDomain, "a.jpg"), HttpAttributes::kLink,
                ResponseHeaders::RelCanonicalHeaderValue(
                    StrCat(kTestDomain, "nota.jpg")));
  EXPECT_TRUE(RewriteTestBase::FetchResourceUrl(out_url, &content, &headers));
  EXPECT_STREQ(
      ResponseHeaders::RelCanonicalHeaderValue(StrCat(kTestDomain, "nota.jpg")),
      headers.Lookup1(HttpAttributes::kLink));
}

TEST_F(ImageRewriteTest, HonorNoTransform) {
  // If cache-control: no-transform then we should serve the original URL
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  DebugWithMessage(
      "<!--Cache-control: no-transform, preventing rewriting of %url%-->");

  GoogleString url = StrCat(kTestDomain, "notransform.png");
  AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
  AddToResponse(url, HttpAttributes::kCacheControl, "no-transform");

  for (int i = 0; i < 2; ++i) {
    // Validate twice in case changes in cache from the first request alter the
    // second.
    ValidateExpected("NoTransform", StrCat("<img src=", url, ">"),
                     StrCat("<img src=", url, ">", DebugMessage(url)));
  }
}

TEST_F(ImageRewriteTest, YesTransform) {
  // Replicates above test but without no-transform to show that it works.  We
  // also verify that the data-pagespeed-no-defer attribute doesn't get removed
  // when we rewrite images.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  GoogleString url = StrCat(kTestDomain, "notransform.png");
  AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
  ValidateExpected(
      "YesTransform", StrCat("<img src=", url, " data-pagespeed-no-defer>"),
      StrCat("<img src=",
             Encode("http://test.com/", "ic", "0", "notransform.png", "png"),
             " data-pagespeed-no-defer>"));
  // Validate twice in case changes in cache from the first request alter the
  // second.
  ValidateExpected(
      "YesTransform", StrCat("<img src=", url, ">"),
      StrCat("<img src=",
             Encode("http://test.com/", "ic", "0", "notransform.png", "png"),
             ">"));
}

TEST_F(ImageRewriteTest, YesTransformWithOptionFalse) {
  // Verify rewrite happens even when no-transform is set, if the option is
  // set to false.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_disable_rewrite_on_no_transform(false);
  rewrite_driver()->AddFilters();

  GoogleString url = StrCat(kTestDomain, "notransform.png");
  AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
  AddToResponse(url, HttpAttributes::kCacheControl, "no-transform");
  ValidateExpected(
      "YesTransform", StrCat("<img src=", url, ">"),
      StrCat("<img src=",
             Encode("http://test.com/", "ic", "0", "notransform.png", "png"),
             ">"));
  // Validate twice in case changes in cache from the first request alter the
  // second.
  ValidateExpected(
      "YesTransform", StrCat("<img src=", url, ">"),
      StrCat("<img src=",
             Encode("http://test.com/", "ic", "0", "notransform.png", "png"),
             ">"));
}

TEST_F(ImageRewriteTest, NoExtensionCorruption) {
  TestCorruptUrl("%22", true /* append %22 */);
}

TEST_F(ImageRewriteTest, NoQueryCorruption) {
  TestCorruptUrl("?query", true /* append ?query*/);
}

TEST_F(ImageRewriteTest, NoWrongExtCorruption) {
  TestCorruptUrl(".html", false /* replace ext with .html */);
}

TEST_F(ImageRewriteTest, NoCrashOnInvalidDim) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "a.png"), kBikePngFile,
                       kContentTypePng, 100);

  ParseUrl(kTestDomain, "<img width=0 height=0 src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=0 height=42 src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=42 height=0 src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=\"-5\" height=\"5\" src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=\"-5\" height=\"0\" src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=\"-5\" height=\"-5\" src=\"a.png\">");
  ParseUrl(kTestDomain, "<img width=\"5\" height=\"-5\" src=\"a.png\">");
}

TEST_F(ImageRewriteTest, RewriteCacheExtendInteraction) {
  // There was a bug in async mode where rewriting failing would prevent
  // cache extension from working as well.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kExtendCacheImages);
  rewrite_driver()->AddFilters();

  // Provide a non-image file, so image rewrite fails (but cache extension
  // works)
  SetResponseWithDefaultHeaders("a.png", kContentTypePng, "Not a PNG", 600);

  ValidateExpected(
      "cache_extend_fallback", "<img src=a.png>",
      StrCat("<img src=", Encode("", "ce", "0", "a.png", "png"), ">"));
}

// http://github.com/apache/incubator-pagespeed-mod/issues/324
TEST_F(ImageRewriteTest, RetainExtraHeaders) {
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  rewrite_driver()->AddFilters();

  // Store image contents into fetcher.
  AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFile), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);
  TestRetainExtraHeaders(kPuzzleJpgFile, "ic", "jpg");
}

TEST_F(ImageRewriteTest, NestedConcurrentRewritesLimit) {
  // Make sure we're limiting # of concurrent rewrites properly even when we're
  // nested inside another filter, and that we do not cache that outcome
  // improperly.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_image_max_rewrites_at_once(1);
  options()->set_always_rewrite_css(true);
  rewrite_driver()->AddFilters();

  const char kPngFile[] = "a.png";
  const char kCssFile[] = "a.css";
  const char kCssTemplate[] = "div{background-image:url(%s)}";
  AddFileToMockFetcher(StrCat(kTestDomain, kPngFile), kBikePngFile,
                       kContentTypePng, 100);
  GoogleString in_css = absl::StrFormat(kCssTemplate, kPngFile);
  SetResponseWithDefaultHeaders(kCssFile, kContentTypeCss, in_css, 100);

  GoogleString out_css_url = Encode("", "cf", "0", kCssFile, "css");
  GoogleString out_png_url = Encode("", "ic", "0", kPngFile, "png");

  MarkTooBusyToWork();

  // If the nested context is too busy, we don't want the parent to partially
  // optimize.
  ValidateNoChanges("img_in_css", CssLinkHref(kCssFile));

  GoogleString out_css;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, out_css_url), &out_css));
  // Nothing changes in the HTML and a dropped image rewrite should be recorded.
  EXPECT_EQ(in_css, out_css);
  TimedVariable* drops = statistics()->GetTimedVariable(
      ImageRewriteFilter::kImageRewritesDroppedDueToLoad);
  EXPECT_EQ(1, drops->Get(TimedVariable::START));

  // Now rewrite it again w/o any load. We should get the image link
  // changed.
  UnMarkTooBusyToWork();
  ValidateExpected("img_in_css", CssLinkHref(kCssFile),
                   CssLinkHref(out_css_url));
  GoogleString expected_out_css =
      absl::StrFormat(kCssTemplate, out_png_url.c_str());
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, out_css_url), &out_css));
  // This time, however, CSS should be altered (and the drop count still be 1).
  EXPECT_EQ(expected_out_css, out_css);
  EXPECT_EQ(1, drops->Get(TimedVariable::START));
}

TEST_F(ImageRewriteTest, GifToPngTestWithResizeWithOptimize) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  rewrite_driver()->AddFilters();
  const char kResizedDims[] = " width=48 height=64";
  // With resize and optimization. Translating gif to png.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng,
                    kResizedDims, kResizedDims, true, false);
}

TEST_F(ImageRewriteTest, GifToPngTestResizeEnableGifToPngDisabled) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "", "",
                    false, false);
  const char kResizedDims[] = " width=48 height=64";
  // Not traslating gifs to pngs.
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif,
                    kResizedDims, kResizedDims, false, false);
}

TEST_F(ImageRewriteTest, GifToPngTestWithoutResizeWithOptimize) {
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  rewrite_driver()->AddFilters();
  // Without resize and with optimization
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypePng, "", "",
                    true, false);
}

// TODO(poojatandon): Add a test where .gif file size increases on optimization.

TEST_F(ImageRewriteTest, GifToPngTestWithoutResizeWithoutOptimize) {
  // Without resize and without optimization
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, "", "",
                    false, false);
}

TEST_F(ImageRewriteTest, GifToJpegTestWithoutResizeWithOptimize) {
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  // Without resize and with optimization
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeJpeg, "", "",
                    true, false);
}

TEST_F(ImageRewriteTest, GifToWebpTestWithResizeWithOptimize) {
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();
  const char kResizedDims[] = " width=48 height=64";
  // With resize and optimization
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeWebp,
                    kResizedDims, kResizedDims, true, false);
  TestConversionVariables(0, 1, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

TEST_F(ImageRewriteTest, GifToWebpTestWithoutResizeWithOptimize) {
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();
  // Without resize and with optimization
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeWebp, "", "",
                    true, false);
  TestConversionVariables(0, 1, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

// The PNG lossy fallback, end to end through the filter: a smooth opaque PNG
// the photo detector calls graphics is stored as lossless WebP unless
// PngLossyFallbackMaxSizePercent is set, in which case a much smaller lossy
// WebP that passes the local quality guard is served instead.
TEST_F(ImageRewriteTest, PngLossyFallbackEndToEnd) {
  StdioFileSystem stdio_file_system;
  GoogleString png;
  ASSERT_TRUE(stdio_file_system.ReadFile(
      StrCat(GTestSrcDir(),
             "/test/pagespeed/kernel/image/testdata/png/"
             "smooth_noisy_blobs.png")
          .c_str(),
      &png, message_handler()));

  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_png_lossy_fallback_max_size_percent(20);
  rewrite_driver()->AddFilters();
  SetupForWebpLossless();

  const GoogleString url = StrCat(kTestDomain, "blobs.png");
  SetResponseWithDefaultHeaders(url, kContentTypePng, png, 100);
  ParseUrl(StrCat(kTestDomain, "test.html"), StrCat("<img src='", url, "'>"));

  EXPECT_THAT(output_buffer_, HasSubstr("lossy trial adopted"));
  EXPECT_EQ(
      1, statistics()
             ->GetVariable(ImageRewriteFilter::kImagePngLossyFallbackAttempted)
             ->Get());
  EXPECT_EQ(1,
            statistics()
                ->GetVariable(ImageRewriteFilter::kImagePngLossyFallbackAdopted)
                ->Get());
  EXPECT_EQ(0,
            statistics()
                ->GetVariable(
                    ImageRewriteFilter::kImagePngLossyFallbackRejectedQuality)
                ->Get());

  StringVector image_urls;
  CollectImgSrcs(url, output_buffer_, &image_urls);
  ASSERT_EQ(1, image_urls.size());
  EXPECT_TRUE(StringPiece(image_urls[0]).ends_with(".webp")) << image_urls[0];
  GoogleString served;
  ASSERT_TRUE(FetchResourceUrl(image_urls[0], &served));
  ASSERT_GT(served.size(), 16);
  EXPECT_EQ("RIFF", served.substr(0, 4));
  EXPECT_EQ("VP8 ", served.substr(12, 4));  // lossy, not "VP8L"
  EXPECT_LT(served.size() * 5, png.size());
}

TEST_F(ImageRewriteTest, InlinableImagesInsertedIntoPropertyCache) {
  // If image_inlining_identify_and_cache_without_rewriting() is set in
  // RewriteOptions, images that would have been inlined are instead inserted
  // into the property cache.
  options()->set_image_inline_max_bytes(30000);
  options()->set_cache_small_images_unrewritten(true);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeGif, kChefDims,
                    kChefDims, false, false);
  EXPECT_STREQ("\"http://test.com/IronChef2.gif\"",
               FetchInlinablePropertyCacheValue()->value());
}

TEST_F(ImageRewriteTest, InlinableCssImagesInsertedIntoPropertyCache) {
  // If image_inlining_identify_and_cache_without_rewriting() is set in
  // RewriteOptions, CSS images that would have been inlined are instead
  // inserted into the property cache.
  options()->set_image_inline_max_bytes(30000);
  options()->set_cache_small_images_unrewritten(true);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  rewrite_driver()->AddFilters();
  const char kPngFile1[] = "a.png";
  const char kPngFile2[] = "b.png";
  AddFileToMockFetcher(StrCat(kTestDomain, kPngFile1), kBikePngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher(StrCat(kTestDomain, kPngFile2), kCuppaTPngFile,
                       kContentTypePng, 100);
  const char kCssFile[] = "a.css";
  // We include a duplicate image here to verify that duplicate suppression
  // is working.
  GoogleString css_contents = absl::StrFormat(
      "div{background-image:url(%s)}"
      "h1{background-image:url(%s)}"
      "p{background-image:url(%s)}",
      kPngFile1, kPngFile1, kPngFile2);
  SetResponseWithDefaultHeaders(kCssFile, kContentTypeCss, css_contents, 100);
  // Parse the CSS and ensure contents are unchanged.
  GoogleString out_css_url = Encode("", "cf", "0", kCssFile, "css");
  GoogleString out_css;
  StringAsyncFetch async_fetch(
      RequestContext::NewTestRequestContext(server_context()->thread_system()),
      &out_css);
  ResponseHeaders response;
  async_fetch.set_response_headers(&response);
  EXPECT_TRUE(rewrite_driver_->FetchResource(StrCat(kTestDomain, out_css_url),
                                             &async_fetch));
  rewrite_driver_->WaitForShutDown();
  EXPECT_TRUE(async_fetch.success());

  // The CSS is unmodified and the image URL is stored in the property cache.
  EXPECT_STREQ(css_contents, out_css);
  // The expected URLs are present.
  StringPieceVector urls;
  StringSet expected_urls;
  expected_urls.insert("\"http://test.com/a.png\"");
  expected_urls.insert("\"http://test.com/b.png\"");
  SplitStringPieceToVector(FetchInlinablePropertyCacheValue()->value(), ",",
                           &urls, false);
  EXPECT_EQ(expected_urls.size(), urls.size());
  for (auto url : urls) {
    EXPECT_EQ(1, expected_urls.count(url.as_string()));
  }
}

TEST_F(ImageRewriteTest, RewritesDroppedDueToNoSavingNoResizeTest) {
  Histogram* rewrite_latency_ok =
      statistics()->GetHistogram(ImageRewriteFilter::kImageRewriteLatencyOkMs);
  Histogram* rewrite_latency_failed = statistics()->GetHistogram(
      ImageRewriteFilter::kImageRewriteLatencyFailedMs);
  rewrite_latency_ok->Clear();
  rewrite_latency_failed->Clear();

  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  const char kOriginalDims[] = " width=65 height=70";
  TestSingleRewrite(kCuppaOPngFile, kContentTypePng, kContentTypePng,
                    kOriginalDims, kOriginalDims, false, false);
  Variable* rewrites_drops = statistics()->GetVariable(
      ImageRewriteFilter::kImageRewritesDroppedNoSavingNoResize);
  EXPECT_EQ(1, rewrites_drops->Get());
  EXPECT_EQ(0, rewrite_latency_ok->Count());
  EXPECT_EQ(1, rewrite_latency_failed->Count());
}

TEST_F(ImageRewriteTest, RewritesDroppedDueToMIMETypeUnknownTest) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  const char kOriginalDims[] = " width=10 height=10";
  TestSingleRewrite(kSmallDataFile, kContentTypePng, kContentTypePng,
                    kOriginalDims, kOriginalDims, false, false);
  Variable* rewrites_drops = statistics()->GetVariable(
      ImageRewriteFilter::kImageRewritesDroppedMIMETypeUnknown);
  EXPECT_EQ(1, rewrites_drops->Get());
}

// SVG and ICO files are sent as they are. That is not a sign of a damaged
// file, so they are counted apart from the images of unknown format.
TEST_F(ImageRewriteTest, SvgAndIcoAreNotCountedAsUnknown) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  const char kIco[] =
      "\0\0\1\0\1\0"
      "\x10\x10\0\0\1\0\x20\0\4\0\0\0\x16\0\0\0"
      "data";
  ResponseHeaders svg_headers;
  SetDefaultLongCacheHeaders(&kContentTypeXml, &svg_headers);
  svg_headers.Replace(HttpAttributes::kContentType, "image/svg+xml");
  svg_headers.ComputeCaching();
  SetFetchResponse(AbsolutifyUrl("a.svg"), svg_headers,
                   "<?xml version='1.0'?><svg></svg>");
  SetResponseWithDefaultHeaders("b.ico", kContentTypeIco,
                                StringPiece(kIco, sizeof(kIco) - 1), 100);
  SetResponseWithDefaultHeaders("damaged.png", kContentTypePng,
                                "\x89PXG\r\n\x1a\n is not a PNG", 100);
  Variable* unsupported = statistics()->GetVariable(
      ImageRewriteFilter::kImageRewritesDroppedUnsupportedFormat);
  Variable* unknown = statistics()->GetVariable(
      ImageRewriteFilter::kImageRewritesDroppedMIMETypeUnknown);
  Variable* dropped =
      statistics()->GetVariable("image_rewrites_dropped_intentionally");

  ValidateNoChanges("supported", "<img src=\"a.svg\"><img src=\"b.ico\">");
  EXPECT_EQ(2, unsupported->Get());
  EXPECT_EQ(0, unknown->Get());
  EXPECT_EQ(2, dropped->Get());

  ValidateNoChanges("damaged", "<img src=\"damaged.png\">");
  EXPECT_EQ(2, unsupported->Get());
  EXPECT_EQ(1, unknown->Get());
  EXPECT_EQ(3, dropped->Get());
}

TEST_F(ImageRewriteTest, JpegQualityForSmallScreens) {
  ResetUserAgent(
      "Mozilla/5.0 (Linux; U; Android 4.0.1; en-us; "
      "Galaxy Nexus Build/ICL27) AppleWebKit/534.30 (KHTML, like Gecko) "
      "Version/4.0 Mobile Safari/534.30");
  ImageRewriteFilter image_rewrite_filter(rewrite_driver());
  ResourceContext ctx;
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  const ResourcePtr res_ptr(
      rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
          "data:image/png;base64,test"));
  std::unique_ptr<Image::CompressionOptions> img_options(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));

  // Neither option is set explicitly, default is 70.
  EXPECT_EQ(70, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base image quality is set, but for_small_screens is not, return base.
  options()->ClearSignatureForTesting();
  options()->set_image_jpeg_recompress_quality_for_small_screens(-1);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(85, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base jpeg quality not set, but for_small_screens is, return small_screen.
  options()->ClearSignatureForTesting();
  options()->set_image_recompress_quality(-1);
  options()->set_image_jpeg_recompress_quality_for_small_screens(20);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(20, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Neither jpeg quality is set, return -1.
  options()->ClearSignatureForTesting();
  options()->set_image_recompress_quality(-1);
  options()->set_image_jpeg_recompress_quality_for_small_screens(-1);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(-1, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base and for_small_screen options are set; mobile
  options()->ClearSignatureForTesting();
  options()->set_image_jpeg_recompress_quality(85);
  options()->set_image_jpeg_recompress_quality_for_small_screens(20);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(20, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Non-mobile UA.
  ResetUserAgent(
      "Mozilla/5.0 (Windows; U; Windows NT 5.1; "
      "en-US) AppleWebKit/525.13 (KHTML, like Gecko) Chrome/0.A.B.C "
      "Safari/525.13");
  ctx.Clear();
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(85, img_options->jpeg_quality);
  EXPECT_FALSE(ctx.may_use_small_screen_quality());

  // Mobile UA
  ResetUserAgent("iPhone OS Safari");
  options()->ClearSignatureForTesting();
  options()->set_image_jpeg_recompress_quality_for_small_screens(70);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(70, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Although the regular (desktop) quality is smaller, it won't affect the
  // quality used for mobile.
  ResetUserAgent("iPhone OS Safari");
  options()->ClearSignatureForTesting();
  options()->set_image_jpeg_recompress_quality_for_small_screens(70);
  options()->set_image_jpeg_recompress_quality(60);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(70, img_options->jpeg_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());
}

TEST_F(ImageRewriteTest, WebPQualityForSmallScreens) {
  ResetUserAgent(
      "Mozilla/5.0 (Linux; U; Android 4.0.1; en-us; "
      "Galaxy Nexus Build/ICL27) AppleWebKit/534.30 (KHTML, like Gecko) "
      "Version/4.0 Mobile Safari/534.30");
  ImageRewriteFilter image_rewrite_filter(rewrite_driver());
  ResourceContext ctx;
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  const ResourcePtr res_ptr(
      rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
          "data:image/png;base64,test"));
  std::unique_ptr<Image::CompressionOptions> img_options(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));

  // Neither option is set, default is 70.
  EXPECT_EQ(70, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base webp quality set, but for_small_screens is not, return base quality.
  ctx.Clear();
  options()->ClearSignatureForTesting();
  options()->set_image_webp_recompress_quality(85);
  options()->set_image_webp_recompress_quality_for_small_screens(-1);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(85, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base webp quality not set, but for_small_screens is, return small_screen.
  options()->ClearSignatureForTesting();
  options()->set_image_recompress_quality(-1);
  options()->set_image_webp_recompress_quality(-1);
  options()->set_image_webp_recompress_quality_for_small_screens(20);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(20, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base and for_small_screen options are set; mobile
  options()->ClearSignatureForTesting();
  options()->set_image_webp_recompress_quality(85);
  options()->set_image_webp_recompress_quality_for_small_screens(20);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(20, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Non-mobile UA.
  ResetUserAgent(
      "Mozilla/5.0 (Windows; U; Windows NT 5.1; "
      "en-US) AppleWebKit/525.13 (KHTML, like Gecko) Chrome/0.A.B.C "
      "Safari/525.13");
  ctx.Clear();
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(85, img_options->webp_quality);
  EXPECT_FALSE(ctx.may_use_small_screen_quality());

  // Mobile UA
  ResetUserAgent("iPhone OS Safari");
  ctx.Clear();
  options()->ClearSignatureForTesting();
  options()->set_image_webp_recompress_quality_for_small_screens(70);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(70, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Although the regular (desktop) quality is smaller, it won't affect the
  // quality used for mobile.
  ResetUserAgent("iPhone OS Safari");
  ctx.Clear();
  options()->ClearSignatureForTesting();
  options()->set_image_webp_recompress_quality_for_small_screens(70);
  options()->set_image_webp_recompress_quality(55);
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(70, img_options->webp_quality);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());
}

void SetNumberOfScans(int num_scans, int num_scans_small_screen,
                      const ResourcePtr& res_ptr, RewriteOptions* options,
                      RewriteDriver* rewrite_driver,
                      ImageRewriteFilter* image_rewrite_filter,
                      ResourceContext* ctx,
                      std::unique_ptr<Image::CompressionOptions>* img_options) {
  static const int DO_NOT_SET = -10;
  ctx->Clear();
  if ((num_scans != DO_NOT_SET) || (num_scans_small_screen != DO_NOT_SET)) {
    options->ClearSignatureForTesting();
    if (num_scans != DO_NOT_SET) {
      options->set_image_jpeg_num_progressive_scans(num_scans);
    }
    if (num_scans_small_screen != DO_NOT_SET) {
      options->set_image_jpeg_num_progressive_scans_for_small_screens(
          num_scans_small_screen);
    }
  }
  image_rewrite_filter->EncodeUserAgentIntoResourceContext(ctx);
  img_options->reset(
      image_rewrite_filter->ImageOptionsForLoadedResource(*ctx, res_ptr));
}

TEST_F(ImageRewriteTest, JpegProgressiveScansForSmallScreens) {
  static const int DO_NOT_SET = -10;
  ResetUserAgent(
      "Mozilla/5.0 (Linux; U; Android 4.0.1; en-us; "
      "Galaxy Nexus Build/ICL27) AppleWebKit/534.30 (KHTML, like Gecko) "
      "Version/4.0 Mobile Safari/534.30");
  ImageRewriteFilter image_rewrite_filter(rewrite_driver());
  ResourceContext ctx;
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  const ResourcePtr res_ptr(
      rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
          "data:image/png;base64,test"));
  std::unique_ptr<Image::CompressionOptions> img_options(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));

  // Neither option is set, default is -1.
  EXPECT_EQ(-1, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base jpeg num scans set, but for_small_screens is not, return
  // base num scans.
  SetNumberOfScans(8, -1, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(8, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base jpeg quality not set, but for_small_screens is, return small_screen.
  SetNumberOfScans(DO_NOT_SET, 2, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(2, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Base and for_small_screen options are set; mobile.
  SetNumberOfScans(8, 2, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(2, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Non-mobile UA.
  ResetUserAgent(
      "Mozilla/5.0 (Windows; U; Windows NT 5.1; "
      "en-US) AppleWebKit/525.13 (KHTML, like Gecko) Chrome/0.A.B.C "
      "Safari/525.13");
  SetNumberOfScans(DO_NOT_SET, DO_NOT_SET, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(8, img_options->jpeg_num_progressive_scans);
  EXPECT_FALSE(ctx.may_use_small_screen_quality());

  // Mobile UA
  ResetUserAgent("iPhone OS Safari");
  SetNumberOfScans(DO_NOT_SET, 2, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(2, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());

  // Although the regular (desktop) number of scans is smaller, it won't affect
  // that used for mobile.
  ResetUserAgent("iPhone OS Safari");
  SetNumberOfScans(2, 8, res_ptr, options(), rewrite_driver(),
                   &image_rewrite_filter, &ctx, &img_options);
  EXPECT_EQ(8, img_options->jpeg_num_progressive_scans);
  EXPECT_TRUE(ctx.may_use_small_screen_quality());
}

TEST_F(ImageRewriteTest, ProgressiveJpegThresholds) {
  GoogleString image_data;
  ASSERT_TRUE(LoadFile(kPuzzleJpgFile, &image_data));
  Image::CompressionOptions* options = new Image::CompressionOptions;
  options->recompress_jpeg = true;
  std::unique_ptr<Image> image(NewImage(image_data, kPuzzleJpgFile, "", options,
                                        timer(), message_handler()));

  // Since we haven't established a size, resizing won't happen.
  ImageDim dims;
  EXPECT_TRUE(ImageTestingPeer::ShouldConvertToProgressive(-1, image.get()));

  // Now provide a context, resizing the image to 10x10.  Of course
  // we should not convert that to progressive, because post-resizing
  // the image will be tiny.
  dims.set_width(10);
  dims.set_height(10);
  ImageTestingPeer::SetResizedDimensions(dims, image.get());
  EXPECT_FALSE(ImageTestingPeer::ShouldConvertToProgressive(-1, image.get()));

  // At 256x192, we are close to the tipping point, and whether we should
  // convert to progressive or not is dependent on the compression
  // level.
  dims.set_width(256);
  dims.set_height(192);
  ImageTestingPeer::SetResizedDimensions(dims, image.get());
  EXPECT_TRUE(ImageTestingPeer::ShouldConvertToProgressive(-1, image.get()));

  // Setting compression to 90.  The quality level is high, and our model
  // says we'll wind up with an image >10204 bytes, which is still
  // large enough to convert to progressive.
  EXPECT_TRUE(ImageTestingPeer::ShouldConvertToProgressive(90, image.get()));

  // Now set the compression to 75, which shrinks our image to <10k so
  // we should stop converting to progressive.
  EXPECT_FALSE(ImageTestingPeer::ShouldConvertToProgressive(75, image.get()));
}

TEST_F(ImageRewriteTest, CacheControlHeaderCheckForNonWebpUA) {
  GoogleString initial_image_url = StrCat(kTestDomain, kPuzzleJpgFile);
  const GoogleString kHtmlInput = StrCat("<img src='", initial_image_url, "'>");
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  ResetForWebp();

  GoogleString page_url = StrCat(kTestDomain, "test.html");
  // Store image contents into fetcher.
  AddFileToMockFetcher(initial_image_url, kPuzzleJpgFile, kContentTypeJpeg,
                       100);
  int64 start_time_ms = timer()->NowMs();
  ParseUrl(page_url, kHtmlInput);

  StringVector image_urls;
  CollectImgSrcs(initial_image_url, output_buffer_, &image_urls);
  EXPECT_EQ(1, image_urls.size());
  const GoogleUrl image_gurl(image_urls[0]);
  EXPECT_TRUE(image_gurl.LeafSansQuery().ends_with("webp"));
  const GoogleString& src_string = image_urls[0];

  ExpectStringAsyncFetch expect_callback(true, CreateRequestContext());
  EXPECT_TRUE(rewrite_driver()->FetchResource(src_string, &expect_callback));
  rewrite_driver()->WaitForCompletion();

  ResponseHeaders* response_headers = expect_callback.response_headers();
  EXPECT_TRUE(response_headers->IsProxyCacheable());
  EXPECT_EQ(Timer::kYearMs,
            response_headers->CacheExpirationTimeMs() - start_time_ms);
  // Set a non-webp UA.
  ResetUserAgent("");

  GoogleString new_image_url = StrCat(kTestDomain, kPuzzleJpgFile);
  page_url = StrCat(kTestDomain, "test.html");
  ParseUrl(page_url, kHtmlInput);

  CollectImgSrcs(new_image_url, output_buffer_, &image_urls);
  EXPECT_EQ(2, image_urls.size());
  const GoogleString& rewritten_url = image_urls[1];
  const GoogleUrl rewritten_gurl(rewritten_url);
  EXPECT_TRUE(rewritten_gurl.LeafSansQuery().ends_with("jpg"));

  GoogleString content;
  ResponseHeaders response;
  MD5Hasher hasher;
  GoogleString new_hash = hasher.Hash(output_buffer_);
  // Fetch a new rewritten url with a new hash so as to get a short cache
  // time.
  const GoogleString rewritten_url_new = StrCat(
      "http://test.com/x", kPuzzleJpgFile, ".pagespeed.ic.", new_hash, ".jpg");
  ASSERT_TRUE(FetchResourceUrl(rewritten_url_new, &content, &response));
  EXPECT_FALSE(response.IsProxyCacheable());
  // TTL will be 100s since resource creation, because that is the input
  // resource TTL and is lower than the 300s implicit cache TTL for hash
  // mismatch.
  EXPECT_EQ(100 * Timer::kSecondMs,
            response.CacheExpirationTimeMs() - start_time_ms);
}

TEST_F(ImageRewriteTest, RewriteImagesAddingOptionsToUrl) {
  AddRecompressImageFilters();
  options()->set_add_options_to_urls(true);
  options()->set_image_jpeg_recompress_quality(73);
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  GoogleString img_src;
  RewriteImageFromHtml("img", kContentTypeJpeg, &img_src);
  GoogleUrl img_gurl(html_gurl(), img_src);
  EXPECT_STREQ("", img_gurl.Query());
  ResourceNamer namer;
  EXPECT_TRUE(rewrite_driver()->Decode(img_gurl.LeafSansQuery(), &namer));
  EXPECT_STREQ("gp+jw+pj+rj+rp+rw+iq=73", namer.options());

  // Serve this from rewrite_driver(), which has the same cache & the
  // same options set so will have the canonical results.
  GoogleString golden_content, remote_content;
  ResponseHeaders golden_response, remote_response;
  EXPECT_TRUE(
      FetchResourceUrl(img_gurl.Spec(), &golden_content, &golden_response));
  // EXPECT_EQ(84204, golden_content.size());

  // TODO(jmarantz): We cannot test fetches using a flow that
  // resembles that of the server currently; we need a non-trivial
  // refactor to put the query-param processing into BlockingFetch.
  //
  // In the meantime we rely on system-tests to make sure we can fetch
  // what we rewrite.
  /*
  RewriteOptions* other_opts = other_server_context()->global_options();
  other_opts->ClearSignatureForTesting();
  other_opts->set_add_options_to_urls(true);
  other_server_context()->ComputeSignature(other_opts);
  ASSERT_TRUE(BlockingFetch(img_src, &remote_content,
                            other_server_context(), nullptr));
  ASSERT_EQ(golden_content.size(), remote_content.size());
  EXPECT_EQ(golden_content, remote_content);  // don't bother if sizes differ...
  */
}

TEST_F(ImageRewriteTest, ServeWebpFromColdCache) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  // First rewrite an HTML file with an image for a webp-compatible browser,
  // and collect the image URL.
  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  GoogleString img_src;
  ResetForWebp();
  Variable* webp_rewrite_count =
      statistics()->GetVariable(ImageRewriteFilter::kImageWebpRewrites);
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeWebp, &img_src);
  EXPECT_EQ(1, webp_rewrite_count->Get());
  GoogleUrl webp_gurl(html_gurl(), img_src);

  // Serve this image from cache. No further rewrites should be needed, since
  // the image was optimized when serving HTML.
  GoogleString golden_content, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &golden_content, &response));
  EXPECT_STREQ("image/webp", response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_EQ(0, webp_rewrite_count->Get());
  EXPECT_EQ(1, lru_cache()->num_hits());

  // Now clear the cache and fetch the resource again.  We will need to
  // reconstruct the image but we'll get the same result.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_EQ(1, webp_rewrite_count->Get());  // We had to reconstruct.
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_TRUE(content == golden_content);

  // Do the same test again, but don't clear the cache.
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_EQ(0, webp_rewrite_count->Get());  // No need to reconstruct...
  EXPECT_EQ(1, lru_cache()->num_hits());    // ...picked it up from cache.
  EXPECT_TRUE(content == golden_content);

  // Now set the user-agent to something that does not support webp,
  // and we should still reconstruct the webp when asked for it, since
  // we have called options()->set_serve_rewritten_webp_urls_to_any_agent(true)
  // above.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_EQ(1, webp_rewrite_count->Get());  // We had to reconstruct.
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_TRUE(content == golden_content);

  // Now turn off 'serve_rewritten_webp_urls_to_any_agent', and
  // we will serve the original jpeg instead, privately cached.
  options()->ClearSignatureForTesting();
  options()->set_serve_rewritten_webp_urls_to_any_agent(false);
  server_context()->ComputeSignature(options());

  // Don't clear the cache here, proving Issue 846 is fixed.
  ClearStats();
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(response.IsProxyCacheable());
  EXPECT_TRUE(response.IsBrowserCacheable());
  EXPECT_EQ(0, webp_rewrite_count->Get());  // Reconstruction not attempted.
  EXPECT_EQ(2, lru_cache()->num_hits());    // Hits, but result is invalid.
  EXPECT_FALSE(content == golden_content);
  EXPECT_GT(content.size(), golden_content.size());

  // All works fine anyway we if we clear the cache first.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(response.IsProxyCacheable());
  EXPECT_TRUE(response.IsBrowserCacheable());
  EXPECT_EQ(0, webp_rewrite_count->Get());  // Reconstruction not attempted.
  EXPECT_EQ(0, lru_cache()->num_hits());
  EXPECT_FALSE(content == golden_content);
  EXPECT_GT(content.size(), golden_content.size());

  // But if any webp-enabled client asks for the resource, we will serve
  // the webp to them.
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));

  // And we will continue to serve jpeg to other browsers.
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "none", &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
}

// AVIF statistics follow-up: proves the AVIF counter family is REGISTERED (via
// ImageRewriteFilter::InitStats) and bound to the filter's own
// avif_conversion_variables_, not merely incremented somewhere.  The
// image_test.cc coverage exercises Image::RewriteToAvif against a private
// SimpleStats; this exercises the production registration path, which is the
// half that fails silently -- a counter that exists on the stats page and
// always reads zero.
TEST_F(ImageRewriteTest, AvifStatsAreRegisteredAndIncremented) {
  UseMd5Hasher();
  AddRecompressImageFilters();
  // Deterministic minted format: no competing JPEG->WebP candidate.
  options()->DisableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);

  // GetVariable/GetHistogram return non-NULL only for names that InitStats
  // actually registered, so these lookups are themselves the registration
  // assertion.
  Variable* avif_rewrites =
      statistics()->GetVariable(ImageRewriteFilter::kImageAvifRewrites);
  ASSERT_TRUE(avif_rewrites != nullptr);
  Histogram* avif_from_jpeg_success = statistics()->GetHistogram(
      ImageRewriteFilter::kImageAvifFromJpegSuccessMs);
  ASSERT_TRUE(avif_from_jpeg_success != nullptr);
  Variable* avif_from_jpeg_timeouts =
      statistics()->GetVariable(ImageRewriteFilter::kImageAvifFromJpegTimeouts);
  ASSERT_TRUE(avif_from_jpeg_timeouts != nullptr);

  EXPECT_EQ(0, avif_rewrites->Get());
  EXPECT_EQ(0, avif_from_jpeg_success->Count());

  GoogleString img_src;
  ResetForAvif();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeAvif, &img_src);

  // One image was rewritten INTO AVIF ...
  EXPECT_EQ(1, avif_rewrites->Get());
  // ... and the JPEG->AVIF encode timing landed in the right bucket.
  EXPECT_EQ(1, avif_from_jpeg_success->Count());
  EXPECT_EQ(0, avif_from_jpeg_timeouts->Get());
}

// The low-resolution preview uses AvifTimeoutMs like the main encode. The image
// does not fit a 1 ms budget, so the AVIF conversion is declined for both.
TEST_F(ImageRewriteTest, LowResPreviewHonorsAvifTimeout) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);
  options()->EnableFilter(RewriteOptions::kDelayImages);
  options()->set_image_avif_timeout_ms(1);

  Histogram* avif_from_png_success = statistics()->GetHistogram(
      ImageRewriteFilter::kImageAvifFromPngSuccessMs);
  ASSERT_TRUE(avif_from_png_success != nullptr);
  Variable* avif_from_png_timeouts =
      statistics()->GetVariable(ImageRewriteFilter::kImageAvifFromPngTimeouts);
  ASSERT_TRUE(avif_from_png_timeouts != nullptr);

  ResetForAvif();
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kRedbrushAlphaPngFile);
  AddFileToMockFetcher(initial_url, kRedbrushAlphaPngFile, kContentTypePng,
                       100);
  ParseUrl(StrCat(kTestDomain, "preview.html"),
           StrCat("<img src='", initial_url, "'>"));

  EXPECT_EQ(2, avif_from_png_timeouts->Get());
  EXPECT_EQ(0, avif_from_png_success->Count());
}

// The AVIF sibling of ServeWebpFromColdCache. Mint a committed
// ".avif" URL with a both-capable client, then prove: cache-served fetches do
// not re-rewrite; cold-cache reconstruction (including by a NON-capable
// client, via serve-to-any-agent, whose ".avif" levels do not depend on the
// client) reproduces the IDENTICAL AVIF bytes; and with serve-to-any-agent off
// a non-capable client gets the original JPEG, privately cached -- from a
// WARM cache as well as a cold one, which is the case
// CacheCallback::IsCacheValid guards and the case the WebP twin has always
// covered at "Don't clear the cache here".
TEST_F(ImageRewriteTest, ServeAvifFromColdCache) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();
  const StringPiece kAvifMimeType = kContentTypeAvif.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  // Make the minted format deterministic: no competing JPEG->WebP candidate
  // (the AVIF-vs-WebP pick-smaller outcome is content-dependent).
  options()->DisableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  // First rewrite an HTML file with an image for a both-capable client
  // (WebP-lossless UA + Accept: image/avif) and collect the ".avif" URL.
  GoogleString img_src;
  ResetForAvif();
  Variable* image_rewrite_count =
      statistics()->GetVariable(ImageRewriteFilter::kImageRewrites);
  // The AVIF-specific counter, the exact analogue of the WebP twin's
  // kImageWebpRewrites: it counts only AVIF being produced, so a plain JPEG
  // recompression does not move it.
  Variable* avif_rewrite_count =
      statistics()->GetVariable(ImageRewriteFilter::kImageAvifRewrites);
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeAvif, &img_src);
  EXPECT_EQ(1, image_rewrite_count->Get());
  GoogleUrl avif_gurl(html_gurl(), img_src);

  // Serve this image from cache. No further rewrites should be needed, since
  // the image was optimized when serving HTML.
  GoogleString golden_content, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &golden_content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_EQ(0, image_rewrite_count->Get());

  // Now clear the cache and fetch the resource again. We will need to
  // reconstruct the image but we'll get the same result.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(1, image_rewrite_count->Get());  // We had to reconstruct.
  EXPECT_TRUE(content == golden_content);

  // Do the same test again, but don't clear the cache.
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(0, image_rewrite_count->Get());  // Served from cache.
  EXPECT_TRUE(content == golden_content);

  // Now set the user-agent to something that supports NEITHER format, and we
  // must still reconstruct the identical AVIF when asked for it, because
  // serve_rewritten_avif_urls_to_any_agent(true) is set, so a committed ".avif"
  // URL is fetched with the same AVIF-only levels for every client.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(1, image_rewrite_count->Get());  // We had to reconstruct.
  EXPECT_TRUE(content == golden_content);

  // Now turn off 'serve_rewritten_avif_urls_to_any_agent', and we will serve
  // the original jpeg instead, privately cached.
  options()->ClearSignatureForTesting();
  options()->set_serve_rewritten_avif_urls_to_any_agent(false);
  server_context()->ComputeSignature(options());

  // Deliberately do NOT clear the cache here, exactly as the WebP twin does
  // not. The committed ".avif" entry minted above is still warm, and its HTTP
  // cache key carries no requester capability, so this non-capable fetch HITS
  // it. Only CacheCallback::IsCacheValid can reject that hit; clearing the
  // cache first would exercise cold reconstruction instead and leave the warm
  // path -- the one the guard exists for -- untested.
  ClearStats();
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(response.IsProxyCacheable());
  EXPECT_TRUE(response.IsBrowserCacheable());
  EXPECT_EQ(0, avif_rewrite_count->Get());  // No AVIF produced for this client.
  EXPECT_EQ(2, lru_cache()->num_hits());    // Hits, but result is invalid.
  EXPECT_FALSE(content == golden_content);
  EXPECT_GT(content.size(), golden_content.size());
  // The generic counter DOES move (which the WebP twin does not pin): this
  // filter set
  // leaves plain JPEG recompression available to a non-capable client, so the
  // rejected AVIF hit falls through to one ordinary image rewrite. Pinned
  // rather than left implicit, so the difference from the WebP twin is a
  // recorded fact and not a silent divergence.
  EXPECT_EQ(1, image_rewrite_count->Get());

  // And it still works when the cache is cold, as it did before.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "null", &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(content == golden_content);

  // But if a both-capable client asks for the resource, we will serve the
  // AVIF to them.
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
}

// A ".webp" resource URL rebuilt on a cold cache is always WebP.
TEST_F(ImageRewriteTest, WebpUrlIsRebuiltAsWebpOnColdCache) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  // A WebP-only client gets a ".webp" URL in the page.
  GoogleString img_src;
  ResetForWebp();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeWebp, &img_src);
  GoogleUrl webp_gurl(html_gurl(), img_src);

  GoogleString golden_content, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &golden_content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));

  // Cold cache, fetched by a different client.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(webp_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_TRUE(content == golden_content);

  // A WebP-only client gets the same WebP.
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(content == golden_content);

  // The same on a cold cache fetched by a WebP-only client.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(content == golden_content);
  EXPECT_TRUE(FetchAvif(webp_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(content == golden_content);
}

// The same when only the stored ".webp" response is gone: the page's result
// for a client that accepts both formats (an ".avif" URL) is still cached, and
// the ".webp" URL must not be answered from it.
TEST_F(ImageRewriteTest, WebpUrlIsNotAnsweredFromTheAvifResult) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  // A WebP-only client gets a ".webp" URL in the page...
  GoogleString webp_src;
  ResetForWebp();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeWebp, &webp_src);
  GoogleUrl webp_gurl(html_gurl(), webp_src);

  // ...and a client that accepts both gets an ".avif" URL for the same image.
  ResetForAvif();
  ParseUrl("http://rewrite_image.test/RewriteImage.html",
           "<head/><body><img src=\"Puzzle.jpg\"/></body>");
  StringVector img_srcs;
  CollectImgSrcs("WebpUrlIsNotAnsweredFromTheAvifResult", output_buffer_,
                 &img_srcs);
  ASSERT_EQ(1UL, img_srcs.size());
  EXPECT_TRUE(StringPiece(img_srcs[0]).ends_with(".avif")) << img_srcs[0];

  GoogleString golden_content, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &golden_content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));

  // Drop only the stored ".webp" response.
  lru_cache()->Delete(HttpCacheKey(webp_gurl.Spec()));
  EXPECT_TRUE(FetchAvif(webp_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(content == golden_content);
  EXPECT_TRUE(FetchWebp(webp_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(content == golden_content);
}

// An ".avif" resource URL rebuilt on a cold cache is always AVIF, even where
// WebP would have been the smaller result.
TEST_F(ImageRewriteTest, AvifUrlIsRebuiltAsAvifOnColdCache) {
  const StringPiece kAvifMimeType = kContentTypeAvif.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);
  // Make WebP the smaller of the two whenever both are tried.
  options()->set_image_webp_recompress_quality(5);
  options()->set_image_avif_recompress_quality(85);

  // A client that accepts AVIF but not WebP gets an ".avif" URL in the page.
  GoogleString img_src;
  ClearRewriteDriver();
  SetCurrentUserAgent("null");
  AddRequestAttribute(HttpAttributes::kAccept, "image/avif");
  SetDriverRequestHeaders();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  RewriteImageFromHtml("img", kContentTypeAvif, &img_src);
  GoogleUrl avif_gurl(html_gurl(), img_src);

  // The premise: at these qualities a client that accepts both formats gets
  // WebP for this image, so a rebuild offered both would choose WebP.
  ResetForAvif();
  ParseUrl("http://rewrite_image.test/RewriteImage.html",
           "<head/><body><img src=\"Puzzle.jpg\"/></body>");
  StringVector both_srcs;
  CollectImgSrcs("AvifUrlIsRebuiltAsAvifOnColdCache", output_buffer_,
                 &both_srcs);
  ASSERT_EQ(1UL, both_srcs.size());
  ASSERT_TRUE(StringPiece(both_srcs[0]).ends_with(".webp")) << both_srcs[0];

  GoogleString content;
  ResponseHeaders response;

  // Cold cache, fetched by a client that accepts both formats.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));

  // A WebP-only client gets AVIF as well.
  EXPECT_TRUE(FetchWebp(avif_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));

  // The same on a cold cache fetched by a WebP-only client.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(avif_gurl.Spec(), "webp", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_TRUE(FetchAvif(avif_gurl.Spec(), "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
}

// An ".avif" URL made from an animated GIF is rebuilt as animated AVIF when
// its stored copy is gone, as when the page was rewritten.
TEST_F(ImageRewriteTest, AnimatedAvifUrlIsRebuiltAsAnimatedAvif) {
  const StringPiece kAvifMimeType = kContentTypeAvif.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertToAvifAnimated);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  ResetForAvif();
  const GoogleString url =
      RewriteOneImagePage("animated.gif", kCradleAnimation, kContentTypeGif);
  ASSERT_TRUE(StringPiece(url).ends_with(".avif")) << url;

  GoogleString page_copy, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchAvif(url, "avif", &page_copy, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  // An animated AVIF file declares the "avis" brand.
  ASSERT_NE(GoogleString::npos, page_copy.substr(0, 32).find("avis"));

  // Only the stored ".avif" response is gone.
  lru_cache()->Delete(HttpCacheKey(url));
  EXPECT_TRUE(FetchAvif(url, "avif", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_NE(GoogleString::npos, content.substr(0, 32).find("avis"));

  // Cold cache, and a client that accepts neither format.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(url, "null", &content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_NE(GoogleString::npos, content.substr(0, 32).find("avis"));
}

// The same for a ".webp" URL made from an animated GIF.
TEST_F(ImageRewriteTest, AnimatedWebpUrlIsRebuiltAsAnimatedWebp) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);

  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();
  const GoogleString url =
      RewriteOneImagePage("animated.gif", kCradleAnimation, kContentTypeGif);
  ASSERT_TRUE(StringPiece(url).ends_with(".webp")) << url;

  GoogleString page_copy, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(url, "webp", &page_copy, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  // An animated WebP file carries an "ANIM" chunk.
  ASSERT_NE(GoogleString::npos, page_copy.find("ANIM"));

  // Only the stored ".webp" response is gone.
  lru_cache()->Delete(HttpCacheKey(url));
  EXPECT_TRUE(FetchWebp(url, "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(page_copy, content);

  // Cold cache, and a client that accepts neither format.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(url, "null", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(page_copy, content);
}

// With convert_to_webp_animated on and convert_to_webp_lossless off, a still
// graphic PNG becomes lossless WebP for the page; its ".webp" URL is rebuilt
// the same way.
TEST_F(ImageRewriteTest, StillPngWebpUrlIsRebuiltAsWebp) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);

  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();
  const GoogleString url =
      RewriteOneImagePage("still.png", kCuppaPngFile, kContentTypePng);
  ASSERT_TRUE(StringPiece(url).ends_with(".webp")) << url;

  GoogleString page_copy, content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(url, "webp", &page_copy, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));

  // Only the stored ".webp" response is gone.
  lru_cache()->Delete(HttpCacheKey(url));
  EXPECT_TRUE(FetchWebp(url, "webp", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(page_copy, content);

  // Cold cache, and a client that accepts neither format.
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(url, "null", &content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  EXPECT_EQ(page_copy, content);
}

// ---- Committed-URL cache-key reconcile ----
//
// The metadata cache key folds BOTH capability dimensions (libwebp_level and
// avif_level). When a committed rewritten URL (".avif"/".webp") is fetched
// under the matching serve-to-any-agent option, SetWebpAndMobileUserAgent +
// SetAvifCapability set the same format levels for every client, carrying the
// capability for the named format only.
// The minting keys are derived from real requests via the production
// SetLibWebpLevel/SetAvifLevel, never hand-assembled.

// AVIF originals are served as they are: no decoder is created for them.
class AvifOriginalTest : public ImageRewriteTest {
 protected:
  class WaitFetch : public StringAsyncFetch {
   public:
    WaitFetch(const RequestContextPtr& request, GoogleString* content,
              ThreadSystem* threads)
        : StringAsyncFetch(request, content), sync_(threads) {}
    void HandleDone(bool ok) override {
      StringAsyncFetch::HandleDone(ok);
      sync_.Notify();
    }
    void Wait() { sync_.Wait(); }

   private:
    WorkerTestBase::SyncPoint sync_;
  };

  void MakeAvif() {
    GoogleString jpeg;
    ASSERT_TRUE(LoadFile(kPuzzleJpgFile, &jpeg));
    Image::CompressionOptions* encode = new Image::CompressionOptions;
    encode->recompress_jpeg = true;
    encode->convert_jpeg_to_avif = true;
    encode->preferred_avif = pagespeed::image_compression::LIBAVIF_LOSSY;
    // A quality well above that of the filter, so that recompressing it would
    // save bytes.
    encode->avif_quality = 95;
    std::unique_ptr<Image> image(NewImage(jpeg, "a.jpg", GTestTempDir(), encode,
                                          timer(), message_handler()));
    image->output_size();
    ASSERT_EQ(IMAGE_AVIF, image->image_type());
    avif_ = image->Contents().as_string();
  }

  // Serves the AVIF, with or without a type, and CSS that refers to it.
  void Serve(StringPiece name, const ContentType* type) {
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(&kContentTypeAvif, &headers);
    headers.RemoveAll(HttpAttributes::kContentType);
    if (type != nullptr) {
      headers.Add(HttpAttributes::kContentType, type->mime_type());
    }
    headers.ComputeCaching();
    SetFetchResponse(StrCat(kTestDomain, name), headers, avif_);
    SetResponseWithDefaultHeaders(StrCat(name, ".css"), kContentTypeCss,
                                  Css(name), 100);
  }

  // Two backgrounds that could go in one sprite.
  static GoogleString Css(StringPiece name) {
    return StrCat("#a{background:url(", name,
                  ") 0 0;width:10px;height:10px}"
                  "#b{background:url(",
                  name, ") 0 -20px;width:10px;height:10px}");
  }

  // Starts a request with empty caches.
  void NewRequest() {
    lru_cache()->Clear();
    ResetForAvif();
    before_ = pagespeed::image_compression::AvifDecodersCreatedForTesting();
  }

  // How many decoders this request created.
  int Created() {
    return pagespeed::image_compression::AvifDecodersCreatedForTesting() -
           before_;
  }

  void FetchInPlace(StringPiece name, GoogleString* content) {
    content->clear();
    // An image without a type can finish after the driver.
    WaitFetch fetch(rewrite_driver()->request_context(), content,
                    server_context()->thread_system());
    EXPECT_TRUE(
        rewrite_driver()->FetchResource(StrCat(kTestDomain, name), &fetch));
    fetch.Wait();
    rewrite_driver()->WaitForShutDown();
    ClearRewriteDriver();
    EXPECT_TRUE(fetch.success()) << name;
  }

  // Requests the image in every way that rewrites images.
  void RequestInEveryWay() {
    ASSERT_NO_FATAL_FAILURE(MakeAvif());
    const struct {
      const char* name;
      const ContentType* type;
    } kImages[] = {{"a.avif", &kContentTypeAvif},
                   {"b.jpg", &kContentTypeJpeg},
                   {"c.png", &kContentTypePng},
                   {"d.jpg", nullptr}};
    for (const auto& image : kImages) {
      const StringPiece name = image.name;
      Serve(name, image.type);
      const struct {
        const char* id;
        GoogleString html;
      } kPages[] = {
          {"plain", StrCat("<img src=", name, ">")},
          {"resized", StrCat("<img src=", name, " width=100 height=75>")},
          {"srcset", StrCat("<img src=", name, " srcset=\"", name, " 1x, ",
                            name, " 2x\">")},
          {"style_attribute",
           StrCat("<div style=\"background:url(", name, ")\"></div>")},
          {"style", StrCat("<style>", Css(name), "</style>")},
          {"css", StrCat("<link rel=stylesheet href=", name, ".css>")},
      };
      for (const auto& page : kPages) {
        NewRequest();
        Parse(StrCat(page.id, "_", name), page.html);
        EXPECT_EQ(GoogleString::npos, output_buffer_.find("data:image"))
            << page.id << " " << name;
        EXPECT_EQ(0, Created()) << page.html;
      }

      GoogleString content;
      ResponseHeaders headers;
      const StringPiece extension = name.substr(name.rfind('.') + 1);
      for (const char* dimensions : {"x", "100x75x"}) {
        NewRequest();
        FetchResourceUrl(StrCat(kTestDomain, dimensions, name,
                                ".pagespeed.ic.0.", extension),
                         &content, &headers);
        // A response without a type is not served on this kind of URL.
        EXPECT_EQ(image.type != nullptr, avif_ == content)
            << dimensions << name << " " << headers.ToString();
        EXPECT_EQ(0, Created()) << dimensions << name;
      }

      NewRequest();
      FetchInPlace(name, &content);
      EXPECT_TRUE(avif_ == content) << name;
      EXPECT_EQ(0, Created()) << name;
      NewRequest();
      FetchInPlace(StrCat(name, ".css"), &content);
      EXPECT_EQ(0, Created()) << name;
    }

    // The count works.
    NewRequest();
    pagespeed::image_compression::ScanlineStatus status;
    std::unique_ptr<pagespeed::image_compression::MultipleFrameReader> reader(
        pagespeed::image_compression::CreateImageFrameReader(
            pagespeed::image_compression::IMAGE_AVIF, avif_.data(),
            avif_.size(), message_handler(), &status));
    EXPECT_EQ(1, Created());
  }

  void InPlace() {
    options()->set_in_place_rewriting_enabled(true);
    options()->set_in_place_wait_for_optimized(true);
  }

  void EnableEveryImageFilter() {
    for (const RewriteOptions::Filter filter :
         {RewriteOptions::kConvertGifToPng,
          RewriteOptions::kConvertJpegToAvif,
          RewriteOptions::kConvertPngToJpeg,
          RewriteOptions::kConvertToAvifAnimated,
          RewriteOptions::kConvertToAvifLossless,
          RewriteOptions::kConvertToWebpAnimated,
          RewriteOptions::kConvertToWebpLossless,
          RewriteOptions::kDelayImages,
          RewriteOptions::kInlineCss,
          RewriteOptions::kInlineImages,
          RewriteOptions::kInPlaceOptimizeForBrowser,
          RewriteOptions::kInsertImageDimensions,
          RewriteOptions::kRecompressAvif,
          RewriteOptions::kResizeImages,
          RewriteOptions::kResizeMobileImages,
          RewriteOptions::kResizeToRenderedImageDimensions,
          RewriteOptions::kResponsiveImages,
          RewriteOptions::kResponsiveImagesZoom,
          RewriteOptions::kRewriteCss,
          RewriteOptions::kSpriteImages}) {
      options()->EnableFilter(filter);
    }
    options()->set_image_inline_max_bytes(1 << 30);
    options()->set_css_image_inline_max_bytes(1 << 30);
    options()->set_min_image_size_low_resolution_bytes(1);
    options()->set_max_image_size_low_resolution_bytes(1 << 30);
    options()->set_always_rewrite_css(true);
  }

  GoogleString avif_;
  int before_ = 0;
};

TEST_F(AvifOriginalTest, NotDecodedWithTheDefaultFilters) {
  options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  InPlace();
  RequestInEveryWay();
}

TEST_F(AvifOriginalTest, NotDecodedWithEveryImageFilter) {
  options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  EnableEveryImageFilter();
  InPlace();
  RequestInEveryWay();
}

// An animated PNG is served as it is: every output would be a still image.
class AnimatedPngTest : public AvifOriginalTest {
 protected:
  void SetUp() override {
    AvifOriginalTest::SetUp();
    ASSERT_TRUE(LoadFile(kBikePngFile, &still_));
    animated_ = pagespeed::image_compression::MakeAnimatedPng(still_);
  }

  // The pages on which something else than 'contents' took the place of the
  // image: a rewritten URL, or a data URL that does not hold the original.
  GoogleString ChangedPages(StringPiece name, const GoogleString& contents) {
    SetResponseWithDefaultHeaders(name, kContentTypePng, contents, 100);
    GoogleString original_url;
    DataUrl(kContentTypePng, BASE64, contents, &original_url);
    const struct {
      const char* id;
      GoogleString html;
    } kPages[] = {
        {"plain", StrCat("<img src=", name, ">")},
        {"resized", StrCat("<img src=", name, " width=50 height=50>")},
        {"srcset", StrCat("<img src=", name, " srcset=\"", name, " 1x, ", name,
                          " 2x\">")},
        {"style_attribute",
         StrCat("<div style=\"background:url(", name, ")\"></div>")},
        {"style", StrCat("<style>", Css(name), "</style>")},
    };
    GoogleString changed;
    for (const auto& page : kPages) {
      NewRequest();
      Parse(StrCat(page.id, "_", name), page.html);
      GoogleString output = output_buffer_;
      GlobalReplaceSubstring(original_url, "", &output);
      if (output.find(".pagespeed.i") != GoogleString::npos ||
          output.find("data:image") != GoogleString::npos) {
        StrAppend(&changed, page.id, " ");
      }
    }
    return changed;
  }

  void RequestInEveryWay() {
    EXPECT_EQ("plain resized srcset style_attribute style ",
              ChangedPages("still.png", still_));
    EXPECT_EQ("", ChangedPages("animated.png", animated_));

    for (const bool is_animated : {false, true}) {
      const GoogleString& original = is_animated ? animated_ : still_;
      const char* name = is_animated ? "animated.png" : "still.png";
      GoogleString content;
      for (const char* dimensions : {"x", "50x50x"}) {
        NewRequest();
        EXPECT_TRUE(FetchResourceUrl(
            StrCat(kTestDomain, dimensions, name, ".pagespeed.ic.0.png"),
            &content));
        EXPECT_EQ(is_animated, original == content) << dimensions << name;
      }
      NewRequest();
      FetchInPlace(name, &content);
      EXPECT_EQ(is_animated, original == content) << name;
    }
  }

  GoogleString still_;
  GoogleString animated_;
};

TEST_F(AnimatedPngTest, KeptWithTheDefaultFilters) {
  options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  InPlace();
  RequestInEveryWay();
}

TEST_F(AnimatedPngTest, KeptWithEveryImageFilter) {
  options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  EnableEveryImageFilter();
  InPlace();
  RequestInEveryWay();
}

// The answer is stored, so that the image is not tried again for every page.
TEST_F(AnimatedPngTest, NotTriedAgain) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("animated.png", kContentTypePng, animated_,
                                100);
  Variable* dropped = statistics()->GetVariable(
      ImageRewriteFilter::kImageRewritesDroppedNoSavingNoResize);
  for (const char* page : {"first", "second"}) {
    ValidateNoChanges(page, "<img src=animated.png>");
    EXPECT_EQ(1, dropped->Get()) << page;
  }
}

TEST_F(ImageRewriteTest, AvifRecompressAloneDoesNotSelectAnimatedKey) {
  // Recompression without animated conversion must key at the lossless+alpha
  // level: the animated level would produce identical output under a second
  // key.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRecompressAvif);
  ResetForAvif();
  ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::AVIF_LOSSY_LOSSLESS_ALPHA, context.avif_level());
  // No WebP filter is enabled, so the WebP token is the NONE token '.'.
  EXPECT_EQ(".Ag", ImageUrlEncoder::CacheKeyFromResourceContext(context));
}

TEST_F(ImageRewriteTest, AvifAnimatedConversionSelectsAnimatedKey) {
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kRecompressAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifAnimated);
  ResetForAvif();
  EXPECT_EQ(ResourceContext::AVIF_ANIMATED,
            MintingResourceContext().avif_level());
}

TEST_F(ImageRewriteTest, AvifCommittedUrlKeyCarriesOnlyAvif) {
  // Canonical config: lossless-tier conversion filters for both formats.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  // A both-capable client minting a page carries both capabilities, and the
  // per-image choice between them is made while rewriting.
  ResetForAvif();
  EXPECT_EQ("vAg", ImageUrlEncoder::CacheKeyFromResourceContext(
                       MintingResourceContext()));

  // A client with NO image-format capabilities fetches the committed ".avif"
  // URL: AVIF at the canonical level and no WebP, so rebuilding it cannot
  // choose WebP.
  ResetUserAgent("null");
  SetDriverFetchUrlForTesting(
      "http://test.com/xPuzzle.jpg.pagespeed.ic.0.avif");
  const ResourceContext reconciled = ReconciledResourceContext();
  EXPECT_EQ(ResourceContext::AVIF_LOSSY_LOSSLESS_ALPHA,
            reconciled.avif_level());
  EXPECT_EQ(ResourceContext::LIBWEBP_NONE, reconciled.libwebp_level());
  const GoogleString committed_key =
      ImageUrlEncoder::CacheKeyFromResourceContext(reconciled);
  EXPECT_EQ(".Ag", committed_key);

  // The both-capable client fetching the same URL computes the same key.
  ResetForAvif();
  SetDriverFetchUrlForTesting(
      "http://test.com/xPuzzle.jpg.pagespeed.ic.0.avif");
  EXPECT_EQ(committed_key, ImageUrlEncoder::CacheKeyFromResourceContext(
                               ReconciledResourceContext()));
}

// With the animated conversion filters on, a committed URL is fetched at the
// animated level of its own format, for any client: the key an accepting
// client mints under when the page is rewritten.
TEST_F(ImageRewriteTest, AnimatedCommittedUrlKeysUseAnimatedLevel) {
  options()->EnableFilter(RewriteOptions::kConvertToAvifAnimated);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  for (StringPiece agent : {"null", "avif"}) {
    if (agent == "avif") {
      ResetForAvif();
    } else {
      ResetUserAgent(agent);
    }
    SetDriverFetchUrlForTesting(
        "http://test.com/xanimated.gif.pagespeed.ic.0.avif");
    const ResourceContext avif = ReconciledResourceContext();
    EXPECT_EQ(ResourceContext::AVIF_ANIMATED, avif.avif_level()) << agent;
    EXPECT_EQ(ResourceContext::LIBWEBP_NONE, avif.libwebp_level()) << agent;
    EXPECT_EQ(".Ah", ImageUrlEncoder::CacheKeyFromResourceContext(avif))
        << agent;

    if (agent == "avif") {
      ResetForAvif();
    } else {
      ResetUserAgent(agent);
    }
    SetDriverFetchUrlForTesting(
        "http://test.com/xanimated.gif.pagespeed.ic.0.webp");
    const ResourceContext webp = ReconciledResourceContext();
    EXPECT_EQ(ResourceContext::LIBWEBP_ANIMATED, webp.libwebp_level()) << agent;
    EXPECT_EQ(ResourceContext::AVIF_NONE, webp.avif_level()) << agent;
    EXPECT_EQ("a", ImageUrlEncoder::CacheKeyFromResourceContext(webp)) << agent;
  }

  // The page rewrite for an accepting client mints under the same levels.
  ResetForAvif();
  EXPECT_EQ(ResourceContext::AVIF_ANIMATED,
            MintingResourceContext().avif_level());
  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();
  EXPECT_EQ(ResourceContext::LIBWEBP_ANIMATED,
            MintingResourceContext().libwebp_level());
}

TEST_F(ImageRewriteTest, WebpCommittedUrlWithAvifEnabledKeyCarriesOnlyWebp) {
  // With AVIF conversion enabled, a committed ".webp" URL is still fetched
  // with no AVIF capability, for any client: the key is the one a WebP-only
  // client mints under, and the rebuild is offered WebP only.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  ClearRewriteDriver();
  SetupForWebpLossless();
  SetDriverRequestHeaders();
  const GoogleString webp_minting_key =
      ImageUrlEncoder::CacheKeyFromResourceContext(MintingResourceContext());
  EXPECT_EQ("v", webp_minting_key);

  for (StringPiece agent : {"null", "avif"}) {
    if (agent == "avif") {
      ResetForAvif();
    } else {
      ResetUserAgent(agent);
    }
    SetDriverFetchUrlForTesting(
        "http://test.com/xPuzzle.jpg.pagespeed.ic.0.webp");
    const ResourceContext reconciled = ReconciledResourceContext();
    EXPECT_EQ(ResourceContext::LIBWEBP_LOSSY_LOSSLESS_ALPHA,
              reconciled.libwebp_level())
        << agent;
    EXPECT_EQ(ResourceContext::AVIF_NONE, reconciled.avif_level()) << agent;
    EXPECT_EQ(webp_minting_key,
              ImageUrlEncoder::CacheKeyFromResourceContext(reconciled))
        << agent;
  }
}

TEST_F(ImageRewriteTest, WebpCommittedUrlWithoutAvifFiltersReconcilesNoAvif) {
  // With NO AVIF filter enabled (including ".webp" URLs minted before AVIF
  // existed), the ".webp"-minting population's stored key has no A-token, so
  // the reconcile must force AVIF_NONE -- not a phantom AVIF capability.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);

  // The minting population here is WebP-capable only (no AVIF filters means
  // even an AVIF-advertising client derives AVIF_NONE).
  ResetForAvif();
  const ResourceContext minter = MintingResourceContext();
  EXPECT_EQ(ResourceContext::AVIF_NONE, minter.avif_level());
  const GoogleString minting_key =
      ImageUrlEncoder::CacheKeyFromResourceContext(minter);
  EXPECT_EQ("v", minting_key);

  ResetUserAgent("null");
  SetDriverFetchUrlForTesting(
      "http://test.com/xPuzzle.jpg.pagespeed.ic.0.webp");
  const ResourceContext reconciled = ReconciledResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_LOSSY_LOSSLESS_ALPHA,
            reconciled.libwebp_level());
  EXPECT_EQ(ResourceContext::AVIF_NONE, reconciled.avif_level());
  const GoogleString reconciled_key =
      ImageUrlEncoder::CacheKeyFromResourceContext(reconciled);
  EXPECT_EQ(minting_key, reconciled_key);
  EXPECT_EQ(GoogleString::npos, reconciled_key.find('A'));
}

TEST_F(ImageRewriteTest, AvifCommittedUrlWithoutServeOptionNotForced) {
  // Without serve_rewritten_avif_urls_to_any_agent, the committed-".avif"
  // reconcile must NOT fire: a non-capable client derives its natural
  // (empty) capabilities.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->EnableFilter(RewriteOptions::kConvertToAvifLossless);
  options()->set_serve_rewritten_avif_urls_to_any_agent(false);

  ResetUserAgent("null");
  SetDriverFetchUrlForTesting(
      "http://test.com/xPuzzle.jpg.pagespeed.ic.0.avif");
  const ResourceContext reconciled = ReconciledResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_NONE, reconciled.libwebp_level());
  EXPECT_EQ(ResourceContext::AVIF_NONE, reconciled.avif_level());
  EXPECT_EQ(".", ImageUrlEncoder::CacheKeyFromResourceContext(reconciled));
}

// ---- Mismatched hashes served publicly ----
//
// With publicly_cache_mismatched_hashes_experimental on, the answer to a URL
// under a hash that matches nothing is public only when every client of that
// URL would get the same thing.  The origin lifetime in these tests is longer
// than the implicit one, so a private answer also shows the shorter lifetime.

const int kLongOriginTtlSec = 1000;

void ExpectPublicWithOriginLifetime(const ResponseHeaders& response) {
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_FALSE(response.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_LT(RewriteOptions::kDefaultImplicitCacheTtlMs,
            response.cache_ttl_ms());
}

void ExpectPrivateWithImplicitLifetime(const ResponseHeaders& response) {
  EXPECT_FALSE(response.IsProxyCacheable());
  EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_TRUE(response.IsBrowserCacheable());
  EXPECT_EQ(RewriteOptions::kDefaultImplicitCacheTtlMs,
            response.cache_ttl_ms());
}

// `url` with a hash that matches nothing and the extension `ext`.
GoogleString StaleHashUrl(StringPiece url, StringPiece ext) {
  const GoogleUrl gurl(url);
  ResourceNamer namer;
  EXPECT_TRUE(namer.DecodeIgnoreHashAndSignature(gurl.LeafSansQuery()));
  namer.set_hash("0");
  namer.set_ext(ext);
  return StrCat(gurl.AllExceptLeaf(), namer.Encode());
}

// A ".jpg" URL under a stale hash is public only while it is answered as
// JPEG.  Rebuilt as WebP or AVIF for a client that accepts that format, it
// stays private.
TEST_F(ImageRewriteTest, PublicMismatchedHashIsPrivateInAnotherFormat) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();
  const StringPiece kAvifMimeType = kContentTypeAvif.mime_type();

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_serve_rewritten_avif_urls_to_any_agent(true);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);

  // A client that accepts neither format gets a ".jpg" URL in the page.
  GoogleString img_src;
  ResetUserAgent("null");
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  RewriteImageFromHtml("img", kContentTypeJpeg, &img_src);
  const GoogleUrl jpg_gurl(html_gurl(), img_src);

  // The same URL under a hash that matches nothing.
  const GoogleString stale_jpg = StaleHashUrl(jpg_gurl.Spec(), "jpg");
  const GoogleString stale_webp = StaleHashUrl(jpg_gurl.Spec(), "webp");
  const GoogleString stale_avif = StaleHashUrl(jpg_gurl.Spec(), "avif");

  GoogleString content;
  ResponseHeaders response;
  // Each case runs twice: the first fetch for a client rebuilds the image,
  // the second is answered from the result that rebuild stored.
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    // Answered as JPEG, the ".jpg" URL is public, as the option asks.
    EXPECT_TRUE(FetchWebp(stale_jpg, "null", &content, &response));
    EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPublicWithOriginLifetime(response);

    // The other spellings of the extension name JPEG as well.
    for (const char* ext : {"jpeg", "JPG"}) {
      SCOPED_TRACE(ext);
      EXPECT_TRUE(FetchWebp(StaleHashUrl(jpg_gurl.Spec(), ext), "null",
                            &content, &response));
      EXPECT_STREQ(kJpegMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      ExpectPublicWithOriginLifetime(response);
    }

    // Answered as WebP, it is private and no shared cache may keep it.
    EXPECT_TRUE(FetchWebp(stale_jpg, "webp", &content, &response));
    EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);

    // The same for AVIF.
    EXPECT_TRUE(FetchAvif(stale_jpg, "avif", &content, &response));
    EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);

    // A URL that names the format it is answered in, the same for every
    // client, stays public.
    for (const char* agent : {"webp", "null"}) {
      SCOPED_TRACE(agent);
      EXPECT_TRUE(FetchWebp(stale_webp, agent, &content, &response));
      EXPECT_STREQ(kWebpMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      ExpectPublicWithOriginLifetime(response);
    }
    for (const char* agent : {"avif", "null"}) {
      SCOPED_TRACE(agent);
      EXPECT_TRUE(FetchAvif(stale_avif, agent, &content, &response));
      EXPECT_STREQ(kAvifMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      ExpectPublicWithOriginLifetime(response);
    }
  }
}

// The Save-Data and small-screen qualities are picked for the client that
// asks.  In the format the URL names, such an answer is still private.
TEST_F(ImageRewriteTest, PublicMismatchedHashIsPrivateInAnotherQuality) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();
  static const char kSmallScreenUserAgent[] =
      "Mozilla/5.0 (Linux; U; Android 4.0.1; en-us; "
      "Galaxy Nexus Build/ICL27) AppleWebKit/534.30 (KHTML, like Gecko) "
      "Version/4.0 Mobile Safari/534.30";

  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_image_jpeg_recompress_quality(75);
  options()->set_image_jpeg_recompress_quality_for_small_screens(55);
  options()->set_image_jpeg_quality_for_save_data(35);
  options()->set_image_webp_recompress_quality(70);
  options()->set_image_webp_recompress_quality_for_small_screens(50);
  options()->set_image_webp_quality_for_save_data(30);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  const GoogleString stale_jpg =
      Encode("http://rewrite_image.test/", "ic", "0", kPuzzleJpgFile, "jpg");
  const GoogleString stale_webp =
      Encode("http://rewrite_image.test/", "ic", "0", kPuzzleJpgFile, "webp");

  GoogleString plain_jpeg, plain_webp, content;
  ResponseHeaders response;
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    // The regular quality is public under either name.
    EXPECT_TRUE(FetchWebp(stale_jpg, "null", &plain_jpeg, &response));
    EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPublicWithOriginLifetime(response);
    EXPECT_TRUE(FetchWebp(stale_webp, "null", &plain_webp, &response));
    EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPublicWithOriginLifetime(response);

    // Save-Data: the same format, another quality.
    for (const GoogleString& url : {stale_jpg, stale_webp}) {
      SCOPED_TRACE(url);
      content.clear();
      response.Clear();
      ClearRewriteDriver();
      AddRequestAttribute(HttpAttributes::kSaveData, "on");
      SetDriverRequestHeaders();
      EXPECT_TRUE(FetchResourceUrl(url, &content, &response));
      EXPECT_STREQ(url == stale_jpg ? kJpegMimeType : kWebpMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      EXPECT_LT(content.size(),
                (url == stale_jpg ? plain_jpeg : plain_webp).size());
      ExpectPrivateWithImplicitLifetime(response);
    }

    // A small screen: the ".webp" URL is WebP for every client, in the
    // small-screen quality for this one.
    EXPECT_TRUE(
        FetchWebp(stale_webp, kSmallScreenUserAgent, &content, &response));
    EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
    EXPECT_LT(content.size(), plain_webp.size());
    ExpectPrivateWithImplicitLifetime(response);
  }
}

// A stale ".webp" URL whose image is not converted to WebP is answered in the
// image's own format, which is not what the URL names: private.
TEST_F(ImageRewriteTest, PublicMismatchedHashOriginalUnderWebpNameIsPrivate) {
  UseMd5Hasher();
  // No conversion to WebP.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  // A GIF that cannot be made smaller: the rewrite fails and the original
  // goes out.
  AddFileToMockFetcher(StrCat("http://rewrite_image.test/", k1x1GifFile),
                       k1x1GifFile, kContentTypeGif, kLongOriginTtlSec);
  const GoogleString stale_jpeg_as_webp =
      Encode("http://rewrite_image.test/", "ic", "0", kPuzzleJpgFile, "webp");
  const GoogleString stale_gif_as_webp =
      Encode("http://rewrite_image.test/", "ic", "0", k1x1GifFile, "webp");

  GoogleString content;
  ResponseHeaders response;
  for (const char* agent : {"webp", "null"}) {
    SCOPED_TRACE(agent);
    EXPECT_TRUE(FetchWebp(stale_jpeg_as_webp, agent, &content, &response));
    EXPECT_STREQ("image/jpeg", response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);

    EXPECT_TRUE(FetchWebp(stale_gif_as_webp, agent, &content, &response));
    EXPECT_STREQ("image/gif", response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);
  }
}

// A stale ".png" URL rebuilt as WebP for a client that accepts it is private;
// answered as PNG it is public.
TEST_F(ImageRewriteTest, PublicMismatchedHashPngAnsweredAsWebpIsPrivate) {
  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_serve_rewritten_webp_urls_to_any_agent(true);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);

  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();
  const GoogleString url =
      RewriteOneImagePage("still.png", kCuppaPngFile, kContentTypePng);
  ASSERT_TRUE(StringPiece(url).ends_with(".webp")) << url;
  const GoogleString stale_png = StaleHashUrl(url, "png");

  GoogleString content;
  ResponseHeaders response;
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    content.clear();
    response.Clear();
    ClearRewriteDriver();
    SetupForWebpAnimated();
    SetDriverRequestHeaders();
    EXPECT_TRUE(FetchResourceUrl(stale_png, &content, &response));
    EXPECT_STREQ("image/webp", response.Lookup1(HttpAttributes::kContentType));
    EXPECT_FALSE(response.IsProxyCacheable());
    EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "private"));

    EXPECT_TRUE(FetchWebp(stale_png, "null", &content, &response));
    EXPECT_STREQ("image/png", response.Lookup1(HttpAttributes::kContentType));
    EXPECT_TRUE(response.IsProxyCacheable());
  }
}

// Without serve_rewritten_webp_urls_to_any_agent a ".webp" URL is rebuilt for
// the client that asks, so its answer is private in WebP too.
TEST_F(ImageRewriteTest, PublicMismatchedHashWebpForThisClientOnlyIsPrivate) {
  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_serve_rewritten_webp_urls_to_any_agent(false);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  const GoogleString stale_webp =
      Encode("http://rewrite_image.test/", "ic", "0", kPuzzleJpgFile, "webp");

  GoogleString content;
  ResponseHeaders response;
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(FetchWebp(stale_webp, "webp", &content, &response));
    EXPECT_STREQ("image/webp", response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);

    EXPECT_TRUE(FetchWebp(stale_webp, "null", &content, &response));
    EXPECT_STREQ("image/jpeg", response.Lookup1(HttpAttributes::kContentType));
    ExpectPrivateWithImplicitLifetime(response);
  }
}

// Without the option every mismatched-hash answer is private, whatever its
// format.
TEST_F(ImageRewriteTest, MismatchedHashIsPrivateByDefault) {
  UseMd5Hasher();
  AddRecompressImageFilters();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg, 100);
  const GoogleString stale_jpg =
      Encode("http://rewrite_image.test/", "ic", "0", kPuzzleJpgFile, "jpg");

  GoogleString content;
  ResponseHeaders response;
  EXPECT_TRUE(FetchWebp(stale_jpg, "null", &content, &response));
  EXPECT_STREQ("image/jpeg", response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(response.IsProxyCacheable());
  EXPECT_TRUE(FetchWebp(stale_jpg, "webp", &content, &response));
  EXPECT_STREQ("image/webp", response.Lookup1(HttpAttributes::kContentType));
  EXPECT_FALSE(response.IsProxyCacheable());
}

// ---- A matching hash under another extension ----
//
// The hash in a rewritten URL names the content, the extension names its
// format.  A URL whose hash matches an image of another format than its
// extension names is answered like a URL with a mismatched hash: private,
// with a short lifetime, and never as the immutable resource.

// `url` with its hash kept and the extension replaced by `ext`.
GoogleString SameHashUrlWithExtension(StringPiece url, StringPiece ext) {
  const size_t dot = url.rfind('.');
  EXPECT_NE(StringPiece::npos, dot);
  return StrCat(url.substr(0, dot + 1), ext);
}

void ExpectPublicImmutable(const ResponseHeaders& response) {
  EXPECT_TRUE(response.IsProxyCacheable());
  EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "public"));
  EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "immutable"));
}

void ExpectNotModifiedWithoutCachingHeaders(const ResponseHeaders& response) {
  EXPECT_EQ(HttpStatus::kNotModified, response.status_code());
  EXPECT_FALSE(response.Has(HttpAttributes::kCacheControl));
  EXPECT_FALSE(response.Has(HttpAttributes::kExpires));
  EXPECT_FALSE(response.Has(HttpAttributes::kEtag));
}

// A URL whose hash names a WebP image and whose extension names another
// format, or no format.
TEST_F(ImageRewriteTest, MatchingHashUnderAnotherExtensionIsNotImmutable) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);

  // A client that accepts WebP gets a ".webp" URL in the page.
  GoogleString img_src;
  ResetForWebp();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  RewriteImageFromHtml("img", kContentTypeWebp, &img_src);
  const GoogleString webp_url =
      GoogleUrl(html_gurl(), img_src).Spec().as_string();

  GoogleString webp_content, content;
  ResponseHeaders response;
  for (const char* ext : {"jpg", "png", "css", "xyz"}) {
    SCOPED_TRACE(ext);
    const GoogleString renamed = SameHashUrlWithExtension(webp_url, ext);
    ASSERT_NE(webp_url, renamed);

    // Rebuilt from an empty cache, the URL the page holds is the immutable
    // resource.
    lru_cache()->Clear();
    EXPECT_TRUE(FetchWebp(webp_url, "webp", &webp_content, &response));
    EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
    ExpectPublicImmutable(response);

    // The first fetch rebuilds the image from an empty cache, the second is
    // answered from the result that rebuild stored.
    lru_cache()->Clear();
    for (int i = 0; i < 2; ++i) {
      SCOPED_TRACE(i);
      EXPECT_TRUE(FetchWebp(renamed, "webp", &content, &response));
      EXPECT_STREQ(kWebpMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      EXPECT_EQ(webp_content, content);
      EXPECT_FALSE(
          response.HasValue(HttpAttributes::kCacheControl, "immutable"));
      ExpectPrivateWithImplicitLifetime(response);
    }

    // A conditional request for it is answered without caching headers; one
    // for the URL the page holds gets those of the full response.
    RequestHeaders conditional;
    conditional.Add(HttpAttributes::kIfModifiedSince,
                    "Fri, 01 Jan 2016 00:00:00 GMT");
    ResetForWebp();
    response.Clear();
    EXPECT_TRUE(FetchResourceUrl(renamed, &conditional, &content, &response));
    ExpectNotModifiedWithoutCachingHeaders(response);

    RequestHeaders conditional_webp;
    conditional_webp.Add(HttpAttributes::kIfModifiedSince,
                         "Fri, 01 Jan 2016 00:00:00 GMT");
    ResetForWebp();
    response.Clear();
    EXPECT_TRUE(
        FetchResourceUrl(webp_url, &conditional_webp, &content, &response));
    EXPECT_EQ(HttpStatus::kNotModified, response.status_code());
    EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "immutable"));
  }

  // A client without WebP support gets a JPEG under the ".jpg" name.  That is
  // another image than the hash names: private as well.
  EXPECT_TRUE(FetchWebp(SameHashUrlWithExtension(webp_url, "jpg"), "null",
                        &content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  ExpectPrivateWithImplicitLifetime(response);
}

// The hash of a ".jpg" URL under a ".webp" name, where a ".webp" URL is
// rebuilt for the client that asks and this client gets the same JPEG again.
TEST_F(ImageRewriteTest, MatchingHashOfJpegUnderWebpNameIsNotImmutable) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_serve_rewritten_webp_urls_to_any_agent(false);

  // A client without WebP support gets a ".jpg" URL in the page.
  GoogleString img_src;
  ResetUserAgent("null");
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  RewriteImageFromHtml("img", kContentTypeJpeg, &img_src);
  const GoogleString jpg_url =
      GoogleUrl(html_gurl(), img_src).Spec().as_string();
  const GoogleString renamed = SameHashUrlWithExtension(jpg_url, "webp");
  ASSERT_NE(jpg_url, renamed);

  GoogleString jpg_content, content;
  ResponseHeaders response;
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(jpg_url, "null", &jpg_content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  ExpectPublicImmutable(response);

  // The other spellings of the extension name JPEG as well.
  for (const char* ext : {"jpeg", "JPG"}) {
    SCOPED_TRACE(ext);
    lru_cache()->Clear();
    EXPECT_TRUE(FetchWebp(SameHashUrlWithExtension(jpg_url, ext), "null",
                          &content, &response));
    EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
    EXPECT_EQ(jpg_content, content);
    ExpectPublicImmutable(response);
  }

  lru_cache()->Clear();
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(FetchWebp(renamed, "null", &content, &response));
    EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
    EXPECT_EQ(jpg_content, content);
    EXPECT_FALSE(response.HasValue(HttpAttributes::kCacheControl, "immutable"));
    ExpectPrivateWithImplicitLifetime(response);
  }

  RequestHeaders conditional;
  conditional.Add(HttpAttributes::kIfModifiedSince,
                  "Fri, 01 Jan 2016 00:00:00 GMT");
  ResetUserAgent("null");
  response.Clear();
  EXPECT_TRUE(FetchResourceUrl(renamed, &conditional, &content, &response));
  ExpectNotModifiedWithoutCachingHeaders(response);

  // The record is there: a conditional request for the URL the page holds
  // gets the caching headers of the full response.
  RequestHeaders conditional_jpg;
  conditional_jpg.Add(HttpAttributes::kIfModifiedSince,
                      "Fri, 01 Jan 2016 00:00:00 GMT");
  ResetUserAgent("null");
  response.Clear();
  EXPECT_TRUE(FetchResourceUrl(jpg_url, &conditional_jpg, &content, &response));
  EXPECT_EQ(HttpStatus::kNotModified, response.status_code());
  EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "immutable"));
}

// The same with publicly_cache_mismatched_hashes_experimental on: answers to
// mismatched hashes can be public then, this one is not.
TEST_F(ImageRewriteTest, MatchingHashUnderAnotherExtensionIsPrivateWithOption) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_publicly_cache_mismatched_hashes_experimental(true);

  GoogleString img_src;
  ResetForWebp();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  RewriteImageFromHtml("img", kContentTypeWebp, &img_src);
  const GoogleString webp_url =
      GoogleUrl(html_gurl(), img_src).Spec().as_string();

  GoogleString webp_content, content;
  ResponseHeaders response;
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(webp_url, "webp", &webp_content, &response));
  EXPECT_STREQ(kWebpMimeType, response.Lookup1(HttpAttributes::kContentType));
  ExpectPublicImmutable(response);

  for (const char* ext : {"jpg", "xyz"}) {
    SCOPED_TRACE(ext);
    const GoogleString renamed = SameHashUrlWithExtension(webp_url, ext);
    lru_cache()->Clear();
    for (int i = 0; i < 2; ++i) {
      SCOPED_TRACE(i);
      EXPECT_TRUE(FetchWebp(renamed, "webp", &content, &response));
      EXPECT_STREQ(kWebpMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      EXPECT_EQ(webp_content, content);
      EXPECT_FALSE(
          response.HasValue(HttpAttributes::kCacheControl, "immutable"));
      ExpectPrivateWithImplicitLifetime(response);
    }
  }
}

// The hash of an ".avif" URL under a ".jpg" name, asked for by a client that
// gets the same AVIF image again.
TEST_F(ImageRewriteTest, MatchingHashOfAvifUnderJpegNameIsNotImmutable) {
  const StringPiece kAvifMimeType = kContentTypeAvif.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertJpegToAvif);

  // A client that accepts AVIF gets an ".avif" URL in the page.
  GoogleString img_src;
  ResetForAvif();
  AddFileToMockFetcher(kPuzzleUrl, kPuzzleJpgFile, kContentTypeJpeg,
                       kLongOriginTtlSec);
  RewriteImageFromHtml("img", kContentTypeAvif, &img_src);
  const GoogleString avif_url =
      GoogleUrl(html_gurl(), img_src).Spec().as_string();
  const GoogleString renamed = SameHashUrlWithExtension(avif_url, "jpg");
  ASSERT_NE(avif_url, renamed);

  // Rebuilt from an empty cache, the URL the page holds is the immutable
  // resource: the rebuild gives the image the hash names.
  GoogleString avif_content, content;
  ResponseHeaders response;
  lru_cache()->Clear();
  EXPECT_TRUE(FetchAvif(avif_url, "avif", &avif_content, &response));
  EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
  ExpectPublicImmutable(response);

  lru_cache()->Clear();
  for (int i = 0; i < 2; ++i) {
    SCOPED_TRACE(i);
    EXPECT_TRUE(FetchAvif(renamed, "avif", &content, &response));
    EXPECT_STREQ(kAvifMimeType, response.Lookup1(HttpAttributes::kContentType));
    EXPECT_EQ(avif_content, content);
    EXPECT_FALSE(response.HasValue(HttpAttributes::kCacheControl, "immutable"));
    ExpectPrivateWithImplicitLifetime(response);
  }

  RequestHeaders conditional;
  conditional.Add(HttpAttributes::kIfModifiedSince,
                  "Fri, 01 Jan 2016 00:00:00 GMT");
  ResetForAvif();
  response.Clear();
  EXPECT_TRUE(FetchResourceUrl(renamed, &conditional, &content, &response));
  ExpectNotModifiedWithoutCachingHeaders(response);
}

// An image whose cache lifetime was extended, asked for under the extension
// of another format: the same bytes, no longer as the immutable resource.
TEST_F(ImageRewriteTest,
       CacheExtendedImageUnderAnotherExtensionIsNotImmutable) {
  const StringPiece kJpegMimeType = kContentTypeJpeg.mime_type();

  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kExtendCacheImages);
  const GoogleString ce_url =
      RewriteOneImagePage("photo.jpg", kPuzzleJpgFile, kContentTypeJpeg);
  ASSERT_NE(GoogleString::npos, ce_url.find(".pagespeed.ce.")) << ce_url;
  ASSERT_TRUE(StringPiece(ce_url).ends_with(".jpg")) << ce_url;

  GoogleString jpg_content, content;
  ResponseHeaders response;
  lru_cache()->Clear();
  EXPECT_TRUE(FetchWebp(ce_url, "null", &jpg_content, &response));
  EXPECT_STREQ(kJpegMimeType, response.Lookup1(HttpAttributes::kContentType));
  ExpectPublicImmutable(response);

  for (const char* ext : {"png", "xyz"}) {
    SCOPED_TRACE(ext);
    lru_cache()->Clear();
    for (int i = 0; i < 2; ++i) {
      SCOPED_TRACE(i);
      EXPECT_TRUE(FetchWebp(SameHashUrlWithExtension(ce_url, ext), "null",
                            &content, &response));
      EXPECT_STREQ(kJpegMimeType,
                   response.Lookup1(HttpAttributes::kContentType));
      EXPECT_EQ(jpg_content, content);
      EXPECT_FALSE(response.IsProxyCacheable());
      EXPECT_TRUE(response.HasValue(HttpAttributes::kCacheControl, "private"));
      EXPECT_FALSE(
          response.HasValue(HttpAttributes::kCacheControl, "immutable"));
    }
  }
}

// If we drop a rewrite because of load, make sure it returns the original URL.
// This verifies that Issue 707 is fixed.
TEST_F(ImageRewriteTest, TooBusyReturnsOriginalResource) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_image_max_rewrites_at_once(1);
  rewrite_driver()->AddFilters();

  MarkTooBusyToWork();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng, "", "",
                    false, false);

  UnMarkTooBusyToWork();
  TestSingleRewrite(kBikePngFile, kContentTypePng, kContentTypePng, "", "",
                    true, false);
}

TEST_F(ImageRewriteTest, ResizeUsingRenderedDimensions) {
  MockCriticalImagesFinder* finder = new MockCriticalImagesFinder(statistics());
  server_context()->set_critical_images_finder(finder);
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  options()->set_log_background_rewrites(true);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  rewrite_driver()->AddFilters();

  GoogleString expected_rewritten_url =
      StrCat(kTestDomain, UintToString(100), "x", UintToString(70), "x",
             kChefGifFile, ".pagespeed.ic.0.png");
  TestForRenderedDimensions(finder, 100, 70, 100, 70, "",
                            expected_rewritten_url, 1);
  TestBackgroundRewritingLog(1, /* rewrite_info_size */
                             0, /* rewrite_info_index */
                             RewriterApplication::APPLIED_OK, /* status */
                             "ic",                            /* ID */
                             "",                              /* URL */
                             IMAGE_GIF, /* original_type */
                             IMAGE_PNG, /* optimized_type */
                             24941,     /* original_size */
                             11489,     /* optimized_size */
                             true,      /* is_recompressed */
                             true,      /* is_resized */
                             192,       /* original width */
                             256,       /* original height */
                             true, /* is_resized_using_rendered_dimensions */
                             100,  /* resized_width */
                             70 /* resized_height */);

  expected_rewritten_url =
      StrCat(kTestDomain, "x", kChefGifFile, ".pagespeed.ic.0.png");
  TestForRenderedDimensions(finder, 100, 0, 192, 256, "",
                            expected_rewritten_url, 0);
  TestForRenderedDimensions(finder, 0, 70, 192, 256, "", expected_rewritten_url,
                            0);
  TestForRenderedDimensions(finder, 0, 0, 192, 256, "", expected_rewritten_url,
                            0);

  // Test if rendered dimensions is more than the width and height attribute,
  // not to resize the image using rendered dimensions.
  expected_rewritten_url =
      StrCat(kTestDomain, UintToString(100), "x", UintToString(100), "x",
             kChefGifFile, ".pagespeed.ic.0.png");
  TestForRenderedDimensions(finder, 400, 400, 100, 100,
                            " width=\"100\" height=\"100\"",
                            expected_rewritten_url, 0);
}

TEST_F(ImageRewriteTest, ResizeEmptyImageUsingRenderedDimensions) {
  MockCriticalImagesFinder* finder = new MockCriticalImagesFinder(statistics());
  server_context()->set_critical_images_finder(finder);
  options()->EnableFilter(RewriteOptions::kResizeToRenderedImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  rewrite_driver()->AddFilters();

  RenderedImages* rendered_images = new RenderedImages;
  RenderedImages_Image* images = rendered_images->add_image();
  images->set_src(StrCat(kTestDomain, kEmptyScreenGifFile));
  images->set_rendered_width(1);  // Only set width, but not height.

  finder->set_rendered_images(rendered_images);

  TestSingleRewrite(kEmptyScreenGifFile, kContentTypeGif, kContentTypeGif, "",
                    "", false, false);
}

TEST_F(ImageRewriteTest, PreserveUrlRelativity) {
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher("a.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("b.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  ValidateExpected(
      "single_attribute",
      "<img src=a.jpg>"
      "<img src=http://test.com/b.jpg>",
      StrCat("<img src=", Encode("", "ic", "0", "a.jpg", "jpg"),
             ">"
             "<img src=",
             Encode("http://test.com/", "ic", "0", "b.jpg", "jpg"), ">"));
}

TEST_F(ImageRewriteTest, RewriteMultipleAttributes) {
  // Test a complex setup with both regular and custom image urls, including an
  // invalid image which should only get cache-extended.
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  options()->EnableFilter(RewriteOptions::kExtendCacheImages);

  rewrite_driver()->AddFilters();

  options()->ClearSignatureForTesting();
  options()->AddUrlValuedAttribute("img", "data-src", semantic_type::kImage);
  options()->AddUrlValuedAttribute("img", "data-alt", semantic_type::kImage);
  server_context()->ComputeSignature(options());

  // A and B are real image files, so they should be properly rewritten. D is
  // one too, but it is named by a repeated attribute, which browsers ignore.
  AddFileToMockFetcher("a.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("b.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("d.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);

  // C is not an image file, so image rewrite fails (but cache extension works).
  SetResponseWithDefaultHeaders("c.jpg", kContentTypeJpeg, "Not a JPG", 600);

  ValidateExpected(
      "multiple_attributes",
      "<img src=a.jpg data-src=b.jpg data-alt=c.jpg data-src=d.jpg>",
      StrCat("<img src=", Encode("", "ic", "0", "a.jpg", "jpg"),
             " data-src=", Encode("", "ic", "0", "b.jpg", "jpg"), " data-alt=",
             Encode("", "ce", "0", "c.jpg", "jpg"), " data-src=d.jpg>"));
}

TEST_F(ImageRewriteTest, NoTransformOptimized) {
  options()->set_no_transform_optimized_images(true);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  GoogleString initial_url = StrCat(kTestDomain, kBikePngFile);
  AddFileToMockFetcher(initial_url, kBikePngFile, kContentTypePng, 100);
  GoogleString out_jpg_url(Encode(kTestDomain, "ic", "0", kBikePngFile, "jpg"));
  GoogleString out_jpg;
  ResponseHeaders response_headers;
  EXPECT_TRUE(FetchResourceUrl(out_jpg_url, &out_jpg, &response_headers));
  ConstStringStarVector values;
  ASSERT_TRUE(response_headers.Lookup(HttpAttributes::kCacheControl, &values));
  bool found = false;
  for (auto& value : values) {
    found |= *value == "no-transform";
  }
  EXPECT_TRUE(found);
}

TEST_F(ImageRewriteTest, ReportDimensionsToJs) {
  options()->EnableFilter(RewriteOptions::kExperimentCollectMobImageInfo);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "a.png"), kBikePngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher(StrCat(kTestDomain, "b.jpeg"), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);
  const GoogleString kTest1Gif = StrCat(kTestDomain, k1x1GifFile);
  AddFileToMockFetcher(kTest1Gif, k1x1GifFile, kContentTypeGif, 100);

  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "dims.html"));
  rewrite_driver()->ParseText(StrCat("<img src=\"", kTestDomain, "a.png\">"));
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(StrCat("<img src=\"", kTestDomain, "b.jpeg\">"));
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(StrCat("<img src=\"", kTest1Gif, "\">"));
  rewrite_driver()->FinishParse();

  GoogleString out_png_url(Encode(kTestDomain, "ic", "0", "a.png", "jpg"));
  GoogleString out_jpeg_url(Encode(kTestDomain, "ic", "0", "b.jpeg", "jpg"));
  GoogleString js = StrCat(
      "psMobStaticImageInfo = {"
      "\"",
      kTest1Gif,
      "\":{w:1,h:1},"  // not optimized.
      "\"",
      out_png_url,
      "\":{w:100,h:100},"
      "\"",
      out_jpeg_url,
      "\":{w:1023,h:766},"
      "}");
  EXPECT_EQ(StrCat("<img src=\"", out_png_url,
                   "\">"
                   "<img src=\"",
                   out_jpeg_url,
                   "\">"
                   "<img src=\"",
                   kTest1Gif,
                   "\">"
                   "<script>",
                   js, "</script>"),
            output_buffer_);
}

// The script is inline, so it is left out where the page's policy blocks it.
TEST_F(ImageRewriteTest, ReportDimensionsToJsFollowsCsp) {
  options()->EnableFilter(RewriteOptions::kExperimentCollectMobImageInfo);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, k1x1GifFile), k1x1GifFile,
                       kContentTypeGif, 100);
  auto page = [](StringPiece script_src) {
    return StrCat(
        "<meta http-equiv=\"Content-Security-Policy\" "
        "content=\"script-src ",
        script_src, "\"><img src=\"", k1x1GifFile, "\">");
  };
  ParseUrl(StrCat(kTestDomain, "blocked.html"), page("'nonce-abc'"));
  EXPECT_THAT(output_buffer_,
              ::testing::Not(::testing::HasSubstr("psMobStaticImageInfo")));
  ParseUrl(StrCat(kTestDomain, "allowed.html"), page("'unsafe-inline'"));
  EXPECT_THAT(output_buffer_, ::testing::HasSubstr("psMobStaticImageInfo"));
}

TEST_F(ImageRewriteTest, ReportDimensionsToJsEncodesUrls) {
  options()->EnableFilter(RewriteOptions::kExperimentCollectMobImageInfo);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  const GoogleString gif_url = StrCat(kTestDomain, "a.gif?b&c");
  AddFileToMockFetcher(gif_url, k1x1GifFile, kContentTypeGif, 100);

  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "dims.html"));
  rewrite_driver()->ParseText(StrCat("<img src=\"", gif_url, "\">"));
  rewrite_driver()->FinishParse();

  EXPECT_NE(GoogleString::npos, output_buffer_.find(StrCat(
                                    "psMobStaticImageInfo = {\"", kTestDomain,
                                    "a.gif?b\\x26c\":{w:1,h:1},}")))
      << output_buffer_;
}

TEST_F(ImageRewriteTest, ReportDimensionsToJsPartial) {
  // Test where one image isn't loaded in time. We report partial info.
  SetupWaitFetcher();
  options()->EnableFilter(RewriteOptions::kExperimentCollectMobImageInfo);
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "a.png"), kBikePngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher(StrCat(kTestDomain, "b.jpeg"), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);
  factory()->wait_url_async_fetcher()->DoNotDelay(StrCat(kTestDomain, "a.png"));

  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "dims.html"));
  rewrite_driver()->ParseText("<img src=\"a.png\"><img src=\"b.jpeg\">");
  rewrite_driver()->FinishParse();

  GoogleString out_png_url(Encode("", "ic", "0", "a.png", "jpg"));
  GoogleString out_jpeg_url(Encode("", "ic", "0", "b.jpeg", "jpg"));
  GoogleString js1 = StrCat(
      "psMobStaticImageInfo = {"
      "\"",
      kTestDomain, out_png_url,
      "\":{w:100,h:100},"
      "}");
  GoogleString js2 = StrCat(
      "psMobStaticImageInfo = {"
      "\"",
      kTestDomain, out_png_url,
      "\":{w:100,h:100},"
      "\"",
      kTestDomain, out_jpeg_url,
      "\":{w:1023,h:766},"
      "}");
  EXPECT_EQ(StrCat("<img src=\"", out_png_url, "\">", "<img src=\"b.jpeg\">",
                   "<script>", js1, "</script>"),
            output_buffer_);

  CallFetcherCallbacks();

  // Next time all is available.
  output_buffer_.clear();
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "dims2.html"));
  rewrite_driver()->ParseText("<img src=\"a.png\"><img src=\"b.jpeg\">");
  rewrite_driver()->FinishParse();
  EXPECT_EQ(StrCat("<img src=\"", out_png_url, "\">", "<img src=\"",
                   out_jpeg_url, "\">", "<script>", js2, "</script>"),
            output_buffer_);
}

TEST_F(ImageRewriteTest, DebugMessageImageInfo) {
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher("photo_opaque.gif", kChefGifFile, kContentTypeGif, 100);
  AddFileToMockFetcher("graphic_transparent.png", kCuppaTPngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher("animated.gif", kCradleAnimation, kContentTypeGif, 100);

  Parse("single_attribute",
        "<img src=photo_opaque.gif>"
        "<img src=graphic_transparent.png><img src=animated.gif>");

  const GoogleString expected =
      StrCat("<img src=", Encode("", "ic", "0", "photo_opaque.gif", "png"),
             ">"
             "<!--Image http://test.com/photo_opaque.gif "
             "does not appear to need resizing.-->"
             "<!--Image http://test.com/photo_opaque.gif "
             "has no transparent pixels, is not sensitive to compression "
             "noise, and has no animation.-->"
             "<img src=graphic_transparent.png>"
             "<!--Image http://test.com/graphic_transparent.png "
             "does not appear to need resizing.-->"
             "<!--Image http://test.com/graphic_transparent.png "
             "has transparent pixels, is sensitive to compression noise, "
             "and has no animation.-->"
             "<img src=animated.gif>"
             "<!--Image http://test.com/animated.gif "
             "does not appear to need resizing.-->"
             "<!--Image http://test.com/animated.gif "
             "has no transparent pixels, is sensitive to compression noise, "
             "and has animation.-->");

  EXPECT_THAT(output_buffer_, HasSubstr(expected));
}

TEST_F(ImageRewriteTest, DebugMessageInline) {
  options()->set_image_inline_max_bytes(100);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  rewrite_driver()->AddFilters();

  GoogleString initial_url = StrCat(kTestDomain, kChefGifFile);
  GoogleString page_url = StrCat(kTestDomain, "test.html");
  AddFileToMockFetcher(initial_url, kChefGifFile, kContentTypeGif, 100);
  const char html_boilerplate[] = "<img src='%s' width='10' height='12'>";
  GoogleString html_input =
      absl::StrFormat(html_boilerplate, initial_url.c_str());

  ParseUrl(page_url, html_input);

  const char kInlineMessage[] =
      "The image was not inlined because it has too many bytes.";
  EXPECT_THAT(output_buffer_, HasSubstr(kInlineMessage));
}

TEST_F(ImageRewriteTest, DebugMessageUnauthorized) {
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kResizeImages);
  options()->EnableFilter(RewriteOptions::kDebug);
  rewrite_driver()->AddFilters();
  const char kAuthorizedPath[] = "http://test.com/photo_opaque.gif";
  const char kUnauthorizedPath[] = "http://unauth.com/photo_opaque.gif";
  AddFileToMockFetcher(kAuthorizedPath, kChefGifFile, kContentTypeGif, 100);
  AddFileToMockFetcher(kUnauthorizedPath, kChefGifFile, kContentTypeGif, 100);

  Parse("unauthorized_domain", StrCat("<img src=", kAuthorizedPath,
                                      ">"
                                      "<img src=",
                                      kUnauthorizedPath, ">"));

  GoogleUrl unauth_gurl(kUnauthorizedPath);
  const GoogleString expected = StrCat(
      "<img src=", Encode(kTestDomain, "ic", "0", "photo_opaque.gif", "png"),
      ">"
      "<!--Image http://test.com/photo_opaque.gif "
      "does not appear to need resizing.-->"
      "<!--Image http://test.com/photo_opaque.gif "
      "has no transparent pixels, is not sensitive to compression "
      "noise, and has no animation.-->"
      "<img src=",
      kUnauthorizedPath, ">", "<!--",
      rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
          unauth_gurl, RewriteDriver::InputRole::kImg),
      "-->");

  EXPECT_THAT(output_buffer_, HasSubstr(expected));
}

// Chrome on iPhone rewrites a photo-like GIF to lossy WebP but cannot inline
// it.
TEST_F(ImageRewriteTest, ChromeIphoneOutlinesWebP) {
  TestInlining(true, UserAgentMatcherTestBase::kIPhoneChrome36UserAgent,
               kChefGifFile, kContentTypeGif, kContentTypeWebp, false);
}

// Chrome on iPad rewrites a graphics-like PNG to lossless WebP but cannot
// inline it.
TEST_F(ImageRewriteTest, ChromeIpadInlinesPng) {
  TestInlining(true, UserAgentMatcherTestBase::kIPadChrome36UserAgent,
               kCuppaTPngFile, kContentTypePng, kContentTypeWebp, false);
}

// Chrome on iPad rewrites a JPEG to lossy WebP but cannot inline it.
TEST_F(ImageRewriteTest, ChromeIpadOutlinesWebp) {
  TestInlining(true, UserAgentMatcherTestBase::kIPadChrome36UserAgent,
               kPuzzleJpgFile, kContentTypeJpeg, kContentTypeWebp, false);
}

// Chrome on iPhone rewrites a graphics-like PNG to another PNG and inlines it.
TEST_F(ImageRewriteTest, ChromeIphoneInlinesPng) {
  TestInlining(false, UserAgentMatcherTestBase::kIPhoneChrome36UserAgent,
               kCuppaPngFile, kContentTypePng, kContentTypePng, true);
}

// Chrome on iPad rewrites a JPEG to another JPEG and inlines it.
TEST_F(ImageRewriteTest, ChromeIpadInlinesJpeg) {
  TestInlining(false, UserAgentMatcherTestBase::kIPadChrome36UserAgent,
               kPuzzleJpgFile, kContentTypeJpeg, kContentTypeJpeg, true);
}

// Safari on iPhone rewrites a photo-like GIF to JPEG and inlines it.
TEST_F(ImageRewriteTest, SafariIphoneInlinesJpeg) {
  TestInlining(false, UserAgentMatcherTestBase::kIPhone4Safari, kChefGifFile,
               kContentTypeGif, kContentTypeJpeg, true);
}

// Chrome on Android rewrites a photo-like PNG to lossy WebP and inlines it.
TEST_F(ImageRewriteTest, ChromeAndroidInlinesWebP) {
  TestInlining(true, UserAgentMatcherTestBase::kAndroidChrome21UserAgent,
               kChefGifFile, kContentTypeGif, kContentTypeWebp, true);
}

// Chrome on desktop rewrites a JPEG to lossy WebP and inlines it.
TEST_F(ImageRewriteTest, ChromeDesktopInlinesWebp) {
  TestInlining(true, UserAgentMatcherTestBase::kChrome18UserAgent,
               kPuzzleJpgFile, kContentTypeJpeg, kContentTypeWebp, true);
}

// Chrome on Android rewrites a graphics-like PNG to lossless WebP and
// inlines it.
TEST_F(ImageRewriteTest, ChromeAndroidInlinesLosslessWebp) {
  TestInlining(true, UserAgentMatcherTestBase::kNexus10ChromeUserAgent,
               kCuppaTPngFile, kContentTypePng, kContentTypeWebp, true);
}

TEST_F(ImageRewriteTest, PngExceedResolutionLimit) {
  TestResolutionLimit(kResolutionLimitBytes - 1, kResolutionLimitPngFile,
                      kContentTypePng, false /*try_webp*/, false /*try_resize*/,
                      false /*expect_rewritten*/);
}

TEST_F(ImageRewriteTest, JpegExceedResolutionLimit) {
  TestResolutionLimit(kResolutionLimitBytes - 1, kResolutionLimitJpegFile,
                      kContentTypeJpeg, false /*try_webp*/,
                      false /*try_resize*/, false /*expect_rewritten*/);
}

TEST_F(ImageRewriteTest, PngInResolutionLimit) {
  TestResolutionLimit(kResolutionLimitBytes, kResolutionLimitPngFile,
                      kContentTypePng, true /*try_webp*/, true /*try_resize*/,
                      true /*expect_rewritten*/);
}

TEST_F(ImageRewriteTest, PngInResolutionLimitNoResizing) {
  TestResolutionLimit(kResolutionLimitBytes, kResolutionLimitPngFile,
                      kContentTypePng, true /*try_webp*/, false /*try_resize*/,
                      true /*expect_rewritten*/);
}

TEST_F(ImageRewriteTest, JpegInResolutionLimit) {
  TestResolutionLimit(kResolutionLimitBytes, kResolutionLimitJpegFile,
                      kContentTypeJpeg, true /*try_webp*/, true /*try_resize*/,
                      true /*expect_rewritten*/);
}

TEST_F(ImageRewriteTest, JpegInResolutionLimitNoResizing) {
  TestResolutionLimit(kResolutionLimitBytes, kResolutionLimitJpegFile,
                      kContentTypeJpeg, true /*try_webp*/, false /*try_resize*/,
                      true /*expect_rewritten*/);
}

// Regression test for the int64 overflow that bypassed the resolution DoS
// guard. When an image reports dimensions large enough that
// width * height * 4 overflows int64, the signed multiplication wraps
// negative, so `(negative) > image_resolution_limit_bytes()` is false and the
// oversized image is NOT dropped (defeating the anti-DoS guard and feeding huge
// downstream allocations). The overflow-safe guard must still drop it.
//
// We start from a real (blank) PNG and overwrite only the IHDR width/height
// fields with INT32_MAX (0x7FFFFFFF) each. The PNG signature and "IHDR" label
// are untouched, so the image is still recognized as a PNG and reports these
// dimensions straight from its header, with no decode or allocation. With
// width == height == 0x7FFFFFFF, width * height * 4 overflows int64.
TEST_F(ImageRewriteTest, ResolutionLimitInt64OverflowIsDropped) {
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_image_resolution_limit_bytes(kResolutionLimitBytes);
  rewrite_driver()->AddFilters();

  GoogleString png;
  ASSERT_TRUE(LoadFile(kLargePngFile, &png));
  // PNG layout: 8-byte signature + 4-byte chunk length + "IHDR" places the
  // big-endian width at byte offset 16 and height at offset 20 (see
  // PngIntAtPosition / ImageHeaders::kIHDRDataStart, which is 16).
  const size_t kIhdrWidthOffset = 16;
  ASSERT_GE(png.size(), kIhdrWidthOffset + 8);
  // 0x7F 0xFF 0xFF 0xFF twice => width = height = INT32_MAX: positive (so the
  // dimensions survive the validity check) but their area * 4 overflows int64.
  for (int i = 0; i < 8; ++i) {
    png[kIhdrWidthOffset + i] = (i % 4 == 0) ? '\x7f' : '\xff';
  }

  const GoogleString url = StrCat(kTestDomain, "overflow.png");
  SetResponseWithDefaultHeaders(url, kContentTypePng, png, 100);
  ParseUrl(StrCat(kTestDomain, "test.html"), StrCat("<img src='", url, "'>"));

  Variable* image_rewrites =
      statistics()->GetVariable(ImageRewriteFilter::kImageRewrites);
  Variable* no_rewrites = statistics()->GetVariable(
      ImageRewriteFilter::kImageNoRewritesHighResolution);
  EXPECT_EQ(0, image_rewrites->Get());
  EXPECT_EQ(1, no_rewrites->Get())
      << "int64 overflow bypassed the resolution guard; the oversized image "
         "was not dropped";
}

// The resolution limit applies to the canvas a GIF is decoded at. When the
// header declares a screen smaller than the first frame, the frame reader
// grows the canvas to that frame, so the frame's size is what counts.
TEST_F(ImageRewriteTest, GifResolutionLimitCountsTheDecodedCanvas) {
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  // transparent.gif is 320x320. The limit admits a 320x160 image but not the
  // whole frame.
  options()->set_image_resolution_limit_bytes(320 * 320 * 4 - 1);
  rewrite_driver()->AddFilters();

  GoogleString gif;
  ASSERT_TRUE(LoadFile("transparent.gif", &gif));
  // The logical screen height is the 16-bit little-endian field after the
  // width (ImageHeaders::kGifDimStart + kGifIntSize). Halve it.
  const size_t height_pos =
      ImageHeaders::kGifDimStart + ImageHeaders::kGifIntSize;
  ASSERT_GT(gif.size(), height_pos + 1);
  gif[height_pos] = static_cast<char>(160);
  gif[height_pos + 1] = 0;

  const GoogleString url = StrCat(kTestDomain, "short_screen.gif");
  SetResponseWithDefaultHeaders(url, kContentTypeGif, gif, 100);
  ParseUrl(StrCat(kTestDomain, "short_screen.html"),
           StrCat("<img src='", url, "'>"));

  EXPECT_EQ(
      0, statistics()->GetVariable(ImageRewriteFilter::kImageRewrites)->Get());
  EXPECT_EQ(
      1, statistics()
             ->GetVariable(ImageRewriteFilter::kImageNoRewritesHighResolution)
             ->Get());
}

// recompress_webp is a core filter; convert_to_webp_animated is opt-in. Without
// the opt-in filter the animated level cannot change the encoded output -- it
// settles at the lossless/alpha level, which encodes identically -- so taking it
// would split the metadata cache key and force a re-optimization pass producing
// identical output. An animated-capable client must therefore key as lossless
// here.
TEST_F(ImageRewriteTest, RecompressWebpAloneKeepsLosslessCacheKey) {
  options()->EnableFilter(RewriteOptions::kRecompressWebp);
  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();
  ASSERT_TRUE(rewrite_driver()->request_properties()->SupportsWebpAnimated());

  const ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_LOSSY_LOSSLESS_ALPHA,
            context.libwebp_level());
  EXPECT_EQ("v", ImageUrlEncoder::CacheKeyFromResourceContext(context));
}

// The opt-in filter is what makes the animated level change the encoded
// output, so there the distinct cache key is earned.
TEST_F(ImageRewriteTest, ConvertToWebpAnimatedTakesAnimatedCacheKey) {
  options()->EnableFilter(RewriteOptions::kRecompressWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  ClearRewriteDriver();
  SetupForWebpAnimated();
  SetDriverRequestHeaders();

  const ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_ANIMATED, context.libwebp_level());
  EXPECT_EQ("a", ImageUrlEncoder::CacheKeyFromResourceContext(context));
}

// This guards an OUTPUT regression, not a cache-key detail.
//
// SupportsWebpAnimated() and SupportsWebpLosslessAlpha() are independent:
// RequestProperties ANDs the user-agent verdict with DownstreamCachingDirectives,
// which keys animated on the "wa" filter id and lossless/alpha on "ws". No
// user-agent string alone yields animated-without-lossless, but a downstream
// cache advertising "wa" and not "ws" does -- as exercised below.
//
// Such a request must still settle at LIBWEBP_LOSSY_LOSSLESS_ALPHA. If it fell
// through to LIBWEBP_LOSSY_ONLY, SetWebpCompressionOptions would clear
// allow_webp_alpha, and alpha-bearing PNG/GIF images would stop being converted
// to WebP at all -- different bytes served, not merely a different key.
TEST_F(ImageRewriteTest, AnimatedCapableWithoutLosslessKeepsAlphaLevel) {
  options()->EnableFilter(RewriteOptions::kRecompressWebp);
  ClearRewriteDriver();
  SetupForWebpAnimated();
  // Advertise animated + jpeg-to-webp, but deliberately NOT lossless ("ws").
  AddRequestAttribute(kPsaCapabilityList, "wa,jw:");
  SetDriverRequestHeaders();

  const RequestProperties* request_properties =
      rewrite_driver()->request_properties();
  ASSERT_TRUE(request_properties->SupportsWebpAnimated());
  ASSERT_FALSE(request_properties->SupportsWebpLosslessAlpha());

  const ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_LOSSY_LOSSLESS_ALPHA,
            context.libwebp_level())
      << "an animated-capable request must never settle below the "
         "lossless/alpha level; LIBWEBP_LOSSY_ONLY would drop alpha->WebP "
         "conversion";
}

// Companion to the test above: it pins the OTHER side of the predicate, namely
// that the animated capability lifts a request to the lossless/alpha level ONLY
// under recompress_webp -- exactly the requests that used to take the animated
// level -- and not merely because some WebP filter happens to be on.
//
// The same animated-capable, not-lossless-capable client is used here, but with
// recompress_webp OFF and convert_to_webp_lossless ON. Such a request has always
// settled at LIBWEBP_LOSSY_ONLY, with allow_webp_alpha off. Lifting it to
// LIBWEBP_LOSSY_LOSSLESS_ALPHA would start emitting alpha WebP where none was
// emitted before -- an output change, and one a downstream cache that declined
// to vary on "ws" has explicitly not opted into.
//
// So do NOT "simplify" the branch predicate to
//   (SupportsWebpLosslessAlpha() || SupportsWebpAnimated()) &&
//   (recompress_webp || convert_to_webp_lossless)
// however tempting the symmetry looks -- that form is what this test forbids.
TEST_F(ImageRewriteTest, AnimatedCapableLosslessFilterAloneKeepsLossyOnly) {
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->DisableFilter(RewriteOptions::kRecompressWebp);
  ClearRewriteDriver();
  SetupForWebpAnimated();
  AddRequestAttribute(kPsaCapabilityList, "wa,jw:");
  SetDriverRequestHeaders();

  const RequestProperties* request_properties =
      rewrite_driver()->request_properties();
  ASSERT_TRUE(request_properties->SupportsWebpAnimated());
  ASSERT_FALSE(request_properties->SupportsWebpLosslessAlpha());
  ASSERT_TRUE(request_properties->SupportsWebpRewrittenUrls());
  ASSERT_FALSE(options()->Enabled(RewriteOptions::kRecompressWebp));

  const ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_LOSSY_ONLY, context.libwebp_level())
      << "without recompress_webp the animated capability must not lift this "
         "request to the lossless/alpha level; that would turn "
         "allow_webp_alpha "
         "on where it has always been off";
}

// Companion to the three guards above, pinning the other direction: WebP
// capability comes from the Accept header and from nothing else. A current
// Chrome user agent -- the strongest WebP signal a user-agent string can carry,
// and one the deleted lossless/animated allow lists used to match -- must not
// produce any WebP level when the request carries no "Accept: image/webp".
TEST_F(ImageRewriteTest, NoAcceptHeaderMeansNoWebpFromUserAgentAlone) {
  options()->EnableFilter(RewriteOptions::kRecompressWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  ClearRewriteDriver();
  SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome137UserAgent);
  SetDriverRequestHeaders();

  const RequestProperties* request_properties =
      rewrite_driver()->request_properties();
  EXPECT_FALSE(request_properties->SupportsWebpInPlace());
  EXPECT_FALSE(request_properties->SupportsWebpRewrittenUrls());
  EXPECT_FALSE(request_properties->SupportsWebpLosslessAlpha());
  EXPECT_FALSE(request_properties->SupportsWebpAnimated());

  const ResourceContext context = MintingResourceContext();
  EXPECT_EQ(ResourceContext::LIBWEBP_NONE, context.libwebp_level());
}

// The one exception to the rule above. Safari 16+ and Firefox
// 132+ decode WebP but omit image/webp from a navigation Accept, so for
// exactly that population the capability is derived from the user-agent
// string -- by setting the same accepts_webp_ bit an Accept header sets.
// It must therefore be indistinguishable downstream: full flavour parity
// (lossy/lossless/alpha/animated), the same libwebp_level, and hence the
// same metadata cache partition ('v') as Chrome's Accept-derived grant.
// A weaker, lossy-only grant would mint into the sparse 'w' partition and
// self-MISS against every Accept-minted entry on re-fetch -- the failure
// mode that gated D1 on the Accept collapse.
TEST_F(ImageRewriteTest, UserAgentDerivedWebpMintsIntoAcceptDerivedPartition) {
  options()->EnableFilter(RewriteOptions::kRecompressWebp);

  // The Accept-derived reference: a plain WebP-advertising client.
  ClearRewriteDriver();
  SetupForWebp();
  SetDriverRequestHeaders();
  const ResourceContext accept_context = MintingResourceContext();
  ASSERT_EQ("v", ImageUrlEncoder::CacheKeyFromResourceContext(accept_context));

  // The UA-derived client: Safari 16 sending a navigation Accept with no
  // image types at all.
  ClearRewriteDriver();
  SetCurrentUserAgent(UserAgentMatcherTestBase::kSafari16UserAgent);
  AddRequestAttribute(
      HttpAttributes::kAccept,
      "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
  SetDriverRequestHeaders();

  const RequestProperties* request_properties =
      rewrite_driver()->request_properties();
  ASSERT_TRUE(request_properties->SupportsWebpRewrittenUrls());
  ASSERT_TRUE(request_properties->SupportsWebpLosslessAlpha());
  ASSERT_TRUE(request_properties->SupportsWebpAnimated());
  // ...but never reported as an observed Accept header.
  EXPECT_FALSE(request_properties->SupportsWebpInPlace());

  const ResourceContext ua_context = MintingResourceContext();
  EXPECT_EQ(accept_context.libwebp_level(), ua_context.libwebp_level());
  EXPECT_EQ("v", ImageUrlEncoder::CacheKeyFromResourceContext(ua_context));
}

// End-to-end flavour of the partition pin above: the same source image
// rewrites to the SAME .webp URL for an Accept-advertising client and for a
// UA-derived Safari 16, and the Safari rewrite is a metadata cache hit on the
// Accept-minted entry, not a second optimization.
TEST_F(ImageRewriteTest, UserAgentDerivedWebpReusesAcceptMintedUrl) {
  AddFileToMockFetcher(StrCat(kTestDomain, "a.jpeg"), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  Variable* image_rewrites =
      statistics()->GetVariable(ImageRewriteFilter::kImageRewrites);

  SetupForWebp();
  ValidateExpected("accept_derived", "<img src=a.jpeg>",
                   "<img src=xa.jpeg.pagespeed.ic.0.webp>");
  EXPECT_EQ(1, image_rewrites->Get());

  ClearRewriteDriver();
  SetCurrentUserAgent(UserAgentMatcherTestBase::kSafari16UserAgent);
  AddRequestAttribute(
      HttpAttributes::kAccept,
      "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8");
  ValidateExpected("ua_derived", "<img src=a.jpeg>",
                   "<img src=xa.jpeg.pagespeed.ic.0.webp>");
  EXPECT_EQ(1, image_rewrites->Get())
      << "the UA-derived client must reuse the Accept-minted metadata entry, "
         "not re-optimize into a partition of its own";
}

TEST_F(ImageRewriteTest, AnimatedGifToWebpWithWebpAnimatedUa) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpAnimated();
  TestSingleRewrite(kCradleAnimation, kContentTypeGif, kContentTypeWebp, "",
                    " width=\"200\" height=\"150\"", true, false);

  TestConversionVariables(0, 0, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 1, 0,  // gif animated
                          true);
}

// Retargeted from AnimatedGifToWebpWithWebpLaUa, which asserted that a client
// advertising WebP but not matching the animated user-agent list was denied
// animated WebP. That distinction no longer exists: "Accept: image/webp" is
// read as support for every WebP flavour, so the plainest possible WebP client
// gets the animated conversion too, and only the convert_to_webp_animated
// filter decides whether it happens (see AnimatedGifToWebpNotEnabled).
// It is therefore a deliberate near-duplicate of AnimatedGifToWebpWithWebpAnimatedUa
// above: the pair is the user-agent-invariance pin, and they must stay identical.
TEST_F(ImageRewriteTest, AnimatedGifToWebpWithPlainWebpAccept) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebp();
  TestSingleRewrite(kCradleAnimation, kContentTypeGif, kContentTypeWebp, "",
                    " width=\"200\" height=\"150\"", true, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 1, 0,  // gif animated
                          true);
}

// WebP conversion runs against a timeout by default; a negative value turns
// it off.
TEST_F(ImageRewriteTest, WebpConversionTimeoutOnByDefault) {
  ImageRewriteFilter image_rewrite_filter(rewrite_driver());
  ResourceContext ctx;
  image_rewrite_filter.EncodeUserAgentIntoResourceContext(&ctx);
  const ResourcePtr res_ptr(
      rewrite_driver()->CreateInputResourceAbsoluteUncheckedForTestsOnly(
          "data:image/png;base64,test"));
  std::unique_ptr<Image::CompressionOptions> img_options(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_LT(0, img_options->webp_conversion_timeout_ms);
  EXPECT_EQ(RewriteOptions::kDefaultImageWebpTimeoutMs,
            img_options->webp_conversion_timeout_ms);

  // A negative value still means no timeout.
  options()->ClearSignatureForTesting();
  options()->set_image_webp_timeout_ms(-1);
  img_options.reset(
      image_rewrite_filter.ImageOptionsForLoadedResource(ctx, res_ptr));
  EXPECT_EQ(-1, img_options->webp_conversion_timeout_ms);
}

// CradleAnimation.gif has 36 frames; with the cap below that, the animation is
// served as-is and counted as a failed animated conversion.
TEST_F(ImageRewriteTest, AnimatedGifOverFrameCapNotConverted) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  options()->set_image_max_animated_frames(35);
  rewrite_driver()->AddFilters();
  SetupForWebpAnimated();
  TestSingleRewrite(kCradleAnimation, kContentTypeGif, kContentTypeGif, "",
                    " width=\"200\" height=\"150\"", false, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 1,  // gif animated
                          true);
}

// An animation with more frames than the AVIF writer encodes keeps its URL,
// and the conversion is not tried again when the next page uses the image.
TEST_F(ImageRewriteTest, AnimatedGifOverAvifFrameLimitIsTriedOnce) {
  StdioFileSystem stdio_file_system;
  GoogleString cradle;
  ASSERT_TRUE(stdio_file_system.ReadFile(
      StrCat(GTestSrcDir(), "/test/net/instaweb/rewriter/testdata/",
             kCradleAnimation)
          .c_str(),
      &cradle, message_handler()));
  const GoogleString gif = AppendCopyOfLastGifFrame(cradle);
  ASSERT_LT(cradle.size(), gif.size());

  options()->EnableFilter(RewriteOptions::kConvertToAvifAnimated);
  ResetForAvif();
  SetResponseWithDefaultHeaders("long.gif", kContentTypeGif, gif, 100);
  rewrite_driver()->AddFilters();

  Histogram* avif_failures = statistics()->GetHistogram(
      ImageRewriteFilter::kImageAvifFromGifAnimatedFailureMs);
  Histogram* avif_successes = statistics()->GetHistogram(
      ImageRewriteFilter::kImageAvifFromGifAnimatedSuccessMs);
  for (int i = 0; i < 2; ++i) {
    Parse(StrCat("long_animation_", i), "<img src=\"long.gif\">");
    EXPECT_EQ(1, CountSubstring(output_buffer_, "<img src=\"long.gif\">"))
        << output_buffer_;
    EXPECT_EQ(1, avif_failures->Count()) << i;
    EXPECT_EQ(0, avif_successes->Count()) << i;
  }
}

TEST_F(ImageRewriteTest, AnimatedGifToWebpNotEnabled) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertToWebpLossless);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpAnimated();
  TestSingleRewrite(kCradleAnimation, kContentTypeGif, kContentTypeGif, "",
                    " width=\"200\" height=\"150\"", false, false);
  TestConversionVariables(0, 0, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          false);
}

TEST_F(ImageRewriteTest, GifToWebpLosslessWithWebpAnimatedUa) {
  options()->EnableFilter(RewriteOptions::kInsertImageDimensions);
  options()->EnableFilter(RewriteOptions::kConvertGifToPng);
  options()->EnableFilter(RewriteOptions::kConvertPngToJpeg);
  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();
  SetupForWebpAnimated();
  TestSingleRewrite(kChefGifFile, kContentTypeGif, kContentTypeWebp, "",
                    " width=\"192\" height=\"256\"", true, false);
  TestConversionVariables(0, 1, 0,  // gif
                          0, 0, 0,  // png
                          0, 0, 0,  // jpg
                          0, 0, 0,  // gif animated
                          true);
}

TEST_F(ImageRewriteTest, AnimatedNoCacheReuse) {
  // Make sure we don't reuse results for animated webp-capable UAs for
  // non-webp targets.
  AddFileToMockFetcher(StrCat(kTestDomain, "a.jpeg"), kPuzzleJpgFile,
                       kContentTypeJpeg, 100);

  options()->EnableFilter(RewriteOptions::kConvertJpegToWebp);
  options()->EnableFilter(RewriteOptions::kConvertToWebpAnimated);
  options()->set_image_recompress_quality(85);
  rewrite_driver()->AddFilters();

  // WebP capable browser --- made a WebP image.
  SetupForWebpAnimated();
  ValidateExpected("webp broswer", "<img src=a.jpeg>",
                   "<img src=xa.jpeg.pagespeed.ic.0.webp>");
  ClearRewriteDriver();

  // Not a WebP browser -- don't!
  SetCurrentUserAgent("curl");
  ValidateNoChanges("non-webp broswer", "<img src=a.jpeg>");
}

// In-place optimization is request-independent: the same bytes go to every
// client, so the response never carries a Vary: header.  It may still convert
// between formats when the target is universally supported (photographic PNG
// to JPEG via convert_png_to_jpeg), but never based on who is asking; the
// request-gated targets (WebP, AVIF) are reserved for rewritten URLs.
TEST_F(ImageRewriteTest, IproIsRequestIndependentAndNeverVaries) {
  SetupIproTests();
  rewrite_driver()->AddFilters();

  struct {
    const char* user_agent;
    const char* accept;
  } kAgents[] = {
      {UserAgentMatcherTestBase::kNexus6Chrome44UserAgent, "image/webp"},
      {UserAgentMatcherTestBase::kIPhoneUserAgent, ""},
      {UserAgentMatcherTestBase::kFirefoxUserAgent, ""},
      {"curl/8.0", "*/*"},
  };
  struct {
    const char* file;
    const ContentType* expected_type;
  } kImages[] = {
      // JPEG photo, recompressed as JPEG.
      {kPuzzleJpgFile, &kContentTypeJpeg},
      // Non-photographic PNG, recompressed as PNG.
      {kCuppaPngFile, &kContentTypePng},
      // Photographic PNG, converted to JPEG for every client alike.
      {kBikePngFile, &kContentTypeJpeg},
  };

  for (const auto& image : kImages) {
    GoogleString baseline_body;
    const char* baseline_agent = nullptr;
    for (const auto& agent : kAgents) {
      GoogleString body;
      ResponseHeaders headers;
      ClearRewriteDriver();
      SetCurrentUserAgent(agent.user_agent);
      if (*agent.accept != '\0') {
        AddRequestAttribute(HttpAttributes::kAccept, agent.accept);
      }
      // Save-Data and Via must not move the needle either.
      AddRequestAttribute(HttpAttributes::kSaveData, "on");
      AddRequestAttribute(HttpAttributes::kVia, "proxy");
      EXPECT_TRUE(
          FetchResourceUrl(StrCat(kTestDomain, image.file), &body, &headers));

      EXPECT_FALSE(headers.Has(HttpAttributes::kVary))
          << image.file << " " << agent.user_agent << ": "
          << headers.Lookup1(HttpAttributes::kVary);
      EXPECT_FALSE(headers.HasValue(HttpAttributes::kCacheControl,
                                    HttpAttributes::kPrivate))
          << image.file << " " << agent.user_agent;
      EXPECT_EQ(image.expected_type, headers.DetermineContentType())
          << image.file << " " << agent.user_agent << ": "
          << headers.DetermineContentType()->mime_type();

      if (baseline_agent == nullptr) {
        baseline_agent = agent.user_agent;
        baseline_body = body;
      } else {
        // Compare the actual payload bytes, not just their length.
        EXPECT_TRUE(body == baseline_body)
            << image.file << ": " << agent.user_agent
            << " received different bytes than " << baseline_agent;
      }
    }
  }
}

// Images referenced from CSS that is optimized in place must not be inlined
// into that CSS: whether a browser supports data: URI images is a per-request
// property, and in-place responses are cached request-independently with no
// Vary: header.  The same CSS bytes must go to a browser that supports
// inlining and to one that does not.
TEST_F(ImageRewriteTest, IproCssImageInliningIsRequestIndependent) {
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->set_css_image_inline_max_bytes(100000);
  options()->set_image_inline_max_bytes(100000);
  options()->set_always_rewrite_css(true);
  options()->set_in_place_rewriting_enabled(true);
  options()->set_in_place_wait_for_optimized(true);
  rewrite_driver()->AddFilters();

  const char kPngFile[] = "a.png";
  const char kCssFile[] = "a.css";
  AddFileToMockFetcher(StrCat(kTestDomain, kPngFile), kCuppaPngFile,
                       kContentTypePng, 100);
  SetResponseWithDefaultHeaders(kCssFile, kContentTypeCss,
                                "div{background-image:url(a.png)}", 100);

  // kChromeUserAgent supports image inlining, kIe6UserAgent does not; the
  // in-place answer must be byte-identical anyway.
  const char* kAgents[] = {UserAgentMatcherTestBase::kChromeUserAgent,
                           UserAgentMatcherTestBase::kIe6UserAgent};
  GoogleString baseline_body;
  bool have_baseline = false;
  for (const char* user_agent : kAgents) {
    GoogleString body;
    ResponseHeaders headers;
    ClearRewriteDriver();
    SetCurrentUserAgent(user_agent);
    EXPECT_TRUE(
        FetchResourceUrl(StrCat(kTestDomain, kCssFile), &body, &headers));

    // Vary: Accept-Encoding (gzip negotiation) is orthogonal and allowed;
    // any request-derived axis (Accept, User-Agent, Save-Data) is not.
    ConstStringStarVector vary_values;
    headers.Lookup(HttpAttributes::kVary, &vary_values);
    for (const GoogleString* vary : vary_values) {
      EXPECT_TRUE(StringCaseEqual(*vary, HttpAttributes::kAcceptEncoding))
          << user_agent << ": unexpected Vary: " << *vary;
    }
    EXPECT_THAT(body, ::testing::Not(HasSubstr("data:"))) << user_agent;
    if (!have_baseline) {
      have_baseline = true;
      baseline_body = body;
    } else {
      EXPECT_TRUE(body == baseline_body)
          << user_agent << " received different in-place CSS bytes";
    }
  }
}

TEST_F(ImageRewriteTest, ContentTypeValidation) {
  ValidateFallbackHeaderSanitization("ic");
}

TEST_F(ImageRewriteTest, BasicCsp) {
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  EnableDebug();
  AddFileToMockFetcher("images/a.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("uploads/b.png", kPuzzleJpgFile, kContentTypeJpeg, 100);
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src */images/;  default-src */uploads/\">";

  ValidateExpected(
      "basic_csp",
      StrCat(kCsp, "<img src=\"images/a.jpg\">", "<img src=\"uploads/b.png\">"),
      StrCat(kCsp, "<img src=\"", Encode("images/", "ic", "0", "a.jpg", "jpg"),
             "\">",
             "<!--Image http://test.com/images/a.jpg does not appear "
             "to need resizing.-->"
             "<img src=\"uploads/b.png\">",
             "<!--The preceding resource was not rewritten "
             "because CSP disallows its fetch-->"));
}

TEST_F(ImageRewriteTest, CspBlocksDataUrlInlining) {
  options()->set_image_inline_max_bytes(100000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  options()->EnableFilter(RewriteOptions::kDebug);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "a.png"), kCuppaPngFile,
                       kContentTypePng, 100);
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src 'self'\">";

  Parse("csp_no_data_inline", StrCat(kCsp, "<img src=\"a.png\">"));
  // img-src 'self' does not match data: URLs, so the image must not be
  // inlined...
  EXPECT_THAT(output_buffer_, ::testing::Not(HasSubstr("src=\"data:")));
  // ...but rewriting to a same-origin URL is still permitted.
  EXPECT_THAT(output_buffer_, HasSubstr(".pagespeed.ic."));
  EXPECT_THAT(output_buffer_,
              HasSubstr("The image was not inlined because the "
                        "Content-Security-Policy on the page does not "
                        "permit data: images."));
  EXPECT_EQ(
      1, statistics()->GetVariable(RewriteStats::kCspBlockedRewrites)->Get());
}

TEST_F(ImageRewriteTest, CspPermitsDataUrlInlining) {
  options()->set_image_inline_max_bytes(100000);
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher(StrCat(kTestDomain, "a.png"), kCuppaPngFile,
                       kContentTypePng, 100);
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src 'self' data:\">";

  Parse("csp_data_inline", StrCat(kCsp, "<img src=\"a.png\">"));
  EXPECT_THAT(output_buffer_, HasSubstr("src=\"data:image/png"));
  EXPECT_EQ(
      0, statistics()->GetVariable(RewriteStats::kCspBlockedRewrites)->Get());
}

TEST_F(ImageRewriteTest, CspBlockedRewriteStatistic) {
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  AddFileToMockFetcher("images/a.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("uploads/b.png", kPuzzleJpgFile, kContentTypeJpeg, 100);
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src */images/\">";

  // b.png is refused at CreateInputResource time by the policy; a.jpg is
  // fetched and rewritten normally.
  Parse("csp_blocked_stat", StrCat(kCsp, "<img src=\"images/a.jpg\">",
                                   "<img src=\"uploads/b.png\">"));
  EXPECT_EQ(
      1, statistics()->GetVariable(RewriteStats::kCspBlockedRewrites)->Get());
}

TEST_F(ImageRewriteTest, RenderCsp) {
  AddRecompressImageFilters();
  rewrite_driver()->AddFilters();
  EnableDebug();
  AddFileToMockFetcher("images/a.jpg", kPuzzleJpgFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher("uploads/b.png", kPuzzleJpgFile, kContentTypeJpeg, 100);

  // We want a policy that only affects output resources here (since the input
  // one will apply at CreateInputResource time, before the cache lookup)
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src */images/ */uploads/b.png\">";

  // Rewrite without CSP, both should change.
  ValidateExpected(
      "no_csp",
      StrCat("<img src=\"images/a.jpg\">", "<img src=\"uploads/b.png\">"),
      StrCat("<img src=\"", Encode("images/", "ic", "0", "a.jpg", "jpg"), "\">",
             "<!--Image http://test.com/images/a.jpg does not appear "
             "to need resizing.-->"
             "<img src=\"",
             Encode("uploads/", "ic", "0", "b.png", "jpg"),
             "\"><!--Image http://test.com/uploads/b.png does not appear "
             "to need resizing.-->"));

  // Rewrite with CSP policy --- reusing cached results from above ---
  // only one should be optimized.
  ValidateExpected(
      "cached_csp",
      StrCat(kCsp, "<img src=\"images/a.jpg\">", "<img src=\"uploads/b.png\">"),
      StrCat(kCsp, "<img src=\"", Encode("images/", "ic", "0", "a.jpg", "jpg"),
             "\">",
             "<!--Image http://test.com/images/a.jpg does not appear "
             "to need resizing.-->"
             "<img src=\"uploads/b.png\">"
             "<!--PageSpeed output (by ImageRewrite) not permitted by "
             "Content Security Policy-->"));
}

namespace {

// PNG C2PA test fixtures, mirrored from image_test.cc and kept local to this
// translation unit. They build a manifest-bearing PNG with a stub caBX chunk
// (no real signing) so the carry tests below stay hermetic. The carry itself is
// the opt-in ImageProvenanceCarry layer above the preserve-by-default floor.

// CRC-32 (ISO 3309 / PNG) over a byte range; a valid CRC keeps the spliced caBX
// chunk well-formed so libpng decodes the image cleanly.
uint32_t PngCrc32(const char* data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= static_cast<unsigned char>(data[i]);
    for (int b = 0; b < 8; ++b) {
      crc = (crc >> 1) ^ (0xEDB88320u & (~(crc & 1u) + 1u));
    }
  }
  return crc ^ 0xFFFFFFFFu;
}

void AppendBE32(uint32_t v, GoogleString* out) {
  out->push_back(static_cast<char>((v >> 24) & 0xFF));
  out->push_back(static_cast<char>((v >> 16) & 0xFF));
  out->push_back(static_cast<char>((v >> 8) & 0xFF));
  out->push_back(static_cast<char>(v & 0xFF));
}

// Builds a valid caBX (C2PA box) PNG chunk carrying the JUMBF signature, framed
// as length(BE32) + "caBX" + data + crc(BE32).
GoogleString MakeCaBxChunk(size_t extra_data_bytes) {
  GoogleString type_and_data;
  type_and_data.append("caBX");                    // PNG C2PA chunk type.
  type_and_data.append("JP");                      // JUMBF superbox tag.
  type_and_data.append("jumb");                    // detector token.
  type_and_data.append("jumd");                    // detector token.
  type_and_data.append("c2pa");                    // detector token.
  type_and_data.append(extra_data_bytes, '\x7E');  // opaque manifest padding.
  const uint32_t data_len = static_cast<uint32_t>(type_and_data.size() - 4);
  GoogleString chunk;
  AppendBE32(data_len, &chunk);
  chunk.append(type_and_data);
  AppendBE32(PngCrc32(type_and_data.data(), type_and_data.size()), &chunk);
  return chunk;
}

// Splices a caBX C2PA chunk into a PNG immediately after the IHDR chunk, where
// ancillary chunks legitimately live. The unknown caBX is ignored by the decoder
// and stripped by the PNG optimizer, so the carry path must re-insert it.
GoogleString SpliceC2paCaBxIntoPng(const GoogleString& png,
                                   size_t extra_bytes) {
  static const char kSig[8] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1A', '\n'};
  EXPECT_GE(png.size(), static_cast<size_t>(8 + 25));
  EXPECT_EQ(0, memcmp(png.data(), kSig, 8));
  // IHDR is the first chunk: 4 (len) + 4 (type) + 13 (data) + 4 (crc) = 25.
  const size_t ihdr_end = 8 + 25;
  EXPECT_EQ(0, memcmp(png.data() + 12, "IHDR", 4));  // type at sig+8+4.
  GoogleString out;
  out.append(png.data(), ihdr_end);        // signature + IHDR.
  out.append(MakeCaBxChunk(extra_bytes));  // spliced caBX.
  out.append(png.data() + ihdr_end,
             png.size() - ihdr_end);  // rest (IDAT..IEND).
  return out;
}

}  // namespace

// The opt-in C2PA carry-through must survive the full image-rewrite
// pipeline driven by the RewriteOptions flag (ImageProvenanceCarry), not just the
// codec in isolation. image_test.cc covers Image::CompressionOptions::c2pa_carry
// directly; these two tests cover the options -> ImageRewriteFilter -> Image
// wiring by fetching a manifest-bearing PNG back through the rewriter.
TEST_F(ImageRewriteTest, CarryC2paPngThroughPipelineKeepsManifest) {
  GoogleString original;
  ASSERT_TRUE(LoadFile(kBikePngFile, &original));
  const GoogleString with_c2pa =
      SpliceC2paCaBxIntoPng(original, /*extra_bytes=*/0);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));
  // The exact original caBX chunk bytes (incl. CRC) the carry path must carry.
  const StringPieceVector chunks =
      pagespeed::image_compression::ExtractPngC2paChunks(with_c2pa);
  ASSERT_EQ(static_cast<size_t>(1), chunks.size());
  const GoogleString carrier(chunks[0].data(), chunks[0].size());

  SetResponseWithDefaultHeaders("carry.png", kContentTypePng, with_c2pa, 100);

  // The Level-B preserve floor is on by default; opt into Level-A carry via the
  // OPTION (the wiring under test), not by touching the Image directly.
  EXPECT_TRUE(options()->preserve_image_provenance());
  // image_provenance_carry() has no convenience setter; set it via its directive
  // name, which also exercises the real operator-config parse path.
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options()->SetOptionFromName(RewriteOptions::kImageProvenanceCarry,
                                         "on"));
  // Recompress PNG ONLY (NOT convert_png_to_jpeg): the carry path requires the
  // image to stay a PNG; a format conversion deliberately falls back to the
  // original (that fallback is covered by image_test.cc).
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  GoogleString out;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "ic", "0", "carry.png", "png"), &out));

  // The pipeline recompressed the PNG (not the byte-identical Level-B skip) ...
  EXPECT_NE(with_c2pa, out);
  EXPECT_LT(out.size(), with_c2pa.size());
  // ... and carried the original caBX chunk (bytes + CRC) through verbatim.
  EXPECT_NE(GoogleString::npos, out.find(carrier))
      << "carried manifest chunk not found in rewritten output";
  // Stronger than a substring match: the output still parses as a structurally
  // valid PNG whose chunk walk yields a C2PA manifest (i.e. the caBX landed as a
  // real chunk, not stray bytes inside IDAT).
  EXPECT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(out));
}

TEST_F(ImageRewriteTest, C2paPngCarryOffSkipsToOriginalThroughPipeline) {
  GoogleString original;
  ASSERT_TRUE(LoadFile(kBikePngFile, &original));
  const GoogleString with_c2pa =
      SpliceC2paCaBxIntoPng(original, /*extra_bytes=*/0);
  ASSERT_TRUE(pagespeed::image_compression::ImageHasC2paManifest(with_c2pa));

  SetResponseWithDefaultHeaders("nocarry.png", kContentTypePng, with_c2pa, 100);

  // Carry left at its default (off); the Level-B floor (on by default) must then
  // serve the manifest-bearing PNG byte-identical (skip-not-strip). This proves
  // the filter actually reads the option: same pipeline, opposite outcome.
  EXPECT_FALSE(options()->image_provenance_carry());
  EXPECT_TRUE(options()->preserve_image_provenance());
  // Same single-filter setup as the carry-on test, so the only difference is the
  // option: PNG recompression with no format conversion.
  options()->EnableFilter(RewriteOptions::kRecompressPng);
  rewrite_driver()->AddFilters();

  GoogleString out;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "ic", "0", "nocarry.png", "png"), &out));

  // Byte-identical: not recompressed, manifest intact.
  EXPECT_EQ(with_c2pa, out);
}

}  // namespace net_instaweb

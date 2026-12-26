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

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/thread/queued_worker_pool.h"
#include "test/net/instaweb/rewriter/css_rewrite_test_base.h"
#include "test/net/instaweb/rewriter/oob_slot_index_cache.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/image/test_utils.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

namespace {

// Filenames of resource files.
constexpr char kBikePngFile[] = "BikeCrashIcn.png";
constexpr char kCuppaPngFile[] = "Cuppa.png";
constexpr char kPuzzleJpgFile[] = "Puzzle.jpg";
constexpr char kChefGifFile[] = "IronChef2.gif";

constexpr char kHtmlTemplate3Divs[] =
    "<head><style>"
    "#div1{background:url(%s) 0 0;width:10px;height:10px}"
    "#div2{background:url(%s) 0 %s;width:%s;height:10px}"
    "#div3{background:url(%s) 0 %s;width:10px;height:10px}"
    "</style></head>";

// Image spriting tests.
class CssImageCombineTest : public CssRewriteTestBase {
 protected:
  void SetUp() override {
    // We setup the options before the upcall so that the
    // CSS filter is created aware of these.
    options()->EnableFilter(RewriteOptions::kSpriteImages);
    CssRewriteTestBase::SetUp();
    AddFileToMockFetcher(StrCat(kTestDomain, kBikePngFile), kBikePngFile,
                         kContentTypePng, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kCuppaPngFile), kCuppaPngFile,
                         kContentTypePng, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFile), kPuzzleJpgFile,
                         kContentTypeJpeg, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kChefGifFile), kChefGifFile,
                         kContentTypeGif, 100);
  }

  void TestSpriting(const char* bike_position, const char* expected_position,
                    bool should_sprite) {
    const GoogleString sprite_string =
        Encode("", "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
    const char* sprite = sprite_string.c_str();
    // The JPEG will not be included in the sprite because we only handle PNGs.
    constexpr char html[] =
        "<head><style>"
        "#div1{background-image:url(%s);"
        "background-position:0 0;width:10px;height:10px}"
        "#div2{background:transparent url(%s);"
        "background-position:%s;width:10px;height:10px}"
        "#div3{background-image:url(%s);width:10px;height:10px}"
        "</style></head>";
    GoogleString before = absl::StrFormat(html, kCuppaPngFile, kBikePngFile,
                                          bike_position, kPuzzleJpgFile);
    GoogleString after = absl::StrFormat(html, sprite, sprite,
                                         expected_position, kPuzzleJpgFile);

    ValidateExpected("sprites_images", before, should_sprite ? after : before);

    // Try it again, this time using the background shorthand with a couple
    // different orderings
    constexpr char html2[] =
        "<head><style>"
        "#div1{background:0 0 url(%s) no-repeat transparent scroll;"
        "width:10px;height:10px}"
        "#div2{background:url(%s) %s repeat fixed;width:10px;height:10px}"
        "#div3{background-image:url(%s);width:10px;height:10px}"
        "</style></head>";

    before = absl::StrFormat(html2, kCuppaPngFile, kBikePngFile, bike_position,
                             kPuzzleJpgFile);
    after = absl::StrFormat(html2, sprite, sprite, expected_position,
                            kPuzzleJpgFile);

    ValidateExpected("sprites_images", before, should_sprite ? after : before);
  }
};

TEST_F(CssImageCombineTest, SpritesImages) {
  // For each of these, expect the following:
  // If spriting is possible, the first image (Cuppa.png)
  // ends up on top and the second image (BikeCrashIcn.png) ends up on the
  // bottom.
  // Cuppa.png 65px wide by 70px high.
  // BikeCrashIcn.png is 100px wide by 100px high.
  // Therefore if you want to see just BikeCrashIcn.png, you need to
  // align the image 70px above the div (i.e. -70px).
  // All the divs are 10px by 10px (which affects the resulting
  // alignments).
  TestSpriting("0 0", "0 -70px", true);
  TestSpriting("left top", "0 -70px", true);
  TestSpriting("top 10px", "10px -70px", true);
  // TODO(nforman): Have spriting reject this since the 5px will
  // display part of the image above this one.
  TestSpriting("-5px 5px", "-5px -65px", true);
  // We want pixels 45 to 55 out of the image, therefore align the image
  // 45 pixels to the left of the div.
  TestSpriting("center top", "-45px -70px", true);
  // Same as above, but this time select the middle 10 pixels vertically,
  // as well (45 to 55, but offset by 70 for the image above).
  TestSpriting("center center", "-45px -115px", true);
  // We want the bottom, right corner of the image, i.e. pixels
  // 90 to 100 (both vertically and horizontally), so align the image
  // 90 pixels to the left and 160 pixels (70 from Cuppa.png) above.
  TestSpriting("right bottom", "-90px -160px", true);
  // Here we need the vertical center (45 to 55, plus the 70 offset),
  // and the horizontal right (90 to 100).
  TestSpriting("center right", "-90px -115px", true);
  // This is equivalent to "center right".
  TestSpriting("right", "-90px -115px", true);
  // This is equivalent to "top center".
  TestSpriting("top", "-45px -70px", true);
}

// A corrupted metadata entry whose partition inputs name slot indexes
// outside the sprite context's slot table must be treated as a miss (and
// recomputed), not indexed into the slot array on the render path.
TEST_F(CssImageCombineTest, OobSlotIndexMetadataTreatedAsMiss) {
  constexpr char html[] =
      "<head><style>"
      "#div1{background:url(%s) 0 0;width:10px;height:10px}"
      "#div2{background:url(%s) 0 -70px;width:10px;height:10px}"
      "</style></head>";
  const GoogleString input = absl::StrFormat(html, kCuppaPngFile, kBikePngFile);

  ParseUrl(kTestDomain, input);
  const GoogleString sprited_output = output_buffer_;
  // Sanity: the two images were combined into a sprite.
  EXPECT_NE(GoogleString::npos, sprited_output.find(".pagespeed.is."));
  ClearStats();

  // Interpose a backend that rewrites every metadata hit to carry a slot
  // index far outside the slot table.  The wrapper does not own its
  // delegate.
  OobSlotIndexCache* corrupting_metadata =
      new OobSlotIndexCache(server_context()->metadata_cache());
  server_context()->DeleteCacheOnDestruction(corrupting_metadata);
  server_context()->set_metadata_cache(corrupting_metadata);

  // The corrupted entry must degrade to a miss and be recomputed, yielding
  // byte-identical output.
  ParseUrl(kTestDomain, input);
  EXPECT_EQ(sprited_output, output_buffer_);
  EXPECT_LE(1, corrupting_metadata->num_corrupted());
  EXPECT_EQ(0, metadata_cache_info().num_hits());
  EXPECT_LE(1, metadata_cache_info().num_misses());
}

// Image spriting tests with debug enabled.
class CssImageCombineUnauthorizedTest : public CssRewriteTestBase {
 protected:
  void SetUp() override {
    options()->EnableFilter(RewriteOptions::kDebug);
    options()->EnableFilter(RewriteOptions::kSpriteImages);
    CssRewriteTestBase::SetUp();
    AddFileToMockFetcher(StrCat("http://unauth.com/", kBikePngFile),
                         kBikePngFile, kContentTypePng, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kCuppaPngFile), kCuppaPngFile,
                         kContentTypePng, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFile), kPuzzleJpgFile,
                         kContentTypeJpeg, 100);
  }
};

TEST_F(CssImageCombineTest, UnauthorizedDomain) {
  const GoogleString bike_path = StrCat("http://unauth.com/", kBikePngFile);
  AddFileToMockFetcher(bike_path, kBikePngFile, kContentTypePng, 100);
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->ComputeSignature();

  const GoogleString kDebugMessage =
      StrCat("<!--Flattening failed: Cannot rewrite ", bike_path,
             " as it is on an unauthorized domain-->");
  constexpr char kDebugStatistics[] = "";
  constexpr char html[] =
      "<head><style>"
      "#div2{background:transparent url(%s);"
      "background-position:0 0;width:10px;height:10px}"
      "</style>%s</head>%s";
  GoogleString before = absl::StrFormat(html, bike_path.c_str(), "", "");
  GoogleString after = absl::StrFormat(html, bike_path.c_str(),
                                       kDebugMessage.c_str(), kDebugStatistics);

  ValidateExpected("unauthorized_domain", before, after);
}

TEST_F(CssImageCombineTest, DontLeak) {
  // Regression test for a leak: we had trouble when a single position was
  // merely "0%".
  constexpr char kHtml[] =
      "<style>"
      "#div2{background:transparent url(Cuppa.png) no-repeat scroll 0%;"
      "background-position:0 0;width:10px;height:10px}"
      "</style>";

  ValidateNoChanges("single_pos", kHtml);
}

class CssImageCombineTestCustomOptions : public CssImageCombineTest {
 protected:
  // Derived classes should set their options and then call
  // CssImageCombineTest::SetUp().
  void SetUp() override {}
};

TEST_F(CssImageCombineTest, SpritesMultiple) {
  GoogleString before, after, sprite;
  // With the same image present 3 times, there should be no sprite.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "10px", kBikePngFile, "0");
  ValidateNoChanges("no_sprite_3_bikes", before);

  // With 2 of the same and 1 different, there should be a sprite without
  // duplication.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "10px", kCuppaPngFile, "0");
  sprite = Encode("", "is", "0", MultiUrl(kBikePngFile, kCuppaPngFile), "png")
               .c_str();
  after = absl::StrFormat(kHtmlTemplate3Divs, sprite.c_str(), sprite.c_str(),
                          "0", "10px", sprite.c_str(), "-100px");
  ValidateExpected("sprite_2_bikes_1_cuppa", before, after);

  // If the second occurrence of the image is unspriteable (e.g. if the div is
  // larger than the image), then don't sprite anything.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "999px", kCuppaPngFile, "0");
  ValidateNoChanges("sprite_none_dimensions", before);
}

// Try the last test from SpritesMultiple with a cold cache.
TEST_F(CssImageCombineTest, NoSpritesMultiple) {
  // If the second occurrence of the image is unspriteable (e.g. if the div is
  // larger than the image), then don't sprite anything.
  GoogleString in_text =
      absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                      "999px", kCuppaPngFile, "0");
  ValidateNoChanges("no_sprite", in_text);
}

// Spriting must apply the same image resolution limit as the image-rewrite
// path: a candidate whose dimensions exceed image_resolution_limit_bytes is
// skipped rather than laid out into a canvas of its declared size.
class CssImageCombineResolutionLimitTest : public CssImageCombineTest {
 protected:
  void SetUp() override {
    // 5000 pixels at 4 bytes per pixel. Cuppa.png is 65x70 (4550 pixels,
    // under the limit); BikeCrashIcn.png is 100x100 (10000 pixels, over it).
    options()->set_image_resolution_limit_bytes(20000);
    CssImageCombineTest::SetUp();
  }
};

TEST_F(CssImageCombineResolutionLimitTest, NoSpriteImagePastResolutionLimit) {
  constexpr char kBefore[] =
      "<head><style>"
      "#div1 { background-image:url('Cuppa.png');width:10px;height:10px}"
      "#div2 { background-image:url('BikeCrashIcn.png');width:10px;height:10px}"
      "</style></head>";
  // The CSS parser normalizes quoting and whitespace on serialization, so
  // pin the exact serialized form.
  constexpr char kAfter[] =
      "<head><style>"
      "#div1{background-image:url(Cuppa.png);width:10px;height:10px}"
      "#div2{background-image:url(BikeCrashIcn.png);width:10px;height:10px}"
      "</style></head>";
  ValidateExpected("sprite_resolution_limit", kBefore, kAfter);
}

// The canvas as a whole must stay within the same budget: every candidate
// individually passes the per-image check, but the canvas is max(width) x
// sum(heights), which multiplies past the limit as images accumulate. No
// sprite is produced in that case.
class CssImageCombineCanvasLimitTest : public CssImageCombineTest {
 protected:
  void SetUp() override {
    // 50000 pixels at 4 bytes per pixel. Each of Cuppa.png (65x70, 4550
    // pixels), BikeCrashIcn.png (100x100, 10000) and IronChef2.gif (192x256,
    // 49152) is under the limit, but their canvas is 192 x 426 = 81792.
    options()->set_image_resolution_limit_bytes(200000);
    CssImageCombineTest::SetUp();
  }
};

TEST_F(CssImageCombineCanvasLimitTest, NoSpriteWhenCanvasExceedsLimit) {
  constexpr char kBefore[] =
      "<head><style>"
      "#div1 { background-image:url('Cuppa.png');width:10px;height:10px}"
      "#div2 { background-image:url('BikeCrashIcn.png');width:10px;height:10px}"
      "#div3 { background-image:url('IronChef2.gif');width:10px;height:10px}"
      "</style></head>";
  constexpr char kAfter[] =
      "<head><style>"
      "#div1{background-image:url(Cuppa.png);width:10px;height:10px}"
      "#div2{background-image:url(BikeCrashIcn.png);width:10px;height:10px}"
      "#div3{background-image:url(IronChef2.gif);width:10px;height:10px}"
      "</style></head>";
  ValidateExpected("sprite_canvas_limit", kBefore, kAfter);
}

TEST_F(CssImageCombineTest, NoCrashUnknownType) {
  // Make sure we don't crash trying to sprite an image with an unknown mimetype
  ResponseHeaders response_headers;
  SetDefaultLongCacheHeaders(&kContentTypePng, &response_headers);
  response_headers.Replace(HttpAttributes::kContentType, "image/x-bewq");
  response_headers.ComputeCaching();
  SetFetchResponse(StrCat(kTestDomain, "bar.bewq"), response_headers,
                   "unused payload");
  SetResponseWithDefaultHeaders("foo.png", kContentTypePng, "unused payload",
                                100);

  const GoogleString before =
      "<head><style>"
      "#div1 { background-image:url('bar.bewq');"
      "width:10px;height:10px}"
      "#div2 { background:transparent url('foo.png');width:10px;height:10px}"
      "</style></head>";

  ParseUrl(kTestDomain, before);
}

TEST_F(CssImageCombineTest, NoCrashZeroDimensionImage) {
  // Regression test: a crafted PNG whose IHDR declares zero width and height
  // must not crash the spriter.  FindPngSize reads the dimensions straight
  // from the header bytes without validating them, so such an image used to
  // reach the sprite canvas as a 0x0 blank image, which cannot be generated
  // (BlankImageWithOptions returns nullptr), and the null canvas image was
  // dereferenced in Canvas::DrawImage.
  const GoogleString kZeroPng(
      "\x89PNG\r\n\x1a\n"  // 8-byte signature
      "\0\0\0\x0d"         // IHDR chunk length (13)
      "IHDR"
      "\0\0\0\0"           // width = 0
      "\0\0\0\0",          // height = 0
      24);
  SetResponseWithDefaultHeaders("zero1.png", kContentTypePng, kZeroPng, 100);
  SetResponseWithDefaultHeaders("zero2.png", kContentTypePng, kZeroPng, 100);

  const GoogleString before =
      "<head><style>"
      "#div1 { background-image:url('zero1.png');width:0px;height:0px}"
      "#div2 { background-image:url('zero2.png');width:0px;height:0px}"
      "</style></head>";

  // Spriting must fail gracefully, leaving the originals untouched (the CSS
  // parser normalizes quoting, whitespace and 0px units on serialization, so
  // pin the exact serialized form).  Before the fix this crashed the test
  // binary (SIGSEGV in Canvas::DrawImage).
  const GoogleString after =
      "<head><style>"
      "#div1{background-image:url(zero1.png);width:0;height:0}"
      "#div2{background-image:url(zero2.png);width:0;height:0}"
      "</style></head>";
  ValidateExpected("zero_dimension_sprite", before, after);
}

// A sprite is a still image.
TEST_F(CssImageCombineTest, NoSpriteWithAnimatedPng) {
  GoogleString png;
  ASSERT_TRUE(LoadFile(kBikePngFile, &png));
  SetResponseWithDefaultHeaders(
      kBikePngFile, kContentTypePng,
      pagespeed::image_compression::MakeAnimatedPng(png), 100);
  TestSpriting("0 0", "0 -70px", false);
}

TEST_F(CssImageCombineTest, SpritesImagesExternal) {
  SetupWaitFetcher();

  const GoogleString beforeCss = StrCat(
      " "  // extra whitespace allows rewrite
      "#div1{background-image:url(",
      kCuppaPngFile,
      ");"
      "width:10px;height:10px}"
      "#div2{background:transparent url(",
      kBikePngFile, ");width:10px;height:10px}");
  GoogleString cssUrl(kTestDomain);
  cssUrl += "style.css";
  // At first try, not even the CSS gets loaded, so nothing gets
  // changed at all.
  ValidateRewriteExternalCss("wip", beforeCss, beforeCss,
                             kExpectNoChange | kNoClearFetcher);

  // Allow the images to load
  CallFetcherCallbacks();

  // On the second run, we get spriting.
  const GoogleString sprite =
      Encode("", "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  const GoogleString spriteCss =
      StrCat("#div1{background-image:url(", sprite,
             ");"
             "width:10px;height:10px;"
             "background-position:0 0}"
             "#div2{background:transparent url(",
             sprite, ");width:10px;height:10px;background-position:0 -70px}");
  // kNoStatCheck because ImageCombineFilter uses different stats.
  ValidateRewriteExternalCss("wip", beforeCss, spriteCss,
                             kExpectSuccess | kNoClearFetcher | kNoStatCheck);
}

TEST_F(CssImageCombineTest, SpritesOkAfter404) {
  // Make sure the handling of a 404 is correct, and doesn't interrupt spriting
  // (nor check fail, as it used to before).
  AddFileToMockFetcher(StrCat(kTestDomain, "bike2.png"), kBikePngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher(StrCat(kTestDomain, "bike3.png"), kBikePngFile,
                       kContentTypePng, 100);
  SetFetchResponse404("404.png");

  const char kHtmlTemplate[] =
      "<head><style>"
      "#div1{background:url(%s);width:10px;height:10px}"
      "#div2{background:url(%s);width:10px;height:10px}"
      "#div3{background:url(%s);width:10px;height:10px}"
      "#div4{background:url(%s);width:10px;height:10px}"
      "#div5{background:url(%s);width:10px;height:10px}"
      "</style></head>";

  GoogleString html =
      absl::StrFormat(kHtmlTemplate, kBikePngFile, kCuppaPngFile, "404.png",
                      "bike2.png", "bike3.png");
  Parse("sprite_with_404", html);  // Parse
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(Encode(
                "", "is", "0",
                MultiUrl(kBikePngFile, kCuppaPngFile, "bike2.png", "bike3.png"),
                "png")));
}

TEST_F(CssImageCombineTest, SpritesMultiSite) {
  // Make sure we do something sensible when we're forced to split into multiple
  // partitions due to different host names -- at lest when it doesn't require
  // us to keep track of multiple partitions intelligently.
  const char kAltDomain[] = "http://images.example.com/";
  AddDomain(kAltDomain);

  AddFileToMockFetcher(StrCat(kAltDomain, kBikePngFile), kBikePngFile,
                       kContentTypePng, 100);
  AddFileToMockFetcher(StrCat(kAltDomain, kCuppaPngFile), kCuppaPngFile,
                       kContentTypePng, 100);

  const char kHtmlTemplate[] =
      "<head><style>"
      "#div1{background:url(%s);width:10px;height:10px%s}"
      "#div2{background:url(%s);width:10px;height:10px%s}"
      "#div3{background:url(%s);width:10px;height:10px%s}"
      "#div4{background:url(%s);width:10px;height:10px%s}"
      "</style></head>";

  GoogleString test_bike = StrCat(kTestDomain, kBikePngFile);
  GoogleString alt_bike = StrCat(kAltDomain, kBikePngFile);
  GoogleString test_cup = StrCat(kTestDomain, kCuppaPngFile);
  GoogleString alt_cup = StrCat(kAltDomain, kCuppaPngFile);
  GoogleString test_sprite = Encode(
      kTestDomain, "is", "0", MultiUrl(kBikePngFile, kCuppaPngFile), "png");
  GoogleString alt_sprite = Encode(
      kAltDomain, "is", "0", MultiUrl(kBikePngFile, kCuppaPngFile), "png");

  GoogleString before =
      absl::StrFormat(kHtmlTemplate, test_bike.c_str(), "", alt_bike.c_str(),
                      "", test_cup.c_str(), "", alt_cup.c_str(), "");

  GoogleString after = absl::StrFormat(
      kHtmlTemplate, test_sprite.c_str(), ";background-position:0 0",
      alt_sprite.c_str(), ";background-position:0 0", test_sprite.c_str(),
      ";background-position:0 -100px", alt_sprite.c_str(),
      ";background-position:0 -100px");
  ValidateExpected("multi_site", before, after);

  // For this test, a partition should get created for the alt_bike image,
  // but it should end up getting canceled and deleted since the partition
  // will have only one image in it.
  before =
      absl::StrFormat(kHtmlTemplate, alt_bike.c_str(), "", test_bike.c_str(),
                      "", test_cup.c_str(), "", test_bike.c_str(), "");
  after = absl::StrFormat(kHtmlTemplate, alt_bike.c_str(), "",
                          test_sprite.c_str(), ";background-position:0 0",
                          test_sprite.c_str(), ";background-position:0 -100px",
                          test_sprite.c_str(), ";background-position:0 0");
  ValidateExpected("multi_site_one_sprite", before, after);
}

// TODO(nforman): Add a testcase that synthesizes a spriting situation where
// the total size of the constructed segment (not including the domain or
// .pagespeed.* parts) is larger than RewriteOptions::kDefaultMaxUrlSegmentSize
// (1024).
TEST_F(CssImageCombineTest, ServeFiles) {
  GoogleString sprite_str = Encode(
      kTestDomain, "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  GoogleString output;
  EXPECT_TRUE(FetchResourceUrl(sprite_str, &output));
  ServeResourceFromManyContexts(sprite_str, output);
}

// The width and height a PNG declares in its header; false if it is not one.
bool PngDimensions(const GoogleString& png, int* width, int* height) {
  static const char kSignature[] = "\x89PNG\r\n\x1a\n";
  if (png.size() < 24 || png.compare(0, 8, kSignature, 8) != 0) {
    return false;
  }
  auto be32 = [&png](size_t pos) {
    return (static_cast<int>(static_cast<uint8_t>(png[pos])) << 24) |
           (static_cast<int>(static_cast<uint8_t>(png[pos + 1])) << 16) |
           (static_cast<int>(static_cast<uint8_t>(png[pos + 2])) << 8) |
           static_cast<int>(static_cast<uint8_t>(png[pos + 3]));
  };
  *width = be32(16);
  *height = be32(20);
  return true;
}

// Issue #818: once the cache no longer holds a sprite, an image the server
// cannot fetch at that moment must not turn the sprite URL into a 404. The
// size of the missing image is not known, so no shorter strip can keep the
// positions the page's CSS uses (and under the default background-repeat a
// cut-off strip would tile and show the wrong image). A transparent image is
// served instead: nothing is drawn, with a short private lifetime, and the
// full sprite comes back once the image does.
void ExpectBlankPrivate(const GoogleString& body, const ResponseHeaders& h) {
  EXPECT_EQ(HttpStatus::kOK, h.status_code());
  int width = 0, height = 0;
  ASSERT_TRUE(PngDimensions(body, &width, &height));
  EXPECT_EQ(1, width);
  EXPECT_EQ(1, height);
  EXPECT_FALSE(h.IsProxyCacheable());
  EXPECT_TRUE(h.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_FALSE(h.HasValue(HttpAttributes::kCacheControl, "immutable"));
}

TEST_F(CssImageCombineTest, FetchAfterCacheLossWithUnavailableLastInput) {
  const GoogleString sprite_url = Encode(
      kTestDomain, "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &full));
  int width = 0, height = 0;
  ASSERT_TRUE(PngDimensions(full, &width, &height));
  EXPECT_EQ(100, width);   // BikeCrashIcn.png
  EXPECT_EQ(170, height);  // Cuppa.png (70) above BikeCrashIcn.png (100)

  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kBikePngFile));
  GoogleString partial;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &partial, &headers));
  ExpectBlankPrivate(partial, headers);

  // The blank answer was not stored: with the input back, the full sprite.
  lru_cache()->Clear();
  AddFileToMockFetcher(StrCat(kTestDomain, kBikePngFile), kBikePngFile,
                       kContentTypePng, 100);
  GoogleString again;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &again));
  EXPECT_EQ(full, again);
}

TEST_F(CssImageCombineTest, FetchAfterCacheLossWithUnavailableFirstInput) {
  const GoogleString sprite_url = Encode(
      kTestDomain, "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &full));

  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kCuppaPngFile));
  GoogleString partial;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &partial, &headers));
  ExpectBlankPrivate(partial, headers);
}

TEST_F(CssImageCombineTest, FetchAfterCacheLossWithUnavailableMiddleInput) {
  AddFileToMockFetcher(StrCat(kTestDomain, "bike2.png"), kBikePngFile,
                       kContentTypePng, 100);
  const GoogleString sprite_url =
      Encode(kTestDomain, "is", "0",
             MultiUrl(kCuppaPngFile, kBikePngFile, "bike2.png"), "png");
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &full));
  int width = 0, height = 0;
  ASSERT_TRUE(PngDimensions(full, &width, &height));
  EXPECT_EQ(270, height);

  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kBikePngFile));
  GoogleString partial;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &partial, &headers));
  ExpectBlankPrivate(partial, headers);
}

// A sprite none of whose images can be fetched is still a 404: nothing
// vouches for the URL, so it is not answered as a valid sprite.
TEST_F(CssImageCombineTest, FetchWithNoAvailableInputFails) {
  const GoogleString sprite_url = Encode(
      kTestDomain, "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(sprite_url, &full));
  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kCuppaPngFile));
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kBikePngFile));
  GoogleString content;
  ResponseHeaders headers;
  EXPECT_FALSE(FetchResourceUrl(sprite_url, &content, &headers));
  EXPECT_EQ(HttpStatus::kNotFound, headers.status_code());
}

// An image that is gone for good stops being sprited once what the server
// knows about it expires: pages rewritten after that no longer reference the
// old sprite URL. Until then (the input's cache lifetime, counted from when
// the server last fetched it) pages keep referencing it, and a fetch of it
// after cache loss is answered by the fallback above.
TEST_F(CssImageCombineTest, GoneInputStopsBeingSpritedAfterItsTtl) {
  const int64 kTtlSec = 100;
  AddFileToMockFetcher(StrCat(kTestDomain, "gone.png"), kBikePngFile,
                       kContentTypePng, kTtlSec);
  constexpr char kHtmlTemplate2Divs[] =
      "<head><style>"
      "#div1{background:url(%s);width:10px;height:10px}"
      "#div2{background:url(%s);width:10px;height:10px}"
      "</style></head>";
  const GoogleString html =
      absl::StrFormat(kHtmlTemplate2Divs, kCuppaPngFile, "gone.png");
  const GoogleString old_sprite =
      Encode("", "is", "0", MultiUrl(kCuppaPngFile, "gone.png"), "png");
  Parse("sprite_before_gone", html);
  ASSERT_NE(GoogleString::npos, output_buffer_.find(old_sprite));

  SetFetchResponse404("gone.png");
  int64 gone_after_sec = -1;
  for (int64 t = 10; t <= 3 * kTtlSec; t += 10) {
    AdvanceTimeMs(10 * Timer::kSecondMs);
    Parse("sprite_after_gone", html);
    if (output_buffer_.find(old_sprite) == GoogleString::npos) {
      gone_after_sec = t;
      break;
    }
  }
  fprintf(stderr,
          "issue-818 sprite: old sprite URL emitted until %d s "
          "(input TTL %d s)\n",
          static_cast<int>(gone_after_sec), static_cast<int>(kTtlSec));
  ASSERT_LT(0, gone_after_sec) << "old sprite URL still emitted";
  EXPECT_LE(gone_after_sec, kTtlSec + 10);
}

// Tells the test it is running, then keeps its worker busy until released,
// so that whatever is added to that worker after it stays queued.
class HoldWorkerFunction : public Function {
 public:
  HoldWorkerFunction(WorkerTestBase::SyncPoint* running,
                     WorkerTestBase::SyncPoint* release)
      : running_(running), release_(release) {}

 protected:
  void Run() override {
    running_->Notify();
    release_->Wait();
  }

 private:
  WorkerTestBase::SyncPoint* running_;
  WorkerTestBase::SyncPoint* release_;
};

// A queued placeholder that reports when the queue cancels it.
class ReportCancelFunction : public Function {
 public:
  ReportCancelFunction(std::atomic<bool>* cancelled,
                       WorkerTestBase::SyncPoint* event)
      : cancelled_(cancelled), event_(event) {}

 protected:
  void Run() override {}
  void Cancel() override {
    cancelled_->store(true);
    event_->Notify();
  }

 private:
  std::atomic<bool>* cancelled_;
  WorkerTestBase::SyncPoint* event_;
};

// A fetch that reports its completion on two sync points.
class ReportDoneFetch : public StringAsyncFetch {
 public:
  ReportDoneFetch(const RequestContextPtr& context, GoogleString* buffer,
                  std::atomic<bool>* done, WorkerTestBase::SyncPoint* event,
                  WorkerTestBase::SyncPoint* done_event)
      : StringAsyncFetch(context, buffer),
        done_(done),
        event_(event),
        done_event_(done_event) {}

 protected:
  void HandleDone(bool success) override {
    StringAsyncFetch::HandleDone(success);
    done_->store(true);
    event_->Notify();
    done_event_->Notify();
  }

 private:
  std::atomic<bool>* done_;
  WorkerTestBase::SyncPoint* event_;
  WorkerTestBase::SyncPoint* done_event_;
};

// Holds the driver's low-priority worker with one placeholder queued behind
// it, and the queue bounded at one entry: the next task added to that worker
// cancels the placeholder.
class CssImageCombineFetchQueueTest : public CssImageCombineTest {
 protected:
  void SetUp() override {
    CssImageCombineTest::SetUp();
    ThreadSystem* threads = server_context()->thread_system();
    running_ = std::make_unique<WorkerTestBase::SyncPoint>(threads);
    release_ = std::make_unique<WorkerTestBase::SyncPoint>(threads);
    event_ = std::make_unique<WorkerTestBase::SyncPoint>(threads);
    fetch_done_event_ = std::make_unique<WorkerTestBase::SyncPoint>(threads);
  }

  GoogleString SpriteUrl() {
    return Encode(kTestDomain, "is", "0",
                  MultiUrl(kCuppaPngFile, kBikePngFile), "png");
  }

  void HoldLowPriorityWorker() {
    low_priority_ = rewrite_driver()->low_priority_rewrite_worker();
    low_priority_->Add(new HoldWorkerFunction(running_.get(), release_.get()));
    running_->Wait();
    low_priority_->Add(
        new ReportCancelFunction(&placeholder_cancelled_, event_.get()));
    low_priority_->set_max_queue_size(1);
  }

  void ReleaseLowPriorityWorker() {
    low_priority_->set_max_queue_size(0);  // Unbounded again.
    release_->Notify();
    rewrite_driver()->WaitForShutDown();
    ClearRewriteDriver();
  }

  QueuedWorkerPool::Sequence* low_priority_ = nullptr;
  std::unique_ptr<WorkerTestBase::SyncPoint> running_;
  std::unique_ptr<WorkerTestBase::SyncPoint> release_;
  std::unique_ptr<WorkerTestBase::SyncPoint> event_;
  std::unique_ptr<WorkerTestBase::SyncPoint> fetch_done_event_;
  std::atomic<bool> placeholder_cancelled_{false};
  std::atomic<bool> fetch_done_{false};
};

// The fetch of a sprite URL decodes and combines its images on the
// low-priority rewrite queue, as the HTML path does, not on the thread that
// serves the fetch: while that queue is held, the fetch cannot finish.
TEST_F(CssImageCombineFetchQueueTest, FetchSpriteRunsOnLowPriorityQueue) {
  HoldLowPriorityWorker();
  GoogleString content;
  ReportDoneFetch fetch(request_context(), &content, &fetch_done_, event_.get(),
                        fetch_done_event_.get());
  SetDriverRequestHeaders();
  rewrite_driver()->FetchResource(SpriteUrl(), &fetch);

  // Whichever comes first: the combine work queues behind the held worker
  // (cancelling the placeholder), or the fetch completes without it.
  event_->Wait();
  EXPECT_TRUE(placeholder_cancelled_.load());
  EXPECT_FALSE(fetch_done_.load());

  ReleaseLowPriorityWorker();
  fetch_done_event_->Wait();
  EXPECT_TRUE(fetch.success());
  EXPECT_EQ(HttpStatus::kOK, fetch.response_headers()->status_code());
  EXPECT_FALSE(content.empty());
}

// When the low-priority queue cancels the combine task (load shedding), the
// fetch fails with the normal failure response and serves no sprite, and the
// failure is not remembered.
TEST_F(CssImageCombineFetchQueueTest, FetchSpriteFailsWhenCombineCancelled) {
  HoldLowPriorityWorker();
  GoogleString content;
  ReportDoneFetch fetch(request_context(), &content, &fetch_done_, event_.get(),
                        fetch_done_event_.get());
  SetDriverRequestHeaders();
  rewrite_driver()->FetchResource(SpriteUrl(), &fetch);

  event_->Wait();
  if (!placeholder_cancelled_.load()) {
    ADD_FAILURE() << "the fetch did not queue its work on the low-priority "
                     "queue";
    ReleaseLowPriorityWorker();
    return;
  }
  // The combine task is the one queued entry now; one more cancels it.
  std::atomic<bool> second_placeholder_cancelled(false);
  WorkerTestBase::SyncPoint unused(server_context()->thread_system());
  low_priority_->Add(
      new ReportCancelFunction(&second_placeholder_cancelled, &unused));

  // The fetch completes while the worker is still held.
  fetch_done_event_->Wait();
  EXPECT_FALSE(second_placeholder_cancelled.load());
  EXPECT_FALSE(fetch.success());
  EXPECT_EQ(HttpStatus::kNotFound, fetch.response_headers()->status_code());
  EXPECT_TRUE(content.empty());
  ReleaseLowPriorityWorker();

  GoogleString again;
  EXPECT_TRUE(FetchResourceUrl(SpriteUrl(), &again));
  EXPECT_FALSE(again.empty());
}

// When the low-priority queue is shut down and rejects the combine task, the
// fetch fails with the normal failure response.
TEST_F(CssImageCombineTest, FetchSpriteFailsWhenLowPriorityQueueShutDown) {
  server_context()->low_priority_rewrite_workers()->ShutDown();
  GoogleString content;
  ResponseHeaders response;
  EXPECT_FALSE(FetchResourceUrl(
      Encode(kTestDomain, "is", "0", MultiUrl(kCuppaPngFile, kBikePngFile),
             "png"),
      &content, &response));
  EXPECT_EQ(HttpStatus::kNotFound, response.status_code());
  EXPECT_TRUE(content.empty());
}

// FYI: Takes ~10000 ms to run under Valgrind.
TEST_F(CssImageCombineTest, CombineManyFiles) {
  // Prepare an HTML fragment with too many image files to combine,
  // exceeding the char limit.
  const int kNumImages = 100;
  const int kImagesInCombination = 47;
  GoogleString html = "<head><style>";
  for (int i = 0; i < kNumImages; ++i) {
    GoogleString url =
        absl::StrFormat("%s%02d%s", kTestDomain, i, kBikePngFile);
    AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
    html.append(
        absl::StrFormat("#div%d{background:url(%s) 0 0;width:10px;height:10px}",
                        i, url.c_str()));
  }
  html.append("</style></head>");

  // We expect 3 combinations: 0-46, 47-93, 94-99
  StringVector combinations;
  int image_index = 0;
  while (image_index < kNumImages) {
    StringVector combo;
    int end_index = std::min(image_index + kImagesInCombination, kNumImages);
    while (image_index < end_index) {
      // fmt::sprintf wants '%02d%s' instead of '%.02d%s'
      combo.push_back(absl::StrFormat("%02d%s", image_index, kBikePngFile));
      ++image_index;
    }
    // Original URL is absolute, so rewritten one is as well.
    combinations.push_back(Encode(kTestDomain, "is", "0", combo, "png"));
  }

  image_index = 0;
  int combo_index = 0;
  GoogleString result = "<head><style>";
  while (image_index < kNumImages) {
    int offset = (image_index - (combo_index * kImagesInCombination)) * -100;
    GoogleString offset_str;
    if (offset == 0) {
      // Minification artifact.
      offset_str = "0";
    } else {
      offset_str = absl::StrFormat("%dpx", offset);
    }

    result.append(absl::StrFormat(
        "#div%d{background:url(%s) 0 %s;width:10px;height:10px}", image_index,
        combinations[combo_index].c_str(), offset_str.c_str()));
    ++image_index;
    if (image_index % kImagesInCombination == 0) {
      ++combo_index;
    }
  }
  result.append("</style></head>");

  ValidateExpected("manymanyimages", html, result);
}

// Once a sprite is full, later images are not offered to it again: each
// full sprite refuses one image, however many images follow it.
TEST_F(CssImageCombineTest, FullSpriteIsNotOfferedLaterImages) {
  // Same layout as CombineManyFiles: 100 images fill two sprites of 47 and
  // leave 6 for a third.
  const int kNumImages = 100;
  GoogleString html = "<head><style>";
  for (int i = 0; i < kNumImages; ++i) {
    GoogleString url =
        absl::StrFormat("%s%02d%s", kTestDomain, i, kBikePngFile);
    AddFileToMockFetcher(url, kBikePngFile, kContentTypePng, 100);
    html.append(absl::StrFormat(
        "#d%d{background:url(%s) 0 0;width:10px;height:10px}", i, url.c_str()));
  }
  html.append("</style></head>");

  // The test factory gives drivers a MockMessageHandler.
  MockMessageHandler* handler =
      static_cast<MockMessageHandler*>(rewrite_driver()->message_handler());
  handler->AddPatternToSkipPrinting("*combined url too long*");
  const int refused_before = handler->SkippedMessagesOfType(kInfo);
  Parse("full_sprites", html);
  GoogleString output = output_buffer_;

  // Three sprites were written.
  StringSet sprites;
  for (size_t pos = output.find(".pagespeed.is."); pos != GoogleString::npos;
       pos = output.find(".pagespeed.is.", pos + 1)) {
    size_t start = output.rfind("url(", pos);
    ASSERT_NE(GoogleString::npos, start);
    sprites.insert(output.substr(start, pos - start));
  }
  EXPECT_EQ(3, sprites.size());

  // The first two sprites refused one image each; the third had room.
  EXPECT_EQ(2, handler->SkippedMessagesOfType(kInfo) - refused_before);
}

TEST_F(CssImageCombineTest, SpritesBrokenUp) {
  // Make sure we include all spritable images, even if there are
  // un-spritable images in between.
  GoogleString before, after;

  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kPuzzleJpgFile,
                           "0", "10px", kCuppaPngFile, "0");

  const GoogleString sprite_string =
      Encode("", "is", "0", MultiUrl(kBikePngFile, kCuppaPngFile), "png");
  const char* sprite = sprite_string.c_str();

  after = absl::StrFormat(kHtmlTemplate3Divs, sprite, kPuzzleJpgFile, "0",
                          "10px", sprite, "-100px");
  ValidateExpected("sprite_broken_up", before, after);
}

TEST_F(CssImageCombineTest, SpritesGifsWithPngs) {
  // Make sure we include all spritable images, even if there are
  // un-spritable images in between.
  GoogleString before, after;

  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kChefGifFile, "0",
                           "10px", kCuppaPngFile, "0");

  const GoogleString sprite_string =
      Encode("", "is", "0", MultiUrl(kBikePngFile, kChefGifFile, kCuppaPngFile),
             "png");
  const char* sprite = sprite_string.c_str();

  // The BikePng is 100px tall, the ChefGif is 256px tall, so we
  // expect the Chef to be offset by -100, and the CuppaPng to be
  // offset by -356.
  after = absl::StrFormat(kHtmlTemplate3Divs, sprite, sprite, "-100px", "10px",
                          sprite, "-356px");
  ValidateExpected("sprite_with_gif", before, after);
}

TEST_F(CssImageCombineTest, SpriteWrongMime) {
  // Make sure that a server messing up the content-type doesn't prevent
  // spriting.
  GoogleString wrong_bike = StrCat(kTestDomain, "w", kBikePngFile);
  GoogleString wrong_cuppa = StrCat(kTestDomain, "w", kCuppaPngFile);

  AddFileToMockFetcher(wrong_bike, kBikePngFile, kContentTypeJpeg, 100);
  AddFileToMockFetcher(wrong_cuppa, kCuppaPngFile, kContentTypeJpeg, 100);

  GoogleString rel_sprite =
      Encode("", "is", "0",
             MultiUrl(StrCat("w", kBikePngFile), StrCat("w", kCuppaPngFile),
                      kCuppaPngFile),
             "png");
  GoogleString abs_sprite = StrCat(kTestDomain, rel_sprite);

  GoogleString before, after;
  before =
      absl::StrFormat(kHtmlTemplate3Divs, wrong_bike.c_str(),
                      wrong_cuppa.c_str(), "0", "10px", kCuppaPngFile, "0");

  // The BikePng is 100px tall, the cuppa is 70px tall, so we
  // expect the cuppa to be offset by -100, and the right-path cuppa to be
  // offset by -170.
  //
  // First 2 original URLs were absolute, so rewritten ones are as well.
  // Last was relative, so it is preserved as relative.
  after = absl::StrFormat(kHtmlTemplate3Divs, abs_sprite.c_str(),
                          abs_sprite.c_str(), "-100px", "10px",
                          rel_sprite.c_str(), "-170px");
  ValidateExpected("wrong_mime", before, after);
}

class CssImageMultiFilterTest : public CssImageCombineTest {
  // Users must call CssImageCombineTest::SetUp().
  void SetUp() override {}
};

TEST_F(CssImageMultiFilterTest, SpritesAndNonSprites) {
  // We setup the options before the upcall so that the
  // CSS filter is created aware of these.
  options()->EnableFilter(RewriteOptions::kExtendCacheImages);
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssImageCombineTest::SetUp();

  GoogleString before, after, encoded, cuppa_encoded, sprite;
  // With the same image present 3 times, there should be no sprite.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "10px", kBikePngFile, "0");
  encoded = Encode("", "ce", "0", kBikePngFile, "png");
  after = absl::StrFormat(kHtmlTemplate3Divs, encoded.c_str(), encoded.c_str(),
                          "0", "10px", encoded.c_str(), "0");
  ValidateExpected("no_sprite_3_bikes", before, after);

  // With 2 of the same and 1 different, there should be a sprite without
  // duplication.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "10px", kCuppaPngFile, "0");
  sprite = Encode("", "is", "0", MultiUrl(kBikePngFile, kCuppaPngFile), "png")
               .c_str();
  after = absl::StrFormat(kHtmlTemplate3Divs, sprite.c_str(), sprite.c_str(),
                          "0", "10px", sprite.c_str(), "-100px");
  ValidateExpected("sprite_2_bikes_1_cuppa", before, after);

  // If the second occurrence of the image is unspriteable (e.g. if the div is
  // larger than the image), we shouldn't sprite any of them.
  before = absl::StrFormat(kHtmlTemplate3Divs, kBikePngFile, kBikePngFile, "0",
                           "999px", kCuppaPngFile, "0");
  cuppa_encoded = Encode("", "ce", "0", kCuppaPngFile, "png");
  after = absl::StrFormat(kHtmlTemplate3Divs, encoded.c_str(), encoded.c_str(),
                          "0", "999px", cuppa_encoded.c_str(), "0");
  ValidateExpected("sprite_none_dimmensions", before, after);
}

// A test in which base URL inside CSS is different than inside HTML.
// Specifically CSS base URL is inside subdir/.
// This might also be the only test for external stylesheets.
TEST_F(CssImageCombineTest, CssDifferentBase) {
  // Set up resources.
  AddFileToMockFetcher("subdir/Cuppa.png", kCuppaPngFile, kContentTypePng, 100);
  AddFileToMockFetcher("subdir/BikeCrashIcn.png", kBikePngFile, kContentTypePng,
                       100);
  GoogleString css_before =
      ".a {background: 0 0 url(Cuppa.png) no-repeat;"
      " width:10px; height:10px}"
      ".b {background: 0 0 url(BikeCrashIcn.png) no-repeat;"
      " width:10px; height:10px}";
  SetResponseWithDefaultHeaders("subdir/foo.css", kContentTypeCss, css_before,
                                100);

  GoogleString expected_css_after =
      ".a{background:0 0"
      " url(Cuppa.png+BikeCrashIcn.png.pagespeed.is.0.png)"
      " no-repeat;width:10px;height:10px}"
      ".b{background:0 -70px"
      " url(Cuppa.png+BikeCrashIcn.png.pagespeed.is.0.png)"
      " no-repeat;width:10px;height:10px}";

  GoogleString rewritten_url = Encode("subdir/", "cf", "0", "foo.css", "css");
  ValidateExpected("diff_base", CssLinkHref("subdir/foo.css"),
                   CssLinkHref(rewritten_url));

  GoogleString actual_css_after;
  ASSERT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, rewritten_url), &actual_css_after));
  EXPECT_EQ(expected_css_after, actual_css_after);
}

TEST_F(CssImageMultiFilterTest, WithFlattening) {
  // We setup the options before the upcall so that the
  // CSS filter is created aware of these.
  options()->EnableFilter(RewriteOptions::kFlattenCssImports);
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssImageCombineTest::SetUp();

  AddFileToMockFetcher("dir/Cuppa.png", kCuppaPngFile, kContentTypePng, 100);
  AddFileToMockFetcher("dir/BikeCrashIcn.png", kBikePngFile, kContentTypePng,
                       100);

  const char kLeafCss[] =
      ".a {background: 0 0 url(Cuppa.png) no-repeat;"
      " width:10px; height:10px}"
      ".b {background: 0 0 url(BikeCrashIcn.png) no-repeat;"
      " width:10px; height:10px}";
  SetResponseWithDefaultHeaders("dir/a.css", kContentTypeCss, kLeafCss, 100);

  const char kBeforeHtml[] = "<style>@import url(dir/a.css);</style>";
  // Note: This is flattened and combined.
  // TODO(sligocki): Perhaps http://test.com/dir/Cuppa.png should be relative
  // given that the original URL in the original stylesheet was relative.
  const char kAfterHtml[] =
      "<style>"
      ".a{background:0 0"
      " url(http://test.com/dir/Cuppa.png+BikeCrashIcn.png.pagespeed.is.0.png)"
      " no-repeat;width:10px;height:10px}"
      ".b{background:0 -70px"
      " url(http://test.com/dir/Cuppa.png+BikeCrashIcn.png.pagespeed.is.0.png)"
      " no-repeat;width:10px;height:10px}"
      "</style>";

  ValidateExpected("with_flattening", kBeforeHtml, kAfterHtml);
}

TEST_F(CssImageMultiFilterTest, NoCombineAcrossFlattening) {
  // We setup the options before the upcall so that the
  // CSS filter is created aware of these.
  options()->EnableFilter(RewriteOptions::kFlattenCssImports);
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  CssImageCombineTest::SetUp();

  AddFileToMockFetcher("dir/Cuppa.png", kCuppaPngFile, kContentTypePng, 100);

  const char kLeafCss[] =
      ".a {background: 0 0 url(Cuppa.png) no-repeat;"
      " width:10px; height:10px}";
  SetResponseWithDefaultHeaders("dir/a.css", kContentTypeCss, kLeafCss, 100);

  const char kBeforeHtml[] =
      "<style>\n"
      "@import url(dir/a.css);\n"
      ".b {background: 0 0 url(BikeCrashIcn.png) no-repeat;"
      " width:10px; height:10px}\n"
      "</style>";
  // TODO(sligocki): Any reason not to combine images across flattening
  // boundaries? Currently we don't seem to.
  // TODO(sligocki): Perhaps http://test.com/dir/Cuppa.png should be relative
  // given that the original URL in the original stylesheet was relative.
  const char kAfterHtml[] =
      "<style>"
      ".a{background:0 0 url(http://test.com/dir/Cuppa.png) no-repeat;"
      "width:10px;height:10px}"
      ".b{background:0 0 url(BikeCrashIcn.png) no-repeat;"
      "width:10px;height:10px}"
      "</style>";

  ValidateExpected("with_flattening", kBeforeHtml, kAfterHtml);
}

TEST_F(CssImageCombineTest, ContentTypeValidation) {
  ValidateFallbackHeaderSanitization("is");
}

}  // namespace

}  // namespace net_instaweb

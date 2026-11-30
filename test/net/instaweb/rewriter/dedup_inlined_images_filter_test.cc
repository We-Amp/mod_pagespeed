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

#include "net/instaweb/rewriter/public/dedup_inlined_images_filter.h"

#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/public/delay_images_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/wildcard.h"
#include "pagespeed/kernel/http/content_type.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

namespace {

// Filenames of resource files.
constexpr char kCuppaPngFilename[] = "Cuppa.png";
constexpr char kPuzzleJpgFilename[] = "Puzzle.jpg";

constexpr char kCuppaPngInlineData[] =
    "data:image/png;base64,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";
constexpr char kCuppaPngWildcardData[] = "data:image/png;base64*";

constexpr char kInlinedScriptFormat[] =
    "<script type=\"text/javascript\""
    " id=\"pagespeed_script_%d\" data-pagespeed-no-defer>"
    "if(window.pagespeed){if(pagespeed.dedupInlinedImages){"
    "pagespeed.dedupInlinedImages.inlineImg("
    "'pagespeed_img_0%d','pagespeed_img_0%d','pagespeed_script_%d'"
    ");}}</script>";

constexpr char kHtmlWrapperFormat[] =
    "<head>\n"
    "  <title>Dedup Inlined Images Test</title>\n"
    "%s"
    "</head>\n"
    "<body>"
    "%s"
    "</body>\n";

class DedupInlinedImagesTest : public RewriteTestBase,
                               public ::testing::WithParamInterface<bool> {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    SetFiltersAndOptions();
    rewrite_driver()->AddFilters();
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);

    AddFileToMockFetcher(StrCat(kTestDomain, kCuppaPngFilename),
                         kCuppaPngFilename, kContentTypePng, 100);
    AddFileToMockFetcher(StrCat(kTestDomain, kPuzzleJpgFilename),
                         kPuzzleJpgFilename, kContentTypeJpeg, 100);

    SetHtmlMimetype();  // Don't wrap scripts in <![CDATA[ ]]>
    StaticAssetManager* static_asset_manager =
        server_context()->static_asset_manager();
    dedup_inlined_images_js_ =
        StrCat("<script type=\"text/javascript\" data-pagespeed-no-defer>",
               static_asset_manager->GetAsset(
                   StaticAssetEnum::DEDUP_INLINED_IMAGES_JS, options()),
               DedupInlinedImagesFilter::kDiiInitializer, "</script>");
  }

  virtual void SetFiltersAndOptions() {
    options()->EnableFilter(RewriteOptions::kInlineImages);
    options()->EnableFilter(RewriteOptions::kDedupInlinedImages);
    options()->set_image_inline_max_bytes(2000);
  }

  void TestDedupImages(const StringPiece& case_id,
                       const GoogleString& head_html_in,
                       const GoogleString& head_html_out,
                       const GoogleString& body_html_in,
                       const GoogleString& body_html_out) {
    GoogleString url(
        StrCat("http://test.com/", case_id, ".html?PageSpeed=noscript"));
    GoogleString html_in(absl::StrFormat(
        kHtmlWrapperFormat, head_html_in.c_str(), body_html_in.c_str()));
    GoogleString body_out(StrCat(
        absl::StrFormat(kNoScriptRedirectFormatter, url.c_str(), url.c_str()),
        body_html_out));
    GoogleString html_out(absl::StrFormat(
        kHtmlWrapperFormat, head_html_out.c_str(), body_out.c_str()));

    Parse(case_id, html_in);
    GoogleString expected_out = doctype_string_ + AddHtmlBody(html_out);

    EXPECT_EQ(expected_out, output_buffer_) << "Test id:" << case_id;
    output_buffer_.clear();
  }

  GoogleString InsertScriptBefore(const StringPiece& snippet) const {
    return StrCat(dedup_inlined_images_js_, snippet);
  }

  GoogleString dedup_inlined_images_js_;
};

TEST_F(DedupInlinedImagesTest, Simple) {
  TestDedupImages("simple", "", "", "<div/>", "<div/>");
}

TEST_F(DedupInlinedImagesTest, InlineSingleSmallImage) {
  // Add an id to the first occurence.
  TestDedupImages(
      "inline_single_small_image", "", "",
      StrCat("<img src='", kCuppaPngFilename, "'>"),
      StrCat("<img src='", kCuppaPngInlineData, "' id=\"pagespeed_img_01\">"));
}

TEST_F(DedupInlinedImagesTest, DontInlineLargeImage) {
  TestDedupImages("dont_inline_large_image", "", "",
                  StrCat("<img src='", kPuzzleJpgFilename, "'>"),
                  StrCat("<img src='", kPuzzleJpgFilename, "'>"));
}

TEST_F(DedupInlinedImagesTest, DedupSecondSmallImage) {
  // Add an id to the first occurence and convert the second to JavaScript.
  TestDedupImages(
      "dedup_second_small_image", "", "",
      StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
             kCuppaPngFilename, "'>"),
      StrCat("<img src='", kCuppaPngInlineData, "' id=\"pagespeed_img_01\">\n",
             InsertScriptBefore(
                 StrCat("<img id=\"pagespeed_img_02\">",
                        absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3)))));
}

TEST_F(DedupInlinedImagesTest, DedupManySmallImages) {
  // Add an id to the first occurence and convert the following to JavaScript.
  GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
  TestDedupImages(
      "dedup_many_small_images", "", "",
      StrCat(image, "\n", image, "\n", image),
      StrCat("<img src='", kCuppaPngInlineData, "' id=\"pagespeed_img_01\">\n",
             InsertScriptBefore(
                 StrCat("<img id=\"pagespeed_img_02\">",
                        absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3), "\n",
                        "<img id=\"pagespeed_img_04\">",
                        absl::StrFormat(kInlinedScriptFormat, 5, 1, 4, 5)))));
}

TEST_F(DedupInlinedImagesTest, DedupSecondSmallImageWithId) {
  // Keep the id on the first occurence and convert the second to JavaScript.
  TestDedupImages(
      "dedup_second_small_image_with_id", "", "",
      StrCat("<img src='", kCuppaPngFilename, "' id='xyzzy'>\n", "<img src='",
             kCuppaPngFilename, "'>"),
      StrCat("<img src='", kCuppaPngInlineData, "' id='xyzzy'>\n",
             InsertScriptBefore("<img id=\"pagespeed_img_01\">"
                                "<script type=\"text/javascript\""
                                " id=\"pagespeed_script_2\""
                                " data-pagespeed-no-defer>"
                                "if(window.pagespeed){"
                                "if(pagespeed.dedupInlinedImages){"
                                "pagespeed.dedupInlinedImages.inlineImg("
                                "'xyzzy',"
                                "'pagespeed_img_01',"
                                "'pagespeed_script_2');}}"
                                "</script>")));
}

TEST_F(DedupInlinedImagesTest, DedupSecondSmallImageWithAttributes) {
  // Keep all the attributes.
  TestDedupImages(
      "dedup_second_small_image_with_attributes", "", "",
      StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
             kCuppaPngFilename, "' alt='xyzzy' id='plugh'>"),
      StrCat("<img src='", kCuppaPngInlineData, "' id=\"pagespeed_img_01\">\n",
             InsertScriptBefore("<img alt='xyzzy' id='plugh'>"
                                "<script type=\"text/javascript\""
                                " id=\"pagespeed_script_2\""
                                " data-pagespeed-no-defer>"
                                "if(window.pagespeed){"
                                "if(pagespeed.dedupInlinedImages){"
                                "pagespeed.dedupInlinedImages.inlineImg("
                                "'pagespeed_img_01',"
                                "'plugh',"
                                "'pagespeed_script_2');}}"
                                "</script>")));
}

TEST_F(DedupInlinedImagesTest, EscapesAuthorControlledIdInJsLiteral) {
  // Regression test for a stored-XSS vector. The second (deduplicated) image
  // carries an author/UGC-controlled id whose value is spliced into the
  // single-quoted argument of the emitted
  //   pagespeed.dedupInlinedImages.inlineImg('...','<id>','...')
  // call. If the id is not escaped, a value such as  x');alert(1);//  closes
  // the JS string literal and injects arbitrary script (breakout). Verify the
  // id is escaped in the generated inline JS so no breakout is possible.
  const char kXssId[] = "x');alert(1);//";
  GoogleString body_in =
      StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
             kCuppaPngFilename, "' id=\"", kXssId, "\">");
  GoogleString html_in =
      absl::StrFormat(kHtmlWrapperFormat, "", body_in.c_str());
  Parse("escape_author_id", html_in);
  // The unescaped breakout must NOT appear in the emitted JS. We match the
  // JS-call context specifically (payload followed by ',' -- the argument
  // separator of inlineImg('from','id','script')): the deduped <img> retains
  // its raw id attribute (id="x');alert(1);//"), where the payload survives
  // inertly, so a whole-output search for "x');alert" would match that benign
  // attribute regardless of escaping. The "','" suffix appears only in the JS
  // call, not in the double-quoted attribute.
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("x');alert(1);//','"))
      << "Unescaped author id broke out of the JS string literal:\n"
      << output_buffer_;
  // The escaped form must be present, confirming the dedup path fired and the
  // single quote was neutralized as \'.
  EXPECT_NE(GoogleString::npos, output_buffer_.find("x\\');alert"))
      << output_buffer_;
  output_buffer_.clear();
}

TEST_F(DedupInlinedImagesTest, SizeCutoffBoundary) {
  // The restoring script is about the size of the cutoff, so an inlined image
  // is deduplicated only when it is longer than kMinimumImageCutoff.
  const char kPrefix[] = "data:image/gif;base64,";
  for (unsigned int size : {DedupInlinedImagesFilter::kMinimumImageCutoff,
                            DedupInlinedImagesFilter::kMinimumImageCutoff + 1}) {
    GoogleString src(kPrefix);
    src.append(size - src.size(), 'A');
    ASSERT_EQ(size, src.size());
    GoogleString img = StrCat("<img src='", src, "'>");
    Parse(StrCat("cutoff_", IntegerToString(size)),
          StrCat("<body>", img, "\n", img, "</body>"));
    bool deduped = output_buffer_.find("pagespeed_img_01") != GoogleString::npos;
    EXPECT_EQ(size > DedupInlinedImagesFilter::kMinimumImageCutoff, deduped)
        << "size " << size;
    output_buffer_.clear();
  }
}

TEST_F(DedupInlinedImagesTest, CspForbidsInlineScript) {
  // Under a script-src policy without 'unsafe-inline' the browser would
  // block the inline restore scripts, so duplicates must not be deduped
  // (each occurrence keeps its own inlined data, and no ids are added).
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src *;\">\n";
  TestDedupImages("csp_no_inline", kCsp, kCsp,
                  StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
                         kCuppaPngFilename, "'>"),
                  StrCat("<img src='", kCuppaPngInlineData, "'>\n",
                         "<img src='", kCuppaPngInlineData, "'>"));
}

TEST_F(DedupInlinedImagesTest, CspAllowsInlineScript) {
  // With 'unsafe-inline' permitted the filter behaves as usual.
  const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-inline';\">\n";
  TestDedupImages(
      "csp_unsafe_inline", kCsp, kCsp,
      StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
             kCuppaPngFilename, "'>"),
      StrCat("<img src='", kCuppaPngInlineData, "' id=\"pagespeed_img_01\">\n",
             InsertScriptBefore(
                 StrCat("<img id=\"pagespeed_img_02\">",
                        absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3)))));
}

// An image inside a <template> is neither the source nor a duplicate: the
// restore script finds the source image by id in the main document only, and
// the helper script would be inserted inside the template. Images outside are
// still deduplicated, with the helper script outside the template.
TEST_F(DedupInlinedImagesTest, TemplateImagesNotDeduped) {
  const GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
  const GoogleString inlined = StrCat("<img src='", kCuppaPngInlineData, "'>");
  TestDedupImages(
      "template_images_not_deduped", "", "",
      StrCat("<template>", image, "</template>\n", image, "\n", image, "\n",
             "<template shadowrootmode=\"open\">", image, "</template>"),
      StrCat("<template>", inlined, "</template>\n", "<img src='",
             kCuppaPngInlineData, "' id=\"pagespeed_img_01\">\n",
             InsertScriptBefore(
                 StrCat("<img id=\"pagespeed_img_02\">",
                        absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3))),
             "\n<template shadowrootmode=\"open\">", inlined, "</template>"));
}

// The first duplicate being inside a template does not put the helper script
// there: nothing is deduplicated.
TEST_F(DedupInlinedImagesTest, FirstDuplicateInsideTemplate) {
  const GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
  const GoogleString inlined = StrCat("<img src='", kCuppaPngInlineData, "'>");
  TestDedupImages("first_duplicate_inside_template", "", "",
                  StrCat(image, "\n<template shadowrootmode=\"open\">", image,
                         image, "</template>"),
                  StrCat("<img src='", kCuppaPngInlineData,
                         "' id=\"pagespeed_img_01\">\n",
                         "<template shadowrootmode=\"open\">", inlined, inlined,
                         "</template>"));
}

// The template check holds across a flush between the <template> start and
// its image.
TEST_F(DedupInlinedImagesTest, TemplateImagesNotDedupedAcrossFlush) {
  const GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
  SetDriverRequestHeaders();
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "template_flush.html"));
  rewrite_driver()->ParseText("<body><template shadowrootmode=\"open\">");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      StrCat(image, "</template>", image, image, "</body>"));
  rewrite_driver()->FinishParse();
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(StrCat(
                "<template shadowrootmode=\"open\"><img src='",
                kCuppaPngInlineData, "'></template>", "<img src='",
                kCuppaPngInlineData, "' id=\"pagespeed_img_01\">",
                InsertScriptBefore(
                    StrCat("<img id=\"pagespeed_img_02\">",
                           absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3))),
                "</body>")))
      << output_buffer_;
}

TEST_F(DedupInlinedImagesTest, DisabledForOldBlackberry) {
  // This UA doesn't support LazyloadImages so nor does it support deduping.
  SetCurrentUserAgent(UserAgentMatcherTestBase::kBlackBerryOS5UserAgent);
  GoogleString case_id("disabled_for_old_blackberry");
  GoogleString repeated_inlined_image =
      StrCat("<img src='", kCuppaPngFilename, "'>\n", "<img src='",
             kCuppaPngFilename, "'>");
  GoogleString html_in_out(
      absl::StrFormat(kHtmlWrapperFormat, "", repeated_inlined_image.c_str()));
  Parse(case_id, html_in_out);
  GoogleString expected_out = doctype_string_ + AddHtmlBody(html_in_out);
  EXPECT_EQ(expected_out, output_buffer_) << "Test id:" << case_id;
  output_buffer_.clear();
}

class DedupInlinePreviewImagesTest : public DedupInlinedImagesTest {
 public:
  DedupInlinePreviewImagesTest() : DedupInlinedImagesTest() {}

  void SetFiltersAndOptions() override {
    options()->EnableFilter(RewriteOptions::kDedupInlinedImages);
    options()->EnableFilter(RewriteOptions::kDelayImages);
    options()->set_min_image_size_low_resolution_bytes(1 * 1024);
    options()->set_max_inlined_preview_images_index(-1);
  }

  GoogleString GetNoscript() const {
    return absl::StrFormat(
        kNoScriptRedirectFormatter,
        "http://test.com/dedup_inline_preview_images.html?PageSpeed=noscript",
        "http://test.com/dedup_inline_preview_images.html?PageSpeed=noscript");
  }

  GoogleString GetImageOnloadScriptBlock() const {
    return StrCat("<script data-pagespeed-no-defer type=\"text/javascript\">",
                  DelayImagesFilter::kImageOnloadJsSnippet, "</script>");
  }

  GoogleString GenerateRewrittenImageTag(const GoogleString& url,
                                         const GoogleString& low_res_src) {
    return StrCat("<img data-pagespeed-high-res-src='", url, "'", " src='",
                  low_res_src,
                  "'"
                  " onload='",
                  DelayImagesFilter::kImageOnloadCode, "'/>");
  }
};

TEST_F(DedupInlinePreviewImagesTest, DedupInlinePreviewImages) {
  GoogleString image_filename = StrCat(kTestDomain, kCuppaPngFilename);
  GoogleString input_img = StrCat("<img src='", image_filename, "'/>");
  GoogleString inlined_img = StrCat(
      "<img data-pagespeed-high-res-src='", image_filename, "' src=\"",
      kCuppaPngWildcardData, "\" onload=\"",
      DelayImagesFilter::kImageOnloadCode, "\" onerror=\"this.onerror=null;",
      DelayImagesFilter::kImageOnloadCode, "\" id=\"pagespeed_img_01\"/>");
  GoogleString scripted_img_fmt = StrCat(
      "<img data-pagespeed-high-res-src='", image_filename, "' onload=\"",
      DelayImagesFilter::kImageOnloadCode, "\" onerror=\"this.onerror=null;",
      DelayImagesFilter::kImageOnloadCode, "\" id=\"pagespeed_img_0%d\"/>");
  GoogleString scripted_img_1 =
      absl::StrFormat(*absl::ParsedFormat<'d'>::New(scripted_img_fmt), 2);
  GoogleString scripted_img_2 =
      absl::StrFormat(*absl::ParsedFormat<'d'>::New(scripted_img_fmt), 4);
  GoogleString script_1 = absl::StrFormat(kInlinedScriptFormat, 3, 1, 2, 3);
  GoogleString script_2 = absl::StrFormat(kInlinedScriptFormat, 5, 1, 4, 5);
  GoogleString input_html = StrCat(
      "<head></head>"
      "<body>",
      input_img, input_img, input_img, "</body>");
  GoogleString output_html = StrCat(
      "<head></head>"
      "<body>",
      GetNoscript(), GetImageOnloadScriptBlock(), inlined_img,
      InsertScriptBefore(
          StrCat(scripted_img_1, script_1, scripted_img_2, script_2)),
      "</body>");

  // Since the preview image has been resized use a wildcard to match it.
  Parse("dedup_inline_preview_images", input_html);
  GoogleString full_html = StrCat(doctype_string_, AddHtmlBody(output_html));
  EXPECT_TRUE(Wildcard(full_html).Match(output_buffer_)) << "Output_Html:\n"
                                                         << full_html << "\n"
                                                         << "Got:\n"
                                                         << output_buffer_;
}

// Browsers read the content of <noscript>, <noembed> and <noframes> as text
// (<noscript> when scripts run): an image there is no source for a duplicate
// elsewhere, which keeps its own data; the same image outside such an element
// is still the source for the next one.
class DedupInlinedImagesTextElementTest : public DedupInlinedImagesTest {
 protected:
  void CheckNotASource(StringPiece tag) {
    const GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
    Parse(StrCat("text_", tag),
          StrCat("<body><", tag, ">", image, "</", tag, ">", image, "</body>"));
    const GoogleString end_tag = StrCat("</", tag, ">");
    const size_t end = output_buffer_.rfind(end_tag);
    ASSERT_NE(GoogleString::npos, end) << output_buffer_;
    EXPECT_EQ(GoogleString::npos, output_buffer_.find("inlineImg("))
        << output_buffer_;
    EXPECT_EQ(GoogleString::npos,
              output_buffer_.substr(0, end).find("pagespeed_img_"))
        << output_buffer_;
    output_buffer_.clear();
  }
};

TEST_F(DedupInlinedImagesTextElementTest, Noscript) {
  CheckNotASource("noscript");
}

TEST_F(DedupInlinedImagesTextElementTest, Noembed) {
  CheckNotASource("noembed");
}

TEST_F(DedupInlinedImagesTextElementTest, Noframes) {
  CheckNotASource("noframes");
}

TEST_F(DedupInlinedImagesTextElementTest, ImageBesideTextElementIsASource) {
  const GoogleString image = StrCat("<img src='", kCuppaPngFilename, "'>");
  Parse("text_control",
        StrCat("<body><noembed>x</noembed>", image, image, "</body>"));
  EXPECT_NE(GoogleString::npos, output_buffer_.find("inlineImg("))
      << output_buffer_;
}

}  // namespace

}  // namespace net_instaweb

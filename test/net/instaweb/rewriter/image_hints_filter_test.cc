// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Image preloads on pages that are not hydrated; hydrated_page_test.cc has the
// others.

#include "net/instaweb/rewriter/public/image_hints_filter.h"

#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/page_work_budget.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

namespace {

const char kPuzzleJpgFile[] = "Puzzle.jpg";

class ImageHintsFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    for (const char* name : {"a.png", "b.png", "c.png"}) {
      SetResponseWithDefaultHeaders(name, kContentTypePng, "png", 100);
    }
    // Not cacheable, so not rewritten.
    SetResponseWithDefaultHeaders("n.png", kContentTypePng, "png", 0);
    options()->EnableFilter(RewriteOptions::kExtendCacheImages);
  }
  bool AddHtmlTags() const override { return false; }

  static GoogleString Hint(StringPiece attributes) {
    return StrCat("<link rel=\"preload\" as=\"image\" ", attributes, ">");
  }
  GoogleString Extended(StringPiece name) {
    return Encode("", "ce", "0", name, "png");
  }
  // The hint before and after the image, in the same flush window.
  void Check(StringPiece name, StringPiece hint, StringPiece image,
             StringPiece hint_out, StringPiece image_out) {
    ValidateExpected(name, StrCat(hint, image), StrCat(hint_out, image_out));
    ValidateExpected(StrCat(name, "_last"), StrCat(image, hint),
                     StrCat(image_out, hint_out));
  }
};

TEST_F(ImageHintsFilterTest, Href) {
  rewrite_driver()->AddFilters();
  const GoogleString a = Extended("a.png");
  const GoogleString image_out = StrCat("<img src=\"", a, "\">");
  const GoogleString hint_out = Hint(StrCat("href=\"", a, "\""));
  Check("src", Hint("href=\"a.png\""), "<img src=\"a.png\">", hint_out,
        image_out);
  Check("other_spelling", Hint("href=\"/a.png\""), "<img src=\"a.png\">",
        hint_out, image_out);
  // Everything else stays, the type if it is still right.
  Check("attributes",
        Hint("type=\"image/png\" href=\"a.png\" fetchpriority=\"high\" "
             "media=\"print\""),
        "<img src=\"a.png\">",
        Hint(StrCat("type=\"image/png\" href=\"", a,
                    "\" fetchpriority=\"high\" media=\"print\"")),
        image_out);
  Check("other_type", Hint("type=\"image/avif\" href=\"a.png\""),
        "<img src=\"a.png\">", hint_out, image_out);
  // The digest is of the original.
  Check("integrity", Hint("href=\"a.png\" integrity=\"sha256-x\""),
        "<img src=\"a.png\">", "", image_out);
  Check("poster", Hint("href=\"a.png\""), "<video poster=\"a.png\"></video>",
        hint_out, StrCat("<video poster=\"", a, "\"></video>"));
}

TEST_F(ImageHintsFilterTest, ImageSrcSet) {
  rewrite_driver()->AddFilters();
  const GoogleString a = Extended("a.png");
  const GoogleString b = Extended("b.png");
  const GoogleString image_out = StrCat("<img src=\"", a, "\" srcset=\"", a,
                                        " 1x, ", b, " 2x, n.png 3x\">");
  const char kImage[] =
      "<img src=\"a.png\" srcset=\"a.png 1x, b.png 2x, n.png 3x\">";
  Check("same_list",
        Hint("imagesrcset=\"a.png 1x, b.png 2x, n.png 3x\" imagesizes=\"9px\""),
        kImage,
        Hint(StrCat("imagesrcset=\"", a, " 1x, ", b,
                    " 2x, n.png 3x\" imagesizes=\"9px\"")),
        image_out);
  Check("part_and_href", Hint("href=\"a.png\" imagesrcset=\"b.png 2x\""),
        kImage,
        Hint(StrCat("href=\"", a, "\" imagesrcset=\"", b, " 2x\"")), image_out);
  // No image says what became of c.png.
  Check("unknown_candidate", Hint("imagesrcset=\"a.png 1x, c.png 2x\""), kImage,
        "", image_out);
  // Not a list that a browser would accept.
  Check("invalid_list", Hint("imagesrcset=\"a.png 1x, b.png 2q\""), kImage,
        "", image_out);
  Check("unknown_href", Hint("href=\"c.png\" imagesrcset=\"b.png 2x\""), kImage,
        Hint(StrCat("imagesrcset=\"", b, " 2x\"")), image_out);
}

TEST_F(ImageHintsFilterTest, NothingChanged) {
  rewrite_driver()->AddFilters();
  // Byte for byte, also what a changed hint would lose.
  int index = 0;
  for (const char* attributes :
       {"href=\"/n.png\" type=\"image/png\"",
        "imagesrcset=\" /n.png   1x \" type=\"image/png\"",
        "href=\"/n.png\" integrity=\"sha256-x\"",
        // Never rewritten.
        "href=\"http://other.example/c.png\"",
        "imagesrcset=\"http://other.example/c.png 1x\""}) {
    Check(StrCat("unchanged", IntegerToString(index++)), Hint(attributes),
          "<img src=\"n.png\">", Hint(attributes), "<img src=\"n.png\">");
  }
}

TEST_F(ImageHintsFilterTest, WithoutAUse) {
  rewrite_driver()->AddFilters();
  const GoogleString image_out =
      StrCat("<img src=\"", Extended("a.png"), "\">");
  // A stylesheet may use it, under another URL.
  Check("href", Hint("href=\"c.png\""), "<img src=\"a.png\">", "", image_out);
  Check("srcset", Hint("imagesrcset=\"c.png 1x\""), "<img src=\"a.png\">", "",
        image_out);
  Check("noscript", Hint("href=\"c.png\""),
        "<noscript><img src=\"c.png\"></noscript>", "",
        StrCat("<noscript><img src=\"", Extended("c.png"), "\"></noscript>"));
  Check("no_url", Hint(""), "<img src=\"a.png\">", "", image_out);
  // To browsers that run scripts this hint is text.
  const GoogleString in_noscript =
      StrCat("<noscript>", Hint("href=\"a.png\""), "</noscript>");
  ValidateExpected("hint_in_noscript",
                   StrCat(in_noscript, "<img src=\"a.png\">"),
                   StrCat(in_noscript, image_out));
}

TEST_F(ImageHintsFilterTest, FlushWindows) {
  rewrite_driver()->AddFilters();
  SetupWriter();
  const GoogleString a = Extended("a.png");
  rewrite_driver()->StartParse(StrCat(kTestDomain, "windows.html"));
  rewrite_driver()->ParseText(
      StrCat(Hint("href=\"b.png\""), "<img src=\"a.png\">"));
  rewrite_driver()->Flush();
  // What will become of b.png is not known when the hint leaves.
  const GoogleString first = StrCat("<img src=\"", a, "\">");
  EXPECT_EQ(first, output_buffer_);
  rewrite_driver()->ParseText("<img src=\"b.png\">");
  rewrite_driver()->Flush();
  // This image left before its hint, so its download has started.
  rewrite_driver()->ParseText(Hint("href=\"a.png\""));
  rewrite_driver()->FinishParse();
  EXPECT_EQ(StrCat(first, "<img src=\"", Extended("b.png"), "\">"),
            output_buffer_);
}

TEST_F(ImageHintsFilterTest, LimitOnTheUrlsOfADocument) {
  PageWorkBudget::Limits limits;
  EXPECT_EQ(1024, limits.image_hint_urls);
  limits.image_hint_urls = 3;
  rewrite_driver()->page_work_budget()->set_limits_for_testing(limits);
  rewrite_driver()->AddFilters();
  const GoogleString hint = Hint("href=\"a.png\"");
  const GoogleString hint_out =
      Hint(StrCat("href=\"", Extended("a.png"), "\""));
  const GoogleString image_out =
      StrCat("<img src=\"", Extended("a.png"), "\">");
  const char kOther[] = "<img src=\"n.png\">";
  // The hint's image is number 2, 3 and 4.
  GoogleString others;
  for (int i = 1; i <= 3; ++i) {
    StrAppend(&others, kOther);
    ValidateExpected(StrCat("limit", IntegerToString(i)),
                     StrCat(hint, others, "<img src=\"a.png\">"),
                     StrCat(i < 3 ? hint_out : "", others, image_out));
  }
  // An element that does not fit is not recorded in part.
  ValidateExpected(
      "list",
      StrCat(hint, others.substr(0, 2 * strlen(kOther)),
             "<img srcset=\"a.png 1x, n.png 2x\">"),
      StrCat(others.substr(0, 2 * strlen(kOther)), "<img srcset=\"",
             Extended("a.png"), " 1x, n.png 2x\">"));
  // The count goes on in the next flush window.
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "limit_windows.html"));
  rewrite_driver()->ParseText(StrCat(hint, "<img src=\"a.png\">", kOther));
  rewrite_driver()->Flush();
  const GoogleString first = StrCat(hint_out, image_out, kOther);
  EXPECT_EQ(first, output_buffer_);
  rewrite_driver()->ParseText(StrCat(hint, kOther, "<img src=\"a.png\">"));
  rewrite_driver()->FinishParse();
  EXPECT_EQ(StrCat(first, kOther, image_out), output_buffer_);
}

TEST_F(ImageHintsFilterTest, Counters) {
  rewrite_driver()->AddFilters();
  const auto count = [&](const char* name) -> int64 {
    Variable* variable = statistics()->FindVariable(name);
    return variable == nullptr ? -1 : variable->Get();
  };
  Parse("counters",
        StrCat(Hint("href=\"a.png\""), Hint("imagesrcset=\"b.png 1x\""),
               Hint("href=\"n.png\""), Hint("href=\"c.png\""),
               "<img src=\"a.png\" srcset=\"b.png 1x\"><img src=\"n.png\">"));
  EXPECT_EQ(1, count("image_preloads_kept"));
  EXPECT_EQ(2, count("image_preloads_changed"));
  EXPECT_EQ(1, count("image_preloads_removed"));
}

TEST_F(ImageHintsFilterTest, BaseGivesAbsoluteUrls) {
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("sub/d.png", kContentTypePng, "png", 100);
  const GoogleString d =
      Encode(StrCat(kTestDomain, "sub/"), "ce", "0", "d.png", "png");
  Parse("base", StrCat("<head>", Hint("href=\"/sub/d.png\""),
                       "<base href=\"", kTestDomain,
                       "sub/\"></head><img src=\"d.png\">"));
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(Hint(StrCat("href=\"", d, "\""))))
      << output_buffer_;
}

TEST_F(ImageHintsFilterTest, MappedDomain) {
  AddRewriteDomainMapping("http://cdn.example/", kTestDomain);
  rewrite_driver()->AddFilters();
  Parse("mapped", StrCat(Hint("href=\"a.png\""), "<img src=\"a.png\">"));
  const GoogleString a =
      Encode("http://cdn.example/", "ce", "0", "a.png", "png");
  EXPECT_EQ(StrCat(Hint(StrCat("href=\"", a, "\"")), "<img src=\"", a, "\">"),
            output_buffer_);
}

TEST_F(ImageHintsFilterTest, SourceOfAPicture) {
  rewrite_driver()->AddFilters();
  const GoogleString image_out =
      StrCat("<img src=\"", Extended("a.png"), "\"></picture>");
  const char kImage[] = "<img src=\"a.png\"></picture>";
  // The preload follows the <source>.
  const GoogleString b = Extended("b.png");
  Check("source", Hint("imagesrcset=\"b.png 1x\""),
        StrCat("<picture><source srcset=\"b.png 1x\">", kImage),
        Hint(StrCat("imagesrcset=\"", b, " 1x\"")),
        StrCat("<picture><source srcset=\"", b, " 1x\">", image_out));
  // Nothing gives this <source> another URL.
  const GoogleString hint = Hint("imagesrcset=\"/n.png  1x\"");
  const char kSource[] = "<picture><source srcset=\"n.png 1x\">";
  Check("source_unchanged", hint, StrCat(kSource, kImage), hint,
        StrCat(kSource, image_out));
}

TEST_F(ImageHintsFilterTest, ImageThatMissesTheDeadline) {
  rewrite_driver()->AddFilters();
  SetupWaitFetcher();
  const GoogleString page =
      StrCat(Hint("href=\"/a.png\""), "<img src=\"a.png\">");
  ValidateNoChanges("cold", page);
  CallFetcherCallbacks();
  const GoogleString a = Extended("a.png");
  ValidateExpected("warm", page,
                   StrCat(Hint(StrCat("href=\"", a, "\"")), "<img src=\"", a,
                          "\">"));
}

TEST_F(ImageHintsFilterTest, ImageThatTheModuleLoadsLater) {
  options()->EnableFilter(RewriteOptions::kLazyloadImages);
  options()->set_critical_images_beacon_enabled(false);
  options()->set_lazyload_images_skip_first(0);
  SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
  rewrite_driver()->AddFilters();
  Parse("lazyload", StrCat("<body>", Hint("href=\"a.png\""),
                           "<img src=\"a.png\"></body>"));
  const GoogleString a = Extended("a.png");
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(StrCat("data-pagespeed-lazy-src=\"", a, "\"")))
      << output_buffer_;
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find(Hint(StrCat("href=\"", a, "\""))))
      << output_buffer_;
}

TEST_F(ImageHintsFilterTest, HintFollowsWithPreservedUrls) {
  options()->set_image_preserve_urls(true);
  rewrite_driver()->AddFilters();
  // The fixture enables extend_cache_images explicitly, and that wins.
  const GoogleString a = Extended("a.png");
  Check("extended", Hint("href=\"a.png\""), "<img src=\"a.png\">",
        Hint(StrCat("href=\"", a, "\"")), StrCat("<img src=\"", a, "\">"));
  // So a later image or a stylesheet can still get another URL.
  Check("unused", Hint("href=\"c.png\""), "<img src=\"a.png\">", "",
        StrCat("<img src=\"", a, "\">"));
}

TEST_F(ImageHintsFilterTest, UnchangedUrlsKeepTheHint) {
  options()->DisableFilter(RewriteOptions::kExtendCacheImages);
  // Other URLs on the page can change.
  options()->EnableFilter(RewriteOptions::kExtendCacheCss);
  options()->set_image_preserve_urls(true);
  rewrite_driver()->AddFilters();
  ValidateNoChanges("preserve", StrCat(Hint("href=\"a.png\""),
                                       Hint("imagesrcset=\"c.png 1x\""),
                                       // Without a URL that can be read.
                                       Hint("media=\"all\""),
                                       "<img src=\"a.png\">"));
}

class ImageHintsResizeTest : public ImageHintsFilterTest {
 protected:
  void SetUp() override {
    ImageHintsFilterTest::SetUp();
    AddFileToMockFetcher(StrCat(kTestDomain, "p.jpg"), kPuzzleJpgFile,
                         kContentTypeJpeg, 100);
    options()->EnableFilter(RewriteOptions::kResizeImages);
    options()->EnableFilter(RewriteOptions::kRecompressJpeg);
  }
  static GoogleString Between(StringPiece text, StringPiece from,
                              StringPiece to) {
    const size_t start = text.find(from);
    if (start == StringPiece::npos) {
      return "not found";
    }
    text.remove_prefix(start + from.size());
    return text.substr(0, text.find(to)).as_string();
  }
};

TEST_F(ImageHintsResizeTest, SrcAndCandidateDiffer) {
  rewrite_driver()->AddFilters();
  // The src is resized and the candidate is not. Browsers load the candidate.
  Parse("resized",
        StrCat(Hint("href=\"p.jpg\""), "<img src=\"p.jpg\" width=\"100\" "
                                       "height=\"70\" srcset=\"p.jpg 1x\">"));
  const GoogleString hint = Between(output_buffer_, "href=\"", "\"");
  const GoogleString src = Between(output_buffer_, "src=\"", "\"");
  const GoogleString candidate = Between(output_buffer_, "srcset=\"", " 1x");
  EXPECT_NE(src, candidate) << output_buffer_;
  EXPECT_EQ(candidate, hint) << output_buffer_;
}

TEST_F(ImageHintsResizeTest, UsesDisagree) {
  rewrite_driver()->AddFilters();
  Parse("two_sizes",
        StrCat(Hint("href=\"p.jpg\""),
               "<img src=\"p.jpg\" width=\"100\" height=\"70\">"
               "<img src=\"p.jpg\" width=\"200\" height=\"140\">"));
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("<link"))
      << output_buffer_;
}

TEST_F(ImageHintsResizeTest, SrcBecomesSrcSet) {
  options()->EnableFilter(RewriteOptions::kResponsiveImages);
  rewrite_driver()->AddFilters();
  Parse("responsive",
        StrCat(Hint("href=\"p.jpg\""),
               "<img src=\"p.jpg\" width=\"100\" height=\"70\">"));
  EXPECT_NE(GoogleString::npos, output_buffer_.find("srcset="))
      << output_buffer_;
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("<link"))
      << output_buffer_;
}

TEST_F(ImageHintsResizeTest, Inlined) {
  options()->EnableFilter(RewriteOptions::kInlineImages);
  options()->set_image_inline_max_bytes(1000000);
  rewrite_driver()->AddFilters();
  Parse("inlined",
        StrCat(Hint("href=\"p.jpg\""),
               "<img src=\"p.jpg\" width=\"100\" height=\"70\">"));
  EXPECT_NE(GoogleString::npos, output_buffer_.find("src=\"data:"));
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("<link"));
}

}  // namespace

}  // namespace net_instaweb

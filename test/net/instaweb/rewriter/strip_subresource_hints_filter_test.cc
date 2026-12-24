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

#include <memory>

#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/empty_html_filter.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/opt/http/request_context.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"

namespace {

const char kFrom1Domain[] = "http://from1.test.com/";
const char kFrom2Domain[] = "http://from2.test.com/";
const char kTo1Domain[] = "http://to1.test.com/";
const char kTo2Domain[] = "http://to2.test.com/";
const char kTo2ADomain[] = "http://to2a.test.com/";
const char kTo2BDomain[] = "http://to2b.test.com/";

}  // namespace

namespace net_instaweb {

class CanModifyUrlsFilter : public EmptyHtmlFilter {
 public:
  CanModifyUrlsFilter() : EmptyHtmlFilter(), can_modify_urls_(false) {}
  void set_can_modify_urls(bool value) { can_modify_urls_ = value; }
  bool CanModifyUrls() override { return can_modify_urls_; }
  const char* Name() const override { return "CMURLS"; }

 protected:
  bool can_modify_urls_;
};

class StripSubresourceHintsFilterTestBase : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    options()->Disallow("*dontdropme*");
    DomainLawyer* lawyer = options()->WriteableDomainLawyer();
    lawyer->AddRewriteDomainMapping(kTo1Domain, kFrom1Domain,
                                    &message_handler_);
    lawyer->AddRewriteDomainMapping(kTo2Domain, kFrom2Domain,
                                    &message_handler_);
    lawyer->AddShard(kTo2Domain, StrCat(kTo2ADomain, ",", kTo2BDomain),
                     &message_handler_);
    can_modify_urls_filter_ = std::make_unique<CanModifyUrlsFilter>();
    rewrite_driver()->AddFilter(can_modify_urls_filter_.get());
    CustomSetup();
    rewrite_driver()->AddFilters();
  }

  void ValidateStripSubresourceHint(const char* source, const char* rewritten) {
    can_modify_urls_filter_->set_can_modify_urls(true);
    ValidateExpected("validaterewrite_can_modify_urls_true", source, rewritten);

    can_modify_urls_filter_->set_can_modify_urls(false);
    ValidateExpected("validaterewrite_can_modify_urls_false", source, source);
  }

  virtual void CustomSetup() = 0;

  std::unique_ptr<CanModifyUrlsFilter> can_modify_urls_filter_;
};

class StripSubresourceHintsFilterTest
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {}
};

class StripSubresourceHintsFilterTestPreserveStyle
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->set_css_preserve_urls(true);
    options()->set_js_preserve_urls(false);
    options()->set_image_preserve_urls(false);
  }
};

class StripSubresourceHintsFilterTestPreserveScript
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->set_css_preserve_urls(false);
    options()->set_js_preserve_urls(true);
    options()->set_image_preserve_urls(false);
  }
};

class StripSubresourceHintsFilterTestPreserveImage
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->set_css_preserve_urls(false);
    options()->set_js_preserve_urls(false);
    options()->set_image_preserve_urls(true);
  }
};

class StripSubresourceHintsFilterTestFullPreserve
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->set_css_preserve_urls(true);
    options()->set_js_preserve_urls(true);
    options()->set_image_preserve_urls(true);
  }
};

class StripSubresourceHintsFilterTestDisabled
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->set_preserve_subresource_hints(true);
  }
};

class StripSubresourceHintsFilterTestRewriteLevelPassthrough
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->SetRewriteLevel(RewriteOptions::kPassThrough);
  }
};

class StripSubresourceHintsFilterTestRewriteLevelCoreFilters
    : public StripSubresourceHintsFilterTestBase {
 protected:
  void CustomSetup() override {
    options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
  }
};

TEST_F(StripSubresourceHintsFilterTest, PreserveSubResourceHintsIsFalse) {
  EXPECT_FALSE(options()->preserve_subresource_hints());
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceNoLink) {
  static const char source[] =
      "<head><link rel=\"subresource\"/></head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head></head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceSrcLink) {
  static const char source[] =
      "<head><link rel=\"subresource\" src=\"/test.gif\"/></head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head></head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceValidLink) {
  static const char source[] =
      "<head><link rel=\"subresource\" href=\"/test.gif\"/></head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head></head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceValidPreloadLink) {
  static const char source[] =
      "<head><link rel=\"preload\" href=\"/test.gif\" as=\"image\"/></head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head></head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, TextAroundRemovedHintStaysText) {
  // Text that the removed hint separated stays text: a '<' before the hint
  // does not start a tag with the text after it.
  ValidateStripSubresourceHint(
      "<head></head><body>a<<link rel=\"preload\" href=\"/a.css\""
      " as=\"style\"/>b>c</b></body>",
      "<head></head><body>a<<!---->b>c</b></body>");
}

TEST_F(StripSubresourceHintsFilterTest,
       TextAroundRemovedHintStaysTextAcrossFlush) {
  // Likewise when the '<' was written in an earlier flush window.
  can_modify_urls_filter_->set_can_modify_urls(true);
  SetupWriter();
  rewrite_driver()->StartParse(StrCat(kTestDomain, "flush.html"));
  rewrite_driver()->ParseText("<head></head><body>a<<");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "link rel=\"preload\" href=\"/a.css\" as=\"style\"/>b>c</b></body>");
  rewrite_driver()->FinishParse();
  EXPECT_EQ("<head></head><body>a<<!---->b>c</b></body>", output_buffer_);
}

TEST_F(StripSubresourceHintsFilterTest, HintInsideSometimesLiteralElementKept) {
  // Content of noscript, noembed and noframes is left as it is; a hint
  // outside them is removed.
  for (const char* name : {"noscript", "noembed", "noframes"}) {
    GoogleString source = StrCat(
        "<head><link rel=\"preload\" href=\"/a.css\" as=\"style\"/></head>"
        "<body><",
        name,
        ">a<link rel=\"preload\" href=\"/b.css\" as=\"style\"/>b"
        "<link rel=\"subresource\" href=\"/c.gif\"/>c</",
        name, "></body>");
    GoogleString rewritten =
        StrCat("<head></head><body><", name,
               ">a<link rel=\"preload\" href=\"/b.css\" as=\"style\"/>b"
               "<link rel=\"subresource\" href=\"/c.gif\"/>c</",
               name, "></body>");
    ValidateStripSubresourceHint(source.c_str(), rewritten.c_str());
  }
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceExternalLink) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, source);
}

TEST_F(StripSubresourceHintsFilterTest, MultiResourceMixedLinks) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceRewriteDomain) {
  static const char source[] =
      "<head><link rel=\"subresource\" "
      "href=\"http://from1.test.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head></head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTest, SingleResourceDisallow) {
  static const char source[] =
      "<head><link rel=\"subresource\" href=\"/dontdropme/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head><link rel=\"subresource\" href=\"/dontdropme/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

// Even if you turn on preserve images, we still strip all rel=subresource hints
// because we don't know which ones are images.
TEST_F(StripSubresourceHintsFilterTestPreserveImage,
       MultiSubresourcePreserveImages) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTestFullPreserve,
       MultiSubresourcePreserveAll) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  static const char rewritten[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, rewritten);
}

// With rel=preload, if you have set preserve for a type we don't strip it.
TEST_F(StripSubresourceHintsFilterTestPreserveImage, ImagesPreserved) {
  static const char source[] =
      "<link rel=preload as=image href=a.jpg>"
      "<link rel=preload as=script href=a.js>"
      "<link rel=preload as=style href=a.css>";
  static const char rewritten[] = "<link rel=preload as=image href=a.jpg>";
  ValidateStripSubresourceHint(source, rewritten);
}
TEST_F(StripSubresourceHintsFilterTestPreserveScript, ScriptsPreserved) {
  static const char source[] =
      "<link rel=preload as=image href=a.jpg>"
      "<link rel=preload as=script href=a.js>"
      "<link rel=preload as=style href=a.css>";
  static const char rewritten[] = "<link rel=preload as=script href=a.js>";
  ValidateStripSubresourceHint(source, rewritten);
}
TEST_F(StripSubresourceHintsFilterTest, ModulePreloadWithoutRecordKept) {
  // No previous-request dependency record: nothing is known to be rewritten.
  static const char source[] =
      "<link rel=modulepreload href=a.js>"
      "<link rel=modulepreload as=script href=b.js>";
  ValidateStripSubresourceHint(source, source);
}
TEST_F(StripSubresourceHintsFilterTest, ModulePreloadExternalLinkKept) {
  static const char source[] =
      "<head>"
      "<link rel=\"modulepreload\" href=\"http://www.example.com/test.js\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, source);
}

TEST_F(StripSubresourceHintsFilterTestPreserveStyle, StylesPreserved) {
  static const char source[] =
      "<link rel=preload as=image href=a.jpg>"
      "<link rel=preload as=script href=a.js>"
      "<link rel=preload as=style href=a.css>";
  static const char rewritten[] = "<link rel=preload as=style href=a.css>";
  ValidateStripSubresourceHint(source, rewritten);
}

// With rel=preload we don't strip unknown types.
TEST_F(StripSubresourceHintsFilterTest, DontStripUnknownTypes) {
  static const char source[] = "<link rel=preload as=font href=a.woff>";
  ValidateStripSubresourceHint(source, source);
}

// A preload with an onload handler is not only a hint: the handler applies the
// stylesheet or runs the script once it is there.
TEST_F(StripSubresourceHintsFilterTest, PreloadWithOnloadKept) {
  static const char* const kKept[] = {
      "<link rel=\"preload\" as=\"style\" href=\"a.css\" "
      "onload=\"this.onload=null;this.rel='stylesheet'\">"
      "<noscript><link rel=\"stylesheet\" href=\"a.css\"></noscript>",
      "<link rel=preload as=script href=a.js onload=\"run(this.href)\">",
      "<LINK REL=PRELOAD AS=STYLE HREF=a.css ONLOAD=\"this.rel='stylesheet'\">",
      "<link rel=preload as=style href=a.css onload=\"\">",
      "<link rel=preload as=style href=a.css onload>",
      // Not hints.
      "<link rel=stylesheet href=a.css media=print onload=\"this.media='all'\">",
      "<link rel=\"preload stylesheet\" as=style href=a.css>",
  };
  for (const char* source : kKept) {
    SCOPED_TRACE(source);
    ValidateStripSubresourceHint(source, source);
  }

  // Without a handler it is a hint. Browsers do not load rel=subresource, so
  // a handler on it never runs.
  static const char* const kStripped[] = {
      "<link rel=preload as=style href=a.css>",
      "<link rel=preload as=script href=a.js>",
      "<link rel=subresource href=a.css onload=\"run()\">",
  };
  for (const char* source : kStripped) {
    SCOPED_TRACE(source);
    ValidateStripSubresourceHint(source, "");
  }
}

TEST_F(StripSubresourceHintsFilterTestDisabled,
       PreserveSubResourceHintsIsTrue) {
  can_modify_urls_filter_->set_can_modify_urls(true);
  EXPECT_TRUE(options()->preserve_subresource_hints());
}

TEST_F(StripSubresourceHintsFilterTestDisabled, MultiResourcePreserveAll) {
  can_modify_urls_filter_->set_can_modify_urls(true);
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body><img src=\"1.jpg\"/></body>";
  ValidateStripSubresourceHint(source, source);
}

TEST_F(StripSubresourceHintsFilterTestRewriteLevelPassthrough, MultiResource) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body></body>";
  static const char rewritten[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body></body>";
  ValidateExpected("multi_resource", source, rewritten);
}

TEST_F(StripSubresourceHintsFilterTestRewriteLevelCoreFilters, MultiResource) {
  static const char source[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://from1.test.com/test.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body></body>";
  static const char rewritten[] =
      "<head>"
      "<link rel=\"subresource\" href=\"/dontdropme.gif\"/>"
      "<link rel=\"subresource\" href=\"http://www.example.com/test.gif\"/>"
      "</head>"
      "<body></body>";
  ValidateExpected("multi_resource", source, rewritten);
}

// The preload keeps the original URL when the stylesheet itself is rewritten
// elsewhere in the page.
TEST_F(StripSubresourceHintsFilterTestRewriteLevelCoreFilters,
       PreloadWithOnloadKeepsOriginalUrl) {
  SetResponseWithDefaultHeaders("a.css", kContentTypeCss,
                                ".a { color : red }", 200);
  static const char preload[] =
      "<link rel=\"preload\" as=\"style\" href=\"a.css\" "
      "onload=\"this.onload=null;this.rel='stylesheet'\">";
  ValidateExpected(
      "onload",
      StrCat("<head>", preload, "</head><body><noscript>",
             "<link rel=\"stylesheet\" href=\"a.css\"></noscript></body>"),
      StrCat("<head>", preload, "</head><body><noscript>",
             "<link rel=\"stylesheet\" href=\"",
             Encode("", "cf", "0", "a.css", "css"), "\"></noscript></body>"));
}

// modulepreload hints are stripped only for modules the previous request
// recorded under a rewritten (.pagespeed.) URL (the dependency data collected
// for hinting). rewrite_javascript and extend_cache no longer rename module
// scripts, so a module that only they would touch keeps its hint; the strip
// still applies to a module the page itself loads under a .pagespeed. URL.
class StripModulePreloadTest : public RewriteTestBase {
 protected:
  static constexpr char kRewrittenEntry[] = "entry.js.pagespeed.jm.0.js";

  void SetUp() override {
    RewriteTestBase::SetUp();
    options()->EnableFilter(RewriteOptions::kHintPreloadSubresources);
    options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
    pcache_ = rewrite_driver()->server_context()->page_property_cache();
    const PropertyCache::Cohort* deps_cohort =
        SetupCohort(pcache_, RewriteDriver::kDependenciesCohort);
    server_context()->set_dependencies_cohort(deps_cohort);
    ResetDriver();
    SetResponseWithDefaultHeaders("entry.js", kContentTypeJavascript,
                                  " var a  = 1", 200);
    SetResponseWithDefaultHeaders("chunk.js", kContentTypeJavascript,
                                  " var b  = 2", 200);
  }

  // Call after the test's option changes: freezes the options, then records
  // the module script `src` the way a first request would. The first request
  // has no record yet, so its modulepreload hint stays, and the module's src
  // is never renamed.
  void Record(StringPiece src) {
    rewrite_driver()->AddFilters();
    ValidateNoChanges("record", StrCat("<link rel=modulepreload href=entry.js>"
                                       "<script type=module src=",
                                       src, "></script>"));
    ResetDriver();
  }

  void ResetDriver() {
    rewrite_driver()->Clear();
    rewrite_driver()->set_request_context(
        RequestContext::NewTestRequestContext(factory()->thread_system()));
    page_ = NewMockPage(kTestDomain);
    rewrite_driver()->set_property_page(page_);
    pcache_->Read(page_);
    rewrite_driver()->PropertyCacheSetupDone();
    SetHtmlMimetype();
  }

  PropertyCache* pcache_;
  PropertyPage* page_;
};

TEST_F(StripModulePreloadTest, UnrenamedEntryPreloadKept) {
  // The entry keeps its URL, so its modulepreload hint stays valid and is
  // kept on the next request, as is the chunk's.
  Record("entry.js");
  ValidateNoChanges("entry_and_chunk",
                    "<link rel=modulepreload href=entry.js>"
                    "<link rel=modulepreload href=chunk.js>"
                    "<script type=module src=entry.js></script>");
}

TEST_F(StripModulePreloadTest, RecordedEntryStrippedChunkKept) {
  Record(kRewrittenEntry);
  ValidateExpected("entry_and_chunk",
                   StrCat("<link rel=modulepreload href=entry.js>"
                          "<link rel=modulepreload href=chunk.js>"
                          "<script type=module src=",
                          kRewrittenEntry, "></script>"),
                   StrCat("<link rel=modulepreload href=chunk.js>"
                          "<script type=module src=",
                          kRewrittenEntry, "></script>"));
}

TEST_F(StripModulePreloadTest, UpperCaseRelAndAsStripped) {
  Record(kRewrittenEntry);
  ValidateExpected(
      "upper_case",
      StrCat("<link REL=MODULEPRELOAD AS=SCRIPT href=entry.js>"
             "<script type=module src=",
             kRewrittenEntry, "></script>"),
      StrCat("<script type=module src=", kRewrittenEntry, "></script>"));
}

TEST_F(StripModulePreloadTest, OnloadKept) {
  Record(kRewrittenEntry);
  ValidateNoChanges(
      "onload", StrCat("<link rel=modulepreload href=entry.js onload=\"f()\">"
                       "<script type=module src=",
                       kRewrittenEntry, "></script>"));
}

TEST_F(StripModulePreloadTest, NonScriptAsKept) {
  Record(kRewrittenEntry);
  ValidateNoChanges("as_worker",
                    StrCat("<link rel=modulepreload as=worker href=entry.js>"
                           "<script type=module src=",
                           kRewrittenEntry, "></script>"));
}

TEST_F(StripModulePreloadTest, OtherOriginKept) {
  Record(kRewrittenEntry);
  ValidateNoChanges(
      "other_origin",
      StrCat("<link rel=modulepreload href=http://www.example.com/entry.js>"
             "<script type=module src=",
             kRewrittenEntry, "></script>"));
}

TEST_F(StripModulePreloadTest, PreserveJsUrlsKept) {
  options()->set_js_preserve_urls(true);
  Record(kRewrittenEntry);
  ValidateNoChanges("preserve", StrCat("<link rel=modulepreload href=entry.js>"
                                       "<script type=module src=",
                                       kRewrittenEntry, "></script>"));
}

}  // namespace net_instaweb

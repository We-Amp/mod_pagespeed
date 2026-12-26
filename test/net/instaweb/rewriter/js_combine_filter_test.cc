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

//
// Unit tests for JsCombineFilter.

#include "net/instaweb/rewriter/public/js_combine_filter.h"

#include <algorithm>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/counting_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/rewriter/public/cache_extender.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/html/empty_html_filter.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/kernel/thread/queued_worker_pool.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

namespace {

const char kJsUrl1[] = "a.js";
const char kJsUrl2[] = "b.js";
const char kJsUrl3[] = "c.js";
const char kJsUrl4[] = "d.js";
const char kStrictUrl1[] = "strict1.js";
const char kStrictUrl2[] = "strict2.js";
const char kPseudoStrictUrl1[] = "pseudo_strict1.js";
const char kPseudoStrictUrl2[] = "pseudo_strict2.js";
const char kLexicalConstUrl[] = "lexical_const.js";
const char kLexicalLetUrl[] = "lexical_let.js";
const char kLexicalClassUrl[] = "lexical_class.js";
const char kNestedLexicalUrl[] = "nested_lexical.js";
const char kUsesLexicalUrl[] = "uses_lexical.js";
const char kIntrospectiveUrl1[] = "introspective1.js";
const char kIntrospectiveUrl2[] = "introspective2.js";
const char kJsText1[] = "// script1\nvar a=\"hello\\nsecond line\"";
const char kMinifiedJs1[] = "var a=\"hello\\nsecond line\"";
const char kJsText2[] = "// script2\r\nvar b=42;\n";
const char kMinifiedJs2[] = "var b=42;";
const char kJsText3[] = "var x = 42;\nvar y = 31459;\n";
const char kJsText4[] = "var m = 'abcd';\n";
const char kStrictText1[] = "'use strict'; var x = 32;";
const char kStrictText2[] = "\"use strict\"; var x = 42;";
const char kPseudoStrictText1[] = "function(){'use strict'; var x = 32;}";
const char kPseudoStrictText2[] = "function(){\"use strict\"; var x = 42;}";
const char kLexicalConstText[] = "const checkForm = function() { return 1; };";
const char kLexicalLetText[] = "// leading comment\nlet counter = 0;";
const char kLexicalClassText[] = "class Widget { run() { return 1; } }";
// Lexical declarations that are not top-level: they stay scoped as before.
const char kNestedLexicalText[] =
    "function f() { const a = 1; let b = 2; class C {} return a + b; }\n"
    "for (let i = 0; i < 2; i++) { const j = i; }\n"
    "var t = `${ {a: 1}.a }`; var o = {}; o.class = 1;";
const char kUsesLexicalText[] = "var r = checkForm();";
const char kIntrospectiveText1[] = "var x = 7; $('script') ; var y = 42;";
const char kIntrospectiveText2[] = "document.getElementsByTagName('script');";
const char kEscapedJs1[] = "'// script1\\nvar a=\"hello\\\\nsecond line\"'";
const char kEscapedJs2[] = "\"// script2\\r\\nvar b=42;\\n\"";
const char kMinifiedEscapedJs1[] = "'var a=\"hello\\\\nsecond line\"'";
const char kMinifiedEscapedJs2[] = "\"var b=42;\"";
const char kAlternateDomain[] = "http://alternate.com/";

}  // namespace

// Test fixture for JsCombineFilter unit tests.
class JsCombineFilterTest : public RewriteTestBase {
 public:
  struct ScriptInfo {
    HtmlElement* element;  // Only valid during parsing; dangles after.
    GoogleString url;      // if empty, the <script> didn't have a src
    GoogleString type;     // if empty, the <script> didn't have a type
    GoogleString text_content;
  };

  using ScriptInfoVector = std::vector<ScriptInfo>;

  // Helper class that collects all the script elements in html and
  // their sources and bodies.
  //
  // It also verifies that is will be no nesting of things inside scripts.
  class ScriptCollector : public EmptyHtmlFilter {
   public:
    explicit ScriptCollector(ScriptInfoVector* output)
        : output_(output), active_script_(nullptr) {}

    void StartElement(HtmlElement* element) override {
      EXPECT_EQ(nullptr, active_script_);
      if (element->keyword() == HtmlName::kScript) {
        active_script_ = element;
        script_content_.clear();
      }
    }

    void Characters(HtmlCharactersNode* characters) override {
      script_content_ += characters->contents();
    }

    void EndElement(HtmlElement* element) override {
      if (element->keyword() == HtmlName::kScript) {
        ScriptInfo info;
        info.element = element;
        const char* url_cstr = element->AttributeValue(HtmlName::kSrc);
        if (url_cstr != nullptr) {
          info.url = GoogleString(url_cstr);
        }
        const char* type_cstr = element->AttributeValue(HtmlName::kType);
        if (type_cstr != nullptr) {
          info.type = GoogleString(type_cstr);
        }
        info.text_content = script_content_;
        output_->push_back(info);
        active_script_ = nullptr;
      }
    }

    const char* Name() const override { return "ScriptCollector"; }

   private:
    ScriptInfoVector* output_;
    GoogleString script_content_;  // contents of any script tag, if any.
    HtmlElement* active_script_;   // any script we're in.

    ScriptCollector(const ScriptCollector&) = delete;
    ScriptCollector& operator=(const ScriptCollector&) = delete;
  };

  void SetUp() override {
    RewriteTestBase::SetUp();
    UseMd5Hasher();
    SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_js_header_);
    SimulateJsResource(kJsUrl1, kJsText1);
    SimulateJsResource(kJsUrl2, kJsText2);
    SimulateJsResourceOnDomain(kAlternateDomain, kJsUrl2, kJsText2);
    SimulateJsResource(kJsUrl3, kJsText3);
    SimulateJsResource(kJsUrl4, kJsText4);
    SimulateJsResource(kStrictUrl1, kStrictText1);
    SimulateJsResource(kStrictUrl2, kStrictText2);
    SimulateJsResource(kPseudoStrictUrl1, kPseudoStrictText1);
    SimulateJsResource(kPseudoStrictUrl2, kPseudoStrictText2);
    SimulateJsResource(kLexicalConstUrl, kLexicalConstText);
    SimulateJsResource(kLexicalLetUrl, kLexicalLetText);
    SimulateJsResource(kLexicalClassUrl, kLexicalClassText);
    SimulateJsResource(kNestedLexicalUrl, kNestedLexicalText);
    SimulateJsResource(kUsesLexicalUrl, kUsesLexicalText);
    SimulateJsResource(kIntrospectiveUrl1, kIntrospectiveText1);
    SimulateJsResource(kIntrospectiveUrl2, kIntrospectiveText2);

    options()->SoftEnableFilterForTesting(RewriteOptions::kCombineJavascript);
    SetUpExtraFilters();
    rewrite_driver()->AddFilters();

    // Some tests need an another domain, with (different)source files on it as
    // well.
    GoogleString test_domain(kTestDomain);
    if (EndsInSlash(test_domain)) {
      test_domain.resize(test_domain.length() - 1);
    }
    other_domain_ = StrCat(test_domain, ".us/");
    SimulateJsResourceOnDomain(other_domain_, kJsUrl1, "othera");
    SimulateJsResourceOnDomain(other_domain_, kJsUrl2, "otherb");
  }

  virtual void SetUpExtraFilters() {}

  void SimulateJsResource(const StringPiece& url, const StringPiece& text) {
    SimulateJsResourceOnDomain(kTestDomain, url, text);
  }

  void SimulateJsResourceOnDomain(const StringPiece& domain,
                                  const StringPiece& url,
                                  const StringPiece& text) {
    SetFetchResponse(StrCat(domain, url), default_js_header_, text);
  }

  void PrepareToCollectScriptsInto(ScriptInfoVector* output) {
    rewrite_driver()->AddOwnedPostRenderFilter(new ScriptCollector(output));
  }

  // Makes sure that the script looks like a combination.
  void VerifyCombinedOnDomain(const StringPiece& base_url,
                              const StringPiece& domain, const ScriptInfo& info,
                              const StringVector& name_vector) {
    EXPECT_FALSE(info.url.empty());
    // We need to check against the encoded form of the given domain.
    GoogleUrl encoded(EncodeWithBase(base_url, domain, "x", "0", "x", "x"));
    // The combination url should incorporate both names...
    GoogleUrl base_gurl(base_url);
    GoogleUrl combination_url(base_gurl, info.url);
    ASSERT_TRUE(encoded.IsAnyValid()) << encoded.UncheckedSpec();
    ASSERT_TRUE(combination_url.IsAnyValid()) << info.url;
    EXPECT_STREQ(encoded.AllExceptLeaf(), combination_url.AllExceptLeaf());
    ResourceNamer namer;
    EXPECT_TRUE(
        rewrite_driver()->Decode(combination_url.LeafWithQuery(), &namer));
    EXPECT_STREQ(RewriteOptions::kJavascriptCombinerId, namer.id());
    GoogleString encoding;
    for (int i = 0, n = name_vector.size(); i < n; ++i) {
      StrAppend(&encoding, (i == 0) ? "" : "+", name_vector[i]);
    }
    EXPECT_STREQ(encoding, namer.name());
    EXPECT_STREQ("js", namer.ext());
  }

  void VerifyCombined(const ScriptInfo& info, const StringVector& name) {
    VerifyCombinedOnDomain(kTestDomain, kTestDomain, info, name);
  }

  // Make sure the script looks like it was rewritten for a use of given URL
  void VerifyUseOnDomain(const StringPiece& domain, const ScriptInfo& info,
                         const StringPiece& rel_url) {
    GoogleString abs_url = StrCat(domain, rel_url);
    EXPECT_TRUE(info.url.empty());
    EXPECT_EQ(StrCat("eval(",
                     JsCombineFilter::VarName(rewrite_driver(), abs_url), ");"),
              info.text_content);
  }

  void VerifyUse(const ScriptInfo& info, const StringPiece& rel_url) {
    VerifyUseOnDomain(kTestDomain, info, rel_url);
  }

  GoogleString TestHtml() {
    return StrCat("<script src=", kJsUrl1, "></script>",
                  "<script src=", kJsUrl2, "></script>");
  }

  // Test basic combining of multiple JS files.  The resultant names and
  // hashes may differ depending on whether we are working with rewritten
  // or sharded domains, and whether we minify the js files before combining
  // them.  Thus we must pass in the hashes for the various components.
  //
  // Note that we must use the MD5 hasher for this test because the
  // combiner generates local javascript variable names using the
  // content-hasher.
  void TestCombineJs(const StringVector& combined_name,
                     const StringPiece& combined_hash, const StringPiece& hash1,
                     const StringPiece& hash2, bool minified,
                     const StringPiece& domain) {
    ScriptInfoVector scripts;
    PrepareToCollectScriptsInto(&scripts);
    GoogleUrl html_url(kTestDomain);
    ParseUrl(html_url.Spec(), TestHtml());

    // This should produce 3 script elements, with the first one referring to
    // the combination, and the second and third using eval.
    ASSERT_EQ(3, scripts.size());
    VerifyCombinedOnDomain(domain, domain, scripts[0], combined_name);
    VerifyUse(scripts[1], kJsUrl1);
    VerifyUse(scripts[2], kJsUrl2);

    // Now check the actual contents. These might change slightly
    // during implementation changes, requiring update of the test;
    // but this is also not dependent on VarName working right.
    EXPECT_STREQ(AddHtmlBody(StrCat("<script src=\"", scripts[0].url,
                                    "\"></script>"
                                    "<script>eval(mod_pagespeed_",
                                    hash1,
                                    ");</script>"
                                    "<script>eval(mod_pagespeed_",
                                    hash2, ");</script>")),
                 output_buffer_);

    // Check that the combined URL is what we'd expect.
    GoogleString combined_path =
        Encode("", "jc", combined_hash, combined_name, "js");
    GoogleUrl encoded_domain(Encode(domain, "x", "0", "x", "x"));
    // We can be be given URLs with ',M' in them, which are URL escaped to have
    // two commas, which is not what we want, so reverse that. We can be given
    // such URLs because it's too hard to do the encoding programatically.
    GlobalReplaceSubstring(",,M", ",M", &combined_path);
    GoogleUrl output_url(html_url, scripts[0].url);
    EXPECT_EQ(StrCat(encoded_domain.AllExceptLeaf(), combined_path),
              output_url.Spec());

    // Now fetch the combined URL.
    GoogleString combination_src;
    ASSERT_TRUE(FetchResourceUrl(output_url.Spec(), &combination_src));
    EXPECT_STREQ(
        StrCat(StrCat("var mod_pagespeed_", hash1, " = ",
                      (minified ? kMinifiedEscapedJs1 : kEscapedJs1), ";\n"),
               StrCat("var mod_pagespeed_", hash2, " = ",
                      (minified ? kMinifiedEscapedJs2 : kEscapedJs2), ";\n")),
        combination_src);

    ServeResourceFromManyContexts(output_url.Spec().as_string(),
                                  combination_src);
  }

 protected:
  ResponseHeaders default_js_header_;
  GoogleString other_domain_;
};

class JsFilterAndCombineFilterTest : public JsCombineFilterTest {
  void SetUpExtraFilters() override {
    options()->SoftEnableFilterForTesting(
        RewriteOptions::kRewriteJavascriptExternal);
  }
};

// Test for basic operation, including escaping and fetch reconstruction.
TEST_F(JsCombineFilterTest, CombineJs) {
  TestCombineJs(MultiUrl(kJsUrl1, kJsUrl2), "TauKORScvb", "KecOGCIjKt",
                "dzsx6RqvJJ", false, kTestDomain);
}

class JsCombineFilterCustomOptions : public JsCombineFilterTest {
 protected:
  // Derived classes should set their options and then call
  // JsCombineFilterTest::SetUp().
  void SetUp() override {}
};

TEST_F(JsCombineFilterCustomOptions, CombineJsPreserveURLsOn) {
  options()->set_js_preserve_urls(true);
  // Deliberately qualified: this fixture overrides SetUp() with a no-op so
  // options land first; invoke the base implementation explicitly.
  JsCombineFilterTest::SetUp();  // NOLINT(bugprone-parent-virtual-call)
  ValidateNoChanges("combine_js_preserve_urls_on",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, "></script>"));
}

// When cache is unhealthy, don't rewrite URLs in HTML.
TEST_F(JsCombineFilterTest, CombineJsUnhealthy) {
  lru_cache()->set_is_healthy(false);
  ValidateNoChanges("unhealthy", TestHtml());
}

// But do serve correctly rewritten resources when
// .pagespeed. resources are requested even if cache is unhealthy.
TEST_F(JsCombineFilterTest, ServeFilesUnhealthy) {
  lru_cache()->set_is_healthy(false);
  SetResponseWithDefaultHeaders(kJsUrl1, kContentTypeJavascript, "var a;", 100);
  SetResponseWithDefaultHeaders(kJsUrl2, kContentTypeJavascript, "var b;", 100);
  GoogleString content;
  const GoogleString combined_url =
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsUrl1, kJsUrl2), "js");
  ASSERT_TRUE(FetchResourceUrl(combined_url, &content));
  const char kCombinedContent[] =
      "var mod_pagespeed_KecOGCIjKt = \"var a;\";\n"
      "var mod_pagespeed_dzsx6RqvJJ = \"var b;\";\n";
  EXPECT_EQ(kCombinedContent, content);
}

TEST_F(JsCombineFilterTest, FetchRefusedWhenCombinationExceedsCacheableSize) {
  // A combination larger than the HTTP cache stores is not built.
  GoogleString script;
  for (int i = 0; i < 100; ++i) {
    script.append("s=\"\";\n");
  }
  SetResponseWithDefaultHeaders(kJsUrl1, kContentTypeJavascript, script, 100);
  SetResponseWithDefaultHeaders(kJsUrl2, kContentTypeJavascript, script, 100);
  const GoogleString combined_url =
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsUrl1, kJsUrl2), "js");
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(combined_url, &content));
  const size_t limit = 2 * script.size() + 100;
  EXPECT_LT(limit, content.size());

  lru_cache()->Clear();
  http_cache()->set_max_cacheable_response_content_length(limit);
  EXPECT_FALSE(TryFetchResource(combined_url));
}

class JsCombineAndCacheExtendFilterTest : public JsCombineFilterTest {
  void SetUpExtraFilters() override {
    options()->SoftEnableFilterForTesting(RewriteOptions::kExtendCacheScripts);
  }
};

TEST_F(JsCombineAndCacheExtendFilterTest, CombineJsNoExtraCacheExtension) {
  // Make sure we don't end up trying to cache extend things
  // the combiner removed. We need to custom-set resources here to give them
  // shorter TTL than the fixture would.
  SetResponseWithDefaultHeaders(kJsUrl1, kContentTypeJavascript, kJsText1, 100);
  SetResponseWithDefaultHeaders(kJsUrl2, kContentTypeJavascript, kJsText2, 100);

  TestCombineJs(MultiUrl(kJsUrl1, kJsUrl2), "TauKORScvb", "KecOGCIjKt",
                "dzsx6RqvJJ", false, kTestDomain);
  EXPECT_EQ(0, rewrite_driver()
                   ->statistics()
                   ->GetVariable(CacheExtender::kCacheExtensions)
                   ->Get());
}

// Turning on AvoidRewritingIntrospectiveJavascript should not affect normal
// rewriting.
TEST_F(JsCombineFilterTest, CombineJsAvoidRewritingIntrospectiveJavascripOn) {
  options()->ClearSignatureForTesting();
  options()->set_avoid_renaming_introspective_javascript(true);
  server_context()->ComputeSignature(options());
  TestCombineJs(MultiUrl(kJsUrl1, kJsUrl2), "TauKORScvb", "KecOGCIjKt",
                "dzsx6RqvJJ", false, kTestDomain);
}

TEST_F(JsFilterAndCombineFilterTest, ReconstructNoTimeout) {
  // Nested fetch should not timeout on reconstruction. Note that we still
  // need this to work even though we no longer create nesting; for migration
  // reasons.
  GoogleString rel_url = Encode("", "jc", "FA3Pqioukh",
                                MultiUrl("a.js.pagespeed.jm.FUEwDOA7jh.js",
                                         "b.js.pagespeed.jm.Y1kknPfzVs.js"),
                                "js");
  GoogleString url = StrCat(kTestDomain, rel_url);
  const char kLegacyVar1[] = "mod_pagespeed_S$0tgbTH0O";
  const char kLegacyVar2[] = "mod_pagespeed_ose8Vzgyj9";

  // First rewrite the page, to see what the evals look like.
  // These should actually just look like a.js + b.js these days.
  GoogleString simple_rel_url =
      Encode("", "jc", "yiwKLJNj3h", MultiUrl("a.js", "b.js"), "js");
  const char kVar1[] = "mod_pagespeed_KecOGCIjKt";
  const char kVar2[] = "mod_pagespeed_dzsx6RqvJJ";
  ValidateExpected(
      "no_timeout",
      StrCat("<script src=", kJsUrl1, "></script>", "<script src=", kJsUrl2,
             "></script>"),
      StrCat("<script src=\"", simple_rel_url, "\"></script>", "<script>eval(",
             kVar1, ");</script>", "<script>eval(", kVar2, ");</script>"));

  // Clear cache..
  lru_cache()->Clear();

  server_context()->global_options()->ClearSignatureForTesting();
  server_context()->global_options()->set_test_instant_fetch_rewrite_deadline(
      true);
  server_context()->ComputeSignature(server_context()->global_options());

  StringAsyncFetch async_fetch(rewrite_driver_->request_context());

  // Note that here we specifically use a pool'ed rewrite driver, since
  // the bug we were testing for only occurred with them.
  RewriteDriver* driver =
      server_context()->NewRewriteDriver(CreateRequestContext());

  WorkerTestBase::SyncPoint unblock_rewrite(server_context()->thread_system());

  // Wedge the actual rewrite queue to force the timeout to trigger.
  driver->low_priority_rewrite_worker()->Add(
      new WorkerTestBase::WaitRunFunction(&unblock_rewrite));

  driver->FetchResource(url, &async_fetch);
  unblock_rewrite.Notify();
  AdvanceTimeMs(50);

  driver->WaitForShutDown();
  driver->Cleanup();

  // Make sure we have the right hashes. Note that we fetched an old style
  // URL, that had both .js and .jm in it, so the variable names are the old
  // ones, not new ones.
  EXPECT_NE(GoogleString::npos, async_fetch.buffer().find(kLegacyVar1));
  EXPECT_NE(GoogleString::npos, async_fetch.buffer().find(kLegacyVar2));
}

TEST_F(JsFilterAndCombineFilterTest, MinifyCombineJs) {
  TestCombineJs(MultiUrl("a.js", "b.js"),
                "yiwKLJNj3h",  // combined hash
                "KecOGCIjKt",  // var name for a.js (same as in CombineJs)
                "dzsx6RqvJJ",  // var name for b.js (same as in CombineJs)
                true, kTestDomain);
}

// Even with inline_unauthorized_resources set to true, we should not combine
// unauthorized and authorized resources. Also, we should not allow fetching
// of component minified unauthorized resources even if they were created.
TEST_F(JsFilterAndCombineFilterTest, TestCrossDomainRejectUnauthEnabled) {
  options()->ClearSignatureForTesting();
  options()->SoftEnableFilterForTesting(RewriteOptions::kDebug);
  options()->AddInlineUnauthorizedResourceType(semantic_type::kScript);
  server_context()->ComputeSignature(options());
  GoogleUrl gurl(StrCat(other_domain_, kJsUrl1));
  GoogleString debug_message =
      StrCat("<!--",
             rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
                 gurl, RewriteDriver::InputRole::kScript),
             "-->");
  // Note that we get the debug message twice, once for the combining attempt
  // and once for the rewriting attempt, both of which fail due to the domain
  // being unauthorized. This is unfortunate but not worth fixing right now.
  ValidateExpected(
      "xd",
      StrCat("<script src=", gurl.Spec(), "></script>", "<script src=", kJsUrl2,
             "></script>"),
      StrCat("<script src=", gurl.Spec(), "></script>", debug_message,
             debug_message, "<script src=",
             Encode("", "jm", "Y1kknPfzVs", kJsUrl2, "js"), ">", "</script>"));
  GoogleString contents;
  ASSERT_FALSE(FetchResourceUrl(StrCat(other_domain_, kJsUrl1), &contents));
}

// Issue 308: ModPagespeedShardDomain disables combine_js.  Actually
// the code (in url_partnership.cc) was already doing the right thing,
// but was not previously confirmed in a unit-test.
TEST_F(JsFilterAndCombineFilterTest, MinifyShardCombineJs) {
  ASSERT_TRUE(AddShard(kTestDomain, "a.com,b.com"));

  // Make sure the shards have the resources, too.
  SimulateJsResourceOnDomain("http://a.com/", kJsUrl1, kJsText1);
  SimulateJsResourceOnDomain("http://a.com/", kJsUrl2, kJsText2);

  SimulateJsResourceOnDomain("http://b.com/", kJsUrl1, kJsText1);
  SimulateJsResourceOnDomain("http://b.com/", kJsUrl2, kJsText2);

  TestCombineJs(MultiUrl("a.js", "b.js"), "yiwKLJNj3h", "KecOGCIjKt",
                "dzsx6RqvJJ", true, "http://b.com/");
}

TEST_F(JsFilterAndCombineFilterTest, MinifyCombineAcrossHosts) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  GoogleString js_url_2(StrCat(kAlternateDomain, kJsUrl2));
  AddDomain(kAlternateDomain);
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, "></script>",
                               "<script src=", js_url_2, "></script>"));
  ASSERT_EQ(2, scripts.size());
  GoogleUrl base_url(kTestDomain);
  GoogleUrl url0(base_url, scripts[0].url);
  ServeResourceFromManyContexts(url0.spec_c_str(), kMinifiedJs1);
  GoogleUrl url1(base_url, scripts[1].url);
  ServeResourceFromManyContexts(url1.spec_c_str(), kMinifiedJs2);
}

class JsFilterAndCombineProxyTest : public JsFilterAndCombineFilterTest {
 public:
  JsFilterAndCombineProxyTest() { SetUseTestUrlNamer(true); }
};

TEST_F(JsFilterAndCombineProxyTest, MinifyCombineSameHostProxy) {
  // TODO(jmarantz): This more intrusive test-helper fails.  I'd like
  // to look at it with Matt in the context of the new TestUrlNamer
  // infrastructure.  However that should not block the point of this
  // test which is that the combination should be made if the
  // hosts do match, unlike MinifyCombineAcrossHostsProxy below.
  //
  // Specifically, VerifyCombinedOnDomain appears not to know about
  // TestUrlNamer.
  //
  // bool test_url_namer = factory()->use_test_url_namer();
  // DCHECK(test_url_namer);
  // TestCombineJs("a.js,Mjm.FUEwDOA7jh.js+b.js,Mjm.Y1kknPfzVs.js",
  //               test_url_namer ? "8erozavBF5" : "FA3Pqioukh",
  //               test_url_namer ? "JO0ZTfFSfI" : "S$0tgbTH0O",
  //               test_url_namer ? "8QmSuIkgv_" : "ose8Vzgyj9",
  //               true, kTestDomain);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, "></script>",
                               "<script src=", kJsUrl2, "></script>"));
  ASSERT_EQ(3, scripts.size()) << "successful combination yields 3 scripts";
}

TEST_F(JsFilterAndCombineProxyTest, MinifyCombineAcrossHostsProxy) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  GoogleString js_url_2(StrCat(kAlternateDomain, kJsUrl2));
  AddDomain(kAlternateDomain);
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, "></script>",
                               "<script src=", js_url_2, "></script>"));
  ASSERT_EQ(2, scripts.size()) << "If combination fails, we get 2 scripts";

  // Note: This absolutifies path because it uses TestUrlNamer which moves
  // it to a different domain.
  EXPECT_EQ(Encode(kTestDomain, "jm", "FUEwDOA7jh", kJsUrl1, "js"),
            scripts[0].url);
  ServeResourceFromManyContexts(scripts[0].url, kMinifiedJs1);

  EXPECT_EQ(Encode(kAlternateDomain, "jm", "Y1kknPfzVs", kJsUrl2, "js"),
            scripts[1].url);
  ServeResourceFromManyContexts(scripts[1].url, kMinifiedJs2);
}

TEST_F(JsCombineFilterTest, NotReallyStrict) {
  // https://github.com/apache/incubator-pagespeed-mod/issues/909
  GoogleString simple_rel_url =
      Encode("", "jc", "yGaVgS-ja4",
             MultiUrl(kPseudoStrictUrl1, kPseudoStrictUrl2), "js");
  const char kVar1[] = "mod_pagespeed_s8uoLecjQN";
  const char kVar2[] = "mod_pagespeed_oHli2SAs3Q";

  ValidateExpected(
      "not_strict",
      StrCat("<script src=", kPseudoStrictUrl1, "></script>",
             "<script src=", kPseudoStrictUrl2, "></script>"),
      StrCat("<script src=\"", simple_rel_url, "\"></script>", "<script>eval(",
             kVar1, ");</script>", "<script>eval(", kVar2, ");</script>"));
}

// Browsers read the content of <noscript>, <noembed> and <noframes> as text
// (<noscript> when scripts run): a script there is neither combined with the
// page's scripts nor combined over, whichever side of it they are.
TEST_F(JsCombineFilterTest, TextElementsAreBarriers) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    SCOPED_TRACE(tag);
    ValidateNoChanges(StrCat("text_first_", tag),
                      StrCat("<", tag, "><script src=", kJsUrl1, "></script></",
                             tag, "><script src=", kJsUrl2, "></script>"));
    ValidateNoChanges(
        StrCat("text_second_", tag),
        StrCat("<script src=", kJsUrl1, "></script><", tag,
               "><script src=", kJsUrl2, "></script></", tag, ">"));
  }
}

// The same scripts beside those elements are still combined.
TEST_F(JsCombineFilterTest, ScriptsBesideTextElementsAreCombined) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    SCOPED_TRACE(tag);
    Parse(StrCat("text_control_", tag),
          StrCat("<", tag, "><p>x</p></", tag, "><script src=", kJsUrl1,
                 "></script><script src=", kJsUrl2, "></script>"));
    EXPECT_NE(GoogleString::npos, output_buffer_.find("eval(")) << tag;
    output_buffer_.clear();
  }
}

// Various things that prevent combining
TEST_F(JsCombineFilterTest, TestBarriers) {
  ValidateNoChanges("noscript",
                    StrCat("<noscript><script src=", kJsUrl1, "></script>",
                           "</noscript><script src=", kJsUrl2, "></script>"));

  // inline scripts or scripts with random stuff inside
  ValidateNoChanges("non-inline", StrCat("<script src=", kJsUrl1, "></script>",
                                         "<script>code</script>"));

  ValidateNoChanges("content",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, ">code</script>"));

  // Languages
  ValidateNoChanges("tcl", StrCat("<script language=tcl src=", kJsUrl1,
                                  "></script>"
                                  "<script src=",
                                  kJsUrl2, "></script>"));

  ValidateNoChanges("tcl2", StrCat("<script language=tcl src=", kJsUrl1,
                                   "></script>"
                                   "<script language=tcl src=",
                                   kJsUrl2, "></script>"));

  ValidateNoChanges("tcl3", StrCat("<script src=", kJsUrl1,
                                   "></script>"
                                   "<script language=tcl src=",
                                   kJsUrl2, "></script>"));

  // Execution model
  ValidateNoChanges("exec", StrCat("<script src=", kJsUrl1,
                                   "></script>"
                                   "<script defer src=",
                                   kJsUrl2, "></script>"));

  // IE conditional comments
  ValidateNoChanges("iec", StrCat("<script src=", kJsUrl1, "></script>",
                                  "<!--[if IE]><![endif]-->",
                                  "<script src=", kJsUrl2, "></script>"));

  // Strict mode, with 2 different quote styles
  ValidateNoChanges("strict1",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kStrictUrl1, "></script>"));

  ValidateNoChanges("strict2",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kStrictUrl2, "></script>"));

  ValidateNoChanges("strict3", StrCat("<script src=", kStrictUrl1, "></script>",
                                      "<script src=", kJsUrl1, "></script>"));

  ValidateNoChanges("strict4", StrCat("<script src=", kStrictUrl2, "></script>",
                                      "<script src=", kJsUrl1, "></script>"));

  // UnsafeToRename, with plain and jquery syntax
  options()->ClearSignatureForTesting();
  options()->set_avoid_renaming_introspective_javascript(true);
  server_context()->ComputeSignature(options());
  ValidateNoChanges("introspective1",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kIntrospectiveUrl1, "></script>"));

  ValidateNoChanges("introspective2",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kIntrospectiveUrl2, "></script>"));

}

// A combined script runs from an eval in an element without its attributes, so
// its own URL is lost.
TEST_F(JsCombineFilterTest, ScriptThatMayUseItsAddressNotCombined) {
  options()->ClearSignatureForTesting();
  options()->set_avoid_renaming_introspective_javascript(true);
  server_context()->ComputeSignature(options());
  int i = 0;
  for (const char* script :
       {"var u = document.currentScript.src;",
        "var s = document.currentScript; var u = s.src;",
        "var u = (document.currentScript || last).src;",
        "var {src} = document.currentScript;",
        "var u = document.currentScript['src'];",
        "var i = document.currentScript.id;",
        "document.currentScript.parentNode.querySelector('script').src;",
        "import('./chunk.js');"}) {
    SCOPED_TRACE(script);
    const GoogleString url = StrCat("own", IntegerToString(++i), ".js");
    SimulateJsResource(url, script);
    ValidateNoChanges(url, StrCat("<script src=", kJsUrl1, "></script>",
                                  "<script src=", url, "></script>"));
  }
}

TEST_F(JsCombineFilterTest, HarmlessUseOfCurrentScriptCombined) {
  options()->ClearSignatureForTesting();
  options()->set_avoid_renaming_introspective_javascript(true);
  server_context()->ComputeSignature(options());
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  int i = 0;
  for (const char* script :
       {"f(document.currentScript.dataset.key);",
        "f(document.currentScript.getAttribute('data-key'));",
        "document.currentScript.parentNode.insertBefore(a, b);"}) {
    SCOPED_TRACE(script);
    const GoogleString url = StrCat("harmless", IntegerToString(++i), ".js");
    SimulateJsResource(url, script);
    scripts.clear();
    ParseUrl(StrCat(kTestDomain, "page", IntegerToString(i), ".html"),
             StrCat("<script src=", kJsUrl1, "></script>", "<script src=", url,
                    "></script>"));
    ASSERT_EQ(3, scripts.size());
    VerifyCombined(scripts[0], MultiUrl(kJsUrl1, url));
  }
}

// Module scripts act as a deliberate combination barrier: their isolated
// top-level scope, implicit strict mode, and deferred execution cannot be
// represented by the eval-based combination strategy.
TEST_F(JsCombineFilterTest, ModuleIsCombinationBarrier) {
  // Classic scripts on either side of a module are not combined across it,
  // and the module itself is untouched.
  ValidateNoChanges("module_barrier", StrCat("<script src=", kJsUrl1,
                                             "></script>"
                                             "<script type=\"module\" src=",
                                             kJsUrl2,
                                             "></script>"
                                             "<script src=",
                                             kJsUrl3, "></script>"));
}

// A script the origin does not label as JavaScript is never combined.
TEST_F(JsCombineFilterTest, OriginTypeNotScriptIsCombinationBarrier) {
  SetResponseWithDefaultHeaders("note.txt", kContentTypeText, kJsText1, 100);
  ValidateNoChanges("origin_type_barrier",
                    StrCat("<script src=", kJsUrl1,
                           "></script>"
                           "<script src=note.txt></script>"
                           "<script src=",
                           kJsUrl2, "></script>"));
  GoogleString content;
  EXPECT_FALSE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsUrl1, "note.txt"), "js"),
      &content));

  // The refused fetch must leave later pages with the same scripts intact.
  ValidateNoChanges("origin_type_barrier_after_fetch",
                    StrCat("<script src=", kJsUrl1,
                           "></script>"
                           "<script src=note.txt></script>"));
}

TEST_F(JsCombineFilterTest, ModulesNeverCombined) {
  ValidateNoChanges("modules_never_combined",
                    StrCat("<script type=\"module\" src=", kJsUrl1,
                           "></script>"
                           "<script type=\"module\" src=",
                           kJsUrl2, "></script>"));
}

TEST_F(JsCombineFilterTest, IntegrityIsCombinationBarrier) {
  // Combining stringifies each script into a variable inside a shared file
  // and deletes the original element along with its integrity= attribute,
  // silently discarding the author's SRI guarantee (the per-file hash could
  // never match the combined bytes anyway). An integrity-bearing classic
  // script must pass through untouched and act as a barrier: classic scripts
  // on either side of it are not combined across it.
  ValidateNoChanges("integrity_barrier",
                    StrCat("<script src=", kJsUrl1,
                           "></script>"
                           "<script src=",
                           kJsUrl2,
                           " integrity=\"sha384-x\"></script>"
                           "<script src=",
                           kJsUrl3, "></script>"));
}

TEST_F(JsCombineFilterTest, IntegrityScriptsNeverCombined) {
  // A script carrying integrity= must never enter a combination, however
  // the attribute name is capitalized. The capitalized-Integrity script
  // precedes two plain scripts, which still combine among themselves: if
  // the attribute-name match regressed to case-sensitive, the first script
  // would be missed and all three would combine into one partition.
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1,
                               " Integrity=\"sha384-x\"></script>"
                               "<script src=",
                               kJsUrl2,
                               "></script>"
                               "<script src=",
                               kJsUrl3, "></script>"));
  ASSERT_EQ(4, scripts.size());
  EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
  EXPECT_TRUE(scripts[0].text_content.empty());
  VerifyCombined(scripts[1], MultiUrl(kJsUrl2, kJsUrl3));
  VerifyUse(scripts[2], kJsUrl2);
  VerifyUse(scripts[3], kJsUrl3);
}

TEST_F(JsCombineFilterTest, ExtraAttributeScriptsNeverCombined) {
  // The combined element is a bare <script>, so a script carrying an
  // attribute the browser or the page acts on must never enter a
  // combination: nomodule would make a legacy bundle run in modern browsers,
  // and data-*, nonce, crossorigin, onload and onerror would vanish from the
  // page. The two plain scripts after it still combine among themselves.
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  for (const char* attribute :
       {"nomodule", "data-config=\"x\"", "crossorigin=anonymous", "nonce=n",
        "onload=\"f()\"", "onerror=\"f()\""}) {
    SCOPED_TRACE(attribute);
    scripts.clear();
    ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, " ", attribute,
                                 "></script>"
                                 "<script src=",
                                 kJsUrl2,
                                 "></script>"
                                 "<script src=",
                                 kJsUrl3, "></script>"));
    ASSERT_EQ(4, scripts.size());
    EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
    EXPECT_TRUE(scripts[0].text_content.empty());
    VerifyCombined(scripts[1], MultiUrl(kJsUrl2, kJsUrl3));
    VerifyUse(scripts[2], kJsUrl2);
    VerifyUse(scripts[3], kJsUrl3);
  }
}

TEST_F(JsCombineFilterTest, TypeAndCharsetScriptsCombined) {
  // Control: type and charset do not block combining.
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<script type=\"text/javascript\" src=", kJsUrl1,
                               " charset=\"utf-8\"></script>"
                               "<script src=",
                               kJsUrl2, " charset=\"utf-8\"></script>"));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
}

TEST_F(JsCombineFilterTest, IgnorableAttributeScriptsCombined) {
  // Control: id, language, class and the like change nothing about how the
  // combined code runs, and CMSes put them on nearly every script (e.g.
  // id="handle-js"), so they do not block combining.
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain,
           StrCat("<script id=\"a-js\" language=\"javascript\" src=", kJsUrl1,
                  " class=c data-cfasync=\"false\"></script>"
                  "<script src=",
                  kJsUrl2, " id=\"b-js\" fetchpriority=low></script>"));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
}

TEST_F(JsCombineFilterTest, IntegrityBarrierPartitionsCombination) {
  // The barrier partitions the combination but does not disable it: the
  // two classic scripts before an integrity-bearing script still combine,
  // and so do the two after it, while the barrier script itself passes
  // through untouched.
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1,
                               "></script>"
                               "<script src=",
                               kJsUrl2,
                               "></script>"
                               "<script src=",
                               kJsUrl3,
                               " integrity=\"sha384-x\"></script>"
                               "<script src=",
                               kJsUrl4,
                               "></script>"
                               "<script src=",
                               kPseudoStrictUrl1, "></script>"));
  ASSERT_EQ(7, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  EXPECT_EQ(GoogleString(kJsUrl3), scripts[3].url);
  EXPECT_TRUE(scripts[3].text_content.empty());
  VerifyCombined(scripts[4], MultiUrl(kJsUrl4, kPseudoStrictUrl1));
  VerifyUse(scripts[5], kJsUrl4);
  VerifyUse(scripts[6], kPseudoStrictUrl1);
}

// A script inside a <template> is inert (plain template) or runs as part of a
// shadow tree (declarative shadow root): it is never combined, and scripts on
// either side of the template are not combined across it.
TEST_F(JsCombineFilterTest, TemplateIsCombinationBarrier) {
  ValidateNoChanges("template_scripts",
                    StrCat("<template><script src=", kJsUrl1,
                           "></script>"
                           "<script src=",
                           kJsUrl2, "></script></template>"));
  ValidateNoChanges("shadow_root_scripts",
                    StrCat("<div><template shadowrootmode=open><script src=",
                           kJsUrl1,
                           "></script>"
                           "<script src=",
                           kJsUrl2, "></script></template></div>"));
  ValidateNoChanges("template_between_scripts",
                    StrCat("<script src=", kJsUrl1,
                           "></script>"
                           "<template><script src=",
                           kJsUrl2,
                           "></script></template>"
                           "<script src=",
                           kJsUrl3, "></script>"));
}

// The first combinable scripts being inside a template does not put the
// combined script there: the scripts after the template are combined, and the
// combination is written after the template.
TEST_F(JsCombineFilterTest, ScriptsAfterTemplateStillCombined) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<template shadowrootmode=open><script src=",
                               kJsUrl1,
                               "></script>"
                               "<script src=",
                               kJsUrl2,
                               "></script></template>"
                               "<script src=",
                               kJsUrl3,
                               "></script>"
                               "<script src=",
                               kJsUrl4, "></script>"));
  ASSERT_EQ(5, scripts.size());
  EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
  EXPECT_TRUE(scripts[0].text_content.empty());
  EXPECT_EQ(GoogleString(kJsUrl2), scripts[1].url);
  EXPECT_TRUE(scripts[1].text_content.empty());
  VerifyCombined(scripts[2], MultiUrl(kJsUrl3, kJsUrl4));
  VerifyUse(scripts[3], kJsUrl3);
  VerifyUse(scripts[4], kJsUrl4);
  const size_t template_end = output_buffer_.find("</template>");
  ASSERT_NE(GoogleString::npos, template_end);
  EXPECT_LT(template_end, output_buffer_.find(scripts[2].url));
}

// A template holding SVG <foreignObject> content: the scripts after the
// template are page scripts and are combined.
TEST_F(JsCombineFilterTest, ScriptsAfterTemplateWithForeignObjectCombined) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<template><svg><foreignObject><div>"
                               "<script src=",
                               kJsUrl1,
                               "></script></div></foreignObject></svg>"
                               "</template>"
                               "<script src=",
                               kJsUrl2,
                               "></script>"
                               "<script src=",
                               kJsUrl3, "></script>"));
  ASSERT_EQ(4, scripts.size());
  EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
  EXPECT_TRUE(scripts[0].text_content.empty());
  VerifyCombined(scripts[1], MultiUrl(kJsUrl2, kJsUrl3));
  VerifyUse(scripts[2], kJsUrl2);
  VerifyUse(scripts[3], kJsUrl3);
}

// When the </template> also closes SVG elements left open inside it, the
// page from that end tag on is passed through as it came in: the scripts
// after it are not combined.
TEST_F(JsCombineFilterTest, ScriptsAfterTemplateClosingForeignContentKept) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<template><svg><foreignObject><div>"
                               "<script src=",
                               kJsUrl1,
                               "></script></template>"
                               "<script src=",
                               kJsUrl2,
                               "></script>"
                               "<script src=",
                               kJsUrl3, "></script>"));
  ASSERT_EQ(1, scripts.size());
  EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
}

// The template check holds across a flush between the <template> start and
// its scripts.
TEST_F(JsCombineFilterTest, TemplateBarrierAcrossFlush) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText("<template shadowrootmode=open>");
  html_parse()->Flush();
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, "></script>"));
  html_parse()->ParseText("</template>");
  html_parse()->ParseText(StrCat("<script src=", kJsUrl3, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl4, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(5, scripts.size());
  EXPECT_EQ(GoogleString(kJsUrl1), scripts[0].url);
  EXPECT_EQ(GoogleString(kJsUrl2), scripts[1].url);
  VerifyCombined(scripts[2], MultiUrl(kJsUrl3, kJsUrl4));
  VerifyUse(scripts[3], kJsUrl3);
  VerifyUse(scripts[4], kJsUrl4);
}

// Make sure that rolling back a <script> that has both a source and inline data
// out of the combination works even when we have more than one filter involved.
// This used to crash under async flow.
TEST_F(JsFilterAndCombineFilterTest, TestScriptInlineTextRollback) {
  ValidateExpected(
      "rollback1",
      StrCat("<script src=", kJsUrl1, "></script>", "<script src=", kJsUrl2,
             ">TEXT HERE</script>"),
      StrCat("<script src=", Encode("", "jm", "FUEwDOA7jh", kJsUrl1, "js"), ">",
             "</script>",
             "<script src=", Encode("", "jm", "Y1kknPfzVs", kJsUrl2, "js"), ">",
             "TEXT HERE</script>"));
}

// Things between scripts that should not prevent combination
TEST_F(JsCombineFilterTest, TestNonBarriers) {
  StringVector combined_url = MultiUrl(kJsUrl1, kJsUrl2);

  // Intervening text
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain,
           StrCat("<script src=", kJsUrl1, "></script>", "some text",
                  "<script src=", kJsUrl2, "></script>"));

  // This should produce 3 script elements, with the first one referring to
  // the combination, and the second and third using eval.
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], combined_url);
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);

  // Same thing with other tags, even nested.
  scripts.clear();
  ParseUrl(kTestDomain, StrCat("<s><script src=", kJsUrl1, "></script></s>",
                               "<div>block</div><!-- comment -->",
                               "<b><script src=", kJsUrl2, "></script></b>"));

  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], combined_url);
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);

  // Whitespace inside scripts is OK.
  scripts.clear();
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, ">       </script>",
                               "<div>block</div>", "<b><script src=", kJsUrl2,
                               ">\t</script></b>"));

  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], combined_url);
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
}

// Flush in the middle of first one will not prevent us from combining it.
TEST_F(JsCombineFilterTest, TestFlushMiddle1) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, ">"));
  html_parse()->Flush();
  html_parse()->ParseText("</script>");
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl3, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(4, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2, kJsUrl3));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  VerifyUse(scripts[3], kJsUrl3);
}

// Flush in the middle of a second tag - the flush will just spit out the
// first script tag, and we'll hold back the second one till after we
// see the "</script>", which will then be combined with the third.
TEST_F(JsCombineFilterTest, TestFlushMiddle2) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, ">"));
  html_parse()->Flush();
  html_parse()->ParseText("</script>");
  html_parse()->ParseText(StrCat("<script src=", kJsUrl3, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(4, scripts.size());
  EXPECT_STREQ(kJsUrl1, scripts[0].url);
  VerifyCombined(scripts[1], MultiUrl(kJsUrl2, kJsUrl3));
  VerifyUse(scripts[2], kJsUrl2);
  VerifyUse(scripts[3], kJsUrl3);
}

// Flush in the middle of a third tag -- first two should be combined.
TEST_F(JsCombineFilterTest, TestFlushMiddle3) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, "></script>"));
  html_parse()->Flush();
  html_parse()->ParseText(StrCat("<script src=", kJsUrl3, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(4, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  EXPECT_EQ(kJsUrl3, scripts[3].url);
}

// Make sure we honor <base> properly.
// Note: this test relies on <base> tag implicitly authorizing things,
// which we may wish to change in the future.
TEST_F(JsCombineFilterTest, TestBase) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain,
           StrCat("<base href=", other_domain_, ">", "<script src=", kJsUrl1,
                  "></script>"
                  "<script src=",
                  kJsUrl2, "></script>"));
  ASSERT_EQ(3, scripts.size());
  VerifyCombinedOnDomain(other_domain_, other_domain_, scripts[0],
                         MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUseOnDomain(other_domain_, scripts[1], kJsUrl1);
  VerifyUseOnDomain(other_domain_, scripts[2], kJsUrl2);
}

// Make sure we check for cross-domain rejections.
TEST_F(JsCombineFilterTest, TestCrossDomainReject) {
  ValidateNoChanges("xd",
                    StrCat("<script src=", other_domain_, kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, "></script>"));

  ValidateNoChanges(
      "xd.2", StrCat("<script src=", other_domain_, kJsUrl1, "></script>",
                     "<script src=", other_domain_, kJsUrl2, "></script>"));

  ValidateNoChanges(
      "xd.3", StrCat("<script src=", kJsUrl1, "></script>",
                     "<script src=", other_domain_, kJsUrl2, "></script>"));
}

// Make sure we check for cross-domain rejections even when
// inline_unauthorized_resources is set to true.
TEST_F(JsCombineFilterTest, TestCrossDomainRejectUnauthEnabled) {
  options()->ClearSignatureForTesting();
  options()->AddInlineUnauthorizedResourceType(semantic_type::kScript);
  server_context()->ComputeSignature(options());
  ValidateNoChanges("xd",
                    StrCat("<script src=", other_domain_, kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, "></script>"));

  ValidateNoChanges(
      "xd.2", StrCat("<script src=", other_domain_, kJsUrl1, "></script>",
                     "<script src=", other_domain_, kJsUrl2, "></script>"));

  ValidateNoChanges(
      "xd.3", StrCat("<script src=", kJsUrl1, "></script>",
                     "<script src=", other_domain_, kJsUrl2, "></script>"));
}

// Validate that we can recover a combination after a cross-domain rejection
TEST_F(JsCombineFilterTest, TestCrossDomainRecover) {
  ASSERT_TRUE(AddDomain(other_domain_));

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  // 2 scripts on main domain --- should be combined with each other
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, "></script>"));
  // 2 scripts on other domain --- should be combined with each other
  html_parse()->ParseText(
      StrCat("<script src=", other_domain_, kJsUrl1, "></script>"));
  html_parse()->ParseText(
      StrCat("<script src=", other_domain_, kJsUrl2, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(6, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);

  VerifyCombinedOnDomain(kTestDomain, other_domain_, scripts[3],
                         MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUseOnDomain(other_domain_, scripts[4], kJsUrl1);
  VerifyUseOnDomain(other_domain_, scripts[5], kJsUrl2);
}

TEST_F(JsCombineFilterTest, TestCombineStats) {
  Variable* num_reduced =
      statistics()->GetVariable(JsCombineFilter::kJsFileCountReduction);
  EXPECT_EQ(0, num_reduced->Get());

  // Now combine 3 files into one.
  ParseUrl(kTestDomain, StrCat("<script src=", kJsUrl1, "></script>",
                               "<script src=", kJsUrl2, "></script>",
                               "<script src=", kJsUrl3, "></script>"));

  EXPECT_STREQ("jc", AppliedRewriterStringFromLog());
  EXPECT_EQ(2, num_reduced->Get());
}

TEST_F(JsCombineFilterTest, TestCombineShard) {
  // Make sure we produce consistent output when sharding/serving off a
  // different host.
  GoogleString path = Encode("", "jc", "0", MultiUrl(kJsUrl1, kJsUrl2), "js");

  GoogleString src1;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, path), &src1));

  const char kOtherDomain[] = "http://cdn.example.com/";
  SimulateJsResourceOnDomain(kOtherDomain, kJsUrl1, kJsText1);
  SimulateJsResourceOnDomain(kOtherDomain, kJsUrl2, kJsText2);

  GoogleString src2;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kOtherDomain, path), &src2));

  EXPECT_EQ(src1, src2);
}

TEST_F(JsCombineFilterTest, PartlyInvalidFetchCache) {
  // Regression test where a combination involving a 404 gets fetched,
  // and then the page is rewritten.  The fetch is answered without the
  // missing script and leaves nothing behind for the HTML path, which then
  // rewrites the page exactly as it would have without the fetch: the two
  // scripts that exist are combined and the missing one is left alone.
  SetFetchResponse404("404.js");
  SetResponseWithDefaultHeaders(kJsUrl1, kContentTypeJavascript, "var a;", 100);
  SetResponseWithDefaultHeaders(kJsUrl2, kContentTypeJavascript, "var b;", 100);
  EXPECT_TRUE(TryFetchResource(Encode(
      kTestDomain, "jc", "0", MultiUrl(kJsUrl1, kJsUrl2, "404.js"), "js")));

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain,
           StrCat("<script src=a.js></script>", "<script src=b.js></script>",
                  "<script src=404.js></script>"));
  ASSERT_EQ(4, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  EXPECT_EQ("404.js", scripts[3].url);
}

// Issue #791: once the cache no longer holds a combined script, an input the
// server cannot fetch at that moment must not turn the whole combined URL into
// a 404. The scripts that can be fetched are served; the missing one is
// declared empty, so the page's eval() of it does nothing instead of throwing.
// The response has a short private lifetime, and the full combination comes
// back once the input can be fetched again.
TEST_F(JsCombineFilterTest, FetchAfterCacheLossWithUnavailableInput) {
  const char kJsX[] = "x.js";
  const char kJsY[] = "y.js";
  const char kJsZ[] = "z.js";
  SetResponseWithDefaultHeaders(kJsX, kContentTypeJavascript, "var x;", 300);
  SetResponseWithDefaultHeaders(kJsY, kContentTypeJavascript, "var y;", 300);
  SetResponseWithDefaultHeaders(kJsZ, kContentTypeJavascript, "var z;", 300);
  const GoogleString js_url =
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsX, kJsY, kJsZ), "js");
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(js_url, &full));
  // Three "var <name> = <code>;" lines, y's in the middle.
  const GoogleString y_code = " = \"var y;\";\n";
  const size_t y_pos = full.find(y_code);
  ASSERT_NE(GoogleString::npos, y_pos);
  ASSERT_NE(GoogleString::npos, full.find("\"var x;\""));
  ASSERT_NE(GoogleString::npos, full.find("\"var z;\""));
  GoogleString expected_partial = full;
  expected_partial.replace(y_pos, y_code.size(), " = \"\";\n");

  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kJsY));
  GoogleString js_out;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(js_url, &js_out, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_EQ(expected_partial, js_out);
  EXPECT_FALSE(headers.IsProxyCacheable());
  EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));

  lru_cache()->Clear();
  SetResponseWithDefaultHeaders(kJsY, kContentTypeJavascript, "var y;", 300);
  js_out.clear();
  ASSERT_TRUE(FetchResourceUrl(js_url, &js_out));
  EXPECT_EQ(full, js_out);
}

// The same with inputs that are themselves optimized resources, as in URLs
// that older versions put in pages (see ReconstructNoTimeout): the script
// that cannot be fetched is declared under the name the page evaluates,
// which comes from the URL the combination names, not from the failed
// rebuild of that input.
TEST_F(JsFilterAndCombineFilterTest,
       FetchChainedCombinationWithUnavailableInput) {
  const GoogleString url = Encode(kTestDomain, "jc", "FA3Pqioukh",
                                  MultiUrl("a.js.pagespeed.jm.FUEwDOA7jh.js",
                                           "b.js.pagespeed.jm.Y1kknPfzVs.js"),
                                  "js");
  const char kLegacyVar1[] = "mod_pagespeed_S$0tgbTH0O";
  const char kLegacyVar2[] = "mod_pagespeed_ose8Vzgyj9";
  GoogleString full;
  ASSERT_TRUE(FetchResourceUrl(url, &full));
  ASSERT_NE(GoogleString::npos, full.find(StrCat("var ", kLegacyVar1, " = ")));
  ASSERT_NE(GoogleString::npos, full.find(StrCat("var ", kLegacyVar2, " = ")));

  lru_cache()->Clear();
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, kJsUrl2));
  GoogleString partial;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(url, &partial, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_NE(GoogleString::npos,
            partial.find(StrCat("var ", kLegacyVar1, " = ")));
  EXPECT_NE(GoogleString::npos,
            partial.find(StrCat("var ", kLegacyVar2, " = \"\";\n")));
  EXPECT_FALSE(headers.IsProxyCacheable());
}

// A page rewritten by an older version names a minified script inside the
// combination (jm inside jc) and evaluates it under a name derived from that
// URL. When the rebuild of the minified script falls back to the unoptimized
// original (here because minifying it no longer saves anything, so the
// rebuild serves the original), the original has another content hash; the
// combination must still declare the script under the name the page
// evaluates, or the page's eval() throws a ReferenceError.
TEST_F(JsFilterAndCombineFilterTest, FetchChainedCombinationWithFallbackInput) {
  const GoogleString url =
      Encode(kTestDomain, "jc", "0",
             MultiUrl("a.js.pagespeed.jm.FUEwDOA7jh.js", kJsUrl2), "js");
  // The names an older page evaluates (see ReconstructNoTimeout).
  const char kLegacyVar1[] = "mod_pagespeed_S$0tgbTH0O";
  const char kVar2[] = "mod_pagespeed_dzsx6RqvJJ";

  // Already minimal: the rebuild of a.js.pagespeed.jm falls back to the
  // unoptimized original.
  SimulateJsResource(kJsUrl1, "var a=1;");

  GoogleString out;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(url, &out, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  EXPECT_EQ(StrCat("var ", kLegacyVar1, " = \"var a=1;\";\n", "var ", kVar2,
                   " = ", kMinifiedEscapedJs2, ";\n"),
            out);
  // Not what the URL names, so not publicly cacheable.
  EXPECT_FALSE(headers.IsProxyCacheable());
}

// The same when the script's content changed since the page was rewritten:
// the rebuilt input has a new hash, and the page still evaluates the name
// from the URL it has.
TEST_F(JsFilterAndCombineFilterTest, FetchChainedCombinationWithChangedInput) {
  const GoogleString url = Encode(kTestDomain, "jc", "0",
                                  MultiUrl("a.js.pagespeed.jm.FUEwDOA7jh.js",
                                           "b.js.pagespeed.jm.Y1kknPfzVs.js"),
                                  "js");
  const char kLegacyVar1[] = "mod_pagespeed_S$0tgbTH0O";
  const char kLegacyVar2[] = "mod_pagespeed_ose8Vzgyj9";
  SimulateJsResource(kJsUrl1, "// changed\nvar a=1;");

  GoogleString out;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(url, &out, &headers));
  EXPECT_EQ(StrCat("var ", kLegacyVar1, " = \"var a=1;\";\n", "var ",
                   kLegacyVar2, " = ", kMinifiedEscapedJs2, ";\n"),
            out);
  // Not what the URL names, so not publicly cacheable.
  EXPECT_FALSE(headers.IsProxyCacheable());
}

// A page rewritten by this version evaluates the names the fetched
// combination declares after a cache loss.
TEST_F(JsFilterAndCombineFilterTest, PageNamesMatchFetchedCombination) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, TestHtml());
  ASSERT_EQ(3, scripts.size());
  const GoogleString url =
      GoogleUrl(GoogleUrl(kTestDomain), scripts[0].url).Spec().as_string();
  const GoogleString eval1 = scripts[1].text_content;
  const GoogleString eval2 = scripts[2].text_content;
  ASSERT_TRUE(StringPiece(eval1).starts_with("eval("));
  ASSERT_TRUE(StringPiece(eval2).starts_with("eval("));
  const GoogleString var1 = eval1.substr(5, eval1.size() - 7);
  const GoogleString var2 = eval2.substr(5, eval2.size() - 7);

  lru_cache()->Clear();
  GoogleString out;
  ASSERT_TRUE(FetchResourceUrl(url, &out));
  EXPECT_EQ(StrCat("var ", var1, " = ", kMinifiedEscapedJs1, ";\n", "var ",
                   var2, " = ", kMinifiedEscapedJs2, ";\n"),
            out);
}

// Checks that a fetched combination is only lines of the form
// var <identifier> = <string literal>;
static void ExpectOnlyNamesAndLiterals(StringPiece out) {
  StringPieceVector lines;
  SplitStringPieceToVector(out, "\n", &lines, true /* omit empty */);
  EXPECT_FALSE(lines.empty());
  for (StringPiece line : lines) {
    ASSERT_TRUE(line.starts_with("var mod_pagespeed_")) << line;
    size_t name_end = line.find(" = ");
    ASSERT_NE(StringPiece::npos, name_end) << line;
    for (char c : line.substr(4, name_end - 4)) {
      EXPECT_TRUE(IsAsciiAlphaNumeric(c) || c == '_' || c == '$') << line;
    }
    StringPiece literal = line.substr(name_end + 3);
    ASSERT_GE(literal.size(), 3u) << line;
    const char quote = literal[0];
    ASSERT_TRUE(quote == '"' || quote == '\'') << line;
    ASSERT_TRUE(literal.ends_with(";")) << line;
    ASSERT_EQ(quote, literal[literal.size() - 2]) << line;
    literal = literal.substr(1, literal.size() - 3);
    for (size_t i = 0; i < literal.size(); ++i) {
      if (literal[i] == '\\') {
        ++i;  // An escape: the next character is part of it.
        continue;
      }
      EXPECT_NE(quote, literal[i]) << line;
      EXPECT_NE('\r', literal[i]) << line;
    }
  }
}

// Input URLs come from the requested combined URL, which the client
// chooses. Whatever they contain, the combination's text is only hashed
// identifiers and escaped string literals.
TEST_F(JsCombineFilterTest, HostileInputUrlsYieldOnlyNamesAndLiterals) {
  // The test encoder takes no '/', so "</script" is spelled with %2F.
  const char kHostile1[] = "q\"u'o\\te<%2Fscript>\n.js";
  const char kHostile2[] = "x<%2Fscript><script>alert(1).js";
  const GoogleString url = Encode(
      kTestDomain, "jc", "0", MultiUrl(kHostile1, kJsUrl2, kHostile2), "js");
  // One cannot be fetched; serve the other, under whatever URL the requested
  // name resolves to.
  const GoogleString hostile1_url =
      GoogleUrl(GoogleUrl(kTestDomain), kHostile1).Spec().as_string();
  SimulateJsResourceOnDomain("", hostile1_url, "var unused;");
  mock_url_fetcher()->SetResponseFailure(hostile1_url);
  SimulateJsResource(
      GoogleUrl(GoogleUrl(kTestDomain), kHostile2).PathAndLeaf().substr(1),
      "var h = \"</script><script>\\\"\";\n");
  GoogleString out;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(url, &out, &headers));
  EXPECT_EQ(HttpStatus::kOK, headers.status_code());
  // One line per input, the served one with its code in it.
  EXPECT_EQ(3, std::count(out.begin(), out.end(), '\n')) << out;
  EXPECT_NE(GoogleString::npos, out.find("var h =")) << out;
  ExpectOnlyNamesAndLiterals(out);
}

// A combination served without some of its inputs is always private.
TEST_F(JsCombineFilterTest, PartialAnswerIsPrivateUnderItsOwnHash) {
  SetResponseWithDefaultHeaders("pa.js", kContentTypeJavascript, "var pa;",
                                300);
  SetResponseWithDefaultHeaders("pb.js", kContentTypeJavascript, "var pb;",
                                300);
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, "pb.js"));
  GoogleString partial;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl("pa.js", "pb.js"), "js"),
      &partial));

  lru_cache()->Clear();
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(
      FetchResourceUrl(Encode(kTestDomain, "jc", hasher()->Hash(partial),
                              MultiUrl("pa.js", "pb.js"), "js"),
                       &content, &headers));
  EXPECT_EQ(partial, content);
  EXPECT_FALSE(headers.IsProxyCacheable());
  EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_FALSE(headers.HasValue(HttpAttributes::kCacheControl, "immutable"));
}

TEST_F(JsCombineFilterTest, PartialAnswerIsPrivateWithPublicInputs) {
  ResponseHeaders public_js;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &public_js);
  public_js.SetCacheControlPublic();
  public_js.ComputeCaching();
  SetFetchResponse(StrCat(kTestDomain, "qa.js"), public_js, "var qa;");
  SetFetchResponse(StrCat(kTestDomain, "qb.js"), public_js, "var qb;");
  mock_url_fetcher()->SetResponseFailure(StrCat(kTestDomain, "qb.js"));
  GoogleString content;
  ResponseHeaders headers;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl("qa.js", "qb.js"), "js"),
      &content, &headers));
  EXPECT_FALSE(headers.IsProxyCacheable());
  EXPECT_TRUE(headers.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_FALSE(headers.HasValue(HttpAttributes::kCacheControl, "public"));
  EXPECT_FALSE(headers.HasValue(HttpAttributes::kCacheControl, "immutable"));
}

// A script that is gone for good stops being combined once what the server
// knows about it expires: pages rewritten after that no longer reference the
// old combined URL. Until then (the input's cache lifetime, counted from when
// the server last fetched it) pages keep referencing it, and a fetch of it
// after cache loss is answered by the partial fallback.
TEST_F(JsCombineFilterTest, GoneInputStopsBeingCombinedAfterItsTtl) {
  const int64 kTtlSec = 100;
  SetResponseWithDefaultHeaders("ga.js", kContentTypeJavascript, "var ga;",
                                kTtlSec);
  SetResponseWithDefaultHeaders("gb.js", kContentTypeJavascript, "var gb;",
                                kTtlSec);
  const GoogleString html =
      "<script src=ga.js></script><script src=gb.js></script>";
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, html);
  ASSERT_EQ(3, scripts.size());
  const GoogleString old_combined = scripts[0].url;
  ASSERT_NE(GoogleString::npos, old_combined.find(".pagespeed.jc."));

  SetFetchResponse404("gb.js");
  int64 gone_after_sec = -1;
  for (int64 t = 10; t <= 3 * kTtlSec; t += 10) {
    AdvanceTimeMs(10 * Timer::kSecondMs);
    scripts.clear();
    ParseUrl(kTestDomain, html);
    if (output_buffer_.find(old_combined) == GoogleString::npos) {
      gone_after_sec = t;
      break;
    }
  }
  ASSERT_LT(0, gone_after_sec) << "old combined URL still emitted";
  EXPECT_LE(gone_after_sec, kTtlSec + 10);
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ("ga.js", scripts[0].url);
  EXPECT_EQ("gb.js", scripts[1].url);
}

TEST_F(JsCombineFilterTest, FetchWithNoInputsIsRefused) {
  // A combined-resource URL whose name lists no inputs has nothing to
  // reconstruct from; it must be refused before it reaches the combiner.
  EXPECT_FALSE(TryFetchResource(Encode(kTestDomain, "jc", "0", "", "js")));
}

TEST_F(JsCombineFilterTest, FetchResultDoesNotDecideHtmlCombination) {
  // PartitionImpl() does not combine a strict-mode script with another one.
  // A fetch of that combination is still served, but it must leave the
  // rewriting of a page with the same two scripts to PartitionImpl().
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsUrl1, kStrictUrl1), "js"),
      &content));
  EXPECT_NE(GoogleString::npos, content.find("use strict"));
  ValidateNoChanges("strict_after_fetch",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kStrictUrl1, "></script>"));
}

TEST_F(JsCombineFilterTest, CharsetDetermination) {
  GoogleString x_js_url = "x.js";
  GoogleString y_js_url = "y.js";
  GoogleString z_js_url = "z.js";
  const char x_js_body[] = "var x;";
  const char y_js_body[] = "var y;";
  const char z_js_body[] = "var z;";
  GoogleString bom_body = StrCat(kUtf8Bom, y_js_body);

  // x.js has no charset header nor a BOM.
  // y.js has no charset header but has a BOM.
  // z.js has a charset header but no BOM.
  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, x_js_url), default_header, x_js_body);
  SetFetchResponse(StrCat(kTestDomain, y_js_url), default_header, bom_body);
  default_header.MergeContentType("text/javascript; charset=iso-8859-1");
  SetFetchResponse(StrCat(kTestDomain, z_js_url), default_header, z_js_body);

  ResourcePtr x_js_resource(CreateResource(kTestDomain, x_js_url));
  ResourcePtr y_js_resource(CreateResource(kTestDomain, y_js_url));
  ResourcePtr z_js_resource(CreateResource(kTestDomain, z_js_url));
  EXPECT_TRUE(ReadIfCached(x_js_resource));
  EXPECT_TRUE(ReadIfCached(y_js_resource));
  EXPECT_TRUE(ReadIfCached(z_js_resource));

  StringPiece result;
  const StringPiece kUsAsciiCharset("us-ascii");

  // Nothing set: charset should be empty.
  result = RewriteFilter::GetCharsetForScript(x_js_resource.get(), "", "");
  EXPECT_TRUE(result.empty());

  // Only the containing charset is set.
  result = RewriteFilter::GetCharsetForScript(x_js_resource.get(), "",
                                              kUsAsciiCharset);
  EXPECT_STREQ(result, kUsAsciiCharset);

  // The containing charset is trumped by the resource's BOM.
  result = RewriteFilter::GetCharsetForScript(y_js_resource.get(), "",
                                              kUsAsciiCharset);
  EXPECT_STREQ("utf-8", result);

  // The resource's BOM is trumped by the element's charset attribute.
  result = RewriteFilter::GetCharsetForScript(y_js_resource.get(), "gb",
                                              kUsAsciiCharset);
  EXPECT_STREQ("gb", result);

  // The element's charset attribute is trumped by the resource's header.
  result = RewriteFilter::GetCharsetForScript(z_js_resource.get(), "gb",
                                              kUsAsciiCharset);
  EXPECT_STREQ("iso-8859-1", result);
}

TEST_F(JsCombineFilterTest, AllDifferentCharsets) {
  GoogleString html_url = StrCat(kTestDomain, "bom.html");
  GoogleString a_js_url = kJsUrl1;
  GoogleString b_js_url = kJsUrl2;
  GoogleString c_js_url = kJsUrl3;
  GoogleString d_js_url = kJsUrl4;
  const char a_js_body[] = "var a;";
  const char b_js_body[] = "var b;";
  const char c_js_body[] = "var c;";
  const char d_js_body[] = "var d;";
  GoogleString bom_body = StrCat(kUtf8Bom, c_js_body);

  // a.js has no charset header nor BOM nor an attribute: use the page.
  // b.js has no charset header nor a BOM but has an attribute: use the attr.
  // c.js has no charset header nor attribute but has a BOM: use the BOM.
  // d.js has a charset header but no BOM nor attribute: use the charset.
  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, a_js_url), default_header, a_js_body);
  SetFetchResponse(StrCat(kTestDomain, b_js_url), default_header, b_js_body);
  SetFetchResponse(StrCat(kTestDomain, c_js_url), default_header, bom_body);
  default_header.MergeContentType("text/javascript; charset=iso-8859-1");
  SetFetchResponse(StrCat(kTestDomain, d_js_url), default_header, d_js_body);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  GoogleString input_buffer =
      "<head>\n"
      "  <meta charset=\"gb\">\n"
      "  <script src=a.js></script>"
      "  <script src=b.js charset=us-ascii></script>"
      "  <script src=c.js></script>"
      "  <script src=d.js></script>"
      "</head>\n";
  ParseUrl(html_url, input_buffer);

  // This should leave the same 4 original scripts.
  EXPECT_EQ(4, scripts.size());
  EXPECT_EQ(kJsUrl1, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);
  EXPECT_EQ(kJsUrl3, scripts[2].url);
  EXPECT_EQ(kJsUrl4, scripts[3].url);
}

// The reason a script is not combined is logged.  The charsets in it come
// from the page and are escaped, so the message stays one line.
TEST_F(JsCombineFilterTest, CharsetMismatchReasonEscapedInLog) {
  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, kJsUrl1), default_header, "var a;");
  SetFetchResponse(StrCat(kTestDomain, kJsUrl2), default_header, "var b;");

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(StrCat(kTestDomain, "charset.html"),
           StrCat("<script src=", kJsUrl1, " charset=utf-8></script>",
                  "<script src=", kJsUrl2,
                  " charset=\"iso-8859-1&#10;second\"></script>"));
  EXPECT_EQ(2, scripts.size());

  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_NE(GoogleString::npos, messages.find("file is iso-8859-1\\nsecond"))
      << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("\nIsecond")) << messages;
}

// A combination is decided by the charset known at hand-off: a <meta charset>
// in a later flush window does not change the decision for scripts handed off
// before it. Here a.js names its charset and b.js takes the page's, which is
// not known yet when they are handed off.
TEST_F(JsCombineFilterTest,
       CharsetFromLaterFlushWindowDoesNotReachCombination) {
  const GoogleString scripts_html =
      StrCat("<script src=", kJsUrl1, " charset=us-ascii></script>",
             "<script src=", kJsUrl2, "></script>");
  const char kMeta[] = "<meta charset=\"us-ascii\">";

  // The fetches, and so the partitioning, complete only after the whole page
  // has been parsed.
  SetupWaitFetcher();
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText(StrCat("<head>", scripts_html));
  html_parse()->Flush();
  html_parse()->ParseText(StrCat(kMeta, "</head>"));
  html_parse()->FinishParse();
  CallFetcherCallbacks();

  // The decision is in the metadata cache now. A page with the same scripts
  // and no charset gets it: the two do not match there either, so they stay
  // apart. Had the partitioning seen the late <meta>, they would be combined.
  scripts.clear();
  ClearStats();
  Parse("no_page_charset", StrCat("<head>", scripts_html, "</head>"));
  // The cached decision was used: no metadata cache miss and no fetch.
  EXPECT_EQ(0,
            server_context()->rewrite_stats()->cached_output_misses()->Get());
  EXPECT_EQ(0, counting_url_async_fetcher()->fetch_count());
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kJsUrl1, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);

  // With the <meta> in the same flush window as the scripts, they match and
  // are combined.
  lru_cache()->Clear();
  scripts.clear();
  const GoogleString meta_first_html =
      StrCat("<head>", kMeta, scripts_html, "</head>");
  Parse("meta_first_fetch", meta_first_html);
  CallFetcherCallbacks();
  scripts.clear();
  Parse("meta_first", meta_first_html);
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
}

// Two pages in different charsets reference the same scripts. a.js names its
// charset and b.js takes the page's, so they match on one page and not on the
// other. Whichever page is rewritten first, each page gets its own decision:
// it is not carried from one page to the other through the metadata cache.
TEST_F(JsCombineFilterTest, PagesInDifferentCharsetsDoNotShareDecision) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  const GoogleString scripts_html =
      StrCat("<script src=", kJsUrl1, " charset=iso-8859-1></script>",
             "<script src=", kJsUrl2, "></script>");
  const GoogleString latin1_page =
      StrCat("<head><meta charset=\"iso-8859-1\">", scripts_html, "</head>");
  const GoogleString utf8_page =
      StrCat("<head><meta charset=\"utf-8\">", scripts_html, "</head>");

  Parse("latin1_first", latin1_page);
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  scripts.clear();
  Parse("utf8_second", utf8_page);
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kJsUrl1, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);

  lru_cache()->Clear();
  scripts.clear();
  Parse("utf8_first", utf8_page);
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kJsUrl1, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);
  scripts.clear();
  Parse("latin1_second", latin1_page);
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
}

// Each script is wrapped in a string literal escaped byte by byte, and the
// combination is decoded in the page's charset. In Big5 the character U+529F
// is the bytes A5 5C, whose second byte is also a backslash, so the escaper
// would change what the script means: a script in such a charset is not
// combined. ASCII scripts on the same page still are.
TEST_F(JsCombineFilterTest, NonAsciiScriptOnMultibytePageIsNotCombined) {
  const char kBig5Url[] = "big5.js";
  SimulateJsResource(kBig5Url, "var s = \"\xA5\x5Cn\"; var t = 1;");
  const char kBig5Page[] = "<head><meta charset=\"Big5\"></head>";

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(StrCat(kTestDomain, "big5.html"),
           StrCat(kBig5Page, "<script src=", kBig5Url, "></script>",
                  "<script src=", kJsUrl2, "></script>"));
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kBig5Url, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);

  scripts.clear();
  ParseUrl(StrCat(kTestDomain, "big5_ascii.html"),
           StrCat(kBig5Page, TestHtml()));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
}

// The reason a script is not combined is logged.  The charset in it comes
// from the page and is escaped, so the message stays one line.
TEST_F(JsCombineFilterTest, NonAsciiReasonEscapedInLog) {
  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, "na.js"), default_header,
                   "var s = \"caf\xC3\xA9\";");

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(StrCat(kTestDomain, "na.html"),
           StrCat("<script src=na.js charset=\"iso-8859-1&#10;second\">",
                  "</script>"));
  EXPECT_EQ(1, scripts.size());

  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_NE(GoogleString::npos,
            messages.find("non-ASCII iso-8859-1\\nsecond file"))
      << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("\nsecond")) << messages;
}

// A UTF-8 script is combined on a UTF-8 page, where none of its escaped bytes
// is part of a longer character, but not on a page in another charset or in
// none, which the browser then guesses.
TEST_F(JsCombineFilterTest, NonAsciiUtf8ScriptIsCombinedOnlyOnUtf8Page) {
  const char kUtf8Url[] = "utf8.js";
  SimulateJsResource(kUtf8Url, "var s = \"caf\xC3\xA9\"; var t = 1;");
  const GoogleString scripts_html =
      StrCat("<script src=", kUtf8Url, " charset=utf-8></script>",
             "<script src=", kJsUrl2, " charset=utf-8></script>");

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(StrCat(kTestDomain, "utf8.html"),
           StrCat("<head><meta charset=\"utf-8\"></head>", scripts_html));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kUtf8Url, kJsUrl2));
  VerifyUse(scripts[1], kUtf8Url);
  VerifyUse(scripts[2], kJsUrl2);

  scripts.clear();
  ParseUrl(StrCat(kTestDomain, "sjis.html"),
           StrCat("<head><meta charset=\"Shift_JIS\"></head>", scripts_html));
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kUtf8Url, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);

  scripts.clear();
  ParseUrl(StrCat(kTestDomain, "nocharset.html"), scripts_html);
  ASSERT_EQ(2, scripts.size());
  EXPECT_EQ(kUtf8Url, scripts[0].url);
  EXPECT_EQ(kJsUrl2, scripts[1].url);
}

// U+2028 and U+2029 are written as escapes in a combined file; other non-ASCII
// characters are copied.
TEST_F(JsCombineFilterTest, LineSeparatorsAreEscapedInCombinedFile) {
  const char kUrl[] = "separators.js";
  SimulateJsResource(kUrl,
                     "var s = \"a\xE2\x80\xA8"
                     "b\xE2\x80\xA9 caf\xC3\xA9\";");
  const GoogleString html_url = StrCat(kTestDomain, "separators.html");
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(html_url,
           StrCat("<head><meta charset=\"utf-8\"></head>", "<script src=", kUrl,
                  " charset=utf-8></script>", "<script src=", kJsUrl2,
                  " charset=utf-8></script>"));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kUrl, kJsUrl2));

  GoogleString combination;
  const GoogleUrl html_gurl(html_url);
  const GoogleUrl combined_url(html_gurl, scripts[0].url);
  ASSERT_TRUE(FetchResourceUrl(combined_url.Spec(), &combination));
  EXPECT_NE(
      GoogleString::npos,
      combination.find(" = 'var s = \"a\\u2028b\\u2029 caf\xC3\xA9\";';\n"))
      << combination;
}

TEST_F(JsCombineFilterTest, BomMismatch) {
  GoogleString html_url = StrCat(kTestDomain, "bom.html");
  GoogleString x_js_url = "x.js";
  GoogleString y_js_url = "y.js";

  // BOM documentation: http://www.unicode.org/faq/utf_bom.html
  const char x_js_body[] = "var x;";
  const char y_js_body[] = "var y;";
  GoogleString bom_body = StrCat(kUtf8Bom, y_js_body);

  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, x_js_url), default_header, x_js_body);
  SetFetchResponse(StrCat(kTestDomain, y_js_url), default_header, bom_body);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);

  // x.js will have an indeterminate charset: it's not in the resource headers,
  // nor the element's attribute, there's no BOM, and the HTML doesn't set it.
  GoogleString input_buffer(
      StrCat("<head>\n"
             "  <script src=x.js></script>\n",
             "  <script src=y.js></script>\n", "</head>\n"));
  ParseUrl(html_url, input_buffer);

  ASSERT_EQ(2, scripts.size());

  GoogleString input_buffer_reversed =
      "<head>\n"
      "  <script src=y.js></script>\n"
      "  <script src=x.js></script>\n"
      "</head>\n";
  scripts.clear();
  ParseUrl(html_url, input_buffer_reversed);
  ASSERT_EQ(2, scripts.size());
}

TEST_F(JsCombineFilterTest, EmbeddedBom) {
  // Test that we can combine 2 JS, one with a BOM and one without, and that
  // the BOM is retained in the combination.
  GoogleUrl html_url(StrCat(kTestDomain, "bom.html"));
  GoogleString x_js_url = "x.js";
  GoogleString y_js_url = "y.js";

  // BOM documentation: http://www.unicode.org/faq/utf_bom.html
  const char x_js_body[] = "var x;";
  const char y_js_body[] = "var y;";
  GoogleString bom_body = StrCat(kUtf8Bom, y_js_body);

  ResponseHeaders default_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_header);
  SetFetchResponse(StrCat(kTestDomain, x_js_url), default_header, x_js_body);
  SetFetchResponse(StrCat(kTestDomain, y_js_url), default_header, bom_body);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);

  // x.js now has a charset of utf-8 thanks to the meta tag.
  GoogleString input_buffer =
      "<head>\n"
      "  <meta charset=\"UTF-8\">\n"
      "  <script src=x.js></script>\n"
      "  <script src=y.js></script>\n"
      "</head>\n";
  ParseUrl(html_url.Spec(), input_buffer);

  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(x_js_url, y_js_url));
  VerifyUse(scripts[1], x_js_url);
  VerifyUse(scripts[2], y_js_url);

  GoogleString actual_combination;
  GoogleUrl output_url(html_url, scripts[0].url);
  EXPECT_TRUE(FetchResourceUrl(output_url.Spec(), &actual_combination));
  int bom_pos = actual_combination.find(kUtf8Bom);
  EXPECT_EQ(73, bom_pos);  // WARNING: MAGIC VALUE!

  GoogleString input_buffer_reversed =
      "<head>\n"
      "  <meta charset=\"UTF-8\">\n"
      "  <script src=y.js></script>\n"
      "  <script src=x.js></script>\n"
      "</head>\n";
  scripts.clear();
  ParseUrl(html_url.Spec(), input_buffer_reversed);
  actual_combination.clear();
  ASSERT_EQ(3UL, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(y_js_url, x_js_url));
  VerifyUse(scripts[1], y_js_url);
  VerifyUse(scripts[2], x_js_url);
  output_url.Reset(html_url, scripts[0].url);
  EXPECT_TRUE(FetchResourceUrl(output_url.Spec(), &actual_combination));
  bom_pos = actual_combination.find(kUtf8Bom);
  EXPECT_EQ(32, bom_pos);  // WARNING: MAGIC VALUE!
}

TEST_F(JsCombineFilterTest, EmbeddedBomReconstruct) {
  // Make sure we that BOMs are retained when reconstructing.
  const char kJsX[] = "x.js";
  const char kJsY[] = "y.js";
  const GoogleString kJsText = StrCat(kUtf8Bom, "var z;");
  SetResponseWithDefaultHeaders(kJsX, kContentTypeJavascript, kJsText, 300);
  SetResponseWithDefaultHeaders(kJsY, kContentTypeJavascript, kJsText, 300);
  GoogleString js_url =
      Encode(kTestDomain, "jc", "0", MultiUrl(kJsX, kJsY), "js");
  GoogleString js_min = StrCat("var mod_pagespeed_CpWSqUZO1U = \"", kJsText,
                               "\";\n"
                               "var mod_pagespeed_YdaXhTyTOx = \"",
                               kJsText, "\";\n");
  GoogleString js_out;
  EXPECT_TRUE(FetchResourceUrl(js_url, &js_out));
  EXPECT_EQ(js_min, js_out);
}

TEST_F(JsCombineFilterTest, TestMaxCombinedJsSize) {
  // Make sure we don't produce combined js resource bigger than the
  // max_combined_js_bytes().

  options()->ClearSignatureForTesting();
  options()->set_max_combined_js_bytes(STATIC_STRLEN(kJsText1) +
                                       STATIC_STRLEN(kJsText2));
  server_context()->ComputeSignature(options());

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText(StrCat("<script src=", kJsUrl1, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl2, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl3, "></script>"));
  html_parse()->ParseText(StrCat("<script src=", kJsUrl4, "></script>"));
  html_parse()->FinishParse();

  ASSERT_EQ(6, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  VerifyCombined(scripts[3], MultiUrl(kJsUrl3, kJsUrl4));
  VerifyUse(scripts[4], kJsUrl3);
  VerifyUse(scripts[5], kJsUrl4);
}

TEST_F(JsCombineFilterTest, CombinationStopsAtCacheableSize) {
  // Even when max_combined_js_bytes() does not bind, a combination stops at
  // the size that can be cached, which is also where a fetch of it would be
  // refused.
  const int kScriptBytes = 1000;
  GoogleString script =
      StrCat("var s = '", GoogleString(kScriptBytes - 12, 'x'), "';\n");
  ASSERT_EQ(kScriptBytes, script.size());
  SimulateJsResource("big1.js", script);
  SimulateJsResource("big2.js", script);
  SimulateJsResource("big3.js", script);
  http_cache()->set_max_cacheable_response_content_length(2 * kScriptBytes +
                                                          kScriptBytes / 2);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  SetupWriter();
  html_parse()->StartParse(kTestDomain);
  html_parse()->ParseText("<script src=big1.js></script>");
  html_parse()->ParseText("<script src=big2.js></script>");
  html_parse()->ParseText("<script src=big3.js></script>");
  html_parse()->FinishParse();

  ASSERT_EQ(4, scripts.size());
  VerifyCombined(scripts[0], MultiUrl("big1.js", "big2.js"));
  VerifyUse(scripts[1], "big1.js");
  VerifyUse(scripts[2], "big2.js");
  EXPECT_EQ("big3.js", scripts[3].url);
}

TEST_F(JsCombineFilterTest, NoCombineNoDeferAttribute) {
  ValidateNoChanges(
      "pagespeed_no_defer",
      StrCat("<script src=", kJsUrl1, " pagespeed_no_defer></script>",
             "<script src=", kJsUrl2, "></script>"));
}

TEST_F(JsCombineFilterTest, NoCombineDataNoDeferAttribute) {
  ValidateNoChanges(
      "data-pagespeed-no-defer",
      StrCat("<script src=", kJsUrl1, " data-pagespeed-no-defer></script>",
             "<script src=", kJsUrl2, "></script>"));
}

// SVG script elements are not HTML scripts, so they are not combined.
TEST_F(JsCombineFilterTest, NoCombineSvgScripts) {
  ValidateNoChanges("svg_scripts",
                    StrCat("<svg><script src=", kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, "></script></svg>"));
}

TEST_F(JsCombineFilterTest, PreserveUrlRelativity) {
  options()->ClearSignatureForTesting();
  options()->set_preserve_url_relativity(true);
  server_context()->ComputeSignature(options());

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  Parse("preserve_url_relativity", StrCat("<script src=", kJsUrl1,
                                          "></script>"
                                          "<script src=",
                                          kJsUrl2, "></script>"));

  ASSERT_EQ(3, scripts.size());  // Combine URL script + 2 eval scripts.
  StringPiece combine_url(scripts[0].url);
  EXPECT_TRUE(combine_url.starts_with("a.js+b.js.pagespeed.jc")) << combine_url;
}

TEST_F(JsCombineFilterTest, NoPreserveUrlRelativity) {
  options()->ClearSignatureForTesting();
  options()->set_preserve_url_relativity(false);
  server_context()->ComputeSignature(options());

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  Parse("preserve_url_relativity", StrCat("<script src=", kJsUrl1,
                                          "></script>"
                                          "<script src=",
                                          kJsUrl2, "></script>"));

  ASSERT_EQ(3, scripts.size());  // Combine URL script + 2 eval scripts.
  StringPiece combine_url(scripts[0].url);
  EXPECT_TRUE(combine_url.starts_with("http://test.com/a.js+b.js.pagespeed.jc"))
      << combine_url;
}

TEST_F(JsCombineFilterTest, LoadShedPartition) {
  // We want both primary and secondary contexts to use the same cache, as we'll
  // need to use secondary to look at results of primary.
  SetupSharedCache();

  // Arrange for partition to get canceled, by outright shutting down the
  // thread where it's supposed to run.
  server_context()->low_priority_rewrite_workers()->ShutDown();

  // That obviously results in no rewrites.
  ValidateNoChanges("pagespeed_load_shed",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, "></script>"));

  // Flip over to the alternate server, since we broke the primary one's
  // threads.
  SetActiveServer(kSecondary);

  // Need to re-enable stuff since the fixture only turned it on on primary.
  AddFilter(RewriteOptions::kCombineJavascript);

  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  Parse("pagespeed_try_again", StrCat("<script src=", kJsUrl1,
                                      "></script>"
                                      "<script src=",
                                      kJsUrl2, "></script>"));

  ASSERT_EQ(3, scripts.size());  // Combine URL script + 2 eval scripts.
  StringPiece combine_url(scripts[0].url);
  EXPECT_TRUE(combine_url.starts_with("a.js+b.js.pagespeed.jc")) << combine_url;
}

TEST_F(JsCombineFilterTest, IsLikelyStrictMode) {
  EXPECT_TRUE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(),
      "'some string';\n      \"use strict\""));

  EXPECT_TRUE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(),
      "'use strict'; function x() {}"));

  EXPECT_FALSE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(), "// 'use strict';"));

  EXPECT_TRUE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(), "// Comment \n'use strict';"));

  // Function is strict, but whole script is not.
  EXPECT_FALSE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(),
      "function x() {'use strict'; }"));

  // Shouldn't permit just random operators.
  EXPECT_FALSE(JsCombineFilter::IsLikelyStrictMode(
      server_context()->js_tokenizer_patterns(), "+ * ! 'use strict';"));
}

TEST_F(JsCombineFilterTest, HasTopLevelLexicalDeclaration) {
  const pagespeed::js::JsTokenizerPatterns* jstp =
      server_context()->js_tokenizer_patterns();
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, kLexicalConstText));
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, kLexicalLetText));
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, kLexicalClassText));
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "var a = 1;\nfunction g() {}\nconst b = 2;"));
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "if (x) { y(); }\nlet z;"));

  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, kNestedLexicalText));
  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "var const_ = 1; var letter = 'const x'; // let y\n/* class */"));
  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "(function() { const a = 1; })();"));
  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "var x = 1;"));
  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(jstp, ""));
  // "let" the tokenizer reports as a plain identifier.
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "async function f(){}let x=1;"));
  EXPECT_TRUE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "let \xCF\x80 = 3.14;"));
  EXPECT_FALSE(JsCombineFilter::HasTopLevelLexicalDeclaration(
      jstp, "o.let = 1; var p = {let: 2};"));
}

// A script that declares a top-level const/let/class used by a later script
// must stay a separate, uncombined script (issue 1887 of the archived
// upstream repository).
TEST_F(JsCombineFilterTest, TopLevelLexicalDeclarationsNotCombined) {
  ValidateNoChanges("const", StrCat("<script src=", kLexicalConstUrl,
                                    "></script><script src=", kUsesLexicalUrl,
                                    "></script>"));
  ValidateNoChanges("let", StrCat("<script src=", kLexicalLetUrl,
                                  "></script><script src=", kUsesLexicalUrl,
                                  "></script>"));
  ValidateNoChanges("class", StrCat("<script src=", kLexicalClassUrl,
                                    "></script><script src=", kUsesLexicalUrl,
                                    "></script>"));
  // Also when the declaring script is the second one.
  ValidateNoChanges("const_second",
                    StrCat("<script src=", kUsesLexicalUrl,
                           "></script><script src=", kLexicalConstUrl,
                           "></script>"));
}

// Scripts whose lexical declarations are nested still combine.
TEST_F(JsCombineFilterTest, NestedLexicalDeclarationsStillCombined) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain, StrCat("<script src=", kNestedLexicalUrl,
                               "></script><script src=", kJsUrl1,
                               "></script>"));
  ASSERT_EQ(3, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kNestedLexicalUrl, kJsUrl1));
  VerifyUse(scripts[1], kNestedLexicalUrl);
  VerifyUse(scripts[2], kJsUrl1);
}

TEST_F(JsCombineFilterTest, MapRewriteDomainAccrossDirs) {
  // Setup a MapRewriteDomain "CDN" with a subdir.
  const char kSubDir[] = "subdir/";
  options()->ClearSignatureForTesting();
  options()->WriteableDomainLawyer()->AddRewriteDomainMapping(
      StrCat(other_domain_, kSubDir), kTestDomain, message_handler());
  server_context()->ComputeSignature(options());
  SimulateJsResourceOnDomain(other_domain_, StrCat(kSubDir, kJsUrl1), kJsText1);
  SimulateJsResourceOnDomain(other_domain_, StrCat(kSubDir, kJsUrl2), kJsText2);

  const char kDataHash1[] = "K4w22M2i$3";
  const char kDataHash2[] = "4SWUiisZ$T";

  GoogleString combined_url =
      StrCat(other_domain_, kSubDir, "a.js+b.js.pagespeed.jc._Jdh1TSb0Z.js");

  ValidateExpected(
      "rewrite_subdir", TestHtml(),
      StrCat(StrCat("<script src=\"", combined_url, "\"></script>"),
             StrCat("<script>eval(mod_pagespeed_", kDataHash1, ");</script>"),
             StrCat("<script>eval(mod_pagespeed_", kDataHash2, ");</script>")));
  // Now make sure hashes on other domain match, on reconstruction.
  EXPECT_EQ(0, lru_cache()->num_deletes());
  lru_cache()->Delete(HttpCacheKey(combined_url));
  EXPECT_EQ(1, lru_cache()->num_deletes());  // deleted OK.
  lru_cache()->ClearStats();
  GoogleString combination_src;
  ASSERT_TRUE(FetchResourceUrl(combined_url, &combination_src));
  EXPECT_TRUE(combination_src.find(kDataHash1) != GoogleString::npos)
      << combination_src;
  EXPECT_TRUE(combination_src.find(kDataHash2) != GoogleString::npos)
      << combination_src;
  EXPECT_GT(lru_cache()->num_inserts(), 0);  // Actually did work.
}

TEST_F(JsCombineFilterTest, Csp) {
  // Can't use EnableDebug since fixture uses SoftEnableFilterForTesting.
  options()->ClearSignatureForTesting();
  options()->SoftEnableFilterForTesting(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src *\">";
  ValidateExpected(
      "csp",
      StrCat(kCsp, "<script src=", kJsUrl1, "></script>",
             "<script src=", kJsUrl2, "></script>"),
      StrCat(kCsp, "<script src=", kJsUrl1, "></script>",
             "<!--Not considering JS combining since CSP forbids eval or "
             "inline scripts-->",
             "<script src=", kJsUrl2, "></script>",
             "<!--Not considering JS combining since CSP forbids eval or "
             "inline scripts-->"));
}

TEST_F(JsCombineFilterTest, Csp2) {
  // Can't use EnableDebug since fixture uses SoftEnableFilterForTesting.
  options()->ClearSignatureForTesting();
  options()->SoftEnableFilterForTesting(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());

  // 'unsafe-eval' without 'unsafe-inline' permits eval() but forbids the
  // inline <script> bootstrap that combining replaces each original
  // <script src> with, so every bootstrap would be browser-blocked and the
  // combined scripts would silently never execute. Combining must not
  // happen: the originals are preserved.
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-eval'\">";
  ValidateExpected(
      "csp",
      StrCat(kCsp, "<script src=", kJsUrl1, "></script>",
             "<script src=", kJsUrl2, "></script>"),
      StrCat(kCsp, "<script src=", kJsUrl1, "></script>",
             "<!--Not considering JS combining since CSP forbids eval or "
             "inline scripts-->",
             "<script src=", kJsUrl2, "></script>",
             "<!--Not considering JS combining since CSP forbids eval or "
             "inline scripts-->"));
}

TEST_F(JsCombineFilterTest, Csp3) {
  // Can't use EnableDebug since fixture uses SoftEnableFilterForTesting.
  options()->ClearSignatureForTesting();
  options()->SoftEnableFilterForTesting(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());

  // With both 'unsafe-eval' and 'unsafe-inline', combining works.
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-eval' 'unsafe-inline'\">";
  ValidateExpected(
      "csp",
      StrCat(kCsp, "<script src=", kJsUrl1, "></script>",
             "<script src=", kJsUrl2, "></script>"),
      StrCat(kCsp,
             "<script src=\"a.js+b.js.pagespeed.jc.TauKORScvb.js\"></script>",
             "<script>eval(mod_pagespeed_KecOGCIjKt);</script>",
             "<script>eval(mod_pagespeed_dzsx6RqvJJ);</script>"));
}

// A script carrying only one of the IE-proprietary for/event attributes
// must not execute at all per HTML5's 'prepare a script' algorithm, so it
// is a combination barrier just like a for/event pair: combining it would
// make a never-running script execute synchronously.
TEST_F(JsCombineFilterTest, ForOnlyScriptNotCombined) {
  ValidateNoChanges("for_only",
                    StrCat("<script src=", kJsUrl1, " for=window></script>",
                           "<script src=", kJsUrl2, "></script>"));
}

TEST_F(JsCombineFilterTest, EventOnlyScriptNotCombined) {
  ValidateNoChanges("event_only",
                    StrCat("<script src=", kJsUrl1, "></script>",
                           "<script src=", kJsUrl2, " event=onload></script>"));
}

// Strengthens ModuleIsCombinationBarrier: with two classic scripts on each
// side of the module, combining must produce an independent combination on
// each side. A single script per side would also pass if combining never
// resumed after a module barrier.
TEST_F(JsCombineFilterTest, ModuleBarrierCombiningResumes) {
  ScriptInfoVector scripts;
  PrepareToCollectScriptsInto(&scripts);
  ParseUrl(kTestDomain,
           StrCat("<script src=", kJsUrl1, "></script>",
                  "<script src=", kJsUrl2, "></script>",
                  "<script type=\"module\" src=\"module.js\"></script>",
                  "<script src=", kJsUrl3, "></script>",
                  "<script src=", kJsUrl4, "></script>"));

  // Seven script elements: combined[A+B], eval(A), eval(B), the untouched
  // module, combined[C+D], eval(C), eval(D).
  ASSERT_EQ(7, scripts.size());
  VerifyCombined(scripts[0], MultiUrl(kJsUrl1, kJsUrl2));
  VerifyUse(scripts[1], kJsUrl1);
  VerifyUse(scripts[2], kJsUrl2);
  EXPECT_EQ("module.js", scripts[3].url);
  EXPECT_EQ("module", scripts[3].type);
  VerifyCombined(scripts[4], MultiUrl(kJsUrl3, kJsUrl4));
  VerifyUse(scripts[5], kJsUrl3);
  VerifyUse(scripts[6], kJsUrl4);
}

// A script whose text passes the 10 MB token limit is closed before that
// text, which is passed through with its end tag. It is a barrier: combining
// it would replace its start tag and leave its text as page content. (The
// <base> keeps the page's base URL known past the passed-through text.)
TEST_F(JsCombineFilterTest, HugeScriptIsCombinationBarrier) {
  GoogleString input = StrCat("<head><base href=\"", kTestDomain,
                              "\"></head><script src=", kJsUrl1,
                              "></script><script src=", kJsUrl2, ">var a = \"");
  input.append(10 * 1024 * 1024 + 2, 'A');
  input += "\";</script>";
  Parse("huge_script", input);
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("eval("));
  EXPECT_TRUE(AddHtmlBody(input) == output_buffer_)
      << output_buffer_.substr(0, 200);
}

// A debug comment about such a script goes before it, not into its text.
TEST_F(JsCombineFilterTest, DebugCommentGoesBeforeHugeScript) {
  // Can't use EnableDebug since fixture uses SoftEnableFilterForTesting.
  options()->ClearSignatureForTesting();
  options()->SoftEnableFilterForTesting(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src *\">";
  GoogleString script = StrCat("<script src=", kJsUrl1, ">var a = \"");
  script.append(10 * 1024 * 1024 + 2, 'A');
  script += "\";</script>";
  Parse("huge_script_csp", StrCat(kCsp, script));
  EXPECT_TRUE(AddHtmlBody(StrCat(kCsp,
                                 "<!--Not considering JS combining since CSP "
                                 "forbids eval or inline scripts-->",
                                 script)) == output_buffer_)
      << output_buffer_.substr(0, 300);
}

}  // namespace net_instaweb

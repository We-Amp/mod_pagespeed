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

// Unit-test the javascript filter

#include "net/instaweb/rewriter/public/javascript_filter.h"

#include <memory>

#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/logging_proto.h"
#include "net/instaweb/http/public/logging_proto_impl.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/debug_filter.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/javascript_library_identification.h"
#include "net/instaweb/rewriter/public/js_outline_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/support_noscript_filter.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/opt/logging/log_record.h"
#include "test/net/instaweb/http/mock_url_fetcher.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace {

const char kHtmlFormat[] =
    "<script type='text/javascript' src='%s'></script>\n";
const char kInlineScriptFormat[] =
    "<script type='text/javascript'>"
    "%s"
    "</script>";

const char kCdataWrapper[] = "//<![CDATA[\n%s\n//]]>";
const char kCdataAltWrapper[] = "//<![CDATA[\r%s\r//]]>";

const char kInlineJs[] = "<script type='text/javascript'>%s</script>\n";

const char kJsData[] =
    "alert     (    'hello, world!'    ) "
    " /* removed */ <!-- removed --> "
    " // single-line-comment";
const char kJsMinData[] = "alert('hello, world!')";
const char kFilterId[] = "jm";
const char kOrigJsName[] = "hello.js";
const char kOrigJsNameRegexp[] = "*hello.js*";
const char kUnauthorizedJs[] = "http://other.domain.com/hello.js";
const char kRewrittenJsName[] = "hello.js";
const char kLibraryUrl[] = "https://www.example.com/hello/1.0/hello.js";
const char kIntrospectiveJS[] =
    "<script type='text/javascript' src='introspective.js'></script>";

const char kJsonData[] = "  {  'foo' :  [ 'bar' , 'baz' ]  }  ";
const char kJsonMinData[] = "{'foo':['bar','baz']}";
const char kOrigJsonName[] = "hello.json";
const char kRewrittenJsonName[] = "hello.json";

const char kInlineModuleFormat[] = "<script type=\"module\">%s</script>\n";
const char kModuleJsData[] =
    "import { a } from './x.js';  /* removed */  export const y = 1;";
const char kModuleJsMinData[] = "import{a}from'./x.js';export const y=1;";
// The space in `5 .toString()` is load-bearing: dropping it makes `5.` a
// numeric literal and the statement a syntax error.
const char kNumericMethodModuleJs[] =
    "export const s = 5 .toString();  /* removed */";
const char kNumericMethodModuleMinJs[] = "export const s=5 .toString();";
const char kOrigModuleName[] = "sub/module.js";
const char kCdnDomain[] = "http://cdn.test.com/";
const char kShard1Domain[] = "http://shard1.test.com/";
const char kShard2Domain[] = "http://shard2.test.com/";

GoogleString ScriptSrc(const StringPiece& url) {
  return StrCat("<script src=\"", url, "\"></script>");
}

}  // namespace

namespace net_instaweb {

class JavascriptFilterTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    expected_rewritten_path_ =
        Encode("", kFilterId, "0", kRewrittenJsName, "js");

    blocks_minified_ =
        statistics()->GetVariable(JavascriptRewriteConfig::kBlocksMinified);
    libraries_identified_ = statistics()->GetVariable(
        JavascriptRewriteConfig::kLibrariesIdentified);
    minification_failures_ = statistics()->GetVariable(
        JavascriptRewriteConfig::kMinificationFailures);
    total_bytes_saved_ =
        statistics()->GetVariable(JavascriptRewriteConfig::kTotalBytesSaved);
    total_original_bytes_ =
        statistics()->GetVariable(JavascriptRewriteConfig::kTotalOriginalBytes);
    inline_total_bytes_saved_ = statistics()->GetVariable(
        JavascriptRewriteConfig::kInlineTotalBytesSaved);
    inline_total_original_bytes_ = statistics()->GetVariable(
        JavascriptRewriteConfig::kInlineTotalOriginalBytes);
    num_uses_ = statistics()->GetVariable(JavascriptRewriteConfig::kMinifyUses);
    did_not_shrink_ =
        statistics()->GetVariable(JavascriptRewriteConfig::kJSDidNotShrink);
  }

  void InitFilters() {
    options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
    options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
    options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
    rewrite_driver_->AddFilters();
  }

  void InitTest(int64 ttl) {
    SetResponseWithDefaultHeaders(kOrigJsName, kContentTypeJavascript, kJsData,
                                  ttl);
    SetResponseWithDefaultHeaders(kUnauthorizedJs, kContentTypeJavascript,
                                  kJsData, ttl);
  }

  void InitFiltersAndTest(int64 ttl) {
    InitFilters();
    InitTest(ttl);
  }

  void RegisterLibrary() {
    MD5Hasher hasher(JavascriptLibraryIdentification::kNumHashChars);
    GoogleString hash = hasher.Hash(kJsMinData);
    EXPECT_TRUE(options()->RegisterLibrary(STATIC_STRLEN(kJsMinData), hash,
                                           kLibraryUrl));
    EXPECT_EQ(JavascriptLibraryIdentification::kNumHashChars, hash.size());
  }

  // Generate HTML loading a single script with the specified URL.
  GoogleString GenerateHtml(const char* a) {
    return absl::StrFormat(kHtmlFormat, a);
  }

  // Generate HTML loading a single script twice from the specified URL.
  GoogleString GenerateTwoHtml(const char* a) {
    GoogleString once = GenerateHtml(a);
    return StrCat(once, once);
  }

  void TestCorruptUrl(const char* new_suffix) {
    // Do a normal rewrite test
    InitFiltersAndTest(100);
    ValidateExpected("no_ext_corruption", GenerateHtml(kOrigJsName),
                     GenerateHtml(expected_rewritten_path_.c_str()));

    // Fetch messed up URL.
    ASSERT_TRUE(StringCaseEndsWith(expected_rewritten_path_, ".js"));
    GoogleString munged_url = ChangeSuffix(
        expected_rewritten_path_, false /* replace */, ".js", new_suffix);

    GoogleString out;
    EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, munged_url), &out));

    // Rewrite again; should still get normal URL
    ValidateExpected("no_ext_corruption", GenerateHtml(kOrigJsName),
                     GenerateHtml(expected_rewritten_path_.c_str()));
  }

  void SourceMapTest(StringPiece input_js, StringPiece expected_output_js,
                     StringPiece expected_mapping_vlq);

  GoogleString expected_rewritten_path_;

  // Stats
  Variable* blocks_minified_;
  Variable* libraries_identified_;
  Variable* minification_failures_;
  Variable* did_not_shrink_;
  Variable* total_bytes_saved_;
  Variable* total_original_bytes_;
  Variable* inline_total_bytes_saved_;
  Variable* inline_total_original_bytes_;
  Variable* num_uses_;
};

TEST_F(JavascriptFilterTest, DoRewrite) {
  InitFiltersAndTest(100);
  AbstractLogRecord* log_record =
      rewrite_driver_->request_context()->log_record();
  log_record->SetAllowLoggingUrls(true);
  ValidateExpected("do_rewrite", GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));

  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsData) - STATIC_STRLEN(kJsMinData),
            total_bytes_saved_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsData), total_original_bytes_->Get());
  EXPECT_EQ(1, num_uses_->Get());
  EXPECT_STREQ(kFilterId, AppliedRewriterStringFromLog());
  VerifyRewriterInfoEntry(log_record, kFilterId, 0, 0, 1, 1,
                          "http://test.com/hello.js");
}

// A script reconstructed under a name that puts it in another directory is
// served, while pages keep using the optimized script from the input's own
// directory.
TEST_F(JavascriptFilterTest, FetchFromOtherDirectoryKeepsPageUrl) {
  InitFilters();
  SetResponseWithDefaultHeaders("dir/hello.js", kContentTypeJavascript, kJsData,
                                100);
  // An optimized URL for the same input, named under another directory.
  GoogleString root_named =
      Encode(kTestDomain, kFilterId, "0", "hello.js", "js");
  root_named.replace(root_named.find("hello.js"), STATIC_STRLEN("hello.js"),
                     "dir,_hello.js");
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(root_named, &content));
  EXPECT_EQ(kJsMinData, content);

  const GoogleString page_js = Encode("dir/", kFilterId, "0", "hello.js", "js");
  ValidateExpected("other_dir", GenerateHtml("dir/hello.js"),
                   GenerateHtml(page_js.c_str()));
}

TEST_F(JavascriptFilterTest, DontRewriteUnauthorizedDomain) {
  InitFiltersAndTest(100);
  ValidateNoChanges("dont_rewrite", GenerateHtml(kUnauthorizedJs));
}

TEST_F(JavascriptFilterTest, DebugForUnauthorizedDomain) {
  StringVector expected_disabled_filters;
  SupportNoscriptFilter tmp(rewrite_driver());
  expected_disabled_filters.push_back(tmp.Name());
  const char kCaseId[] = "debug_unauthorized_domain";
  const GoogleString html_input = GenerateHtml(kUnauthorizedJs);
  // Remove the trailing newline as it's in the way :-(
  GoogleString html_output = html_input.substr(0, html_input.length() - 1);
  GoogleUrl gurl(kUnauthorizedJs);
  StrAppend(&html_output, "<!--",
            rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
                gurl, RewriteDriver::InputRole::kScript),
            "-->"
            "\n");
  html_output = AddHtmlBody(html_output);
  GoogleString end_document_message = DebugFilter::FormatEndDocumentMessage(
      0, 0, 0, 0, 0, false, StringSet(), expected_disabled_filters);
  options()->EnableFilter(RewriteOptions::kDebug);
  InitFiltersAndTest(100);
  Parse(kCaseId, html_input);
  EXPECT_HAS_SUBSTR(html_output, output_buffer_) << "Test id:" << kCaseId;
  EXPECT_HAS_SUBSTR(end_document_message, output_buffer_)
      << "Test id:" << kCaseId;
}

TEST_F(JavascriptFilterTest, DontRewriteUnauthorizedDomainWithUnauthOptionSet) {
  InitFiltersAndTest(100);
  options()->ClearSignatureForTesting();
  options()->AddInlineUnauthorizedResourceType(semantic_type::kScript);
  server_context()->ComputeSignature(options());
  ValidateNoChanges("dont_rewrite", GenerateHtml(kUnauthorizedJs));
}

TEST_F(JavascriptFilterTest, DontRewriteDisallowedScripts) {
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript,
                                "document.write('a');", 100);
  options()->Disallow("*a.js*");
  options()->EnableFilter(RewriteOptions::kInlineJavascript);
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected("inline javascript disallowed",
                   absl::StrFormat(kHtmlFormat, "a.js"),
                   absl::StrFormat(kHtmlFormat, "a.js"));
}

TEST_F(JavascriptFilterTest, DoInlineAllowedForInliningScripts) {
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript,
                                "document.write('a');", 100);
  options()->AllowOnlyWhenInlining("*a.js*");
  options()->EnableFilter(RewriteOptions::kInlineJavascript);
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected("inline javascript allowed for inlining",
                   absl::StrFormat(kHtmlFormat, "a.js"),
                   absl::StrFormat(kInlineJs, "document.write('a');"));
}

TEST_F(JavascriptFilterTest, RewriteButExceedLogThreshold) {
  InitFiltersAndTest(100);
  rewrite_driver_->log_record()->SetRewriterInfoMaxSize(0);
  ValidateExpected("do_rewrite", GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
}

TEST_F(JavascriptFilterTest, DoRewriteUnhealthy) {
  lru_cache()->set_is_healthy(false);

  InitFiltersAndTest(100);
  ValidateNoChanges("do_rewrite", GenerateHtml(kOrigJsName));
  EXPECT_STREQ("", AppliedRewriterStringFromLog());
}

TEST_F(JavascriptFilterTest, RewriteAlreadyCachedProperly) {
  InitFiltersAndTest(100000000);  // cached for a long time to begin with
  // But we will rewrite because we can make the data smaller.
  ValidateExpected("rewrite_despite_being_cached_properly",
                   GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));
}

TEST_F(JavascriptFilterTest, NoRewriteOriginUncacheable) {
  InitFiltersAndTest(0);  // origin not cacheable
  ValidateExpected("no_extend_origin_not_cacheable", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
  EXPECT_EQ(0, total_original_bytes_->Get());
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, IdentifyLibrary) {
  RegisterLibrary();
  InitFiltersAndTest(100);
  ValidateExpected("identify_library", GenerateHtml(kOrigJsName),
                   GenerateHtml(kLibraryUrl));

  EXPECT_EQ(1, libraries_identified_->Get());
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
}

TEST_F(JavascriptFilterTest, IdentifyLibraryTwice) {
  // Make sure cached recognition is handled properly.
  RegisterLibrary();
  InitFiltersAndTest(100);
  ValidateExpected("identify_library_twice", GenerateTwoHtml(kOrigJsName),
                   GenerateTwoHtml(kLibraryUrl));
  // The second rewrite uses cached data from the first rewrite.
  EXPECT_EQ(1, libraries_identified_->Get());
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
}

TEST_F(JavascriptFilterTest, JsPreserveURLsOnTest) {
  // Make sure that when in conservative mode the URL stays the same.
  RegisterLibrary();
  options()->SoftEnableFilterForTesting(
      RewriteOptions::kRewriteJavascriptExternal);
  options()->SoftEnableFilterForTesting(
      RewriteOptions::kCanonicalizeJavascriptLibraries);
  options()->set_js_preserve_urls(true);
  rewrite_driver()->AddFilters();
  EXPECT_TRUE(options()->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  // Verify that preserve had a chance to forbid some filters.
  EXPECT_FALSE(
      options()->Enabled(RewriteOptions::kCanonicalizeJavascriptLibraries));
  InitTest(100);
  // Make sure the URL doesn't change.
  ValidateExpected("js_urls_preserved", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  // We should have optimized the JS even though we didn't render the URL.
  ClearStats();
  GoogleString out_js_url =
      Encode(kTestDomain, kFilterId, "0", kRewrittenJsName, "js");
  GoogleString out_js;
  EXPECT_TRUE(FetchResourceUrl(out_js_url, &out_js));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the JS minified?
  EXPECT_EQ(kJsMinData, out_js);
}

TEST_F(JavascriptFilterTest, JsPreserveOverridingExtend) {
  // Make sure that when in conservative mode the URL stays the same.
  RegisterLibrary();

  std::unique_ptr<RewriteOptions> global_options(options()->NewOptions());
  global_options->EnableFilter(RewriteOptions::kExtendCacheCss);

  std::unique_ptr<RewriteOptions> vhost_options(options()->NewOptions());
  vhost_options->SoftEnableFilterForTesting(
      RewriteOptions::kRewriteJavascriptExternal);
  vhost_options->SoftEnableFilterForTesting(
      RewriteOptions::kCanonicalizeJavascriptLibraries);
  vhost_options->set_js_preserve_urls(true);
  options()->Merge(*global_options);
  options()->Merge(*vhost_options);

  rewrite_driver()->AddFilters();
  EXPECT_TRUE(options()->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  InitTest(100);

  // Make sure the URL doesn't change.
  ValidateExpected("js_urls_preserved", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  // We should have preemptively optimized the JS even though we didn't render
  // the URL.
  ClearStats();
  GoogleString out_js_url =
      Encode(kTestDomain, kFilterId, "0", kOrigJsName, "js");
  GoogleString out_js;
  EXPECT_TRUE(FetchResourceUrl(out_js_url, &out_js));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the JS minified?
  EXPECT_EQ(kJsMinData, out_js);
}

TEST_F(JavascriptFilterTest, JsExtendOverridingPreserve) {
  // Make sure that when in conservative mode the URL stays the same.
  RegisterLibrary();

  std::unique_ptr<RewriteOptions> global_options(options()->NewOptions());
  global_options->set_js_preserve_urls(true);
  global_options->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);

  std::unique_ptr<RewriteOptions> vhost_options(options()->NewOptions());
  vhost_options->EnableFilter(RewriteOptions::kExtendCacheScripts);
  options()->Merge(*global_options);
  options()->Merge(*vhost_options);
  rewrite_driver()->AddFilters();
  EXPECT_TRUE(options()->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  InitTest(100);

  // Make sure the URL is updated.
  ValidateExpected(
      "js_extend_overrides_preserve", GenerateHtml(kOrigJsName),
      GenerateHtml(Encode("", kFilterId, "0", kRewrittenJsName, "js").c_str()));

  ClearStats();
  GoogleString out_js;
  GoogleString out_js_url =
      Encode(kTestDomain, kFilterId, "0", kRewrittenJsName, "js");
  EXPECT_TRUE(FetchResourceUrl(out_js_url, &out_js));
  EXPECT_EQ(1, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(1, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // Was the JS minified?
  EXPECT_EQ(kJsMinData, out_js);
}

TEST_F(JavascriptFilterTest, JsPreserveURLsNoPreemptiveRewriteTest) {
  // Make sure that when in conservative mode the URL stays the same.
  RegisterLibrary();
  options()->SoftEnableFilterForTesting(
      RewriteOptions::kRewriteJavascriptExternal);
  options()->set_js_preserve_urls(true);
  options()->set_in_place_preemptive_rewrite_javascript(false);
  rewrite_driver()->AddFilters();
  EXPECT_TRUE(options()->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  InitTest(100);
  // Make sure the URL doesn't change.
  ValidateExpected("js_urls_preserved_no_preemptive", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  // We should not have attempted any rewriting.
  EXPECT_EQ(0, http_cache()->cache_hits()->Get());
  EXPECT_EQ(0, http_cache()->cache_misses()->Get());
  EXPECT_EQ(0, http_cache()->cache_inserts()->Get());
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_hits()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_misses()));
  EXPECT_EQ(0, static_cast<int>(lru_cache()->num_inserts()));

  // But, if we fetch the JS directly, we should receive the optimized version.
  ClearStats();
  GoogleString out_js_url =
      Encode(kTestDomain, kFilterId, "0", kRewrittenJsName, "js");
  GoogleString out_js;
  EXPECT_TRUE(FetchResourceUrl(out_js_url, &out_js));
  EXPECT_EQ(kJsMinData, out_js);
}

TEST_F(JavascriptFilterTest, IdentifyLibraryNoMinification) {
  // Don't enable kRewriteJavascript.  This should still identify the library.
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("identify_library_no_minification",
                   GenerateHtml(kOrigJsName), GenerateHtml(kLibraryUrl));

  EXPECT_EQ(1, libraries_identified_->Get());
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
}

TEST_F(JavascriptFilterTest, DisallowedUrlsNotCheckedForCanonicalization) {
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  options()->Disallow(kOrigJsNameRegexp);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("no_library_identification", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  EXPECT_EQ(0, libraries_identified_->Get());
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
}

TEST_F(JavascriptFilterTest, AllowWhenInliningUrlsStillNotChecked) {
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  options()->AllowOnlyWhenInlining(kOrigJsNameRegexp);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("no_library_identification", GenerateHtml(kOrigJsName),
                   GenerateHtml(kOrigJsName));

  EXPECT_EQ(0, libraries_identified_->Get());
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
}

TEST_F(JavascriptFilterTest, IdentifyFailureNoMinification) {
  // Don't enable kRewriteJavascript.  We should attempt library identification,
  // fail, and not modify the code even though it can be minified.
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  rewrite_driver_->AddFilters();
  InitTest(100);
  // We didn't register any libraries, so we should see that minification
  // happened but that nothing changed on the page.
  ValidateExpected("identify_failure_no_minification",
                   GenerateHtml(kOrigJsName), GenerateHtml(kOrigJsName));

  EXPECT_EQ(0, libraries_identified_->Get());
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
}

TEST_F(JavascriptFilterTest, IgnoreLibraryNoIdentification) {
  RegisterLibrary();
  // We register the library but don't enable library redirection.
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("ignore_library", GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));

  EXPECT_EQ(0, libraries_identified_->Get());
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
}

TEST_F(JavascriptFilterTest, DontCombineIdentified) {
  // Don't combine a 3rd-party library with other scripts if we'd otherwise
  // redirect that library to its canonical url.  Doing so will cause us to
  // download content that we think has a fair probability of being cached in
  // the browser already.  If we're better off combining, we shouldn't be
  // considering the library as a candidate for library identification in the
  // first place.
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kCombineJavascript);
  InitFiltersAndTest(100);
  ValidateExpected("DontCombineIdentified", GenerateTwoHtml(kOrigJsName),
                   GenerateTwoHtml(kLibraryUrl));
}

TEST_F(JavascriptFilterTest, DontInlineIdentified) {
  // Don't inline a one-line library that was rewritten to a canonical url.
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kInlineJavascript);
  InitFiltersAndTest(100);
  ValidateExpected("DontInlineIdentified", GenerateHtml(kOrigJsName),
                   GenerateHtml(kLibraryUrl));
}

TEST_F(JavascriptFilterTest, ServeFiles) {
  InitFilters();
  TestServeFiles(&kContentTypeJavascript, kFilterId, "js", kOrigJsName, kJsData,
                 kRewrittenJsName, kJsMinData);

  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsData) - STATIC_STRLEN(kJsMinData),
            total_bytes_saved_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsData), total_original_bytes_->Get());
  // Note: We do not count any uses, because we did not write the URL into
  // an HTML file, just served it on request.
  EXPECT_EQ(0, num_uses_->Get());

  // Finally, serve from a completely separate server.
  ServeResourceFromManyContexts(StrCat(kTestDomain, expected_rewritten_path_),
                                kJsMinData);
}

TEST_F(JavascriptFilterTest, ServeFilesUnhealthy) {
  lru_cache()->set_is_healthy(false);

  InitFilters();
  InitTest(100);
  TestServeFiles(&kContentTypeJavascript, kFilterId, "js", kOrigJsName, kJsData,
                 kRewrittenJsName, kJsMinData);
}

TEST_F(JavascriptFilterTest, ServeRewrittenLibrary) {
  // If a request comes in for the rewritten version of a JS library
  // that we have identified as matching a canonical library, we should
  // still serve some useful content.  It won't be minified because we
  // don't want to update metadata cache entries on the fly.
  RegisterLibrary();
  InitFiltersAndTest(100);
  GoogleString content;
  EXPECT_TRUE(
      FetchResource(kTestDomain, kFilterId, kRewrittenJsName, "js", &content));
  EXPECT_EQ(kJsData, content);

  // And having done so, we should still identify the library in subsequent html
  // (ie the cache should not be corrupted to prevent library identification).
  ValidateExpected("identify_library", GenerateHtml(kOrigJsName),
                   GenerateHtml(kLibraryUrl));
}

TEST_F(JavascriptFilterTest, ServeJsonFile) {
  InitFilters();
  // Set content type extension to "js" because filter is caching it with js
  // extension, but the in-place lookup will still cache and serve with original
  // content type. Tests for this in in_place_rewrite_context_test.
  TestServeFiles(&kContentTypeJson, kFilterId, "js", kOrigJsonName, kJsonData,
                 kRewrittenJsonName, kJsonMinData);

  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsonData) - STATIC_STRLEN(kJsonMinData),
            total_bytes_saved_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsonData), total_original_bytes_->Get());
  // Note: We do not count any uses, because we did not write the URL into
  // an HTML file, just served it on request.
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, IdentifyAjaxLibrary) {
  // If ajax rewriting is enabled, we won't minify a library when it is fetched,
  // but it will still be replaced on the containing page.
  RegisterLibrary();
  options()->set_in_place_rewriting_enabled(true);
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  rewrite_driver_->AddFilters();
  InitTest(100);
  GoogleString url = StrCat(kTestDomain, kOrigJsName);
  // Do resource fetch for js; this will cause it to be filtered in the
  // background.
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(url, &content));
  EXPECT_EQ(kJsData, content);
  // A second resource fetch for the js will still obtain the unminified
  // content, since we don't save the minified version for identified libraries.
  content.clear();
  EXPECT_TRUE(FetchResourceUrl(url, &content));
  EXPECT_EQ(kJsData, content);
  // But rewriting the page will see the js url.
  ValidateExpected("IdentifyAjaxLibrary", GenerateHtml(kOrigJsName),
                   GenerateHtml(kLibraryUrl));
}

TEST_F(JavascriptFilterTest, InvalidInputMimetype) {
  InitFilters();
  // A script whose origin content type we do not recognize is left alone,
  // like any other input the origin did not label as script (see
  // NotRewrittenWhenOriginTypeIsNotScript).
  ContentType not_java_script = kContentTypeJavascript;
  not_java_script.mime_type_ = "text/semicolon-inserted";
  const char* kNotJsFile = "script.notjs";

  SetResponseWithDefaultHeaders(kNotJsFile, not_java_script, kJsData, 100);
  ValidateNoChanges("wrong_mime", GenerateHtml(kNotJsFile));
  EXPECT_EQ(0, blocks_minified_->Get());
}

TEST_F(JavascriptFilterTest, RewriteJs404) {
  InitFilters();
  // Test to make sure that a missing input is handled well.
  SetFetchResponse404("404.js");
  ValidateNoChanges("404", "<script src='404.js'></script>");
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, num_uses_->Get());

  // Second time, to make sure caching doesn't break it.
  ValidateNoChanges("404", "<script src='404.js'></script>");
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(0, num_uses_->Get());
}

// Make sure bad requests do not corrupt our extension.
TEST_F(JavascriptFilterTest, NoExtensionCorruption) {
  TestCorruptUrl(".js%22");
}

TEST_F(JavascriptFilterTest, NoQueryCorruption) { TestCorruptUrl(".js?query"); }

TEST_F(JavascriptFilterTest, NoWrongExtCorruption) { TestCorruptUrl(".html"); }

TEST_F(JavascriptFilterTest, InlineJavascript) {
  // Test minification of a simple inline script
  InitFiltersAndTest(100);
  ValidateExpected("inline javascript", absl::StrFormat(kInlineJs, kJsData),
                   absl::StrFormat(kInlineJs, kJsMinData));

  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  // An inline script is counted in the inline pair, not in the totals that
  // grow once per resource.
  EXPECT_EQ(STATIC_STRLEN(kJsData) - STATIC_STRLEN(kJsMinData),
            inline_total_bytes_saved_->Get());
  EXPECT_EQ(STATIC_STRLEN(kJsData), inline_total_original_bytes_->Get());
  EXPECT_EQ(0, total_bytes_saved_->Get());
  EXPECT_EQ(0, total_original_bytes_->Get());
  EXPECT_EQ(1, num_uses_->Get());
}

// Parsing the same page again minifies its inline script again. That must not
// move the per-resource totals, which a script file moves only once.
TEST_F(JavascriptFilterTest, InlineScriptOnEveryParseStaysOutOfTotals) {
  InitFiltersAndTest(100);
  const GoogleString page =
      StrCat(GenerateHtml(kOrigJsName), absl::StrFormat(kInlineJs, kJsData));
  const GoogleString expected =
      StrCat(GenerateHtml(expected_rewritten_path_.c_str()),
             absl::StrFormat(kInlineJs, kJsMinData));
  const int64 saved = STATIC_STRLEN(kJsData) - STATIC_STRLEN(kJsMinData);
  const int64 original = STATIC_STRLEN(kJsData);
  for (int parse = 1; parse <= 3; ++parse) {
    ValidateExpected("inline_and_file", page, expected);
    // The script file: optimized on the first parse, from the cache after.
    EXPECT_EQ(saved, total_bytes_saved_->Get()) << "parse " << parse;
    EXPECT_EQ(original, total_original_bytes_->Get()) << "parse " << parse;
    // The inline script: once per parse.
    EXPECT_EQ(parse * saved, inline_total_bytes_saved_->Get());
    EXPECT_EQ(parse * original, inline_total_original_bytes_->Get());
  }
}

TEST_F(JavascriptFilterTest, NoMinificationInlineJS) {
  // Test no minification of a simple inline script.
  InitFiltersAndTest(100);
  const char kSmallJS[] = "alert('hello');";
  ValidateExpected("inline javascript", absl::StrFormat(kInlineJs, kSmallJS),
                   absl::StrFormat(kInlineJs, kSmallJS));

  // There was no minification error, so 1 here.
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(1, did_not_shrink_->Get());
  // No failures though.
  EXPECT_EQ(0, minification_failures_->Get());
}

// An SVG or MathML script element is not an HTML script, so its text is not
// minified; an HTML script inside foreignObject is.
TEST_F(JavascriptFilterTest, ForeignScriptIsNotMinified) {
  InitFiltersAndTest(100);
  ValidateNoChanges("svg_script", "<svg><script> var  a = 1 ; </script></svg>");
  ValidateNoChanges("math_script",
                    "<math><script> var  a = 1 ; </script></math>");
  ValidateExpected(
      "foreign_object_script",
      "<svg><foreignObject><script> var  a = 1 ; </script>"
      "</foreignObject></svg>",
      "<svg><foreignObject><script>var a=1;</script></foreignObject></svg>");
}

// An inline script keeps its end tag where it was when minification would
// change where an HTML parser ends the element.
TEST_F(JavascriptFilterTest, InlineScriptKeepsElementEnd) {
  InitFiltersAndTest(100);
  const GoogleString wrapped =
      absl::StrFormat(kInlineJs,
                      "<!--\n"
                      "document.write(\"<script src='a.js'></SCRIPT>\");\n"
                      "var a = \"b\";\n"
                      "//-->");
  ValidateExpected("wrapped", wrapped, wrapped);
  // "<" and the regular expression after it stay apart, so there is no
  // "</script" in the minified script.
  ValidateExpected("joined",
                   absl::StrFormat(kInlineJs, "var n = 1 < /script>/.test(a);"),
                   absl::StrFormat(kInlineJs, "var n=1< /script>/.test(a);"));
  const GoogleString commented = absl::StrFormat(kInlineJs,
                                                 "<!--\n"
                                                 "var a = \"<!--<script>\";\n"
                                                 "// -->");
  ValidateExpected("commented", commented, commented);
}

// Scripts that mention these sequences without changing where the element
// ends are still minified.
TEST_F(JavascriptFilterTest, InlineScriptWithHarmlessMarkupStillMinified) {
  InitFiltersAndTest(100);
  ValidateExpected(
      "html comment",
      absl::StrFormat(kInlineJs, "<!--\nvar a = \"<!-- b -->\";\n//-->"),
      absl::StrFormat(kInlineJs, "var a=\"<!-- b -->\";"));
  ValidateExpected(
      "script tag",
      absl::StrFormat(kInlineJs, "<!--\nvar a = \"<script>\";\n//-->"),
      absl::StrFormat(kInlineJs, "var a=\"<script>\";"));
  ValidateExpected(
      "escaped end tag",
      absl::StrFormat(kInlineJs, "<!--\nvar a = \"<\\/script>\";\n//-->"),
      absl::StrFormat(kInlineJs, "var a=\"<\\/script>\";"));
  ValidateExpected("plain", absl::StrFormat(kInlineJs, kJsData),
                   absl::StrFormat(kInlineJs, kJsMinData));
}

TEST_F(JavascriptFilterTest, StripInlineWhitespace) {
  // Make sure we strip inline whitespace when minifying external scripts.
  InitFiltersAndTest(100);
  ValidateExpected(
      "StripInlineWhitespace",
      StrCat("<script src='", kOrigJsName, "'>   \t\n   </script>"),
      StrCat("<script src='", Encode("", kFilterId, "0", kOrigJsName, "js"),
             "'></script>"));
}

TEST_F(JavascriptFilterTest, RetainInlineData) {
  // Test to make sure we keep inline data when minifying external scripts.
  InitFiltersAndTest(100);
  ValidateExpected(
      "StripInlineWhitespace",
      StrCat("<script src='", kOrigJsName, "'> data </script>"),
      StrCat("<script src='", Encode("", kFilterId, "0", kOrigJsName, "js"),
             "'> data </script>"));
}

// Test minification of a simple inline script in markup with no
// mimetype, where the script is wrapped in a commented-out CDATA.
//
// Note that javascript_filter never adds CDATA.  It only removes it
// if it's sure the mimetype is HTML.
TEST_F(JavascriptFilterTest, CdataJavascriptNoMimetype) {
  InitFiltersAndTest(100);
  ValidateExpected(
      "cdata javascript no mimetype",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsMinData).c_str()));
  ValidateExpected(
      "cdata javascript no mimetype with \\r",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataAltWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsMinData).c_str()));
}

// Same as CdataJavascriptNoMimetype, but with explicit HTML mimetype.
TEST_F(JavascriptFilterTest, CdataJavascriptHtmlMimetype) {
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected(
      "cdata javascript with explicit HTML mimetype",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs, kJsMinData));
  ValidateExpected(
      "cdata javascript with explicit HTML mimetype and \\r",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataAltWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs, kJsMinData));
}

// Same as CdataJavascriptNoMimetype, but with explicit XHTML mimetype.
TEST_F(JavascriptFilterTest, CdataJavascriptXhtmlMimetype) {
  SetXhtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected(
      "cdata javascript with explicit XHTML mimetype",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsMinData).c_str()));
  ValidateExpected(
      "cdata javascript with explicit XHTML mimetype and \\r",
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataAltWrapper, kJsData).c_str()),
      absl::StrFormat(kInlineJs,
                      absl::StrFormat(kCdataWrapper, kJsMinData).c_str()));
}

TEST_F(JavascriptFilterTest, XHtmlInlineJavascript) {
  // Test minification of a simple inline script in xhtml
  // where it must be wrapped in CDATA.
  InitFiltersAndTest(100);
  const GoogleString xhtml_script_format =
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs, kCdataWrapper));
  ValidateExpected(
      "xhtml inline javascript",
      absl::StrFormat(*absl::ParsedFormat<'s'>::New(xhtml_script_format),
                      kJsData),
      absl::StrFormat(*absl::ParsedFormat<'s'>::New(xhtml_script_format),
                      kJsMinData));
  const GoogleString xhtml_script_alt_format =
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs, kCdataAltWrapper));
  ValidateExpected(
      "xhtml inline javascript",
      absl::StrFormat(*absl::ParsedFormat<'s'>::New(xhtml_script_alt_format),
                      kJsData),
      absl::StrFormat(*absl::ParsedFormat<'s'>::New(xhtml_script_format),
                      kJsMinData));
}

// Minification can join adjacent closing brackets and a comparison into a
// "]]>" sequence, which must never appear in XHTML character data.  The
// script is left as it was.
TEST_F(JavascriptFilterTest, XhtmlInlineJavascriptNeverEmitsCdataEnd) {
  InitFiltersAndTest(100);
  static const char kBracketJs[] = "x[y[0] ] > 1;";
  const GoogleString xhtml_script_format =
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs, kCdataWrapper));
  const GoogleString original = absl::StrFormat(
      *absl::ParsedFormat<'s'>::New(xhtml_script_format), kBracketJs);
  ValidateExpected("xhtml cdata end", original, original);
}

// Same as above for an XHTML script without a CDATA wrapper, where the
// minified code would otherwise be emitted as bare character data.
TEST_F(JavascriptFilterTest, XhtmlInlineJavascriptWithoutCdataNeverEmitsCdataEnd) {
  InitFiltersAndTest(100);
  const GoogleString original =
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs, "x[y[0] ] > 1;"));
  ValidateExpected("xhtml no cdata", original, original);
}

// A CDATA section opened outside a JavaScript comment and closed inside one:
// minification keeps the "<![CDATA[" but drops the "//]]>", which would leave
// the section open past the script. The script is left as it was. The same
// holds when only one of two sections would survive, and when minification
// would join brackets into a "]]>" inside a kept section.
TEST_F(JavascriptFilterTest, XhtmlInlineScriptKeepsCdataMarkers) {
  InitFiltersAndTest(100);
  ValidateNoChanges(
      "xhtml commented cdata end",
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs,
                                        "<![CDATA[\n"
                                        "f = function () { g(); }\n"
                                        "//]]>")));
  ValidateNoChanges(
      "xhtml two cdata sections",
      StrCat(kXhtmlDtd,
             absl::StrFormat(kInlineJs,
                             "<![CDATA[]]>/*<![CDATA[*/ var s = \"<i>x</i>\"; "
                             "/*]]>*/")));
  ValidateNoChanges(
      "xhtml joined cdata end",
      StrCat(kXhtmlDtd,
             absl::StrFormat(kInlineJs, "<![CDATA[ x[y[0] ] > 1 ]]>")));
}

// A script hidden from an XML parser by an XML comment: without the comment
// the string would be read as markup, so on an XHTML page the script is left
// as it was.
TEST_F(JavascriptFilterTest, XhtmlInlineScriptKeepsXmlComment) {
  SetXhtmlMimetype();
  InitFiltersAndTest(100);
  ValidateNoChanges("xhtml xml comment",
                    absl::StrFormat(kInlineJs,
                                    "<!--\n"
                                    "var s = \"<i>x</i>\";\n"
                                    "//-->"));
}

// With response headers that are never finalized (as on Apache), the type
// the parse was started with decides whether the page is XHTML.
TEST_F(JavascriptFilterTest, XmlCommentKeptWithoutFinalizedHeaders) {
  server_context()->set_response_headers_finalized(false);
  InitFiltersAndTest(100);
  const GoogleString script = absl::StrFormat(kInlineJs,
                                              "<!--\n"
                                              "var s = \"<i>x</i>\";\n"
                                              "//-->");
  SetupWriter();
  rewrite_driver()->StartParseWithType(StrCat(kTestDomain, "x.xhtml"),
                                       kContentTypeXhtml);
  rewrite_driver()->ParseText(script);
  rewrite_driver()->FinishParse();
  EXPECT_EQ(script, output_buffer_);

  SetupWriter();
  rewrite_driver()->StartParseWithType(StrCat(kTestDomain, "x.html"),
                                       kContentTypeHtml);
  rewrite_driver()->ParseText(script);
  rewrite_driver()->FinishParse();
  EXPECT_EQ(absl::StrFormat(kInlineJs, "var s=\"<i>x</i>\";"), output_buffer_);
}

// An HTML parser reads a script as text, so there the comment can go.
TEST_F(JavascriptFilterTest, HtmlInlineScriptLosesXmlComment) {
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected("html xml comment",
                   absl::StrFormat(kInlineJs,
                                   "<!--\n"
                                   "var s = \"<i>x</i>\";\n"
                                   "//-->"),
                   absl::StrFormat(kInlineJs, "var s=\"<i>x</i>\";"));
}

// Pages that an XML parser reads. In such a page the text of a script is
// character data, CDATA sections and comments, and minification must leave
// that structure as it was: where it cannot, the script is kept as it is.
class JavascriptFilterXmlPageTest
    : public JavascriptFilterTest,
      public ::testing::WithParamInterface<const char*> {
 protected:
  void SetUp() override {
    JavascriptFilterTest::SetUp();
    SetMimetype(GetParam());
    InitFiltersAndTest(100);
  }

  void ExpectKept(StringPiece id, StringPiece script) {
    ValidateNoChanges(id, absl::StrFormat(kInlineJs, script));
  }
  void ExpectMinified(StringPiece id, StringPiece script,
                      StringPiece minified) {
    ValidateExpected(id, absl::StrFormat(kInlineJs, script),
                     absl::StrFormat(kInlineJs, minified));
  }
};

INSTANTIATE_TEST_SUITE_P(XmlTypes, JavascriptFilterXmlPageTest,
                         ::testing::Values("application/xhtml+xml",
                                           "application/ce-html+xml",
                                           "Application/XHTML+XML",
                                           "APPLICATION/CE-HTML+XML",
                                           "application/xhtml+xml; "
                                           "charset=utf-8"));

TEST_P(JavascriptFilterXmlPageTest, CommentedSectionIsMinified) {
  ExpectMinified("commented section", "//<![CDATA[\nvar active = 1 + 2;\n//]]>",
                 "//<![CDATA[\nvar active=1+2;\n//]]>");
  ExpectMinified("block-commented section",
                 "/*<![CDATA[*/\nvar active = 1 + 2;\n/*]]>*/",
                 "//<![CDATA[\nvar active=1+2;\n//]]>");
  ExpectMinified("plain script", "var active = 1 + 2;", "var active=1+2;");
}

// "<!--" inside a CDATA section is text to an XML parser, and a JavaScript
// comment to the browser: it goes as usual.
TEST_P(JavascriptFilterXmlPageTest, CommentOpenerInsideSectionIsMinified) {
  ExpectMinified("comment opener in section",
                 absl::StrFormat(kCdataWrapper, kJsData),
                 absl::StrFormat(kCdataWrapper, kJsMinData));
}

// A section opened outside a JavaScript comment and closed inside one, where
// minification joins brackets into a "]]>" earlier in the script: the counts
// of the markers stay the same, but the section would end at the join.
TEST_P(JavascriptFilterXmlPageTest, SectionEndStaysWhereItWas) {
  static const char kCode[] =
      "(function() { var ok = items[order[0]] > 0; "
      "var p = '<div id=\"x\">y</div>'; })()";
  ExpectKept("line-commented end", StrCat("<![CDATA[\n", kCode, "\n//]]>"));
  ExpectKept("block-commented end", StrCat("<![CDATA[\n", kCode, "\n/*]]>*/"));
  ExpectKept("other join", "<![CDATA[\n(a[b[c]] > d) && f('<b>x</b>')\n//]]>");
  ExpectKept("join in commented section",
             StrCat("//<![CDATA[\nvar ok = a[b[c]] > d; "
                    "var p = '<b>x</b>';\n//]]>"));
}

// An XML comment hides what it holds from the XML parser, but only the first
// line from JavaScript: dropping it would turn hidden lines into live code.
TEST_P(JavascriptFilterXmlPageTest, XmlCommentIsKept) {
  ExpectKept("comment with section text",
             "<!--\nvar cfg = \"<![CDATA[\"; var debug = \"x\";\n//-->");
  ExpectKept(
      "comment before section",
      "<!--\nvar hidden = 1;\n//-->\n//<![CDATA[\nvar shown = 2;\n//]]>");
  ExpectKept("one-line comment idiom",
             "<!--//--><![CDATA[//><!--\nvar a = 1 ;\n//--><!]]>");
}

// Structure that minification could not keep, or that is not one section of
// script: left as it is.
TEST_P(JavascriptFilterXmlPageTest, OtherStructureIsKept) {
  ExpectKept("stray section end", "var a = 1; // ]]>\nvar b = 2;");
  ExpectKept("nested sections",
             "//<![CDATA[\nvar a = 1;\n//<![CDATA[\nvar b = 2;\n//]]>\n"
             "var c = 3;\n//]]>");
  ExpectKept("unclosed section", "//<![CDATA[\nvar a = 1;\n");
  ExpectKept("section text in a string",
             "//<![CDATA[\nvar s = \"<![CDATA[\";\n//]]>");
  ExpectKept("entity", "var ok = a &amp;&amp; b ;");
  ExpectKept("element in a comment", "// <b>x</b>\nvar a = 1;");
}

// The same scripts in a page that has an XHTML doctype but no known type:
// the page may be read as XML, so CDATA sections are kept where they were.
TEST_F(JavascriptFilterTest, XhtmlDoctypeScriptKeepsSectionEnd) {
  InitFiltersAndTest(100);
  ValidateNoChanges(
      "doctype joined end",
      StrCat(kXhtmlDtd,
             absl::StrFormat(kInlineJs,
                             "<![CDATA[\n(function() { var ok = "
                             "items[order[0]] > 0; var p = '<b>x</b>'; })()\n"
                             "//]]>")));
  ValidateNoChanges(
      "doctype comment with section text",
      StrCat(kXhtmlDtd,
             absl::StrFormat(kInlineJs,
                             "<!--\nvar cfg = \"<![CDATA[\"; var d = 1;\n"
                             "//-->")));
  ValidateExpected(
      "doctype one-line comment idiom",
      StrCat(kXhtmlDtd,
             absl::StrFormat(kInlineJs,
                             "<!--//--><![CDATA[//><!--\nvar a = 1 ;\n"
                             "//--><!]]>")),
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs,
                                        "//<![CDATA[\nvar a=1;\n"
                                        "//]]>")));
}

// An XHTML doctype on a page served as text/html: an HTML parser reads the
// script as text, so the markers go with the minification as before.
TEST_F(JavascriptFilterTest, XhtmlDoctypeOnHtmlPageIsMinified) {
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  ValidateExpected(
      "html doctype section",
      StrCat(
          kXhtmlDtd,
          absl::StrFormat(kInlineJs, absl::StrFormat(kCdataWrapper, kJsData))),
      StrCat(kXhtmlDtd, absl::StrFormat(kInlineJs, kJsMinData)));
}

// Response headers that are never finalized (as on Apache): the type the
// parse was started with decides.
TEST_F(JavascriptFilterTest, XmlStructureKeptWithoutFinalizedHeaders) {
  server_context()->set_response_headers_finalized(false);
  InitFiltersAndTest(100);
  for (const char* script :
       {"<![CDATA[\nvar ok = items[order[0]] > 0; var p = '<b>x</b>';\n//]]>",
        "<!--\nvar cfg = \"<![CDATA[\"; var d = 1;\n//-->"}) {
    const GoogleString html = absl::StrFormat(kInlineJs, script);
    SetupWriter();
    rewrite_driver()->StartParseWithType(StrCat(kTestDomain, "x.xhtml"),
                                         kContentTypeXhtml);
    rewrite_driver()->ParseText(html);
    rewrite_driver()->FinishParse();
    EXPECT_EQ(html, output_buffer_);
  }
}

// An inline script inside <noscript>, <noembed> or <noframes> never runs, and
// browsers may read it as the text of that element: it is not minified.
TEST_F(JavascriptFilterTest, InlineScriptInsideNoscriptLikeElementIsKept) {
  SetHtmlMimetype();
  InitFiltersAndTest(100);
  const GoogleString script = absl::StrFormat(kInlineScriptFormat, kJsData);
  ValidateNoChanges("noscript", StrCat("<noscript>", script, "</noscript>"));
  ValidateNoChanges("noembed",
                    StrCat("<noembed><p>", script, "</p></noembed>"));
  ValidateNoChanges("noframes", StrCat("<noframes>", script, "</noframes>"));
  ValidateExpected(
      "elsewhere", StrCat("<div>", script, "</div>"),
      StrCat("<div>", absl::StrFormat(kInlineScriptFormat, kJsMinData),
             "</div>"));
}

// The end tags of elements whose content a browser reads as text, in the
// case forms the table tests below use.
const char* const kTextElementNames[] = {
    "script",   "noscript", "noembed",  "noframes", "textarea", "title",
    "style",    "iframe",   "xmp",      "SCRIPT",   "NOSCRIPT", "TextArea",
    "TiTlE",    "STYLE",    "iFrame",   "Xmp",      "NoEmbed",  "NOFRAMES",
};

// Minification never joins "<" and a following regular expression into an
// end tag the script did not have, in a div or after a self-closed textarea
// tag.
TEST_F(JavascriptFilterTest, InlineMinifyDoesNotCreateTextElementEndTag) {
  SetHtmlMimetype();
  InitFilters();
  for (const char* name : kTextElementNames) {
    SCOPED_TRACE(name);
    const GoogleString script =
        StrCat("var ok = 1 < /* note */ /", name, "/ > 0;");
    const GoogleString minified = StrCat("var ok=1< /", name, "/>0;");
    EXPECT_EQ(StringPiece::npos,
              FindIgnoreCase(minified, StrCat("</", name)));
    ValidateExpected(StrCat("div_", name),
                     StrCat("<div>", absl::StrFormat(kInlineJs, script),
                            "</div>"),
                     StrCat("<div>", absl::StrFormat(kInlineJs, minified),
                            "</div>"));
    // After <textarea/> the script is the textarea's text, as in a browser,
    // and is left as it is.
    ValidateNoChanges(StrCat("textarea_", name),
                      StrCat("<textarea/>", absl::StrFormat(kInlineJs, script),
                             "</textarea>"));
  }
  // A script that has such an end tag is left as it is.
  ValidateNoChanges("existing",
                    absl::StrFormat(kInlineJs, "var s = \"</textarea>\";  "));
}

// Minification keeps the original script whenever the minified form has an
// end tag of an element whose content is read as text, wherever it is: here
// the minified form gains a "</textarea" and loses the one in a comment.
TEST_F(JavascriptFilterTest, MinifiedScriptWithTextElementEndTagIsNotUsed) {
  EXPECT_TRUE(JavascriptFilter::MinifiedScriptMayEndElement(
      "/* </textarea> */ var ok = 1 < /textarea/ > 0;",
      "var ok=1</textarea/>0;"));
  EXPECT_TRUE(JavascriptFilter::MinifiedScriptMayEndElement(
      "var s = \"</TITLE>\";  ", "var s=\"</TITLE>\";"));
  EXPECT_TRUE(JavascriptFilter::MinifiedScriptMayEndElement(
      "/* x */ var s = '</sCrIpT';", "var s='</sCrIpT';"));
  EXPECT_FALSE(JavascriptFilter::MinifiedScriptMayEndElement(
      "var ok = 1 < /textarea/ > 0;", "var ok=1< /textarea/>0;"));
  EXPECT_FALSE(JavascriptFilter::MinifiedScriptMayEndElement(
      "var s = \"</div>\";  ", "var s=\"</div>\";"));
}

// "<" and "</" at the very end of a script never form an end tag.
TEST_F(JavascriptFilterTest, InlineMinifyLessThanAtEndOfScript) {
  SetHtmlMimetype();
  InitFilters();
  for (const char* script :
       {"var ok = 1 <", "var ok = 1 <   ", "var ok = 1 </", "var ok = 1 < /",
        "var ok = 1 < /textarea"}) {
    SCOPED_TRACE(script);
    Parse("end", absl::StrFormat(kInlineJs, script));
    EXPECT_EQ(GoogleString::npos, FindIgnoreCase(output_buffer_, "1</t"))
        << output_buffer_;
  }
}

// Minification with the core filters and a nonce policy, after a self-closed
// textarea tag and inside a noscript.
class ContainerEndTagTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    SetHtmlMimetype();
    options()->SetRewriteLevel(RewriteOptions::kCoreFilters);
    rewrite_driver()->AddFilters();
  }
};

TEST_F(ContainerEndTagTest, MinifyDoesNotSynthesizeContainerEndTag) {
  ParseUrl(StrCat(kTestDomain, "textarea.html"),
           "<html><head><meta http-equiv=\"Content-Security-Policy\" "
           "content=\"script-src 'nonce-test'\"></head><body><textarea/>"
           "<script nonce=\"test\">"
           "var ok = 1 < /* note */ /textarea/>0;"
           "var t = \"<span id=promoted>m</span>\";"
           "</script></textarea></body></html>");
  EXPECT_EQ(GoogleString::npos, FindIgnoreCase(output_buffer_, "1</textarea"))
      << output_buffer_;
  // After <textarea/> the script is the textarea's text and is left as it is.
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find("var ok = 1 < /* note */ /textarea/>0;"))
      << output_buffer_;

  ParseUrl(StrCat(kTestDomain, "noscript.html"),
           "<html><head><meta http-equiv=\"Content-Security-Policy\" "
           "content=\"script-src 'nonce-test'\"></head><body><noscript>"
           "<script nonce=\"test\">"
           "var ok = 1 < /* note */ /noscript/ > 0;"
           "</script></noscript></body></html>");
  EXPECT_EQ(GoogleString::npos, FindIgnoreCase(output_buffer_, "1</noscript"))
      << output_buffer_;

  // A regular expression after "<" is still minified, keeping one space.
  ParseUrl(StrCat(kTestDomain, "benign.html"),
           "<html><head><meta http-equiv=\"Content-Security-Policy\" "
           "content=\"script-src 'nonce-test'\"></head><body>"
           "<script nonce=\"test\">"
           "var ok = 1 < /* note */ /style_token/.test(\"x\");"
           "</script></body></html>");
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find("var ok=1< /style_token/.test(\"x\");"))
      << output_buffer_;
}

// http://github.com/apache/incubator-pagespeed-mod/issues/324
TEST_F(JavascriptFilterTest, RetainExtraHeaders) {
  InitFilters();
  GoogleString url = StrCat(kTestDomain, kOrigJsName);
  SetResponseWithDefaultHeaders(url, kContentTypeJavascript, kJsData, 300);
  TestRetainExtraHeaders(kOrigJsName, kFilterId, "js");
}

// http://github.com/apache/incubator-pagespeed-mod/issues/327 -- we were
// previously busting regexps with backslashes in them.
TEST_F(JavascriptFilterTest, BackslashInRegexp) {
  InitFilters();
  GoogleString input = absl::StrFormat(kInlineJs, "/http:\\/\\/[^/]+\\//");
  ValidateNoChanges("backslash_in_regexp", input);
}

TEST_F(JavascriptFilterTest, WeirdSrcCrash) {
  InitFilters();
  // These used to crash due to bugs in the lexer breaking invariants some
  // filters relied on.
  //
  // Note that the attribute-value "foo<bar" gets converted into "foo%3Cbar"
  // by this line:
  //   const GoogleUrl resource_url(base_url(), input_url);
  // in CommonFilter::CreateInputResource.  Following that, resource_url.Spec()
  // has the %3C in it.  I guess that's probably the right thing to do, but
  // I was a little surprised.
  static const char kUrl[] = "foo%3Cbar";
  SetResponseWithDefaultHeaders(kUrl, kContentTypeJavascript, kJsData, 300);
  ValidateExpected("weird_attr", "<script src=foo<bar>Content",
                   StrCat("<script src=",
                          Encode("", kFilterId, "0", kUrl, "js"), ">Content"));
  ValidateNoChanges("weird_tag", "<script<foo>");
}

TEST_F(JavascriptFilterTest, MinificationFailure) {
  InitFilters();
  SetResponseWithDefaultHeaders("foo.js", kContentTypeJavascript,
                                "/* truncated comment", 100);
  ValidateNoChanges("fail", "<script src=foo.js></script>");

  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(1, minification_failures_->Get());
  EXPECT_EQ(0, num_uses_->Get());
  EXPECT_EQ(1, did_not_shrink_->Get());
}

TEST_F(JavascriptFilterTest, RewriteEs2020Script) {
  // A modern (ES2019/ES2020) script: destructuring declaration, nullish
  // coalescing, optional chaining, and an optional catch binding.  This must
  // minify -- and thus rewrite, without bumping the failure stat -- rather
  // than silently degrading to pass-through.  Both minifier generations
  // produce the same output for this input.
  const char kEs2020Js[] =
      "const { a } = window.cfg ?? {};\n"
      "try { a?.go(); } catch {}\n";
  const char kEs2020MinJs[] = "const{a}=window.cfg??{};try{a?.go();}catch{}";
  InitFilters();
  SetResponseWithDefaultHeaders("modern.js", kContentTypeJavascript, kEs2020Js,
                                100);
  const GoogleString expected_url =
      Encode("", kFilterId, "0", "modern.js", "js");
  ValidateExpected("rewrite_es2020", GenerateHtml("modern.js"),
                   GenerateHtml(expected_url.c_str()));
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());

  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, expected_url), &content));
  EXPECT_STREQ(kEs2020MinJs, content);
}

TEST_F(JavascriptFilterTest, KeepsLicenseComments) {
  // Licence comments (/*! ... */, @license, @preserve) survive minification
  // of the served resource; ordinary comments are still removed.
  const char kLicensedJs[] =
      "/*! Acme v1 (c) Acme, MIT */\n"
      "/* removed */\n"
      "var   a  =  1;\n"
      "/** @license Acme MIT */\n"
      "var   b  =  2;\n"
      "/* @preserve keep */\n"
      "var   c  =  3;\n";
  const char kLicensedMinJs[] =
      "/*! Acme v1 (c) Acme, MIT */var a=1;/** @license Acme MIT */"
      "var b=2;/* @preserve keep */var c=3;";
  InitFilters();
  SetResponseWithDefaultHeaders("licensed.js", kContentTypeJavascript,
                                kLicensedJs, 100);
  const GoogleString expected_url =
      Encode("", kFilterId, "0", "licensed.js", "js");
  ValidateExpected("keeps_license_comments", GenerateHtml("licensed.js"),
                   GenerateHtml(expected_url.c_str()));
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, expected_url), &content));
  EXPECT_STREQ(kLicensedMinJs, content);
}

TEST_F(JavascriptFilterTest, PreserveEs2020ReservedError) {
  // `enum` is reserved in all modes; the minifier must fail on it, preserve
  // the original resource, and bump the failure stat.
  InitFilters();
  SetResponseWithDefaultHeaders("foo.js", kContentTypeJavascript, "enum Foo{}",
                                100);
  ValidateNoChanges("preserve_es2020_reserved",
                    "<script src=foo.js></script>");
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(1, minification_failures_->Get());
}

TEST_F(JavascriptFilterTest, ExternalModuleScriptKeepsSrc) {
  // Browsers key modules by URL, and lazy chunks import the entry by its
  // original name. A renamed entry would be fetched and evaluated a second
  // time, so an external module keeps its src.
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kModuleJsData, 100);
  ValidateNoChanges(
      "external_module_keeps_src",
      StrCat("<script type=\"module\" src=\"", kOrigModuleName, "\"></script>",
             "<script type=\"module\" async src=\"", kOrigModuleName,
             "\"></script>"));
  EXPECT_EQ(0, num_uses_->Get());

  // Control: a classic script with the same src is still renamed.
  ValidateExpected("classic_same_src",
                   StrCat("<script src=\"", kOrigModuleName, "\"></script>"),
                   StrCat("<script src=\"",
                          Encode("sub/", kFilterId, "0", "module.js", "js"),
                          "\"></script>"));
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ModuleResourceFetchIsTokenizerMinified) {
  // Regression test: a `.pagespeed.jm.` URL for a module can
  // be fetched directly, with no HTML scan in front of it.  Module
  // eligibility used to be decided only in the HTML scanner, so this path
  // could minify a module with the legacy minifier -- which predates module
  // syntax and silently corrupts `5 .toString()` into the syntax error
  // `5.toString()`.  With one minifier left, no config on any node can reach
  // that path.
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kNumericMethodModuleJs, 100);
  GoogleString content;
  EXPECT_TRUE(FetchResourceUrl(
      StrCat(kTestDomain, Encode("sub/", kFilterId, "0", "module.js", "js")),
      &content));
  EXPECT_STREQ(kNumericMethodModuleMinJs, content);
}

TEST_F(JavascriptFilterTest, RewriteInlineModuleScript) {
  InitFilters();
  const GoogleString input =
      absl::StrFormat(kInlineModuleFormat, kModuleJsData);
  // Minified in place: the URL is unchanged, so relative imports and
  // import.meta are unaffected, and type="module" is untouched.
  ValidateExpected("rewrite_inline_module", input,
                   absl::StrFormat(kInlineModuleFormat, kModuleJsMinData));
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, InlineModuleClassBody) {
  // Class bodies are tokenizable, so the module minifies in place.
  InitFilters();
  const char kClassModule[] = "class F { m() {} }  export default F;";
  const GoogleString input = absl::StrFormat(kInlineModuleFormat, kClassModule);
  ValidateExpected(
      "inline_module_class_body", input,
      absl::StrFormat(kInlineModuleFormat, "class F{m(){}}export default F;"));
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(0, minification_failures_->Get());
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ModuleLibraryNotCanonicalized) {
  // A library-matching resource referenced from a module element must never
  // be swapped to the canonical library URL: module fetches are CORS-mode
  // (a canonical CDN URL without CORS headers fails to load outright) and
  // import.meta / relative-import resolution change with the host. The
  // rewrite context still classifies the URL as a library, so the element
  // passes through unchanged rather than being renamed.
  RegisterLibrary();
  InitFiltersAndTest(100);
  ValidateNoChanges(
      "module_library_not_canonicalized",
      StrCat("<script type=\"module\" src=\"", kOrigJsName, "\"></script>"));
}

TEST_F(JavascriptFilterTest, ModuleCanonicalizeOnlyConfigUntouched) {
  // With only canonicalize_javascript_libraries enabled (no external
  // rewriting), a module element must not enter the jm flow at all: the
  // canonicalize-only entry is deliberately dropped for modules, so the
  // element passes through with no rewrite context created.
  RegisterLibrary();
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateNoChanges(
      "module_canonicalize_only",
      StrCat("<script type=\"module\" src=\"", kOrigJsName, "\"></script>"));
  EXPECT_EQ(0, libraries_identified_->Get());
}

TEST_F(JavascriptFilterTest, ModuleCanonicalizationBlockedAfterClassicPrime) {
  // The canonicalize_url metadata is keyed by input URL and shared across
  // pages: a classic reference primes it, and a module element referencing
  // the same URL on a later page must still not be swapped. This pins the
  // Render-side gate; the HTML-scan entry cannot protect this case.
  RegisterLibrary();
  InitFiltersAndTest(100);
  ValidateExpected("classic_prime", GenerateHtml(kOrigJsName),
                   GenerateHtml(kLibraryUrl));
  ValidateNoChanges(
      "module_after_classic_prime",
      StrCat("<script type=\"module\" src=\"", kOrigJsName, "\"></script>"));
}

TEST_F(JavascriptFilterTest, ModuleWithIntegrityUntouched) {
  // Renaming or reminifying an integrity-bearing module would break its
  // subresource-integrity check in the browser. The attribute name match
  // is ASCII-case-insensitive.
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kModuleJsData, 100);
  ValidateNoChanges("module_with_integrity",
                    StrCat("<script type=\"module\" src=\"", kOrigModuleName,
                           "\" integrity=\"sha384-x\"></script>"
                           "<script type=\"module\" src=\"",
                           kOrigModuleName,
                           "\" Integrity=\"sha384-x\"></script>"));
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ClassicWithIntegrityUntouched) {
  // Renaming or reminifying an integrity-bearing classic script breaks its
  // subresource-integrity check in the browser just as it does for module
  // scripts, so it must pass through untouched. The attribute name match is
  // ASCII-case-insensitive.
  InitFiltersAndTest(100);
  ValidateNoChanges("classic_with_integrity",
                    StrCat("<script src=\"", kOrigJsName,
                           "\" integrity=\"sha384-x\"></script>"
                           "<script src=\"", kOrigJsName,
                           "\" Integrity=\"sha384-x\"></script>"));
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, InlineClassicWithIntegrityUntouched) {
  // The integrity= guard covers inline classic scripts too: the body must
  // pass through byte-for-byte rather than being minified in place.
  InitFilters();
  ValidateNoChanges("inline_classic_with_integrity",
                    StrCat("<script integrity=\"sha384-x\">", kJsData,
                           "</script>"));
  EXPECT_EQ(0, blocks_minified_->Get());
}

TEST_F(JavascriptFilterTest, UnrecognizedScriptLogGone) {
  // A module element must not trip the kUnknownScript "Unrecognized script"
  // info message. Pins the scanner classification: kUnknownScript is the only
  // path that emits this message.
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kModuleJsData, 100);
  Parse("module_not_unrecognized",
        StrCat("<script type=\"module\" src=\"", kOrigModuleName,
               "\"></script>"));
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(messages, ::testing::Not(::testing::HasSubstr(
                            "Unrecognized script")));
}

TEST_F(JavascriptFilterTest, DataScriptTypesNotUnrecognized) {
  // Data-only <script> blocks are not JavaScript, so they classify as
  // kUnknownScript, but they are deliberate, well-understood markup rather
  // than an authoring mistake. They must not emit the "Unrecognized script"
  // info message.
  InitFilters();
  Parse("data_scripts",
        "<script type=\"application/ld+json\">{\"@context\":\"x\"}</script>"
        "<script type=\"application/json\">{\"a\":1}</script>"
        "<script type=\"importmap\">{\"imports\":{}}</script>"
        "<script type=\"speculationrules\">{\"prefetch\":[]}</script>"
        "<script type=\"text/template\"><div></div></script>"
        // Normalization (case + surrounding whitespace) still recognizes them.
        "<script type=\"  Application/LD+JSON \">{}</script>");
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(messages,
              ::testing::Not(::testing::HasSubstr("Unrecognized script")));
}

TEST_F(JavascriptFilterTest, GenuinelyUnknownScriptStillLogs) {
  // A genuinely unrecognized script type must still emit the diagnostic; the
  // suppression is limited to the known data-block types.
  InitFilters();
  Parse("unknown_script", "<script type=\"text/x-nope\">not js</script>");
  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_THAT(messages, ::testing::HasSubstr("Unrecognized script"));
}

TEST_F(JavascriptFilterTest, ModuleNotRelocatedByMapRewriteDomain) {
  // Rewritten output URLs are encoded with UrlNamer::kSharded and rendered
  // back into the element, so with MapRewriteDomain configured the module
  // would be relocated to the CDN host. Module fetches are CORS-mode (the
  // fetch fails outright without Access-Control-Allow-Origin) and relative
  // imports re-resolve against the wrong host, so the src must be left
  // untouched instead.
  ASSERT_TRUE(AddRewriteDomainMapping(kCdnDomain, kTestDomain));
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kModuleJsData, 100);
  const GoogleString input =
      StrCat("<script type=\"module\" src=\"", kOrigModuleName, "\"></script>");
  ValidateNoChanges("module_map_rewrite_domain", input);
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ModuleNotRelocatedByShardDomain) {
  // Same relocation hazard via ShardDomain: the output URL would be encoded
  // onto one of the shard hosts, so the module src must stay on the origin
  // host.
  ASSERT_TRUE(
      AddShard(kTestDomain, StrCat(kShard1Domain, ",", kShard2Domain)));
  InitFilters();
  SetResponseWithDefaultHeaders(kOrigModuleName, kContentTypeJavascript,
                                kModuleJsData, 100);
  const GoogleString input =
      StrCat("<script type=\"module\" src=\"", kOrigModuleName, "\"></script>");
  ValidateNoChanges("module_shard_domain", input);
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ModuleScriptSrcAttributeWithoutValue) {
  // A src attribute with no value has no URL to resolve or rewrite; the
  // element must be left untouched.
  InitFilters();
  ValidateNoChanges("valueless_module_src",
                    "<script type=\"module\" src></script>");
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(0, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ClassicScriptRelocatedByMapRewriteDomain) {
  // Control: classic scripts are not CORS-mode, so relocating the rewritten
  // URL to the mapped domain remains correct and must stay byte-identical.
  ASSERT_TRUE(AddRewriteDomainMapping(kCdnDomain, kTestDomain));
  InitFiltersAndTest(100);
  ValidateExpected(
      "classic_map_rewrite_domain", GenerateHtml(kOrigJsName),
      GenerateHtml(StrCat(kCdnDomain, expected_rewritten_path_).c_str()));
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ClassicScriptRelocatedByShardDomain) {
  // Control: classic scripts still get relocated onto a shard host. The mock
  // hasher encodes to "0", which selects the first shard (the same selection
  // css_filter_test.cc relies on for its cdn1.com expectation).
  ASSERT_TRUE(
      AddShard(kTestDomain, StrCat(kShard1Domain, ",", kShard2Domain)));
  InitFiltersAndTest(100);
  ValidateExpected(
      "classic_shard_domain", GenerateHtml(kOrigJsName),
      GenerateHtml(StrCat(kShard1Domain, expected_rewritten_path_).c_str()));
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, ReuseRewrite) {
  InitFiltersAndTest(100);

  ValidateExpected("reuse_rewrite1", GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));
  // First time: We minify JS and use the minified version.
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(1, num_uses_->Get());

  ClearStats();
  ValidateExpected("reuse_rewrite2", GenerateHtml(kOrigJsName),
                   GenerateHtml(expected_rewritten_path_.c_str()));
  // Second time: We reuse the original rewrite.
  EXPECT_EQ(0, blocks_minified_->Get());
  EXPECT_EQ(1, num_uses_->Get());
}

TEST_F(JavascriptFilterTest, NoReuseInline) {
  InitFiltersAndTest(100);

  ValidateExpected("reuse_inline1", absl::StrFormat(kInlineJs, kJsData),
                   absl::StrFormat(kInlineJs, kJsMinData));
  // First time: We minify JS and use the minified version.
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(1, num_uses_->Get());

  ClearStats();
  ValidateExpected("reuse_inline2", absl::StrFormat(kInlineJs, kJsData),
                   absl::StrFormat(kInlineJs, kJsMinData));
  // Second time: Apparently we minify it again.
  // NOTE: This test is here to document current behavior. It should be fine
  // to change this behavior so that the rewrite is cached (although it may
  // not be worth it).
  EXPECT_EQ(1, blocks_minified_->Get());
  EXPECT_EQ(1, num_uses_->Get());
}

// See http://github.com/apache/incubator-pagespeed-mod/issues/542
TEST_F(JavascriptFilterTest, ExtraCdataOnMalformedInput) {
  InitFiltersAndTest(100);

  // This is an entirely bogus thing to have in a script tag, but that was
  // what was reported  by a user.  We were wrapping this an an extra CDATA
  // tag, so this test proves we are no longer doing that.
  static const char kIssue542LinkInScript[] =
      "<![CDATA[<link href='http://fonts.googleapis.com/css'>]]>";

  const GoogleString kHtmlInput = absl::StrFormat(
      kInlineScriptFormat, StrCat("\n", kIssue542LinkInScript, "\n").c_str());
  const GoogleString kHtmlOutput =
      absl::StrFormat(kInlineScriptFormat, kIssue542LinkInScript);
  ValidateExpected("broken_cdata", kHtmlInput, kHtmlOutput);
}

TEST_F(JavascriptFilterTest, ValidCdata) {
  InitFiltersAndTest(100);

  const GoogleString kHtmlInput = absl::StrFormat(
      kInlineScriptFormat,
      absl::StrFormat(kCdataWrapper, "alert ( 'foo' ) ; \n").c_str());
  const GoogleString kHtmlOutput =
      absl::StrFormat(kInlineScriptFormat,
                      absl::StrFormat(kCdataWrapper, "alert('foo');").c_str());
  ValidateExpected("valid_cdata", kHtmlInput, kHtmlOutput);
}

TEST_F(JavascriptFilterTest, FlushInInlineJS) {
  InitFilters();
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<html><body><script>  alert  (  'Hel");
  // Flush in middle of inline JS.
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("lo, World!'  )  </script></body></html>");
  rewrite_driver()->FinishParse();

  // Expect text to be rewritten because it is coalesced.
  // HtmlParse will send events like this to filter:
  //   StartElement script
  //   Flush
  //   Characters ...
  //   EndElement script
  EXPECT_EQ("<html><body><script>alert('Hello, World!')</script></body></html>",
            output_buffer_);
}

TEST_F(JavascriptFilterTest, FlushInEndTag) {
  InitFilters();
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html><body><script>  alert  (  'Hello, World!'  )  </scr");
  // Flush in middle of closing </script> tag.
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("ipt></body></html>");
  rewrite_driver()->FinishParse();

  // Expect text to be rewritten because it is coalesced.
  // HtmlParse will send events like this to filter:
  //   StartElement script
  //   Characters ...
  //   Flush
  //   EndElement script
  EXPECT_EQ("<html><body><script>alert('Hello, World!')</script></body></html>",
            output_buffer_);
}

TEST_F(JavascriptFilterTest, FlushAfterBeginScript) {
  InitFilters();
  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText("<html><body><script>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "alert  (  'Hello, World!'  )  </script>"
      "<script></script></body></html>");
  rewrite_driver()->FinishParse();

  // Expect text to be rewritten because it is coalesced.
  // HtmlParse will send events like this to filter:
  //   StartElement script
  //   Flush
  //   Characters ...
  //   EndElement script
  //   StartElement script
  //   EndElement script
  EXPECT_EQ(
      "<html><body><script>alert('Hello, World!')</script>"
      "<script></script></body></html>",
      output_buffer_);
}

TEST_F(JavascriptFilterTest, StripInlineWhitespaceFlush) {
  // Make sure we strip inline whitespace when minifying external scripts even
  // if there's a flush between open and close.
  InitFiltersAndTest(100);
  SetupWriter();
  const GoogleString kScriptTag =
      StrCat("<script type='text/javascript' src='", kOrigJsName, "'>");
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(kScriptTag);
  rewrite_driver()->ParseText("   \t\n");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText("   </script>\n");
  rewrite_driver()->FinishParse();
  const GoogleString expected =
      absl::StrFormat(kHtmlFormat, expected_rewritten_path_.c_str());
  EXPECT_EQ(expected, output_buffer_);
}

TEST_F(JavascriptFilterTest, Aris) {
  options()->EnableFilter(RewriteOptions::kDebug);
  InitFilters();

  const char introspective_js[] =
      "var script_tags = document.getElementsByTagName('script');";
  SetResponseWithDefaultHeaders("introspective.js", kContentTypeJavascript,
                                introspective_js, 100);

  Parse("introspective", GenerateHtml("introspective.js"));
  const GoogleString kInsertComment =
      StrCat(kIntrospectiveJS, "<!--",
             JavascriptCodeBlock::kIntrospectionComment, "-->");
  EXPECT_THAT(output_buffer_, ::testing::HasSubstr(kInsertComment));
}

// Only combining and inlining take away the address that such a script reads.
TEST_F(JavascriptFilterTest, RewriteScriptThatReadsItsAddress) {
  InitFilters();
  SetResponseWithDefaultHeaders("own_address.js", kContentTypeJavascript,
                                "var u = document.currentScript.src;", 100);
  const GoogleString rewritten =
      Encode("", kFilterId, "0", "own_address.js", "js");
  ValidateExpected("own_address", GenerateHtml("own_address.js"),
                   GenerateHtml(rewritten.c_str()));
}

TEST_F(JavascriptFilterTest, ArisSourceMaps) {
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  options()->EnableFilter(RewriteOptions::kDebug);
  InitFilters();

  const char introspective_js[] =
      "var script_tags = document.getElementsByTagName('script');";
  SetResponseWithDefaultHeaders("introspective.js", kContentTypeJavascript,
                                introspective_js, 100);

  Parse("introspective", GenerateHtml("introspective.js"));
  const GoogleString kInsertComment =
      StrCat(kIntrospectiveJS, "<!--",
             JavascriptCodeBlock::kIntrospectionComment, "-->");
  EXPECT_THAT(output_buffer_, ::testing::HasSubstr(kInsertComment));
}

TEST_F(JavascriptFilterTest, ArisCombineJs) {
  options()->EnableFilter(RewriteOptions::kCombineJavascript);
  options()->EnableFilter(RewriteOptions::kDebug);
  InitFilters();

  const char introspective_js[] =
      "var script_tags = document.getElementsByTagName('script');";
  SetResponseWithDefaultHeaders("introspective.js", kContentTypeJavascript,
                                introspective_js, 100);
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript, kJsData, 100);
  SetResponseWithDefaultHeaders("b.js", kContentTypeJavascript, kJsData, 100);

  static const char kHtmlBefore[] =
      "<script type='text/javascript' src='introspective.js'></script>\n"
      "<script type='text/javascript' src='a.js'></script>\n"
      "<script type='text/javascript' src='b.js'></script>\n";
  const GoogleString kHtmlAfter = StrCat(
      kIntrospectiveJS, "<!--", JavascriptCodeBlock::kIntrospectionComment,
      "-->\n", "<script src=\"a.js+b.js.pagespeed.jc.0.js\"></script>",
      "<script>eval(mod_pagespeed_0);</script>\n",
      "<script>eval(mod_pagespeed_0);</script>\n");
  Parse("introspective", kHtmlBefore);
  EXPECT_THAT(output_buffer_, ::testing::HasSubstr(kHtmlAfter));
}

void JavascriptFilterTest::SourceMapTest(StringPiece input_js,
                                         StringPiece expected_output_js,
                                         StringPiece expected_mapping_vlq) {
  UseMd5Hasher();
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  InitFilters();

  SetResponseWithDefaultHeaders("input.js", kContentTypeJavascript, input_js,
                                100);

  GoogleString expected_map =
      StrCat(")]}'\n{\"mappings\":\"", expected_mapping_vlq,
             "\",\"names\":[],"
             "\"sources\":[\"http://test.com/input.js?PageSpeed=off\"],"
             "\"version\":3}");

  GoogleString source_map_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinSourceMapId,
             hasher()->Hash(expected_map), "input.js", "map");

  GoogleString expected_output = expected_output_js.as_string();
  StrAppend(&expected_output,
            "\n"
            "//# sourceMappingURL=",
            source_map_url, "\n");

  const GoogleString rewritten_js_name =
      Encode("", RewriteOptions::kJavascriptMinId,
             hasher()->Hash(expected_output), "input.js", "js");
  ValidateExpected("source_maps", GenerateHtml("input.js"),
                   GenerateHtml(rewritten_js_name.c_str()));

  GoogleString output_js;
  EXPECT_TRUE(
      FetchResourceUrl(StrCat(kTestDomain, rewritten_js_name), &output_js));
  EXPECT_STREQ(expected_output, output_js);

  GoogleString map;
  EXPECT_TRUE(FetchResourceUrl(source_map_url, &map));
  EXPECT_STREQ(expected_map, map);

  // Test Resource flow without HTML flow.
  ServeResourceFromManyContexts(source_map_url, expected_map);

  // Test fetching Source Map with wrong/out-of-date hash.
  GoogleString different_hash_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinSourceMapId,
             "Different", "input.js", "map");
  ResponseHeaders map_headers;
  // Test both the uncached and cached case.
  for (int i = 0; i < 2; ++i) {
    EXPECT_TRUE(FetchResourceUrl(different_hash_url, &map, &map_headers));
    EXPECT_EQ(HttpStatus::kNotFound, map_headers.status_code());
    EXPECT_STREQ(RewriteContext::kHashMismatchMessage, map);
  }
}

TEST_F(JavascriptFilterTest, SourceMapsSimple) {
  const char input_js[] = "  foo  bar  ";
  const char expected_output_js[] = "foo bar";
  const char vlq[] =
      // Comment format: (gen_line, gen_col, src_file, src_line, src_col) token
      "AAAE,"  // (0,  0,  0,  0,  2)  foo [space]
      "IAAK";  // (0, +4, +0, +0, +5)  bar
  SourceMapTest(input_js, expected_output_js, vlq);
}

TEST_F(JavascriptFilterTest, SourceMapsMedium) {
  const char input_js[] =
      "alert     (    'hello, world!'    ) \n"
      " /* removed */ <!-- removed --> \n"
      " // single-line-comment\n"
      "document.write( \"<!-- comment -->\" );";
  const char expected_output_js[] =
      "alert('hello, world!')\n"
      "document.write(\"<!-- comment -->\");";
  const char vlq[] =
      // Comment format: (gen_line, gen_col, src_file, src_line, src_col) token
      "AAAA,"    // (0,   0,  0,  0,   0)  alert
      "KAAU,"    // (0,  +5, +0, +0, +10)  (
      "CAAK,"    // (0,  +1, +0, +0,  +5)  'hello, world!'
      "eAAmB;"   // (0, +15, +0, +0, +19)  )
      "AAGlC,"   // (1,   0, +0, +3, -34)  document.write(
      "eAAgB,"   // (1, +15, +0, +0, +16)  "<!-- comment -->"
      "kBAAmB";  // (1, +18, +0, +0, +19)  );
  SourceMapTest(input_js, expected_output_js, vlq);
}

TEST_F(JavascriptFilterTest, NoSourceMapJsCombine) {
  options()->EnableFilter(RewriteOptions::kCombineJavascript);
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  InitFilters();

  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript, kJsData, 100);
  SetResponseWithDefaultHeaders("b.js", kContentTypeJavascript, kJsData, 100);

  const char combined_name[] = "a.js+b.js.pagespeed.jc.0.js";

  static const char kHtmlBefore[] =
      "<script type='text/javascript' src='a.js'></script>\n"
      "<script type='text/javascript' src='b.js'></script>\n";
  GoogleString kHtmlAfter = StrCat("<script src=\"", combined_name,
                                   "\"></script>"
                                   "<script>eval(mod_pagespeed_0);</script>\n"
                                   "<script>eval(mod_pagespeed_0);</script>\n");
  ValidateExpected("introspective", kHtmlBefore, kHtmlAfter);

  // Note: There is no //# ScriptSourceMap in combine output.
  GoogleString expected_output = StrCat("var mod_pagespeed_0 = \"", kJsMinData,
                                        "\";\n"
                                        "var mod_pagespeed_0 = \"",
                                        kJsMinData, "\";\n");
  GoogleString output_js;
  EXPECT_TRUE(FetchResourceUrl(StrCat(kTestDomain, combined_name), &output_js));
  EXPECT_EQ(expected_output, output_js);
}

TEST_F(JavascriptFilterTest, SourceMapUnsanitaryUrl) {
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  InitFilters();
  // Most servers will ignore unknown query params.
  mock_url_fetcher()->set_strip_query_params(true);

  SetResponseWithDefaultHeaders("input.js", kContentTypeJavascript, kJsData,
                                100);

  GoogleString unsanitary_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinId, "0",
             "input.js?evil=\n", "js");

  GoogleString output_js;
  EXPECT_TRUE(FetchResourceUrl(unsanitary_url, &output_js));
  // Note: The important thing is that there's no newline in the mapping URL.
  GoogleString expected_output_js =
      StrCat(kJsMinData,
             "\n//# sourceMappingURL="
             "http://test.com/input.js,qevil=.pagespeed.sm.0.map\n");
  EXPECT_EQ(expected_output_js, output_js);
}

// For non-pagespeed input JS, we must add ?PageSpeed=off to the source URL
// to avoid IPRO rewriting the source. However, we should not add ?PageSpeed=off
// for .pagespeed. input files, because that doesn't make any sense.
// https://github.com/apache/incubator-pagespeed-mod/issues/1043
TEST_F(JavascriptFilterTest, ProperSourceMapForPagespeedInput) {
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  options()->EnableFilter(RewriteOptions::kOutlineJavascript);
  options()->set_js_outline_min_bytes(0);  // Make sure everything is outlined.
  UseMd5Hasher();  // We should use a real hasher for outlining.
  rewrite_driver_->AddFilters();

  const char input_js[] = "foo = 1;";
  GoogleString outlined_js_tail = Encode("", JsOutlineFilter::kFilterId,
                                         hasher()->Hash(input_js), "_", "js");

  const char expected_mapping_vlq[] = "AAAA,GAAI,CAAE";
  // Note: No ?PageSpeed=off
  GoogleString expected_source_map =
      StrCat(")]}'\n{\"mappings\":\"", expected_mapping_vlq,
             "\",\"names\":[],"
             "\"sources\":[\"",
             kTestDomain, outlined_js_tail,
             "\"],"
             "\"version\":3}");
  GoogleString source_map_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinSourceMapId,
             hasher()->Hash(expected_source_map), outlined_js_tail, "map");

  const char rewritten_js[] = "foo=1;";
  GoogleString expected_output_js = StrCat(rewritten_js,
                                           "\n"
                                           "//# sourceMappingURL=",
                                           source_map_url, "\n");
  GoogleString rewritten_js_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinId,
             hasher()->Hash(expected_output_js), outlined_js_tail, "js");

  GoogleString input_html = StrCat("<script>", input_js, "</script>");
  GoogleString expected_output_html =
      StrCat("<script src=\"", rewritten_js_url, "\"></script>");
  ValidateExpected("source_map_pagespeed", input_html, expected_output_html);

  GoogleString output_js;
  EXPECT_TRUE(FetchResourceUrl(rewritten_js_url, &output_js));
  EXPECT_EQ(expected_output_js, output_js);

  GoogleString source_map;
  EXPECT_TRUE(FetchResourceUrl(source_map_url, &source_map));
  EXPECT_EQ(expected_source_map, source_map);
}

TEST_F(JavascriptFilterTest, SourceMapOnDemandNotEnabled) {
  options()->DisableFilter(RewriteOptions::kIncludeJsSourceMaps);
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();

  // From SourceMapsSimple
  const char input_js[] = "  foo  bar  ";
  const char expected_vlq[] = "AAAE,IAAK";
  GoogleString expected_map =
      StrCat(")]}'\n{\"mappings\":\"", expected_vlq,
             "\",\"names\":[],"
             "\"sources\":[\"http://test.com/input.js?PageSpeed=off\"],"
             "\"version\":3}");

  SetResponseWithDefaultHeaders("input.js", kContentTypeJavascript, input_js,
                                100);

  GoogleString source_map_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinSourceMapId, "0",
             "input.js", "map");

  GoogleString source_map;
  EXPECT_TRUE(FetchResourceUrl(source_map_url, &source_map));
  EXPECT_STREQ(expected_map, source_map);
}

// If JS isn't optimizable, do not fallback to serving js for source_map!
TEST_F(JavascriptFilterTest, SourceMapNoOpt) {
  options()->EnableFilter(RewriteOptions::kIncludeJsSourceMaps);
  InitFilters();

  // Empty contents (not optimizable).
  SetResponseWithDefaultHeaders("input.js", kContentTypeJavascript, "", 100);

  GoogleString source_map_url =
      Encode(kTestDomain, RewriteOptions::kJavascriptMinSourceMapId, "0",
             "input.js", "map");

  // Test both the uncached and cached case.
  for (int i = 0; i < 2; ++i) {
    GoogleString map;
    // Note: Right now we are failing the fetch in this case, but 404ing would
    // also be reasonable. If we change that, update this test.
    EXPECT_FALSE(FetchResourceUrl(source_map_url, &map));
  }
}

TEST_F(JavascriptFilterTest, InlineAndNotExternal) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
  options()->DisableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("inline_not_external",
                   StrCat(absl::StrFormat(kInlineJs, kJsData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)),
                   StrCat(absl::StrFormat(kInlineJs, kJsMinData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)));
}

TEST_F(JavascriptFilterTest, InlineAndNotExternalPreserve) {
  // js_preserve_urls should not affect minification of inline JS.
  options()->set_js_preserve_urls(true);
  options()->set_in_place_preemptive_rewrite_javascript(false);
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
  options()->DisableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("inline_not_external",
                   StrCat(absl::StrFormat(kInlineJs, kJsData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)),
                   StrCat(absl::StrFormat(kInlineJs, kJsMinData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)));
}

TEST_F(JavascriptFilterTest, InlineAndCanonicalNotExternal) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
  options()->EnableFilter(RewriteOptions::kCanonicalizeJavascriptLibraries);
  options()->DisableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected("inline_and_canonical_and_not_external",
                   StrCat(absl::StrFormat(kInlineJs, kJsData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)),
                   StrCat(absl::StrFormat(kInlineJs, kJsMinData),
                          absl::StrFormat(kHtmlFormat, kOrigJsName)));
}

TEST_F(JavascriptFilterTest, ExternalAndNotInline) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  options()->DisableFilter(RewriteOptions::kRewriteJavascriptInline);
  rewrite_driver_->AddFilters();
  InitTest(100);
  ValidateExpected(
      "external_not_inline",
      StrCat(absl::StrFormat(kInlineJs, kJsData),
             absl::StrFormat(kHtmlFormat, kOrigJsName)),
      StrCat(absl::StrFormat(kInlineJs, kJsData),
             absl::StrFormat(kHtmlFormat, expected_rewritten_path_.c_str())));
}

TEST_F(JavascriptFilterTest, ContentTypeValidation) {
  ValidateFallbackHeaderSanitization(kFilterId);
}

// A file the origin labels text/plain is not minified.
TEST_F(JavascriptFilterTest, NotRewrittenWhenOriginTypeIsNotScript) {
  InitFilters();
  SetResponseWithDefaultHeaders("note.txt", kContentTypeText, kJsData, 100);
  ValidateNoChanges("origin_type_not_script", GenerateHtml("note.txt"));
  GoogleString content;
  EXPECT_FALSE(
      FetchResource(kTestDomain, kFilterId, "note.txt", "js", &content));
  EXPECT_EQ(0, blocks_minified_->Get());
}

TEST_F(JavascriptFilterTest, BasicCsp) {
  InitFilters();
  EnableDebug();

  SetResponseWithDefaultHeaders("scripts/a.js", kContentTypeJavascript, kJsData,
                                100);
  SetResponseWithDefaultHeaders("uploads/sneaky.png", kContentTypeJavascript,
                                kJsData, 100);

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src */scripts/;  default-src */uploads/\">";

  ValidateExpected(
      "basic_csp",
      StrCat(kCsp, ScriptSrc("scripts/a.js"), ScriptSrc("uploads/sneaky.png")),
      StrCat(kCsp, ScriptSrc(Encode("scripts/", "jm", "0", "a.js", "js")),
             ScriptSrc("uploads/sneaky.png"),
             "<!--The preceding resource was not rewritten "
             "because CSP disallows its fetch-->"));
}

TEST_F(JavascriptFilterTest, RenderCsp) {
  InitFilters();
  EnableDebug();

  SetResponseWithDefaultHeaders("scripts/a.js", kContentTypeJavascript, kJsData,
                                100);
  SetResponseWithDefaultHeaders("uploads/sneaky.png", kContentTypeJavascript,
                                kJsData, 100);

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src */scripts/a.js;\">";

  // First try w/o CSP, should rewrite.
  ValidateExpected("no_csp", ScriptSrc("scripts/a.js"),
                   ScriptSrc(Encode("scripts/", "jm", "0", "a.js", "js")));

  // Now render again w/CSP -- blocked since .pagespeed. resource isn't
  // permitted.
  ValidateExpected(
      "render_csp", StrCat(kCsp, ScriptSrc("scripts/a.js")),
      StrCat(kCsp, ScriptSrc("scripts/a.js"),
             "<!--PageSpeed output (by JavascriptFilter) not permitted by "
             "Content Security Policy-->"));
}

TEST_F(JavascriptFilterTest, CspIrrelevant) {
  InitFilters();
  EnableDebug();

  SetResponseWithDefaultHeaders("scripts/a.js", kContentTypeJavascript, kJsData,
                                100);

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src https:\">";

  ValidateExpected(
      "basic_csp", StrCat(kCsp, ScriptSrc("scripts/a.js")),
      StrCat(kCsp, ScriptSrc(Encode("scripts/", "jm", "0", "a.js", "js"))));
}

TEST_F(JavascriptFilterTest, InlineCsp) {
  InitFilters();
  EnableDebug();

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src */scripts/;  default-src */uploads/\">";
  static const char kScript[] = "<script> var a  = 42;</script>";

  ValidateExpected(
      "inline_csp", StrCat(kCsp, kScript),
      StrCat(kCsp, kScript,
             "<!--Avoiding modifying inline script with CSP present-->"));
}

TEST_F(JavascriptFilterTest, InlineCsp2) {
  InitFilters();
  EnableDebug();

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"default-src */uploads/\">";
  static const char kScript[] = "<script> var a  = 42;</script>";

  ValidateExpected(
      "inline_csp2", StrCat(kCsp, kScript),
      StrCat(kCsp, kScript,
             "<!--Avoiding modifying inline script with CSP present-->"));
}

TEST_F(JavascriptFilterTest, InlineCsp3) {
  InitFilters();
  EnableDebug();

  // This one doesn't restrict scripts.
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src */uploads/\">";
  static const char kScript[] = "<script> var a  = 42;</script>";
  static const char kScriptMin[] = "<script>var a=42;</script>";

  ValidateExpected("inline_csp3", StrCat(kCsp, kScript),
                   StrCat(kCsp, kScriptMin));
}

TEST_F(JavascriptFilterTest, InlineCspNonceOrUnsafeInlineMinifies) {
  InitFilters();
  EnableDebug();

  static const char kScript[] =
      "<script nonce=\"abc123\"> var a  = 42;</script>";
  static const char kScriptMin[] =
      "<script nonce=\"abc123\">var a=42;</script>";
  static const char kNonceCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src 'nonce-abc123'\">";
  ValidateExpected("inline_csp_nonce", StrCat(kNonceCsp, kScript),
                   StrCat(kNonceCsp, kScriptMin));

  static const char kUnsafeInlineCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src 'unsafe-inline'\">";
  ValidateExpected("inline_csp_unsafe_inline",
                   StrCat(kUnsafeInlineCsp, kScript),
                   StrCat(kUnsafeInlineCsp, kScriptMin));
}

TEST_F(JavascriptFilterTest, InlineCspHashLeavesScriptUnchanged) {
  InitFilters();
  EnableDebug();

  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src 'sha256-abc123' 'nonce-abc123'\">";
  static const char kScript[] =
      "<script nonce=\"abc123\"> var a  = 42;</script>";
  ValidateExpected(
      "inline_csp_hash", StrCat(kCsp, kScript),
      StrCat(kCsp, kScript,
             "<!--Avoiding modifying inline script with CSP present-->"));
}

TEST_F(JavascriptFilterTest, CspBaseUri) {
  InitFilters();
  EnableDebug();
  SetResponseWithDefaultHeaders("scripts/a.js", kContentTypeJavascript, kJsData,
                                100);

  static const char kCspAndBase[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"base-uri whatever; script-src *\">"
      "<base href=\"http://test.com/\">";

  ValidateExpected(
      "base_uri_csp",
      StrCat(kCspAndBase, ScriptSrc("scripts/a.js"),
             ScriptSrc("http://test.com/scripts/a.js")),
      StrCat(kCspAndBase,
             "<!--Unable to check safety of a base with CSP base-uri, "
             "proceeding conservatively.-->",
             ScriptSrc("scripts/a.js"),
             ScriptSrc("http://test.com/scripts/a.js.pagespeed.jm.0.js")));
}

// Script on a page whose charset can have an ASCII byte inside a character.
TEST_F(JavascriptFilterTest, InlineScriptInOtherCharsets) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
  rewrite_driver_->AddFilters();
  static const char kAscii[] = "<script>a  =  'e' ;</script>";
  static const char kAsciiMin[] = "<script>a='e';</script>";
  static const char kOther[] = "<script>a  =  '\x83\x5c' ;</script>";
  static const char kLatin1[] = "<script>a  =  '\xe9' ;</script>";
  static const char kLatin1Min[] = "<script>a='\xe9';</script>";
  static const char kUtf8[] = "<script>a  =  '\xc3\xa9' ;</script>";
  static const char kUtf8Min[] = "<script>a='\xc3\xa9';</script>";

  ValidateNoChanges("sjis", StrCat("<meta charset=\"shift_jis\">", kOther));
  ValidateExpected("sjis_ascii", StrCat("<meta charset=\"shift_jis\">", kAscii),
                   StrCat("<meta charset=\"shift_jis\">", kAsciiMin));
  ValidateExpected("latin1", StrCat("<meta charset=\"iso-8859-1\">", kLatin1),
                   StrCat("<meta charset=\"iso-8859-1\">", kLatin1Min));
  ValidateExpected("utf8", StrCat("<meta charset=\"utf-8\">", kUtf8),
                   StrCat("<meta charset=\"utf-8\">", kUtf8Min));
  ValidateExpected("unknown_utf8", kUtf8, kUtf8Min);
  ValidateExpected("sjis_utf8", StrCat("<meta charset=\"shift_jis\">", kUtf8),
                   StrCat("<meta charset=\"shift_jis\">", kUtf8Min));
  ValidateExpected("unknown", kLatin1, kLatin1Min);

  // Other text that is left alone.
  static const char kBeforeBackslash[] =
      "<script>a  =  '\xe2\x80\xa6\\n' ;</script>";
  ValidateNoChanges("unknown_backslash", kBeforeBackslash);
  ValidateExpected("utf8_backslash",
                   StrCat("<meta charset=\"utf-8\">", kBeforeBackslash),
                   "<meta charset=\"utf-8\">"
                   "<script>a='\xe2\x80\xa6\\n';</script>");
  // Other text that is left alone.
  static const char kJoined[] =
      "<script>a  =  [b.\xc3\xa9\xc3\xa9\xe9 ]</script>";
  ValidateNoChanges("unknown_joined", kJoined);
  // White space and a line end that are only that in UTF-8.
  ValidateNoChanges("unknown_space", "<script>a  =\xc2\xa0 1 ;</script>");
  ValidateExpected("utf8_space",
                   "<meta charset=\"utf-8\"><script>a  =\xc2\xa0 1 ;</script>",
                   "<meta charset=\"utf-8\"><script>a=1;</script>");
  ValidateNoChanges("latin1_line",
                    "<meta charset=\"iso-8859-1\">"
                    "<script>a  =  1 // b \xe2\x80\xa8 c = 2</script>");
  // UTF-16 and ISO-2022-JP.
  ValidateNoChanges("unknown_escape", "<script>a  =  '\x1b$B' ;</script>");
}

TEST_F(JavascriptFilterTest, ExternalScriptInOtherCharsets) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  SetResponseWithDefaultHeaders("latin1.js", kContentTypeJavascript,
                                "a  =  '\xe9' ;", 100);
  SetResponseWithDefaultHeaders("utf8.js", kContentTypeJavascript,
                                "a  =  '\xe2\x80\xa6\\n' ;", 100);
  static const char kSjis[] = "<meta charset=\"shift_jis\">";
  static const char kLatin1[] = "<meta charset=\"iso-8859-1\">";
  static const char kUtf8[] = "<meta charset=\"utf-8\">";
  const GoogleString latin1 = ScriptSrc("latin1.js");
  const GoogleString latin1_min =
      ScriptSrc(Encode("", kFilterId, "0", "latin1.js", "js"));
  const GoogleString utf8 = ScriptSrc("utf8.js");
  const GoogleString utf8_min =
      ScriptSrc(Encode("", kFilterId, "0", "utf8.js", "js"));

  // The result for one kind of page is not used for another.
  ValidateExpected("latin1", StrCat(kLatin1, latin1),
                   StrCat(kLatin1, latin1_min));
  ValidateExpected("unknown_latin1", latin1, latin1_min);
  ValidateExpected("utf8", StrCat(kUtf8, utf8), StrCat(kUtf8, utf8_min));
  ValidateNoChanges("unknown_utf8", utf8);
  ValidateNoChanges("sjis_utf8", StrCat(kSjis, utf8));
  ValidateNoChanges("latin1_utf8", StrCat(kLatin1, utf8));

  // The script's own charset comes first.
  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &headers);
  static const char kScript[] = "a  =  '\xe2\x80\xa6\\n' ;";
  static const char kMinified[] = "a='\xe2\x80\xa6\\n';";
  headers.Replace(HttpAttributes::kContentType,
                  "text/javascript; charset=utf-8");
  SetFetchResponse(AbsolutifyUrl("own.js"), headers, kScript);
  headers.Replace(HttpAttributes::kContentType,
                  "text/javascript; charset=\"utf-8\"");
  SetFetchResponse(AbsolutifyUrl("quoted.js"), headers, kScript);
  headers.Replace(HttpAttributes::kContentType,
                  "text/javascript; charset=shift_jis");
  SetFetchResponse(AbsolutifyUrl("sjis.js"), headers, kScript);
  SetFetchResponse(AbsolutifyUrl("sjis_bom.js"), headers,
                   StrCat(kUtf8Bom, kScript));
  for (const char* name : {"own.js", "quoted.js"}) {
    ValidateExpected(
        name, StrCat(kSjis, ScriptSrc(name)),
        StrCat(kSjis, ScriptSrc(Encode("", kFilterId, "0", name, "js"))));
  }
  ValidateNoChanges("own_sjis", StrCat(kUtf8, ScriptSrc("sjis.js")));

  // A byte order mark comes before all of these, and is kept.
  const GoogleString with_bom = Encode("", kFilterId, "0", "sjis_bom.js", "js");
  ValidateExpected("bom", StrCat(kSjis, ScriptSrc("sjis_bom.js")),
                   StrCat(kSjis, ScriptSrc(with_bom)));
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(AbsolutifyUrl(with_bom), &content));
  EXPECT_EQ(StrCat(kUtf8Bom, kMinified), content);

  // A charset that is not a plain value is not in the header of the rewritten
  // script, so that would be read differently.
  headers.Replace(HttpAttributes::kContentType,
                  "text/javascript; charset=\" utf-8 \"");
  SetFetchResponse(AbsolutifyUrl("spaces.js"), headers, "a  =  '\xc3\xa9' ;");
  ValidateNoChanges("spaces", StrCat(kUtf8, ScriptSrc("spaces.js")));
}

// Where there is no page, only the script itself can say that it is UTF-8.
TEST_F(JavascriptFilterTest, RebuiltScriptInUnknownCharset) {
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  rewrite_driver_->AddFilters();
  static const char kScript[] = "a  =  '\xe2\x80\xa6\\n' ;";
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript, kScript, 100);
  SetResponseWithDefaultHeaders("bom.js", kContentTypeJavascript,
                                StrCat(kUtf8Bom, kScript), 100);
  SetResponseWithDefaultHeaders("b.js", kContentTypeJavascript,
                                "a  =  '\xc3\xa9' ;", 100);
  GoogleString content;
  ASSERT_TRUE(FetchResourceUrl(
      AbsolutifyUrl(Encode("", kFilterId, "0", "a.js", "js")), &content));
  EXPECT_EQ(kScript, content);
  ASSERT_TRUE(FetchResourceUrl(
      AbsolutifyUrl(Encode("", kFilterId, "0", "bom.js", "js")), &content));
  EXPECT_EQ(StrCat(kUtf8Bom, "a='\xe2\x80\xa6\\n';"), content);
  ASSERT_TRUE(FetchResourceUrl(
      AbsolutifyUrl(Encode("", kFilterId, "0", "b.js", "js")), &content));
  EXPECT_EQ("a='\xc3\xa9';", content);
}

}  // namespace net_instaweb

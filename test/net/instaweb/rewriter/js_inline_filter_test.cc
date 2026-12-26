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

#include "net/instaweb/rewriter/public/js_inline_filter.h"

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

namespace {

class JsInlineFilterTest : public RewriteTestBase {
 public:
  JsInlineFilterTest() : filters_added_(false) {}

 protected:
  // TODO(matterbury): Delete this method as it should be redundant.
  void SetUp() override { RewriteTestBase::SetUp(); }

  void TestInlineJavascript(const GoogleString& html_url,
                            const GoogleString& js_url,
                            const GoogleString& js_original_inline_body,
                            const GoogleString& js_outline_body,
                            bool expect_inline) {
    TestInlineJavascriptGeneral(
        html_url,
        "",  // don't use a doctype for these tests
        js_url, js_url, js_original_inline_body, js_outline_body,
        js_outline_body,  // expect ouline body to be inlined verbatim
        expect_inline, "");
  }

  void TestNoInlineJavascript(const GoogleString& html_url,
                              const GoogleString& js_url,
                              const GoogleString& js_original_inline_body,
                              const GoogleString& js_outline_body,
                              const GoogleString& debug_message) {
    TestInlineJavascriptGeneral(
        html_url,
        "",  // don't use a doctype for these tests
        js_url, js_url, js_original_inline_body, js_outline_body,
        js_outline_body,  // expect ouline body to be inlined verbatim
        false,            // Not inlined
        debug_message);
  }

  void TestInlineJavascriptXhtml(const GoogleString& html_url,
                                 const GoogleString& js_url,
                                 const GoogleString& js_outline_body,
                                 bool expect_inline) {
    TestInlineJavascriptGeneral(
        html_url, kXhtmlDtd, js_url, js_url,
        "",  // use an empty original inline body for these tests
        js_outline_body,
        // Expect outline body to get surrounded by a CDATA block:
        "//<![CDATA[\n" + js_outline_body + "\n//]]>", expect_inline, "");
  }

  void TestInlineJavascriptGeneral(const GoogleString& html_url,
                                   const GoogleString& doctype,
                                   const GoogleString& js_url,
                                   const GoogleString& js_out_url,
                                   const GoogleString& js_original_inline_body,
                                   const GoogleString& js_outline_body,
                                   const GoogleString& js_expected_inline_body,
                                   bool expect_inline,
                                   const GoogleString& debug_string) {
    if (!filters_added_) {
      options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
      rewrite_driver()->AddFilters();
      filters_added_ = true;
    }

    // Specify the input and expected output.
    if (!doctype.empty()) {
      SetDoctype(doctype);
    }

    const char kHtmlTemplate[] =
        "<head>\n"
        "  <script src=\"%s\">%s</script>%s\n"
        "</head>\n"
        "<body>Hello, world!</body>\n";

    const GoogleString html_input = absl::StrFormat(
        kHtmlTemplate, js_url.c_str(), js_original_inline_body.c_str(), "");

    const GoogleString outline_html_output = absl::StrFormat(
        kHtmlTemplate, js_out_url.c_str(), js_original_inline_body.c_str(), "");

    const GoogleString expected_output =
        (!expect_inline ? outline_html_output
                        : "<head>\n"
                          "  <script>" +
                              js_expected_inline_body +
                              "</script>\n"
                              "</head>\n"
                              "<body>Hello, world!</body>\n");

    const GoogleString outline_debug_html_output =
        debug_string.empty()
            ? outline_html_output
            : absl::StrFormat(kHtmlTemplate, js_out_url.c_str(),
                              js_original_inline_body.c_str(),
                              StrCat("<!--", debug_string, "-->").c_str());

    // Put original Javascript file into our fetcher.
    ResponseHeaders default_js_header;
    SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_js_header);
    SetFetchResponse(js_url, default_js_header, js_outline_body);

    // Rewrite the HTML page.
    ValidateExpectedUrl(html_url, html_input, expected_output);

    if (!expect_inline) {
      TurnOnDebug();
      ValidateExpectedUrl(html_url, html_input, outline_debug_html_output);
    }
  }

  void TurnOnDebug() {
    options()->ClearSignatureForTesting();
    options()->ForceEnableFilter(RewriteOptions::kDebug);
    server_context()->ComputeSignature(options());
  }

 private:
  bool filters_added_;
};

TEST_F(JsInlineFilterTest, DoInlineJavascriptNoMimetype) {
  // Simple case:
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "function id(x) { return x; }\n", true);
}

TEST_F(JsInlineFilterTest, DoInlineJavascriptSimpleHtml) {
  SetHtmlMimetype();

  // Simple case:
  TestInlineJavascript("http://www.example.com/index.html",
                       "http://www.example.com/script.js", "",
                       "function id(x) { return x; }\n", true);
}

TEST_F(JsInlineFilterTest, DoNotInlineDeferScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateNoChanges("defer", "<script src=\"script.js\" defer></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineDeferScriptWithWhitespace) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // Once the non-sync bail fires, Characters() must not strip the
  // intra-element whitespace either: the tag round-trips unchanged.
  ValidateNoChanges("defer_ws", "<script src=\"script.js\" defer> </script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineAsyncScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateNoChanges("async", "<script src=\"script.js\" async></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineAsyncDeferScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateNoChanges("async_defer",
                    "<script src=\"script.js\" async defer></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineForEventScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // IE legacy for=/event= scripts don't run synchronously either.
  ValidateNoChanges(
      "for_event",
      "<script src=\"script.js\" for=\"window\" event=\"onclick\"></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineForOnlyScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // HTML5: for= without event= means the script must not execute at all,
  // even with the magic value that would be ignored if event= were present.
  // Inlining it would make a never-running script execute synchronously.
  ValidateNoChanges("for_only",
                    "<script src=\"script.js\" for=\"window\"></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineEventOnlyScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // Same for event= without for=.
  ValidateNoChanges("event_only",
                    "<script src=\"script.js\" event=\"onload\"></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoInlineSyncScriptControl) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // Same setup without async/defer must still inline.
  ValidateExpected("sync_control", "<script src=\"script.js\"></script>",
                   StrCat("<script>", kJs, "</script>"));
  EXPECT_EQ(1, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoInlineForWindowOnloadScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // HTML5 says for="window" event="onload" is handled as if absent, so the
  // scanner reports kExecuteSync and inlining proceeds. RenderInline only
  // deletes src=; the for/event attributes are preserved.
  ValidateExpected(
      "for_window_onload",
      "<script src=\"script.js\" for=\"window\" event=\"onload\"></script>",
      StrCat("<script for=\"window\" event=\"onload\">", kJs, "</script>"));
  EXPECT_EQ(1, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DeferScriptDebugMessage) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  EnableDebug();

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateExpected("defer_debug", "<script src=\"script.js\" defer></script>",
                   "<script src=\"script.js\" defer></script>"
                   "<!--JS not inlined because of the async, defer, for, "
                   "or event attribute-->");
}

// Inlining would drop integrity= enforcement (browsers ignore it on an inline
// script), so the check the author asked for would stop happening. The match
// is ASCII-case-insensitive.
TEST_F(JsInlineFilterTest, DoNotInlineIntegrityScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  EnableDebug();

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateExpected("integrity_debug",
                   "<script src=\"script.js\" Integrity=\"sha384-x\"></script>",
                   "<script src=\"script.js\" Integrity=\"sha384-x\"></script>"
                   "<!--JS not inlined because of the integrity "
                   "attribute-->");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

// Browsers fire a script's load event only when it comes from a URL.
TEST_F(JsInlineFilterTest, DoNotInlineScriptWithOnload) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  EnableDebug();

  static const char kJs[] = "function init() {}\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateExpected("onload",
                   "<script src=\"script.js\" OnLoad=\"init()\"></script>",
                   "<script src=\"script.js\" OnLoad=\"init()\"></script>"
                   "<!--JS not inlined because of the onload attribute-->");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());

  // A script that is inlined was loaded, so onerror has nothing to do.
  ValidateExpected(
      "onerror", "<script src=\"script.js\" onerror=\"init()\"></script>",
      StrCat("<script onerror=\"init()\">", kJs, "</script>"));
}

// Browsers may read the content of <noscript>, <noembed> and <noframes> as
// text that ends at the element's first end tag, and a script there never
// runs: such scripts are not inlined. A script elsewhere still is.
TEST_F(JsInlineFilterTest, ScriptInsideNoscriptLikeElementIsNotInlined) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "var s = 'a';\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateNoChanges("noscript",
                    "<noscript><script src=\"script.js\"></script></noscript>");
  ValidateNoChanges("noembed",
                    "<noembed><p><script src=\"script.js\"></script></p>"
                    "</noembed>");
  ValidateNoChanges("noframes",
                    "<noframes><script src=\"script.js\"></script></noframes>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
  ValidateExpected("elsewhere",
                   "<div><script src=\"script.js\"></script></div>",
                   StrCat("<div><script>", kJs, "</script></div>"));
}

TEST_F(JsInlineFilterTest, DoNotInlineModuleScript) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  static const char kJs[] = "export function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  // Inlining a module would change the base URL its relative imports resolve
  // against, change import.meta.url, and drop the CORS-mode fetch context.
  ValidateNoChanges("module",
                    "<script src=\"script.js\" type=\"module\"></script>");
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, ModuleScriptDebugMessage) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  EnableDebug();

  static const char kJs[] = "export function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  ValidateExpected("module_debug",
                   "<script src=\"script.js\" type=\"module\"></script>",
                   "<script src=\"script.js\" type=\"module\"></script>"
                   "<!--JS not inlined: module scripts are never inlined "
                   "(import resolution and fetch semantics would change)-->");
}

class JsInlineFilterTestCustomOptions : public JsInlineFilterTest {
 protected:
  void SetUp() override {}
};

TEST_F(JsInlineFilterTestCustomOptions, InlineJsPreserveURLSOn) {
  // Make sure that we don't inline when preserve urls is on.
  options()->set_js_preserve_urls(true);
  // Fixture SetUp is empty by design; the real SetUp runs here.
  // NOLINTNEXTLINE(bugprone-parent-virtual-call)
  JsInlineFilterTest::SetUp();
  SetHtmlMimetype();

  // Simple case:
  TestInlineJavascript("http://www.example.com/index.html",
                       "http://www.example.com/script.js", "",
                       "function id(x) { return x; }\n", false);
}

TEST_F(JsInlineFilterTest, DoInlineJavascriptSimpleXhtml) {
  SetXhtmlMimetype();

  // Simple case:
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "function id(x) { return x; }\n", true);
}

// CE-HTML is XHTML: an inlined script is written as XML, in CDATA.
TEST_F(JsInlineFilterTest, InlinedScriptOnCeHtmlPageIsInCdata) {
  SetMimetype("application/ce-html+xml");
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "var label = \"<b/>\";\n", true);
}

TEST_F(JsInlineFilterTest, DoInlineJavascriptWhitespace) {
  SetHtmlMimetype();

  // Whitespace between <script> and </script>:
  TestInlineJavascript("http://www.example.com/index2.html",
                       "http://www.example.com/script2.js", "\n    \n  ",
                       "function id(x) { return x; }\n", true);
}

TEST_F(JsInlineFilterTest, DoInlineJavascriptDifferentDomain) {
  options()->AddInlineUnauthorizedResourceType(semantic_type::kScript);
  SetHtmlMimetype();
  TestInlineJavascript("http://www.example.net/index.html",
                       "http://scripts.example.org/script2.js", "",
                       "function id(x) { return x; }\n", true);
  EXPECT_EQ(1, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineJavascriptDifferentDomain) {
  // Different domains:
  GoogleUrl gurl("http://scripts.example.org/script.js");
  TestNoInlineJavascript(
      "http://www.example.net/index.html", gurl.Spec().as_string(), "",
      "function id(x) { return x; }\n",
      rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
          gurl, RewriteDriver::InputRole::kScript));
  EXPECT_EQ(0, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

TEST_F(JsInlineFilterTest, DoNotInlineJavascriptInlineContents) {
  // Inline contents:
  TestInlineJavascript("http://www.example.com/index.html",
                       "http://www.example.com/script.js", "{\"json\": true}",
                       "function id(x) { return x; }\n", false);
}

TEST_F(JsInlineFilterTest, DoNotInlineJavascriptTooBig) {
  // Javascript too long:
  const int64 length = 2 * RewriteOptions::kDefaultJsInlineMaxBytes;
  TestNoInlineJavascript(
      "http://www.example.com/index.html", "http://www.example.com/script.js",
      "",
      ("function longstr() { return '" + GoogleString(length, 'z') + "'; }\n"),
      "JS not inlined since it&#39;s bigger than 2048 bytes");
}

TEST_F(JsInlineFilterTest, DoNotInlineIntrospectiveJavascriptByDefault) {
  // If it's unsafe to rename, because it contains fragile introspection like
  // $("script"), we have to leave it at the original url and not inline it.
  // Dependent on a config option that's on by default.
  TestNoInlineJavascript("http://www.example.com/index.html",
                         "http://www.example.com/script.js", "",
                         "function close() { return $('script'); }\n",
                         "JS not inlined since it may be looking for "
                         "its source");
}

class JsInlineOwnUrlTest : public JsInlineFilterTest,
                           public ::testing::WithParamInterface<const char*> {};

TEST_P(JsInlineOwnUrlTest, DoNotInlineScriptThatMayUseItsAddress) {
  // Inline, document.currentScript.src is empty and a relative import()
  // resolves against the page.
  TestNoInlineJavascript("http://www.example.com/index.html",
                         "http://www.example.com/js/script.js", "", GetParam(),
                         "JS not inlined since it may use its own URL");
}

INSTANTIATE_TEST_SUITE_P(
    OwnUrl, JsInlineOwnUrlTest,
    ::testing::Values(
        "var u = document.currentScript.src;\n",
        "var s = document.currentScript; var u = s.src;\n",
        "var u = (document.currentScript || last).src;\n",
        "var {src} = document.currentScript;\n",
        "var u = document.currentScript['src'];\n",
        "var i = document.currentScript.id;\n",
        "document.currentScript.parentNode.querySelector('script').src;\n",
        "import('./chunk.js');\n"));

TEST_F(JsInlineFilterTest, DoInlineHarmlessUseOfCurrentScript) {
  SetHtmlMimetype();
  int i = 0;
  for (const char* script :
       {"f(document.currentScript.dataset.key);\n",
        "f(document.currentScript.getAttribute('data-key'));\n",
        "document.currentScript.parentNode.insertBefore(a, b);\n"}) {
    SCOPED_TRACE(script);
    ++i;
    TestInlineJavascript(
        StrCat("http://www.example.com/index", IntegerToString(i), ".html"),
        StrCat("http://www.example.com/script", IntegerToString(i), ".js"), "",
        script, true);
  }
}

TEST_F(JsInlineFilterTest, DoInlineIntrospectiveJavascript) {
  options()->set_avoid_renaming_introspective_javascript(false);
  SetHtmlMimetype();

  // The same situation as DoNotInlineIntrospectiveJavascript, but in the
  // default configuration we want to be sure we're still inlining.
  TestInlineJavascript("http://www.example.com/index.html",
                       "http://www.example.com/script.js", "",
                       "function close() { return $('script'); }\n",
                       true);  // expect inlining
}

TEST_F(JsInlineFilterTest, DontInlineDisallowed) {
  SetHtmlMimetype();

  options()->Disallow("*script.js*");

  // The script is disallowed; can't be inlined.
  GoogleUrl gurl("http://www.example.com/script.js");
  TestNoInlineJavascript(
      "http://www.example.com/index.html", gurl.Spec().as_string(), "",
      "function close() { return 'inline!'; }\n",
      rewrite_driver()->GenerateUnauthorizedDomainDebugComment(
          gurl, RewriteDriver::InputRole::kScript));
}

TEST_F(JsInlineFilterTest, DoInlineDisallowedIfAllowedWhenInlining) {
  SetHtmlMimetype();
  options()->AllowOnlyWhenInlining("*script.js*");

  // The script is allowed when inlining.
  TestInlineJavascript("http://www.example.com/index.html",
                       "http://www.example.com/script.js", "",
                       "function close() { return 'inline!'; }\n",
                       true);  // expect inlining
}

TEST_F(JsInlineFilterTest, DoInlineJavascriptXhtml) {
  // Simple case:
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "function id(x) { return x; }\n", true);
}

TEST_F(JsInlineFilterTest, DoNotInlineJavascriptXhtmlWithCdataEnd) {
  // External script contains "]]>":
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "function end(x) { return ']]>'; }\n", false);
}

TEST_F(JsInlineFilterTest, XhtmlCdataEndDoesNotCountAsInlined) {
  // Regression: in XHTML, an external script whose body contains "]]>" cannot
  // be wrapped in a CDATA block and is deliberately left external.  The
  // num_js_inlined statistic must not be incremented for a script that was not
  // actually inlined (it used to be over-counted on this skip path).
  Variable* num_js_inlined =
      statistics()->GetVariable(JsInlineFilter::kNumJsInlined);
  EXPECT_EQ(0, num_js_inlined->Get());
  TestInlineJavascriptXhtml("http://www.example.com/index.html",
                            "http://www.example.com/script.js",
                            "function end(x) { return ']]>'; }\n",
                            false);  // not inlined
  EXPECT_EQ(0, num_js_inlined->Get());
}

TEST_F(JsInlineFilterTest, CachedRewrite) {
  // Make sure we work fine when result is cached.
  const char kPageUrl[] = "http://www.example.com/index.html";
  const char kJsUrl[] = "http://www.example.com/script.js";
  const char kJs[] = "function id(x) { return x; }\n";
  const char kNothingInsideScript[] = "";
  SetHtmlMimetype();
  TestInlineJavascript(kPageUrl, kJsUrl, kNothingInsideScript, kJs, true);
  TestInlineJavascript(kPageUrl, kJsUrl, kNothingInsideScript, kJs, true);
}

TEST_F(JsInlineFilterTest, CachedWithSuccesors) {
  SetHtmlMimetype();

  // Regression test: in async case, at one point we had a problem with
  // slot rendering of a following cache extender trying to manipulate
  // the source attribute which the inliner deleted while using
  // cached filter results.
  SetHtmlMimetype();
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  options()->SoftEnableFilterForTesting(RewriteOptions::kExtendCacheScripts);
  rewrite_driver()->AddFilters();

  const char kJsUrl[] = "script.js";
  const char kJs[] = "function id(x) { return x; }\n";

  SetResponseWithDefaultHeaders(kJsUrl, kContentTypeJavascript, kJs, 3000);

  GoogleString html_input = StrCat("<script src=\"", kJsUrl, "\"></script>");
  GoogleString html_output = StrCat("<script>", kJs, "</script>");

  ValidateExpected("inline_with_succ", html_input, html_output);
  ValidateExpected("inline_with_succ", html_input, html_output);
}

TEST_F(JsInlineFilterTest, CachedWithPredecessors) {
  // Regression test for crash: trying to inline after combining would crash.
  // (Current state is not to inline after combining due to the
  //  <script> element with src= being new).
  SetHtmlMimetype();
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  options()->SoftEnableFilterForTesting(RewriteOptions::kCombineJavascript);
  rewrite_driver()->AddFilters();

  const char kJsUrl[] = "script.js";
  const char kJs[] = "function id(x) { return x; }\n";

  SetResponseWithDefaultHeaders(kJsUrl, kContentTypeJavascript, kJs, 3000);

  GoogleString html_input = StrCat("<script src=\"", kJsUrl, "\"></script>",
                                   "<script src=\"", kJsUrl, "\"></script>");

  Parse("inline_with_pred", html_input);
  Parse("inline_with_pred", html_input);
}

TEST_F(JsInlineFilterTest, InlineJs404) {
  // Test to make sure that a missing input is handled well.
  SetHtmlMimetype();
  SetFetchResponse404("404.js");
  AddFilter(RewriteOptions::kInlineJavascript);
  ValidateNoChanges("404", "<script src='404.js'></script>");

  // Second time, to make sure caching doesn't break it.
  ValidateNoChanges("404", "<script src='404.js'></script>");
}

TEST_F(JsInlineFilterTest, InlineMinimizeInteraction) {
  // There was a bug in async mode where we would accidentally prevent
  // minification results from rendering when inlining was not to be done.
  SetHtmlMimetype();
  options()->SoftEnableFilterForTesting(
      RewriteOptions::kRewriteJavascriptExternal);
  options()->SoftEnableFilterForTesting(
      RewriteOptions::kRewriteJavascriptInline);
  options()->set_js_inline_max_bytes(4);

  TestInlineJavascriptGeneral(
      StrCat(kTestDomain, "minimize_but_not_inline.html"),
      "",  // No doctype
      StrCat(kTestDomain, "a.js"),
      // Note: Original URL was absolute, so rewritten one is as well.
      Encode(kTestDomain, "jm", "0", "a.js", "js"),
      "",                                           // No inline body in,
      "var answer = 42; // const is non-standard",  // out-of-line body
      "",                                           // No inline body out,
      false,                                        // Not inlining
      "JS not inlined since it&#39;s bigger than 4 bytes");
}

TEST_F(JsInlineFilterTest, ScriptWithScriptTags) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  ResponseHeaders default_js_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_js_header);
  GoogleString js_url = StrCat(kTestDomain, "a.js");
  SetFetchResponse(js_url, default_js_header,
                   "alert('<script></script>');"
                   "alert('<sCrIpT></ScRiPt>');"
                   "alert('</SCRIPT foo>');"
                   "alert('<Script</sCRIPT');"
                   "alert('</scr>');");

  // a.js now contains a script that needs escaping to inline.

  ValidateExpectedUrl(StrCat(kTestDomain, "inline_with_close_script.html"),

                      // Input, with js referenced externally.
                      absl::StrFormat("<head>\n"
                                      "  <script src='%s'></script>\n"
                                      "</head>\n"
                                      "<body>Hello, world!</body>\n",
                                      js_url.c_str()),

                      // Expected output, with js inlined and escaped.
                      "<head>\n"
                      "  <script>alert('<\\u0073cript></\\u0073cript>');"
                      "alert('<\\u0073CrIpT></\\u0053cRiPt>');"
                      "alert('</\\u0053CRIPT foo>');"
                      "alert('<\\u0053cript</\\u0073CRIPT');"
                      "alert('</scr>');</script>\n"
                      "</head>\n"
                      "<body>Hello, world!</body>\n");
}

// The elements whose content a browser reads as text up to the element's end
// tag, in the case forms the table test below uses.
const char* const kTextElementNames[] = {
    "script",   "noscript", "noembed",  "noframes", "textarea", "title",
    "style",    "iframe",   "xmp",      "SCRIPT",   "NOSCRIPT", "TextArea",
    "TiTlE",    "STYLE",    "iFrame",   "Xmp",      "NoEmbed",  "NOFRAMES",
};

// name with its first letter written as a JavaScript \uNNNN escape.
GoogleString EscapeFirstLetter(StringPiece name) {
  return StrCat(absl::StrFormat("\\u%04x", static_cast<unsigned char>(name[0])),
                name.substr(1));
}

// A script whose text has the end tag of an element that a browser reads as
// text, in each place valid JavaScript can have one, is inlined with the
// first letter of each such name escaped: the escape means the same letter in
// strings and regular expressions (in and out of a character class), and a
// comment's text is unused. The inlined text has no such end tag.
TEST_F(JsInlineFilterTest, TextElementEndTagsAreEscaped) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  int i = 0;
  for (const char* name : kTextElementNames) {
    SCOPED_TRACE(name);
    const GoogleString js_url = StrCat("t", IntegerToString(i++), ".js");
    // %1$s is the name, once as it is and once escaped; %2$s is the name.
    static constexpr char kFormat[] =
        "var a = \"</%1$s>\";\n"
        "var b = '</%1$s';\n"
        "var c = /[</%1$s]/.test(a);\n"
        "var d = 1 </%1$s/ > 0;\n"
        "var e = /[</%1$s]/u.test(a) || 1 </%1$s/u > 0;\n"
        // With the v flag, "/" in a class must be escaped, so there is no
        // "</" to escape.
        "var f = /[<\\/]%2$s/v.test(a);\n"
        "/* </%1$s> */\n"
        "// </%1$s>\n";
    const GoogleString js = absl::StrFormat(kFormat, name, name);
    const GoogleString escaped =
        absl::StrFormat(kFormat, EscapeFirstLetter(name), name);
    SetResponseWithDefaultHeaders(js_url, kContentTypeJavascript, js, 3000);
    EXPECT_EQ(StringPiece::npos, FindIgnoreCase(escaped, StrCat("</", name)));
    ValidateExpected(js_url, StrCat("<script src=\"", js_url, "\"></script>"),
                     StrCat("<script>", escaped, "</script>"));
  }
}

// "<" and "</" at the very end of a script are left as they are.
TEST_F(JsInlineFilterTest, LessThanAtEndOfScriptIsKept) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  int i = 0;
  for (const char* js : {"var ok = 1 <", "var ok = 1 </", "<", "</"}) {
    SCOPED_TRACE(js);
    const GoogleString js_url = StrCat("e", IntegerToString(i++), ".js");
    SetResponseWithDefaultHeaders(js_url, kContentTypeJavascript, js, 3000);
    ValidateExpected(js_url, StrCat("<script src=\"", js_url, "\"></script>"),
                     StrCat("<script>", js, "</script>"));
  }
}

// The regular expression flags after "</" are left alone.
TEST_F(JsInlineFilterTest, RegexFlagsAfterLessThanAreKept) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  static const char kJs[] = "var r = /x</gi, s = /y</ims;\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);
  ValidateExpected("flags", "<script src=\"script.js\"></script>",
                   StrCat("<script>", kJs, "</script>"));
}

// A tag function sees a template literal's raw text, which an escape would
// change: a script with a template literal is only inlined when it needs no
// escape.
TEST_F(JsInlineFilterTest, TemplateLiteralIsInlinedOnlyWithoutEscape) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  static const char kPlain[] = "var t = `<b>${x}</b>`;\n";
  SetResponseWithDefaultHeaders("plain.js", kContentTypeJavascript, kPlain,
                                3000);
  ValidateExpected("plain", "<script src=\"plain.js\"></script>",
                   StrCat("<script>", kPlain, "</script>"));

  static const char kEndTag[] = "var t = String.raw`</textarea>`;\n";
  SetResponseWithDefaultHeaders("end.js", kContentTypeJavascript, kEndTag,
                                3000);
  ValidateNoChanges("end", "<script src=\"end.js\"></script>");
  static const char kScriptTag[] = "var t = `<script>`;\n";
  SetResponseWithDefaultHeaders("open.js", kContentTypeJavascript, kScriptTag,
                                3000);
  ValidateNoChanges("open", "<script src=\"open.js\"></script>");
  EXPECT_EQ(1, statistics()->GetVariable(JsInlineFilter::kNumJsInlined)->Get());
}

// The escape is applied on XHTML pages too, inside the CDATA wrapper.
TEST_F(JsInlineFilterTest, TextElementEndTagsAreEscapedOnXhtmlPage) {
  SetXhtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  static const char kJs[] = "var s = \"</title>\";\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);
  ValidateExpected("xhtml", "<script src=\"script.js\"></script>",
                   "<script>//<![CDATA[\nvar s = \"</\\u0074itle>\";\n"
                   "\n//]]></script>");
}

// A combined file holds its scripts as string literals with their markup as it
// is. When a page inlines the file, no tag in it can be read as one: checked on
// an HTML and on an XHTML page.
class JsInlineCombinedFileTest : public JsInlineFilterTest,
                                 public testing::WithParamInterface<bool> {
 protected:
  // FetchResourceUrl() clears the driver, and the type of the page with it: to
  // be called after it.
  void SetPageMimetype() {
    if (GetParam()) {
      SetXhtmlMimetype();
    } else {
      SetHtmlMimetype();
    }
  }
};

TEST_P(JsInlineCombinedFileTest, MarkupIsInlinedEscaped) {
  const bool xhtml = GetParam();
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  options()->SoftEnableFilterForTesting(RewriteOptions::kCombineJavascript);
  rewrite_driver()->AddFilters();
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript,
                                "var a = '</script><SCRIPT><!-- -->';", 3000);
  SetResponseWithDefaultHeaders("b.js", kContentTypeJavascript,
                                "var b = \"</textarea>\";", 3000);
  SetResponseWithDefaultHeaders("c.js", kContentTypeJavascript,
                                "var c = \"]]>\";", 3000);
  GoogleString combined;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl("a.js", "b.js"), "js"),
      &combined));
  EXPECT_NE(GoogleString::npos,
            combined.find(" = \"var a = '</script><SCRIPT><!-- -->';\";\n"))
      << combined;
  EXPECT_NE(GoogleString::npos,
            combined.find(" = 'var b = \"</textarea>\";';\n"))
      << combined;
  SetResponseWithDefaultHeaders("combined.js", kContentTypeJavascript, combined,
                                3000);

  GoogleString inlined = combined;
  EXPECT_EQ(1, GlobalReplaceSubstring("</script", "</\\u0073cript", &inlined));
  EXPECT_EQ(1, GlobalReplaceSubstring("<SCRIPT", "<\\u0053CRIPT", &inlined));
  EXPECT_EQ(1,
            GlobalReplaceSubstring("</textarea", "</\\u0074extarea", &inlined));
  GoogleString lower = inlined;
  LowerString(&lower);
  EXPECT_EQ(GoogleString::npos, lower.find("</script")) << inlined;
  EXPECT_EQ(GoogleString::npos, lower.find("<script")) << inlined;

  const char kIn[] = "<script src=\"combined.js\"></script>";
  SetPageMimetype();
  ValidateExpected(
      "combined", kIn,
      xhtml ? StrCat("<script>//<![CDATA[\n", inlined, "\n//]]></script>")
            : StrCat("<script>", inlined, "</script>"));

  // A file with "]]>" stays external on an XHTML page.
  GoogleString with_cdata_end;
  ASSERT_TRUE(FetchResourceUrl(
      Encode(kTestDomain, "jc", "0", MultiUrl("b.js", "c.js"), "js"),
      &with_cdata_end));
  EXPECT_NE(GoogleString::npos, with_cdata_end.find("]]>")) << with_cdata_end;
  SetResponseWithDefaultHeaders("cdata.js", kContentTypeJavascript,
                                with_cdata_end, 3000);
  const char kCdataIn[] = "<script src=\"cdata.js\"></script>";
  SetPageMimetype();
  if (xhtml) {
    ValidateNoChanges("cdata", kCdataIn);
  } else {
    GlobalReplaceSubstring("</textarea", "</\\u0074extarea", &with_cdata_end);
    ValidateExpected("cdata", kCdataIn,
                     StrCat("<script>", with_cdata_end, "</script>"));
  }
}

INSTANTIATE_TEST_SUITE_P(HtmlAndXhtml, JsInlineCombinedFileTest,
                         testing::Bool());

// A script inlined after a self-closed textarea tag, and one inside a
// noscript, has no end tag of either element in its text.
TEST_F(JsInlineFilterTest, InlinedScriptDoesNotEndEnclosingElement) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  static const char kJs[] =
      "var s = \"</textarea/><span id=promoted>m</span>\";\n";
  SetResponseWithDefaultHeaders("ta.js", kContentTypeJavascript, kJs, 3000);
  // After <textarea/> the script element is the textarea's text, as in a
  // browser, and is left as it is.
  Parse("textarea",
        "<textarea/><script src=\"ta.js\"></script></textarea>");
  EXPECT_NE(GoogleString::npos,
            output_buffer_.find("<textarea/><script src=\"ta.js\"></script>"))
      << output_buffer_;
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("\"</textarea"))
      << output_buffer_;

  static const char kNoscriptJs[] =
      "var s = \"</noscript><span id=promoted>m</span>\";\n";
  SetResponseWithDefaultHeaders("ns.js", kContentTypeJavascript, kNoscriptJs,
                                3000);
  Parse("noscript", "<noscript><script src=\"ns.js\"></script></noscript>");
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("\"</noscript"))
      << output_buffer_;
}

TEST_F(JsInlineFilterTest, FlushSplittingScriptTag) {
  SetHtmlMimetype();
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  rewrite_driver()->AddFilters();
  SetupWriter();

  const char kJsUrl[] = "http://www.example.com/script.js";
  const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders(kJsUrl, kContentTypeJavascript, kJs, 3000);

  html_parse()->StartParse("http://www.example.com");
  html_parse()->ParseText("<div><script src=\"script.js\"> ");
  html_parse()->Flush();
  html_parse()->ParseText("</script> </div>");
  html_parse()->FinishParse();
  EXPECT_STREQ("<div><script>function id(x) { return x; }\n</script> </div>",
               output_buffer_);
}

TEST_F(JsInlineFilterTest, NoFlushSplittingScriptTag) {
  SetHtmlMimetype();
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  rewrite_driver()->AddFilters();
  SetupWriter();

  const char kJsUrl[] = "http://www.example.com/script.js";
  const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders(kJsUrl, kContentTypeJavascript, kJs, 3000);

  html_parse()->StartParse("http://www.example.com");
  html_parse()->ParseText("<div><script src=\"script.js\">     ");
  html_parse()->ParseText("     </script> </div>");
  html_parse()->FinishParse();
  EXPECT_STREQ("<div><script>function id(x) { return x; }\n</script> </div>",
               output_buffer_);
}

TEST_F(JsInlineFilterTest, ContentTypeDecides) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  const struct {
    const char* type;  // null: none
    bool inlined;
  } kCases[] = {{"text/javascript", true},
                {"application/x-javascript; charset=utf-8", true},
                {nullptr, false},
                {"text/plain", false},
                {"image/png", false},
                {"text/html", false},
                {"application/octet-stream", false},
                {"some/thing", false}};
  int i = 0;
  for (const auto& test : kCases) {
    const GoogleString name = StrCat("type", IntegerToString(i++));
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(&kContentTypeJavascript, &headers);
    headers.RemoveAll(HttpAttributes::kContentType);
    if (test.type != nullptr) {
      headers.Add(HttpAttributes::kContentType, test.type);
    }
    headers.ComputeCaching();
    SetFetchResponse(StrCat(kTestDomain, name, ".js"), headers, "var a;");
    const GoogleString in = StrCat("<script src=\"", name, ".js\"></script>");
    ValidateExpected(
        name, in, test.inlined ? GoogleString("<script>var a;</script>") : in);
  }
}

TEST_F(JsInlineFilterTest, EscapeCharacterIsNotInlined) {
  AddFilter(RewriteOptions::kInlineJavascript);
  SetResponseWithDefaultHeaders("esc.js", kContentTypeJavascript,
                                "var a = '\x1b$B';", 100);
  ValidateNoChanges("esc", "<script src=esc.js></script>");
}

TEST_F(JsInlineFilterTest, NotInlinedAfterFrameset) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  SetResponseWithDefaultHeaders("a.js", kContentTypeJavascript, "var a;", 100);
  ValidateExpected("frameset",
                   "<head><script src=a.js></script></head>"
                   "<frameset><script src=a.js></script><frame></frameset>"
                   "<script src=a.js></script>",
                   "<head><script>var a;</script></head>"
                   "<frameset><script src=a.js></script><frame></frameset>"
                   "<script src=a.js></script>");
  // The next page starts anew.
  ValidateExpected("no_frameset", "<script src=a.js></script>",
                   "<script>var a;</script>");
}

// A script whose charset differs from the page's is copied verbatim into the
// page, so it can only be inlined when its bytes are charset-neutral.
TEST_F(JsInlineFilterTest, CharsetMismatchNotInlined) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  ResponseHeaders latin1_headers;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &latin1_headers);
  latin1_headers.MergeContentType("text/javascript; charset=iso-8859-1");
  const GoogleString non_ascii = "var s = 'caf\xE9';\n";
  const GoogleString ascii_only = "var s = 'cafe';\n";
  SetFetchResponse(StrCat(kTestDomain, "latin1.js"), latin1_headers, non_ascii);
  SetFetchResponse(StrCat(kTestDomain, "ascii.js"), latin1_headers, ascii_only);

  const char kUtf8Page[] = "<meta charset=\"utf-8\">";
  ValidateNoChanges("mismatch",
                    StrCat(kUtf8Page, "<script src=latin1.js></script>"));
  // Pure ASCII is the same in both charsets, so it is still inlined.
  ValidateExpected("ascii", StrCat(kUtf8Page, "<script src=ascii.js></script>"),
                   StrCat(kUtf8Page, "<script>", ascii_only, "</script>"));
}

TEST_F(JsInlineFilterTest, CharsetMatchInlined) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);

  ResponseHeaders utf8_headers;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &utf8_headers);
  utf8_headers.MergeContentType("text/javascript; charset=UTF-8");
  const GoogleString body = "var s = 'caf\xC3\xA9';\n";
  SetFetchResponse(StrCat(kTestDomain, "utf8.js"), utf8_headers, body);

  const char kUtf8Page[] = "<meta charset=\"utf-8\">";
  ValidateExpected("match", StrCat(kUtf8Page, "<script src=utf8.js></script>"),
                   StrCat(kUtf8Page, "<script>", body, "</script>"));
}

// Two pages in different charsets share one script whose charset is given by
// the <script charset=> attribute. Whichever page is rewritten first, the utf-8
// page gets the script inlined and the gbk page keeps it external: the answer
// is not carried from one page to the other through the metadata cache.
TEST_F(JsInlineFilterTest, SharedScriptDecidedPerPageCharsetInEitherOrder) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  const GoogleString body = "var s = '\xE4\xB8\xAD';\n";
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "shared.js"),
                                kContentTypeJavascript, body, 3000);
  const char kUtf8Page[] = "<meta charset=\"utf-8\">";
  const char kGbkPage[] = "<meta charset=\"gbk\">";
  const char kScript[] = "<script src=shared.js charset=utf-8></script>";
  const GoogleString inlined =
      StrCat("<script charset=utf-8>", body, "</script>");

  ValidateExpected("utf8_first", StrCat(kUtf8Page, kScript),
                   StrCat(kUtf8Page, inlined));
  ValidateNoChanges("gbk_second", StrCat(kGbkPage, kScript));

  lru_cache()->Clear();
  ValidateNoChanges("gbk_first", StrCat(kGbkPage, kScript));
  ValidateExpected("utf8_second", StrCat(kUtf8Page, kScript),
                   StrCat(kUtf8Page, inlined));
}

// Here the script's charset comes from its Content-Type, and the script is
// minified before the inliner looks at it. The page rewritten second gets the
// minified script rebuilt from the metadata cache; it must still carry that
// charset, so that a page in another charset is decided on its own.
TEST_F(JsInlineFilterTest, MinifiedScriptKeepsItsCharsetForEachPage) {
  SetHtmlMimetype();
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  options()->EnableFilter(RewriteOptions::kInlineJavascript);
  rewrite_driver()->AddFilters();

  ResponseHeaders utf8_headers;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &utf8_headers);
  utf8_headers.MergeContentType("text/javascript; charset=UTF-8");
  const char kNonAscii[] = "\xE4\xB8\xAD";
  const GoogleString body =
      StrCat("var s = '", kNonAscii, "';  // trimmed by the minifier\n");
  SetFetchResponse(StrCat(kTestDomain, "shared.js"), utf8_headers, body);
  const char kUtf8Page[] =
      "<meta charset=\"utf-8\"><script src=shared.js></script>";
  const char kGbkPage[] =
      "<meta charset=\"gbk\"><script src=shared.js></script>";

  // The utf-8 page gets the script inlined; the gbk page keeps it external.
  Parse("utf8_first", kUtf8Page);
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("src=")) << output_buffer_;
  Parse("gbk_second", kGbkPage);
  EXPECT_NE(GoogleString::npos, output_buffer_.find("src=")) << output_buffer_;

  lru_cache()->Clear();
  Parse("gbk_first", kGbkPage);
  EXPECT_NE(GoogleString::npos, output_buffer_.find("src=")) << output_buffer_;
  Parse("utf8_second", kUtf8Page);
  EXPECT_EQ(GoogleString::npos, output_buffer_.find("src=")) << output_buffer_;
}

// A BOM names the script's charset when nothing else does.
TEST_F(JsInlineFilterTest, Utf16BomScriptNotInlinedOnUtf8Page) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  // "a;" in UTF-16LE with a BOM.
  const GoogleString body(
      "\xFF\xFE"
      "a\0;\0",
      6);
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "u16.js"),
                                kContentTypeJavascript, body, 3000);
  ValidateNoChanges("utf16",
                    "<meta charset=\"utf-8\"><script src=u16.js></script>");
}

TEST_F(JsInlineFilterTest, Utf8BomScriptInlinedOnUtf8Page) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  const GoogleString body =
      "\xEF\xBB\xBF"
      "var s = 'caf\xC3\xA9';\n";
  SetResponseWithDefaultHeaders(StrCat(kTestDomain, "u8.js"),
                                kContentTypeJavascript, body, 3000);
  ValidateExpected(
      "utf8bom", "<meta charset=\"utf-8\"><script src=u8.js></script>",
      StrCat("<meta charset=\"utf-8\"><script>", body, "</script>"));
}

TEST_F(JsInlineFilterTest, BasicCsp) {
  SetHtmlMimetype();
  AddFilter(RewriteOptions::kInlineJavascript);
  EnableDebug();

  static const char kJs[] = "function id(x) { return x; }\n";
  SetResponseWithDefaultHeaders("script.js", kContentTypeJavascript, kJs, 3000);

  static const char kCspNoInline[] =
      "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src *;\">";
  static const char kCspYesInline[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"script-src * 'unsafe-inline';\">";

  ValidateExpected("no_inline_csp",
                   StrCat(kCspNoInline, "<script src=script.js></script>"),
                   StrCat(kCspNoInline,
                          "<script src=script.js></script>"
                          "<!--PageSpeed output (by ji) not permitted by "
                          "Content Security Policy-->"));
  ValidateExpected(
      "inline_csp", StrCat(kCspYesInline, "<script src=script.js></script>"),
      StrCat(kCspYesInline, "<script>function id(x) { return x; }\n</script>"));
}

// A <base> inside a <template> does not set the page's base URL; browsers
// ignore it. A relative script after it is the page's own script.
class JsInlineTemplateBaseTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    SetHtmlMimetype();
    options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
    rewrite_driver()->AddFilters();
    SetResponseWithDefaultHeaders("http://www.example.com/script.js",
                                  kContentTypeJavascript, "var page = 1;\n",
                                  3000);
    SetResponseWithDefaultHeaders("http://www.example.com/sub/script.js",
                                  kContentTypeJavascript, "var sub = 1;\n",
                                  3000);
    SetResponseWithDefaultHeaders("http://other.example.org/script.js",
                                  kContentTypeJavascript, "var other = 1;\n",
                                  3000);
  }
  bool AddHtmlTags() const override { return false; }

  static constexpr char kPage[] = "http://www.example.com/index.html";
  static constexpr char kTemplateBase[] =
      "<template><base href=\"http://other.example.org/\"></template>";
};

TEST_F(JsInlineTemplateBaseTest, RelativeScriptResolvesAgainstThePage) {
  ValidateExpectedUrl(kPage,
                      StrCat("<head>", kTemplateBase,
                             "<script src=\"script.js\"></script>", "</head>"),
                      StrCat("<head>", kTemplateBase,
                             "<script>var page = 1;\n</script>", "</head>"));
}

TEST_F(JsInlineTemplateBaseTest, RealBaseAfterTemplateBaseIsUsed) {
  const GoogleString base = "<base href=\"http://www.example.com/sub/\">";
  ValidateExpectedUrl(kPage,
                      StrCat("<head>", kTemplateBase, base,
                             "<script src=\"script.js\"></script></head>"),
                      StrCat("<head>", kTemplateBase, base,
                             "<script>var sub = 1;\n</script></head>"));
}

TEST_F(JsInlineTemplateBaseTest, ShadowRootBaseDoesNotRedirectAScript) {
  const GoogleString shadow =
      "<div><template shadowrootmode=\"open\">"
      "<base href=\"http://other.example.org/\"></template></div>";
  ValidateExpectedUrl(kPage,
                      StrCat(shadow, "<script src=\"script.js\"></script>"),
                      StrCat(shadow, "<script>var page = 1;\n</script>"));
}

TEST_F(JsInlineTemplateBaseTest, NestedTemplateBaseDoesNotRedirectAScript) {
  const GoogleString nested =
      "<template><div><template><base href=\"http://other.example.org/\">"
      "</template></div></template>";
  ValidateExpectedUrl(kPage,
                      StrCat(nested, "<script src=\"script.js\"></script>"),
                      StrCat(nested, "<script>var page = 1;\n</script>"));
}

// A reference that comes before the page's real <base> is left alone, also
// when a <base> inside a <template> comes first: only the real one counts.
TEST_F(JsInlineTemplateBaseTest, ScriptBeforeRealBaseIsLeftAlone) {
  const GoogleString html =
      StrCat("<head><img src=\"a.png\">", kTemplateBase,
             "<script src=\"script.js\"></script>"
             "<base href=\"http://www.example.com/sub/\"></head>");
  ValidateNoChanges("script_before_real_base", html);
}

TEST_F(JsInlineTemplateBaseTest, TemplateBaseSplitByAFlush) {
  SetupWriter();
  html_parse()->StartParse(kPage);
  html_parse()->ParseText("<head><template>");
  html_parse()->Flush();
  html_parse()->ParseText(
      "<base href=\"http://other.example.org/\"></template>"
      "<script src=\"script.js\"></script></head>");
  html_parse()->FinishParse();
  EXPECT_STREQ(StrCat("<head><template>",
                      "<base href=\"http://other.example.org/\">"
                      "</template><script>var page = 1;\n</script></head>"),
               output_buffer_);
}

// <template/> opens a template, so the <base> after it is inside it.
TEST_F(JsInlineTemplateBaseTest, TemplateWithSlashBaseDoesNotRedirectAScript) {
  const GoogleString tmpl =
      "<template/><base href=\"http://other.example.org/\"></template>";
  ValidateExpectedUrl(
      kPage,
      StrCat("<head>", tmpl, "<script src=\"script.js\"></script></head>"),
      StrCat("<head>", tmpl, "<script>var page = 1;\n</script></head>"));
}

// A <base> inside a <noscript> may be the page's base in some browser, so the
// base is not known and a relative script after it is left alone.
TEST_F(JsInlineTemplateBaseTest, NoscriptBaseLeavesARelativeScriptAlone) {
  const GoogleString noscript =
      "<noscript><base href=\"http://other.example.org/\"></noscript>";
  ValidateNoChanges(
      "noscript_base",
      StrCat("<head>", noscript, "<script src=\"script.js\"></script></head>"));
}

}  // namespace

// A script whose text passes the 10 MB token limit is closed before that
// text, which is passed through with its end tag. Its src is not inlined:
// the file would go before that text, which would then run after it.
TEST_F(JsInlineFilterTest, DoNotInlineIntoHugeScript) {
  options()->SoftEnableFilterForTesting(RewriteOptions::kInlineJavascript);
  rewrite_driver()->AddFilters();
  ResponseHeaders default_js_header;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &default_js_header);
  SetFetchResponse("http://www.example.com/script.js", default_js_header,
                   "function id(x) { return x; }\n");
  // The <base> keeps the page's base URL known past the passed-through text.
  GoogleString input =
      "<head><base href=\"http://www.example.com/\">"
      "<script src=\"script.js\">var a = \"";
  input.append(10 * 1024 * 1024 + 2, 'A');
  input += "\";</script></head><body>Hello, world!</body>";
  ParseUrl("http://www.example.com/index.html", input);
  EXPECT_TRUE(AddHtmlBody(input) == output_buffer_)
      << output_buffer_.substr(0, 200);
}

}  // namespace net_instaweb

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
// Unit tests for ScanFilter.

#include "net/instaweb/rewriter/public/scan_filter.h"

#include "net/instaweb/rewriter/public/common_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_lexer.h"
#include "pagespeed/kernel/html/html_page_limit.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

// Test fixture for ScanFilter unit tests.
class ScanFilterTest : public RewriteTestBase {};

TEST_F(ScanFilterTest, EmptyPage) {
  // By default the base is the URL, which is set by ValidateNoChanges.
  const char kTestName[] = "empty_page";
  ValidateNoChanges(kTestName, "<head></head>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

TEST_F(ScanFilterTest, SetBase) {
  // The default base (the URL) is overridden by a base tag.
  const char kTestName[] = "set_base";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<base href=\"",
                                      kNewBase,
                                      "\">"
                                      "</head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

TEST_F(ScanFilterTest, RefsAfterBase) {
  // Check that we don't flag refs after the base tag.
  const char kTestName[] = "refs_after_base";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName, StrCat("<head profile='no problem'>"
                                      "<base href=\"",
                                      kNewBase,
                                      "\">"
                                      "<a href=\"help.html\">link</a>"
                                      "</head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

TEST_F(ScanFilterTest, RefsBeforeBase) {
  // Check that we do flag refs before the base tag.
  const char kTestName[] = "refs_after_base";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<a href=\"help.html\">link</a>"
                                      "<base href=\"",
                                      kNewBase,
                                      "\">"
                                      "</head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->refs_before_base());
}

TEST_F(ScanFilterTest, LongestBase) {
  // A base of exactly max_url_size() is still adopted.
  const char kTestName[] = "longest_base";
  GoogleString new_base = "http://example.com/?";
  new_base.append(options()->max_url_size() - new_base.size(), 'a');
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<base href=\"",
                                      new_base,
                                      "\">"
                                      "</head>"));
  EXPECT_STREQ(new_base, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, TooLongBase) {
  // A base longer than max_url_size() is not adopted: the base stays the URL
  // and the page is flagged so that relative references are left alone.
  rewrite_driver()->AddFilters();
  EnableDebug();
  const char kTestName[] = "too_long_base";
  GoogleString new_base = "http://example.com/?";
  new_base.append(options()->max_url_size() + 1 - new_base.size(), 'a');
  ValidateExpected(kTestName,
                   StrCat("<head>"
                          "<base href=\"",
                          new_base,
                          "\">"
                          "</head>"),
                   StrCat("<head>"
                          "<base href=\"",
                          new_base,
                          "\">"
                          "<!--The base URL is too long, "
                          "proceeding conservatively.-->"
                          "</head>"));
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, NoCharset) {
  // Check that the charset is empty if we don't set it in any way.
  const char kTestName[] = "no_charset";
  ValidateNoChanges(kTestName, "<head></head>");
  EXPECT_TRUE(rewrite_driver()->containing_charset().empty());
}

TEST_F(ScanFilterTest, CharsetFromResponseHeaders) {
  // Check that the charset is taken from the response headers.
  const char kTestName[] = "charset_from_response_headers";
  ResponseHeaders headers;
  headers.MergeContentType("text/html; charset=iso-8859-1");
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges(kTestName, "<head></head>");
  EXPECT_STREQ("iso-8859-1", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromBomDoesntOverride) {
  // Check that a BOM does not override the charset from the headers.
  const char kTestName[] = "charset_from_bom_doesnt_override";
  ResponseHeaders headers;
  headers.MergeContentType("text/html; charset=iso-8859-1");
  rewrite_driver()->set_response_headers_ptr(&headers);
  SetDoctype(kUtf8Bom);
  ValidateNoChanges(kTestName, "<head></head>");
  EXPECT_STREQ("iso-8859-1", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromBom) {
  // Check that a BOM sets the charset.
  const char kTestName[] = "charset_from_bom";
  SetDoctype(kUtf8Bom);
  ValidateNoChanges(kTestName, "<head></head>");
  EXPECT_STREQ(kUtf8Charset, rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromMetaTagDoesntOverrideHeaders) {
  // Check that a meta tag does not override the charset from the headers.
  const char kTestName[] = "charset_from_meta_tag_doesnt_override_headers";
  ResponseHeaders headers;
  headers.MergeContentType("text/html; charset=iso-8859-1");
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta charset=\"UTF-8\">"
                    "</head>");
  EXPECT_STREQ("iso-8859-1", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromMetaTagDoesntOverrideBom) {
  // Check that a meta tag does not override the charset from a BOM.
  const char kTestName[] = "charset_from_meta_tag_doesnt_override_bom";
  SetDoctype(kUtf8Bom);
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta charset=\"us-ascii\">"
                    "</head>");
  EXPECT_STREQ(kUtf8Charset, rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromMetaTag) {
  // Check that a meta tag sets the charset.
  const char kTestName[] = "charset_from_meta_tag";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta charset=\"UTF-8\">"
                    "</head>");
  EXPECT_STREQ("UTF-8", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromFirstMetaTag) {
  // Check that the first meta tag is used.
  const char kTestName[] = "charset_from_first_meta_tag";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta http-equiv=\"Content-Type\" "
                    "content=\"text/xml; charset=us-ascii\">"
                    "<meta charset=\"UTF-8\">"
                    "</head>");
  EXPECT_STREQ("us-ascii", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromFirstMetaTagWithCharset) {
  // Check that the first meta tag is used.
  const char kTestName[] = "charset_from_first_meta_tag_with_charset";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta http-equiv=\"Content-Type\">"
                    "<meta charset=\"UTF-8\">"
                    "</head>");
  EXPECT_STREQ("UTF-8", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CharsetFromMetaTagMissingQuotes) {
  // Check that the first meta tag is used even if it's missing the quotes.
  const char kTestName[] = "charset_from_meta_tag_missing_quotes";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<meta http-equiv=Content-Type "
                    "content=text/html; charset=us-ascii>"
                    "<meta charset=\"UTF-8\">"
                    "</head>");
  EXPECT_STREQ("us-ascii", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, LongestCharsetFromMetaTag) {
  // A charset of 64 bytes, longer than any real label, is still adopted.
  const char kTestName[] = "longest_charset_from_meta_tag";
  const GoogleString charset(64, 'a');
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<meta charset=\"",
                                      charset,
                                      "\">"
                                      "<meta charset=\"UTF-8\">"
                                      "</head>"));
  EXPECT_STREQ(charset, rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, TooLongCharsetFromMetaTag) {
  // A longer one is not: every rewrite started from the page takes a copy of
  // the page's charset. The tag counts as declaring none, as it does for a
  // browser, so the next one is used.
  const char kTestName[] = "too_long_charset_from_meta_tag";
  const GoogleString charset(65, 'a');
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<meta charset=\"",
                                      charset,
                                      "\">"
                                      "</head>"));
  EXPECT_TRUE(rewrite_driver()->containing_charset().empty());
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<meta charset=\"",
                                      charset,
                                      "\">"
                                      "<meta charset=\"UTF-8\">"
                                      "</head>"));
  EXPECT_STREQ("UTF-8", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, LongCharsetFromHeaders) {
  for (size_t size :
       {CommonFilter::kMaxCharsetSize, CommonFilter::kMaxCharsetSize + 1}) {
    const GoogleString charset(size, 'x');
    ResponseHeaders headers;
    headers.Add(HttpAttributes::kContentType,
                StrCat("text/html; charset=", charset));
    headers.ComputeCaching();
    rewrite_driver()->set_response_headers_ptr(&headers);
    ValidateNoChanges(StrCat("size_", IntegerToString(size)), "<p>text</p>");
    EXPECT_EQ(size <= CommonFilter::kMaxCharsetSize ? charset : "",
              rewrite_driver()->containing_charset());
  }
}

TEST_F(ScanFilterTest, TooLongCharsetFromHttpEquivMetaTag) {
  // The same for the http-equiv form.
  const char kTestName[] = "too_long_charset_from_http_equiv_meta_tag";
  const GoogleString charset(65, 'a');
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<meta http-equiv=\"Content-Type\" "
                                      "content=\"text/html; charset=",
                                      charset,
                                      "\">"
                                      "</head>"));
  EXPECT_TRUE(rewrite_driver()->containing_charset().empty());
  ValidateNoChanges(kTestName, StrCat("<head>"
                                      "<meta http-equiv=\"Content-Type\" "
                                      "content=\"text/html; charset=",
                                      charset,
                                      "\">"
                                      "<meta charset=\"UTF-8\">"
                                      "</head>"));
  EXPECT_STREQ("UTF-8", rewrite_driver()->containing_charset());
}

TEST_F(ScanFilterTest, CspParse) {
  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", "img-src https:");
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges("csp_parse",
                    "<meta http-equiv=\"Content-Security-Policy\" "
                    "content=\"img-src www.example.com\">");
  EXPECT_EQ(2, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("http://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.org/foo.png"), CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("http://www.example.org/foo.png"), CspDirective::kImgSrc));
}

TEST_F(ScanFilterTest, CspParseCommaCoalesced) {
  // Two policies coalesced into one header value must be enforced as
  // two separate policies, not corrupted into one.
  ResponseHeaders headers;
  headers.Add("Content-Security-Policy",
              "img-src https:, script-src 'none'");
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges("csp_comma", "<head></head>");
  EXPECT_EQ(2, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("http://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.com/foo.js"),
      CspDirective::kScriptSrc));
}

TEST_F(ScanFilterTest, CspFromServerHeaders) {
  // Policies that the server keeps apart from the response headers count too,
  // for one document, and don't end up in the response headers.
  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", "img-src https:");
  rewrite_driver()->set_response_headers_ptr(&headers);
  rewrite_driver()->AddServerCspHeader("script-src 'none', style-src 'none'");
  rewrite_driver()->AddServerCspHeader("img-src www.example.com");
  ValidateNoChanges("csp_server", "<head></head>");
  EXPECT_EQ(4, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_FALSE(
      rewrite_driver()->content_security_policy().PermitsInlineScript());
  EXPECT_FALSE(
      rewrite_driver()->content_security_policy().PermitsInlineStyle());
  EXPECT_EQ(1, headers.NumAttributes());

  rewrite_driver()->Clear();
  EXPECT_TRUE(rewrite_driver()->server_csp_headers().empty());
}

TEST_F(ScanFilterTest, CspFromServerHeadersOff) {
  options()->set_honor_csp(false);
  rewrite_driver()->AddServerCspHeader("script-src 'none'");
  ValidateNoChanges("csp_server_off", "<head></head>");
  EXPECT_EQ(0, rewrite_driver()->content_security_policy().policies_size());
}

TEST_F(ScanFilterTest, CspParseOff) {
  options()->set_honor_csp(false);

  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", "img-src https:");
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges("csp_parse",
                    "<meta http-equiv=\"Content-Security-Policy\" "
                    "content=\"img-src www.example.com\">");
  EXPECT_EQ(0, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("http://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.org/foo.png"), CspDirective::kImgSrc));
  EXPECT_TRUE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("http://www.example.org/foo.png"), CspDirective::kImgSrc));
}

// Only so many policies are kept. They all have to agree, so past the limit
// nothing is permitted any more.
TEST_F(ScanFilterTest, CspTooManyPolicies) {
  const GoogleUrl image("https://www.example.com/foo.png");
  GoogleString policies = "img-src *";
  for (size_t i = 1; i < RewriteDriver::kMaxCspPolicies; ++i) {
    StrAppend(&policies, ",img-src *");
  }
  ValidateNoChanges(
      "csp_at_limit",
      StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"",
             policies, "\">"));
  EXPECT_EQ(RewriteDriver::kMaxCspPolicies,
            rewrite_driver()->content_security_policy().policies_size());
  EXPECT_TRUE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_TRUE(
      rewrite_driver()->content_security_policy().PermitsInlineScript());

  for (int i = 0; i < 1000; ++i) {
    StrAppend(&policies, ",img-src *");
  }
  ValidateNoChanges(
      "csp_past_limit",
      StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"",
             policies, "\">"));
  EXPECT_EQ(RewriteDriver::kMaxCspPolicies + 1,
            rewrite_driver()->content_security_policy().policies_size());
  EXPECT_FALSE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_FALSE(
      rewrite_driver()->content_security_policy().PermitsInlineScript());
}

// The limit is per document, however the policies are spread over headers and
// <meta> tags. One of those we dropped might have had a base-uri.
TEST_F(ScanFilterTest, CspTooManyPoliciesManyTags) {
  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", "img-src *");
  rewrite_driver()->set_response_headers_ptr(&headers);
  GoogleString html;
  for (int i = 0; i < 1000; ++i) {
    StrAppend(&html,
              "<meta http-equiv=\"Content-Security-Policy\" "
              "content=\"img-src *\">");
  }
  StrAppend(&html, "<base href=\"http://example.com/index.html\">");
  ValidateNoChanges("csp_many_tags", html);
  EXPECT_EQ(RewriteDriver::kMaxCspPolicies + 1,
            rewrite_driver()->content_security_policy().policies_size());
  EXPECT_FALSE(rewrite_driver()->IsLoadPermittedByCsp(
      GoogleUrl("https://www.example.com/foo.png"), CspDirective::kImgSrc));
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// Only so many source expressions are kept, as each URL on the page may be
// matched against every one of them. Past the limit nothing is permitted.
TEST_F(ScanFilterTest, CspTooManySourceExpressions) {
  const GoogleUrl image("https://www.example.com/foo.png");
  GoogleString policy = "img-src *";
  for (size_t i = 1; i < RewriteDriver::kMaxCspSourceExpressions; ++i) {
    StrAppend(&policy, " a.example.org");
  }
  ValidateNoChanges(
      "csp_sources_at_limit",
      StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"", policy,
             "\">"));
  EXPECT_EQ(1, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_EQ(RewriteDriver::kMaxCspSourceExpressions,
            rewrite_driver()->content_security_policy().NumSourceExpressions());
  EXPECT_TRUE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_TRUE(
      rewrite_driver()->content_security_policy().PermitsInlineScript());

  StrAppend(&policy, " a.example.org");
  ValidateNoChanges(
      "csp_sources_past_limit",
      StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"", policy,
             "\">"));
  EXPECT_EQ(1, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_FALSE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_FALSE(
      rewrite_driver()->content_security_policy().PermitsInlineScript());
}

// The limit is per document, however the source expressions are spread over
// directives, headers and <meta> tags. The policy we dropped might have had a
// base-uri.
TEST_F(ScanFilterTest, CspTooManySourceExpressionsManyPolicies) {
  const GoogleUrl image("https://www.example.com/foo.png");
  // Half of the limit in each policy, over two directives.
  GoogleString sources;
  for (size_t i = 0; i < RewriteDriver::kMaxCspSourceExpressions / 4; ++i) {
    StrAppend(&sources, " *");
  }
  const GoogleString policy =
      StrCat("img-src", sources, "; script-src", sources);
  const GoogleString html =
      StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"", policy,
             "\"><base href=\"http://example.com/index.html\">");

  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", policy);
  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges("csp_sources_at_limit", html);
  EXPECT_EQ(2, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_EQ(RewriteDriver::kMaxCspSourceExpressions,
            rewrite_driver()->content_security_policy().NumSourceExpressions());
  EXPECT_TRUE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_FALSE(rewrite_driver()->other_base_problem());

  rewrite_driver()->set_response_headers_ptr(&headers);
  ValidateNoChanges("csp_sources_past_limit",
                    StrCat("<meta http-equiv=\"Content-Security-Policy\" "
                           "content=\"img-src *\">",
                           html));
  EXPECT_EQ(3, rewrite_driver()->content_security_policy().policies_size());
  EXPECT_FALSE(
      rewrite_driver()->IsLoadPermittedByCsp(image, CspDirective::kImgSrc));
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, CspBase1) {
  rewrite_driver()->AddFilters();
  EnableDebug();
  // The default base (the URL) is overridden by a base tag.
  static const char kTestName[] = "set_base";
  static const char kNewBase[] = "http://example.com/index.html";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"img-src www.example.com\">";
  ValidateNoChanges(kTestName, StrCat("<head>", kCsp, "<base href=\"", kNewBase,
                                      "\">"
                                      "</head>"));
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, CspBase2) {
  rewrite_driver()->AddFilters();
  EnableDebug();
  // The default base (the URL) is overridden by a base tag.
  static const char kTestName[] = "set_base";
  static const char kNewBase[] = "http://example.com/index.html";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"base-uri www.example.com\">";
  ValidateExpected(
      kTestName,
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "</head>"),
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "<!--Unable to check safety of a base with CSP base-uri, "
             "proceeding conservatively.-->"
             "</head>"));
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// base-uri 'none' provably makes the browser ignore every <base>, so the tag
// is inert: rewriting proceeds (no base problem) and the base is not honored.
TEST_F(ScanFilterTest, CspBaseNeutralizedByNone) {
  rewrite_driver()->AddFilters();
  EnableDebug();
  static const char kTestName[] = "set_base";
  static const char kNewBase[] = "http://example.com/index.html";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"base-uri 'none'\">";
  ValidateExpected(
      kTestName,
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "</head>"),
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "<!--CSP base-uri neutralizes this base (the browser ignores it), "
             "so it is treated as inert and rewriting proceeds.-->"
             "</head>"));
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// An empty base-uri source list is equivalent to 'none' and likewise inert.
TEST_F(ScanFilterTest, CspBaseNeutralizedByEmptyList) {
  rewrite_driver()->AddFilters();
  EnableDebug();
  static const char kTestName[] = "set_base";
  static const char kNewBase[] = "http://example.com/index.html";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" content=\"base-uri\">";
  ValidateExpected(
      kTestName,
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "</head>"),
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "<!--CSP base-uri neutralizes this base (the browser ignores it), "
             "so it is treated as inert and rewriting proceeds.-->"
             "</head>"));
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// Adversarial: base-uri 'self' still permits a same-origin <base> that can
// change the path (and thus relative-URL resolution), so we must NOT relax ---
// the conservative bail is preserved.
TEST_F(ScanFilterTest, CspBaseSelfStillBails) {
  rewrite_driver()->AddFilters();
  EnableDebug();
  static const char kTestName[] = "set_base";
  static const char kNewBase[] = "http://example.com/index.html";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"base-uri 'self'\">";
  ValidateExpected(
      kTestName,
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "</head>"),
      StrCat("<head>", kCsp, "<base href=\"", kNewBase,
             "\">"
             "<!--Unable to check safety of a base with CSP base-uri, "
             "proceeding conservatively.-->"
             "</head>"));
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// A <base> inside a <template> is not part of the document: browsers ignore
// it when they compute the page's base URL, so the base stays the page URL.
TEST_F(ScanFilterTest, BaseInsideTemplateIsNotThePageBase) {
  const char kTestName[] = "template_base";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<template><base href=\"http://other.example.org/\">"
                    "</template>"
                    "<a href=\"help.html\">link</a>"
                    "</head>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
  // No browser uses it, so the page's base URL is known.
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// References before a <base> inside a <template> do not mark the page as
// having references before its base: the page has no base.
TEST_F(ScanFilterTest, RefsBeforeBaseInsideTemplateAreNotRefsBeforeBase) {
  const char kTestName[] = "refs_before_template_base";
  ValidateNoChanges(kTestName,
                    "<head>"
                    "<a href=\"help.html\">link</a>"
                    "<template><base href=\"http://other.example.org/\">"
                    "</template>"
                    "</head>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

// A real <base> after one inside a <template> is the page's base.
TEST_F(ScanFilterTest, BaseAfterBaseInsideTemplateIsThePageBase) {
  const char kTestName[] = "base_after_template_base";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName,
                    StrCat("<head>"
                           "<template><base href=\"http://other.example.org/\">"
                           "</template>"
                           "<base href=\"",
                           kNewBase,
                           "\">"
                           "</head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

// References before the real <base> still count, wherever a <base> inside a
// <template> sits between them.
TEST_F(ScanFilterTest, RefsBeforeRealBaseCountPastBaseInsideTemplate) {
  const char kTestName[] = "refs_template_base_real_base";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName,
                    StrCat("<head>"
                           "<template><base href=\"http://other.example.org/\">"
                           "</template>"
                           "<a href=\"help.html\">link</a>"
                           "<base href=\"",
                           kNewBase,
                           "\">"
                           "</head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->refs_before_base());
}

// A declarative shadow root is a <template> too: its <base> is not the page's.
TEST_F(ScanFilterTest, BaseInsideShadowRootTemplateIsNotThePageBase) {
  const char kTestName[] = "shadow_root_base";
  ValidateNoChanges(kTestName,
                    "<body><div>"
                    "<template shadowrootmode=\"open\">"
                    "<base href=\"http://other.example.org/\">"
                    "</template></div>"
                    "<img src=\"a.png\">"
                    "</body>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// A <base> deep inside nested templates is not the page's either.
TEST_F(ScanFilterTest, BaseInsideNestedTemplateIsNotThePageBase) {
  const char kTestName[] = "nested_template_base";
  ValidateNoChanges(kTestName,
                    "<head><template><div><template>"
                    "<base href=\"http://other.example.org/\">"
                    "</template></div></template></head>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// The <template> and its <base> may arrive in different flush windows.
TEST_F(ScanFilterTest, BaseInsideTemplateSplitByAFlushIsNotThePageBase) {
  SetupWriter();
  const GoogleString url = StrCat(kTestDomain, "flushed_template_base.html");
  html_parse()->StartParse(url);
  html_parse()->ParseText("<head><template><div>");
  html_parse()->Flush();
  html_parse()->ParseText(
      "<base href=\"http://other.example.org/\"></div></template>");
  html_parse()->Flush();
  html_parse()->ParseText("<a href=\"help.html\">link</a></head>");
  html_parse()->FinishParse();
  EXPECT_STREQ(url, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// A <base> inside a <template> is ignored even under a CSP base-uri, which
// governs only the page's own <base>.
TEST_F(ScanFilterTest, BaseInsideTemplateIsIgnoredUnderCspBaseUri) {
  rewrite_driver()->AddFilters();
  const char kTestName[] = "csp_template_base";
  static const char kCsp[] =
      "<meta http-equiv=\"Content-Security-Policy\" "
      "content=\"base-uri 'self'\">";
  ValidateNoChanges(kTestName,
                    StrCat("<head>", kCsp,
                           "<template><base href=\"http://other.example.org/\">"
                           "</template></head>"));
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// A <base> after a closed <template> is the page's base, as usual.
TEST_F(ScanFilterTest, BaseAfterAClosedTemplateIsThePageBase) {
  const char kTestName[] = "base_after_template";
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(kTestName, StrCat("<head><template><p>x</p></template>"
                                      "<base href=\"",
                                      kNewBase, "\"></head>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
}

// A <template/> start tag opens a template: an HTML parser ignores the slash.
// So a <base> after it is inside the template, and not the page's.
TEST_F(ScanFilterTest, BaseAfterTemplateWithSlashIsNotThePageBase) {
  const char kTestName[] = "template_slash_base";
  ValidateNoChanges(kTestName,
                    "<head><template/><base href=\"http://other.example.org/\">"
                    "</template><a href=\"help.html\">link</a></head>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->refs_before_base());
}

// The same when the template is never closed.
TEST_F(ScanFilterTest, BaseInUnclosedTemplateWithSlashIsNotThePageBase) {
  const char kTestName[] = "unclosed_template_slash_base";
  ValidateNoChanges(kTestName,
                    "<template/><base href=\"http://other.example.org/\">"
                    "<a href=\"help.html\">link</a>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// A browser that runs scripts reads the content of <noscript>, <noembed> and
// <noframes> as text, so a <base> there is not the page's.
TEST_F(ScanFilterTest, BaseInsideNoscriptLikeElementIsNotThePageBase) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    GoogleString name = StrCat("base_in_", tag);
    ValidateNoChanges(
        name,
        StrCat("<head><", tag, "><base href=\"http://other.example.org/\"></",
               tag, "><a href=\"help.html\">link</a></head>"));
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << tag;
    EXPECT_FALSE(rewrite_driver()->refs_before_base()) << tag;
  }
  // A browser that runs no scripts may use such a <base>, so the base
  // is not known.
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// A <base> in SVG or MathML is not the HTML <base> element.
TEST_F(ScanFilterTest, ForeignBaseIsNotThePageBase) {
  for (const char* tag : {"svg", "math"}) {
    GoogleString name = StrCat("foreign_base_in_", tag);
    ValidateNoChanges(
        name,
        StrCat("<body><", tag, "><base href=\"http://other.example.org/\"/></",
               tag, "><img src=\"a.png\"></body>"));
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << tag;
  }
}

// Under a proxy suffix the page's <base> is rewritten to the page's base URL;
// a <base> browsers ignore is left as written.
TEST_F(ScanFilterTest, ProxySuffixLeavesBaseInsideTemplateAlone) {
  options()->ClearSignatureForTesting();
  options()->WriteableDomainLawyer()->set_proxy_suffix(".suffix");
  rewrite_driver()->AddFilters();
  const GoogleString url = "http://www.example.com.suffix/index.html";
  const char kTemplateBase[] =
      "<template><base href=\"http://other.example.org/\"></template>";
  ValidateExpectedUrl(url, StrCat("<head>", kTemplateBase, "</head>"),
                      StrCat("<head>", kTemplateBase, "</head>"));
  ValidateExpectedUrl(url,
                      StrCat("<head>", kTemplateBase,
                             "<base href=\"http://www.example.com/\"></head>"),
                      StrCat("<head>", kTemplateBase,
                             "<base href=\"http://www.example.com.suffix/\">"
                             "</head>"));
}

// A browser ignores the "/" of "/>" on these elements, so the <base> after
// one is that element's text (or, for <noscript/>, <noembed/> and
// <noframes/>, its content), not the page's <base>.
TEST_F(ScanFilterTest, BaseAfterRawTextElementWithSlashIsNotThePageBase) {
  for (const char* tag : {"script", "style", "textarea", "xmp", "iframe",
                          "noscript", "noembed", "noframes", "title"}) {
    GoogleString name = StrCat("slash_", tag);
    ValidateNoChanges(
        name,
        StrCat("<head><", tag, "/><base href=\"http://other.example.org/\"></",
               tag, "><a href=\"help.html\">link</a></head>"));
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << tag;
  }
}

// A <div> closes the open paragraph through the <span>, as browsers do, so
// the </span> in the SVG matches nothing and <noscript/> is an SVG element.
// In each of these pages the <base> after <noscript/> is not the page's: it
// is an SVG element, or inside an HTML <noscript>.
TEST_F(ScanFilterTest, BaseAfterNoscriptSlashNearParagraphIsNotThePageBase) {
  const char* const kPages[] = {
      "<p><span><div>X</div><svg width=10 height=10></span><noscript/>"
      "<base href=\"http://other.example.org/\"></svg>",
      "<p><span><div>X</div></span><noscript/>"
      "<base href=\"http://other.example.org/\">",
      "<p><b><div>X<svg></b><noscript/>"
      "<base href=\"http://other.example.org/\"></svg></div></b></p>",
      "<p><span><div><svg></p><noscript/>"
      "<base href=\"http://other.example.org/\">",
      "<p><span><noscript/><div><base href=\"http://other.example.org/\">",
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString name = StrCat("noscript_slash_p_", IntegerToString(n++));
    ValidateNoChanges(name, page);
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << page;
  }
}

// In a <template> with no table of its own, a cell end tag reached from
// inside foreign content must not end the template: the <base> stays in the
// template's content.
TEST_F(ScanFilterTest,
       BaseAfterCellEndInTemplateForeignContentIsNotThePageBase) {
  const char kTestName[] = "template_cell_foreign";
  ValidateNoChanges(kTestName,
                    "<template><td><svg><foreignObject><div><svg></td>"
                    "<template><div></template>"
                    "<base href=\"http://other.example.org/\">");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// With a table open and its row end tag omitted, the parser stays in SVG, so
// the <base> is an SVG element, not the HTML <base>.
TEST_F(ScanFilterTest, BaseAfterRowEndInTableForeignContentIsNotThePageBase) {
  const char kTestName[] = "table_row_foreign";
  ValidateNoChanges(kTestName,
                    "<table><td><svg><foreignObject><div><svg></tr>"
                    "<template><base href=\"http://other.example.org/\">");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// A browser reads everything after a <plaintext> start tag as text, so a
// <base> after one is not the page's; to a browser that runs no scripts a
// <plaintext> inside a <noscript> is an element, so the base is not known.
TEST_F(ScanFilterTest, BaseAfterPlaintextIsNotThePageBase) {
  const char* const kPages[] = {
      "<plaintext><base href=\"http://other.example.org/\">",
      "<plaintext></plaintext><base href=\"http://other.example.org/\">",
      "<plaintext/><base href=\"http://other.example.org/\">",
      ("<noscript><plaintext></noscript><base "
       "href=\"http://other.example.org/\">"),
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString name = StrCat("plaintext_", IntegerToString(n++));
    ValidateNoChanges(name, page);
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << page;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << page;
  }
}

// A <base> before a <plaintext>, and a <plaintext> in SVG, change nothing.
TEST_F(ScanFilterTest, BaseBeforePlaintextOrSvgPlaintextIsThePageBase) {
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges("base_before_plaintext",
                    StrCat("<base href=\"", kNewBase, "\"><plaintext>x"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
  ValidateNoChanges("svg_plaintext",
                    StrCat("<svg><plaintext></plaintext></svg><base href=\"",
                           kNewBase, "\">"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// What follows an end tag's name, up to the '>', is that end tag's: the
// <base> there is not an element.
TEST_F(ScanFilterTest, BaseInsideAnEndTagIsNotThePageBase) {
  const char kTestName[] = "base_inside_end_tag";
  ValidateNoChanges(kTestName,
                    "<p>x</p <base href=\"http://other.example.org/\">");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// The same after a tag name with a character such as '&' in it: the <base>
// is an attribute name of that tag.
TEST_F(ScanFilterTest, BaseAfterTagNameCharactersIsNotThePageBase) {
  const char kTestName[] = "base_after_tag_name_characters";
  ValidateNoChanges(kTestName,
                    "<a& <base href=\"http://other.example.org/\">x</a&>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// A NUL in a tag name or before an end tag's attributes does not end the tag:
// the <base> there is not an element. Also with a flush at every position.
TEST_F(ScanFilterTest, BaseAfterNulInATagIsNotThePageBase) {
  const GoogleString kInputs[] = {
      GoogleString("<a\0 <base href=\"http://other.example.org/\">t", 44),
      GoogleString("<p>x</p\0 <base href=\"http://other.example.org/\">y", 49),
      GoogleString("<p>x</p \0<base href=\"http://other.example.org/\">y", 49),
  };
  for (const GoogleString& input : kInputs) {
    const char kTestName[] = "nul_in_tag";
    ValidateNoChanges(kTestName, input);
    EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
                 rewrite_driver()->base_url().Spec());
    SetupWriter();
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      const GoogleString url =
          StrCat(kTestDomain, "nul_flush_", IntegerToString(i), ".html");
      output_buffer_.clear();
      html_parse()->StartParse(url);
      html_parse()->ParseText(StringPiece(input).substr(0, i));
      html_parse()->Flush();
      html_parse()->ParseText(StringPiece(input).substr(i));
      html_parse()->FinishParse();
      EXPECT_EQ(input, output_buffer_) << "flush at " << i;
      EXPECT_STREQ(url, rewrite_driver()->base_url().Spec())
          << "flush at " << i;
    }
  }
}

// After "</", a character that is not an ASCII letter starts a bogus comment
// ending at the first '>': the quotes in "</1 a='>" do not reach past it, so
// the <base> after it is inside a comment or a template. Also with a flush at
// every position.
TEST_F(ScanFilterTest, BaseAfterABogusCommentEndTagIsNotThePageBase) {
  const GoogleString kInputs[] = {
      "</1 a='><!--'><base href=\"http://other.example.org/\">-->",
      "</1 a='><template>'><base href=\"http://other.example.org/\">"
      "</template>",
      "</-x a='><!--'><base href=\"http://other.example.org/\">-->",
      "</\xe9x a='><!--'><base href=\"http://other.example.org/\">-->",
  };
  for (const GoogleString& input : kInputs) {
    const char kTestName[] = "bogus_comment_end_tag";
    ValidateNoChanges(kTestName, input);
    EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
                 rewrite_driver()->base_url().Spec())
        << input;
    SetupWriter();
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      const GoogleString url =
          StrCat(kTestDomain, "bogus_flush_", IntegerToString(i), ".html");
      output_buffer_.clear();
      html_parse()->StartParse(url);
      html_parse()->ParseText(StringPiece(input).substr(0, i));
      html_parse()->Flush();
      html_parse()->ParseText(StringPiece(input).substr(i));
      html_parse()->FinishParse();
      EXPECT_EQ(input, output_buffer_) << "flush at " << i;
      EXPECT_STREQ(url, rewrite_driver()->base_url().Spec())
          << input << " flush at " << i;
    }
  }
}

// After "<!", a mismatch starts a bogus comment that ends at the first '>':
// the <base> after "<!", "<! ", "<!-" or a partial "<![CDATA[" is in it.
// Also with a flush at every position.
TEST_F(ScanFilterTest,
       BaseInABogusCommentAfterMarkupDeclarationIsNotThePageBase) {
  const GoogleString kInputs[] = {
      "<!<base href=\"http://other.example.org/\">",
      "<! <base href=\"http://other.example.org/\">",
      "<!-<base href=\"http://other.example.org/\">",
      "<![<base href=\"http://other.example.org/\">",
      "<!-x<base href=\"http://other.example.org/\">",
      "<![C<base href=\"http://other.example.org/\">",
      "<![CDATA<base href=\"http://other.example.org/\">",
  };
  for (const GoogleString& input : kInputs) {
    const char kTestName[] = "markup_declaration_bogus_comment";
    ValidateNoChanges(kTestName, input);
    EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
                 rewrite_driver()->base_url().Spec())
        << input;
    SetupWriter();
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      const GoogleString url =
          StrCat(kTestDomain, "markup_flush_", IntegerToString(i), ".html");
      output_buffer_.clear();
      html_parse()->StartParse(url);
      html_parse()->ParseText(StringPiece(input).substr(0, i));
      html_parse()->Flush();
      html_parse()->ParseText(StringPiece(input).substr(i));
      html_parse()->FinishParse();
      EXPECT_EQ(input, output_buffer_) << "flush at " << i;
      EXPECT_STREQ(url, rewrite_driver()->base_url().Spec())
          << input << " flush at " << i;
    }
  }
}

// A <base> in a <template> inside a <noscript> may be the page's to a browser
// that runs scripts (the <noscript> ends at its first end tag), so the base is
// not known; one in a <template> elsewhere is never the page's.
TEST_F(ScanFilterTest, BaseInTemplateInsideNoscriptLeavesTheBaseUnknown) {
  ValidateNoChanges("noscript_template_base",
                    "<noscript><template></noscript>"
                    "<base href=\"http://other.example.org/\">");
  EXPECT_STREQ(StrCat(kTestDomain, "noscript_template_base.html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// Browsers with the older select parsing drop a <base> inside a <select>; the
// newer one may keep it. Browsers drop a <base> after a <frameset>, or keep
// it where they ignore the <frameset>. So the base is not known.
TEST_F(ScanFilterTest, BaseInsideSelectOrAfterFramesetLeavesTheBaseUnknown) {
  const char* const kPages[] = {
      "<select><base href=\"http://other.example.org/\"></select>",
      "<head><select><base href=\"http://other.example.org/\"></head>",
      "<select><option>x<base href=\"http://other.example.org/\"></select>",
      "<select><optgroup><base href=\"http://other.example.org/\"></select>",
      ("<table><tr><td><select><base href=\"http://other.example.org/\">"
       "</select></td></tr></table>"),
      "<frameset><base href=\"http://other.example.org/\"></frameset>",
      "<frameset></frameset><base href=\"http://other.example.org/\">",
      "<FRAMESET></FRAMESET><base href=\"http://other.example.org/\">",
      "<p>x</p><frameset><base href=\"http://other.example.org/\">",
      "<noscript><frameset></noscript><base "
      "href=\"http://other.example.org/\">",
      ("<svg><foreignObject><frameset></foreignObject></svg>"
       "<base href=\"http://other.example.org/\">"),
      ("<template><frameset></template>"
       "<base href=\"http://other.example.org/\">"),
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString name = StrCat("select_frameset_", IntegerToString(n++));
    ValidateNoChanges(name, page);
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << page;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << page;
  }
}

// Browsers move a <base> inside a table, but not inside a cell or caption, to
// before the table. There it can come before a <base> earlier in the source,
// as in the last page, so the base is not known.
TEST_F(ScanFilterTest, BaseMovedOutOfATableLeavesTheBaseUnknown) {
  const char* const kPages[] = {
      "<table><base href=\"http://other.example.org/\"></table>",
      "<table><tbody><base href=\"http://other.example.org/\"></table>",
      "<table><thead><base href=\"http://other.example.org/\"></table>",
      "<table><tfoot><base href=\"http://other.example.org/\"></table>",
      "<table><tr><base href=\"http://other.example.org/\"></tr></table>",
      "<table><colgroup><base href=\"http://other.example.org/\"></table>",
      "<table><div><base href=\"http://other.example.org/\"></div></table>",
      ("<table><tr><td>x</td></tr><base href=\"http://other.example.org/\">"
       "</table>"),
      ("<table><tr><td><table><base href=\"http://other.example.org/\">"
       "</table></td></tr></table>"),
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString name = StrCat("table_base_", IntegerToString(n++));
    ValidateNoChanges(name, page);
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << page;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << page;
  }
  // The <base> in the cell comes first in the source and is adopted; the
  // later one comes first in browsers.
  ValidateNoChanges("table_base_after_cell_base",
                    "<table><tr><td><base href=\"http://example.com/a/\">"
                    "</td></tr><base href=\"http://other.example.org/\">"
                    "</table>");
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
  // The same with the cell's <base> in a table inside the outer table.
  ValidateNoChanges("table_base_after_nested_cell_base",
                    "<table><tr><td><table><tr><td>"
                    "<base href=\"http://example.com/a/\"></td></tr></table>"
                    "</td></tr><base href=\"http://other.example.org/\">"
                    "</table>");
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

// After the page's <base>, when it comes before every table and select, a
// <base> browsers drop or move changes nothing: the page's <base> still comes
// first.
TEST_F(ScanFilterTest, BaseDroppedOrMovedAfterThePageBaseKeepsIt) {
  const char kNewBase[] = "http://example.com/index.html";
  const char* const kStrays[] = {
      "<select><base href=\"http://other.example.org/\"></select>",
      "<select><optgroup><base href=\"http://other.example.org/\"></select>",
      "<table><base href=\"http://other.example.org/\"></table>",
      "<table><tr><base href=\"http://other.example.org/\"></tr></table>",
  };
  int n = 0;
  for (const char* stray : kStrays) {
    GoogleString html =
        StrCat("<head><base href=\"", kNewBase, "\"></head>", stray);
    GoogleString name = StrCat("stray_base_", IntegerToString(n++));
    ValidateNoChanges(name, html);
    EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec()) << html;
    EXPECT_FALSE(rewrite_driver()->other_base_problem()) << html;
  }
}

// Browsers may close a cell, a row or a select where this parser keeps it
// open, drop the <svg> or <math> start tag inside a <select>, and drop the
// page's <base> with the body a <frameset> replaces (this parser cannot tell
// reliably whether browsers put that <base> in the head). So a <base> after a
// table, select or frameset start tag is not known to be the page's, nor one
// before a <frameset>.
TEST_F(ScanFilterTest, BaseAfterTableSelectOrFramesetLeavesTheBaseUnknown) {
  const char* const kPages[] = {
      "<table></table><base href=\"http://other.example.org/\">",
      "<select/><base href=\"http://other.example.org/\">",
      "<div><select></div><base href=\"http://other.example.org/\">",
      "<div><base href=\"http://example.com/a/\"><frameset>",
      ("<div><base href=\"http://example.com/a/\"><frameset>"
       "<base href=\"http://other.example.org/\">"),
      ("<table><td><base href=\"http://example.com/a/\"></tr>"
       "<base href=\"http://other.example.org/\">"),
      ("<table><tr><td><base href=\"http://example.com/a/\"><col>"
       "<base href=\"http://other.example.org/\">"),
      ("<b><table><td><base href=\"http://example.com/a/\"></td></b>"
       "<base href=\"http://other.example.org/\">"),
      ("<div><table><td></div><base href=\"http://example.com/a/\"></td>"
       "<base href=\"http://other.example.org/\">"),
      ("<table><tr><td><base href=\"http://example.com/a/\"></td></tr>"
       "</table>"),
      "<head><base href=\"http://example.com/a/\"></head><frameset>",
      "<a><head><base href=\"http://example.com/a/\"><frameset>",
      ("<select><svg><select><article>"
       "<base href=\"http://other.example.org/\">"),
      "<select><math><input type=hidden><base "
      "href=\"http://other.example.org/\">",
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString name = StrCat("after_table_", IntegerToString(n++));
    ValidateNoChanges(name, page);
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << page;
  }
}

// A <base> before any table or select is the page's base, also with tables
// or selects after it, as is one after an SVG <frameset>. A <base> in a <template> with a <select> or a table never is,
// and changes nothing.
TEST_F(ScanFilterTest, BaseBeforeAnyTableOrSelectIsThePageBase) {
  const char kNewBase[] = "http://example.com/index.html";
  const char* const kPages[] = {
      "<head><base href=\"%s\"></head>",
      "<head><base href=\"%s\"></head><table><tr><td>x</td></tr></table>",
      "<base href=\"%s\"><select></select>",
      "<svg><frameset></frameset></svg><base href=\"%s\">",
  };
  int n = 0;
  for (const char* page : kPages) {
    GoogleString html(page);
    GlobalReplaceSubstring("%s", kNewBase, &html);
    GoogleString name = StrCat("first_base_", IntegerToString(n++));
    ValidateNoChanges(name, html);
    EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec()) << html;
    EXPECT_FALSE(rewrite_driver()->other_base_problem()) << html;
  }
  for (const char* page :
       {"<select><template><base href=\"http://other.example.org/\">"
        "</template></select>",
        "<table><template><base href=\"http://other.example.org/\">"
        "</template></table>",
        "<template><table><base href=\"http://other.example.org/\">"
        "</table></template>"}) {
    ValidateNoChanges("template_in_select_or_table", page);
    EXPECT_STREQ(StrCat(kTestDomain, "template_in_select_or_table.html"),
                 rewrite_driver()->base_url().Spec())
        << page;
    EXPECT_FALSE(rewrite_driver()->other_base_problem()) << page;
  }
  // The template's table counts for nothing: a <base> after it is the
  // page's.
  ValidateNoChanges("after_template_table",
                    StrCat("<template><table></table></template><base href=\"",
                           kNewBase, "\">"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// Text the parser passes through may hold a <frameset> start tag, which may
// drop the page's <base>: the base URL is then not known, wherever a flush
// falls. Without one, the page's <base> is kept (the next test).
TEST_F(ScanFilterTest, FramesetInPassedThroughTextLeavesTheBaseUnknown) {
  const char kNewBase[] = "http://example.com/index.html";
  const GoogleString input = StrCat("<head><base href=\"", kNewBase,
                                    "\"></head><svg><desc><th>x<FrameSet>");
  ValidateNoChanges("passed_frameset", input);
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
  for (int i = static_cast<int>(input.find("<th>")) + 4;
       i < static_cast<int>(input.size()); ++i) {
    SetupWriter();
    output_buffer_.clear();
    html_parse()->StartParse(
        StrCat(kTestDomain, "passed_frameset_", IntegerToString(i), ".html"));
    html_parse()->ParseText(StringPiece(input).substr(0, i));
    html_parse()->Flush();
    html_parse()->ParseText(StringPiece(input).substr(i));
    html_parse()->FinishParse();
    EXPECT_EQ(input, output_buffer_) << "flush at " << i;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << "flush at " << i;
  }
}

TEST_F(ScanFilterTest, PassedThroughTextWithoutFramesetKeepsTheBase) {
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges("passed_no_frameset",
                    StrCat("<head><base href=\"", kNewBase,
                           "\"></head><svg><desc><th>x<frame>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// In HTML content "<![CDATA[" starts a bogus comment ending at the first '>':
// the <base> after it is the page's, as in browsers. Also with a flush at
// every position. In SVG content it is a CDATA section, and the <base> is
// text.
TEST_F(ScanFilterTest, BaseAfterCdataStartInHtmlContentIsThePageBase) {
  const char kNewBase[] = "http://example.com/index.html";
  const GoogleString input =
      StrCat("<![CDATA[ > <base href=\"", kNewBase, "\"> ]]>");
  ValidateNoChanges("cdata_base", input);
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  SetupWriter();
  for (int i = 1; i < static_cast<int>(input.size()); ++i) {
    output_buffer_.clear();
    html_parse()->StartParse(
        StrCat(kTestDomain, "cdata_flush_", IntegerToString(i), ".html"));
    html_parse()->ParseText(StringPiece(input).substr(0, i));
    html_parse()->Flush();
    html_parse()->ParseText(StringPiece(input).substr(i));
    html_parse()->FinishParse();
    EXPECT_EQ(input, output_buffer_) << "flush at " << i;
    EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec())
        << "flush at " << i;
  }

  const char kTestName[] = "svg_cdata_base";
  ValidateNoChanges(
      kTestName,
      "<svg><![CDATA[ > <base href=\"http://other.example.org/\"> ]]></svg>");
  EXPECT_STREQ(StrCat(kTestDomain, kTestName, ".html"),
               rewrite_driver()->base_url().Spec());
}

// "]]]>" ends a CDATA section in SVG content, as in browsers: a <base> after
// the </svg> that follows is the page's, and one in a <title> after "]]>"
// text is that title's text. Also with a flush at every position.
TEST_F(ScanFilterTest, CdataSectionEndAfterMoreBrackets) {
  const char kNewBase[] = "http://example.com/index.html";
  const GoogleString adopted =
      StrCat("<svg><![CDATA[x]]]></svg><base href=\"", kNewBase, "\">");
  const GoogleString ignored =
      "<svg><![CDATA[]]]></svg>]]><title><base "
      "href=\"http://other.example.org/\"></title>";
  ValidateNoChanges("cdata_brackets_adopted", adopted);
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  ValidateNoChanges("cdata_brackets_ignored", ignored);
  EXPECT_STREQ(StrCat(kTestDomain, "cdata_brackets_ignored.html"),
               rewrite_driver()->base_url().Spec());
  SetupWriter();
  for (const GoogleString* input : {&adopted, &ignored}) {
    for (int i = 1; i < static_cast<int>(input->size()); ++i) {
      const GoogleString url =
          StrCat(kTestDomain, "brackets_flush_", IntegerToString(i), ".html");
      output_buffer_.clear();
      html_parse()->StartParse(url);
      html_parse()->ParseText(StringPiece(*input).substr(0, i));
      html_parse()->Flush();
      html_parse()->ParseText(StringPiece(*input).substr(i));
      html_parse()->FinishParse();
      EXPECT_EQ(*input, output_buffer_) << "flush at " << i;
      EXPECT_STREQ(input == &adopted ? GoogleString(kNewBase) : url,
                   rewrite_driver()->base_url().Spec())
          << *input << " flush at " << i;
    }
  }
}

// Browsers end a <noscript> (when they run scripts), <noembed> or <noframes>
// at the first end tag of its name, also inside what looks like a comment, so
// they read the <base> after the comment as the textarea's text, while to
// this parser it is an element outside the noscript.  The rest of the page is
// passed through from the end of the comment, and the base is not known.
// Also with a flush at every position.
TEST_F(ScanFilterTest, BaseAfterHiddenEndTagLeavesTheBaseUnknown) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    const GoogleString input =
        StrCat("<", tag, "><!--</", tag, "><textarea>--></", tag,
               "><base href=\"http://other.example.org/\"></textarea>"
               "<img src=\"a.png\">");
    const GoogleString name = StrCat("hidden_end_", tag);
    ValidateNoChanges(name, input);
    EXPECT_STREQ(StrCat(kTestDomain, name, ".html"),
                 rewrite_driver()->base_url().Spec())
        << input;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << input;
    SetupWriter();
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      const GoogleString url =
          StrCat(kTestDomain, "hidden_end_flush_", IntegerToString(i), ".html");
      output_buffer_.clear();
      html_parse()->StartParse(url);
      html_parse()->ParseText(StringPiece(input).substr(0, i));
      html_parse()->Flush();
      html_parse()->ParseText(StringPiece(input).substr(i));
      html_parse()->FinishParse();
      EXPECT_EQ(input, output_buffer_) << input << " flush at " << i;
      EXPECT_STREQ(url, rewrite_driver()->base_url().Spec())
          << input << " flush at " << i;
      EXPECT_TRUE(rewrite_driver()->other_base_problem())
          << input << " flush at " << i;
    }
  }
}

// The same for an end tag of another element that would close the noembed:
// browsers read it as text there.
TEST_F(ScanFilterTest, BaseAfterEndTagClosingNoembedLeavesTheBaseUnknown) {
  for (const char* input :
       {"<p><noembed><b><hr></p><base href=\"http://other.example.org/\">",
        "<li><pre><noscript/>x</pre><base href=\"http://other.example.org/\">"}) {
    ValidateNoChanges("end_tag_closing_noembed", input);
    EXPECT_STREQ(StrCat(kTestDomain, "end_tag_closing_noembed.html"),
                 rewrite_driver()->base_url().Spec())
        << input;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << input;
  }
}

// The base is not known as soon as the parser reads the hidden end tag: also
// when the input ends inside the token that holds it, and in a flush window
// that holds no text, only the elements an end tag of another element closes.
TEST_F(ScanFilterTest, HiddenEndTagLeavesTheBaseUnknownAtTheEndOfTheInput) {
  for (const char* input : {
           "<img src=\"a.png\"><noscript><textarea></noscript>"
           "<base href=\"//other.example.org/\">",
           "<img src=\"a.png\"><noscript><!--</noscript>"
           "<base href=\"//other.example.org/\">",
           "<img src=\"a.png\"><noscript><style></noscript>",
       }) {
    ValidateNoChanges("hidden_end_at_eof", input);
    EXPECT_STREQ(StrCat(kTestDomain, "hidden_end_at_eof.html"),
                 rewrite_driver()->base_url().Spec())
        << input;
    EXPECT_TRUE(rewrite_driver()->other_base_problem()) << input;
  }
  SetupWriter();
  output_buffer_.clear();
  html_parse()->StartParse(StrCat(kTestDomain, "element_window.html"));
  html_parse()->ParseText("<p><noscript></p>");
  html_parse()->Flush();
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
  html_parse()->ParseText("<base href=\"//other.example.org/\">");
  html_parse()->FinishParse();
  EXPECT_EQ("<p><noscript></p><base href=\"//other.example.org/\">",
            output_buffer_);
}

// Past the nesting cap and past the pass-through limit the rest of the page
// is passed through as text, which may hold a <base>: the base is not known,
// unless the page's <base> came before.
TEST_F(ScanFilterTest, BaseIsUnknownPastTheNestingCap) {
  GoogleString deep;
  for (int i = 0; i < HtmlLexer::kMaxNestingDepth + 10; ++i) {
    deep += "<div>";
  }
  StrAppend(&deep, "<base href=\"http://other.example.org/\">");
  ValidateNoChanges("nesting_cap", deep);
  EXPECT_TRUE(rewrite_driver()->passing_through());
  EXPECT_STREQ(StrCat(kTestDomain, "nesting_cap.html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, BaseAdoptedBeforeTheNestingCapStays) {
  GoogleString deep;
  for (int i = 0; i < HtmlLexer::kMaxNestingDepth + 10; ++i) {
    deep += "<div>";
  }
  StrAppend(&deep, "<base href=\"http://other.example.org/\">");
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges("nesting_cap_after_base",
                    StrCat("<base href=\"", kNewBase, "\">", deep));
  EXPECT_TRUE(rewrite_driver()->passing_through());
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

TEST_F(ScanFilterTest, BaseIsUnknownPastTheSizeLimit) {
  // The limit falls in the text, whatever the test adds around the page.
  const GoogleString tail =
      StrCat("<p>", GoogleString(60, 'x'),
             "</p><base href=\"http://other.example.org/\"><p>y</p>");
  rewrite_driver()->set_pass_through_after(40);
  ValidateNoChanges("size_limit", tail);
  EXPECT_TRUE(rewrite_driver()->passing_through());
  EXPECT_STREQ(StrCat(kTestDomain, "size_limit.html"),
               rewrite_driver()->base_url().Spec());
  EXPECT_TRUE(rewrite_driver()->other_base_problem());
  rewrite_driver()->set_pass_through_after(kHtmlPageLimitBytes);
}

TEST_F(ScanFilterTest, BaseAdoptedBeforeTheSizeLimitStays) {
  const GoogleString tail =
      StrCat("<p>", GoogleString(60, 'x'),
             "</p><base href=\"http://other.example.org/\"><p>y</p>");
  const char kNewBase[] = "http://example.com/index.html";
  const GoogleString head = StrCat("<base href=\"", kNewBase, "\">");
  rewrite_driver()->set_pass_through_after(head.size() + 40);
  ValidateNoChanges("size_limit_after_base", StrCat(head, tail));
  EXPECT_TRUE(rewrite_driver()->passing_through());
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
  rewrite_driver()->set_pass_through_after(kHtmlPageLimitBytes);
}

// A <base> adopted before a hidden end tag stays the page's base URL.
TEST_F(ScanFilterTest, BaseAdoptedBeforeAHiddenEndTagStays) {
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges(
      "base_before_hidden_end",
      StrCat("<base href=\"", kNewBase,
             "\"><noscript><!--</noscript><textarea>--></noscript>"
             "<base href=\"http://other.example.org/\"></textarea>"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

// A noscript fallback leaves the base as it was.
TEST_F(ScanFilterTest, BaseAfterNoscriptFallbackIsThePageBase) {
  const char kNewBase[] = "http://example.com/index.html";
  ValidateNoChanges("noscript_fallback",
                    StrCat("<noscript><img src=\"a.png\"></noscript>"
                           "<base href=\"",
                           kNewBase, "\">"));
  EXPECT_STREQ(kNewBase, rewrite_driver()->base_url().Spec());
  EXPECT_FALSE(rewrite_driver()->other_base_problem());
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/csp.h"

#include <iostream>
#include <memory>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

// Help gTest printing.

::std::ostream& operator<<(::std::ostream& os,
                           const CspSourceExpression& expr) {
  return os << expr.DebugString();
}

::std::ostream& operator<<(::std::ostream& os,
                           const CspSourceExpression::UrlData& url_data) {
  return os << url_data.DebugString();
}

namespace {

TEST(CspParseSourceTest, Quoted) {
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kSelf),
            CspSourceExpression::Parse("'self' "));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kSelf),
            CspSourceExpression::Parse("   'sElf' "));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kStrictDynamic),
            CspSourceExpression::Parse("  \t 'strict-dynamic' "));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("  \t 'strictly-unknown' "));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnsafeInline),
            CspSourceExpression::Parse("'unsafe-inline'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnsafeEval),
            CspSourceExpression::Parse("'unsafe-eval'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("'unsafe-eviiiiiil'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnsafeHashedAttributes),
            CspSourceExpression::Parse("'unsafe-hashed-attribUtes'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kNonce),
            CspSourceExpression::Parse("'nonce-qwertyu12345'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHash),
            CspSourceExpression::Parse("'sha256-qwertyu12345='"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHash),
            CspSourceExpression::Parse("'sha256-qwertyu12345/=='"));

  // Some base64 errors.
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("'sha256-'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("'sha256-qwertyu12345========'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("'sha256-qwertyu1.2345'"));

  // Not a valid hashing algorithm.
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("'sha1-qwertyu12345'"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("''"));
}

TEST(CspParseSourceTest, NonQuoted) {
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("   "));

  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kSchemeSource,
                          CspSourceExpression::UrlData("https", "", "", "")),
      CspSourceExpression::Parse(" https:"));

  EXPECT_EQ(CspSourceExpression(
                CspSourceExpression::kSchemeSource,
                CspSourceExpression::UrlData("weird-scheme+-1.0", "", "", "")),
            CspSourceExpression::Parse("weird-scheme+-1.0:"));

  EXPECT_EQ(CspSourceExpression(
                CspSourceExpression::kHostSource,
                CspSourceExpression::UrlData("", "*.example.com", "", "")),
            CspSourceExpression::Parse("*.example.com"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("*example.com"));

  // A bare "*." (no host after the wildcard) is invalid.
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("*."));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http://*."));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("*.:80"));

  // w/o a colon this is a hostname, not a scheme.
  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kHostSource,
                          CspSourceExpression::UrlData("", "http", "", "")),
      CspSourceExpression::Parse("http"));

  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kHostSource,
                          CspSourceExpression::UrlData(
                              "http", "www.example.com", "", "/dir", true)),
      CspSourceExpression::Parse("http://www.example.com/dir"));

  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kHostSource,
                          CspSourceExpression::UrlData(
                              "http", "www.example.com", "", "/dir", false)),
      CspSourceExpression::Parse("http://www.example.com/dir/"));

  EXPECT_EQ(CspSourceExpression(
                CspSourceExpression::kHostSource,
                CspSourceExpression::UrlData("http", "www.example.com", "",
                                             "/dir/file.js", true)),
            CspSourceExpression::Parse("http://www.example.com/dir/file.js"));

  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kHostSource,
                          CspSourceExpression::UrlData(
                              "", "www.example.com", "", "/dir/file.js", true)),
      CspSourceExpression::Parse("www.example.com/dir/file.js"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHostSource,
                                CspSourceExpression::UrlData("", "*", "", "")),
            CspSourceExpression::Parse("*"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http:!/example.com"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http://"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http:/"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http:/example.com"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("?example.com/dir/file.js"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http:///dir/file.js"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHostSource,
                                CspSourceExpression::UrlData("https", "*", "*",
                                                             "/foo.js", true)),
            CspSourceExpression::Parse("https://*:*/foo.js"));

  // Test for no port after :. Note that this needs an explicit scheme, since
  // www.example.com: would be a valid scheme-source!
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("http://www.example.com:"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("www.example.com:/foo"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHostSource,
                                CspSourceExpression::UrlData(
                                    "https", "*", "443", "/foo.js", true)),
            CspSourceExpression::Parse("https://*:443/foo.js"));

  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kUnknown),
            CspSourceExpression::Parse("https://*:443?foo.js"));

  // Case normalization.
  EXPECT_EQ(CspSourceExpression(CspSourceExpression::kHostSource,
                                CspSourceExpression::UrlData(
                                    "https", "www.example.com", "", "")),
            CspSourceExpression::Parse(" HttPs://www.EXAMPLE.com"));
}

class CspMatchSourceTest : public ::testing::Test {
 protected:
  void CheckMatch(bool expectation, StringPiece expression, StringPiece origin,
                  StringPiece url) {
    GoogleUrl origin_gurl(origin);
    GoogleUrl url_gurl(url);
    ASSERT_TRUE(origin_gurl.IsAnyValid());
    ASSERT_TRUE(url_gurl.IsAnyValid());

    CspSourceExpression expr(CspSourceExpression::Parse(expression));
    EXPECT_EQ(expectation, expr.Matches(origin_gurl, url_gurl))
        << "Expression:" << expression << " Origin:" << origin
        << " Url:" << url;
  }
};

TEST_F(CspMatchSourceTest, Basic) {
  CheckMatch(false, "'unsafe-inline'", "http://www.example.org",
             "http://www.example.org/foo.js");
  CheckMatch(true, "'self'", "http://www.example.org",
             "http://www.example.org/foo.js");
  CheckMatch(false, "'self'", "http://www.example.org",
             "http://www.example.com/foo.js");
  CheckMatch(true, "*.example.org", "http://www.modpagespeed.com/",
             "http://www.example.org/foo.js");
  CheckMatch(true, "*", "http://www.modpagespeed.com/",
             "http://www.example.org/foo.js");
  CheckMatch(false, "www.example.org/bar.js", "http://www.modpagespeed.com/",
             "http://www.example.org/foo.js");
}

TEST_F(CspMatchSourceTest, Universal) {
  // Any urls on a "network scheme" (http, https, ws, wss) are OK with *
  CheckMatch(true, "*", "gopher://origin", "http://www.example.com");
  CheckMatch(true, "*", "gopher://origin", "https://www.example.com");
  CheckMatch(true, "*", "gopher://origin", "ws://www.example.com");
  CheckMatch(true, "*", "gopher://origin", "wss://www.example.com");

  // ftp: is not a network scheme per spec, so * does not cover it.
  CheckMatch(false, "*", "gopher://origin", "ftp://www.example.com");

  // Note that data: in particular is not intended to be matched by *
  CheckMatch(false, "*", "http://www.example.com", "data:text/plain,stuff");

  // Other schemes have to match origin to be permitted.
  CheckMatch(true, "*", "gopher://origin", "gopher://www.example.com");
  CheckMatch(false, "*", "gopher://origin", "weirder://www.example.com");
}

TEST_F(CspMatchSourceTest, Self) {
  CheckMatch(false, "'self'", "http://www.example.org/a.html",
             "http://www.example.com/b.js");
  CheckMatch(true, "'self'", "http://www.example.com/a.html",
             "http://www.example.com/b.js");
  CheckMatch(true, "'self'", "gopher://www.example.com:123/a.html",
             "gopher://www.example.com:123/b.js");

  // Can upgrade from http to https, but not hop to arbitrary
  // unrelated port.
  CheckMatch(true, "'self'", "http://www.example.com/a.html",
             "https://www.example.com/b.js");
  CheckMatch(false, "'self'", "https://www.example.com/a.html",
             "http://www.example.com/b.js");
  CheckMatch(true, "'self'", "http://www.example.com/a.html",
             "https://www.example.com:443/b.js");
  CheckMatch(false, "'self'", "http://www.example.com/a.html",
             "https://www.example.com:10443/b.js");
  CheckMatch(true, "'self'", "http://www.example.com:10443/a.html",
             "https://www.example.com:10443/b.js");
}

TEST_F(CspMatchSourceTest, Scheme) {
  CheckMatch(true, "alpha:", "gopher://whatever", "alpha://example.com");
  CheckMatch(false, "alpha:", "gopher://whatever", "beta://example.com");

  CheckMatch(true, "data:", "http://www.example.com", "data:text/plain,stuff");
  CheckMatch(false, "http:", "http://www.example.com", "data:text/plain,stuff");

  // Protocol upgrade/switch special rules.
  CheckMatch(true, "http:", "gopher://whatever", "https://example.com");
  CheckMatch(false, "http:", "gopher://whatever", "ftp://example.com");

  CheckMatch(false, "https:", "gopher://whatever", "http://example.com");
  CheckMatch(false, "https:", "gopher://whatever", "ftp://example.com");
}

TEST_F(CspMatchSourceTest, Schemeless) {
  // If there is no scheme in the CSP expression, one from origin matters.
  CheckMatch(true, "www.example.com", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(false, "www.example.com", "http://whatever",
             "http://other.example.com/foo.js");

  // TODO(oschaaf): Fails. Take a closer look at this.
  // Probably related to the upgraded GURL version, but we should
  // make sure.
  // CheckMatch(true, "www.example.com", "gopher://whatever",
  //           "gopher://www.example.com/foo.js");

  CheckMatch(false, "www.example.com", "alpha://whatever",
             "beta://www.example.com/foo.js");

  // Upgrades and some switches are OK, too.
  CheckMatch(true, "www.example.com", "http://whatever",
             "https://www.example.com/foo.js");
  CheckMatch(false, "www.example.com", "https://whatever",
             "ftp://www.example.com/foo.js");
  CheckMatch(false, "www.example.com", "https://whatever",
             "http://www.example.com/foo.js");
}

TEST_F(CspMatchSourceTest, Host) {
  CheckMatch(true, "http://www.example.com", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(true, "http://www.exAmple.com", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(false, "http://www.example.com", "http://whatever",
             "http://static.example.com/foo.js");
  CheckMatch(true, "http://*.exAmple.com", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(false, "http://*.exAmple.com", "http://whatever",
             "http://example.com/foo.js");
  CheckMatch(true, "http://*", "http://whatever", "http://example.com/foo.js");
}

TEST_F(CspMatchSourceTest, Port) {
  CheckMatch(true, "http://www.example.com:123", "http://whatever",
             "http://www.example.com:123/foo.js");
  CheckMatch(true, "http://www.example.com:80", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(false, "http://www.example.com:123", "http://whatever",
             "http://www.example.com:999/foo.js");

  // No port doesn't mean anything goes --- it means only default is OK.
  CheckMatch(false, "www.example.com", "http://whatever",
             "http://www.example.com:999/foo.js");
  CheckMatch(true, "www.example.com", "http://whatever",
             "http://www.example.com:80/foo.js");
  CheckMatch(false, "www.example.com", "http://whatever",
             "http://www.example.com:443/foo.js");
  CheckMatch(true, "www.example.com", "http://whatever",
             "https://www.example.com:443/foo.js");

  // With explicit ports, upgrading to 443 is OK...
  CheckMatch(true, "www.example.com:80", "http://whatever",
             "https://www.example.com:443/foo.js");

  // * really does match anything, though.
  CheckMatch(true, "http://www.example.com:*", "http://whatever",
             "http://www.example.com:123/foo.js");
  CheckMatch(true, "http://www.example.com:*", "http://whatever",
             "http://www.example.com/foo.js");
  CheckMatch(true, "http://www.example.com:*", "http://whatever",
             "http://www.example.com:999/foo.js");
}

TEST_F(CspMatchSourceTest, Path) {
  // Note that the trailing / distinguishes between path and file
  // expressions.
  CheckMatch(true, "www.example.com/css/", "http://whatever",
             "http://www.example.com/css/pretty.css");
  CheckMatch(false, "www.example.com/css", "http://whatever",
             "http://www.example.com/css/pretty.css");
  CheckMatch(true, "www.example.com/a/b/c/", "http://whatever",
             "http://www.example.com/a/b/c/d/e/f/pretty.css");
  CheckMatch(false, "www.example.com/css/pretty.css", "http://whatever",
             "http://www.example.com/css/ugly.css");

  // %-escapes are preserved verbatim (not decoded) per the WHATWG URL Standard:
  // upstream googleurl removed the IE-era unreserved-decode (crbug.com/1509295).
  // Two differently-encoded-but-equivalent paths therefore no longer collapse to
  // a match. This is fail-closed for mod_pagespeed: a CSP-path non-match only
  // causes it to decline rewriting the resource, never to over-authorize.
  CheckMatch(false, "www.example.com/%63ss/", "http://whatever",
             "http://www.example.com/c%73s/pretty.css");

  // Paths are case sensitive.
  CheckMatch(false, "www.example.com/CSS/", "http://whatever",
             "http://www.example.com/css/pretty.css");

  // Making sure we always get consistent canonicalization rules.
  // notably here %2f is / --- which GURL knows not to unescape, but simpler
  // GoogleUrl::UnescapeIgnorePlus wouldn't.
  CheckMatch(true, "www.example.com/cs%2f/", "http://whatever",
             "http://www.example.com/cs%2f/pretty.css");

  // The query string is not part of the path for matching purposes.
  CheckMatch(true, "example.com/js/app.js", "http://example.com/",
             "http://example.com/js/app.js?v=2");
  CheckMatch(false, "example.com/js/app.js", "http://example.com/",
             "http://example.com/js/other.js?v=2");
  // ...even when the query contains a '/'.
  CheckMatch(true, "example.com/js/", "http://example.com/",
             "http://example.com/js/app.js?a=b/c");
  CheckMatch(false, "example.com/js/app.js", "http://example.com/",
             "http://example.com/js/app.js/extra?v=2");
}

TEST_F(CspMatchSourceTest, CaseSensitivity) {
  // Scheme is case-insensitive, so is host.
  CheckMatch(true, "HTTP:", "gopher://whatever", "http://www.example.com");
  CheckMatch(true, "http:", "gopher://whatever", "HTTP://www.example.com");
  CheckMatch(true, "HTTP://WWW.EXAMPLE.COM", "gopher://whatever",
             "http://www.example.com");
  CheckMatch(true, "http://www.example.com", "gopher://whatever",
             "HTTP://WWW.EXAMPLE.COM");

  // Paths are case-sensitive, though.
  CheckMatch(false, "http://www.example.com/a.js", "gopher://whatever",
             "http://www.example.com/A.JS");

  // Make sure the logic about default ports works correctly with
  // weird case, too.
  CheckMatch(true, "'self'", "http://www.example.com",
             "HTTP://www.example.com:80/something");
}

TEST(CspParseSourceListTest, None) {
  // Special keyword "none", semantically equivalent to an empty
  // expressions list.
  std::unique_ptr<CspSourceList> n1(CspSourceList::Parse(" 'None'  "));
  std::unique_ptr<CspSourceList> n2(CspSourceList::Parse("'none'"));
  ASSERT_TRUE(n1 != nullptr);
  ASSERT_TRUE(n2 != nullptr);
  EXPECT_TRUE(n1->expressions().empty());
  EXPECT_TRUE(n2->expressions().empty());
}

TEST(CspParseSourceListTest, Empty) {
  std::unique_ptr<CspSourceList> empty_list(CspSourceList::Parse(""));
  ASSERT_TRUE(empty_list != nullptr);
  EXPECT_TRUE(empty_list->expressions().empty());
}

TEST(CspParseSourceListTest, Flags) {
  {
    std::unique_ptr<CspSourceList> s1(CspSourceList::Parse("'unsafe-eval'"));
    EXPECT_FALSE(s1->saw_unsafe_inline());
    EXPECT_TRUE(s1->saw_unsafe_eval());
    EXPECT_FALSE(s1->saw_strict_dynamic());
    EXPECT_FALSE(s1->saw_unsafe_hashed_attributes());
    EXPECT_FALSE(s1->saw_hash_or_nonce());
  }

  {
    std::unique_ptr<CspSourceList> s2(CspSourceList::Parse("'unsafe-inline'"));
    EXPECT_TRUE(s2->saw_unsafe_inline());
    EXPECT_FALSE(s2->saw_unsafe_eval());
    EXPECT_FALSE(s2->saw_strict_dynamic());
    EXPECT_FALSE(s2->saw_unsafe_hashed_attributes());
    EXPECT_FALSE(s2->saw_hash_or_nonce());
  }

  {
    std::unique_ptr<CspSourceList> s3(
        CspSourceList::Parse("'unsafe-hashed-attributes'"));
    EXPECT_FALSE(s3->saw_unsafe_inline());
    EXPECT_FALSE(s3->saw_unsafe_eval());
    EXPECT_FALSE(s3->saw_strict_dynamic());
    EXPECT_TRUE(s3->saw_unsafe_hashed_attributes());
    EXPECT_FALSE(s3->saw_hash_or_nonce());
  }

  {
    std::unique_ptr<CspSourceList> s4(CspSourceList::Parse("'strict-dynamic'"));
    EXPECT_FALSE(s4->saw_unsafe_inline());
    EXPECT_FALSE(s4->saw_unsafe_eval());
    EXPECT_TRUE(s4->saw_strict_dynamic());
    EXPECT_FALSE(s4->saw_unsafe_hashed_attributes());
    EXPECT_FALSE(s4->saw_hash_or_nonce());
  }

  {
    std::unique_ptr<CspSourceList> s5(CspSourceList::Parse("'sha256-01234'"));
    EXPECT_FALSE(s5->saw_unsafe_inline());
    EXPECT_FALSE(s5->saw_unsafe_eval());
    EXPECT_FALSE(s5->saw_strict_dynamic());
    EXPECT_FALSE(s5->saw_unsafe_hashed_attributes());
    EXPECT_TRUE(s5->saw_hash_or_nonce());
  }
}

TEST(CspParseTest, Empty) {
  std::unique_ptr<CspPolicy> policy(CspPolicy::Parse("   "));
  EXPECT_EQ(policy, nullptr);
}

TEST(CspParseTest, Basic) {
  std::unique_ptr<CspPolicy> policy(CspPolicy::Parse(
      "default-src *; script-src https: 'unsafe-inline' 'unsafe-eval'"));
  ASSERT_TRUE(policy != nullptr);
  ASSERT_TRUE(policy->SourceListFor(CspDirective::kDefaultSrc) != nullptr);
  const CspSourceList* default_list =
      policy->SourceListFor(CspDirective::kDefaultSrc);
  const std::vector<CspSourceExpression>& default_src =
      default_list->expressions();
  ASSERT_EQ(1, default_src.size());
  EXPECT_EQ(CspSourceExpression::kHostSource, default_src[0].kind());
  EXPECT_EQ(CspSourceExpression::UrlData("", "*", "", ""),
            default_src[0].url_data());
  EXPECT_FALSE(default_list->saw_unsafe_inline());
  EXPECT_FALSE(default_list->saw_unsafe_eval());
  EXPECT_FALSE(default_list->saw_strict_dynamic());
  EXPECT_FALSE(default_list->saw_unsafe_hashed_attributes());
  EXPECT_FALSE(default_list->saw_hash_or_nonce());

  ASSERT_TRUE(policy->SourceListFor(CspDirective::kScriptSrc) != nullptr);
  const CspSourceList* source_list =
      policy->SourceListFor(CspDirective::kScriptSrc);
  const std::vector<CspSourceExpression>& script_src =
      source_list->expressions();
  ASSERT_EQ(1, script_src.size());
  EXPECT_EQ(
      CspSourceExpression(CspSourceExpression::kSchemeSource,
                          CspSourceExpression::UrlData("https", "", "", "")),
      script_src[0]);
  EXPECT_TRUE(source_list->saw_unsafe_inline());
  EXPECT_TRUE(source_list->saw_unsafe_eval());
  EXPECT_FALSE(source_list->saw_strict_dynamic());
  EXPECT_FALSE(source_list->saw_unsafe_hashed_attributes());
  EXPECT_FALSE(source_list->saw_hash_or_nonce());
}

TEST(CspParseTest, TabSeparated) {
  // The grammar permits SP or HTAB between directive name and value; a
  // tab-separated directive must not be dropped.
  std::unique_ptr<CspPolicy> policy(
      CspPolicy::Parse("script-src\t'none';\timg-src\t*"));
  ASSERT_TRUE(policy != nullptr);
  const CspSourceList* script_src =
      policy->SourceListFor(CspDirective::kScriptSrc);
  ASSERT_TRUE(script_src != nullptr);
  EXPECT_TRUE(script_src->expressions().empty());
  const CspSourceList* img_src = policy->SourceListFor(CspDirective::kImgSrc);
  ASSERT_TRUE(img_src != nullptr);
  EXPECT_EQ(1, img_src->expressions().size());
  EXPECT_FALSE(policy->CanLoadUrl(CspDirective::kScriptSrc,
                                  GoogleUrl("http://www.example.com/"),
                                  GoogleUrl("http://www.example.com/a.js")));
}

TEST(CspParseTest, LineBreakSeparated) {
  // Directives and sources separated or surrounded by any ASCII whitespace,
  // line breaks included, are all read.
  std::unique_ptr<CspPolicy> policy(
      CspPolicy::Parse("\n  default-src 'none';\r\n  script-src\n    'self'\n"
                       "    'unsafe-inline';\f  img-src\rhttps:\n"));
  ASSERT_TRUE(policy != nullptr);
  const CspSourceList* default_src =
      policy->SourceListFor(CspDirective::kDefaultSrc);
  ASSERT_TRUE(default_src != nullptr);
  EXPECT_TRUE(default_src->expressions().empty());
  const CspSourceList* script_src =
      policy->SourceListFor(CspDirective::kScriptSrc);
  ASSERT_TRUE(script_src != nullptr);
  ASSERT_EQ(1, script_src->expressions().size());
  EXPECT_EQ(CspSourceExpression::kSelf, script_src->expressions()[0].kind());
  EXPECT_TRUE(script_src->saw_unsafe_inline());
  const CspSourceList* img_src = policy->SourceListFor(CspDirective::kImgSrc);
  ASSERT_TRUE(img_src != nullptr);
  ASSERT_EQ(1, img_src->expressions().size());
  EXPECT_EQ(CspSourceExpression::kSchemeSource,
            img_src->expressions()[0].kind());
  EXPECT_FALSE(policy->PermitsInlineStyle());
}

TEST(CspParseTest, Repeated) {
  // Repeating within same policy doesn't do anything.
  std::unique_ptr<CspPolicy> policy(CspPolicy::Parse(
      "script-src 'unsafe-inline' 'unsafe-eval'; script-src 'strict-dynamic'"));
  ASSERT_TRUE(policy != nullptr);
  const CspSourceList* source_list =
      policy->SourceListFor(CspDirective::kScriptSrc);
  ASSERT_TRUE(source_list != nullptr);
  const std::vector<CspSourceExpression>& script_src =
      source_list->expressions();
  ASSERT_EQ(0, script_src.size());
  EXPECT_TRUE(source_list->saw_unsafe_inline());
  EXPECT_TRUE(source_list->saw_unsafe_eval());
  EXPECT_FALSE(source_list->saw_strict_dynamic());
  EXPECT_FALSE(source_list->saw_unsafe_hashed_attributes());
  EXPECT_FALSE(source_list->saw_hash_or_nonce());
}

TEST(CspPolicyTest, ParseEmpty) {
  std::unique_ptr<CspPolicy> p1(CspPolicy::Parse("img-src"));
  ASSERT_TRUE(p1 != nullptr);
  ASSERT_TRUE(p1->SourceListFor(CspDirective::kImgSrc) != nullptr);
  EXPECT_TRUE(p1->SourceListFor(CspDirective::kScriptSrc) == nullptr);
  EXPECT_TRUE(p1->SourceListFor(CspDirective::kImgSrc)->expressions().empty());

  std::unique_ptr<CspPolicy> p2(CspPolicy::Parse("img-src  ;"));
  ASSERT_TRUE(p2 != nullptr);
  ASSERT_TRUE(p2->SourceListFor(CspDirective::kImgSrc) != nullptr);
  EXPECT_TRUE(p2->SourceListFor(CspDirective::kScriptSrc) == nullptr);
  EXPECT_TRUE(p2->SourceListFor(CspDirective::kImgSrc)->expressions().empty());
}

TEST(CspPolicyTest, Eval) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    ASSERT_TRUE(p != nullptr);
    // No default-src or script-src specified.
    EXPECT_TRUE(p->PermitsEval());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsEval());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src *; script-src 'unsafe-eval'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsEval());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src 'unsafe-eval'; script-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsEval());
  }
}

TEST(CspPolicyTest, InlineScript) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    // With no script-src, inline script falls back to default-src;
    // default-src * without 'unsafe-inline' does not permit inline
    // script.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src 'self'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src 'unsafe-inline'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    // An explicit script-src takes precedence over default-src.
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("script-src 'unsafe-inline'; default-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("script-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("script-src 'unsafe-inline'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("script-src 'unsafe-inline' 'sha256-123467ab'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("script-src 'unsafe-inline' 'strict-dynamic'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    // TODO(morlovich): This behavior seems to follow from the spec, but doesn't
    // make much sense, verify and file spec feedback?
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("script-src 'unsafe-inline' 'strict-dynamic' "
                         "'unsafe-hashed-attributes'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }
}

TEST(CspPolicyTest, CanModifyInlineBlocks) {
  struct Case {
    const char* policy;
    bool script;
    bool style;
  };
  const Case kCases[] = {
      {"img-src *", true, true},
      {"script-src 'nonce-abc123' 'self'; style-src 'nonce-abc123'", true,
       true},
      {"script-src 'unsafe-inline'; style-src 'unsafe-inline'", true, true},
      {"default-src 'unsafe-inline'", true, true},
      {"script-src 'sha256-abc123' 'nonce-abc123'; "
       "style-src 'sha256-abc123' 'unsafe-inline'",
       false, false},
      {"script-src 'self'; style-src 'self'", false, false},
      {"default-src 'none'", false, false},
      {"script-src 'unsafe-inline' 'strict-dynamic'", false, true},
  };
  for (const Case& c : kCases) {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(c.policy));
    ASSERT_TRUE(p != nullptr) << c.policy;
    EXPECT_EQ(c.script, p->CanModifyInlineScript()) << c.policy;
    EXPECT_EQ(c.style, p->CanModifyInlineStyle()) << c.policy;
  }

  std::unique_ptr<CspSourceList> n(CspSourceList::Parse("'nonce-abc123'"));
  EXPECT_TRUE(n->saw_nonce());
  EXPECT_FALSE(n->saw_hash());
  std::unique_ptr<CspSourceList> h(CspSourceList::Parse("'sha256-abc123'"));
  EXPECT_TRUE(h->saw_hash());
  EXPECT_FALSE(h->saw_nonce());
}

TEST(CspPolicyTest, InlineStyle) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineStyle());
    EXPECT_TRUE(p->PermitsInlineStyleAttribute());
  }

  {
    // With no style-src, inline style falls back to default-src.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src 'self'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src 'unsafe-inline'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineStyle());
    EXPECT_TRUE(p->PermitsInlineStyleAttribute());
  }

  {
    // An explicit style-src takes precedence over default-src.
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("style-src 'unsafe-inline'; default-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineStyle());
    EXPECT_TRUE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("style-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("style-src 'unsafe-inline'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineStyle());
    EXPECT_TRUE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("style-src 'unsafe-inline' 'sha256-123467ab'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("style-src 'unsafe-inline' 'strict-dynamic'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("style-src 'unsafe-inline' 'strict-dynamic' "
                         "'unsafe-hashed-attributes'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }
}

TEST(CspPolicyTest, ScriptSrcElemAttr) {
  {
    // script-src-elem governs inline <script>, overriding script-src...
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "script-src-elem 'unsafe-inline'; script-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    // ...but not inline event handlers, which use script-src-attr ->
    // script-src.
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "script-src-elem 'none'; script-src 'unsafe-inline'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    // script-src-attr governs event handlers, overriding script-src.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "script-src-attr 'unsafe-inline'; script-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineScript());
    EXPECT_TRUE(p->PermitsInlineScriptAttribute());
  }

  {
    // -elem overrides default-src too when script-src is absent.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "script-src-elem 'unsafe-inline'; default-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineScript());
    EXPECT_FALSE(p->PermitsInlineScriptAttribute());
  }

  {
    // External script loads consult script-src-elem first.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "script-src-elem www.example.com; script-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kScriptSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.com/foo.js")));
    EXPECT_FALSE(p->CanLoadUrl(CspDirective::kScriptSrc,
                               GoogleUrl("http://www.example.com/"),
                               GoogleUrl("http://www.example.org/foo.js")));
  }

  {
    // With -elem and script-src absent, external script loads still
    // fall back to default-src.
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src www.example.com"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kScriptSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.com/foo.js")));
    EXPECT_FALSE(p->CanLoadUrl(CspDirective::kScriptSrc,
                               GoogleUrl("http://www.example.com/"),
                               GoogleUrl("http://www.example.org/foo.js")));
  }
}

TEST(CspPolicyTest, StyleSrcElemAttr) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "style-src-elem 'unsafe-inline'; style-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsInlineStyle());
    EXPECT_FALSE(p->PermitsInlineStyleAttribute());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "style-src-attr 'unsafe-inline'; style-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsInlineStyle());
    EXPECT_TRUE(p->PermitsInlineStyleAttribute());
  }

  {
    // External stylesheet loads consult style-src-elem first.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse(
        "style-src-elem www.example.com; style-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kStyleSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.com/a.css")));
    EXPECT_FALSE(p->CanLoadUrl(CspDirective::kStyleSrc,
                               GoogleUrl("http://www.example.com/"),
                               GoogleUrl("http://www.example.org/a.css")));
  }
}

TEST(CspPolicyTest, PermitsDataImage) {
  {
    // No img-src or default-src --- no relevant policy.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("script-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsDataImage());
  }

  {
    // Host sources and * do not match data: URLs.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsDataImage());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src 'self'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsDataImage());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src 'self' data:"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsDataImage());
  }

  {
    // Falls back to default-src when img-src is absent.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src 'self'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_FALSE(p->PermitsDataImage());
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src data:"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsDataImage());
  }

  {
    // img-src takes precedence over default-src.
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("img-src data:; default-src 'none'"));
    ASSERT_TRUE(p != nullptr);
    EXPECT_TRUE(p->PermitsDataImage());
  }
}

TEST(CspContextTest, PermitsDataImage) {
  {
    // Base case: no policies at all.
    CspContext ctx;
    EXPECT_TRUE(ctx.PermitsDataImage());
  }

  {
    // All policies must permit.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src data:"));
    ctx.AddPolicy(CspPolicy::Parse("img-src 'self'"));
    EXPECT_FALSE(ctx.PermitsDataImage());
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src data:"));
    ctx.AddPolicy(CspPolicy::Parse("default-src data: 'self'"));
    EXPECT_TRUE(ctx.PermitsDataImage());
  }
}

TEST(CspPolicyTest, CanLoadUrl) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kImgSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.org/foo.png")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src 'self'"));
    EXPECT_FALSE(p->CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com/"),
                               GoogleUrl("http://www.example.org/foo.png")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src *"));
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kImgSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.org/foo.png")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("child-src *"));
    EXPECT_TRUE(p->CanLoadUrl(CspDirective::kImgSrc,
                              GoogleUrl("http://www.example.com/"),
                              GoogleUrl("http://www.example.org/foo.png")));
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("default-src *; img-src 'self'"));
    EXPECT_FALSE(p->CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com/"),
                               GoogleUrl("http://www.example.org/foo.png")));
  }
}

TEST(CspParseTest, BaseUri) {
  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://example.org")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri *"));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://example.org")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri 'self'"));
    EXPECT_FALSE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                    GoogleUrl("https://example.org")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri 'self'"));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://example.com")));
  }

  {
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri *.example.com"));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://sub.example.com")));
    EXPECT_FALSE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                    GoogleUrl("https://sub.example.org")));
  }

  {
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("base-uri *.example.com *.example.org"));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://sub.example.com")));
    EXPECT_TRUE(p->IsBasePermitted(GoogleUrl("http://example.com"),
                                   GoogleUrl("https://sub.example.org")));
  }
}

TEST(CspParseTest, BaseUriDisablesAllBases) {
  {
    // No CSP directive at all: no restriction on <base>, so not neutralized.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("img-src *"));
    EXPECT_FALSE(p->BaseUriDisablesAllBases());
  }

  {
    // base-uri present but with no directive of its own: still not neutralized.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("default-src 'none'"));
    EXPECT_FALSE(p->BaseUriDisablesAllBases());
  }

  {
    // The provably-safe case: base-uri 'none' matches nothing, so the browser
    // ignores every <base>.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri 'none'"));
    EXPECT_TRUE(p->BaseUriDisablesAllBases());
  }

  {
    // An empty base-uri source list is equivalent to 'none'.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri"));
    EXPECT_TRUE(p->BaseUriDisablesAllBases());
  }

  {
    // base-uri 'self' still permits a same-origin <base> (which can change the
    // path and thus resolution), so it does NOT neutralize.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri 'self'"));
    EXPECT_FALSE(p->BaseUriDisablesAllBases());
  }

  {
    // A host/scheme source list is likewise not neutralizing.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri https:"));
    EXPECT_FALSE(p->BaseUriDisablesAllBases());
  }

  {
    // The catch-all wildcard permits any <base>: not neutralizing.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri *"));
    EXPECT_FALSE(p->BaseUriDisablesAllBases());
  }

  {
    // Keyword-only lists contribute no URL-matchable expression. A nonce
    // never matches a URL, so a nonce-only base-uri blocks every <base>,
    // just like 'none' --- per the spec's URL matching algorithm and
    // observed browser behavior.
    std::unique_ptr<CspPolicy> p(
        CspPolicy::Parse("base-uri 'nonce-b64Value='"));
    EXPECT_TRUE(p->BaseUriDisablesAllBases());
  }

  {
    // Same for 'unsafe-inline': not URL-matchable, so on base-uri it leaves
    // the list matching nothing and every <base> is ignored.
    std::unique_ptr<CspPolicy> p(CspPolicy::Parse("base-uri 'unsafe-inline'"));
    EXPECT_TRUE(p->BaseUriDisablesAllBases());
  }
}

TEST(CspContext, BaseNeutralized) {
  {
    // Base case: no policies, nothing neutralized.
    CspContext ctx;
    EXPECT_FALSE(ctx.IsBaseNeutralizedByCsp());
  }

  {
    // A single base-uri 'none' policy neutralizes all bases.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri 'none'"));
    EXPECT_TRUE(ctx.IsBaseNeutralizedByCsp());
  }

  {
    // A non-empty base-uri does not neutralize.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri 'self'"));
    EXPECT_FALSE(ctx.IsBaseNeutralizedByCsp());
  }

  {
    // CSP is a conjunction: if any enforced policy blocks all bases, the
    // browser ignores <base> regardless of what the others permit.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri 'self'"));
    ctx.AddPolicy(CspPolicy::Parse("base-uri 'none'"));
    EXPECT_TRUE(ctx.IsBaseNeutralizedByCsp());
  }

  {
    // Multiple non-neutralizing base-uri policies: still not neutralized.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri https:"));
    ctx.AddPolicy(CspPolicy::Parse("base-uri *.example.com"));
    EXPECT_FALSE(ctx.IsBaseNeutralizedByCsp());
  }
}

TEST(CspContextText, BitField) {
  {
    // Base case.
    CspContext ctx;
    EXPECT_TRUE(ctx.PermitsEval());
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("script-src 'unsafe-eval'"));
    ctx.AddPolicy(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(ctx.PermitsEval());
  }

  {
    // default-src is relevant here.
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("script-src 'unsafe-eval'"));
    ctx.AddPolicy(CspPolicy::Parse("default-src *"));
    EXPECT_FALSE(ctx.PermitsEval());
  }
}

TEST(CspContext, CanLoadUrl) {
  {
    // Base case.
    CspContext ctx;
    EXPECT_TRUE(ctx.CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com"),
                               GoogleUrl("https://www.example.org/foo.png")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("script-src 'unsafe-eval'"));
    ctx.AddPolicy(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(ctx.CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com"),
                               GoogleUrl("https://www.example.org/foo.png")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("default-src https:"));
    ctx.AddPolicy(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(ctx.CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com"),
                               GoogleUrl("https://www.example.org/foo.png")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src https:"));
    ctx.AddPolicy(CspPolicy::Parse("img-src *"));
    EXPECT_TRUE(ctx.CanLoadUrl(CspDirective::kImgSrc,
                               GoogleUrl("http://www.example.com"),
                               GoogleUrl("https://www.example.org/foo.png")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src 'self'"));
    ctx.AddPolicy(CspPolicy::Parse("img-src *"));
    EXPECT_FALSE(ctx.CanLoadUrl(CspDirective::kImgSrc,
                                GoogleUrl("http://www.example.com"),
                                GoogleUrl("https://www.example.org/foo.png")));
  }

  {
    // Only irrelevant policy
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src https:"));
    EXPECT_TRUE(ctx.CanLoadUrl(CspDirective::kScriptSrc,
                               GoogleUrl("http://www.example.com"),
                               GoogleUrl("http://www.example.org/foo.js")));
  }

  {
    // Empty relevant policy
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("script-src"));
    EXPECT_FALSE(ctx.CanLoadUrl(CspDirective::kScriptSrc,
                                GoogleUrl("http://www.example.com"),
                                GoogleUrl("http://www.example.org/foo.js")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("img-src https:; default-src https:"));
    EXPECT_FALSE(ctx.CanLoadUrl(CspDirective::kScriptSrc,
                                GoogleUrl("http://www.example.com"),
                                GoogleUrl("http://www.example.org/foo.png")));
  }
}

// What a script of our own needs under the given policies: "" when it runs as
// it is, the nonce to add, or why it can't run.
GoogleString OwnScriptNeeds(const StringVector& policies) {
  CspContext ctx;
  for (const GoogleString& policy : policies) {
    ctx.AddPolicy(CspPolicy::Parse(policy));
  }
  GoogleString csp_nonce = "left from before";
  const CspContext::OwnInlineScript result =
      ctx.PermitsOwnInlineScript(&csp_nonce);
  if (result != CspContext::OwnInlineScript::kPermittedWithNonce) {
    EXPECT_EQ("", csp_nonce);
  }
  switch (result) {
    case CspContext::OwnInlineScript::kPermitted:
      EXPECT_TRUE(ctx.PermitsInlineScript());
      return "";
    case CspContext::OwnInlineScript::kPermittedWithNonce:
      EXPECT_FALSE(ctx.PermitsInlineScript());
      return csp_nonce;
    case CspContext::OwnInlineScript::kNoNonce:
      return "(no nonce)";
    case CspContext::OwnInlineScript::kNoNonceForAllPolicies:
      return "(no common nonce)";
  }
  return "(unexpected)";
}

TEST(CspContext, OwnInlineScriptOnePolicy) {
  EXPECT_EQ("", OwnScriptNeeds({}));
  EXPECT_EQ("", OwnScriptNeeds({"img-src 'none'"}));
  EXPECT_EQ("", OwnScriptNeeds({"script-src 'unsafe-inline'"}));
  EXPECT_EQ("aB+/-_9==", OwnScriptNeeds({"script-src 'nonce-aB+/-_9=='"}));
  EXPECT_EQ("aB", OwnScriptNeeds({"script-src 'NONCE-aB'"}));
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'nonce-a' 'nonce-b'"}));
  // Browsers ignore 'unsafe-inline' next to a nonce or a hash.
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'unsafe-inline' 'nonce-a'"}));
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'nonce-a' 'sha256-abc='"}));
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'nonce-a' 'strict-dynamic'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'self'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'none'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'sha256-abc='"}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"script-src 'unsafe-inline' 'strict-dynamic'"}));
  // Not a nonce by the grammar.
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'nonce-'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'nonce-a\"b'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src 'nonce-a>b'"}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({"script-src nonce-a"}));
}

TEST(CspContext, OwnInlineScriptDirectives) {
  EXPECT_EQ("a", OwnScriptNeeds({"default-src 'nonce-a'"}));
  EXPECT_EQ("a", OwnScriptNeeds({"default-src 'none'; script-src 'nonce-a'"}));
  EXPECT_EQ("a", OwnScriptNeeds(
                     {"script-src 'nonce-b'; script-src-elem 'nonce-a'"}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"script-src 'nonce-b'; script-src-elem 'self'"}));
  // Neither of these is about <script> elements.
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"script-src 'self'; script-src-attr 'nonce-a'"}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"script-src 'self'; style-src 'nonce-a'"}));
  // The first of a repeated directive counts.
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'nonce-a'; script-src 'none'"}));
}

TEST(CspContext, OwnInlineScriptSeveralPolicies) {
  EXPECT_EQ("a", OwnScriptNeeds({"script-src 'nonce-a'", "img-src 'none'"}));
  EXPECT_EQ("a",
            OwnScriptNeeds({"script-src 'unsafe-inline'", "script-src "
                                                          "'nonce-a'"}));
  EXPECT_EQ("b", OwnScriptNeeds({"script-src 'nonce-a' 'nonce-b'",
                                 "script-src 'nonce-b' 'nonce-c'"}));
  EXPECT_EQ("(no common nonce)",
            OwnScriptNeeds({"script-src 'nonce-a'", "script-src 'nonce-b'"}));
  // Compared byte for byte.
  EXPECT_EQ("(no common nonce)",
            OwnScriptNeeds({"script-src 'nonce-a'", "script-src 'nonce-A'"}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"script-src 'nonce-a'", "script-src 'self'"}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({"default-src 'none'", "script-src 'nonce-a'"}));
}

TEST(CspContext, OwnInlineScriptNonceLimits) {
  GoogleString policy = "script-src";
  for (size_t i = 0; i < CspSourceList::kMaxNonces; ++i) {
    StrAppend(&policy, " 'nonce-n", IntegerToString(i), "'");
  }
  EXPECT_EQ("n0", OwnScriptNeeds({policy}));
  // Repeating one does not count.
  EXPECT_EQ("n0", OwnScriptNeeds({StrCat(policy, " 'nonce-n0'")}));
  // One too many: none of them is used, whatever follows.
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({StrCat(policy, " 'nonce-x'")}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({StrCat(policy, " 'nonce-x' 'nonce-n0'")}));

  const GoogleString longest(CspSourceList::kMaxNonceBytes, 'x');
  EXPECT_EQ(longest,
            OwnScriptNeeds({StrCat("script-src 'nonce-", longest, "'")}));
  EXPECT_EQ("(no nonce)",
            OwnScriptNeeds({StrCat("script-src 'nonce-", longest, "x'")}));
  EXPECT_EQ("(no nonce)", OwnScriptNeeds({StrCat("script-src 'nonce-a' 'nonce-",
                                                 longest, "x'")}));
}

TEST(CspContext, ConnectSrc) {
  const GoogleUrl page("https://www.example.com/a/");
  const GoogleUrl same("https://www.example.com/beacon");
  const GoogleUrl other("https://other.example.net/beacon");
  auto allows = [&page](StringPiece policy, const GoogleUrl& url) {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse(policy));
    return ctx.CanLoadUrl(CspDirective::kConnectSrc, page, url);
  };
  EXPECT_TRUE(allows("script-src 'none'", other));
  EXPECT_TRUE(allows("connect-src 'self'", same));
  EXPECT_FALSE(allows("connect-src 'self'", other));
  EXPECT_TRUE(allows("connect-src *.example.net", other));
  EXPECT_FALSE(allows("default-src 'none'", same));
  EXPECT_TRUE(allows("default-src 'none'; connect-src 'self'", same));
  EXPECT_FALSE(allows("default-src 'self'; connect-src 'none'", same));
}

TEST(CspContext, BaseUri) {
  {
    // Base case.
    CspContext ctx;
    EXPECT_TRUE(ctx.IsBasePermitted(GoogleUrl("http://example.com"),
                                    GoogleUrl("https://sub.example.com")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri https:"));
    ctx.AddPolicy(CspPolicy::Parse("base-uri *.example.com"));
    EXPECT_TRUE(ctx.IsBasePermitted(GoogleUrl("http://example.com"),
                                    GoogleUrl("https://sub.example.com")));
  }

  {
    CspContext ctx;
    ctx.AddPolicy(CspPolicy::Parse("base-uri https:"));
    ctx.AddPolicy(CspPolicy::Parse("base-uri *.example.com"));
    EXPECT_FALSE(ctx.IsBasePermitted(GoogleUrl("http://example.com"),
                                     GoogleUrl("https://sub.example.org")));
  }
}

TEST(CspContext, NumSourceExpressions) {
  CspContext ctx;
  EXPECT_EQ(0, ctx.NumSourceExpressions());

  // Keywords, nonces and hashes are flags, not expressions to match against.
  ctx.AddPolicy(CspPolicy::Parse("script-src 'unsafe-inline' 'nonce-qwertyu'"));
  EXPECT_EQ(0, ctx.NumSourceExpressions());

  // Nor are the directives that no URL is matched against.
  ctx.AddPolicy(CspPolicy::Parse(
      "frame-src *; child-src https:; script-src-attr b.example.com; "
      "style-src-attr b.example.com"));
  EXPECT_EQ(0, ctx.NumSourceExpressions());

  // Repeats count; frame-ancestors isn't parsed.
  std::unique_ptr<CspPolicy> policy(CspPolicy::Parse(
      "img-src 'self' https: a.example.com a.example.com; default-src 'none'; "
      "base-uri *; frame-ancestors b.example.com"));
  EXPECT_EQ(5, policy->NumSourceExpressions());
  ctx.AddPolicy(std::move(policy));
  ctx.AddPolicy(CspPolicy::Parse("style-src *.example.com"));
  EXPECT_EQ(6, ctx.NumSourceExpressions());

  // A copy shares the policies and counts the same.
  CspContext copy(ctx);
  copy.AddPolicy(CspPolicy::Parse("img-src data:"));
  EXPECT_EQ(7, copy.NumSourceExpressions());
  EXPECT_EQ(6, ctx.NumSourceExpressions());

  // CanLoadUrl() is asked about the requests of scripts too.
  copy.AddPolicy(CspPolicy::Parse("connect-src 'self' a.example.com"));
  EXPECT_EQ(9, copy.NumSourceExpressions());

  ctx.Clear();
  EXPECT_EQ(0, ctx.NumSourceExpressions());
}

}  // namespace

}  // namespace net_instaweb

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

// Unit-test the string-splitter.

#include "pagespeed/kernel/http/google_url.h"

#include <iterator>
#include <memory>

#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#include "pagespeed/kernel/util/simple_random.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace {

const char kUrl[] = "http://a.com/b/c/d.ext?f=g/h";
const char kUrlWithPort[] = "http://a.com:8080/b/c/d.ext?f=g/h";
const char kBadQueryString[] =
    "\a\b\t\n\v\f\r !\"$%&'()*+,-./0123456789:;<=>?@ABCDEFGHIJKLM"
    "NOPQRSTUVWXYZ[\\]^_`abcdefghijklmnopqrstuvwxyz{|}~\177#extra#more";

}  // namespace

namespace net_instaweb {

// Every test runs once per URL parser (google_url_backend.h).  Where the
// two parsers are known to differ (the URL library notes list the classes),
// a test states each parser's answer; everywhere else they must agree.
class GoogleUrlTest : public testing::TestWithParam<const UrlBackendOps*> {
 protected:
  GoogleUrlTest()
      : backend_(GetParam()), gurl_(kUrl), gurl_with_port_(kUrlWithPort) {}

  bool IsAda() const { return GetParam() == &kAdaUrlBackend; }

  void TestCopyAndAddQueryParam(const char* before, const char* key,
                                const char* value, const char* after) {
    GoogleUrl before_url(before);
    StringPiece before_url_original(before_url.UncheckedSpec());
    std::unique_ptr<GoogleUrl> after_url(
        before_url.CopyAndAddQueryParam(key, value));
    EXPECT_STREQ(after, after_url->UncheckedSpec());
    EXPECT_TRUE(after_url->IsWebValid());
    EXPECT_STREQ(before_url_original, before_url.UncheckedSpec());
  }

  void TestAllExceptQueryCase(const char* before, const char* after) {
    GoogleUrl before_url(before);
    EXPECT_STREQ(after, before_url.AllExceptQuery());
  }

  void TestAllAfterQueryCase(const char* before, const char* after) {
    GoogleUrl before_url(before);
    EXPECT_STREQ(after, before_url.AllAfterQuery());
  }

  // RunMostMethods and RunAllMethods parse a url and run methods to make
  // sure they don't crash.

  // None of these methods should CHECK-crash if a bad URL is passed in.
  // They will LOG(DFATAL)-crash in debug mode, though, so you should use
  // EXPECT_DFATAL(RunMostMethods("..."), "");
  void RunMostMethods(StringPiece url_string) {
    GoogleUrl url(url_string);
    url.AllExceptQuery();
    url.AllAfterQuery();
    url.AllExceptLeaf();
    url.LeafWithQuery();
    url.LeafSansQuery();
    url.PathAndLeaf();
    url.PathSansLeaf();
    url.PathSansQuery();
    url.ExtractFileName();
    url.Host();
    url.HostAndPort();
    url.Origin();
    url.Query();
    url.Scheme();
    url.UncheckedSpec();
    url.IntPort();
    url.EffectiveIntPort();
  }

  // Runs all methods, even ones that will CHECK-crash on invalid URLs.
  void RunAllMethods(StringPiece url_string) {
    RunMostMethods(url_string);

    GoogleUrl url(url_string);
    ASSERT_TRUE(url.IsAnyValid()) << url_string << " is invalid";
    url.IsWebValid();
    url.IsWebOrDataValid();
    url.Spec();
    url.spec_c_str();

    url.Relativize(kAbsoluteUrl, url);
    url.Relativize(kNetPath, url);
    url.Relativize(kAbsolutePath, url);
    url.Relativize(kRelativePath, url);
  }

  void TestEscapeUnescape(StringPiece value) {
    EXPECT_STREQ(value, GoogleUrl::UnescapeQueryParam(
                            GoogleUrl::EscapeQueryParam(value)));
  }

  // Declared first: the URLs below are created on the selected parser.
  ScopedUrlBackendForTesting backend_;
  GoogleUrl gurl_;
  GoogleUrl gurl_with_port_;
};

INSTANTIATE_TEST_SUITE_P(
    UrlBackends, GoogleUrlTest,
    testing::Values(&kGurlUrlBackend, &kAdaUrlBackend),
    [](const testing::TestParamInfo<const UrlBackendOps*>& info) {
      return GoogleString(info.param == &kAdaUrlBackend ? "Ada" : "Gurl");
    });

// Document which sorts of strings are and are not valid.
TEST_P(GoogleUrlTest, TestNotValid) {
  GoogleUrl empty_url;
  EXPECT_FALSE(empty_url.IsWebValid());
  EXPECT_FALSE(empty_url.IsWebOrDataValid());
  EXPECT_FALSE(empty_url.IsAnyValid());

  GoogleUrl invalid_url("Hello, world!");
  EXPECT_FALSE(invalid_url.IsWebValid());

  GoogleUrl relative_url1("/foo/bar.html");
  EXPECT_FALSE(relative_url1.IsWebValid());

  GoogleUrl relative_url2("foo/bar.html");
  EXPECT_FALSE(relative_url2.IsWebValid());

  GoogleUrl relative_url3("bar.html");
  EXPECT_FALSE(relative_url3.IsWebValid());

  // Only http: and https: are considered WebValid.
  GoogleUrl proxy_filename("proxy:http://www.example.com/index.html");
  EXPECT_FALSE(proxy_filename.IsWebValid());
  EXPECT_FALSE(proxy_filename.IsWebOrDataValid());
  // But it's still considered to be a valid URL, oddly enough.
  EXPECT_TRUE(proxy_filename.IsAnyValid());

  GoogleUrl data_url("data:plain/text,foobar");
  EXPECT_FALSE(data_url.IsWebValid());
  EXPECT_TRUE(data_url.IsWebOrDataValid());
  EXPECT_TRUE(data_url.IsAnyValid());
}

TEST_P(GoogleUrlTest, TestSpec) {
  EXPECT_STREQ(kUrl, gurl_.Spec());
  EXPECT_STREQ("http://a.com/b/c/", gurl_.AllExceptLeaf());
  EXPECT_STREQ("d.ext?f=g/h", gurl_.LeafWithQuery());
  EXPECT_STREQ("d.ext", gurl_.LeafSansQuery());
  EXPECT_STREQ("http://a.com", gurl_.Origin());
  EXPECT_STREQ("/b/c/d.ext?f=g/h", gurl_.PathAndLeaf());
  EXPECT_STREQ("/b/c/d.ext", gurl_.PathSansQuery());
}

TEST_P(GoogleUrlTest, TestSpecWithPort) {
  EXPECT_STREQ(kUrlWithPort, gurl_with_port_.Spec());
  EXPECT_STREQ("http://a.com:8080/b/c/", gurl_with_port_.AllExceptLeaf());
  EXPECT_STREQ("d.ext?f=g/h", gurl_with_port_.LeafWithQuery());
  EXPECT_STREQ("d.ext", gurl_with_port_.LeafSansQuery());
  EXPECT_STREQ("http://a.com:8080", gurl_with_port_.Origin());
  EXPECT_STREQ("/b/c/d.ext?f=g/h", gurl_with_port_.PathAndLeaf());
  EXPECT_STREQ("/b/c/d.ext", gurl_.PathSansQuery());
  EXPECT_STREQ("/b/c/", gurl_.PathSansLeaf());
}

TEST_P(GoogleUrlTest, TestDots) {
  GoogleUrl url1("http://www.example.com/foo/../bar/baz/./../index.html");
  EXPECT_EQ("http://www.example.com/bar/index.html", url1.Spec());

  GoogleUrl url2("http://www.example.com/../../../../..");
  EXPECT_EQ("http://www.example.com/", url2.Spec());

  GoogleUrl url3("http://www.example.com/foo/./bar/index.html");
  EXPECT_EQ("http://www.example.com/foo/bar/index.html", url3.Spec());
}

// Note: These tests are basically gold tests done for documentation more
// than expectation. If they change that should be fine, we just want to
// know what is decoded and what is not.
TEST_P(GoogleUrlTest, TestDecode) {
  // Not "%20" -> " "
  GoogleUrl url1("http://www.example.com/foo%20bar.html");
  EXPECT_EQ("http://www.example.com/foo%20bar.html", url1.Spec());
  // "%2E" -> "."
  GoogleUrl url2("http://www.example.com/foo/%2E%2E/bar.html");
  EXPECT_EQ("http://www.example.com/bar.html", url2.Spec());
  GoogleUrl url2b("http://www.example.com/foo/%2e%2e/bar.html");
  EXPECT_EQ("http://www.example.com/bar.html", url2b.Spec());
  GoogleUrl url2c("http://www.example.com/%2e%2e/%2e%2e/some/file/path/");
  EXPECT_EQ("http://www.example.com/some/file/path/", url2c.Spec());
  // Not "%2F" -> "/"
  GoogleUrl url3("http://www.example.com/foo%2Fbar.html");
  EXPECT_EQ("http://www.example.com/foo%2Fbar.html", url3.Spec());
  GoogleUrl url3b("http://www.example.com/foo%2fbar.html");
  EXPECT_EQ("http://www.example.com/foo%2fbar.html", url3b.Spec());
  // Other: percent-encoded unreserved chars are now preserved verbatim (no
  // decode/re-encode round-trip), per the WHATWG URL Standard. Upstream
  // googleurl removed the IE-era unreserved-decode (crbug.com/1509295), so
  // %53%2D%38 is no longer decoded to "S-8".
  GoogleUrl url4("http://www.example.com/%53%2D%38%25%32%35");
  EXPECT_EQ("http://www.example.com/%53%2D%38%25%32%35", url4.Spec());
}

TEST_P(GoogleUrlTest, TestCopyAndAddQueryParam) {
  TestCopyAndAddQueryParam("http://a.com/b/c/d.ext", "r", "s",
                           "http://a.com/b/c/d.ext?r=s");

  TestCopyAndAddQueryParam("http://a.com/b/c/d.ext?p=q", "r", "s",
                           "http://a.com/b/c/d.ext?p=q&r=s");

  TestCopyAndAddQueryParam("http://a.com", "r", "s", "http://a.com/?r=s");

  TestCopyAndAddQueryParam("http://a.com?p=q", "r", "s",
                           "http://a.com/?p=q&r=s");

  TestCopyAndAddQueryParam("http://a.com/b/c/d.ext?p=q#ref", "r", "s",
                           "http://a.com/b/c/d.ext?p=q&r=s#ref");

  // Escaping example
  TestCopyAndAddQueryParam("http://a.com/", "key/?", "val %\t@ ue",
                           "http://a.com/?key%2f%3f=val+%25%09%40+ue");

  // NULL value
  TestCopyAndAddQueryParam("http://a.com/", "key", nullptr,
                           "http://a.com/?key");
}

TEST_P(GoogleUrlTest, TestAllExceptQuery) {
  TestAllExceptQueryCase("http://a.com/b/c/d.ext", "http://a.com/b/c/d.ext");

  TestAllExceptQueryCase("http://a.com/b/c/d.ext?p=p&q=q",
                         "http://a.com/b/c/d.ext");

  TestAllExceptQueryCase("http://a.com?p=p&q=q", "http://a.com/");
}

TEST_P(GoogleUrlTest, TestAllAfterQuery) {
  TestAllAfterQueryCase("http://a.com/b/c/d.ext", "");

  TestAllAfterQueryCase("http://a.com/b/c/d.ext?p=p&q=q", "");

  TestAllAfterQueryCase("http://a.com/b/c/d.ext?p=p&q=q#ref", "#ref");

  TestAllAfterQueryCase("http://a.com/b/c/d.ext?p=p&q=q#ref1#ref2",
                        "#ref1#ref2");

  TestAllAfterQueryCase("http://a.com#ref", "#ref");
}

TEST_P(GoogleUrlTest, TestTrivialAllExceptLeaf) {
  GoogleUrl queryless("http://a.com/b/c/d.ext");
  EXPECT_STREQ("http://a.com/b/c/", queryless.AllExceptLeaf());
  GoogleUrl queryful("http://a.com/b/c/d.ext?p=p&q=q");
  EXPECT_STREQ("http://a.com/b/c/", queryful.AllExceptLeaf());
}

TEST_P(GoogleUrlTest, TestAllExceptLeafIsIdempotent) {
  // In various places the code takes either a full URL or the URL's
  // AllExceptLeaf and depends on the fact that calling AllExceptLeaf on either
  // gives you the same thing. This test is catch any breakage to that.
  GoogleUrl queryless("http://a.com/b/c/d.ext");
  StringPiece all_except_leaf(queryless.AllExceptLeaf());
  GoogleUrl all_except_leaf_url(all_except_leaf);
  EXPECT_TRUE(all_except_leaf_url.IsWebValid());
  EXPECT_EQ(all_except_leaf, all_except_leaf_url.AllExceptLeaf());
}

TEST_P(GoogleUrlTest, TestTrivialLeafSansQuery) {
  GoogleUrl queryless("http://a.com/b/c/d.ext");
  EXPECT_STREQ("d.ext", queryless.LeafSansQuery());
}

// The leaf ends where the path ends: the fragment is no more part of it than
// the query is, and the directory in front of it does not change.
TEST_P(GoogleUrlTest, LeafExcludesFragment) {
  GoogleUrl fragment("http://a.com/b/c/d.ext#ref");
  EXPECT_STREQ("d.ext", fragment.LeafSansQuery());
  EXPECT_STREQ("d.ext#ref", fragment.LeafWithQuery());
  EXPECT_STREQ("http://a.com/b/c/", fragment.AllExceptLeaf());
  EXPECT_STREQ("/b/c/", fragment.PathSansLeaf());

  GoogleUrl query_and_fragment("http://a.com/b/c/d.ext?p=q.other#ref");
  EXPECT_STREQ("d.ext", query_and_fragment.LeafSansQuery());
  EXPECT_STREQ("d.ext?p=q.other#ref", query_and_fragment.LeafWithQuery());
  EXPECT_STREQ("http://a.com/b/c/", query_and_fragment.AllExceptLeaf());
  EXPECT_STREQ("/b/c/", query_and_fragment.PathSansLeaf());
}

// A '/' inside the fragment is not a path separator, so it neither starts the
// leaf nor extends the directory.
TEST_P(GoogleUrlTest, SlashInFragmentDoesNotStartLeaf) {
  GoogleUrl slash_in_fragment("http://a.com/b/c/d.ext#e/f.other");
  EXPECT_STREQ("d.ext", slash_in_fragment.LeafSansQuery());
  EXPECT_STREQ("d.ext#e/f.other", slash_in_fragment.LeafWithQuery());
  EXPECT_STREQ("http://a.com/b/c/", slash_in_fragment.AllExceptLeaf());
  EXPECT_STREQ("/b/c/", slash_in_fragment.PathSansLeaf());

  // With nothing after the last '/' of the path the leaf is empty, even when
  // the fragment looks like a file name.
  GoogleUrl empty_leaf("http://a.com/b/c/#d.ext");
  EXPECT_STREQ("", empty_leaf.LeafSansQuery());
  EXPECT_STREQ("http://a.com/b/c/", empty_leaf.AllExceptLeaf());
  EXPECT_STREQ("/b/c/", empty_leaf.PathSansLeaf());
}

// A URL with nothing between its scheme and its fragment has no path, so it
// has no leaf and no directory, whatever the fragment holds; every piece
// returned lies within the spec.
TEST_P(GoogleUrlTest, PathlessUrlWithFragmentHasNoLeaf) {
  GoogleUrl pathless("custom:#part/one");
  ASSERT_TRUE(pathless.IsAnyValid());
  EXPECT_STREQ("", pathless.LeafSansQuery());
  EXPECT_STREQ("", pathless.LeafWithQuery());
  EXPECT_STREQ("", pathless.AllExceptLeaf());
  EXPECT_STREQ("", pathless.PathSansLeaf());
  EXPECT_LE(pathless.PathSansLeaf().size(), pathless.Spec().size());
  EXPECT_LE(pathless.AllExceptLeaf().size(), pathless.Spec().size());
}

TEST_P(GoogleUrlTest, ResolveRelative) {
  GoogleUrl base(StringPiece("http://www.google.com"));
  ASSERT_TRUE(base.IsWebValid());
  GoogleUrl resolved(base, "test.html");
  ASSERT_TRUE(resolved.IsWebValid());
  EXPECT_STREQ("http://www.google.com/test.html", resolved.Spec());
  EXPECT_STREQ("/test.html", resolved.PathSansQuery());
}

TEST_P(GoogleUrlTest, ResolveAbsolute) {
  GoogleUrl base(StringPiece("http://www.google.com"));
  ASSERT_TRUE(base.IsWebValid());
  GoogleUrl resolved(base, "http://www.google.com");
  ASSERT_TRUE(resolved.IsWebValid());
  EXPECT_STREQ("http://www.google.com/", resolved.Spec());
  EXPECT_STREQ("/", resolved.PathSansQuery());
}

TEST_P(GoogleUrlTest, TestReset) {
  GoogleUrl url("http://www.google.com");
  EXPECT_TRUE(url.IsWebValid());
  url.Clear();
  EXPECT_FALSE(url.IsWebValid());
  EXPECT_TRUE(url.is_empty());
  EXPECT_TRUE(url.UncheckedSpec().empty());
}

TEST_P(GoogleUrlTest, TestHostAndPort) {
  const char kExpected5[] = "example.com:5";
  EXPECT_EQ(kExpected5, GoogleUrl("http://example.com:5").HostAndPort());
  EXPECT_EQ(kExpected5, GoogleUrl("http://example.com:5/a/b").HostAndPort());
  EXPECT_EQ(kExpected5, GoogleUrl("https://example.com:5").HostAndPort());
  const char kExpected[] = "example.com";
  EXPECT_EQ(kExpected, GoogleUrl("http://example.com").HostAndPort());
  EXPECT_EQ(kExpected, GoogleUrl("http://example.com/a/b").HostAndPort());
  EXPECT_EQ(kExpected, GoogleUrl("https://example.com").HostAndPort());
  // The shared optimizer cache keys an entry by scheme, host and path, and
  // keeps any port other than 80 or 443 in the host half, so the record and
  // serve request builders of every port hand this value on as the host
  // half of their key: two URLs that differ only in port must differ here,
  // and a scheme-default port must be gone.
  EXPECT_NE(GoogleUrl("http://example.com/a.js").HostAndPort(),
            GoogleUrl("http://example.com:8080/a.js").HostAndPort());
  EXPECT_EQ(kExpected, GoogleUrl("http://example.com:80/a.js").HostAndPort());
  EXPECT_EQ(kExpected, GoogleUrl("https://example.com:443/a.js").HostAndPort());
}

TEST_P(GoogleUrlTest, TestPort) {
  EXPECT_EQ(5, GoogleUrl("http://example.com:5").IntPort());
  EXPECT_EQ(5, GoogleUrl("http://example.com:5").EffectiveIntPort());
  EXPECT_EQ(5, GoogleUrl("https://example.com:5").IntPort());
  EXPECT_EQ(5, GoogleUrl("https://example.com:5").EffectiveIntPort());
  EXPECT_EQ(-1, GoogleUrl("http://example.com").IntPort());
  EXPECT_EQ(80, GoogleUrl("http://example.com").EffectiveIntPort());
  EXPECT_EQ(-1, GoogleUrl("https://example.com").IntPort());
  EXPECT_EQ(443, GoogleUrl("https://example.com").EffectiveIntPort());
}

TEST_P(GoogleUrlTest, TestExtraSlash) {
  // We always preserve // in URLs.
  GoogleUrl no_base("http://example.com//extra_slash/index.html");
  EXPECT_STREQ("http://example.com//extra_slash/index.html", no_base.Spec());

  GoogleUrl base("http://www.example.com");
  GoogleUrl early_slashes(base, "http://a.com//extra_slash/index.html");
  EXPECT_STREQ("http://a.com//extra_slash/index.html", early_slashes.Spec());

  GoogleUrl late_slashes(base, "http://a.com/extra_slash//index.html");
  EXPECT_STREQ("http://a.com/extra_slash//index.html", late_slashes.Spec());

  GoogleUrl three_slashes(base, "http://a.com///extra_slash/index.html");
  EXPECT_STREQ("http://a.com///extra_slash/index.html", three_slashes.Spec());
}

TEST_P(GoogleUrlTest, SchemeRelativeBase) {
  GoogleUrl base("http://www.example.com");
  GoogleUrl resolved(base, "//other.com/file.ext");
  ASSERT_TRUE(resolved.IsWebValid());
  EXPECT_STREQ("http://other.com/file.ext", resolved.Spec());
}

TEST_P(GoogleUrlTest, SchemeRelativeHttpsBase) {
  GoogleUrl base("https://www.example.com");
  GoogleUrl resolved(base, "//other.com/file.ext");
  ASSERT_TRUE(resolved.IsWebValid());
  EXPECT_STREQ("https://other.com/file.ext", resolved.Spec());
}

TEST_P(GoogleUrlTest, SchemeRelativeNoBase) {
  GoogleUrl gurl("//other.com/file.ext");
  EXPECT_FALSE(gurl.IsWebValid());
}

TEST_P(GoogleUrlTest, FindRelativity) {
  EXPECT_EQ(kAbsoluteUrl, GoogleUrl::FindRelativity(
                              "http://example.com/foo/bar/file.ext?k=v#f"));
  EXPECT_EQ(kNetPath,
            GoogleUrl::FindRelativity("//example.com/foo/bar/file.ext?k=v#f"));
  EXPECT_EQ(kAbsolutePath,
            GoogleUrl::FindRelativity("/foo/bar/file.ext?k=v#f"));
  EXPECT_EQ(kRelativePath, GoogleUrl::FindRelativity("bar/file.ext?k=v#f"));
}

TEST_P(GoogleUrlTest, Relativize) {
  GoogleUrl url("http://example.com/foo/bar/file.ext?k=v#f");
  GoogleUrl good_base_url("http://example.com/foo/index.html");

  EXPECT_EQ("http://example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kAbsoluteUrl, good_base_url));
  EXPECT_EQ("//example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kNetPath, good_base_url));
  EXPECT_EQ("/foo/bar/file.ext?k=v#f",
            url.Relativize(kAbsolutePath, good_base_url));
  EXPECT_EQ("bar/file.ext?k=v#f", url.Relativize(kRelativePath, good_base_url));

  GoogleUrl bad_base_url("https://www.example.com/other/path.html");
  EXPECT_EQ("http://example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kAbsoluteUrl, bad_base_url));
  EXPECT_EQ("http://example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kNetPath, bad_base_url));
  EXPECT_EQ("http://example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kAbsolutePath, bad_base_url));
  EXPECT_EQ("http://example.com/foo/bar/file.ext?k=v#f",
            url.Relativize(kRelativePath, bad_base_url));

  GoogleUrl double_slash("http://example.com//index.html");
  GoogleUrl double_base("http://example.com/");
  EXPECT_EQ("http://example.com//index.html",
            double_slash.Relativize(kAbsoluteUrl, double_base));
  // Safe to use net path.
  EXPECT_EQ("//example.com//index.html",
            double_slash.Relativize(kNetPath, double_base));
  // We cannot shorten to "//index.html", that looks like a net path.
  // Perhaps we could shorten to "/.//index.html" instead.
  EXPECT_EQ("http://example.com//index.html",
            double_slash.Relativize(kAbsolutePath, double_base));
  // We cannot shorten to "/index.html", that looks like an absolute path.
  // Perhaps we could shorten to ".//index.html" instead.
  EXPECT_EQ("http://example.com//index.html",
            double_slash.Relativize(kRelativePath, double_base));

  GoogleUrl query_url("http://example.com/?bar");
  GoogleUrl query_base("http://example.com/foo.html");
  // We cannot shorten to "?bar", because that would refer to foo.html?bar
  EXPECT_EQ("http://example.com/?bar",
            query_url.Relativize(kRelativePath, query_base));

  GoogleUrl fragment_url("http://example.com/#bar");
  GoogleUrl fragment_base("http://example.com/foo.html");
  // We cannot shorten to "#bar", because that would refer to foo.html#bar
  EXPECT_EQ("http://example.com/#bar",
            fragment_url.Relativize(kRelativePath, fragment_base));

  GoogleUrl perverse_url("http://example.com/http://otherdomain.com/");
  GoogleUrl perverse_base("http://example.com/");
  // We cannot shorten to "http://otherdomain.com/" ... obviously.
  EXPECT_EQ("http://example.com/http://otherdomain.com/",
            perverse_url.Relativize(kRelativePath, perverse_base));

  GoogleUrl no_slash_base("http://example.com");
  GoogleUrl no_slash_url("http://example.com/index.html");
  // Make sure we don't strip this to "/index.html".
  EXPECT_EQ("index.html",
            no_slash_url.Relativize(kRelativePath, no_slash_base));
}

TEST_P(GoogleUrlTest, RelativeUrls) {
  const StringPiece base_urls[] = {
      "http://example.com/",
      "https://example.com/foo/bar/file.ext?k=v#f",
      "file:///dir/sub/foo.html",
      "file://",
  };

  // URLs which will be reproduced by Relativize().
  const StringPiece reproducible_urls[] = {
      "http://example.com/",    "/", "/foo.html", "foo.html", "dir/foo.html",
      "//example.com/foo.html",
  };

  for (auto reproducible_url : reproducible_urls) {
    UrlRelativity url_relativity = GoogleUrl::FindRelativity(reproducible_url);

    for (auto base_url : base_urls) {
      GoogleUrl base(base_url);
      GoogleUrl url(base, reproducible_url);
      EXPECT_EQ(reproducible_url, url.Relativize(url_relativity, base));
    }
  }

  // URLs which will change after Relativize().
  // Format: { (original url), (after relativized w/ base_urls[0]),
  //           (after relativized w/ base_urls[1]), ... }
  const StringPiece non_reproducible_urls[][std::size(base_urls) + 1] = {
      {
          "../file.html",
          "file.html",
          "https://example.com/foo/file.html",
          "file:///dir/file.html",
          "file.html",
      },
      {
          "../../file.html",
          "file.html",
          "https://example.com/file.html",
          "file:///file.html",
          "file.html",
      },
      {
          "./file.html",
          "file.html",
          "file.html",
          "file.html",
          "file.html",
      },
      {
          "../bar/file.html",
          "bar/file.html",
          "file.html",
          "file:///dir/bar/file.html",
          "bar/file.html",
      },
      {
          "",
          "",
          "file.ext?k=v",
          "foo.html",
          "",
      },
      {
          "?a=b",
          "?a=b",
          "file.ext?a=b",
          "foo.html?a=b",
          "?a=b",
      },
      {
          "#f2",
          "#f2",
          "file.ext?k=v#f2",
          "foo.html#f2",
          "#f2",
      },
      {
          ".",
          "",
          "https://example.com/foo/bar/",
          "file:///dir/sub/",
          "",
      },
  };
  for (const auto& non_reproducible_url : non_reproducible_urls) {
    StringPiece in_url = non_reproducible_url[0];
    UrlRelativity url_relativity = GoogleUrl::FindRelativity(in_url);

    for (size_t j = 0; j < std::size(base_urls); ++j) {
      GoogleUrl base(base_urls[j]);
      GoogleUrl url(base, in_url);

      StringPiece expected_url = non_reproducible_url[j + 1];
      EXPECT_EQ(expected_url, url.Relativize(url_relativity, base))
          << in_url << " " << base_urls[j];
    }
  }
}

// Make sure weird URLs don't crash our system.
TEST_P(GoogleUrlTest, TestNoCrash) {
  RunAllMethods("http://www.example.com/");
  RunAllMethods("http:foo.css");
  RunAllMethods("data:");
  RunAllMethods(
      "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAUAAAA"
      "FCAYAAACNbyblAAAAHElEQVQI12P4//8/w38GIAXDIBKE0DHxgljN"
      "BAAO9TXL0Y4OHwAAAABJRU5ErkJggg==");
  RunAllMethods("https://secure.example.org/foo/bar.html?blah=t#frag");
  RunAllMethods("file:");
  RunAllMethods("file:foobar");
  RunAllMethods("file:foo/bar/baz.rtf");
  RunAllMethods("file:///var/log/");
  RunAllMethods("ftp://ftp.example.com/");
}

TEST_P(GoogleUrlTest, Query) {
  // First try very simple names and values.
  GoogleUrl gurl("http://example.com/a?b=c&d=e");
  ASSERT_TRUE(gurl.IsWebValid());
  EXPECT_STREQ("b=c&d=e", gurl.Query());

  // Now use a URL that will require escaping.
  gurl.Reset("http://example.com/a?b=<value requiring escapes>");
  ASSERT_TRUE(gurl.IsWebValid());
  EXPECT_STREQ("b=%3Cvalue%20requiring%20escapes%3E", gurl.Query());
  EXPECT_STREQ("b=<value requiring escapes>",
               GoogleUrl::UnescapeQueryParam(gurl.Query()));
}

TEST_P(GoogleUrlTest, URLQuery) {
  // Test that the result of Query() is encoded as we expect (and rely on in
  // QueryParams), so that we know if our assumptions become invalid:
  // 1. HASHes ('#') cannot be in the result as that terminates the component.
  // 2. TABs, NLs, & CRs are removed completely.
  // 3. Control characters are % encoded.
  // 4. SPACE (' '), DOUBLE QUOTE ('"'), LESS THAN ('<'), GREATER THAN ('>'),
  //    and DEL ('\177') are % encoded.
  // 5. In the open source build, which uses chromium's version of the URL
  //    libraries, single-quote ("'") is also %-encoded.
  // 6. HASH ('#') would be encoded but it cannot be in the result per 1 above.
  // The code that does all this is:
  // * ParsePath in url_parse.cc extracts the query part, starting at the
  //   first '?' and ending at e.o.string or the first '#'.
  // * url::RemoveURLWhitespace strips tabs, newlines, & carriage returns
  //   per the url::IsRemovableURLWhitespace method.
  // * url::IsQueryChar results in the encoding of control characters,
  //   the characters in [ "#<>], & DEL (& "'" in open source), however since
  //   '#' terminates the query part it cannot be in the result.
  GoogleString good_query_param1(kBadQueryString);
  ASSERT_EQ(1, GlobalReplaceSubstring("#more", "", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("#extra", "", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\t", "", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\n", "", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\r", "", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\a", "%07", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\b", "%08", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\v", "%0B", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\f", "%0C", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring(" ", "%20", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\"", "%22", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("<", "%3C", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring(">", "%3E", &good_query_param1));
  ASSERT_EQ(1, GlobalReplaceSubstring("\177", "%7F", &good_query_param1));
  GoogleString good_query_param2 = good_query_param1;
  ASSERT_EQ(1, GlobalReplaceSubstring("'", "%27", &good_query_param2));

  // Despite all the ugliness in the query parameter, it's [now] a valid URL.
  GoogleUrl gurl(StrCat("http://example.com/?", kBadQueryString));
  ASSERT_TRUE(gurl.IsAnyValid());
  ASSERT_TRUE(!gurl.Query().empty());

  if (gurl.Query() != good_query_param1 && gurl.Query() != good_query_param2) {
    EXPECT_TRUE(false)
        << "gurl.Query() does not equal either of the expected values:\n"
        << "  Actual: " << gurl.Query() << "\n"
        << "Expected: " << good_query_param1 << "\n"
        << "      Or: " << good_query_param2;
  }
}

TEST_P(GoogleUrlTest, UnescapeQueryParam) {
  EXPECT_STREQ("", GoogleUrl::UnescapeQueryParam(""));
  EXPECT_STREQ("noescaping", GoogleUrl::UnescapeQueryParam("noescaping"));
  EXPECT_STREQ("http://example.com:8080/src/example.html?a=b&a=c,d",
               GoogleUrl::UnescapeQueryParam(
                   "http%3A%2f%2Fexample.com%3A8080%2Fsrc%2Fexample.html"
                   "%3Fa%3Db%26a%3dc%2Cd"));
  EXPECT_STREQ("%:%1z%zZ%a%", GoogleUrl::UnescapeQueryParam("%%3a%1z%zZ%a%"));
}

TEST_P(GoogleUrlTest, EscapeQueryParam) {
  EXPECT_STREQ("Hello1234-5678_910~",
               GoogleUrl::EscapeQueryParam("Hello1234-5678_910~"));

  // Note, even commas are escaped :(.
  EXPECT_STREQ("Hello%2c+World%21",
               GoogleUrl::EscapeQueryParam("Hello, World!"));

  TestEscapeUnescape("Hello, World!");
  TestEscapeUnescape("Hello1234-5678_910~");
  TestEscapeUnescape("noescaping");
  TestEscapeUnescape("http://example.com:8080/src/example.html?a=b&a=c,d");
  TestEscapeUnescape("%:%1z%zZ%a%");
  // Ensure that we encode/decode everything all characters.
  TestEscapeUnescape(kBadQueryString);
  // Ensure that we correctly re-encode/decode an already-encoded string.
  TestEscapeUnescape(GoogleUrl::EscapeQueryParam(kBadQueryString));
}

TEST_P(GoogleUrlTest, Sanitize) {
  // Test URL-looking example.
  EXPECT_STREQ(
      "http://example.com/messy,file:name%20with%25lots%20of%22punctuation",
      GoogleUrl::Sanitize(
          "http://example.com/messy,file:name with%25lots%20of\"punctuation"));

  // Note: We currently do not escape % -> %25. This is because the purpose of
  // GoogleUrl::Sanitize() is to guarantee that the result does not contain
  // certain chars (like ' ', '"', etc.) not to make sure that we have the
  // canonical escaping.
  EXPECT_STREQ("%", GoogleUrl::Sanitize("%"));

  // Note: We do not unescape %67%64%62%67 -> gdbg even though these are
  // unreserved chars, so we could. As noted above, the purpose of this
  // function is to sanitize, not to produce a canonical version.
  EXPECT_STREQ("%67%64%62%67", GoogleUrl::Sanitize("%67%64%62%67"));

  // Test all special chars.
  const char symbols[] = "~`!@#$%^&*()-_=+[{]}\\|;:'\",<.>/?";
  const char escaped_symbols[] =
      "~%60!@#$%%5E&*()-_=+[%7B]%7D%5C%7C;:'%22,%3C.%3E/?";
  EXPECT_STREQ(escaped_symbols, GoogleUrl::Sanitize(symbols));
  // Test that escaping is idempotent.
  EXPECT_STREQ(escaped_symbols, GoogleUrl::Sanitize(escaped_symbols));

  // Test idempotence for all chars.
  for (int c = 0; c < 0x80; ++c) {
    GoogleString s;
    s.push_back(static_cast<char>(c));
    GoogleString escaped_s = GoogleUrl::Sanitize(s);

    EXPECT_STREQ(escaped_s, GoogleUrl::Sanitize(escaped_s));
  }

  // Test idempotence on a large random example.
  SimpleRandom random_generator(new NullMutex);
  GoogleString random = random_generator.GenerateHighEntropyString(1000);
  GoogleString escaped_random = GoogleUrl::Sanitize(random);
  EXPECT_STREQ(escaped_random, GoogleUrl::Sanitize(escaped_random));
}

TEST_P(GoogleUrlTest, DefaultPortForScheme) {
  EXPECT_TRUE(GoogleUrl::isPortGurlUnspecified(
      GoogleUrl::DefaultPortForScheme("chipmunk")));
  EXPECT_EQ(80, GoogleUrl::DefaultPortForScheme("http"));
  EXPECT_EQ(443, GoogleUrl::DefaultPortForScheme("https"));
  EXPECT_EQ(80, GoogleUrl::DefaultPortForScheme("ws"));
  EXPECT_EQ(443, GoogleUrl::DefaultPortForScheme("wss"));
}

TEST_P(GoogleUrlTest, CanonicalizePath) {
  // Some cleverness around / vs. %2f, etc.
  EXPECT_EQ("/foo%2fbar", GoogleUrl::CanonicalizePath("/foo%2fbar"));
  // WHATWG/RFC-3986: percent-encoded unreserved chars are preserved verbatim,
  // not decoded. Upstream googleurl removed the IE-era decode (crbug.com/1509295),
  // so %61 stays %61 instead of collapsing to "a".
  EXPECT_EQ("/b%61r", GoogleUrl::CanonicalizePath("/b%61r"));
}

// The classes where the two parsers are known to answer differently.  Each
// row states both answers; everything not listed here must agree.

// '|' in a path: googleurl escapes it, ada keeps it.
TEST_P(GoogleUrlTest, PipeInPath) {
  GoogleUrl url("http://a.com/a|b.css");
  ASSERT_TRUE(url.IsWebValid());
  EXPECT_EQ(IsAda() ? "http://a.com/a|b.css" : "http://a.com/a%7Cb.css",
            url.Spec());
  GoogleUrl base("http://a.com/d/p.html");
  GoogleUrl resolved(base, "x|y.css");
  ASSERT_TRUE(resolved.IsWebValid());
  EXPECT_EQ(IsAda() ? "http://a.com/d/x|y.css" : "http://a.com/d/x%7Cy.css",
            resolved.Spec());
  EXPECT_EQ(IsAda() ? "/a|b" : "/a%7Cb", GoogleUrl::CanonicalizePath("/a|b"));
  // Both leave it alone in a query.
  EXPECT_EQ("http://a.com/?q=|", GoogleUrl("http://a.com/?q=|").Spec());
}

// "%2e" inside a segment: googleurl decodes it, ada keeps it.  As a whole
// segment both read it as a dot segment.
TEST_P(GoogleUrlTest, EncodedDotInSegment) {
  EXPECT_EQ(IsAda() ? "http://a.com/a%2eb" : "http://a.com/a.b",
            GoogleUrl("http://a.com/a%2eb").Spec());
  EXPECT_EQ("http://a.com/y", GoogleUrl("http://a.com/x/%2e%2e/y").Spec());
  GoogleUrl base("http://a.com/d/p.html");
  EXPECT_EQ("http://a.com/x", GoogleUrl(base, "%2e%2e/x").Spec());
}

// '*' as a host: googleurl escapes it, ada keeps it.
TEST_P(GoogleUrlTest, StarHost) {
  GoogleUrl url("http://*.example.com/");
  ASSERT_TRUE(url.IsWebValid());
  EXPECT_EQ(IsAda() ? "*.example.com" : "%2A.example.com", url.Host());
}

// An internationalized host: googleurl (built without ICU) refuses it, ada
// converts it to punycode.
TEST_P(GoogleUrlTest, InternationalizedHost) {
  GoogleUrl url(
      "http://b\xc3\xbc"
      "cher.de/");
  if (IsAda()) {
    ASSERT_TRUE(url.IsWebValid());
    EXPECT_EQ("http://xn--bcher-kva.de/", url.Spec());
    EXPECT_EQ("xn--bcher-kva.de", url.Host());
  } else {
    EXPECT_FALSE(url.IsWebValid());
    EXPECT_FALSE(url.IsAnyValid());
  }
}

// A space in a host: googleurl escapes it and accepts the URL, ada refuses
// it, so nothing is fetched or rewritten under such a host.
TEST_P(GoogleUrlTest, SpaceInHost) {
  GoogleUrl url("http://a b.com/x");
  if (IsAda()) {
    EXPECT_FALSE(url.IsWebValid());
    EXPECT_FALSE(url.IsAnyValid());
  } else {
    ASSERT_TRUE(url.IsWebValid());
    EXPECT_EQ("http://a%20b.com/x", url.Spec());
  }
  GoogleUrl base("http://a.com/d/p.html");
  GoogleUrl resolved(base, "//a b.com/x");
  EXPECT_EQ(!IsAda(), resolved.IsWebValid());
}

// A quote in the userinfo: googleurl escapes it, ada keeps it.
TEST_P(GoogleUrlTest, QuoteInUserinfo) {
  EXPECT_EQ(IsAda() ? "http://u'v@a.com/" : "http://u%27v@a.com/",
            GoogleUrl("http://u'v@a.com/").Spec());
}

// The text of an invalid URL is for messages only.  On ada it is the raw
// input; googleurl keeps whatever it canonicalized before it gave up.
TEST_P(GoogleUrlTest, InvalidUrlText) {
  GoogleUrl not_a_url("Hello, world!");
  EXPECT_FALSE(not_a_url.IsAnyValid());
  EXPECT_STREQ(IsAda() ? "Hello, world!" : "", not_a_url.UncheckedSpec());
  EXPECT_STREQ(IsAda() ? "Hello, world!" : "", not_a_url.spec_c_str());

  GoogleUrl bad_port("http://a.com:99999/");
  EXPECT_FALSE(bad_port.IsAnyValid());
  EXPECT_STREQ("http://a.com:99999/", bad_port.UncheckedSpec());
  EXPECT_STREQ("http://a.com:99999/", bad_port.spec_c_str());

  // Resolving against an invalid base, or failing to resolve, leaves an
  // empty URL on both.
  GoogleUrl from_invalid_base(bad_port, "x.css");
  EXPECT_FALSE(from_invalid_base.IsAnyValid());
  EXPECT_TRUE(from_invalid_base.is_empty());
  GoogleUrl base("http://a.com/");
  GoogleUrl unresolvable(base, "http://[");
  EXPECT_FALSE(unresolvable.IsAnyValid());
  EXPECT_TRUE(unresolvable.is_empty());
}

// Schemes: only http and https are web-valid, data is web-or-data-valid,
// on either parser.
TEST_P(GoogleUrlTest, SchemeRules) {
  const char* const kOther[] = {
      "file:///etc/hosts", "ftp://a.com/x",       "ws://a.com/",
      "mailto:a@b.com",    "javascript:x()",      "foo://a.com/x",
      "about:blank",       "blob:http://a.com/x",
  };
  for (const char* spec : kOther) {
    GoogleUrl url(spec);
    EXPECT_TRUE(url.IsAnyValid()) << spec;
    EXPECT_FALSE(url.IsWebValid()) << spec;
    EXPECT_FALSE(url.IsWebOrDataValid()) << spec;
  }
  EXPECT_TRUE(GoogleUrl("HTTPS://A.com/").IsWebValid());
  EXPECT_TRUE(GoogleUrl("data:,x").IsWebOrDataValid());
  EXPECT_FALSE(GoogleUrl("data:,x").IsWebValid());
}

TEST_P(GoogleUrlTest, ComponentsWithUserinfoAndPort) {
  GoogleUrl url("http://u:p@a.com:8080/b/c.d;e?f=g#h");
  ASSERT_TRUE(url.IsWebValid());
  EXPECT_STREQ("a.com", url.Host());
  EXPECT_STREQ("a.com:8080", url.HostAndPort());
  EXPECT_STREQ("http://u:p@a.com:8080", url.Origin());
  EXPECT_STREQ("/b/c.d;e?f=g#h", url.PathAndLeaf());
  EXPECT_STREQ("/b/c.d;e", url.PathSansQuery());
  EXPECT_STREQ("/b/", url.PathSansLeaf());
  EXPECT_STREQ("f=g", url.Query());
  EXPECT_STREQ("#h", url.AllAfterQuery());
  EXPECT_EQ("c.d", url.ExtractFileName());
  EXPECT_EQ(8080, url.IntPort());
  EXPECT_EQ(8080, url.EffectiveIntPort());

  GoogleUrl ipv6("http://[::1]:81/x");
  ASSERT_TRUE(ipv6.IsWebValid());
  EXPECT_STREQ("[::1]", ipv6.Host());
  EXPECT_STREQ("[::1]:81", ipv6.HostAndPort());

  GoogleUrl file("file:///tmp/x.txt");
  ASSERT_TRUE(file.IsAnyValid());
  EXPECT_STREQ("", file.Host());
  EXPECT_EQ("x.txt", file.ExtractFileName());
  EXPECT_EQ(-1, file.EffectiveIntPort());

  EXPECT_EQ(21, GoogleUrl::DefaultPortForScheme("ftp"));
  EXPECT_TRUE(GoogleUrl::isPortGurlUnspecified(
      GoogleUrl::DefaultPortForScheme("file")));
}

TEST_P(GoogleUrlTest, CanonicalizePathKeepsQueryAndFragmentCharsInPath) {
  EXPECT_EQ("/a%3Fb%23c", GoogleUrl::CanonicalizePath("/a?b#c"));
  EXPECT_EQ("/x/y", GoogleUrl::CanonicalizePath("\\x\\y"));
  EXPECT_EQ("/a%20b", GoogleUrl::CanonicalizePath("/a b"));
  EXPECT_EQ("/", GoogleUrl::CanonicalizePath(""));
}

// Control bytes and spaces in a path component are kept, escaped, by both
// parsers, at either end of the component too.  CSP path matching
// canonicalizes each component of a policy's path this way, so a trailing
// control byte must not vanish and widen the match.
TEST_P(GoogleUrlTest, CanonicalizePathKeepsControlBytes) {
  EXPECT_EQ("/a%01", GoogleUrl::CanonicalizePath("/a\x01"));
  EXPECT_EQ("/a%1F", GoogleUrl::CanonicalizePath("a\x1f"));
  EXPECT_EQ("/a%20", GoogleUrl::CanonicalizePath("/a "));
  EXPECT_EQ("/%20a", GoogleUrl::CanonicalizePath("/ a"));
  EXPECT_EQ("/a%09b", GoogleUrl::CanonicalizePath("/a\tb"));
  EXPECT_EQ("/a%0A", GoogleUrl::CanonicalizePath("/a\n"));
  EXPECT_EQ("/a%0D", GoogleUrl::CanonicalizePath("/a\r"));
  EXPECT_EQ("/a%00", GoogleUrl::CanonicalizePath(StringPiece("/a\0", 3)));
  EXPECT_EQ("/a%7F", GoogleUrl::CanonicalizePath("/a\x7f"));
  EXPECT_NE(GoogleUrl::CanonicalizePath("a"),
            GoogleUrl::CanonicalizePath("a\x01"));
}

// The per-site admin console tells sites apart by host and explicit port; an
// explicit default port reads as no port on both parsers.
TEST_P(GoogleUrlTest, ExplicitPortForTheAdminConsole) {
  const struct {
    const char* url;
    int port;
  } kRows[] = {
      {"http://h/", -1},         {"http://h:80/", -1},
      {"https://h:443/", -1},    {"http://h:080/", -1},
      {"http://h:8080/", 8080},  {"http://h:443/", 443},
      {"https://h:80/", 80},     {"http://h:0/", 0},
      {"http://h:00008080/", 8080},
  };
  for (const auto& row : kRows) {
    GoogleUrl url(row.url);
    ASSERT_TRUE(url.IsWebValid()) << row.url;
    EXPECT_EQ(row.port, url.IntPort()) << row.url;
  }
  EXPECT_FALSE(GoogleUrl("http://h:65536/").IsAnyValid());
}

// Every IPv4 spelling is read as its dotted-decimal address before any host
// comparison.  The forms that need IDNA mapping (fullwidth digits, the
// ideographic full stop) are read only by ada; googleurl, built without ICU,
// refuses them.
TEST_P(GoogleUrlTest, Ipv4FormsCanonicalize) {
  const char* const kLoopback[] = {
      "http://0x7f.1/",      "http://2130706433/", "http://0177.0.0.1/",
      "http://127.1/",       "http://%31%32%37.0.0.1/",
      "http://0x7F.0.0.1/",  "http://127.0.0.1./",
  };
  for (const char* spec : kLoopback) {
    GoogleUrl url(spec);
    ASSERT_TRUE(url.IsWebValid()) << spec;
    EXPECT_EQ("127.0.0.1", url.Host()) << spec;
  }
  const char* const kMapped[] = {
      "http://\xef\xbc\x91\xef\xbc\x92\xef\xbc\x97.0.0.1/",  // fullwidth 127
      "http://127\xe3\x80\x82" "0\xe3\x80\x82" "0\xe3\x80\x82" "1/",
  };
  for (const char* spec : kMapped) {
    GoogleUrl url(spec);
    if (IsAda()) {
      ASSERT_TRUE(url.IsWebValid()) << spec;
      EXPECT_EQ("127.0.0.1", url.Host()) << spec;
    } else {
      EXPECT_FALSE(url.IsAnyValid()) << spec;
    }
  }
  GoogleUrl v6("http://[0:0:0:0:0:0:0:1]/");
  ASSERT_TRUE(v6.IsWebValid());
  EXPECT_EQ("[::1]", v6.Host());
}

// Userinfo never makes its way into a URL resolved from a reference that
// has none, and never moves into the host.
TEST_P(GoogleUrlTest, UserinfoIsNeverAdded) {
  GoogleUrl base("http://a.com/d/p.html");
  const char* const kRefs[] = {"x.css", "/x.css", "//b.com/x.css",
                               "?q", "#f", "http://b.com/"};
  for (const char* ref : kRefs) {
    GoogleUrl resolved(base, ref);
    ASSERT_TRUE(resolved.IsWebValid()) << ref;
    EXPECT_EQ(StringPiece::npos, resolved.Spec().find('@')) << ref;
  }
  GoogleUrl with_userinfo("http://a.com@b.com/x");
  ASSERT_TRUE(with_userinfo.IsWebValid());
  EXPECT_EQ("b.com", with_userinfo.Host());
  GoogleUrl at_in_path(base, "/x@b.com/y");
  ASSERT_TRUE(at_in_path.IsWebValid());
  EXPECT_EQ("a.com", at_in_path.Host());
}

// ada refuses a URL whose host is longer than 1 KB, found before parsing,
// so converting a long internationalized host never runs: the input that
// reaches the converter is bounded.  googleurl, built without IDNA, keeps
// accepting a long ASCII host.
TEST_P(GoogleUrlTest, LongHostsAreBounded) {
  const GoogleString ascii_1k(1020, 'a');
  EXPECT_TRUE(GoogleUrl(StrCat("http://", ascii_1k, ".com/")).IsWebValid());
  const GoogleString ascii_long(2000, 'a');
  for (const char* prefix : {"http://", "https:\\\\", "HTTP:", "http:///"}) {
    GoogleUrl url(StrCat(prefix, ascii_long, ".com/x?q#f"));
    EXPECT_EQ(!IsAda(), url.IsWebValid()) << prefix;
  }
  GoogleString cjk;
  for (int i = 0; i < 5000; ++i) {
    cjk.append("\xe4\xb8\xad");  // U+4E2D
  }
  EXPECT_FALSE(GoogleUrl(StrCat("http://", cjk, ".com/")).IsWebValid());
  // Tabs and newlines are removed before parsing, wherever they are.
  for (const char* prefix : {"ht\ttp://", "h\nttp://", "http\r://",
                             "http:/\t/", "http:\t//"}) {
    GoogleUrl url(StrCat(prefix, ascii_long, ".com/"));
    EXPECT_EQ(!IsAda(), url.IsWebValid()) << prefix;
  }
  GoogleUrl base("http://a.com/d/p.html");
  EXPECT_EQ(!IsAda(),
            GoogleUrl(base, StrCat("//", ascii_long, ".com/")).IsWebValid());
  for (const char* prefix : {"/\t/", "/\n/", "\\\t\\"}) {
    GoogleUrl url(base, StrCat(prefix, ascii_long, ".com/"));
    EXPECT_EQ(!IsAda(), url.IsWebValid()) << prefix;
  }
  // Percent-encoding (one byte becomes three) and punycode make the span ada
  // writes longer than the span it read.  A URL whose Spec() the limit would
  // refuse is refused too, so every valid Spec() parses again to itself.
  // 340 bytes of userinfo are written as 1020 (with "@h", 1022); 341 as 1023
  // (1025, over the limit).
  auto expect_reparses = [](const GoogleUrl& url, int n) {
    if (!url.IsAnyValid()) return;
    GoogleUrl again(url.Spec());
    ASSERT_TRUE(again.IsAnyValid()) << n;
    EXPECT_EQ(url.Spec(), again.Spec()) << n;
  };
  for (int n : {340, 341}) {
    const GoogleString high(n, '\xff');
    GoogleUrl absolute(StrCat("http://", high, "@h/"));
    expect_reparses(absolute, n);
    EXPECT_EQ(n == 340 || !IsAda(), absolute.IsWebValid()) << n;
    GoogleUrl resolved(base, StrCat("//", high, "@h/"));
    expect_reparses(resolved, n);
    EXPECT_EQ(n == 340 || !IsAda(), resolved.IsWebValid()) << n;
  }
  // 340 bytes and "@hhh" are written as exactly 1024, the limit itself.
  GoogleUrl at_limit(StrCat("http://", GoogleString(340, '\xff'), "@hhh/"));
  EXPECT_TRUE(at_limit.IsWebValid());
  expect_reparses(at_limit, 340);
  // 300 labels of U+00E0: 901 bytes read, 2,400 written ("xn--0ca.").
  // googleurl, built without IDNA, refuses it as well.
  GoogleString labels;
  for (int i = 0; i < 300; ++i) labels.append("\xc3\xa0.");
  EXPECT_FALSE(GoogleUrl(StrCat("http://", labels, "x/")).IsAnyValid());
  // In a file: URL '@' does not end userinfo, so the whole span up to the
  // first separator is measured, '@' included.
  GoogleUrl file_base("file:///d/x.html");
  for (const GoogleString& host : {cjk, ascii_long}) {
    EXPECT_FALSE(GoogleUrl(StrCat("file://", host, "@a/")).IsWebValid());
    if (IsAda()) {
      EXPECT_FALSE(GoogleUrl(StrCat("file://", host, "@a/")).IsAnyValid());
      EXPECT_FALSE(GoogleUrl(file_base, StrCat("//", host, "@a/")).IsAnyValid());
      EXPECT_FALSE(
          GoogleUrl(file_base, StrCat("\\\\", host, "@a/")).IsAnyValid());
      EXPECT_FALSE(GoogleUrl(StrCat("FILE:\\\\", host, "@a/")).IsAnyValid());
      EXPECT_FALSE(GoogleUrl(StrCat("http://", host, "@a/")).IsAnyValid());
    }
  }
  // ada writes a file: URL's host "localhost" as no host, so the first path
  // segment takes the host's place in the written span: 1100 bytes, over the
  // limit.  The same for a long first segment reached by resolution.
  const GoogleString segment(1100, 'a');
  GoogleUrl localhost(StrCat("file://localhost/", segment));
  expect_reparses(localhost, 1100);
  EXPECT_EQ(!IsAda(), localhost.IsAnyValid());
  EXPECT_FALSE(localhost.IsWebValid());
  GoogleUrl file_root("file:///x.html");
  for (const GoogleString& ref : {segment, StrCat("/", segment)}) {
    GoogleUrl resolved(file_root, ref);
    expect_reparses(resolved, static_cast<int>(ref.size()));
    EXPECT_EQ(!IsAda(), resolved.IsAnyValid()) << ref.size();
  }
  // A long path, query or opaque URL is not a long host.
  EXPECT_TRUE(GoogleUrl(StrCat("http://a.com/", ascii_long)).IsWebValid());
  EXPECT_TRUE(GoogleUrl(StrCat("http://a.com/?", ascii_long)).IsWebValid());
  EXPECT_TRUE(GoogleUrl(StrCat("data:text/plain,", ascii_long))
                  .IsWebOrDataValid());
  EXPECT_TRUE(GoogleUrl(base, ascii_long).IsWebValid());
}

TEST_P(GoogleUrlTest, SwapAndResetKeepBackendState) {
  GoogleUrl a("http://a.com/x");
  GoogleUrl b("not a url");
  a.Swap(&b);
  EXPECT_FALSE(a.IsWebValid());
  EXPECT_TRUE(b.IsWebValid());
  EXPECT_STREQ("http://a.com/x", b.Spec());
  a.Reset(b);
  EXPECT_TRUE(a.IsWebValid());
  EXPECT_TRUE(a == b);
  a.Clear();
  EXPECT_TRUE(a.is_empty());
  EXPECT_TRUE(a != b);
}

// The build links exactly one parser into GoogleUrl, and this test binary
// links both: switching between them must not leak into URLs made before.
TEST(GoogleUrlBackendTest, UrlKeepsItsParser) {
  GoogleUrl* on_gurl;
  {
    ScopedUrlBackendForTesting gurl(&kGurlUrlBackend);
    on_gurl = new GoogleUrl("http://a.com/d/p.html");
  }
  ScopedUrlBackendForTesting ada(&kAdaUrlBackend);
  GoogleUrl resolved(*on_gurl, "x|y.css");
  EXPECT_EQ("http://a.com/d/x%7Cy.css", resolved.Spec());
  delete on_gurl;
  EXPECT_EQ("http://a.com/d/x|y.css",
            GoogleUrl("http://a.com/d/x|y.css").Spec());
}

}  // namespace net_instaweb

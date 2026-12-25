// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/inplace_url_agreement.h"

#include "base/logging.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {
namespace {

const char kHost[] = "www.example.com";

// The server's reading is the decoded, normalized path; the module's is the
// canonical, escaped path.  An ordinary path reads the same both ways.
TEST(InPlaceUrlAgreementTest, PlainPathIsOptimizedInPlace) {
  EXPECT_TRUE(InPlaceUrlAgrees("/styles/site.css", kHost, "/styles/site.css",
                               kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/images/Puzzle.jpg", kHost,
                               "/images/Puzzle.jpg", kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/", kHost, "/", kHost, true));
  EXPECT_TRUE(
      InPlaceUrlAgrees("/a+b/c.d.js", kHost, "/a+b/c.d.js", kHost, true));
}

// The server decodes a percent-encoded space or a UTF-8 character; the
// module keeps the escapes.  Both still name the same file.
TEST(InPlaceUrlAgreementTest, PercentEncodedPathIsOptimizedInPlace) {
  EXPECT_TRUE(InPlaceUrlAgrees("/images/a b.png", kHost, "/images/a%20b.png",
                               kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/caf\xC3\xA9/menu.css", kHost,
                               "/caf%C3%A9/menu.css", kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/\xE6\x97\xA5\xE6\x9C\xAC.js", kHost,
                               "/%E6%97%A5%E6%9C%AC.js", kHost, true));
  // Reserved characters the module keeps escaped and the server decodes.
  EXPECT_TRUE(InPlaceUrlAgrees("/100%.css", kHost, "/100%25.css", kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/q?.css", kHost, "/q%3F.css", kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/a\"b.css", kHost, "/a%22b.css", kHost, true));
}

// A query string takes no part in the decision: both readings are paths
// without their query, and the same path with any query is the same path.
TEST(InPlaceUrlAgreementTest, PathWithQueryStringIsOptimizedInPlace) {
  EXPECT_TRUE(InPlaceUrlAgrees("/styles/site.css", kHost, "/styles/site.css",
                               kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/images/a b.png", kHost, "/images/a%20b.png",
                               kHost, true));
}

// A separator the module reads into the path and the server does not, or a
// dot segment the server resolves and the module does not: different paths,
// left to the server.
TEST(InPlaceUrlAgreementTest, PathTheServerReadsDifferentlyIsLeftToIt) {
  EXPECT_FALSE(InPlaceUrlAgrees("/a\\b.css", kHost, "/a/b.css", kHost, true));
  EXPECT_FALSE(InPlaceUrlAgrees("/b.css", kHost, "/x/b.css", kHost, true));
  EXPECT_FALSE(
      InPlaceUrlAgrees("/b.css", kHost, "/a%2F..%2Fb.css", kHost, true));
  EXPECT_FALSE(InPlaceUrlAgrees("/a/b.css", kHost, "/a/B.css", kHost, true));
  EXPECT_FALSE(InPlaceUrlAgrees("", kHost, "/a.css", kHost, true));
}

// The server merges runs of slashes (merge_slashes, on by default) and the
// module keeps them; with the server's setting known, the module's decoded
// path is merged the same way, and the two readings agree.  Off, they do not.
// A slash run ahead of a dot segment reads differently either way: the server
// merges before it resolves the segment, the module resolves it first.
TEST(InPlaceUrlAgreementTest, SlashRunsAreMergedAsTheServerMergesThem) {
  EXPECT_TRUE(InPlaceUrlAgrees("/a/b.css", kHost, "/a//b.css", kHost, true));
  EXPECT_TRUE(
      InPlaceUrlAgrees("/a/b.css", kHost, "/a%2F%2Fb.css", kHost, true));
  EXPECT_TRUE(InPlaceUrlAgrees("/a/b/", kHost, "//a///b//", kHost, true));
  EXPECT_FALSE(InPlaceUrlAgrees("/a/b.css", kHost, "/a//b.css", kHost, false));
  EXPECT_FALSE(InPlaceUrlAgrees("/b.css", kHost, "/a/b.css", kHost, true));
  EXPECT_FALSE(InPlaceUrlAgrees("/b.css", kHost, "/a/b.css", kHost, false));
}

// An escaped slash is a separator to the server and an ordinary escape to
// the module; decoded, both name the same bytes, and the module's key keeps
// the spelling apart from the slash spelling.
TEST(InPlaceUrlAgreementTest, EscapedSlashReadsAlikeOnceDecoded) {
  EXPECT_TRUE(InPlaceUrlAgrees("/a/b.css", kHost, "/a%2Fb.css", kHost, true));
}

// The server matches its server blocks on the host bytes as sent; the module
// decodes and normalizes the host.  A host that reads differently is left to
// the server, in whatever block it chose.
TEST(InPlaceUrlAgreementTest, HostTheServerReadsDifferentlyIsLeftToIt) {
  EXPECT_FALSE(InPlaceUrlAgrees("/a.css", "st%61tic.example.com", "/a.css",
                                "static.example.com", true));
  EXPECT_FALSE(
      InPlaceUrlAgrees("/a.css", "0x7f000001", "/a.css", "127.0.0.1", true));
  EXPECT_FALSE(InPlaceUrlAgrees("/a.css", "a.example.com", "/a.css",
                                "b.example.com", true));
  EXPECT_FALSE(InPlaceUrlAgrees("/a.css", "", "/a.css", kHost, true));
}

TEST(InPlaceUrlAgreementTest, HostCaseDoesNotMatter) {
  EXPECT_TRUE(
      InPlaceUrlAgrees("/a.css", "WWW.Example.com", "/a.css", kHost, true));
}

TEST(InPlaceUrlAgreementTest, LiteralAddressHostsAgree) {
  EXPECT_TRUE(
      InPlaceUrlAgrees("/a.css", "127.0.0.1", "/a.css", "127.0.0.1", true));
  EXPECT_TRUE(InPlaceUrlAgrees("/a.css", "[::1]", "/a.css", "[::1]", true));
}

// --- Apache's reading ------------------------------------------------------
//
// The Apache port compares httpd's request->uri at translate_name time with
// the path of the URL the module parsed from the raw request line.  httpd
// percent-decodes the path, resolves dot segments and, unless MergeSlashes
// is off, merges runs of slashes; it keeps a backslash as an ordinary byte.
// Each case below gives the raw path of the request line, the request->uri
// httpd derives from it, and the MergeSlashes setting; the module's side is
// the module's own parse of that raw path.

struct ApacheReading {
  const char* raw_path;   // as sent on the request line
  const char* httpd_uri;  // request->uri at translate_name time
  bool merge_slashes;     // MergeSlashes for the server
};

bool ApacheAgrees(const ApacheReading& reading, StringPiece httpd_host,
                  StringPiece request_host) {
  GoogleUrl url(StrCat("http://", request_host, reading.raw_path));
  CHECK(url.IsWebValid()) << reading.raw_path;
  return InPlaceUrlAgrees(reading.httpd_uri, httpd_host, url.PathSansQuery(),
                          url.Host(), reading.merge_slashes);
}

TEST(InPlaceUrlAgreementTest, ApachePlainAndEncodedPathsAreOptimizedInPlace) {
  const ApacheReading kAlike[] = {
      {"/styles/site.css", "/styles/site.css", true},
      {"/styles/site.css?v=2", "/styles/site.css", true},
      {"/styles/%73ite.css", "/styles/site.css", true},
      {"/styles/a%20b.css", "/styles/a b.css", true},
      {"/caf%C3%A9/menu.css", "/caf\xC3\xA9/menu.css", true},
      {"/styles/a%5Cb.css", "/styles/a\\b.css", true},
  };
  for (const ApacheReading& reading : kAlike) {
    EXPECT_TRUE(ApacheAgrees(reading, kHost, kHost)) << reading.raw_path;
  }
}

TEST(InPlaceUrlAgreementTest, ApacheDotSegmentsAreResolvedAlike) {
  const ApacheReading kAlike[] = {
      {"/styles/../site.css", "/site.css", true},
      {"/styles/./site.css", "/styles/site.css", true},
      {"/styles/%2e%2e/site.css", "/site.css", true},
      {"/a/b/../../styles/site.css", "/styles/site.css", false},
  };
  for (const ApacheReading& reading : kAlike) {
    EXPECT_TRUE(ApacheAgrees(reading, kHost, kHost)) << reading.raw_path;
  }
}

TEST(InPlaceUrlAgreementTest, ApacheSlashRunsFollowMergeSlashes) {
  // MergeSlashes on (httpd's default): httpd merges, and so does the
  // comparison.
  EXPECT_TRUE(ApacheAgrees({"/styles//site.css", "/styles/site.css", true},
                           kHost, kHost));
  EXPECT_TRUE(ApacheAgrees({"//styles///site.css", "/styles/site.css", true},
                           kHost, kHost));
  // MergeSlashes off: httpd keeps the run, and so does the comparison.
  EXPECT_TRUE(ApacheAgrees({"/styles//site.css", "/styles//site.css", false},
                           kHost, kHost));
  // A comparison that merged where httpd did not, or the other way round,
  // would name different paths.
  EXPECT_FALSE(ApacheAgrees({"/styles//site.css", "/styles//site.css", true},
                            kHost, kHost));
  EXPECT_FALSE(ApacheAgrees({"/styles//site.css", "/styles/site.css", false},
                            kHost, kHost));
}

TEST(InPlaceUrlAgreementTest, ApacheSeparatorReadDifferentlyIsLeftToApache) {
  // httpd keeps a backslash as a byte of the path; the module reads it as a
  // separator.  Different paths: the request is left to Apache.
  const ApacheReading kDifferent[] = {
      {"/styles\\site.css", "/styles\\site.css", true},
      {"/members\\..\\styles/site.css", "/members\\..\\styles/site.css", true},
      {"/styles/sub\\site.css", "/styles/sub\\site.css", false},
  };
  for (const ApacheReading& reading : kDifferent) {
    EXPECT_FALSE(ApacheAgrees(reading, kHost, kHost)) << reading.raw_path;
  }
}

TEST(InPlaceUrlAgreementTest, ApacheHostCaseDoesNotMatter) {
  // httpd lowercases the host it matched; the module's URL host is
  // lowercased too, whatever case the request carried.
  const ApacheReading kPlain = {"/styles/site.css", "/styles/site.css", true};
  EXPECT_TRUE(ApacheAgrees(kPlain, "www.example.com", "WWW.Example.COM"));
  EXPECT_TRUE(ApacheAgrees(kPlain, "WWW.EXAMPLE.COM", "www.example.com"));
  EXPECT_TRUE(ApacheAgrees(kPlain, "[::1]", "[::1]"));
  EXPECT_FALSE(ApacheAgrees(kPlain, "www.example.com", "static.example.com"));
}

// --- The request target as sent ------------------------------------------
//
// A server may forward the request target to an origin as it was sent, so
// the module's key must name one spelling only: the target's own path must
// already be the module's canonical path.  Each case is a request target; the
// module's side is its own parse of that target.

bool RawPathIsCanonical(StringPiece target) {
  GoogleUrl url(StrCat("http://", kHost, target));
  CHECK(url.IsWebValid()) << target;
  return InPlaceRawPathIsCanonical(target, url.PathSansQuery());
}

bool RawTargetIsCanonical(StringPiece target) {
  GoogleUrl url(StrCat("http://", kHost, target));
  CHECK(url.IsWebValid()) << target;
  return InPlaceRawTargetIsCanonical(target, url);
}

TEST(InPlaceRequestTargetPathTest, OriginAndAbsoluteForm) {
  EXPECT_EQ("/a/b.css", InPlaceRequestTargetPath("/a/b.css"));
  EXPECT_EQ("/a/b.css", InPlaceRequestTargetPath("/a/b.css?x=1?y"));
  EXPECT_EQ("/", InPlaceRequestTargetPath("/?x"));
  EXPECT_EQ("/a/b.css",
            InPlaceRequestTargetPath("http://www.example.com/a/b.css?x"));
  EXPECT_EQ("/", InPlaceRequestTargetPath("https://www.example.com:8443/"));
  EXPECT_EQ("", InPlaceRequestTargetPath("http://www.example.com"));
  EXPECT_EQ("", InPlaceRequestTargetPath("http://www.example.com?/a"));
  EXPECT_EQ("", InPlaceRequestTargetPath("*"));
  EXPECT_EQ("", InPlaceRequestTargetPath(""));
  EXPECT_EQ("", InPlaceRequestTargetPath("?a=/b"));
}

TEST(InPlaceRawPathIsCanonicalTest, TheCanonicalSpellingIsInPlace) {
  const char* const kCanonical[] = {
      "/",
      "/a.css",
      "/a.css?x=1",
      "/a.css?x=%41&y=<z>",  // the query takes no part
      "/a+b.css",
      "/a%20b.css",
      "/caf%C3%A9.css",
      "/a%23b.css",
      "/a%3Fb.css",
      "/100%25.css",
      "/a%2Fb.css",
      "/a//b.css",
      "/a%5Cb.css",
      // Escaped unreserved characters stay escaped in the module's URL: the
      // spelling is a key of its own.
      "/%61.css",
      "/%7Ea.css",
      "/a%2Db.css",
      "/a%5Fb.css",
  };
  for (const char* target : kCanonical) {
    EXPECT_TRUE(RawPathIsCanonical(target)) << target;
  }
  EXPECT_TRUE(
      InPlaceRawPathIsCanonical("http://www.example.com/a.css?x", "/a.css"));
}

TEST(InPlaceRawPathIsCanonicalTest, AnotherSpellingIsLeftToTheServer) {
  const char* const kOther[] = {
      // Dot segments, plain and escaped.
      "/x/../a.css",
      "/x/%2e%2e/a.css",
      "/x/%2E%2E/a.css",
      "/x/.%2e/a.css",
      "/./a.css",
      "/x/%2e/a.css",
      "/x/..",
      // A backslash, which the module reads as a slash.
      "/x\\a.css",
      "/x\\..\\a.css",
      // A fragment, which the module drops.
      "/a.css#f",
      "/a.css#f?x",
      "/a.css?x#f",
      "/a.css?cb=a#b",
      // Bytes the module escapes.
      "/a b.css",
      "/a\"b.css",
      "/a<b>.css",
      "/caf\xC3\xA9.css",
      "/a\x7F.css",
  };
  for (const char* target : kOther) {
    EXPECT_FALSE(RawPathIsCanonical(target)) << target;
  }
  // An escaped dot inside a segment: googleurl decodes it, so the target is
  // another spelling; ada keeps it, so the target is its own canonical form
  // and names only itself (class pct2e-in-segment).
  EXPECT_EQ(UrlBackendIsAda(), RawPathIsCanonical("/a%2Ecss"));
  // Control bytes: the module's URL escapes or drops them.
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/a\x01.css", "/a%01.css"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/a\t.css", "/a.css"));
  EXPECT_FALSE(
      InPlaceRawPathIsCanonical(StringPiece("/a\0.css", 7), "/a%00.css"));
  // No path to compare.
  EXPECT_FALSE(InPlaceRawPathIsCanonical("", "/"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("*", "/"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("http://www.example.com", "/"));
}

TEST(InPlaceRawTargetIsCanonicalTest, PathAndQueryAreTheModulesOwn) {
  EXPECT_TRUE(RawTargetIsCanonical("/a.css"));
  EXPECT_TRUE(RawTargetIsCanonical("/a.css?v=1"));
  EXPECT_TRUE(RawTargetIsCanonical("/a.css?v=%41&w"));
  EXPECT_TRUE(RawTargetIsCanonical("/a%20b.css"));
  EXPECT_TRUE(RawTargetIsCanonical("/a//b.css"));
  EXPECT_TRUE(RawTargetIsCanonical("/"));

  EXPECT_FALSE(RawTargetIsCanonical("/other/../static/a.css"));
  EXPECT_FALSE(RawTargetIsCanonical("/other/%2e%2e/static/a.css"));
  EXPECT_FALSE(RawTargetIsCanonical("/static\\a.css"));
  EXPECT_TRUE(RawTargetIsCanonical("/static/%61.css"));
  // Class pct2e-in-segment, as above.
  EXPECT_EQ(UrlBackendIsAda(), RawTargetIsCanonical("/static/a%2Ecss"));
  EXPECT_FALSE(RawTargetIsCanonical("/static/a.css#f"));
  EXPECT_FALSE(RawTargetIsCanonical("/static/a.css?x#f"));
  EXPECT_FALSE(RawTargetIsCanonical("/a.css?x=<y>"));
  EXPECT_FALSE(RawTargetIsCanonical("/a.css?x=\"y\""));
  EXPECT_FALSE(RawTargetIsCanonical("/a.css?x y"));
  EXPECT_FALSE(RawTargetIsCanonical("/a.css?\xC3\xA9"));
  // Origin form only.
  EXPECT_FALSE(
      InPlaceRawTargetIsCanonical("http://www.example.com/a.css",
                                  GoogleUrl("http://www.example.com/a.css")));
  EXPECT_FALSE(
      InPlaceRawTargetIsCanonical("", GoogleUrl("http://www.example.com/")));
  EXPECT_FALSE(InPlaceRawTargetIsCanonical("/a.css", GoogleUrl("not a url")));
}

// --- The Host header -------------------------------------------------------
//
// The header agrees when it names the host of the module's URL, with or
// without a port.

TEST(InPlaceHostHeaderAgreesTest, AHeaderNamingTheKeyedHostAgrees) {
  EXPECT_TRUE(InPlaceHostHeaderAgrees("www.example.com", kHost));
  EXPECT_TRUE(InPlaceHostHeaderAgrees("www.example.com:8080", kHost));
  EXPECT_TRUE(InPlaceHostHeaderAgrees("www.example.com:", kHost));
  EXPECT_TRUE(InPlaceHostHeaderAgrees("127.0.0.1:8080", "127.0.0.1"));
  EXPECT_TRUE(InPlaceHostHeaderAgrees("[::1]", "[::1]"));
  EXPECT_TRUE(InPlaceHostHeaderAgrees("[::1]:8080", "[::1]"));
}

// A header naming another host disagrees.
TEST(InPlaceHostHeaderAgreesTest, AHeaderNamingAnotherHostDisagrees) {
  const char kShop[] = "shop.example.com";
  EXPECT_FALSE(InPlaceHostHeaderAgrees("blog.example.com", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("blog.example.com:80", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("example.com", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("shop.example.com.blog.test", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("blog.shop.example.com", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees(":80", kShop));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("[::2]", "[::1]"));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("[::2]:8080", "[::1]"));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com", ""));
}

// Another spelling of the host (case, a trailing dot) disagrees.
TEST(InPlaceHostHeaderAgreesTest, AHeaderSpelledDifferentlyDisagrees) {
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com.", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com.:8080", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("WWW.Example.COM", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.Example.com:8080", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("[::A]", "[::a]"));
}

// Only ':' and digits may follow the host.
TEST(InPlaceHostHeaderAgreesTest, OtherTextAfterTheHostDisagrees) {
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com:http", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com:80:80", kHost));
  EXPECT_FALSE(
      InPlaceHostHeaderAgrees("www.example.com:80@other.example.com", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com:80/", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("www.example.com:-80", kHost));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("[::1]8080", "[::1]"));
  EXPECT_FALSE(InPlaceHostHeaderAgrees("[::1]:80:80", "[::1]"));
}

// --- The query a response is recorded under ----------------------------------
//
// The query agrees only when it is the record URL's query byte for byte.

TEST(InPlaceQueryAgreesTest, TheServersOwnQueryAgrees) {
  EXPECT_TRUE(InPlaceQueryAgrees("", GoogleUrl("http://www.example.com/a.js")));
  EXPECT_TRUE(
      InPlaceQueryAgrees("", GoogleUrl("http://www.example.com/a.js?")));
  EXPECT_TRUE(
      InPlaceQueryAgrees("v=1", GoogleUrl("http://www.example.com/a.js?v=1")));
  EXPECT_TRUE(InPlaceQueryAgrees(
      "a=%41&b", GoogleUrl("http://www.example.com/a.js?a=%41&b")));
}

TEST(InPlaceQueryAgreesTest, AShortenedOrRespelledQueryDisagrees) {
  const GoogleUrl key("http://www.example.com/a.js?cb=f");
  EXPECT_FALSE(InPlaceQueryAgrees("cb=f&PageSpeed=noscript", key));
  EXPECT_FALSE(InPlaceQueryAgrees("cb=f&cb=g", key));
  EXPECT_FALSE(InPlaceQueryAgrees("PageSpeedNoop=1&cb=f", key));
  EXPECT_FALSE(InPlaceQueryAgrees("cb=f&", key));
  EXPECT_FALSE(InPlaceQueryAgrees("cb=g", key));
  EXPECT_FALSE(
      InPlaceQueryAgrees("cb=f", GoogleUrl("http://www.example.com/a.js")));
  EXPECT_FALSE(
      InPlaceQueryAgrees("", GoogleUrl("http://www.example.com/a.js?cb=f")));
  // Byte for byte: an escaped spelling is a different query.
  EXPECT_FALSE(InPlaceQueryAgrees(
      "q=\"x\"", GoogleUrl("http://www.example.com/a.js?q=\"x\"")));
  EXPECT_FALSE(InPlaceQueryAgrees("cb=f", GoogleUrl("not a url")));
}

// The spellings whose canonical form differs between the two URL parsers,
// and those it does not.  Whatever the parser, a target is in place only when
// it is byte for byte the path the module keys on, so each key names one
// spelling; the rows show which spellings that is on each parser.  nginx and
// Envoy use these two checks as they are; Apache and IIS have their own rows.
TEST(InPlaceRawPathIsCanonicalTest, ParserDependentSpellings) {
  const struct {
    const char* target;
    bool canonical_on_gurl;
    bool canonical_on_ada;
  } kRows[] = {
      // pipe-in-path: googleurl writes "%7C", ada keeps '|'.
      {"/a|b.css", false, true},
      {"/a%7Cb.css", true, true},
      {"/a%7cb.css", true, true},
      // pct2e-in-segment: googleurl decodes, ada keeps.
      {"/a%2eb.css", false, true},
      {"/a%2Eb.css", false, true},
      {"/a.b.css", true, true},
      // A whole escaped dot segment is resolved by both.
      {"/x/%2e/a.css", false, false},
      {"/x/%2E%2E/a.css", false, false},
      {"/x/.%2e/a.css", false, false},
      {"/x/../a.css", false, false},
      // A backslash is a separator to both.
      {"/x\\a.css", false, false},
      {"/x%5Ca.css", true, true},
  };
  for (const auto& row : kRows) {
    const bool want =
        UrlBackendIsAda() ? row.canonical_on_ada : row.canonical_on_gurl;
    EXPECT_EQ(want, RawPathIsCanonical(row.target)) << row.target;
    EXPECT_EQ(want, RawTargetIsCanonical(row.target)) << row.target;
    // Every target in place is the module's own path, byte for byte.
    GoogleUrl url(StrCat("http://", kHost, row.target));
    if (RawPathIsCanonical(row.target)) {
      EXPECT_EQ(row.target, url.PathSansQuery()) << row.target;
    }
  }
}

bool PathReadsAlike(StringPiece target) {
  GoogleUrl url(target[0] == '/' ? StrCat("http://", kHost, target)
                                 : target.as_string());
  EXPECT_TRUE(url.IsWebValid()) << target;
  return RequestPathReadsAlike(target, url.PathSansQuery());
}

TEST(RequestPathReadsAlikeTest, OrdinarySpellings) {
  for (const char* target : {"/",
                             "/a.css",
                             "/a/b/",
                             "/a.css?x=/../y",
                             "/a%20b.css",
                             "/%61.css",
                             "/caf%C3%A9.js",
                             "/a|b.css",
                             "/a%7Cb.css",
                             "//a///b.css",
                             "/a%2Fb.css",
                             "/x/../a.css",
                             "/x/./a.css",
                             "/x/%2e%2e/a.css",
                             "/x/..",
                             "/x/.",
                             "/a,20b.css+c.css.pagespeed.cc.HASH.css",
                             "/a..b/c...css",
                             "http://www.example.com/a.css",
                             "http://www.example.com"}) {
    EXPECT_TRUE(PathReadsAlike(target)) << target;
  }
}

TEST(RequestPathReadsAlikeTest, SpellingsThatTheTwoReadApart) {
  for (const char* target :
       {"/a\\b.css", "/x\\..\\a.css", "/x/..\\a.css", "/x%2F..%2Fa.css",
        "/x%2F..%2Fa.css.pagespeed.ce.HASH.css", "/a%2F.%2Fb.css",
        "/a.css#/../b.css"}) {
    EXPECT_FALSE(PathReadsAlike(target)) << target;
  }
}

// Only a broken comparison would put another spelling in place: the rows
// above fail against one that decodes before comparing.
TEST(InPlaceRawPathIsCanonicalTest, TheComparisonIsByteForByte) {
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/a%2Ecss", "/a.css"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/a|b.css", "/a%7Cb.css"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/a%7Cb.css", "/a|b.css"));
  EXPECT_FALSE(InPlaceRawPathIsCanonical("/A.css", "/a.css"));
}

}  // namespace
}  // namespace net_instaweb

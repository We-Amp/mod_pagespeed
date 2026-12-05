// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// The IIS port optimizes a request in place only when the path IIS routes it
// on (HTTP.sys's decoded CookedUrl.pAbsPath) and the module's parse of the
// request URL name the same path.  The decision is tested on the readings
// IIS produces; the call sites sit behind the IIS runtime headers, so they
// are pinned by reading the port source as data, the idiom of
// iis_request_stage_pin_test.cc.

#include "pagespeed/iis/iis_inplace_url_agreement.h"

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {
namespace {

// IIS hands the module the decoded full URL; the module parses that string.
// `iis_path` is what IIS routes on for the same request.
bool Agrees(StringPiece iis_path, StringPiece decoded_full_url) {
  GoogleUrl url(decoded_full_url);
  CHECK(url.IsWebValid()) << decoded_full_url;
  return IisInPlaceUrlAgrees(iis_path, url.PathSansQuery());
}

TEST(IisInPlaceUrlAgreementTest, PlainPathsAreOptimizedInPlace) {
  EXPECT_TRUE(Agrees("/iua/site.css", "http://localhost/iua/site.css"));
  EXPECT_TRUE(Agrees("/iua/site.css", "http://localhost/iua/site.css?v=1"));
  EXPECT_TRUE(Agrees("/", "http://localhost/"));
  EXPECT_TRUE(Agrees("/a b.css", "http://localhost/a b.css"));
  EXPECT_TRUE(Agrees("/caf\xC3\xA9.css", "http://localhost/caf\xC3\xA9.css"));
}

TEST(IisInPlaceUrlAgreementTest, ADecodedQuestionMarkIsLeftToIis) {
  // IIS reads a path with a question mark in it; the module's parse reads
  // a query.  Different paths: left to IIS.
  EXPECT_FALSE(
      Agrees("/iua/site.css?v=1", "http://localhost/iua/site.css?v=1"));
  EXPECT_FALSE(Agrees("/iua/site.css?", "http://localhost/iua/site.css?"));
  EXPECT_FALSE(Agrees("/iua/a?b/c.css", "http://localhost/iua/a?b/c.css"));
}

TEST(IisInPlaceUrlAgreementTest, ADecodedHashIsLeftToIis) {
  // IIS reads a path with a hash in it; the module's parse reads a
  // fragment.  Different paths: left to IIS.
  EXPECT_FALSE(Agrees("/iua/x#y.css", "http://localhost/iua/x#y.css"));
}

TEST(IisInPlaceUrlAgreementTest, ADecodedPercentSign) {
  // IIS reads a path with a percent sign in it.  One that starts no escape
  // reads the same both ways; one that does is decoded a second time by the
  // module's parse and names another path.
  EXPECT_TRUE(Agrees("/iua/100%.css", "http://localhost/iua/100%.css"));
  EXPECT_FALSE(Agrees("/iua/a%41.css", "http://localhost/iua/a%41.css"));
  EXPECT_FALSE(Agrees("/iua/a%3Fb.css", "http://localhost/iua/a%3Fb.css"));
}

TEST(IisInPlaceUrlAgreementTest, CaseIsComparedAsIisComparesIt) {
  EXPECT_TRUE(Agrees("/iua/HELD.CSS", "http://localhost/iua/HELD.CSS"));
  EXPECT_TRUE(Agrees("/iua/held.css", "http://localhost/iua/HELD.CSS"));
  EXPECT_TRUE(Agrees("/IUA/held.css", "http://localhost/iua/held.css"));
  // Letters the module keeps escaped compare like the letters.
  EXPECT_TRUE(IisInPlaceUrlAgrees("/iua/held.css", "/iua/%48ELD.css"));
  // Beyond ASCII, bytes must match exactly.
  EXPECT_FALSE(Agrees("/caf\xC3\x89.css", "http://localhost/caf\xC3\xA9.css"));
}

TEST(IisInPlaceUrlAgreementTest, WindowsSpellingsOfOneFileReadAlike) {
  // A trailing dot or an 8.3 name is the spelling IIS routes on, and the
  // module's key is that same spelling.
  EXPECT_TRUE(Agrees("/iua/held.css.", "http://localhost/iua/held.css."));
  EXPECT_TRUE(Agrees("/iua/HELD~1.CSS", "http://localhost/iua/HELD~1.CSS"));
  // The module's parse drops a trailing space that IIS keeps.
  EXPECT_FALSE(Agrees("/iua/held.css ", "http://localhost/iua/held.css "));
}

TEST(IisInPlaceUrlAgreementTest, SeparatorsAndDotSegments) {
  // HTTP.sys turns a backslash into a slash and resolves dot segments before
  // IIS routes; the module's parse does the same.
  EXPECT_TRUE(Agrees("/iua/held.css", "http://localhost/iua/held.css"));
  // A path IIS reads with a backslash kept, or unresolved, is left to it.
  EXPECT_FALSE(Agrees("/iua\\held.css", "http://localhost/iua\\held.css"));
  EXPECT_FALSE(Agrees("/iua/../held.css", "http://localhost/iua/../held.css"));
  // IIS does not merge runs of slashes.
  EXPECT_TRUE(Agrees("/iua//held.css", "http://localhost/iua//held.css"));
  EXPECT_FALSE(IisInPlaceUrlAgrees("/iua/held.css", "/iua//held.css"));
}

TEST(IisInPlaceUrlAgreementTest, NoPathIsLeftToIis) {
  EXPECT_FALSE(IisInPlaceUrlAgrees("", "/iua/held.css"));
}

// IIS hands the module the decoded full URL, so the module's path is the
// canonical spelling of IIS's reading; the request target as sent must be
// that spelling too.  `raw_target` is what the client put on the request
// line, `decoded_full_url` what HTTP.sys made of it.
bool RequestAgrees(StringPiece iis_path, StringPiece raw_target,
                   StringPiece decoded_full_url) {
  GoogleUrl url(decoded_full_url);
  CHECK(url.IsWebValid()) << decoded_full_url;
  return IisInPlaceRequestAgrees(iis_path, raw_target, url.PathSansQuery());
}

TEST(IisInPlaceRequestAgreesTest, TheCanonicalSpellingIsOptimizedInPlace) {
  EXPECT_TRUE(RequestAgrees("/iua/site.css", "/iua/site.css",
                            "http://localhost/iua/site.css"));
  EXPECT_TRUE(RequestAgrees("/iua/site.css", "/iua/site.css?v=%41",
                            "http://localhost/iua/site.css?v=A"));
  EXPECT_TRUE(
      RequestAgrees("/a b.css", "/a%20b.css", "http://localhost/a b.css"));
  EXPECT_TRUE(RequestAgrees("/caf\xC3\xA9.css", "/caf%C3%A9.css",
                            "http://localhost/caf\xC3\xA9.css"));
  EXPECT_TRUE(RequestAgrees("/iua/site.css", "http://localhost/iua/site.css",
                            "http://localhost/iua/site.css"));
}

TEST(IisInPlaceRequestAgreesTest, AnotherSpellingOfThePathIsLeftToIis) {
  // HTTP.sys resolves the dot segment, decodes the escape, reads the
  // backslash as a separator; the module's URL is that cooked reading, so
  // the request line is the only place the spelling shows.
  EXPECT_FALSE(
      RequestAgrees("/app.js", "/x/../app.js", "http://localhost/app.js"));
  EXPECT_FALSE(
      RequestAgrees("/app.js", "/x/%2e%2e/app.js", "http://localhost/app.js"));
  EXPECT_FALSE(
      RequestAgrees("/app.js", "/%61pp.js", "http://localhost/app.js"));
  EXPECT_FALSE(RequestAgrees("/a/b.js", "/a\\b.js", "http://localhost/a/b.js"));
  EXPECT_FALSE(
      RequestAgrees("/app.js", "/app.js#frag", "http://localhost/app.js"));
  EXPECT_FALSE(RequestAgrees("/app.js", "/app.js?cb=a#frag",
                             "http://localhost/app.js?cb=a"));
  EXPECT_FALSE(
      RequestAgrees("/a/~b.js", "/a/%7Eb.js", "http://localhost/a/~b.js"));
  // No target at all.
  EXPECT_FALSE(RequestAgrees("/app.js", "", "http://localhost/app.js"));
  // And IIS's own reading still has to agree.
  EXPECT_FALSE(
      RequestAgrees("/other.js", "/app.js", "http://localhost/app.js"));
}

// The spellings whose canonical form differs between the two URL parsers
// (pipe-in-path, pct2e-in-segment).  HTTP.sys decodes the target before the
// module parses it, so an escaped dot never reaches the parser as one; the
// target must still be byte for byte the module's path.
TEST(IisInPlaceRequestAgreesTest, ParserDependentSpellings) {
  const struct {
    const char* iis_path;
    const char* raw_target;
    const char* decoded_full_url;
    bool in_place_on_gurl;
    bool in_place_on_ada;
  } kRows[] = {
      {"/a|b.js", "/a|b.js", "http://localhost/a|b.js", false, true},
      {"/a|b.js", "/a%7Cb.js", "http://localhost/a|b.js", true, false},
      {"/app.js", "/app%2Ejs", "http://localhost/app.js", false, false},
      {"/app.js", "/app%2ejs", "http://localhost/app.js", false, false},
      {"/a%2eb.js", "/a%252eb.js", "http://localhost/a%2eb.js", false, false},
      {"/app.js", "/x/%2E%2E/app.js", "http://localhost/app.js", false, false},
      {"/app.js", "/x/../app.js", "http://localhost/app.js", false, false},
      {"/a/b.js", "/a\\b.js", "http://localhost/a/b.js", false, false},
      {"/app.js", "/app.js", "http://localhost/app.js", true, true},
  };
  for (const auto& row : kRows) {
    const bool want =
        UrlBackendIsAda() ? row.in_place_on_ada : row.in_place_on_gurl;
    EXPECT_EQ(want, RequestAgrees(row.iis_path, row.raw_target,
                                  row.decoded_full_url))
        << row.raw_target;
  }
}

// A URL Rewrite rule that sends the request to another path, or keeps the
// path and changes the query -- for example from Accept-Language, as in
// {R:0}?lang=fr -- leaves IIS executing another URL; its response is not
// recorded for the URL.
TEST(IisInPlaceRecordUrlKeptTest, OnlyTheRoutedUrlIsRecorded) {
  EXPECT_TRUE(
      IisInPlaceRecordUrlKept("/iua/site.css", "", "/iua/site.css", ""));
  EXPECT_TRUE(IisInPlaceRecordUrlKept("/iua/site.css", "?v=1", "/iua/site.css",
                                      "?v=1"));
  EXPECT_TRUE(IisInPlaceRecordUrlKept("/a b.css", "", "/a b.css", ""));
  EXPECT_FALSE(
      IisInPlaceRecordUrlKept("/iua/site.css", "", "/de/iua/site.css", ""));
  EXPECT_FALSE(
      IisInPlaceRecordUrlKept("/iua/site.css", "", "/iua/alt/site.css", ""));
  EXPECT_FALSE(
      IisInPlaceRecordUrlKept("/iua/site.css", "", "/IUA/site.css", ""));
  // The query alone changed.
  EXPECT_FALSE(IisInPlaceRecordUrlKept("/iua/site.css", "", "/iua/site.css",
                                       "?lang=fr"));
  EXPECT_FALSE(IisInPlaceRecordUrlKept("/iua/site.css", "?v=1", "/iua/site.css",
                                       "?v=1&lang=fr"));
  EXPECT_FALSE(
      IisInPlaceRecordUrlKept("/iua/site.css", "?v=1", "/iua/site.css", ""));
  EXPECT_FALSE(IisInPlaceRecordUrlKept("", "", "", ""));
  EXPECT_FALSE(IisInPlaceRecordUrlKept("/iua/site.css", "", "", ""));
}

// The query kept at arrival is read back behind its prefix: a request
// without a query reads back as an empty query, never as one whose query was
// not kept.
TEST(IisPristineQueryTest, AnEmptyQueryIsNotAnUnsetOne) {
  std::wstring query = L"x";
  const std::wstring empty = L"q";
  ASSERT_TRUE(IisPristineQuery(empty.data(), empty.size(), &query));
  EXPECT_TRUE(query.empty());
  const std::wstring some = L"q?v=1";
  ASSERT_TRUE(IisPristineQuery(some.data(), some.size(), &query));
  EXPECT_EQ(L"?v=1", query);
  // Unset, or set by something other than this module.
  EXPECT_FALSE(IisPristineQuery(nullptr, 0, &query));
  const std::wstring none = L"";
  EXPECT_FALSE(IisPristineQuery(none.data(), none.size(), &query));
  const std::wstring other = L"?v=1";
  EXPECT_FALSE(IisPristineQuery(other.data(), other.size(), &query));
  // A query-less request still records when IIS executes it as routed.
  ASSERT_TRUE(IisPristineQuery(empty.data(), empty.size(), &query));
  EXPECT_TRUE(
      IisInPlaceRecordUrlKept("/iua/site.css", "", "/iua/site.css", ""));
}

// The site answers for the Host header; the module keys the URL on the host
// HTTP.sys hands it.  Only a Host header naming that host, with or without
// a port, is optimized in place.
bool HostAgrees(const char* host_header, StringPiece decoded_full_url) {
  GoogleUrl url(decoded_full_url);
  CHECK(url.IsWebValid()) << decoded_full_url;
  return IisInPlaceHostAgrees(host_header, url.Host());
}

TEST(IisInPlaceHostAgreesTest, OnlyAHostHeaderNamingTheKeyedHostAgrees) {
  EXPECT_TRUE(HostAgrees("www.example.com", "http://www.example.com/a.js"));
  EXPECT_TRUE(
      HostAgrees("www.example.com:8080", "http://www.example.com:8080/a.js"));
  EXPECT_TRUE(HostAgrees("[::1]:8080", "http://[::1]:8080/a.js"));
  EXPECT_TRUE(HostAgrees("127.0.0.1", "http://127.0.0.1/a.js"));
  EXPECT_FALSE(HostAgrees("other.example.com", "http://www.example.com/a.js"));
  EXPECT_FALSE(
      HostAgrees("other.example.com:80", "http://www.example.com/a.js"));
  EXPECT_FALSE(HostAgrees("www.example.com.", "http://www.example.com/a.js"));
  EXPECT_FALSE(HostAgrees("WWW.EXAMPLE.COM", "http://www.example.com/a.js"));
  EXPECT_FALSE(
      HostAgrees("www.example.com.net", "http://www.example.com/a.js"));
  EXPECT_FALSE(
      HostAgrees("www.example.com:80x", "http://www.example.com/a.js"));
}

TEST(IisInPlaceHostAgreesTest, ARequestWithoutAHostHeaderIsLeftToIis) {
  EXPECT_FALSE(HostAgrees(nullptr, "http://www.example.com/a.js"));
  EXPECT_FALSE(HostAgrees("", "http://www.example.com/a.js"));
}

// --- Wiring pins ----------------------------------------------------------

GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

TEST(IisInPlaceUrlAgreementWiringTest, ThePathIsKeptBesideThePristineUrl) {
  const GoogleString cc = ReadStrippedSource("dll_main.cc");
  const size_t url = cc.find("\"X-PRISTINE-URL\",url);");
  ASSERT_NE(GoogleString::npos, url);
  const size_t path =
      cc.find("SetServerVariable(\"X-PRISTINE-PATH\",path.c_str());", url);
  ASSERT_NE(GoogleString::npos, path)
      << "the path IIS routes on is no longer kept beside the pristine URL";
  EXPECT_NE(
      GoogleString::npos,
      cc.find("SetServerVariable(\"X-PRISTINE-QUERY\",query.c_str());", path))
      << "the query IIS routes on is no longer kept beside the path";
  // Behind its prefix, so an empty query is not an unset one.
  EXPECT_NE(
      GoogleString::npos,
      cc.find("std::wstringquery(1,net_instaweb::kIisPristineQueryPrefix);",
              path));
  EXPECT_NE(GoogleString::npos,
            cc.substr(url, path - url).find("cooked.pAbsPath"));
}

TEST(IisInPlaceUrlAgreementWiringTest, EveryInPlacePathRequiresAgreement) {
  const GoogleString cc = ReadStrippedSource("iis_http_module.cpp");
  const size_t branch = cc.find(
      "elseif(options->in_place_rewriting_enabled()&&options->enabled()");
  ASSERT_NE(GoogleString::npos, branch)
      << "the in-place branch has moved; this pin needs updating";
  const size_t gate = cc.find(
      "if(!IisInPlaceUrlAgreesForRequest(pHttpContext,*innerContext->gurl(),"
      "&iis_path)){",
      branch);
  ASSERT_NE(GoogleString::npos, gate)
      << "the in-place branch no longer requires IIS and the module to read "
         "the path alike";
  EXPECT_NE(GoogleString::npos,
            cc.substr(gate, 300).find("returnRQ_NOTIFICATION_CONTINUE;"));
  // And the Host header has to name the host the module keys the URL on.
  const size_t host_gate = cc.find(
      "if(!IisInPlaceHostAgrees(pHttpContext->GetRequest()->GetHeader("
      "HttpHeaderHost),innerContext->gurl()->Host())){",
      branch);
  ASSERT_NE(GoogleString::npos, host_gate)
      << "the in-place branch no longer requires the Host header to name the "
         "keyed host";
  EXPECT_NE(GoogleString::npos,
            cc.substr(host_gate, 300).find("returnRQ_NOTIFICATION_CONTINUE;"));
  for (const char* step :
       {"ServeFromIisDaemonSubstrate(pHttpContext", "BuildDaemonRecordRequest(",
        "FetchInPlaceResource("}) {
    const size_t at = cc.find(step, branch);
    ASSERT_NE(GoogleString::npos, at) << step;
    EXPECT_LT(gate, at) << step << " runs before the agreement is checked";
    EXPECT_LT(host_gate, at) << step << " runs before the Host is checked";
  }
  // A response is recorded only while IIS executes the routed path.
  const size_t refuse = cc.find(
      "if(innerContext->recorder()!=nullptr&&!IisInPlaceRecordAllowed("
      "pHttpContext)){innerContext->recorder()->Fail();");
  ASSERT_NE(GoogleString::npos, refuse)
      << "a response under a rewritten path is recorded again";
  const size_t feed = cc.find(
      "if(pProvider->GetHeadersBeingSent()&&innerContext->recorder()!="
      "nullptr)",
      refuse);
  EXPECT_NE(GoogleString::npos, feed);
  EXPECT_NE(GoogleString::npos,
            cc.find("returnIisInPlaceRecordUrlKept(IisRoutedPath(http_context),"
                    "routed_query_utf8,current_path,current_query);"));
  EXPECT_NE(GoogleString::npos,
            cc.find("GetServerVariable(\"X-PRISTINE-QUERY\",&routed_query,"
                    "&routed_query_len))"));
  EXPECT_NE(GoogleString::npos,
            cc.find("!IisPristineQuery(routed_query,wcslen(routed_query),"
                    "&routed_query_wide)"));
  // The request target as sent is part of the decision.
  EXPECT_NE(GoogleString::npos,
            cc.find("IisInPlaceRequestAgrees(*iis_path,IisSentTarget("
                    "http_context),url.PathSansQuery())"))
      << "the in-place agreement no longer reads the request target as sent";
  EXPECT_NE(GoogleString::npos,
            cc.find("GetServerVariable(kIisPristineTargetVariable,&pristine,"
                    "&pristine_length))&&IisPristineTarget(pristine,"
                    "pristine_length,&target)"));
  // The decision is made on IIS's own path, kept before any module could
  // change the request.
  EXPECT_NE(GoogleString::npos,
            cc.find("GetServerVariable(\"X-PRISTINE-PATH\",&wide,&wide_len)"));
}

}  // namespace
}  // namespace net_instaweb

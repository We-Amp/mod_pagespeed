// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_daemon_html.h"

#include <cstring>

#include "apr_buckets.h"  // NOLINT
#include "apr_pools.h"    // NOLINT
#include "apr_strings.h"  // NOLINT
#include "apr_tables.h"   // NOLINT
#include "pagespeed/kernel/http/http_names.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

int CountLines(void* rec, const char*, const char*) {
  ++*static_cast<int*>(rec);
  return 1;
}

int Lines(const apr_table_t* table) {
  int n = 0;
  apr_table_do(CountLines, &n, table, nullptr);
  return n;
}

class ApacheDaemonHtmlTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();
    memset(&request_, 0, sizeof(request_));
    MockApache::PrepareRequest(&request_);
    request_.err_headers_out = apr_table_make(request_.pool, 10);
    request_.notes = apr_table_make(request_.pool, 10);
  }

  void TearDown() override {
    MockApache::ActionsSinceLastCall();
    MockApache::CleanupRequest(&request_);
    MockApache::Terminate();
  }

  // What a server's own stages leave on a request before the handler.
  void Dirty() {
    apr_table_add(request_.headers_out, "Cache-Control", "public");
    apr_table_add(request_.headers_out, "Set-Cookie", "a=1");
    apr_table_add(request_.err_headers_out, "Cache-Control", "public");
    apr_table_add(request_.err_headers_out, "Strict-Transport-Security",
                  "max-age=1");
    request_.content_languages =
        apr_array_make(request_.pool, 1, sizeof(char*));
    *static_cast<const char**>(apr_array_push(request_.content_languages)) =
        "en";
    apr_table_setn(request_.notes, "no-etag", "1");
    apr_table_setn(request_.subprocess_env, "force-no-vary", "1");
  }

  const DaemonHtmlHeaderLines kOk = {
      {"Content-Type", "text/markdown; charset=utf-8"},
      {"Content-Length", "12"},
      {"Cache-Control", "private"},
      {"Vary", "Accept"},
      {"X-Robots-Tag", "noindex"},
      {"Age", "0"},
      {"ETag", "W/\"psm-0123\""}};
  const DaemonHtmlHeaderLines kNotModified = {{"ETag", "W/\"psm-0123\""},
                                              {"Cache-Control", "private"},
                                              {"Vary", "Accept"}};

  request_rec request_;
};

// Every table the server writes from carries the set and nothing else; the
// fields httpd writes headers from are cleared, and the type and length go
// through the request's own fields.
TEST_F(ApacheDaemonHtmlTest, TheSetReplacesEveryTable) {
  Dirty();
  MockApache::ActionsSinceLastCall();
  bool conflict = true;
  ApacheApplyMarkdownHeaders(&request_, kOk, &conflict);
  EXPECT_FALSE(conflict);
  EXPECT_EQ(0, Lines(request_.err_headers_out));
  // Five lines plus Content-Type (the mock's ap_set_content_type writes it).
  EXPECT_EQ(6, Lines(request_.headers_out));
  EXPECT_STREQ("private", apr_table_get(request_.headers_out, "Cache-Control"));
  EXPECT_EQ(nullptr, apr_table_get(request_.headers_out, "Set-Cookie"));
  EXPECT_EQ(nullptr, apr_table_get(request_.headers_out, "Content-Length"));
  EXPECT_EQ(nullptr, request_.content_languages);
  EXPECT_EQ(nullptr, request_.content_encoding);
  EXPECT_EQ(nullptr, apr_table_get(request_.notes, "no-etag"));
  EXPECT_EQ(nullptr, apr_table_get(request_.subprocess_env, "force-no-vary"));
  EXPECT_EQ(
      "ap_set_content_type(text/markdown; charset=utf-8) "
      "ap_set_content_length(12)",
      MockApache::ActionsSinceLastCall());
}

// A 304 names no type.
TEST_F(ApacheDaemonHtmlTest, ANotModifiedCarriesNoType) {
  request_.content_type = "text/html";
  bool conflict = true;
  ApacheApplyMarkdownHeaders(&request_, kNotModified, &conflict);
  EXPECT_FALSE(conflict);
  EXPECT_EQ(nullptr, request_.content_type);
  EXPECT_EQ(3, Lines(request_.headers_out));
}

// An encoding a later filter applied anyway is kept, so the body can still
// be read, and reported.
TEST_F(ApacheDaemonHtmlTest, AnEncodingFoundIsKeptAndReported) {
  apr_table_add(request_.headers_out, "Content-Encoding", "gzip");
  apr_table_add(request_.headers_out, "X-Filter", "1");
  bool conflict = false;
  ApacheApplyMarkdownHeaders(&request_, kOk, &conflict);
  EXPECT_TRUE(conflict);
  EXPECT_STREQ("gzip", apr_table_get(request_.headers_out, "Content-Encoding"));
  EXPECT_EQ(nullptr, apr_table_get(request_.headers_out, "X-Filter"));
}

// A coded copy's own Content-Encoding is the set's: written once, and the
// filter pass that finds it again reports no conflict.  Another coding found
// next to it still does.
TEST_F(ApacheDaemonHtmlTest, TheSetsOwnEncodingIsNoConflict) {
  DaemonHtmlHeaderLines coded = kOk;
  coded.insert(coded.begin() + 2, {"Content-Encoding", "br"});
  bool conflict = true;
  ApacheApplyMarkdownHeaders(&request_, coded, &conflict);
  EXPECT_FALSE(conflict);
  // The handler pass wrote it; the filter pass finds it and keeps one.
  ApacheApplyMarkdownHeaders(&request_, coded, &conflict);
  EXPECT_FALSE(conflict);
  int lines = 0;
  apr_table_do(
      [](void* rec, const char*, const char*) {
        ++*static_cast<int*>(rec);
        return 1;
      },
      &lines, request_.headers_out, "Content-Encoding", nullptr);
  EXPECT_EQ(1, lines);
  EXPECT_STREQ("br", apr_table_get(request_.headers_out, "Content-Encoding"));

  apr_table_add(request_.headers_out, "Content-Encoding", "gzip");
  ApacheApplyMarkdownHeaders(&request_, coded, &conflict);
  EXPECT_TRUE(conflict);
  // Both codings, in the order applied: the body is br, then gzip.
  EXPECT_STREQ("br, gzip",
               apr_table_get(request_.headers_out, "Content-Encoding"));

  // A stage that merged its coding into the copy's own line: kept whole,
  // never "br, br, gzip".
  apr_table_clear(request_.headers_out);
  apr_table_add(request_.headers_out, "Content-Encoding", "br, gzip");
  ApacheApplyMarkdownHeaders(&request_, coded, &conflict);
  EXPECT_TRUE(conflict);
  EXPECT_STREQ("br, gzip",
               apr_table_get(request_.headers_out, "Content-Encoding"));
}

// Only the request's filters below the protocol filters go; the Markdown
// header filter, the protocol filters and the connection's stay.
TEST_F(ApacheDaemonHtmlTest, OnlyContentFiltersAreRemoved) {
  ap_filter_rec_t recs[5] = {};
  const char* names[5] = {"INCLUDES", "DEFLATE",
                          kApacheMarkdownHeadersFilterName, "HTTP_HEADER",
                          "CORE"};
  const int types[5] = {AP_FTYPE_RESOURCE, AP_FTYPE_CONTENT_SET,
                        kApacheMarkdownHeadersFilterType, AP_FTYPE_PROTOCOL,
                        AP_FTYPE_NETWORK};
  ap_filter_t filters[5] = {};
  for (int i = 0; i < 5; ++i) {
    recs[i].name = names[i];
    recs[i].ftype = static_cast<ap_filter_type>(types[i]);
    filters[i].frec = &recs[i];
    filters[i].r = i < 4 ? &request_ : nullptr;
    filters[i].next = i < 4 ? &filters[i + 1] : nullptr;
  }
  request_.output_filters = &filters[0];
  MockApache::ActionsSinceLastCall();
  ApacheRemoveContentFilters(&request_);
  EXPECT_EQ(
      "ap_remove_output_filter(INCLUDES) ap_remove_output_filter(DEFLATE)",
      MockApache::ActionsSinceLastCall());
}

// A port that cannot emit leaves the compression setting as it found it.
TEST_F(ApacheDaemonHtmlTest, AFailedEmitUndoesNoCompress) {
  apr_table_setn(request_.subprocess_env, "no-gzip", "operator");
  ApacheDaemonHtmlInFlight in_flight;
  ApacheDaemonHtmlPort port(&request_, nullptr, &in_flight);
  port.MarkNoCompress();
  EXPECT_STREQ("1", apr_table_get(request_.subprocess_env, "no-gzip"));
  EXPECT_STREQ("1", apr_table_get(request_.subprocess_env, "no-brotli"));
  request_.sent_bodyct = 1;  // Something already went out.
  DaemonHtmlServeResult result;
  result.status = 200;
  result.headers = kOk;
  EXPECT_FALSE(port.ClearAndEmitAllowlisted(result, /*head=*/false));
  EXPECT_STREQ("operator", apr_table_get(request_.subprocess_env, "no-gzip"));
  EXPECT_EQ(nullptr, apr_table_get(request_.subprocess_env, "no-brotli"));
}

// Not a main request: never emitted.
TEST_F(ApacheDaemonHtmlTest, OnlyAMainRequestIsAnswered) {
  request_rec other = {};
  request_.prev = &other;
  EXPECT_FALSE(ApacheDaemonHtmlMainRequest(&request_));
  ApacheDaemonHtmlInFlight in_flight;
  ApacheDaemonHtmlPort port(&request_, nullptr, &in_flight);
  DaemonHtmlServeResult result;
  result.status = 200;
  result.headers = kOk;
  EXPECT_FALSE(port.ClearAndEmitAllowlisted(result, /*head=*/false));
  request_.prev = nullptr;
  request_.main = &other;
  EXPECT_FALSE(ApacheDaemonHtmlMainRequest(&request_));
}

// The stored page is replayed to the rewriter's own filter instance: the
// one added directly, or mod_filter's by-type harness for it, whatever the
// case of its registered name; another request's filter is never it.
TEST_F(ApacheDaemonHtmlTest, TheRewriterIsFoundByItsOwnName) {
  request_rec other = {};
  ap_filter_rec_t recs[4] = {};
  ap_filter_t filters[4] = {};
  const char* names[4] = {"includes", "bytype:mod_pagespeed_output_filter",
                          "DEFLATE", "HTTP_HEADER"};
  for (int i = 0; i < 4; ++i) {
    recs[i].name = names[i];
    filters[i].frec = &recs[i];
    filters[i].r = &request_;
    filters[i].next = i < 3 ? &filters[i + 1] : nullptr;
  }
  request_.output_filters = &filters[0];
  EXPECT_EQ(&filters[1], ApacheDaemonHtmlRewriterFilter(&request_));
  recs[1].name = "MOD_PAGESPEED_OUTPUT_FILTER";
  EXPECT_EQ(&filters[1], ApacheDaemonHtmlRewriterFilter(&request_));
  filters[1].r = &other;
  EXPECT_EQ(nullptr, ApacheDaemonHtmlRewriterFilter(&request_));
  filters[1].r = &request_;
  // An operator-named chain that holds it cannot be told apart.
  recs[1].name = "dhc_operator_chain";
  EXPECT_EQ(nullptr, ApacheDaemonHtmlRewriterFilter(&request_));
}

namespace {

DaemonHtmlServeResult StoredPage() {
  DaemonHtmlServeResult result;
  result.kind = DaemonHtmlServeResult::kAsOrigin;
  result.status = 200;
  result.suppress_recording = true;
  result.headers = {{"X-Frame-Options", "DENY"},
                    {"Cache-Control", "max-age=300"},
                    {"Content-Type", "text/html; charset=utf-8"},
                    {"Content-Length", "15"},
                    {"Age", "10"}};
  result.body = "<p>the page</p>";  // 15 bytes
  return result;
}

}  // namespace

// Without the rewriter's filter in the chain there is no answer from the
// stored page, and nothing of it is left on the request.
TEST_F(ApacheDaemonHtmlTest, NoRewriterNoAnswerAndNoMark) {
  ap_filter_rec_t rec = {};
  rec.name = "DEFLATE";
  ap_filter_t filter = {};
  filter.frec = &rec;
  filter.r = &request_;
  request_.output_filters = &filter;
  request_.content_type = "text/plain";
  ApacheDaemonHtmlInFlight in_flight;
  ApacheDaemonHtmlPort port(&request_, nullptr, &in_flight);
  EXPECT_TRUE(port.ServesAsOrigin());
  EXPECT_FALSE(port.EmitAsOrigin(StoredPage()));
  EXPECT_FALSE(ApacheDaemonHtmlServedFromCache(&request_));
  EXPECT_STREQ("text/plain", request_.content_type);
  EXPECT_EQ(nullptr, apr_table_get(request_.headers_out, "X-Frame-Options"));
  EXPECT_EQ(nullptr, apr_table_get(request_.headers_out, "Age"));
}

// With it, the request is marked first, the stored lines go into the
// response as a handler sets them, and the page goes down the chain.
TEST_F(ApacheDaemonHtmlTest, TheStoredPageGoesToTheRewriterMarked) {
  ap_filter_rec_t rec = {};
  rec.name = "BYTYPE:MOD_PAGESPEED_OUTPUT_FILTER";
  ap_filter_t filter = {};
  filter.frec = &rec;
  filter.r = &request_;
  request_.output_filters = &filter;
  conn_rec connection = {};
  connection.bucket_alloc = apr_bucket_alloc_create(request_.pool);
  request_.connection = &connection;
  ApacheDaemonHtmlInFlight in_flight;
  ApacheDaemonHtmlPort port(&request_, nullptr, &in_flight);
  MockApache::ActionsSinceLastCall();
  EXPECT_TRUE(port.EmitAsOrigin(StoredPage()));
  EXPECT_TRUE(ApacheDaemonHtmlServedFromCache(&request_));
  EXPECT_EQ(200, request_.status);
  EXPECT_STREQ("DENY", apr_table_get(request_.headers_out, "X-Frame-Options"));
  EXPECT_STREQ("max-age=300",
               apr_table_get(request_.headers_out, "Cache-Control"));
  EXPECT_STREQ("10", apr_table_get(request_.headers_out, "Age"));
  // No compression is turned off and no filter is removed.
  EXPECT_EQ(nullptr, apr_table_get(request_.subprocess_env, "no-gzip"));
  const GoogleString actions = MockApache::ActionsSinceLastCall();
  EXPECT_NE(GoogleString::npos,
            actions.find("ap_set_content_type(text/html; charset=utf-8)"))
      << actions;
  EXPECT_NE(GoogleString::npos, actions.find("ap_set_content_length(15)"))
      << actions;
  EXPECT_EQ(GoogleString::npos, actions.find("ap_remove_output_filter"))
      << actions;
  EXPECT_NE(GoogleString::npos, actions.find("<p>the page</p>")) << actions;
  request_.connection = nullptr;
}

namespace {

const char* client_verify = nullptr;

char* FakeSslVarLookup(apr_pool_t* pool, server_rec*, conn_rec*, request_rec*,
                       char* name) {
  EXPECT_STREQ("SSL_CLIENT_VERIFY", name);
  return client_verify == nullptr ? nullptr : apr_pstrdup(pool, client_verify);
}

}  // namespace

// A client certificate the connection presented is a credential, whatever
// mod_ssl made of it; no certificate, or no mod_ssl, is none.
TEST_F(ApacheDaemonHtmlTest, AClientCertificateIsACredential) {
  conn_rec connection = {};
  request_.connection = &connection;
  EXPECT_FALSE(ApacheDaemonHtmlClientCertificate(&request_));  // No mod_ssl.
  SetApacheDaemonHtmlSslVarLookupForTesting(FakeSslVarLookup);
  for (const char* verify : {"SUCCESS", "GENEROUS", "FAILED:unknown CA"}) {
    client_verify = verify;
    EXPECT_TRUE(ApacheDaemonHtmlClientCertificate(&request_)) << verify;
  }
  for (const char* verify : {"NONE", "", static_cast<const char*>(nullptr)}) {
    client_verify = verify;
    EXPECT_FALSE(ApacheDaemonHtmlClientCertificate(&request_));
  }
  SetApacheDaemonHtmlSslVarLookupForTesting(nullptr);
  client_verify = nullptr;
  request_.connection = nullptr;
}

// Only GET, HEAD, OPTIONS and TRACE are safe, compared case-sensitively.
TEST(ApacheDaemonHtmlUnsafeMethodTest, EveryOtherMethodIsUnsafe) {
  for (const char* safe : {"GET", "HEAD", "OPTIONS", "TRACE"}) {
    EXPECT_FALSE(ApacheDaemonHtmlUnsafeMethod(safe)) << safe;
  }
  for (const char* unsafe : {"POST", "PUT", "DELETE", "PATCH", "PROPFIND",
                             "FROB", "post", "get", ""}) {
    EXPECT_TRUE(ApacheDaemonHtmlUnsafeMethod(unsafe)) << unsafe;
  }
  EXPECT_TRUE(ApacheDaemonHtmlUnsafeMethod(nullptr));
}

// Every line is read, in order, and the first marker is kept.
TEST_F(ApacheDaemonHtmlTest, TheFirstAjaxMarkerIsKept) {
  apr_table_t* in = apr_table_make(request_.pool, 4);
  EXPECT_EQ("", ApacheDaemonHtmlAjaxMarker(in));
  EXPECT_EQ("", ApacheDaemonHtmlAjaxMarker(nullptr));
  apr_table_add(in, "X-Requested-With", "com.example.app");
  apr_table_add(in, "X-MicrosoftAjax", "");
  EXPECT_EQ("", ApacheDaemonHtmlAjaxMarker(in));
  apr_table_add(in, "x-requested-with", "XMLHttpRequest");
  apr_table_add(in, "X-Prototype-Version", "1.7");
  EXPECT_EQ("X-Requested-With", ApacheDaemonHtmlAjaxMarker(in));
}

// httpd joins repeated request lines into one value (headers_in is merged
// as the request is read): a marker among them is still found.
TEST_F(ApacheDaemonHtmlTest, AMarkerInAMergedLineIsFound) {
  apr_table_t* in = apr_table_make(request_.pool, 4);
  apr_table_merge(in, "X-Requested-With", "com.example.app");
  EXPECT_EQ("", ApacheDaemonHtmlAjaxMarker(in));
  apr_table_merge(in, "X-Requested-With", "XMLHttpRequest");
  EXPECT_STREQ("com.example.app, XMLHttpRequest",
               apr_table_get(in, "X-Requested-With"));
  EXPECT_EQ("X-Requested-With", ApacheDaemonHtmlAjaxMarker(in));
}

// The pass a request is read as: the main request, one vouched
// per-directory rewrite hop, or an internal request with its cause.
TEST(ApacheDaemonHtmlPassTest, OnlyOneRewriteHopIsVouched) {
  server_rec server = {};
  request_rec first = {};
  first.server = &server;
  first.status = HTTP_OK;
  first.handler = "redirect-handler";
  first.filename = const_cast<char*>("redirect:/blog/index.php");
  request_rec last = {};
  last.server = &server;
  last.status = HTTP_OK;
  last.prev = &first;
  const char* cause = nullptr;
  EXPECT_EQ(ApacheDaemonHtmlPass::kMain,
            ApacheDaemonHtmlClassifyPass(&first, &cause));
  EXPECT_EQ(ApacheDaemonHtmlPass::kHop,
            ApacheDaemonHtmlClassifyPass(&last, &cause));
  EXPECT_TRUE(ApacheDaemonHtmlServable(&last));
  EXPECT_TRUE(ApacheDaemonHtmlRewriteFirstPass(&first));
  EXPECT_FALSE(ApacheDaemonHtmlRewriteFirstPass(&last));

  // An ErrorDocument: the request it follows answered an error.
  first.status = HTTP_NOT_FOUND;
  EXPECT_EQ(ApacheDaemonHtmlPass::kInternal,
            ApacheDaemonHtmlClassifyPass(&last, &cause));
  EXPECT_STREQ("error_document", cause);
  first.status = HTTP_OK;
  // The redirected request starts with an error status.
  last.status = HTTP_NOT_FOUND;
  EXPECT_EQ(ApacheDaemonHtmlPass::kInternal,
            ApacheDaemonHtmlClassifyPass(&last, &cause));
  EXPECT_STREQ("error_document", cause);
  last.status = HTTP_OK;

  // Another handler redirected (an Action handler, a CGI local Location).
  first.handler = "cgi-script";
  EXPECT_EQ(ApacheDaemonHtmlPass::kInternal,
            ApacheDaemonHtmlClassifyPass(&last, &cause));
  EXPECT_STREQ("not_rewrite", cause);
  first.handler = "redirect-handler";
  first.filename = const_cast<char*>("/srv/blog/index.php");
  ApacheDaemonHtmlClassifyPass(&last, &cause);
  EXPECT_STREQ("not_rewrite", cause);
  first.filename = const_cast<char*>("redirect:/blog/index.php");
  server_rec other = {};
  last.server = &other;
  ApacheDaemonHtmlClassifyPass(&last, &cause);
  EXPECT_STREQ("other_server", cause);
  last.server = &server;

  // A second hop.
  request_rec third = {};
  third.server = &server;
  third.prev = &last;
  EXPECT_EQ(ApacheDaemonHtmlPass::kInternal,
            ApacheDaemonHtmlClassifyPass(&third, &cause));
  EXPECT_STREQ("multi_hop", cause);

  // A subrequest, whatever it follows.
  request_rec sub = {};
  sub.server = &server;
  sub.main = &first;
  EXPECT_EQ(ApacheDaemonHtmlPass::kInternal,
            ApacheDaemonHtmlClassifyPass(&sub, &cause));
  EXPECT_STREQ("subrequest", cause);
  EXPECT_FALSE(ApacheDaemonHtmlServable(&sub));
}

// A user httpd authenticated on any request of the chain counts: on the
// final request only, on the client request only, or on a subrequest's
// main request.
TEST(ApacheDaemonHtmlPassTest, AUserAnywhereOnTheChainCounts) {
  request_rec client = {};
  request_rec last = {};
  last.prev = &client;
  request_rec sub = {};
  sub.main = &last;
  EXPECT_FALSE(ApacheDaemonHtmlChainUser(&last));
  EXPECT_FALSE(ApacheDaemonHtmlChainUser(&sub));
  last.user = const_cast<char*>("alice");
  EXPECT_TRUE(ApacheDaemonHtmlChainUser(&last));
  EXPECT_TRUE(ApacheDaemonHtmlChainUser(&sub));
  last.user = nullptr;
  client.user = const_cast<char*>("alice");
  EXPECT_TRUE(ApacheDaemonHtmlChainUser(&last));
  EXPECT_TRUE(ApacheDaemonHtmlChainUser(&sub));
  EXPECT_FALSE(ApacheDaemonHtmlChainUser(nullptr));
}

// The target binding: every field is length-prefixed, so no two sets of
// handler, file, path info and query give the same target.
TEST(ApacheDaemonHtmlTargetTest, FieldsNeverRunTogether) {
  EXPECT_EQ("9:text/html14:/srv/page.html0:0:",
            ApacheDaemonHtmlTargetOf("text/html", "/srv/page.html", nullptr,
                                     nullptr));
  EXPECT_NE(ApacheDaemonHtmlTargetOf("h", "/a", "/b", ""),
            ApacheDaemonHtmlTargetOf("h", "/a/b", "", ""));
  EXPECT_NE(ApacheDaemonHtmlTargetOf("h", "/index.php", "/one", nullptr),
            ApacheDaemonHtmlTargetOf("h", "/index.php", "/two", nullptr));
  EXPECT_NE(ApacheDaemonHtmlTargetOf("a", "b", "", ""),
            ApacheDaemonHtmlTargetOf("", "ab", "", ""));
}

TEST_F(ApacheDaemonHtmlTest, TheTargetIsTheHandlerEntryNote) {
  EXPECT_EQ("", ApacheDaemonHtmlTarget(&request_));
  request_.handler = "proxy:fcgi://127.0.0.1:9000";
  request_.filename = const_cast<char*>("/srv/fc/index.php");
  request_.path_info = const_cast<char*>("/blog/post/");
  ApacheDaemonHtmlNoteTarget(&request_);
  const GoogleString noted = ApacheDaemonHtmlTarget(&request_);
  EXPECT_EQ(
      ApacheDaemonHtmlTargetOf("proxy:fcgi://127.0.0.1:9000",
                               "/srv/fc/index.php", "/blog/post/", nullptr),
      noted);
  // A handler that later changes the file changes nothing the store reads.
  request_.filename = const_cast<char*>("/srv/fc/other.php");
  EXPECT_EQ(noted, ApacheDaemonHtmlTarget(&request_));
}

// A decoded path is a key only when the first "?" of the key is the real
// boundary of the query: "/a%3Fb" decodes to "/a?b", which would read as
// the path "/a" with the query "b".
TEST(ApacheDaemonHtmlKeyablePathTest, OnlyAPathThatCannotBeReadAsAnother) {
  EXPECT_TRUE(ApacheDaemonHtmlKeyablePath("/"));
  EXPECT_TRUE(ApacheDaemonHtmlKeyablePath("/a/b.html"));
  EXPECT_TRUE(ApacheDaemonHtmlKeyablePath("/caf\xc3\xa9"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath(""));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("page"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("/a?b"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("/a#b"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("/a b"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath(StringPiece("/a\0b", 4)));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("/a\tb"));
  EXPECT_FALSE(ApacheDaemonHtmlKeyablePath("/a\x7f"));
}

// A page is keyed on httpd's decoded path, so only a target that already
// spells its path that way is stored or served: an escape, a dot segment or
// a slash run httpd normalized names the key of another spelling.
TEST(ApacheDaemonHtmlPathSentAsKeyedTest, OnlyTheSpellingTheKeyNames) {
  EXPECT_TRUE(ApacheDaemonHtmlPathSentAsKeyed("/", "/"));
  EXPECT_TRUE(ApacheDaemonHtmlPathSentAsKeyed("/a/b.html", "/a/b.html"));
  EXPECT_TRUE(ApacheDaemonHtmlPathSentAsKeyed("/a/b.html?x=1", "/a/b.html"));
  EXPECT_TRUE(ApacheDaemonHtmlPathSentAsKeyed("/a/b?x=%41", "/a/b"));
  EXPECT_TRUE(
      ApacheDaemonHtmlPathSentAsKeyed("http://www.example.com/a/b", "/a/b"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/a//b", "/a/b"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/f%6Fo", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/a%2Fb", "/a/b"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/x/../foo", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/x/%2e%2e/foo", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/./foo", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/foo#f", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/foo?x#f", "/foo"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("/caf%C3%A9", "/caf\xc3\xa9"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("", "/"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("*", "/"));
  EXPECT_FALSE(ApacheDaemonHtmlPathSentAsKeyed("http://www.example.com", "/"));
}

// The wait for work in flight is bounded, and takes no lock.
TEST(ApacheDaemonHtmlInFlightTest, TheWaitIsBounded) {
  ApacheDaemonHtmlInFlight in_flight;
  EXPECT_TRUE(in_flight.WaitIdleFor(0));
  in_flight.Enter();
  EXPECT_FALSE(in_flight.WaitIdleFor(20));
  in_flight.Leave();
  EXPECT_TRUE(in_flight.WaitIdleFor(20));
}

}  // namespace
}  // namespace net_instaweb

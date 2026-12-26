// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// The Apache port optimizes a request in place only when httpd and the module
// read it alike.  The verdict is saved as a request note at translate_name
// time, beside the URL the module saved, and a request that follows another
// (an internal redirect, a subrequest) keeps the verdict of the request its
// URL came from.  The note logic runs here on real APR tables; the two call
// sites need a live httpd, so they are pinned by reading the source, the
// idiom daemon_seam_test.cc uses.

#include <cctype>
#include <cstring>

#include "apr_strings.h"
#include "pagespeed/apache/instaweb_context.h"
#include "pagespeed/apache/instaweb_handler.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/apache/mock_apache.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_backend_testing.h"

namespace net_instaweb {

namespace {

const char kHost[] = "www.example.com";

class InPlaceUrlAgreementNoteTest : public testing::Test {
 protected:
  void SetUp() override {
    MockApache::Initialize();  // apr_initialize underneath.
    apr_pool_create(&pool_, nullptr);
  }
  void TearDown() override {
    apr_pool_destroy(pool_);
    MockApache::Terminate();
  }

  // A request httpd has read as `uri`.
  request_rec* NewRequest(const char* uri) {
    request_rec* request =
        static_cast<request_rec*>(apr_pcalloc(pool_, sizeof(request_rec)));
    request->pool = pool_;
    request->notes = apr_table_make(pool_, 4);
    request->uri = apr_pstrdup(pool_, uri);
    return request;
  }

  // Saves the verdict for `request` against the module's parse of `url`.
  // Unless the test set the request target the client sent, it is `url`
  // itself, as a request line in absolute form.
  bool Save(request_rec* request, const char* url, bool merge_slashes = true,
            StringPiece server_host = kHost,
            StringPiece server_scheme = "http") {
    if (request->unparsed_uri == nullptr) {
      request->unparsed_uri = apr_pstrdup(pool_, url);
    }
    GoogleUrl gurl(url);
    return InstawebContext::SaveInPlaceUrlAgreement(
        request, gurl, server_scheme, server_host, merge_slashes);
  }

  apr_pool_t* pool_ = nullptr;
};

TEST_F(InPlaceUrlAgreementNoteTest, ARequestReadAlikeIsOptimizedInPlace) {
  request_rec* request = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(request, "http://www.example.com/styles/site.css?v=1"));
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(request));
}

TEST_F(InPlaceUrlAgreementNoteTest, AnEncodedSpellingIsOptimizedInPlace) {
  request_rec* request = NewRequest("/styles/a b.css");
  EXPECT_TRUE(Save(request, "http://www.example.com/styles/a%20b.css"));
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(request));
}

TEST_F(InPlaceUrlAgreementNoteTest, ARequestReadDifferentlyIsLeftToApache) {
  // httpd keeps the backslash in its path; the module reads a separator.
  request_rec* request = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(request, "http://www.example.com/styles\\site.css"));
  EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(request));
}

// The path verdict does not depend on the spelling, nor on what the server
// makes of the request afterwards.
TEST_F(InPlaceUrlAgreementNoteTest, PathReadAlike) {
  request_rec* request = NewRequest("/app.js");
  EXPECT_FALSE(InstawebContext::PathReadAlike(request));
  request->unparsed_uri = apr_pstrdup(pool_, "/x/../app.js");
  EXPECT_FALSE(Save(request, "http://www.example.com/x/../app.js"));
  EXPECT_TRUE(InstawebContext::PathReadAlike(request));
  request_rec* next = NewRequest("/index.php");
  next->unparsed_uri = apr_pstrdup(pool_, "/index.php");
  next->prev = request;
  Save(next, "http://www.example.com/x/../app.js");
  EXPECT_TRUE(InstawebContext::PathReadAlike(next));

  for (const char* sent : {"/x\\app.js", "/x%2F..%2Fapp.js"}) {
    request_rec* other = NewRequest("/app.js");
    other->unparsed_uri = apr_pstrdup(pool_, sent);
    Save(other, StrCat("http://www.example.com", sent).c_str());
    EXPECT_FALSE(InstawebContext::PathReadAlike(other)) << sent;
    request_rec* after = NewRequest("/app.js");
    after->unparsed_uri = apr_pstrdup(pool_, "/app.js");
    after->prev = other;
    Save(after, StrCat("http://www.example.com", sent).c_str());
    EXPECT_FALSE(InstawebContext::PathReadAlike(after)) << sent;
  }
}

// httpd and the module both resolve a dot segment, so such a spelling reads alike to both; but the
// request line is what a proxied origin receives, so only the spelling the
// module keys on is optimized in place.
TEST_F(InPlaceUrlAgreementNoteTest, OnlyTheCanonicalSpellingIsInPlace) {
  const struct {
    const char* sent;  // the request target on the request line
    const char* uri;   // httpd's reading of it
  } kOther[] = {
      {"/x/../app.js", "/app.js"},      {"/x/%2e%2e/app.js", "/app.js"},
      {"/./app.js", "/app.js"},         {"/app.js#frag", "/app.js"},
      {"/app.js?cb=a#frag", "/app.js"},
  };
  for (const auto& spelling : kOther) {
    request_rec* request = NewRequest(spelling.uri);
    request->unparsed_uri = apr_pstrdup(pool_, spelling.sent);
    EXPECT_FALSE(
        Save(request, StrCat("http://www.example.com", spelling.sent).c_str()))
        << spelling.sent;
    EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(request)) << spelling.sent;
  }
  const struct {
    const char* sent;
    const char* uri;
  } kCanonical[] = {
      {"/app.js", "/app.js"},
      {"/app.js?v=%41", "/app.js"},
      {"/a%20b.js", "/a b.js"},
      // An escaped letter stays escaped in the module's URL: its own key.
      {"/%61pp.js", "/app.js"},
      {"/caf%C3%A9.js", "/caf\xC3\xA9.js"},
      {"http://www.example.com/app.js", "/app.js"},
  };
  for (const auto& spelling : kCanonical) {
    request_rec* request = NewRequest(spelling.uri);
    request->unparsed_uri = apr_pstrdup(pool_, spelling.sent);
    const GoogleString url =
        spelling.sent[0] == '/'
            ? StrCat("http://www.example.com", spelling.sent)
            : GoogleString(spelling.sent);
    EXPECT_TRUE(Save(request, url.c_str())) << spelling.sent;
    EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(request)) << spelling.sent;
  }
}

// The spellings whose canonical form differs between the two URL parsers
// (pipe-in-path, pct2e-in-segment), beside the ones it does not.  httpd's
// reading must agree, and the target must be byte for byte the module's
// path, on either parser.
TEST_F(InPlaceUrlAgreementNoteTest, ParserDependentSpellings) {
  const struct {
    const char* sent;
    const char* uri;  // httpd's reading of it
    bool in_place_on_gurl;
    bool in_place_on_ada;
  } kRows[] = {
      {"/app%2Ejs", "/app.js", false, true},
      {"/app%2ejs", "/app.js", false, true},
      {"/a|b.js", "/a|b.js", false, true},
      {"/a%7Cb.js", "/a|b.js", true, true},
      {"/x/%2E%2E/app.js", "/app.js", false, false},
      {"/x/.%2e/app.js", "/app.js", false, false},
      {"/x/../app.js", "/app.js", false, false},
      {"/x\\app.js", "/x\\app.js", false, false},
  };
  for (const auto& row : kRows) {
    request_rec* request = NewRequest(row.uri);
    request->unparsed_uri = apr_pstrdup(pool_, row.sent);
    const bool want =
        UrlBackendIsAda() ? row.in_place_on_ada : row.in_place_on_gurl;
    EXPECT_EQ(want,
              Save(request, StrCat("http://www.example.com", row.sent).c_str()))
        << row.sent;
    EXPECT_EQ(want, InstawebContext::InPlaceUrlAgreed(request)) << row.sent;
  }
}

// A response is recorded only for the request the client sent, still
// served under the URI httpd read when the verdict was saved, from the file
// and handler it was mapped to before any fixup, and not rewritten by
// mod_rewrite to another target.
TEST_F(InPlaceUrlAgreementNoteTest, OnlyAnUnrewrittenRequestIsRecorded) {
  // A request mapped to a file, with the mapping saved at fixups.
  auto mapped = [this](const char* uri) {
    request_rec* request = NewRequest(uri);
    EXPECT_TRUE(Save(request, "http://www.example.com/styles/site.css"));
    request->filename = apr_pstrdup(pool_, "/var/www/styles/site.css");
    InstawebContext::SaveInPlaceTarget(request);
    return request;
  };

  request_rec* plain = mapped("/styles/site.css");
  EXPECT_TRUE(InstawebContext::InPlaceTargetKept(plain));
  // mod_rewrite's note when no rule applied.
  apr_table_setn(plain->notes, "mod_rewrite_rewritten", "0");
  EXPECT_TRUE(InstawebContext::InPlaceTargetKept(plain));
  // httpd fills in the media type, or its default handler, as the handler
  // of a request that has none, for the handler phase.
  plain->content_type = "text/css; charset=utf-8";
  plain->handler = "text/css";
  EXPECT_TRUE(InstawebContext::InPlaceTargetKept(plain));
  plain->handler = "default-handler";
  EXPECT_TRUE(InstawebContext::InPlaceTargetKept(plain));
  plain->handler = nullptr;

  // A server-context rule chose another file: request->uri is unchanged,
  // and so is the mapping it made at translate_name; mod_rewrite's note is
  // the trace.
  request_rec* rewritten = mapped("/styles/site.css");
  apr_table_setn(rewritten->notes, "mod_rewrite_rewritten", "1");
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(rewritten));
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(rewritten));

  // A per-directory [P] rule: proxied to another server by a fixup, with no
  // internal redirect and request->uri unchanged.
  request_rec* proxied = mapped("/styles/site.css");
  proxied->filename =
      apr_pstrdup(pool_, "proxy:http://backend-b.example.com/styles/site.css");
  proxied->handler = "proxy-server";
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(proxied));
  proxied->handler = nullptr;
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(proxied));

  // An alias in an <If>, applied by a fixup: another file.
  request_rec* aliased = mapped("/styles/site.css");
  aliased->filename = apr_pstrdup(pool_, "/srv/other/site.css");
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(aliased));

  // A handler set by a fixup.
  request_rec* handled = mapped("/styles/site.css");
  handled->handler = "proxy-server";
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(handled));
  // One set before fixups (AddHandler) and still in place.
  request_rec* typed = NewRequest("/styles/site.css");
  ASSERT_TRUE(Save(typed, "http://www.example.com/styles/site.css"));
  typed->filename = apr_pstrdup(pool_, "/var/www/styles/site.css");
  typed->handler = "my-handler";
  InstawebContext::SaveInPlaceTarget(typed);
  EXPECT_TRUE(InstawebContext::InPlaceTargetKept(typed));
  typed->handler = "other-handler";
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(typed));

  // A per-directory rewrite to a local path, whose internal redirect
  // mod_rewrite's own handler makes after this module's handler has run.
  request_rec* per_dir = mapped("/styles/site.css");
  per_dir->filename = apr_pstrdup(pool_, "redirect:/de/styles/site.css");
  per_dir->handler = "redirect-handler";
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(per_dir));

  // A pass-through rule or another module changed request->uri.
  request_rec* moved = mapped("/styles/site.css");
  moved->uri = apr_pstrdup(pool_, "/de/styles/site.css");
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(moved));

  // An internal redirect keeps the verdict, so the lookup still runs, but
  // nothing is recorded.
  request_rec* original = mapped("/styles/site.css");
  request_rec* redirected = NewRequest("/de/styles/site.css");
  redirected->prev = original;
  EXPECT_TRUE(Save(redirected, "http://www.example.com/styles/site.css"));
  InstawebContext::SaveInPlaceTarget(redirected);
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(redirected));
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(redirected));

  // A subrequest; a request whose mapping was never saved; one with no
  // saved verdict.
  request_rec* sub = mapped("/styles/site.css");
  sub->main = plain;
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(sub));
  request_rec* unsaved = NewRequest("/styles/site.css");
  ASSERT_TRUE(Save(unsaved, "http://www.example.com/styles/site.css"));
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(unsaved));
  EXPECT_FALSE(InstawebContext::InPlaceTargetKept(NewRequest("/a.css")));
}

TEST_F(InPlaceUrlAgreementNoteTest, SlashRunsFollowTheServersMergeSlashes) {
  request_rec* merged = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(merged, "http://www.example.com/styles//site.css", true));
  request_rec* kept = NewRequest("/styles//site.css");
  EXPECT_TRUE(Save(kept, "http://www.example.com/styles//site.css", false));
  request_rec* unmerged = NewRequest("/styles/site.css");
  EXPECT_FALSE(
      Save(unmerged, "http://www.example.com/styles//site.css", false));
}

TEST_F(InPlaceUrlAgreementNoteTest, TheHostIsComparedWithoutCase) {
  request_rec* request = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(request, "http://WWW.Example.COM/styles/site.css", true,
                   "www.example.com"));
  request_rec* other = NewRequest("/styles/site.css");
  EXPECT_FALSE(Save(other, "http://static.example.com/styles/site.css", true,
                    "www.example.com"));
}

// Only a request whose Host header names the host of the module's URL is
// optimized in place.
TEST_F(InPlaceUrlAgreementNoteTest,
       OnlyAHostHeaderNamingTheKeyedHostIsInPlace) {
  for (const char* host : {"www.example.com", "www.example.com:8080"}) {
    request_rec* request = NewRequest("/js/app.js");
    request->headers_in = apr_table_make(pool_, 1);
    apr_table_set(request->headers_in, "Host", host);
    EXPECT_TRUE(Save(request, "http://www.example.com/js/app.js")) << host;
    EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(request)) << host;
  }
  for (const char* host :
       {"other.example.com", "other.example.com:80", "www.example.com.",
        "www.example.com.:80", "WWW.Example.com", "www.example.com:http",
        "www.example.com.other.example", ""}) {
    request_rec* request = NewRequest("/js/app.js");
    request->headers_in = apr_table_make(pool_, 1);
    apr_table_set(request->headers_in, "Host", host);
    EXPECT_FALSE(Save(request, "http://www.example.com/js/app.js")) << host;
    EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(request)) << host;
  }
  // Without a Host header the key's host is httpd's own name.
  request_rec* none = NewRequest("/js/app.js");
  none->headers_in = apr_table_make(pool_, 1);
  EXPECT_TRUE(Save(none, "http://www.example.com/js/app.js"));
}

// A response is recorded only under a URL whose query is the one httpd
// serves the request under.
TEST_F(InPlaceUrlAgreementNoteTest, OnlyTheQueryHttpdServesIsRecorded) {
  const struct {
    const char* args;  // request->args; nullptr for no query
    const char* key;   // the URL the response would be recorded under
    bool records;
  } kCases[] = {
      {nullptr, "http://www.example.com/app.js", true},
      {"", "http://www.example.com/app.js?", true},
      {"", "http://www.example.com/app.js", true},
      {"v=1", "http://www.example.com/app.js?v=1", true},
      {"v=1&PageSpeed=noscript", "http://www.example.com/app.js?v=1", false},
      {"PageSpeedNoop=1", "http://www.example.com/app.js", false},
      {"v=1", "http://www.example.com/app.js", false},
      {nullptr, "http://www.example.com/app.js?v=1", false},
      {"q=\"x\"", "http://www.example.com/app.js?q=\"x\"", false},
  };
  for (const auto& c : kCases) {
    request_rec* request = NewRequest("/app.js");
    if (c.args != nullptr) request->args = apr_pstrdup(pool_, c.args);
    EXPECT_EQ(c.records, InstawebContext::InPlaceRecordQueryAgrees(
                             request, GoogleUrl(c.key)))
        << (c.args == nullptr ? "(none)" : c.args) << " " << c.key;
  }
}

TEST_F(InPlaceUrlAgreementNoteTest, TheSchemeIsPartOfTheReading) {
  // A request line naming another scheme than the one httpd serves the
  // request under is left to Apache; the same scheme agrees, in any case.
  request_rec* other = NewRequest("/styles/site.css");
  EXPECT_FALSE(Save(other, "https://www.example.com/styles/site.css", true,
                    kHost, "http"));
  request_rec* reverse = NewRequest("/styles/site.css");
  EXPECT_FALSE(Save(reverse, "http://www.example.com/styles/site.css", true,
                    kHost, "https"));
  request_rec* same = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(same, "https://www.example.com/styles/site.css", true, kHost,
                   "https"));
  request_rec* upper = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(upper, "HTTPS://www.example.com/styles/site.css", true,
                   kHost, "HTTPS"));
}

TEST_F(InPlaceUrlAgreementNoteTest, AnInvalidUrlOrNoPathIsLeftToApache) {
  request_rec* invalid = NewRequest("/styles/site.css");
  EXPECT_FALSE(Save(invalid, "not a url"));
  request_rec* no_uri = NewRequest("/styles/site.css");
  no_uri->uri = nullptr;
  EXPECT_FALSE(Save(no_uri, "http://www.example.com/styles/site.css"));
}

TEST_F(InPlaceUrlAgreementNoteTest, WithoutASavedVerdictNothingIsInPlace) {
  EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(NewRequest("/a.css")));
}

TEST_F(InPlaceUrlAgreementNoteTest, TheFirstVerdictOfARequestStands) {
  // Saved at translate_name time; a later call, after a module may have
  // rewritten request->uri, keeps it.
  request_rec* request = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(request, "http://www.example.com/styles/site.css"));
  request->uri = apr_pstrdup(pool_, "/index.php");
  EXPECT_TRUE(Save(request, "http://www.example.com/styles/site.css"));
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(request));

  request_rec* differs = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(differs, "http://www.example.com/styles\\site.css"));
  differs->uri = apr_pstrdup(pool_, "/styles/site.css");
  EXPECT_FALSE(Save(differs, "http://www.example.com/styles/site.css"));
  EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(differs));
}

TEST_F(InPlaceUrlAgreementNoteTest, AnInternalRedirectKeepsTheVerdict) {
  // The redirected request is keyed on the original URL, so it carries the
  // original request's verdict, whatever its own path.
  request_rec* original = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(original, "http://www.example.com/styles\\site.css"));
  request_rec* redirected = NewRequest("/styles/site.css");
  redirected->prev = original;
  EXPECT_FALSE(Save(redirected, "http://www.example.com/styles/site.css"));
  EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(redirected));

  request_rec* agreeing = NewRequest("/styles/site.css");
  EXPECT_TRUE(Save(agreeing, "http://www.example.com/styles/site.css"));
  request_rec* followed = NewRequest("/index.php");
  followed->prev = agreeing;
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(followed));
  EXPECT_TRUE(Save(followed, "http://www.example.com/styles/site.css"));
}

TEST_F(InPlaceUrlAgreementNoteTest, AFollowingRequestNeverAgreesWithItself) {
  // The client's request saved no verdict (its translate_name hook did not
  // run): the redirected request computes one for its own URL, which agrees,
  // but the client's URL was never compared.
  request_rec* client = NewRequest("/blog/post/");
  request_rec* hop = NewRequest("/index.php");
  hop->prev = client;
  EXPECT_TRUE(Save(hop, "http://www.example.com/index.php"));
  EXPECT_TRUE(InstawebContext::InPlaceUrlAgreed(hop));
  EXPECT_FALSE(InstawebContext::ClientUrlAgreed(hop));

  // With the client's verdict saved, the hop reads it.
  request_rec* agreeing = NewRequest("/blog/post/");
  EXPECT_TRUE(Save(agreeing, "http://www.example.com/blog/post/"));
  request_rec* followed = NewRequest("/index.php");
  followed->prev = agreeing;
  EXPECT_TRUE(InstawebContext::ClientUrlAgreed(followed));
  EXPECT_TRUE(InstawebContext::ClientUrlAgreed(agreeing));
  request_rec* differing = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(differing, "http://www.example.com/styles\\site.css"));
  request_rec* after = NewRequest("/index.php");
  after->prev = differing;
  EXPECT_FALSE(InstawebContext::ClientUrlAgreed(after));
}

TEST_F(InPlaceUrlAgreementNoteTest, TheClientMethodSurvivesARewrittenMethod) {
  // httpd sets the method of a request to GET before some internal
  // redirects (an ErrorDocument, a CGI script's local Location), and the
  // redirected request copies it: the method saved at the first request's
  // translate_name is the client's.
  request_rec* original = NewRequest("/blog/post/");
  original->method = "POST";
  original->the_request = apr_pstrdup(pool_, "POST /blog/post/ HTTP/1.1");
  InstawebContext::SaveClientMethod(original);
  original->method = "GET";
  request_rec* redirected = NewRequest("/index.php");
  redirected->method = "GET";
  redirected->the_request = original->the_request;
  redirected->prev = original;
  InstawebContext::SaveClientMethod(redirected);
  EXPECT_STREQ("POST", InstawebContext::ClientMethod(redirected));
  EXPECT_STREQ("POST", InstawebContext::ClientMethod(original));
}

TEST_F(InPlaceUrlAgreementNoteTest, WithoutASavedMethodTheRequestLineIsRead) {
  request_rec* request = NewRequest("/page");
  request->method = "GET";
  request->the_request = apr_pstrdup(pool_, "PUT /page HTTP/1.1");
  EXPECT_STREQ("PUT", InstawebContext::ClientMethod(request));
  request->the_request = nullptr;
  EXPECT_STREQ("", InstawebContext::ClientMethod(request));
}

TEST_F(InPlaceUrlAgreementNoteTest, AFollowingRequestWithoutANoteReadsTheLine) {
  // mod_cgi turns a POST answered with a local Location into a GET before
  // it redirects; when the first request's note cannot be found, the
  // redirected request saves the request line's method, never its own.
  request_rec original = {};
  original.pool = pool_;
  original.notes = apr_table_make(pool_, 4);
  original.method = "GET";
  original.the_request = apr_pstrdup(pool_, "POST /blog/post/ HTTP/1.1");
  request_rec* redirected = NewRequest("/blog/index.php");
  redirected->method = "GET";
  redirected->the_request = original.the_request;
  redirected->prev = &original;
  InstawebContext::SaveClientMethod(redirected);
  EXPECT_STREQ("POST", InstawebContext::ClientMethod(redirected));
}

TEST_F(InPlaceUrlAgreementNoteTest, AnErrorDocumentAfterANotFoundIsItsOwn) {
  // As for the URL: what follows a request the module answered with a
  // not-found is httpd serving the site's ErrorDocument, read on its own.
  request_rec* original = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(original, "http://www.example.com/styles\\site.css"));
  apr_table_setn(original->notes, kPagespeedNotFoundNote, "1");
  request_rec* error_document = NewRequest("/errors/404.html");
  error_document->prev = original;
  EXPECT_TRUE(Save(error_document, "http://www.example.com/errors/404.html"));
}

TEST_F(InPlaceUrlAgreementNoteTest, ASubrequestKeepsTheMainRequestsVerdict) {
  request_rec* main = NewRequest("/styles\\site.css");
  EXPECT_FALSE(Save(main, "http://www.example.com/styles\\site.css"));
  request_rec* subrequest = NewRequest("/styles/site.css");
  subrequest->main = main;
  EXPECT_FALSE(InstawebContext::InPlaceUrlAgreed(subrequest));
  EXPECT_FALSE(Save(subrequest, "http://www.example.com/styles/site.css"));
}

// httpd answers a request with an error by redirecting it to the site's
// local ErrorDocument: ap_die sets the status on the request that failed, and
// the redirected request starts with that status.  Such a request, and every
// subrequest made while serving it, is an error pass.
TEST_F(InPlaceUrlAgreementNoteTest, AnErrorDocumentRequestIsAnErrorPass) {
  request_rec* plain = NewRequest("/styles/site.css");
  plain->status = HTTP_OK;
  EXPECT_FALSE(InstawebContext::IsErrorPass(plain));

  // An internal redirect without an error (a rewrite, a fallback resource).
  request_rec* rewritten = NewRequest("/index.php");
  rewritten->status = HTTP_OK;
  rewritten->prev = plain;
  EXPECT_FALSE(InstawebContext::IsErrorPass(rewritten));

  request_rec* refused = NewRequest("/private/site.css");
  refused->status = HTTP_FORBIDDEN;
  EXPECT_TRUE(InstawebContext::IsErrorPass(refused));
  request_rec* error_document = NewRequest("/errors/403.html");
  error_document->status = HTTP_FORBIDDEN;
  error_document->prev = refused;
  EXPECT_TRUE(InstawebContext::IsErrorPass(error_document));
  // Whatever the error, and whatever a handler set the status to since.
  error_document->status = HTTP_OK;
  EXPECT_TRUE(InstawebContext::IsErrorPass(error_document));

  // A subrequest of the error document starts at HTTP_OK again.
  request_rec* include = NewRequest("/errors/footer.html");
  include->status = HTTP_OK;
  include->main = error_document;
  EXPECT_TRUE(InstawebContext::IsErrorPass(include));
  request_rec* nested = NewRequest("/errors/logo.png");
  nested->status = HTTP_OK;
  nested->main = include;
  EXPECT_TRUE(InstawebContext::IsErrorPass(nested));

  // A subrequest of an ordinary page is not.
  request_rec* page_include = NewRequest("/footer.html");
  page_include->status = HTTP_OK;
  page_include->main = plain;
  EXPECT_FALSE(InstawebContext::IsErrorPass(page_include));
}

// --- The scheme of an origin-form request ----------------------------------

class OriginFormSchemeTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    RewriteTestBase::SetUp();
    MockApache::Initialize();
    apr_pool_create(&pool_, nullptr);
    request_ = static_cast<request_rec*>(apr_pcalloc(pool_, sizeof(*request_)));
    request_->pool = pool_;
    request_->headers_in = apr_table_make(pool_, 4);
  }
  void TearDown() override {
    apr_pool_destroy(pool_);
    MockApache::Terminate();
    RewriteTestBase::TearDown();
  }
  GoogleString Scheme() {
    return InstawebContext::OriginFormScheme(*options(), request_).as_string();
  }

  apr_pool_t* pool_ = nullptr;
  request_rec* request_ = nullptr;
};

TEST_F(OriginFormSchemeTest, HttpdsSchemeWithoutForwardedProto) {
  // The mock httpd serves plain http.
  EXPECT_EQ("http", Scheme());
  apr_table_setn(request_->headers_in, "X-Forwarded-Proto", "https");
  EXPECT_EQ("http", Scheme()) << "honoured although the option is off";
}

TEST_F(OriginFormSchemeTest, AValidForwardedProtoWhenRespected) {
  options()->ClearSignatureForTesting();
  options()->set_respect_x_forwarded_proto(true);
  EXPECT_EQ("http", Scheme());
  apr_table_setn(request_->headers_in, "X-Forwarded-Proto", "https");
  EXPECT_EQ("https", Scheme());
  apr_table_setn(request_->headers_in, "X-Forwarded-Proto", "gopher");
  EXPECT_EQ("http", Scheme()) << "an unsupported value is ignored";
}

// --- Wiring pins -----------------------------------------------------------

GoogleString ReadStrippedSource(const GoogleString& relative_path) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = StrCat(GTestSrcDir(), "/", relative_path);
  EXPECT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

TEST(InPlaceUrlAgreementWiringTest, ResourcesAndProxyRequireThePathVerdict) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const size_t check = cc.find(
      "if(!InstawebContext::PathReadAlike(request)&&"
      "(server_context->IsPagespeedResource(*gurl)||"
      "instaweb_handler.IsProxyMapped())){");
  EXPECT_NE(GoogleString::npos, check);
}

TEST(InPlaceUrlAgreementWiringTest, TheVerdictIsSavedAtTranslateName) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const size_t hook = cc.find("apr_status_tInstawebHandler::save_url_in_note(");
  ASSERT_NE(GoogleString::npos, hook)
      << "the translate_name hook has been renamed; this pin needs updating";
  const size_t url = cc.find("InstawebContext::MakeRequestUrl(", hook);
  ASSERT_NE(GoogleString::npos, url);
  // Saved right after the URL, from httpd's host and its slash-merging
  // setting for the server.
  const size_t save = cc.find(
      "InstawebContext::SaveInPlaceUrlAgreement(request,gurl,"
      "InstawebContext::OriginFormScheme(*server_context->global_options(),"
      "request),ap_get_server_name_for_url(request),core_config->"
      "merge_slashes!=AP_CORE_CONFIG_OFF);",
      hook);
  ASSERT_NE(GoogleString::npos, save)
      << "translate_name no longer saves whether httpd and the module read "
         "the request alike";
  EXPECT_LT(url, save);
  EXPECT_NE(GoogleString::npos,
            cc.find("ap_get_core_module_config(request->server->module_config)",
                    hook));
  const size_t next =
      cc.find("InstawebHandler::instaweb_map_to_storage(", hook);
  ASSERT_NE(GoogleString::npos, next);
  EXPECT_LT(save, next);
}

TEST(InPlaceUrlAgreementWiringTest, EveryInPlacePathRequiresTheVerdict) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const size_t handler = cc.find("boolInstawebHandler::HandleAsInPlace(){");
  ASSERT_NE(GoogleString::npos, handler)
      << "the in-place handler has been renamed; this pin needs updating";
  const size_t gate =
      cc.find("if(!InstawebContext::InPlaceUrlAgreed(request_)){", handler);
  ASSERT_NE(GoogleString::npos, gate)
      << "the in-place handler no longer requires httpd and the module to "
         "read the request alike";
  // The gate returns before any of the four in-place paths: the daemon serve
  // and recorder, the classic lookup and recorder.
  const size_t gate_end = cc.find("}", gate);
  EXPECT_NE(GoogleString::npos,
            cc.substr(gate, gate_end - gate).find("returnhandled;"));
  for (const char* path :
       {"ServeFromDaemonSubstrate()", "MakeDaemonIproRecorderIfReady(",
        "FetchInPlaceResource(", "MakeIproRecorderIfClassic("}) {
    const size_t at = cc.find(path, handler);
    ASSERT_NE(GoogleString::npos, at) << path;
    EXPECT_LT(gate, at) << path << " runs before the agreement is checked";
  }
}

// The module registers the mapping hooks, and reads where httpd sorted them
// once it has (post_config, which needs a live httpd to run).  Their order
// among other modules' fixups is tested in apache_fixups_order_test.cc.
TEST(InPlaceUrlAgreementWiringTest, TheMappingHooksAreRegisteredAndPlaced) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/mod_instaweb.cc");
  const size_t hooks =
      cc.find("voidmod_pagespeed_register_hooks(apr_pool_t*pool){");
  ASSERT_NE(GoogleString::npos, hooks);
  EXPECT_NE(GoogleString::npos,
            cc.find("InstawebHandler::RegisterInPlaceTargetHooks();", hooks));
  const size_t post_config =
      cc.find("intpagespeed_post_config(apr_pool_t*pool,");
  ASSERT_NE(GoogleString::npos, post_config);
  EXPECT_NE(
      GoogleString::npos,
      cc.find("InstawebHandler::NoteInPlaceTargetHookOrder();", post_config));
}

TEST(InPlaceUrlAgreementWiringTest, NoInPlacePathRunsForAMovedTarget) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const size_t handler = cc.find("boolInstawebHandler::HandleAsInPlace(){");
  ASSERT_NE(GoogleString::npos, handler);
  const size_t gate =
      cc.find("if(!InstawebContext::InPlaceTargetKept(request_)){", handler);
  ASSERT_NE(GoogleString::npos, gate)
      << "a request httpd redirected or rewrote is optimized in place";
  const size_t gate_end = cc.find("}", gate);
  EXPECT_NE(GoogleString::npos,
            cc.substr(gate, gate_end - gate).find("returnhandled;"));
  // Neither served nor recorded, on either substrate.
  for (const char* path :
       {"ServeFromDaemonSubstrate()", "MakeDaemonIproRecorderIfReady(",
        "FetchInPlaceResource(", "MakeIproRecorderIfClassic("}) {
    const size_t at = cc.find(path, handler);
    ASSERT_NE(GoogleString::npos, at) << path;
    EXPECT_LT(gate, at) << path << " runs for a request whose target moved";
  }
}

// After the moved-target gate, both recorders also require the query httpd
// serves to be the one the response is recorded under.
TEST(InPlaceUrlAgreementWiringTest, BothRecordersRequireTheQueryToAgree) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const size_t handler = cc.find("boolInstawebHandler::HandleAsInPlace(){");
  ASSERT_NE(GoogleString::npos, handler);
  const size_t gate =
      cc.find("if(!InstawebContext::InPlaceTargetKept(request_)){", handler);
  ASSERT_NE(GoogleString::npos, gate);
  const size_t kept = cc.find(
      "constboolmay_record="
      "InstawebContext::InPlaceRecordQueryAgrees(request_,stripped_gurl_);",
      handler);
  ASSERT_NE(GoogleString::npos, kept);
  EXPECT_LT(gate, kept);
  const size_t daemon_gate =
      cc.find("if(!request_->header_only&&may_record){", kept);
  ASSERT_NE(GoogleString::npos, daemon_gate);
  const size_t classic_gate =
      cc.find("!request_->header_only&&!may_record){", kept);
  ASSERT_NE(GoogleString::npos, classic_gate);
  const size_t daemon = cc.find("MakeDaemonIproRecorderIfReady(", handler);
  const size_t classic = cc.find("MakeIproRecorderIfClassic(", handler);
  EXPECT_LT(daemon_gate, daemon);
  EXPECT_LT(classic_gate, classic);
}

// The handler and the map_to_storage hook leave an ErrorDocument pass to
// httpd: the handler before it reads the URL, the hook before it takes the
// document off the filesystem.
TEST(InPlaceUrlAgreementWiringTest, AnErrorPassIsLeftToHttpd) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/apache/instaweb_handler.cc");
  const char kGate[] =
      "if(InstawebContext::IsErrorPass(request)){returnDECLINED;}";
  const size_t handler =
      cc.find("apr_status_tInstawebHandler::instaweb_handler");
  ASSERT_NE(GoogleString::npos, handler);
  const size_t handler_gate = cc.find(kGate, handler);
  ASSERT_NE(GoogleString::npos, handler_gate)
      << "the handler answers an ErrorDocument pass";
  const size_t url = cc.find("InstawebContext::MakeRequestUrl(", handler);
  ASSERT_NE(GoogleString::npos, url);
  EXPECT_LT(handler_gate, url);

  const size_t hook =
      cc.find("apr_status_tInstawebHandler::instaweb_map_to_storage(");
  ASSERT_NE(GoogleString::npos, hook);
  const size_t hook_gate = cc.find(kGate, hook);
  ASSERT_NE(GoogleString::npos, hook_gate)
      << "map_to_storage takes an ErrorDocument pass off the filesystem";
  const size_t resource = cc.find("get_instaweb_resource_url(request,", hook);
  ASSERT_NE(GoogleString::npos, resource);
  EXPECT_LT(hook_gate, resource);

  // The HTML cache's pass classification uses the same rule.
  const GoogleString html =
      ReadStrippedSource("pagespeed/apache/apache_daemon_html.cc");
  EXPECT_NE(GoogleString::npos,
            html.find("if(InstawebContext::IsErrorPass(r)){*cause="
                      "\"error_document\";"));
}

}  // namespace

}  // namespace net_instaweb

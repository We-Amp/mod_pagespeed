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

// The scripts that filters write themselves, on pages whose
// Content-Security-Policy allows inline scripts by nonce.

#include <utility>
#include <vector>

#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/beacon_critical_images_finder.h"
#include "net/instaweb/rewriter/public/critical_selector_finder.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::Not;

namespace net_instaweb {

namespace {

const char kNonce[] = "aB+/-_9==";
const char kNoncePolicy[] = "script-src 'nonce-aB+/-_9=='";
const char kInstrumentation[] = "pagespeed.addInstrumentationInit(";
const char kImagesBeacon[] = "pagespeed.CriticalImages.Run(";
const char kSpeculationRules[] = "\"prefetch\"";

class CspNonceTest : public RewriteTestBase {
 protected:
  void SetUp() override {
    // The images beacon is added for filters that use its results, and only
    // when there is a property cache to keep them in.
    factory()->set_use_beacon_results_in_filters(true);
    options()->EnableFilter(RewriteOptions::kDelayImages);
    options()->EnableFilter(RewriteOptions::kAddInstrumentation);
    options()->EnableFilter(RewriteOptions::kInsertSpeculationRules);
    RewriteTestBase::SetUp();
    PropertyCache* pcache = page_property_cache();
    server_context()->set_enable_property_cache(true);
    SetupBeaconCohorts(pcache);
    server_context()->set_dom_cohort(
        SetupCohort(pcache, RewriteDriver::kDomCohort));
    server_context()->set_critical_images_finder(new BeaconCriticalImagesFinder(
        server_context()->image_beacon_cohorts(), factory()->nonce_generator(),
        statistics()));
    // The factory makes this one too, but only when the cohorts are there before
    // the server context is set up, as they are in a server.
    server_context()->set_critical_selector_finder(
        new BeaconCriticalSelectorFinder(server_context()->css_beacon_cohorts(),
                                         factory()->nonce_generator(),
                                         statistics()));
  }

  bool AddHtmlTags() const override { return false; }

  // Sets the driver up for one page load; call after setting options.
  void StartPage(StringPiece policy_header) {
    // Clear() must not be called while rewrites are running.
    rewrite_driver()->WaitForShutDown();
    rewrite_driver()->Clear();
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChrome18UserAgent);
    SetDriverRequestHeaders();
    rewrite_driver()->set_request_context(
        RequestContext::NewTestRequestContext(factory()->thread_system()));
    // A page of its own each time: one that was measured a moment ago does not
    // get an images beacon.
    MockPropertyPage* page =
        NewMockPage(StrCat(kTestDomain, IntegerToString(++pages_)));
    rewrite_driver()->set_property_page(page);
    server_context()->page_property_cache()->Read(page);
    if (!filters_added_) {
      rewrite_driver()->AddFilters();
      filters_added_ = true;
    }
    headers_.Clear();
    headers_.set_status_code(HttpStatus::kOK);
    if (!policy_header.empty()) {
      headers_.Add(HttpAttributes::kContentSecurityPolicy, policy_header);
    }
    rewrite_driver()->set_response_headers_ptr(&headers_);
  }

  // Loads a page with the given policy header (none if empty), the parts of
  // it arriving with a flush in between.
  void Load(StringPiece policy_header, const StringVector& parts,
            StringPiece url = "http://test.com/page.html?a&b") {
    StartPage(policy_header);
    SetupWriter();
    output_buffer_.clear();
    ASSERT_TRUE(rewrite_driver()->StartParse(url));
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) {
        rewrite_driver()->Flush();
      }
      rewrite_driver()->ParseText(parts[i]);
    }
    rewrite_driver()->FinishParse();
  }

  static GoogleString Page(StringPiece head) {
    return StrCat("<!doctype html><html><head>", head,
                  "<title>t</title><link rel=x></head><body>"
                  "<img src=\"http://other.example.net/a.png\"></body></html>");
  }

  static GoogleString Meta(StringPiece policy) {
    return StrCat("<meta http-equiv=\"Content-Security-Policy\" content=\"",
                  policy, "\">");
  }

  // The <script> elements in the output, whole. Good enough for these pages.
  std::vector<GoogleString> Scripts() const {
    std::vector<GoogleString> scripts;
    size_t pos = 0;
    while ((pos = output_buffer_.find("<script", pos)) != GoogleString::npos) {
      size_t end = output_buffer_.find("</script>", pos);
      if (end == GoogleString::npos) {
        end = output_buffer_.size();
      }
      scripts.push_back(output_buffer_.substr(pos, end - pos));
      pos = end;
    }
    return scripts;
  }

  int CountNonces(StringPiece text) const {
    return CountSubstring(text, StrCat("nonce=\"", kNonce, "\""));
  }

  // All of the scripts are in the page, each with the nonce as an attribute
  // of its start tag, and the nonce is nowhere else.
  void ExpectAllWithNonce() {
    int with_nonce = 0;
    bool instrumentation = false, images = false, speculation = false;
    for (const GoogleString& script : Scripts()) {
      const size_t tag_end = script.find('>');
      EXPECT_EQ(1, CountNonces(StringPiece(script).substr(0, tag_end)))
          << script.substr(0, 200);
      ++with_nonce;
      instrumentation |= script.find(kInstrumentation) != GoogleString::npos;
      images |= script.find(kImagesBeacon) != GoogleString::npos;
      speculation |= script.find(kSpeculationRules) != GoogleString::npos;
    }
    // The instrumentation filter has a second one, in the head.
    EXPECT_EQ(4, with_nonce) << output_buffer_;
    EXPECT_TRUE(instrumentation);
    EXPECT_TRUE(images);
    EXPECT_TRUE(speculation);
  }

  void ExpectNoScripts() {
    EXPECT_THAT(output_buffer_, Not(HasSubstr("<script")));
    EXPECT_THAT(output_buffer_, Not(HasSubstr("onload=")));
  }

  ResponseHeaders headers_;
  bool filters_added_ = false;
  int pages_ = 0;
};

TEST_F(CspNonceTest, NonceFromHeader) {
  Load(kNoncePolicy, {Page("")});
  ExpectAllWithNonce();
  EXPECT_EQ(4, CountSubstring(output_buffer_, kNonce));
  // Event handlers can't have a nonce, so the script that would serve them is
  // not needed in front of the images.
  EXPECT_THAT(output_buffer_, Not(HasSubstr("onload=")));
  EXPECT_THAT(output_buffer_, HasSubstr("data-pagespeed-url-hash=\""));
  EXPECT_LT(output_buffer_.find("<img"), output_buffer_.find(kImagesBeacon));
  EXPECT_THAT(output_buffer_, HasSubstr("</script></body></html>"));
}

TEST_F(CspNonceTest, NonceFromMeta) {
  Load("", {Page(Meta(kNoncePolicy))});
  ExpectAllWithNonce();
}

TEST_F(CspNonceTest, WithoutPolicyNothingChanges) {
  Load("", {Page("")});
  EXPECT_EQ(4, Scripts().size());
  EXPECT_THAT(output_buffer_, Not(HasSubstr(" nonce")));
  EXPECT_THAT(output_buffer_,
              HasSubstr("<script>window.mod_pagespeed_start"));
  EXPECT_THAT(output_buffer_, HasSubstr("onload="));
  EXPECT_GT(output_buffer_.find("<img"), output_buffer_.find(kImagesBeacon));
  const GoogleString without_policy = output_buffer_;

  // Nor under a policy that allows inline scripts as they are. (The images
  // beacon carries an id of its own that differs for each page load.)
  Load("script-src 'unsafe-inline'", {Page("")});
  EXPECT_EQ(without_policy.size(), output_buffer_.size());
  EXPECT_THAT(output_buffer_, Not(HasSubstr(" nonce")));
}

TEST_F(CspNonceTest, StrictDynamicAndSeveralPolicies) {
  Load("script-src 'nonce-aB+/-_9==' 'strict-dynamic' https: 'unsafe-inline'",
       {Page("")});
  ExpectAllWithNonce();
  // Header lists, and a header next to a <meta>.
  Load("script-src 'nonce-x' 'nonce-aB+/-_9==', script-src 'unsafe-inline'",
       {Page(Meta(kNoncePolicy))});
  ExpectAllWithNonce();
}

TEST_F(CspNonceTest, NoUsableNonce) {
  for (const char* policy :
       {"script-src 'self'", "default-src 'none'", "script-src 'sha256-abc='",
        "script-src 'strict-dynamic' 'unsafe-inline'",
        "script-src 'nonce-a', script-src 'nonce-b'",
        "script-src 'nonce-a' 'nonce-b' 'nonce-c' 'nonce-d' 'nonce-e'"}) {
    SCOPED_TRACE(policy);
    Load(policy, {Page("")});
    ExpectNoScripts();
  }
  // Report-only policies are not enforced, so they don't count.
  Load("", {Page("<meta http-equiv=\"Content-Security-Policy-Report-Only\" "
                 "content=\"script-src 'nonce-a'\">")});
  EXPECT_EQ(4, Scripts().size());
  EXPECT_THAT(output_buffer_, Not(HasSubstr(" nonce")));
}

TEST_F(CspNonceTest, HonorCspOff) {
  options()->ClearSignatureForTesting();
  options()->set_honor_csp(false);
  server_context()->ComputeSignature(options());
  Load(kNoncePolicy, {Page("")});
  EXPECT_EQ(4, Scripts().size());
  EXPECT_THAT(output_buffer_, Not(HasSubstr(" nonce")));
}

// A nonce on the page's own elements says nothing about the policy.
TEST_F(CspNonceTest, NonceOnPageElementIsNotUsed) {
  Load("", {Page("<script nonce=\"abc\">a()</script>")});
  EXPECT_EQ(5, Scripts().size());
  EXPECT_EQ(1, CountSubstring(output_buffer_, " nonce="));
  Load("script-src 'self'", {Page("<script nonce=\"abc\">a()</script>")});
  EXPECT_EQ(1, Scripts().size());
}

// A policy that arrives in a later flush window applies from there on.
TEST_F(CspNonceTest, MetaInLaterFlushWindow) {
  Load("",
       {"<!doctype html><html><head><title>t</title><link rel=x>",
        StrCat(Meta(kNoncePolicy),
               "</head><body><img src=\"http://other.example.net/a.png\">"),
        "</body></html>"});
  const std::vector<GoogleString> scripts = Scripts();
  ASSERT_EQ(4, scripts.size()) << output_buffer_;
  EXPECT_THAT(scripts[0], HasSubstr("mod_pagespeed_start"));
  EXPECT_EQ(0, CountNonces(scripts[0]));
  for (size_t i = 1; i < scripts.size(); ++i) {
    EXPECT_EQ(1, CountNonces(scripts[i]));
  }
  EXPECT_THAT(output_buffer_, Not(HasSubstr("onload=")));

  // The images beacon is only decided on at the end of the page.
  Load(kNoncePolicy,
       {"<!doctype html><html><head><title>t</title></head><body>"
        "<img src=\"http://other.example.net/a.png\">",
        Meta("script-src 'self'"), "</body></html>"});
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kImagesBeacon)));
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kInstrumentation)));
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kSpeculationRules)));
}

// Where the policy blocks the beacons, the scripts that only serve them are
// not added.
TEST_F(CspNonceTest, BeaconBlockedByPolicy) {
  Load("default-src 'none'; script-src 'nonce-aB+/-_9=='", {Page("")});
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kImagesBeacon)));
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kInstrumentation)));
  EXPECT_THAT(output_buffer_, Not(HasSubstr("mod_pagespeed_start")));
  EXPECT_THAT(output_buffer_, Not(HasSubstr("data-pagespeed-url-hash")));
  EXPECT_THAT(output_buffer_, HasSubstr(kSpeculationRules));

  Load(
      "default-src 'none'; connect-src 'self'; script-src 'nonce-aB+/-_9=='",
      {Page("")});
  ExpectAllWithNonce();

  // Without a nonce, only the images beacon depends on it.
  Load("connect-src 'none'", {Page("")});
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kImagesBeacon)));
  EXPECT_THAT(output_buffer_, HasSubstr(kInstrumentation));
}

// Input that ends inside a tag or comment: what is added after it would be
// read as part of it.
TEST_F(CspNonceTest, InputEndsInsideMarkup) {
  const GoogleString start =
      "<!doctype html><html><head><title>t</title></head><body>"
      "<img src=\"http://other.example.net/a.png\">";
  for (const char* end :
       {"<script src=//other.example.net/x.js ", "<script src=x", "<b a='",
        "<b a=\"", "</p ", "<!-- c", "<"}) {
    SCOPED_TRACE(end);
    // Without a flush, and with one in front of the tag.
    Load(kNoncePolicy, {StrCat(start, end)});
    EXPECT_THAT(output_buffer_, Not(HasSubstr(kNonce)));
    EXPECT_THAT(output_buffer_, ::testing::EndsWith(end));
    Load(kNoncePolicy, {start, end});
    EXPECT_THAT(output_buffer_, Not(HasSubstr(kImagesBeacon)));
    EXPECT_THAT(output_buffer_, ::testing::EndsWith(end));
  }
  Load(kNoncePolicy, {start});
  EXPECT_THAT(output_buffer_, HasSubstr(kImagesBeacon));
}

// The page's URL is the only thing from the request in the scripts.
TEST_F(CspNonceTest, UrlIsEscaped) {
  Load(kNoncePolicy, {Page("")},
       "http://test.com/p.html?a='\"\\</script><script>x()<!--\n\r-->");
  ExpectAllWithNonce();
  const char kEscapedUrl[] =
      "'http://test.com/p.html?a=%27%22\\\\%3C/script%3E%3Cscript%3Ex()"
      "%3C!----%3E'";
  // In the images beacon and the instrumentation, and in no other form.
  int with_url = 0;
  for (const GoogleString& script : Scripts()) {
    if (script.find("p.html") != GoogleString::npos) {
      ++with_url;
      EXPECT_EQ(1, CountSubstring(script, "p.html"));
      EXPECT_THAT(script, HasSubstr(kEscapedUrl));
    }
  }
  EXPECT_EQ(2, with_url);
}

TEST_F(CspNonceTest, DebugSaysWhy) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  server_context()->ComputeSignature(options());
  const char kPrefix[] =
      "script not added because of the page&#39;s Content-Security-Policy: ";
  const std::vector<std::pair<const char*, const char*>> cases = {
      {"script-src 'sha256-abc='",
       "it does not allow inline scripts and has no usable nonce"},
      {"script-src 'nonce-a', script-src 'nonce-b'",
       "no nonce is accepted by all of the page&#39;s policies"},
  };
  for (const auto& [policy, reason] : cases) {
    Load(policy, {Page("")});
    for (const char* filter : {"CriticalImagesBeacon", "AddInstrumentation",
                               "InsertSpeculationRules"}) {
      EXPECT_THAT(output_buffer_,
                  HasSubstr(StrCat(filter, ": ", kPrefix, reason)));
    }
  }
  Load("script-src 'nonce-a'; connect-src 'none'", {Page("")});
  EXPECT_THAT(output_buffer_,
              HasSubstr(StrCat("CriticalImagesBeacon: ", kPrefix,
                               "connect-src does not allow the beacon URL")));
  Load("script-src-elem 'unsafe-inline'; script-src 'none'", {Page("")});
  EXPECT_THAT(output_buffer_,
              HasSubstr(StrCat("CriticalImagesBeacon: ", kPrefix,
                               "it does not allow event handler attributes")));
  // Nothing to say when all went in.
  Load(kNoncePolicy, {Page("")});
  EXPECT_THAT(output_buffer_, Not(HasSubstr("script not added")));
  EXPECT_EQ(4, CountSubstring(output_buffer_, kNonce));
}

// The nonce goes on the elements, and nowhere else.
TEST_F(CspNonceTest, NonceIsNotLogged) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kDebug);
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptInline);
  options()->EnableFilter(RewriteOptions::kCombineJavascript);
  options()->set_log_rewrite_timing(true);
  server_context()->ComputeSignature(options());
  SetFetchFailOnUnexpected(false);
  Load(kNoncePolicy, {Page("")});
  Load(StrCat(kNoncePolicy, "; connect-src 'none'"), {Page("")});
  Load(StrCat(kNoncePolicy, ", script-src 'nonce-b'"), {Page("")});
  Load(kNoncePolicy, {"<html><body><img src=a.png><script src=x "});
  EXPECT_THAT(output_buffer_, Not(HasSubstr(kNonce)));
  EXPECT_LT(0, message_handler()->TotalMessages());
  GoogleString log;
  StringWriter writer(&log);
  message_handler()->Dump(&writer);
  EXPECT_THAT(log, Not(HasSubstr(kNonce)));
}

// With every filter on, the elements that carry the nonce are the author's own
// two and our four. Nothing else gets it, whatever is on the page.
TEST_F(CspNonceTest, OnlyOurScriptsGetTheNonce) {
  options()->ClearSignatureForTesting();
  options()->SetRewriteLevel(RewriteOptions::kAllFilters);
  options()->set_js_inline_max_bytes(10000);
  options()->set_css_inline_max_bytes(10000);
  options()->set_client_domain_rewrite(true);
  options()->WriteableDomainLawyer()->AddDomain("http://other.example.net/",
                                                message_handler());
  server_context()->ComputeSignature(options());
  for (const char* host : {"http://test.com/", "http://other.example.net/"}) {
    for (const char* name : {"a", "b", "c"}) {
      SetResponseWithDefaultHeaders(StrCat(host, name, ".js"),
                                    kContentTypeJavascript,
                                    "var  file_text  =  1 ;", 1000);
      SetResponseWithDefaultHeaders(StrCat(host, name, ".css"), kContentTypeCss,
                                    ".file  { color : red ; }", 1000);
    }
  }
  SetFetchResponse404("http://other.example.net/a.png");
  const GoogleString page = StrCat(
      "<!doctype html><html><head><title>t</title>"
      "<link rel=\"stylesheet\" href=\"a.css\">"
      "<link rel=\"stylesheet\" href=\"b.css\">"
      "<style>.inline { color : blue ; }</style>"
      "<script id=\"own1\" nonce=\"",
      kNonce,
      "\">own  (  ) ;</script>"
      "<script id=\"own2\" nonce=\"",
      kNonce,
      "\" src=\"a.js\"></script>"
      "<script src=\"b.js\"></script><script src=\"c.js\"></script>"
      "<script src=\"http://other.example.net/a.js\"></script>"
      "</head><body onload=\"start()\">"
      "<img src=\"http://other.example.net/a.png\" onload=\"page_text()\">"
      "<script>page_text  (  ) ;</script>"
      "<script type=\"text/javascript\">google_ad_client = \"page_text\";"
      "google_ad_slot = \"1\"; google_ad_width = 1; google_ad_height = 1;"
      "</script><script src=\"http://pagead2.googlesyndication.com/pagead/"
      "show_ads.js\"></script>"
      "<iframe src=\"http://other.example.net/f\"></iframe>"
      "<div nonce=\"other\">page_text</div></body></html>");
  // Twice: more of the files are at hand the second time.
  for (int i = 0; i < 2; ++i) {
    Load(kNoncePolicy, {page});
    std::vector<GoogleString> ours, authors;
    size_t pos = 0;
    while ((pos = output_buffer_.find(kNonce, pos)) != GoogleString::npos) {
      const size_t start = output_buffer_.rfind('<', pos);
      const size_t end = output_buffer_.find("</script>", pos);
      ASSERT_NE(GoogleString::npos, start);
      ASSERT_NE(GoogleString::npos, end);
      const GoogleString element = output_buffer_.substr(start, end - start);
      EXPECT_THAT(element, ::testing::StartsWith("<script "));
      // One of the filters removes quotes that are not needed.
      const GoogleString tag = element.substr(0, element.find('>'));
      if (tag.find("id=own1") != GoogleString::npos ||
          tag.find("id=\"own1\"") != GoogleString::npos) {
        authors.push_back("own1");
      } else if (tag.find("id=own2") != GoogleString::npos ||
                 tag.find("id=\"own2\"") != GoogleString::npos) {
        authors.push_back("own2");
      } else {
        ours.push_back(element);
        // Nothing from a file or from the page in it.
        EXPECT_THAT(element, Not(HasSubstr("file_text")));
        EXPECT_THAT(element, Not(HasSubstr("page_text")));
      }
      pos = end;
    }
    EXPECT_THAT(authors, ElementsAre("own1", "own2"));
    EXPECT_THAT(ours,
                ::testing::UnorderedElementsAre(
                    HasSubstr("window.mod_pagespeed_start = Number("),
                    HasSubstr(kImagesBeacon), HasSubstr(kSpeculationRules),
                    HasSubstr(kInstrumentation)));
  }
}

// The lazyload script would send the beacon after it loaded the images. It is
// not added under such a policy, so the beacon has to go at onload.
TEST_F(CspNonceTest, BeaconDoesNotWaitForLazyload) {
  options()->ClearSignatureForTesting();
  options()->EnableFilter(RewriteOptions::kLazyloadImages);
  options()->set_lazyload_images_mode(RewriteOptions::kLazyloadImagesModeJs);
  server_context()->ComputeSignature(options());
  Load(kNoncePolicy, {Page("")});
  EXPECT_THAT(output_buffer_, Not(HasSubstr("lazyLoadInit")));
  const size_t start = output_buffer_.find(kImagesBeacon);
  ASSERT_NE(GoogleString::npos, start);
  const GoogleString call = output_buffer_.substr(
      start, output_buffer_.find(");", start) - start);
  EXPECT_THAT(call, HasSubstr(",true,"));
}

}  // namespace

}  // namespace net_instaweb

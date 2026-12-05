// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.
//
// The nginx port consults the shared in-place URL agreement
// (pagespeed/system/inplace_url_agreement.h, unit tested in
// test/pagespeed/system/inplace_url_agreement_test.cc) with the server's own
// reading of the request.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// --- Wiring pin -----------------------------------------------------------
//
// The port cannot be linked into a unit test (see test/pagespeed/nginx/BUILD),
// so the one place that consults the decision is pinned by reading the
// source. StripWhitespace strips whitespace, not comments, so a pinned token
// may not appear in a comment either.

GoogleString ReadStrippedSource(const GoogleString& relative_path) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = StrCat(GTestSrcDir(), "/", relative_path);
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  CHECK(!source.empty()) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

TEST(NgxInPlaceUrlAgreementWiringTest, TheInPlaceBranchConsultsTheDecision) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_pagespeed.cc");
  // The decision is fed the server's own normalized URI and the host the
  // module built its URL from, against the module's path and host, with the
  // server block's slash-merging setting.
  EXPECT_NE(GoogleString::npos,
            cc.find("InPlaceUrlAgrees(str_to_string_piece(r->uri),"
                    "ps_determine_host(r),url.PathSansQuery(),url.Host(),"
                    "cscf->merge_slashes!=0)"))
      << "the in-place agreement is no longer decided from the server's URI "
         "and the module's path";
  // And the request line spells the path the one way the module keys it.
  EXPECT_NE(GoogleString::npos,
            cc.find("cscf->merge_slashes!=0)&&InPlaceRawPathIsCanonical("
                    "target,url.PathSansQuery())&&str_to_string_piece(r->args)"
                    "==sent_query){returntrue;}"))
      << "the in-place agreement no longer requires the request line to "
         "spell the path canonically";
  // A response nginx served under another URI than the one the in-place
  // decision was made on is not recorded, on either recording path.
  EXPECT_NE(
      GoogleString::npos,
      cc.find("ps_in_place_url_agrees(r,url)&&ps_in_place_host_header_agrees("
              "r)){ctx->in_place_uri="
              "str_to_string_piece(r->uri).as_string();ctx->in_place_args="
              "str_to_string_piece(r->args).as_string();"));
  EXPECT_NE(GoogleString::npos,
            cc.find("returnstr_to_string_piece(r->uri)==ctx->in_place_uri&&"
                    "str_to_string_piece(r->args)==ctx->in_place_args;"));
  EXPECT_NE(GoogleString::npos,
            cc.find("if(!r->header_only&&ps_in_place_uri_kept(r,ctx)){"));
  EXPECT_NE(
      GoogleString::npos,
      cc.find("if(!ps_in_place_uri_kept(r,ctx)){ctx->recorder->Fail();}"));
  // The in-place branch -- lookup, daemon serve and recorder mark alike --
  // is entered only when the two readings agree.
  EXPECT_NE(GoogleString::npos,
            cc.find("(r->method&(NGX_HTTP_GET|NGX_HTTP_HEAD))&&!r->internal&&"
                    "ps_in_place_url_agrees(r,url)&&"
                    "ps_in_place_host_header_agrees(r)){"))
      << "the in-place branch of ps_resource_handler no longer requires the "
         "server and the module to read the request alike";
}

// The Host header names the host nginx matched the request to.
TEST(NgxInPlaceUrlAgreementWiringTest, TheHostHeaderMustNameTheKeyedHost) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_pagespeed.cc");
  EXPECT_NE(GoogleString::npos,
            cc.find("returnInPlaceHostHeaderAgrees(str_to_string_piece(r->"
                    "headers_in.host->value),str_to_string_piece(r->headers_in."
                    "server));"))
      << "the Host header is no longer compared with the host nginx matched "
         "the request to";
}

// A response is recorded, on either substrate, only when the URL's query is
// the one nginx serves the request under.
TEST(NgxInPlaceUrlAgreementWiringTest, OnlyTheServedQueryIsRecorded) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_pagespeed.cc");
  EXPECT_NE(GoogleString::npos,
            cc.find("ctx->in_place_record_key_agrees=InPlaceQueryAgrees("
                    "str_to_string_piece(r->args),url)&&"))
      << "the record key's query is no longer compared with nginx's";
  EXPECT_NE(GoogleString::npos,
            cc.find("if(ctx->in_place_record_key_agrees&&!(r->method&"
                    "NGX_HTTP_HEAD)){ctx->daemon_record_pending=true;}"))
      << "the daemon record mark no longer requires the record key's query "
         "to be nginx's";
  const size_t filter = cc.find("ngx_int_tps_in_place_check_header_filter(");
  ASSERT_NE(GoogleString::npos, filter);
  const size_t decline = cc.find(
      "if((r->method&NGX_HTTP_HEAD)||!ctx->in_place_record_key_agrees)"
      "{returnps_decline_request(r);}",
      filter);
  ASSERT_NE(GoogleString::npos, decline)
      << "a classic in-place miss no longer declines a request whose record "
         "key's query is not nginx's";
  EXPECT_LT(decline,
            cc.find("ctx->recorder=MakeIproRecorderIfClassic(", filter));
}

// A request without a Host header is recorded only when it names no host
// either; one that names its host elsewhere is looked up but not recorded.
TEST(NgxInPlaceUrlAgreementWiringTest,
     ANamedHostWithoutHostHeaderIsNotRecorded) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_pagespeed.cc");
  EXPECT_NE(GoogleString::npos,
            cc.find("ctx->in_place_record_key_agrees=InPlaceQueryAgrees("
                    "str_to_string_piece(r->args),url)&&(r->headers_in.host!="
                    "nullptr||r->headers_in.server.len==0);"))
      << "a request that names its host without a Host header may be "
         "recorded";
}

}  // namespace
}  // namespace net_instaweb

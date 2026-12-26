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

#include "net/instaweb/rewriter/public/rewrite_query.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "base/logging.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

const char kHtmlUrl[] = "http://www.test.com/index.jsp";

class RewriteQueryTest : public RewriteTestBase {
 protected:
  // Parses an options segment the way a fetch of an optimized URL does.
  static RewriteQuery::Status ParseResourceOptionForTest(
      StringPiece value, RewriteOptions* options, const RewriteFilter* filter) {
    return RewriteQuery::ParseResourceOption(value, options, filter);
  }

  void SetUp() override {
    RewriteTestBase::SetUp();
    allow_related_options_ = false;
    allow_options_to_be_set_by_cookies_ = false;
    // Most tests below cover what each option does once it is applied, so
    // they allow every option, as an operator can.  The tests named
    // RequestOptionsCoreOnly* cover the default, core-only access.
    allow_all_request_options_ = true;
    request_option_override_ = "";
    image_url_ = Encode(kTestDomain, "ic", "0", "image.jpg", "jpg");
  }

  const RewriteOptions* ParseAndScan(const StringPiece request_url,
                                     const StringPiece& in_query,
                                     const StringPiece& in_req_string) {
    return ParseAndScan(request_url, in_query, in_req_string, nullptr, nullptr);
  }

  // Parses query-params &/or HTTP headers.  The HTTP headers are specified
  // as a string, with semi-colons separating attr:value pairs.
  const RewriteOptions* ParseAndScan(const StringPiece request_url,
                                     const StringPiece& in_query,
                                     const StringPiece& in_req_string,
                                     GoogleString* out_query,
                                     GoogleString* out_req_string) {
    GoogleString out_resp_string;
    RequestHeaders request_headers;
    StringPieceVector components;
    SplitStringPieceToVector(in_req_string, ";", &components, true);
    for (auto component : components) {
      StringPieceVector attr_value;
      SplitStringPieceToVector(component, ":", &attr_value, false);
      CHECK_EQ(2u, attr_value.size());
      request_headers.Add(attr_value[0], attr_value[1]);
    }
    return ParseAndScan(request_url, in_query, StringPiece(), &request_headers,
                        nullptr, out_query, out_req_string, &out_resp_string);
  }

  const RewriteOptions* ParseAndScan(
      const StringPiece request_url, const StringPiece& in_query,
      const StringPiece& in_cookies, RequestHeaders* request_headers,
      ResponseHeaders* response_headers, GoogleString* out_query,
      GoogleString* out_req_string, GoogleString* out_resp_string) {
    Parse(request_url, in_query, in_cookies, request_headers, response_headers,
          out_query, out_req_string, out_resp_string);
    return rewrite_query_.options();
  }

  RewriteQuery::Status Parse(
      const StringPiece request_url, const StringPiece& in_query,
      const StringPiece& in_cookies, RequestHeaders* request_headers,
      ResponseHeaders* response_headers, GoogleString* out_query,
      GoogleString* out_req_string, GoogleString* out_resp_string) {
    GoogleUrl url(StrCat(request_url, "?", in_query));
    if (!in_cookies.empty()) {
      // For fidelity we can put multiple cookies per header line. We limit
      // the line length to an arbitrary value to implement this.
      const int kMaxLineLength = 128;
      GoogleString header_value;
      StringPieceVector cookie_vector;
      SplitStringPieceToVector(in_cookies, ";", &cookie_vector, true);
      for (auto& i : cookie_vector) {
        if (header_value.empty() ||
            (header_value.size() + i.size()) < kMaxLineLength) {
          if (!header_value.empty()) {
            StrAppend(&header_value, ";");
          }
          StrAppend(&header_value, i);
        } else {
          request_headers->Add(HttpAttributes::kCookie, header_value);
          i.CopyToString(&header_value);
        }
      }
      if (!header_value.empty()) {
        request_headers->Add(HttpAttributes::kCookie, header_value);
      }
    }
    RequestContextPtr null_request_context;
    RewriteQuery::Status status = rewrite_query_.Scan(
        allow_related_options_, allow_options_to_be_set_by_cookies_,
        allow_all_request_options_, request_option_override_,
        null_request_context, factory(), server_context(), &url,
        request_headers, response_headers, &handler_);
    if (out_query != nullptr) {
      out_query->assign(url.Query().data(), url.Query().size());
    }
    if (out_req_string != nullptr && request_headers != nullptr) {
      out_req_string->assign(request_headers->ToString());
    }
    if (out_resp_string != nullptr && response_headers != nullptr) {
      out_resp_string->assign(response_headers->ToString());
    }
    return status;
  }

  // Starts with image_, applies the specified image-options, and any
  // query-params and request-headers.
  const RewriteOptions* ParseAndScanImageOptions(StringPiece image_options,
                                                 StringPiece query_params,
                                                 StringPiece request_headers) {
    allow_related_options_ = true;
    GoogleString query;
    GoogleString req_string;
    GoogleString image = AddOptionsToEncodedUrl(image_url_, image_options);
    const RewriteOptions* options =
        ParseAndScan(image, query_params, request_headers, &query, &req_string);
    EXPECT_STREQ("", query);
    return options;
  }

  void CheckExtendCache(const RewriteOptions& options, bool x) {
    EXPECT_EQ(x, options.Enabled(RewriteOptions::kExtendCacheCss));
    EXPECT_EQ(x, options.Enabled(RewriteOptions::kExtendCacheImages));
    EXPECT_EQ(x, options.Enabled(RewriteOptions::kExtendCacheScripts));
  }

  // In a fashion patterned after the usage in mod_instaweb.cc, establish
  // a base configuration, and update it based on the passed-in query string.
  void Incremental(const StringPiece& query, RewriteOptions* options) {
    GoogleUrl gurl(StrCat("http://example.com/?ModPagespeedFilters=", query));
    RequestContextPtr null_request_context;
    ASSERT_EQ(RewriteQuery::kSuccess,
              rewrite_query_.Scan(
                  allow_related_options_, allow_options_to_be_set_by_cookies_,
                  allow_all_request_options_, request_option_override_,
                  null_request_context, factory(), server_context(), &gurl,
                  nullptr, nullptr, message_handler()));
    options->Merge(*rewrite_query_.options());
  }

  // Returns the name=value part of the sticky option cookie that the server
  // writes for the PageSpeed query parameters in `pagespeed_query`, given in
  // their escaped form, as RewriteDriver passes them.
  GoogleString CookieWrittenFor(StringPiece pagespeed_query) {
    ResponseHeaders response_headers;
    GoogleUrl gurl(kHtmlUrl);
    EXPECT_TRUE(response_headers.SetQueryParamsAsCookies(
        gurl, pagespeed_query, StringPieceVector(), 0));
    ConstStringStarVector cookies;
    if (!response_headers.Lookup(HttpAttributes::kSetCookie, &cookies) ||
        cookies.size() != 1) {
      ADD_FAILURE() << "expected one Set-Cookie: "
                    << response_headers.ToString();
      return "";
    }
    StringPiece cookie(*cookies[0]);
    return GoogleString(cookie.substr(0, cookie.find(';')));
  }

  // Sets the options in `query`, then returns the name=value part of the sticky
  // option cookie that a response to that request would set for them.
  GoogleString StickyOptionCookieFor(StringPiece query) {
    RequestHeaders request_headers;
    GoogleString out_query, out_req, out_resp;
    Parse(kHtmlUrl, query, "", &request_headers, nullptr, &out_query, &out_req,
          &out_resp);
    return CookieWrittenFor(
        rewrite_query_.pagespeed_query_params().ToEscapedString());
  }

  // Scans a request with `query` and the cookie header `cookie` (either may
  // be empty), and returns the messages logged while doing so.
  GoogleString ScanAndCollectMessages(StringPiece query, StringPiece cookie,
                                      RewriteQuery::Status* status) {
    GoogleUrl url(StrCat(kHtmlUrl, "?", query));
    RequestHeaders request_headers;
    if (!cookie.empty()) {
      request_headers.Add(HttpAttributes::kCookie, cookie);
    }
    MockMessageHandler handler(new NullMutex);
    handler.set_quiet();
    RequestContextPtr null_request_context;
    *status = rewrite_query_.Scan(
        allow_related_options_, allow_options_to_be_set_by_cookies_,
        allow_all_request_options_, request_option_override_,
        null_request_context, factory(), server_context(), &url,
        &request_headers, nullptr, &handler);
    GoogleString messages;
    StringWriter writer(&messages);
    handler.Dump(&writer);
    return messages;
  }

  void TestParseClientOptions(
      RequestHeaders* request_headers, bool expected_parsing_result,
      RewriteQuery::ProxyMode expected_proxy_mode,
      DeviceProperties::ImageQualityPreference expected_quality_preference) {
    RewriteQuery::ProxyMode proxy_mode;
    DeviceProperties::ImageQualityPreference quality_preference;
    const StringPiece header_value(
        request_headers->Lookup1(HttpAttributes::kXPsaClientOptions));
    bool parsing_result = RewriteQuery::ParseClientOptions(
        header_value, &proxy_mode, &quality_preference);
    EXPECT_EQ(expected_parsing_result, parsing_result);
    if (parsing_result) {
      EXPECT_EQ(expected_proxy_mode, proxy_mode);
      EXPECT_EQ(expected_quality_preference, quality_preference);
    }
  }

  void TestClientOptions(
      RequestHeaders* request_headers, bool expected_parsing_result,
      RewriteQuery::ProxyMode expected_proxy_mode,
      DeviceProperties::ImageQualityPreference expected_quality_preference) {
    ResponseHeaders response_headers;
    GoogleString in_query, out_query, out_req_string, out_resp_string;

    TestParseClientOptions(request_headers, expected_parsing_result,
                           expected_proxy_mode, expected_quality_preference);

    const RewriteOptions* options = ParseAndScan(
        kHtmlUrl, in_query, StringPiece(), request_headers, &response_headers,
        &out_query, &out_req_string, &out_resp_string);
    if (!expected_parsing_result) {
      EXPECT_TRUE(options == nullptr);
      return;
    }
    if (expected_proxy_mode == RewriteQuery::kProxyModeNoTransform) {
      EXPECT_EQ(RewriteOptions::kPassThrough, options->level());
      // Not a complete list. Only checks the important ones.
      EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
      EXPECT_FALSE(
          options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
    }
    if (expected_proxy_mode == RewriteQuery::kProxyModeNoTransform ||
        expected_proxy_mode == RewriteQuery::kProxyModeNoImageTransform) {
      // Not a complete list. Only checks the important ones.
      EXPECT_FALSE(options->Enabled(RewriteOptions::kConvertGifToPng));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kConvertPngToJpeg));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kConvertJpegToProgressive));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kConvertJpegToWebp));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kConvertToWebpLossless));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kResizeImages));
      EXPECT_FALSE(options->Enabled(RewriteOptions::kResizeMobileImages));
    } else {
      EXPECT_EQ(RewriteQuery::kProxyModeDefault, expected_proxy_mode);
      if (expected_quality_preference ==
          DeviceProperties::kImageQualityDefault) {
        EXPECT_TRUE(options == nullptr);
      }
    }
    EXPECT_TRUE(request_headers->Lookup1(HttpAttributes::kXPsaClientOptions) ==
                nullptr);
  }

  GoogleMessageHandler handler_;
  RewriteQuery rewrite_query_;
  bool allow_related_options_;
  bool allow_options_to_be_set_by_cookies_;
  bool allow_all_request_options_;
  GoogleString request_option_override_;
  GoogleString image_url_;
};

TEST_F(RewriteQueryTest, Empty) {
  EXPECT_TRUE(ParseAndScan(kHtmlUrl, "", "") == nullptr);
}

TEST_F(RewriteQueryTest, OffQuery) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "ModPagespeed=off", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OffHeaders) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "ModPagespeed:off");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OffResponseHeader) {
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  response_headers.Add("ModPagespeed", "off");
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OffQueryPageSpeed) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "PageSpeed=off", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OffHeadersPageSpeed) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "", "PageSpeed:off");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OffResponseHeaderPageSpeed) {
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  response_headers.Add("PageSpeed", "off");
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, OnWithDefaultFiltersQuery) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "ModPagespeed=on", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(*options, true);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, OnWithDefaultFiltersHeaders) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "", "ModPagespeed:on");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(*options, true);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, OnWithDefaultFiltersQueryPageSpeed) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "PageSpeed=on", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(*options, true);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, OnWithDefaultFiltersHeadersPageSpeed) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "", "PageSpeed:on");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  CheckExtendCache(*options, true);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, SetFiltersQuery) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "ModPagespeedFilters=remove_quotes", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  CheckExtendCache(*options, false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, SetFiltersQueryCorePlusMinus) {
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl,
      "ModPagespeedFilters=core,+div_structure,-inline_css,+extend_cache_css",
      "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());

  CheckExtendCache(*options, true);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kExtendCacheCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kExtendCacheImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kInlineCss));
  // Unlike above, these are true because 'core' is in the filter list.
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, SetFiltersRequestHeaders) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "ModPagespeedFilters:remove_quotes");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  CheckExtendCache(*options, false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, SetFiltersResponseHeaders) {
  // Check that response headers are properly parsed.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  response_headers.Add("ModPagespeedFilters", "remove_quotes");
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  CheckExtendCache(*options, false);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kExtendCachePdfs));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kResizeImages));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptExternal));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteJavascriptInline));
}

TEST_F(RewriteQueryTest, QueryAndRequestAndResponseAndCookies) {
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString in_query, in_cookies, out_query, out_req_string, out_resp_string;

  in_query = ("ModPagespeedFilters=-div_structure,+extend_cache_css");

  in_cookies =
      (" PageSpeedCssImageInlineMaxBytes   =  12345  "
       ";ModPagespeedFilters=%2binline_images"  // Needed for:
       ";ModPagespeedImageInlineMaxBytes=67890"
       ";SessionId=1234567890"  // Not ours.
       ";PageSpeedImageRecompressionQuality=77"
       ";PageSpeedNoSuchOption=123"                      // No such.
       ";ModPagespeedImageLimitOptimizedPercent=55"      // Bad scope.
       ";PageSpeedWebpRecompressionQuality"              // No value.
       ";ModPagespeedImageJpegRecompressQuality=33oops"  // Bad value.
       ";ModPagespeedCssInlineMaxBytes=19"               // Conflicts.
       ";PageSpeedEnrollExperiment=\n1\r");              // Bad chars.

  request_headers.Add("ModPagespeedCssInlineMaxBytes", "10");
  request_headers.Add("ModPagespeedJsInlineMaxBytes", "7");
  request_headers.Add("ModPagespeedFilters",
                      "+div_structure,-inline_css,+remove_quotes");

  response_headers.Add("ModPagespeedFilters", "+inline_css,-remove_quotes");
  response_headers.Add("ModPagespeedJsInlineMaxBytes", "13");
  response_headers.Add("ModPagespeedFilters", "");

  allow_options_to_be_set_by_cookies_ = true;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, in_cookies, &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);

  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());

  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineImages));
  EXPECT_EQ(12345, options->CssImageInlineMaxBytes());
  EXPECT_EQ(67890, options->ImageInlineMaxBytes());
  EXPECT_EQ(77, options->image_recompress_quality());
  EXPECT_EQ(RewriteOptions::kDefaultImageLimitOptimizedPercent,
            options->image_limit_optimized_percent());
  EXPECT_EQ(RewriteOptions::kDefaultImageWebpRecompressQuality,
            options->ImageWebpQuality());
  EXPECT_EQ(RewriteOptions::kDefaultImageLimitResizeAreaPercent,
            options->image_limit_resize_area_percent());

  // Request and cookies conflict, Request should win.
  EXPECT_EQ(10, options->css_inline_max_bytes());

  // Request and Response conflict, Response should win.
  EXPECT_EQ(13, options->js_inline_max_bytes());

  // Request/Response/Query conflicts, disabled should win over enabled
  EXPECT_FALSE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));

  EXPECT_FALSE(options->Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kExtendCacheCss));

  // PageSpeed option cookies have been squirreled away.
  EXPECT_STREQ(
      "ModPagespeedCssInlineMaxBytes=19"  // Conflicts but still saved.
      "&ModPagespeedFilters=+inline_images"
      "&ModPagespeedImageInlineMaxBytes=67890"
      "&PageSpeedCssImageInlineMaxBytes=12345"
      "&PageSpeedEnrollExperiment=1"  // The bad chars are removed.
      "&PageSpeedImageRecompressionQuality=77",
      rewrite_query_.pagespeed_option_cookies().ToEscapedString());
}

TEST_F(RewriteQueryTest, CannotSetOptionsByCookiesWhenDisabled) {
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString in_query, in_cookies, out_query, out_req_string, out_resp_string;

  // We only do this to ensure that ParseAndScan returns non-NULL options.
  in_query = ("ModPagespeedFilters=-div_structure,+extend_cache_css");

  in_cookies =
      (" PageSpeedCssImageInlineMaxBytes   =  12345  "
       ";ModPagespeedFilters=+inline_images"  // Needed for:
       ";ModPagespeedImageInlineMaxBytes=67890"
       ";PageSpeedImageRecompressionQuality=77"
       ";ModPagespeedCssInlineMaxBytes=19");

  allow_options_to_be_set_by_cookies_ = false;  // Default, but let's be *sure*.
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, in_cookies, &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);

  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());

  // Everything should be default value.
  EXPECT_EQ(RewriteOptions::kDefaultCssImageInlineMaxBytes,
            options->CssImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultImageInlineMaxBytes,
            options->ImageInlineMaxBytes());
  EXPECT_EQ(RewriteOptions::kDefaultImageRecompressQuality,
            options->image_recompress_quality());
  EXPECT_EQ(RewriteOptions::kDefaultCssInlineMaxBytes,
            options->css_inline_max_bytes());

  // The query parameter options should still have taken effect.
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDivStructureDeprecated));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kExtendCacheCss));
}

// Note: In the next four tests we intentionally mix ModPagespeed* and
// PageSpeed* query params to make sure all combinations work and are respected.

TEST_F(RewriteQueryTest, MultipleQuery) {
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "PageSpeedFilters=inline_css&ModPagespeedCssInlineMaxBytes=10",
      "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_EQ(10, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, MultipleHeaders) {
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "",
      "ModPagespeedFilters:inline_css;PageSpeedCssInlineMaxBytes:10");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_EQ(10, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, MultipleQueryAndHeaders) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "ModPagespeedFilters=inline_css",
                   "ModPagespeedCssInlineMaxBytes:10");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_EQ(10, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, MultipleIgnoreUnrelated) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl,
                                               "PageSpeedFilters=inline_css"
                                               "&PageSpeedCssInlineMaxBytes=10"
                                               "&Unrelated1"
                                               "&Unrelated2="
                                               "&Unrelated3=value",
                                               "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_EQ(10, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, MultipleBroken) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl,
                                               "PageSpeedFilters=inline_css"
                                               "&PageSpeedCssInlineMaxBytes=10"
                                               "&PageSpeedFilters=bogus_filter",
                                               "");
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, MultipleInt64Params) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl,
                   "PageSpeedCssInlineMaxBytes=3"
                   "&PageSpeedImageInlineMaxBytes=5"
                   "&PageSpeedCssImageInlineMaxBytes=7"
                   "&PageSpeedJsInlineMaxBytes=11"
                   "&PageSpeedDomainShardCount=2",
                   "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_EQ(3, options->css_inline_max_bytes());
  EXPECT_EQ(5, options->ImageInlineMaxBytes());
  EXPECT_EQ(7, options->CssImageInlineMaxBytes());
  EXPECT_EQ(11, options->js_inline_max_bytes());
  EXPECT_EQ(2, options->domain_shard_count());
}

TEST_F(RewriteQueryTest, CssParseBoundIsNotSetPerRequest) {
  // Query parameter, request header, response header and cookie all name the
  // option; none of them may change it.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  request_headers.Add("PageSpeedCssParseMaxBytes", "0");
  response_headers.Add("PageSpeedCssParseMaxBytes", "0");
  allow_options_to_be_set_by_cookies_ = true;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "PageSpeedFilters=+rewrite_css&PageSpeedCssParseMaxBytes=0",
      "PageSpeedCssParseMaxBytes=0", &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultCssParseMaxBytes,
            options->css_parse_max_bytes());
  // It stays an ordinary query parameter.
  EXPECT_EQ("PageSpeedCssParseMaxBytes=0", out_query);

  // Nor can it be set through the scope a request is limited to.
  RewriteOptions scoped(factory()->thread_system());
  EXPECT_NE(RewriteOptions::kOptionOk,
            scoped.SetOptionFromQuery(RewriteOptions::kCssParseMaxBytes, "0"));
  EXPECT_EQ(RewriteOptions::kDefaultCssParseMaxBytes,
            scoped.css_parse_max_bytes());

  // Nor through the options segment of an optimized CSS URL.
  allow_related_options_ = true;
  const RewriteOptions* segment_options = ParseAndScan(
      AddOptionsToEncodedUrl(Encode(kTestDomain, "cf", "0", "a.css", "css"),
                             "cpmb=0"),
      "", "");
  EXPECT_TRUE(segment_options == nullptr ||
              segment_options->css_parse_max_bytes() ==
                  RewriteOptions::kDefaultCssParseMaxBytes);
}

TEST_F(RewriteQueryTest, OptionsNotArbitrary) {
  // Security sanity check: trying to set beacon URL
  // externally should not succeed.
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl,
      StrCat("PageSpeed", RewriteOptions::kBeaconUrl, "=", "evil.com"), "");
  EXPECT_TRUE(options == nullptr);
}

// The wait of a fetch with a negative rewrite deadline is the operator's to
// set: a request must not lengthen it, by a query parameter, a request header
// or the options segment of a resource URL.
TEST_F(RewriteQueryTest, NegativeDeadlineFetchWaitIsNotSetPerRequest) {
  const GoogleString name = RewriteOptions::kNegativeDeadlineFetchWaitMs;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, StrCat("PageSpeed", name, "=60000"), "");
  EXPECT_TRUE(options == nullptr ||
              options->negative_deadline_fetch_wait_ms() ==
                  RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs);
  options = ParseAndScan(kHtmlUrl, "", StrCat("PageSpeed", name, ":60000"));
  EXPECT_TRUE(options == nullptr ||
              options->negative_deadline_fetch_wait_ms() ==
                  RewriteOptions::kDefaultNegativeDeadlineFetchWaitMs);
  RewriteOptions scoped(factory()->thread_system());
  EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
            scoped.SetOptionFromQuery(name, "60000"));

  // The options segment of a resource URL refuses the whole segment.
  allow_related_options_ = true;
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(
                               Encode(kTestDomain, "cf", "0", "a.css", "css"),
                               "ndfw=60000"),
                           "", "") == nullptr);
}

TEST_F(RewriteQueryTest, FlattenLimitIsNotSetPerRequest) {
  GoogleString output_query, output_headers;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl,
      "PageSpeedFilters=+flatten_css_imports&PageSpeedCssFlattenMaxBytes=0",
      "PageSpeedCssFlattenMaxBytes:0", &output_query, &output_headers);
  ASSERT_TRUE(options != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultCssFlattenMaxBytes,
            options->css_flatten_max_bytes());
  // The parameter is an ordinary query parameter now: it is not removed from
  // the URL, and it is not recorded as a PageSpeed option.
  EXPECT_EQ("PageSpeedCssFlattenMaxBytes=0", output_query);
  EXPECT_EQ(1, rewrite_query_.pagespeed_query_params().size());
}

TEST_F(RewriteQueryTest, OutputQueryandHeaders) {
  GoogleString output_query, output_headers;
  ParseAndScan(kHtmlUrl,
               "ModPagespeedCssInlineMaxBytes=3"
               "&ModPagespeedImageInlineMaxBytes=5"
               "&ModPagespeedCssImageInlineMaxBytes=7"
               "&ModPagespeedJsInlineMaxBytes=11"
               "&ModPagespeedDomainShardCount=100"
               "&abc=1"
               "&def",
               "ModPagespeedFilters:inline_css;"
               "xyz:6;"
               "ModPagespeedFilters:remove_quotes",
               &output_query, &output_headers);
  EXPECT_EQ(output_query, "abc=1&def");
  EXPECT_EQ(output_headers, "GET  HTTP/1.0\r\nxyz: 6\r\n\r\n");
  ParseAndScan(kHtmlUrl, "ModPagespeedCssInlineMaxBytes=3", "", &output_query,
               &output_headers);
  EXPECT_EQ(output_query, "");
}

TEST_F(RewriteQueryTest, OutputQueryandHeadersPageSpeed) {
  GoogleString output_query, output_headers;
  ParseAndScan(kHtmlUrl,
               "PageSpeedCssInlineMaxBytes=3"
               "&PageSpeedImageInlineMaxBytes=5"
               "&PageSpeedCssImageInlineMaxBytes=7"
               "&PageSpeedJsInlineMaxBytes=11"
               "&PageSpeedDomainShardCount=100"
               "&abc=1"
               "&def",
               "PageSpeedFilters:inline_css;"
               "xyz:6;"
               "PageSpeedFilters:remove_quotes",
               &output_query, &output_headers);
  EXPECT_EQ(output_query, "abc=1&def");
  EXPECT_EQ(output_headers, "GET  HTTP/1.0\r\nxyz: 6\r\n\r\n");
  ParseAndScan(kHtmlUrl, "PageSpeedCssInlineMaxBytes=3", "", &output_query,
               &output_headers);
  EXPECT_EQ(output_query, "");
}

TEST_F(RewriteQueryTest, OutputQueryandHeadersPostRequest) {
  GoogleString output_query, output_req_headers, output_resp_headers;
  RequestHeaders request_headers;
  request_headers.set_method(RequestHeaders::kPost);
  request_headers.Add("ModPagespeedFilters", "inline_css");
  request_headers.Add("xyz", "6");
  request_headers.set_message_body("pqr");

  ParseAndScan(kHtmlUrl,
               "ModPagespeedCssInlineMaxBytes=3"
               "&abc=1"
               "&def",
               StringPiece(), &request_headers, nullptr, &output_query,
               &output_req_headers, &output_resp_headers);
  EXPECT_EQ(output_query, "abc=1&def");
  EXPECT_EQ(output_req_headers, "POST  HTTP/1.0\r\nxyz: 6\r\n\r\n");
  EXPECT_EQ(request_headers.message_body(), "pqr");
}

TEST_F(RewriteQueryTest, OutputQueryandHeadersPostRequestPageSpeed) {
  GoogleString output_query, output_req_headers, output_resp_headers;
  RequestHeaders request_headers;
  request_headers.set_method(RequestHeaders::kPost);
  request_headers.Add("PageSpeedFilters", "inline_css");
  request_headers.Add("xyz", "6");
  request_headers.set_message_body("pqr");

  ParseAndScan(kHtmlUrl,
               "PageSpeedCssInlineMaxBytes=3"
               "&abc=1"
               "&def",
               StringPiece(), &request_headers, nullptr, &output_query,
               &output_req_headers, &output_resp_headers);
  EXPECT_EQ(output_query, "abc=1&def");
  EXPECT_EQ(output_req_headers, "POST  HTTP/1.0\r\nxyz: 6\r\n\r\n");
  EXPECT_EQ(request_headers.message_body(), "pqr");
}

// Counts the mutations of the headers it holds.
class CountingRequestHeaders : public RequestHeaders {
 public:
  int num_updates() const { return num_updates_; }

 protected:
  void UpdateHook() override {
    ++num_updates_;
    RequestHeaders::UpdateHook();
  }

 private:
  int num_updates_ = 0;
};

// Many accepted option headers are removed together, with a number of header
// updates that does not grow with the number of option headers, and the
// headers that remain keep their order.
TEST_F(RewriteQueryTest, ManyOptionHeadersAreRemovedInOnePass) {
  const int kNumOptionHeaders = 500;
  CountingRequestHeaders request_headers;
  request_headers.Add("abc", "1");
  for (int i = 0; i < kNumOptionHeaders; ++i) {
    request_headers.Add(RewriteQuery::kPageSpeed,
                        StrCat("noscript", IntegerToString(i)));
  }
  request_headers.Add("xyz", "6");
  const int num_updates_before_scan = request_headers.num_updates();

  GoogleString output_query, output_req_headers, output_resp_headers;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", StringPiece(), &request_headers, nullptr,
                   &output_query, &output_req_headers, &output_resp_headers);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
  EXPECT_EQ(output_req_headers, "GET  HTTP/1.0\r\nabc: 1\r\nxyz: 6\r\n\r\n");
  EXPECT_GE(10, request_headers.num_updates() - num_updates_before_scan);
}

// Tests the ability to add an additional filter on the command-line based
// on whatever set is already installed in the configuration.
TEST_F(RewriteQueryTest, IncrementalAdd) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  options.EnableFilter(RewriteOptions::kStripScripts);
  Incremental("+debug", &options);
  EXPECT_TRUE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kDebug));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options.Enabled(RewriteOptions::kAddBaseTag));
  EXPECT_TRUE(options.modified());
}

// Same exact test as above, except that we omit the "+".  This wipes out
// the explicitly enabled filter in the configuration and also the core
// level.
TEST_F(RewriteQueryTest, NonIncrementalAdd) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  options.EnableFilter(RewriteOptions::kStripScripts);
  Incremental("debug", &options);
  EXPECT_FALSE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kDebug));
  EXPECT_FALSE(options.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options.modified());
}

// In this version we specify nothing, and that should erase the filters.
TEST_F(RewriteQueryTest, IncrementalEmpty) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  options.EnableFilter(RewriteOptions::kStripScripts);
  Incremental("", &options);
  EXPECT_FALSE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_FALSE(options.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options.modified());
}

TEST_F(RewriteQueryTest, IncrementalRemoveExplicit) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  options.EnableFilter(RewriteOptions::kStripScripts);
  Incremental("-strip_scripts", &options);
  EXPECT_FALSE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options.modified());
}

TEST_F(RewriteQueryTest, IncrementalRemoveFromCore) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  options.EnableFilter(RewriteOptions::kStripScripts);
  Incremental("-combine_css", &options);
  EXPECT_TRUE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_FALSE(options.Enabled(RewriteOptions::kCombineCss));
  EXPECT_TRUE(options.modified());
}

TEST_F(RewriteQueryTest, NoChangesShouldNotModify) {
  RewriteOptions options(factory()->thread_system());
  options.SetDefaultRewriteLevel(RewriteOptions::kCoreFilters);
  Incremental("+combine_css", &options);
  EXPECT_FALSE(options.Enabled(RewriteOptions::kStripScripts));
  EXPECT_TRUE(options.Enabled(RewriteOptions::kCombineCss));
  //
  // TODO(jmarantz): We would like at this point to have options show up
  // as unmodified.  However our implementation of query-params parsing
  // does not allow for this at this point, because it doesn't know
  // that it is working with the core filters.  Right now this is not
  // that important as the only usage of RewriteOptions::modified() is
  // in apache/mod_instaweb.cc which is just checking to see if there are
  // any directory-specific options set.
  //
  // EXPECT_FALSE(options.modified());
}

TEST_F(RewriteQueryTest, NoQueryValue) {
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "ModPagespeed=", "");
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, NoscriptQueryParamEmptyValue) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeed=noscript", "");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, NoscriptHeader) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "PageSpeed:noscript");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, NoscriptWithTrailingQuoteQueryParamEmptyValue) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeed=noscript'", "");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, NoscriptWithTrailingEscapedQuoteQueryParamEmptyValue) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeed=noscript%5c%22", "");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, NoscripWithTrailingQuotetHeader) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "PageSpeed:noscript'");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, NoscripWithTrailingQuestionMarkHeader) {
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "PageSpeed:noscript?");
  ASSERT_TRUE(options != nullptr);
  RewriteOptions::FilterVector filter_vector;
  options->GetEnabledFiltersRequiringScriptExecution(&filter_vector);
  EXPECT_TRUE(filter_vector.empty());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kLazyloadImages));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));
}

TEST_F(RewriteQueryTest, JpegRecompressionQuality) {
  const char kQuery[] = "PageSpeedJpegRecompressionQuality=73";
  GoogleString query, req;
  const RewriteOptions* options =
      ParseAndScan(image_url_, kQuery, "", &query, &req);
  EXPECT_TRUE(options != nullptr);
  EXPECT_STREQ("", query);
  EXPECT_EQ(73, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, RequestOptionOverrideWithIncorrectToken) {
  const char kQuery[] =
      "PageSpeedJpegRecompressionQuality=88&PageSpeedRequestOptionOverride=def";
  GoogleString query, req;
  request_option_override_ = "abc";
  const RewriteOptions* options =
      ParseAndScan(image_url_, kQuery, "", &query, &req);
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, RequestOptionOverride) {
  const char kQuery[] =
      "PageSpeedJpegRecompressionQuality=73&PageSpeedRequestOptionOverride=abc";
  GoogleString query, req;
  request_option_override_ = "abc";
  const RewriteOptions* options =
      ParseAndScan(image_url_, kQuery, "", &query, &req);
  EXPECT_EQ(73, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, RequestOptionOverrideProvidedWhenNotRequired) {
  const char kQuery[] =
      "PageSpeedJpegRecompressionQuality=73&PageSpeedRequestOptionOverride=abc";
  GoogleString query, req;
  const RewriteOptions* options =
      ParseAndScan(image_url_, kQuery, "", &query, &req);
  EXPECT_EQ(73, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, RequestOptionOverrideNotProvidedWhenRequired) {
  const char kQuery[] = "PageSpeedJpegRecompressionQuality=73";
  GoogleString query, req;
  request_option_override_ = "abc";
  const RewriteOptions* options =
      ParseAndScan(image_url_, kQuery, "", &query, &req);
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, ResponseOverrideTokenHonouredAndRemoved) {
  // The origin's token unlocks its option headers.  The option headers and
  // the token are all removed from the response.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  request_option_override_ = "abc";
  response_headers.Add("PageSpeedFilters", "remove_quotes");
  response_headers.Add("PageSpeedRequestOptionOverride", "abc");
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "", StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_EQ(0, response_headers.NumAttributes());
}

TEST_F(RewriteQueryTest, ResponseOverrideTokenRemovedWhenWrong) {
  // A token that does not match unlocks nothing and is removed all the same.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  request_option_override_ = "abc";
  response_headers.Add("PageSpeedFilters", "remove_quotes");
  response_headers.Add("ModPagespeedRequestOptionOverride", "def");
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "", StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  EXPECT_TRUE(options == nullptr);
  ASSERT_EQ(1, response_headers.NumAttributes());
  EXPECT_STREQ("PageSpeedFilters", response_headers.Name(0));
}

TEST_F(RewriteQueryTest, ResponseOverrideTokenRemovedWhenNotConfigured) {
  // Without the directive the token means nothing; it is still removed.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  response_headers.Add("PageSpeedRequestOptionOverride", "abc");
  response_headers.Add("Content-Type", "text/html");
  ParseAndScan(kHtmlUrl, "", StringPiece(), &request_headers, &response_headers,
               &out_query, &out_req_string, &out_resp_string);
  ASSERT_EQ(1, response_headers.NumAttributes());
  EXPECT_STREQ("Content-Type", response_headers.Name(0));
}

TEST_F(RewriteQueryTest, ResponseOverrideTokenRemovedOnInvalidQuery) {
  // An invalid query value ends the scan before the response headers are
  // read; the token is removed anyway.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  request_option_override_ = "abc";
  response_headers.Add("PageSpeedRequestOptionOverride", "abc");
  EXPECT_EQ(
      RewriteQuery::kInvalid,
      Parse(kHtmlUrl, "PageSpeed=junk", StringPiece(), &request_headers,
            &response_headers, &out_query, &out_req_string, &out_resp_string));
  EXPECT_EQ(0, response_headers.NumAttributes());
}

TEST_F(RewriteQueryTest, ResponseOverrideTokenRemovedOnInvalidRequestHeader) {
  // Same when the invalid value is in a request header.
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  request_option_override_ = "abc";
  request_headers.Add("PageSpeed", "junk");
  response_headers.Add("PageSpeedRequestOptionOverride", "abc");
  EXPECT_EQ(
      RewriteQuery::kInvalid,
      Parse(kHtmlUrl, "", StringPiece(), &request_headers, &response_headers,
            &out_query, &out_req_string, &out_resp_string));
  EXPECT_EQ(0, response_headers.NumAttributes());
}

TEST_F(RewriteQueryTest, OverrideTokenNameIgnoresCase) {
  EXPECT_TRUE(RewriteQuery::IsRequestOptionOverrideName(
      "PageSpeedRequestOptionOverride"));
  EXPECT_TRUE(RewriteQuery::IsRequestOptionOverrideName(
      "modpagespeedrequestoptionoverride"));
  EXPECT_FALSE(RewriteQuery::IsRequestOptionOverrideName("PageSpeedFilters"));
  EXPECT_FALSE(RewriteQuery::IsRequestOptionOverrideName("PageSpeed"));
}

TEST_F(RewriteQueryTest, OptionHeaderNamesIgnoreCase) {
  // HTTP/2 and HTTP/3 carry header names in lower case.
  for (const char* prefix : {"pagespeed", "modpagespeed", "PAGESPEED"}) {
    GoogleString out_query, out_req;
    const RewriteOptions* options =
        ParseAndScan(kHtmlUrl, "", StrCat(prefix, ":off"), &out_query,
                     &out_req);
    ASSERT_TRUE(options != nullptr) << prefix;
    EXPECT_FALSE(options->enabled()) << prefix;
    EXPECT_EQ(GoogleString::npos, out_req.find(prefix)) << out_req;

    options = ParseAndScan(
        kHtmlUrl, "",
        StrCat(prefix, "filters:remove_quotes,inline_images;", prefix,
               "imageinlinemaxbytes:1234;x-other:1"),
        &out_query, &out_req);
    ASSERT_TRUE(options != nullptr) << prefix;
    EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes)) << prefix;
    EXPECT_EQ(1234, options->ImageInlineMaxBytes()) << prefix;
    EXPECT_EQ(GoogleString::npos, out_req.find(prefix)) << out_req;
    EXPECT_NE(GoogleString::npos, out_req.find("x-other")) << out_req;
  }
}

TEST_F(RewriteQueryTest, OptionResponseHeaderNamesIgnoreCase) {
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  response_headers.Add("pagespeedfilters", "remove_quotes");
  EXPECT_EQ(
      RewriteQuery::kSuccess,
      Parse(kHtmlUrl, "", StringPiece(), &request_headers, &response_headers,
            &out_query, &out_req_string, &out_resp_string));
  EXPECT_TRUE(
      rewrite_query_.options()->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_EQ(0, response_headers.NumAttributes());
}

TEST_F(RewriteQueryTest, RequestOptionOverrideHeaderNameIgnoresCase) {
  // The token in a header with a lower-case name counts like any other: the
  // right value allows every option, a wrong one makes them all ignored.
  allow_all_request_options_ = false;
  request_option_override_ = "abc";
  GoogleString out_query, out_req;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "",
      "pagespeedfilters:remove_quotes;pagespeedrequestoptionoverride:abc",
      &out_query, &out_req);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_TRUE(
      ParseAndScan(
          kHtmlUrl, "",
          "pagespeedfilters:remove_quotes;pagespeedrequestoptionoverride:no",
          &out_query, &out_req) == nullptr);
}

TEST_F(RewriteQueryTest, QueryAndCookieOptionNamesKeepTheirCase) {
  // A site may use such a parameter itself.
  allow_options_to_be_set_by_cookies_ = true;
  GoogleString out_query, out_req;
  EXPECT_TRUE(ParseAndScan(kHtmlUrl, "pagespeed=off", "", &out_query,
                           &out_req) == nullptr);
  EXPECT_STREQ("pagespeed=off", out_query);
  EXPECT_TRUE(ParseAndScan(kHtmlUrl, "", "Cookie:pagespeed=off", &out_query,
                           &out_req) == nullptr);
}

TEST_F(RewriteQueryTest, LoggedQueryValuesAreEscaped) {
  // A rejected value from the query is quoted in a warning.  Control
  // characters in it are escaped, so the warning stays one message line.
  RequestContextPtr null_request_context;
  GoogleUrl bad_mode(StrCat(kHtmlUrl, "?PageSpeed=x%0Asecond"));
  EXPECT_EQ(RewriteQuery::kInvalid,
            rewrite_query_.Scan(false, false, false, "", null_request_context,
                                factory(), server_context(), &bad_mode, nullptr,
                                nullptr, message_handler()));
  GoogleUrl bad_filter(StrCat(kHtmlUrl, "?PageSpeedFilters=x%0Asecond"));
  rewrite_query_.Scan(false, false, false, "", null_request_context, factory(),
                      server_context(), &bad_filter, nullptr, nullptr,
                      message_handler());

  GoogleString messages;
  StringWriter writer(&messages);
  message_handler()->Dump(&writer);
  EXPECT_NE(GoogleString::npos,
            messages.find("Invalid value for PageSpeed: x\\nsecond"))
      << messages;
  EXPECT_NE(GoogleString::npos,
            messages.find("Invalid filter name: x\\nsecond"))
      << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("\nWsecond")) << messages;
}

// The tests below cover the default access of a visitor's request: it may
// switch PageSpeed off, disable filters and enable core filters, and nothing
// else.  Every other filter or option in the request is stripped and
// ignored, and the request is not refused.

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyIgnoresNonCoreFilterInQuery) {
  allow_all_request_options_ = false;
  GoogleString out_query, out_req;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "a=b&PageSpeedFilters=%2Bremove_quotes,%2Bdebug", "",
      &out_query, &out_req);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kDebug));
  EXPECT_STREQ("a=b", out_query);
  EXPECT_EQ(1, rewrite_query_.pagespeed_query_params().size());
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyAppliesCoreFiltersInQuery) {
  allow_all_request_options_ = false;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "PageSpeedFilters=%2Binline_css,-combine_css,%2Bremove_quotes",
      "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyListRunsOnlyItsCoreFilters) {
  allow_all_request_options_ = false;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "PageSpeedFilters=rewrite_css,remove_quotes,testing", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  // 'testing' names the core filters and some others; only the core ones
  // are enabled.
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));
  for (int i = 0; i < RewriteOptions::kEndOfFilters; ++i) {
    RewriteOptions::Filter filter = static_cast<RewriteOptions::Filter>(i);
    if (filter != RewriteOptions::kHtmlWriterFilter &&
        options->Enabled(filter)) {
      EXPECT_TRUE(RewriteOptions::IsCoreFilter(filter))
          << RewriteOptions::FilterName(filter);
    }
  }
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyIgnoresNonCoreFilterInHeader) {
  allow_all_request_options_ = false;
  GoogleString out_query, out_req;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "", "PageSpeedFilters:+remove_quotes,-inline_css",
      &out_query, &out_req);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kInlineCss));
  EXPECT_EQ(GoogleString::npos, out_req.find("PageSpeedFilters")) << out_req;
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyIgnoresNonCoreFilterInCookie) {
  allow_all_request_options_ = false;
  allow_options_to_be_set_by_cookies_ = true;
  RequestHeaders request_headers;
  GoogleString out_query, out_req, out_resp;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", "PageSpeedFilters=%2bremove_quotes",
                   &request_headers, nullptr, &out_query, &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRemoveQuotes));
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyIgnoresOtherOptions) {
  allow_all_request_options_ = false;
  allow_options_to_be_set_by_cookies_ = true;
  RequestHeaders request_headers;
  request_headers.Add("PageSpeedJsInlineMaxBytes", "7");
  GoogleString out_query, out_req, out_resp;
  // A value that would be refused if it were parsed is ignored as well: the
  // request is still served.
  EXPECT_EQ(
      RewriteQuery::kSuccess,
      Parse(kHtmlUrl,
            "a=b&PageSpeedCssInlineMaxBytes=3&PageSpeedEnrollExperiment=on"
            "&PageSpeedJpegRecompressionQuality=oops",
            "PageSpeedMaxCombinedCssBytes=5", &request_headers, nullptr,
            &out_query, &out_req, &out_resp));
  const RewriteOptions* options = rewrite_query_.options();
  ASSERT_TRUE(options != nullptr);
  EXPECT_EQ(RewriteOptions::kDefaultCssInlineMaxBytes,
            options->css_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultJsInlineMaxBytes,
            options->js_inline_max_bytes());
  EXPECT_EQ(RewriteOptions::kDefaultMaxCombinedCssBytes,
            options->max_combined_css_bytes());
  EXPECT_FALSE(options->enroll_experiment());
  EXPECT_STREQ("a=b", out_query);
  EXPECT_EQ(GoogleString::npos, out_req.find("PageSpeedJsInlineMaxBytes"))
      << out_req;
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyKeepsOffNoscriptAndDisable) {
  allow_all_request_options_ = false;
  const RewriteOptions* options = ParseAndScan(kHtmlUrl, "PageSpeed=off", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());

  options = ParseAndScan(kHtmlUrl, "PageSpeed=noscript", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kHandleNoscriptRedirect));

  options = ParseAndScan(kHtmlUrl, "", "PageSpeedFilters:-rewrite_css");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));

  options = ParseAndScan(kHtmlUrl, "PageSpeedFilters=", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyStillRefusesUnknownFilter) {
  allow_all_request_options_ = false;
  EXPECT_TRUE(ParseAndScan(kHtmlUrl, "PageSpeedFilters=%2Bno_such_filter",
                           "") == nullptr);
}

TEST_F(RewriteQueryTest, RequestOptionsCoreOnlyAllowsResponseHeaderOptions) {
  allow_all_request_options_ = false;
  RequestHeaders request_headers;
  ResponseHeaders response_headers;
  response_headers.Add("PageSpeedFilters", "+remove_quotes");
  response_headers.Add("PageSpeedCssInlineMaxBytes", "3");
  GoogleString out_query, out_req, out_resp;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", StringPiece(), &request_headers,
                   &response_headers, &out_query, &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_EQ(3, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, RequestOptionsAllowedByOperator) {
  allow_all_request_options_ = true;
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl,
      "PageSpeedFilters=%2Bremove_quotes&PageSpeedCssInlineMaxBytes=3", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_EQ(3, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, RequestOptionsAllowedWithOverrideTokenInQuery) {
  allow_all_request_options_ = false;
  request_option_override_ = "abc";
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl,
      "PageSpeedFilters=%2Bremove_quotes&PageSpeedCssInlineMaxBytes=3"
      "&PageSpeedRequestOptionOverride=abc",
      "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_EQ(3, options->css_inline_max_bytes());
}

TEST_F(RewriteQueryTest, RequestOptionsAllowedWithOverrideTokenInHeader) {
  allow_all_request_options_ = false;
  request_option_override_ = "abc";
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "",
      "PageSpeedFilters:+remove_quotes;PageSpeedRequestOptionOverride:abc");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
}

TEST_F(RewriteQueryTest, GenerateEmptyResourceOption) {
  EXPECT_EQ("", RewriteQuery::GenerateResourceOption("ic", rewrite_driver()));
}

TEST_F(RewriteQueryTest, GenerateResourceOptionRecompressImages) {
  options()->EnableFilter(RewriteOptions::kRecompressJpeg);  // relevant
  options()->EnableFilter(RewriteOptions::kCombineCss);      // not relevant
  options()->set_image_jpeg_recompress_quality(70);
  EXPECT_EQ("rj+iq=70",
            RewriteQuery::GenerateResourceOption("ic", rewrite_driver()));
  EXPECT_EQ("", RewriteQuery::GenerateResourceOption("jm", rewrite_driver()));

  // TODO(jmarantz): add support for CSS/JS options & test.
  // TODO(jmarantz): test all relevant filter/option combinations.
}

TEST_F(RewriteQueryTest, GenerateResourceOptionForUnregisteredIdIsEmpty) {
  // An ID with no registered RewriteFilter yields no options segment, even
  // with options in URLs on and settings that differ from the defaults.
  options()->set_add_options_to_urls(true);
  options()->EnableFilter(RewriteOptions::kFlattenCssImports);
  options()->set_css_flatten_max_bytes(4321);
  EXPECT_EQ("", RewriteQuery::GenerateResourceOption(
                    RewriteOptions::kCssImportFlattenerId, rewrite_driver()));
  EXPECT_EQ("", RewriteQuery::GenerateResourceOption("qz", rewrite_driver()));
}

TEST_F(RewriteQueryTest, ResourceNamerForUnregisteredIdHasNoOptions) {
  options()->set_add_options_to_urls(true);
  options()->EnableFilter(RewriteOptions::kFlattenCssImports);
  ResourceNamer namer;
  namer.set_options("stale");
  rewrite_driver()->PopulateResourceNamer(RewriteOptions::kCssImportFlattenerId,
                                          "own-sheet.css", &namer);
  EXPECT_EQ(RewriteOptions::kCssImportFlattenerId, namer.id());
  EXPECT_EQ("own-sheet.css", namer.name());
  EXPECT_EQ("", namer.options());
}

TEST_F(RewriteQueryTest, DontAllowArbitraryOptionsForNonPagespeedResources) {
  allow_related_options_ = true;
  // The kHtmlUrl is a .jsp, which is not .pagespeed.
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PsolOpt=rj,iq:70", "");
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, DontAllowArbitraryOptionsWhenDisabled) {
  GoogleString image = AddOptionsToEncodedUrl(image_url_, "rj+iq=70");
  const RewriteOptions* options = ParseAndScan(image, "", "");
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, CanQueryRecompressImages) {
  const RewriteOptions* options = ParseAndScanImageOptions("rj+iq=70", "", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_EQ(70, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, CanOverrideRecompressImagesWithQuery) {
  const RewriteOptions* options = ParseAndScanImageOptions(
      "rj+iq=70", "PageSpeedJpegRecompressionQuality=71", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_EQ(71, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, CanOverrideRecompressImagesWithReqHeaders) {
  const RewriteOptions* options = ParseAndScanImageOptions(
      "rj+iq=70", "", "PageSpeedJpegRecompressionQuality:72");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_EQ(72, options->ImageJpegQuality());
}

TEST_F(RewriteQueryTest, CanOverrideRecompressImagesWithBoth) {
  const RewriteOptions* options = ParseAndScanImageOptions(
      "rj+iq=70", "PageSpeedJpegRecompressionQuality=71",
      "PageSpeedJpegRecompressionQuality:72");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRecompressJpeg));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
  EXPECT_EQ(72, options->ImageJpegQuality()) << "req-headers win.";
}

TEST_F(RewriteQueryTest, OnlyAllowWhitelistedResources) {
  allow_related_options_ = true;

  // whitelisted by "ic"
  GoogleString image = AddOptionsToEncodedUrl(image_url_, "rj");
  EXPECT_TRUE(ParseAndScan(image, "", "") != nullptr);
  image = AddOptionsToEncodedUrl(image_url_, "iq=70");
  EXPECT_TRUE(ParseAndScan(image, "", "") != nullptr);

  // not whitelisted by "ic"
  image = AddOptionsToEncodedUrl(image_url_, "cc");
  EXPECT_TRUE(ParseAndScan(image_url_, "", "") == nullptr);
  image = AddOptionsToEncodedUrl(image_url_, "rdm=10");
  EXPECT_TRUE(ParseAndScan(image_url_, "", "") == nullptr);
}

// The stylesheet flatten limit is not settable per request: an options
// segment that names it is refused as a whole, whether its value would lower
// or raise the configured limit, and the request keeps the configured value.
namespace {

// A filter whose URL options list names the given options, to check what an
// options segment may set whatever a real filter lists.
class ListedOptionsFilter : public RewriteFilter {
 public:
  ListedOptionsFilter(RewriteDriver* driver, StringPieceVector options)
      : RewriteFilter(driver), options_(std::move(options)) {
    std::sort(options_.begin(), options_.end());
  }

  const char* id() const override { return "lo"; }
  const char* Name() const override { return "ListedOptions"; }
  void StartDocumentImpl() override {}
  void StartElementImpl(HtmlElement* element) override {}
  void EndElementImpl(HtmlElement* element) override {}
  const StringPieceVector* RelatedOptions() const override { return &options_; }

 private:
  StringPieceVector options_;
};

}  // namespace

// An options segment sets only options valid at directory scope or narrower,
// whatever a filter lists: a server or process setting is refused.
TEST_F(RewriteQueryTest, OptionSegmentCannotSetServerScopeOption) {
  ListedOptionsFilter filter(
      rewrite_driver(), {RewriteOptions::kMaxCacheableResponseContentLength,
                         RewriteOptions::kImageJpegRecompressionQuality});
  const int64 configured = server_context()
                               ->global_options()
                               ->max_cacheable_response_content_length();
  const GoogleString server_value = Integer64ToString(configured / 2 + 1);

  std::unique_ptr<RewriteOptions> parsed(
      server_context()->factory()->NewRewriteOptionsForQuery());
  EXPECT_EQ(RewriteQuery::kInvalid,
            ParseResourceOptionForTest(StrCat("rcl=", server_value),
                                       parsed.get(), &filter));
  EXPECT_NE(configured / 2 + 1,
            parsed->max_cacheable_response_content_length());

  // A listed option of query scope is still accepted.
  parsed.reset(server_context()->factory()->NewRewriteOptionsForQuery());
  EXPECT_EQ(RewriteQuery::kSuccess,
            ParseResourceOptionForTest("iq=61", parsed.get(), &filter));
}

TEST_F(RewriteQueryTest, OptionSegmentNamingFlattenLimitIsRefused) {
  const RewriteFilter* css_filter =
      server_context()->FindFilterForDecoding(RewriteOptions::kCssFilterId);
  ASSERT_TRUE(css_filter != nullptr);
  const GoogleString lower = StrCat(
      "cf=", Integer64ToString(RewriteOptions::kDefaultCssFlattenMaxBytes / 4));
  const GoogleString higher = StrCat(
      "cf=", Integer64ToString(RewriteOptions::kDefaultCssFlattenMaxBytes + 7));
  std::unique_ptr<RewriteOptions> parsed(
      server_context()->factory()->NewRewriteOptionsForQuery());
  EXPECT_EQ(RewriteQuery::kInvalid,
            ParseResourceOptionForTest(lower, parsed.get(), css_filter));
  parsed.reset(server_context()->factory()->NewRewriteOptionsForQuery());
  EXPECT_EQ(RewriteQuery::kInvalid,
            ParseResourceOptionForTest(StrCat("cii=900+", higher), parsed.get(),
                                       css_filter));

  allow_related_options_ = true;
  const GoogleString stylesheet =
      Encode(kTestDomain, "cf", "0", "own-sheet.css", "css");
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, lower), "", "") ==
              nullptr);
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, higher), "",
                           "") == nullptr);
  // An option the stylesheet filter still lists stays accepted.
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, "cii=900"), "",
                           "") != nullptr);
}

// An options segment that names a server-side work limit is refused as a
// whole: one value past each default, so that a value that would loosen the
// limit is what the URL tries to carry. The options the filters do list stay
// accepted with their value.
TEST_F(RewriteQueryTest, OptionSegmentNamingWorkLimitIsRefused) {
  allow_related_options_ = true;
  const GoogleString resolution = StrCat(
      "irlb=",
      Integer64ToString(RewriteOptions::kDefaultImageResolutionLimitBytes + 1));
  const GoogleString concurrency = StrCat(
      "im=",
      IntegerToString(RewriteOptions::kDefaultImageMaxRewritesAtOnce + 1));
  EXPECT_TRUE(ParseAndScanImageOptions(resolution, "", "") == nullptr);
  EXPECT_TRUE(ParseAndScanImageOptions(StrCat("rj+", concurrency), "", "") ==
              nullptr);
  const RewriteOptions* image_options = ParseAndScanImageOptions("rj", "", "");
  ASSERT_TRUE(image_options != nullptr);
  EXPECT_TRUE(image_options->Enabled(RewriteOptions::kRecompressJpeg));

  const GoogleString stylesheet =
      Encode(kTestDomain, "cf", "0", "style.css", "css");
  const GoogleString segment_size = StrCat(
      "uss=", IntegerToString(RewriteOptions::kDefaultMaxUrlSegmentSize + 1));
  const GoogleString url_size =
      StrCat("us=", IntegerToString(RewriteOptions::kDefaultMaxUrlSize + 1));
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, segment_size), "",
                           "") == nullptr);
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, url_size), "",
                           "") == nullptr);
  // CssImageInlineMaxBytes is one the stylesheet filter lists.
  const GoogleString css_image_bytes = StrCat(
      "cii=",
      Integer64ToString(RewriteOptions::kDefaultImageInlineMaxBytes / 2));
  EXPECT_TRUE(ParseAndScan(AddOptionsToEncodedUrl(stylesheet, css_image_bytes),
                           "", "") != nullptr);
}

TEST_F(RewriteQueryTest, ClientOptionsEmptyHeader) {
  RequestHeaders request_headers;

  TestClientOptions(&request_headers, false, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, ClientOptionsMultipleHeaders) {
  RequestHeaders request_headers;

  request_headers.Add(HttpAttributes::kXPsaClientOptions, "v=1,iqp=3,m=0");
  request_headers.Add(HttpAttributes::kXPsaClientOptions, "v=1,iqp=3,m=0");
  TestClientOptions(&request_headers, false, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, ClientOptionsOrder1) {
  RequestHeaders request_headers;

  request_headers.Replace(HttpAttributes::kXPsaClientOptions, "v=1,iqp=2,m=0");
  // Image quality is set.
  TestClientOptions(&request_headers, true, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityMedium);
}

TEST_F(RewriteQueryTest, ClientOptionsOrder2) {
  RequestHeaders request_headers;

  // The order of name-value pairs does not matter.
  // Not-supported parts are ignored.
  request_headers.Replace(HttpAttributes::kXPsaClientOptions,
                          "m=0,iqp=3,v=1,xyz=100,zyx=,yzx");
  TestClientOptions(&request_headers, true, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityHigh);
}

TEST_F(RewriteQueryTest, ClientOptionsCaseInsensitive) {
  RequestHeaders request_headers;
  GoogleString lower(HttpAttributes::kXPsaClientOptions);
  LowerString(&lower);

  request_headers.Replace(lower, "v=1,iqp=3,m=1");
  // Image quality is set.
  TestClientOptions(&request_headers, true, /* expected_parsing_result */
                    RewriteQuery::kProxyModeNoImageTransform,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, ClientOptionsNonDefaultProxyMode) {
  RequestHeaders request_headers;

  // Image quality is ignored if mode is not Default.
  request_headers.Replace(HttpAttributes::kXPsaClientOptions, "v=1,iqp=2,m=1");
  TestClientOptions(&request_headers, true, /* expected_parsing_result */
                    RewriteQuery::kProxyModeNoImageTransform,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, ClientOptionsValidVersionBadOptions) {
  RequestHeaders request_headers;

  // A valid version with bad options.
  request_headers.Replace(HttpAttributes::kXPsaClientOptions,
                          "v=1,iqp=2m=1,iqp=");
  TestClientOptions(&request_headers, true, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, ClientOptionsInvalidVersion) {
  RequestHeaders request_headers;

  request_headers.Replace(HttpAttributes::kXPsaClientOptions, "iqp=2,m=1,v=2");
  TestClientOptions(&request_headers, false, /* expected_parsing_result */
                    RewriteQuery::kProxyModeDefault,
                    DeviceProperties::kImageQualityDefault);
}

TEST_F(RewriteQueryTest, CacheControlNoTransform) {
  RequestHeaders request_headers;
  request_headers.Replace(HttpAttributes::kCacheControl, "no-transform");

  ResponseHeaders response_headers;
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
  EXPECT_TRUE(request_headers.Lookup1(HttpAttributes::kCacheControl) !=
              nullptr);
}

TEST_F(RewriteQueryTest, CacheControlNoTransformInAnySpelling) {
  // No-transform turns optimization off however the client spells it.
  for (const char* cache_control :
       {"No-Transform", "max-age=0, no-transform", "x-ext; no-transform"}) {
    RequestHeaders request_headers;
    request_headers.Replace(HttpAttributes::kCacheControl, cache_control);
    ResponseHeaders response_headers;
    GoogleString in_query, out_query, out_req_string, out_resp_string;
    const RewriteOptions* options = ParseAndScan(
        kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
        &out_query, &out_req_string, &out_resp_string);
    ASSERT_TRUE(options != nullptr) << cache_control;
    EXPECT_FALSE(options->enabled()) << cache_control;
  }
}

TEST_F(RewriteQueryTest, IgnoredNoTransformLeavesNoTrace) {
  rewrite_query_.set_ignored_client_directives(kIgnoreNoTransform);
  RequestHeaders request_headers;
  request_headers.Replace(HttpAttributes::kCacheControl,
                          "no-cache, no-transform");
  ResponseHeaders response_headers;
  GoogleString out_query, out_req_string, out_resp_string;
  // No options of its own: the request has the cache key of any other.
  EXPECT_TRUE(ParseAndScan(kHtmlUrl, "Cache-Control=no-transform",
                           StringPiece(), &request_headers, &response_headers,
                           &out_query, &out_req_string,
                           &out_resp_string) == nullptr);
  EXPECT_STREQ("no-cache, no-transform",
               request_headers.LookupJoined(HttpAttributes::kCacheControl));

  // Next to an option of the client, that option is all that applies.
  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, "Cache-Control=no-transform&PageSpeedFilters=-rewrite_css",
      StringPiece(), &request_headers, &response_headers, &out_query,
      &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->enabled());
  EXPECT_STREQ("Cache-Control=no-transform", out_query);

  // It is about the client: the site's own no-transform still counts.
  response_headers.Replace(HttpAttributes::kCacheControl, "no-transform");
  options = ParseAndScan(kHtmlUrl, "", StringPiece(), &request_headers,
                         &response_headers, &out_query, &out_req_string,
                         &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, IgnoringReloadsHonoursNoTransform) {
  rewrite_query_.set_ignored_client_directives(kIgnoreReloadHtml |
                                               kIgnoreReloadFiles);
  RequestHeaders request_headers;
  request_headers.Replace(HttpAttributes::kCacheControl, "no-transform");
  GoogleString out_query, out_req_string, out_resp_string;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", StringPiece(), &request_headers, nullptr,
                   &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());
}

TEST_F(RewriteQueryTest, TheDomainsValueDecidesAboutNoTransform) {
  std::unique_ptr<RewriteOptions> directory(options()->Clone());
  directory->set_ignored_client_directives(kIgnoreNoTransform);
  for (const RewriteOptions* domain_options :
       {static_cast<const RewriteOptions*>(nullptr),
        static_cast<const RewriteOptions*>(directory.get())}) {
    RequestHeaders request_headers;
    request_headers.Replace(HttpAttributes::kCacheControl, "no-transform");
    GoogleUrl url(kHtmlUrl);
    RewriteQuery query;
    ASSERT_TRUE(server_context()->GetQueryOptions(
        RequestContextPtr(), domain_options, &url, &request_headers, nullptr,
        &query));
    EXPECT_EQ(domain_options != nullptr, query.options() == nullptr);
    // Counted where ignoring it changed the answer.
    EXPECT_EQ(domain_options != nullptr ? 1 : 0,
              statistics()->GetVariable("client_directives_ignored")->Get());
  }
}

TEST_F(RewriteQueryTest, DisableFiltersWithXHR) {
  RequestHeaders request_headers;
  request_headers.Replace(HttpAttributes::kXRequestedWith,
                          HttpAttributes::kXmlHttpRequest);

  ResponseHeaders response_headers;
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  EXPECT_EQ(
      RewriteQuery::kSuccess,
      Parse(kHtmlUrl, in_query, StringPiece(), &request_headers,
            &response_headers, &out_query, &out_req_string, &out_resp_string));
  std::unique_ptr<RewriteOptions> options(rewrite_query_.options()->Clone());

  // Convert disabled -> forbidden for easier testing.
  options->set_forbid_all_disabled_filters(true);

  // defer_js, mobilize generaly require JS.
  EXPECT_TRUE(options->Forbidden(RewriteOptions::kDeferJavascript));
  EXPECT_TRUE(options->Forbidden(RewriteOptions::kMobilize));
  EXPECT_TRUE(options->Forbidden(RewriteOptions::kMoveCssToHead));
  EXPECT_TRUE(options->Forbidden(RewriteOptions::kAddInstrumentation));

  // rewrite_css doesn't, and shouldn't be defaulted on, either.
  EXPECT_FALSE(options->Forbidden(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
}

TEST_F(RewriteQueryTest, CacheControlPrivateNoTransformResponse) {
  RequestHeaders request_headers;

  ResponseHeaders response_headers;
  response_headers.Replace(HttpAttributes::kCacheControl,
                           "private, no-transform");
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  ASSERT_TRUE(options != nullptr);
  EXPECT_FALSE(options->enabled());

  // Check that we don't strip either of the cache-control values.
  EXPECT_TRUE(
      response_headers.HasValue(HttpAttributes::kCacheControl, "private"));
  EXPECT_TRUE(
      response_headers.HasValue(HttpAttributes::kCacheControl, "no-transform"));
}

TEST_F(RewriteQueryTest, NoCustomOptionsWithCacheControlPrivate) {
  RequestHeaders request_headers;

  ResponseHeaders response_headers;
  response_headers.Replace(HttpAttributes::kCacheControl, "private");
  GoogleString in_query, out_query, out_req_string, out_resp_string;

  const RewriteOptions* options = ParseAndScan(
      kHtmlUrl, in_query, StringPiece(), &request_headers, &response_headers,
      &out_query, &out_req_string, &out_resp_string);
  EXPECT_TRUE(options == nullptr);
}

TEST_F(RewriteQueryTest, PageSpeedQueryParamsAreExtracted) {
  GoogleUrl gurl(
      "http://test.com/?a=b&"
      "ModPagespeedFilters=debug&"
      "x=y&"
      "ModPagespeedCssInlineMaxBytes=123");
  RequestContextPtr null_request_context;
  EXPECT_EQ(RewriteQuery::kSuccess,
            rewrite_query_.Scan(
                allow_related_options_, allow_options_to_be_set_by_cookies_,
                allow_all_request_options_, request_option_override_,
                null_request_context, factory(), server_context(), &gurl,
                nullptr, nullptr, message_handler()));
  EXPECT_STREQ("http://test.com/?a=b&x=y", gurl.Spec());
  EXPECT_EQ(2, rewrite_query_.pagespeed_query_params().size());
  EXPECT_STREQ(
      "ModPagespeedFilters=debug&"
      "ModPagespeedCssInlineMaxBytes=123",
      rewrite_query_.pagespeed_query_params().ToEscapedString());
}

TEST_F(RewriteQueryTest, PageSpeedStickyQueryParametersTokenIsExtracted) {
  // First test that no token is extracted if not specified.
  RequestContextPtr request_context(CreateRequestContext());
  GoogleUrl gurl("http://test.com/?PageSpeedFilters=debug");
  EXPECT_EQ(RewriteQuery::kSuccess,
            rewrite_query_.Scan(
                allow_related_options_, allow_options_to_be_set_by_cookies_,
                allow_all_request_options_, request_option_override_,
                request_context, factory(), server_context(), &gurl, nullptr,
                nullptr, message_handler()));
  EXPECT_STREQ("http://test.com/", gurl.Spec());
  EXPECT_EQ(1, rewrite_query_.pagespeed_query_params().size());
  EXPECT_STREQ("PageSpeedFilters=debug",
               rewrite_query_.pagespeed_query_params().ToEscapedString());
  EXPECT_STREQ("", request_context->sticky_query_parameters_token());
  // Then test that the token is extracted when specified.
  gurl.Reset(
      "http://test.com/"
      "?PageSpeedFilters=debug"
      "&PageSpeedStickyQueryParameters=yadda");
  EXPECT_EQ(RewriteQuery::kSuccess,
            rewrite_query_.Scan(
                allow_related_options_, allow_options_to_be_set_by_cookies_,
                allow_all_request_options_, request_option_override_,
                request_context, factory(), server_context(), &gurl, nullptr,
                nullptr, message_handler()));
  EXPECT_STREQ("http://test.com/", gurl.Spec());
  EXPECT_EQ(2, rewrite_query_.pagespeed_query_params().size());
  EXPECT_STREQ("PageSpeedFilters=debug&PageSpeedStickyQueryParameters=yadda",
               rewrite_query_.pagespeed_query_params().ToEscapedString());
  EXPECT_STREQ("yadda", request_context->sticky_query_parameters_token());
}

// An option value that the query string carried percent-encoded (as
// encodeURIComponent or a form post produce it) survives the round trip
// through the sticky option cookie.
TEST_F(RewriteQueryTest, StickyOptionCookieKeepsEncodedValue) {
  allow_options_to_be_set_by_cookies_ = true;

  // The request itself applies both filters.
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeedFilters=rewrite_css%2Ccombine_css", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));

  // The cookie escapes the query's escaped value once more.
  GoogleString cookie =
      StickyOptionCookieFor("PageSpeedFilters=rewrite_css%2Ccombine_css");
  EXPECT_STREQ("PageSpeedFilters=rewrite_css%252Ccombine_css", cookie);

  // A later request that carries only the cookie applies both filters too.
  RequestHeaders request_headers;
  GoogleString out_query, out_req, out_resp;
  options = ParseAndScan(kHtmlUrl, "", cookie, &request_headers, nullptr,
                         &out_query, &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
  // The cookie is remembered in its query-escaped form, so it can be cleared.
  EXPECT_STREQ("PageSpeedFilters=rewrite_css%2Ccombine_css",
               rewrite_query_.pagespeed_option_cookies().ToEscapedString());
}

// The same round trip with a literal comma, which worked before.
TEST_F(RewriteQueryTest, StickyOptionCookieKeepsLiteralValue) {
  allow_options_to_be_set_by_cookies_ = true;
  GoogleString cookie =
      StickyOptionCookieFor("PageSpeedFilters=rewrite_css,combine_css");
  EXPECT_STREQ("PageSpeedFilters=rewrite_css%2ccombine_css", cookie);

  RequestHeaders request_headers;
  GoogleString out_query, out_req, out_resp;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "", cookie, &request_headers, nullptr, &out_query,
                   &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_TRUE(options->Enabled(RewriteOptions::kCombineCss));
}

// A cookie value that the server cannot have written is still ignored.
TEST_F(RewriteQueryTest, StickyOptionCookieTamperedValueIsIgnored) {
  allow_options_to_be_set_by_cookies_ = true;
  const char* kTampered[] = {
      // Not escaped the way the server escapes it.
      "PageSpeedFilters=rewrite_css,combine_css",
      // Upper-case hex digits, which the server never writes.
      "PageSpeedFilters=rewrite_css%252Ccombine_css%2C",
  };
  for (const char* cookie : kTampered) {
    SCOPED_TRACE(cookie);
    RequestHeaders request_headers;
    GoogleString out_query, out_req, out_resp;
    // A query option keeps the scan from returning null options.
    const RewriteOptions* options = ParseAndScan(
        kHtmlUrl, "PageSpeedFilters=remove_quotes", cookie, &request_headers,
        nullptr, &out_query, &out_req, &out_resp);
    ASSERT_TRUE(options != nullptr);
    EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
    EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
    EXPECT_TRUE(rewrite_query_.pagespeed_option_cookies().empty());
  }
}

// An encoded '+' ("%2B") reaches the option parser as '+' from the cookie, as
// it does from the query string.
TEST_F(RewriteQueryTest, StickyOptionCookieKeepsEncodedPlus) {
  allow_options_to_be_set_by_cookies_ = true;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeedFilters=%2Bremove_quotes", "");
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));

  GoogleString cookie =
      StickyOptionCookieFor("PageSpeedFilters=%2Bremove_quotes");
  EXPECT_STREQ("PageSpeedFilters=%252Bremove_quotes", cookie);

  RequestHeaders request_headers;
  GoogleString out_query, out_req, out_resp;
  options = ParseAndScan(kHtmlUrl, "", cookie, &request_headers, nullptr,
                         &out_query, &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_TRUE(options->Enabled(RewriteOptions::kRemoveQuotes));
  EXPECT_STREQ("PageSpeedFilters=%2Bremove_quotes",
               rewrite_query_.pagespeed_option_cookies().ToEscapedString());
}

// A value that is refused from the query string is refused from the cookie
// the server would write for it too: the cookie passes the authenticity
// check, and the value is then ignored.
TEST_F(RewriteQueryTest, StickyOptionCookieIgnoresValueInvalidInQuery) {
  allow_options_to_be_set_by_cookies_ = true;
  const char* kInvalid[] = {
      "PageSpeedJpegRecompressionQuality=150",
      "PageSpeedJpegRecompressionQuality=7%2B",
      "PageSpeedFilters=no_such_filter",
  };
  for (const char* query : kInvalid) {
    SCOPED_TRACE(query);
    RewriteQuery::Status status;
    ScanAndCollectMessages(query, "", &status);
    EXPECT_EQ(RewriteQuery::kInvalid, status);

    GoogleString messages =
        ScanAndCollectMessages("", CookieWrittenFor(query), &status);
    EXPECT_EQ(RewriteQuery::kNoneFound, status);
    EXPECT_EQ(GoogleString::npos, messages.find("seems mangled")) << messages;
    EXPECT_TRUE(rewrite_query_.pagespeed_option_cookies().empty());
  }
}

// A percent-encoded UTF-8 value reaches the option parser as the same bytes
// from the cookie as from the query string.
TEST_F(RewriteQueryTest, StickyOptionCookieKeepsUtf8Value) {
  allow_options_to_be_set_by_cookies_ = true;
  const char kQuery[] = "PageSpeedFilters=%C3%A9t%C3%A9";
  // Not a filter name, so the parser names it in a warning, which shows the
  // value it was given.
  const char kParsedAs[] = "Invalid filter name: \\303\\251t\\303\\251";

  RewriteQuery::Status status;
  GoogleString messages = ScanAndCollectMessages(kQuery, "", &status);
  EXPECT_EQ(RewriteQuery::kInvalid, status);
  EXPECT_NE(GoogleString::npos, messages.find(kParsedAs)) << messages;

  GoogleString cookie = CookieWrittenFor("PageSpeedFilters=%C3%A9t%C3%A9");
  EXPECT_STREQ("PageSpeedFilters=%25C3%25A9t%25C3%25A9", cookie);
  messages = ScanAndCollectMessages("", cookie, &status);
  EXPECT_EQ(RewriteQuery::kNoneFound, status);
  EXPECT_NE(GoogleString::npos, messages.find(kParsedAs)) << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("seems mangled")) << messages;
}

// A separator that the query string encoded twice ("%252C") is decoded once,
// from the cookie as from the query string: the list stays one (unknown)
// filter name and no filter from it is enabled.
TEST_F(RewriteQueryTest, StickyOptionCookieDecodesDoubleEncodedValueOnce) {
  allow_options_to_be_set_by_cookies_ = true;
  const char kQuery[] = "PageSpeedFilters=rewrite_css%252Ccombine_css";
  const char kParsedAs[] = "Invalid filter name: rewrite_css%2Ccombine_css";

  RewriteQuery::Status status;
  GoogleString messages = ScanAndCollectMessages(kQuery, "", &status);
  EXPECT_EQ(RewriteQuery::kInvalid, status);
  EXPECT_NE(GoogleString::npos, messages.find(kParsedAs)) << messages;

  GoogleString cookie = CookieWrittenFor(kQuery);
  EXPECT_STREQ("PageSpeedFilters=rewrite_css%25252Ccombine_css", cookie);
  messages = ScanAndCollectMessages("", cookie, &status);
  EXPECT_EQ(RewriteQuery::kNoneFound, status);
  EXPECT_NE(GoogleString::npos, messages.find(kParsedAs)) << messages;
  EXPECT_EQ(GoogleString::npos, messages.find("seems mangled")) << messages;

  // Next to an option that does apply, neither filter appears.
  RequestHeaders request_headers;
  GoogleString out_query, out_req, out_resp;
  const RewriteOptions* options =
      ParseAndScan(kHtmlUrl, "PageSpeedCssInlineMaxBytes=10", cookie,
                   &request_headers, nullptr, &out_query, &out_req, &out_resp);
  ASSERT_TRUE(options != nullptr);
  EXPECT_EQ(10, options->css_inline_max_bytes());
  EXPECT_FALSE(options->Enabled(RewriteOptions::kRewriteCss));
  EXPECT_FALSE(options->Enabled(RewriteOptions::kCombineCss));
}

// The request context records options taken from the request's headers or
// cookies, and not options from the query string or the response headers.
TEST_F(RewriteQueryTest, OptionsFromRequestHeadersOrCookiesAreNoted) {
  struct Case {
    const char* query;
    const char* request_header;  // a PageSpeedFilters value, or null
    const char* cookie;          // a PageSpeedFilters cookie, or null
    const char* response_header;
    bool noted;
  };
  const Case kCases[] = {
      {"PageSpeedFilters=rewrite_css", nullptr, nullptr, nullptr, false},
      {"", "rewrite_css", nullptr, nullptr, true},
      {"", nullptr, "rewrite_css", nullptr, true},
      {"", nullptr, nullptr, "rewrite_css", false},
      {"PageSpeedFilters=rewrite_css", "rewrite_css", nullptr, nullptr, true},
      {"a=b", nullptr, nullptr, nullptr, false},
  };
  allow_options_to_be_set_by_cookies_ = true;
  for (const Case& c : kCases) {
    SCOPED_TRACE(StrCat(c.query, c.request_header == nullptr ? "" : " header",
                        c.cookie == nullptr ? "" : " cookie",
                        c.response_header == nullptr ? "" : " response"));
    RequestContextPtr request_context(CreateRequestContext());
    GoogleUrl gurl(StrCat("http://test.com/a.css?", c.query));
    RequestHeaders request_headers;
    ResponseHeaders response_headers;
    if (c.request_header != nullptr) {
      request_headers.Add("PageSpeedFilters", c.request_header);
    }
    if (c.cookie != nullptr) {
      request_headers.Add(HttpAttributes::kCookie,
                          StrCat("PageSpeedFilters=", c.cookie));
    }
    if (c.response_header != nullptr) {
      response_headers.Add("PageSpeedFilters", c.response_header);
    }
    rewrite_query_.Scan(
        allow_related_options_, allow_options_to_be_set_by_cookies_,
        allow_all_request_options_, request_option_override_, request_context,
        factory(), server_context(), &gurl, &request_headers,
        &response_headers, message_handler());
    EXPECT_EQ(c.noted, request_context->options_from_request_headers());
  }
}

}  // namespace net_instaweb

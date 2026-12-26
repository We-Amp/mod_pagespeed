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

// Unit-test SimpleUrlData, in particular it's HTTP header parser.

#include "pagespeed/kernel/http/request_headers.h"

#include <iterator>
#include <map>
#include <utility>

#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http.pb.h"
#include "pagespeed/kernel/http/http_names.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

class RequestHeadersTest : public testing::Test {
 protected:
  RequestHeaders::Method CheckMethod(RequestHeaders::Method method) {
    request_headers_.set_method(method);
    return request_headers_.method();
  }

  const char* CheckMethodString(RequestHeaders::Method method) {
    request_headers_.set_method(method);
    return request_headers_.method_string();
  }

  GoogleMessageHandler message_handler_;
  RequestHeaders request_headers_;
};

TEST_F(RequestHeadersTest, TestMethods) {
  EXPECT_EQ(RequestHeaders::kOptions, CheckMethod(RequestHeaders::kOptions));
  EXPECT_EQ(RequestHeaders::kGet, CheckMethod(RequestHeaders::kGet));
  EXPECT_EQ(RequestHeaders::kHead, CheckMethod(RequestHeaders::kHead));
  EXPECT_EQ(RequestHeaders::kPost, CheckMethod(RequestHeaders::kPost));
  EXPECT_EQ(RequestHeaders::kPut, CheckMethod(RequestHeaders::kPut));
  EXPECT_EQ(RequestHeaders::kDelete, CheckMethod(RequestHeaders::kDelete));
  EXPECT_EQ(RequestHeaders::kTrace, CheckMethod(RequestHeaders::kTrace));
  EXPECT_EQ(RequestHeaders::kConnect, CheckMethod(RequestHeaders::kConnect));
  EXPECT_EQ(RequestHeaders::kPurge, CheckMethod(RequestHeaders::kPurge));
}

TEST_F(RequestHeadersTest, TestMethodStrings) {
  EXPECT_STREQ("OPTIONS", CheckMethodString(RequestHeaders::kOptions));
  EXPECT_STREQ("GET", CheckMethodString(RequestHeaders::kGet));
  EXPECT_STREQ("HEAD", CheckMethodString(RequestHeaders::kHead));
  EXPECT_STREQ("POST", CheckMethodString(RequestHeaders::kPost));
  EXPECT_STREQ("PUT", CheckMethodString(RequestHeaders::kPut));
  EXPECT_STREQ("DELETE", CheckMethodString(RequestHeaders::kDelete));
  EXPECT_STREQ("TRACE", CheckMethodString(RequestHeaders::kTrace));
  EXPECT_STREQ("CONNECT", CheckMethodString(RequestHeaders::kConnect));
  EXPECT_STREQ("PURGE", CheckMethodString(RequestHeaders::kPurge));
}

TEST_F(RequestHeadersTest, RemoveAllWithPrefix) {
  request_headers_.Add("Prefix-1", "val");
  request_headers_.Add("PreFIX-2", "val");
  request_headers_.Add("prefix-3", "val");
  request_headers_.Add("something-4", "val");
  request_headers_.RemoveAllWithPrefix("Prefix");
  ASSERT_EQ(1, request_headers_.NumAttributes());
  EXPECT_STREQ("something-4", request_headers_.Name(0));
  EXPECT_STREQ("val", request_headers_.Value(0));
}

TEST_F(RequestHeadersTest, CopyFromProto) {
  request_headers_.Add("A", "1");
  ASSERT_EQ(1, request_headers_.NumAttributes());
  request_headers_.set_method(RequestHeaders::kPut);

  HttpRequestHeaders proto;
  NameValue* p = proto.add_header();
  p->set_name("B");
  p->set_value("2");
  request_headers_.CopyFromProto(proto);

  ASSERT_EQ(1, request_headers_.NumAttributes());
  EXPECT_STREQ("B", request_headers_.Name(0));
  EXPECT_STREQ("2", request_headers_.Value(0));
  // Default in proto.
  EXPECT_EQ(RequestHeaders::kGet, request_headers_.method());
}

TEST_F(RequestHeadersTest, AcceptWebp) {
  const StringPiece kWebpMimeType = kContentTypeWebp.mime_type();
  EXPECT_FALSE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
  request_headers_.Add(HttpAttributes::kAccept, "x, image/webp, y");
  EXPECT_TRUE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
  RequestHeaders keep;
  keep.Add(HttpAttributes::kAccept, "image/webp");
  keep.Add(HttpAttributes::kAccept, "y");
  EXPECT_TRUE(request_headers_.RemoveIfNotIn(keep));
  EXPECT_STREQ("image/webp, y", request_headers_.Value(0));

  request_headers_.Clear();
  EXPECT_FALSE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
  request_headers_.Add(HttpAttributes::kAccept, "a");
  request_headers_.Add(HttpAttributes::kAccept, "image/webp");
  request_headers_.Add(HttpAttributes::kAccept, "b");
  EXPECT_TRUE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
  // Add extra copy of image/webp.
  request_headers_.Add(HttpAttributes::kAccept, "image/webp");
  EXPECT_TRUE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
  // remove both copies of the value.
  request_headers_.Remove(HttpAttributes::kAccept, "image/webp");
  EXPECT_FALSE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));

  request_headers_.Clear();
  request_headers_.Add(HttpAttributes::kAccept,
                       "application/xhtml+xml,application/xml;q=0.9,"
                       "image/webp,*/*;q=0.8");
  EXPECT_TRUE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));

  // We do not currently handle arbitrary modifiers after image/webp.
  // If this becomes an issue in the future then this test should be
  // flipped to an EXPECT_TRUE once the handling is added.
  request_headers_.Clear();
  request_headers_.Add(HttpAttributes::kAccept,
                       "application/xhtml+xml,application/xml;q=0.9,"
                       "image/webp;q=0.9,"
                       "*/*;q=0.8");
  EXPECT_FALSE(
      request_headers_.HasValue(HttpAttributes::kAccept, kWebpMimeType));
}

TEST_F(RequestHeadersTest, GetAllCookies) {
  // No headers means no cookies.
  request_headers_.Clear();
  EXPECT_EQ(0, request_headers_.GetAllCookies().size());
  // OK, so set some up.
  request_headers_.Add(HttpAttributes::kCookie, "  a =  b    ;c=d; e=\" f \"");
  request_headers_.Add(HttpAttributes::kCookie, "gggggggggggg=hhhhhhhhhhhhhhh");
  request_headers_.Add(HttpAttributes::kCookie, "iiiii=llr; a=z; a=y; e=zomg");
  request_headers_.Add(HttpAttributes::kCookie, "jjjjjjjjjjjjj  ; kk = ");
  const RequestHeaders::CookieMultimap& cookies =
      request_headers_.GetAllCookies();
  EXPECT_EQ(10, cookies.size());
  // Data driven rather than a bunch of hand coded EXPECT_EQ's.
  const char* const kNames[] = {
      "a", "a", "a", "c", "e", "e", "gggggggggggg", "iiiii", "jjjjjjjjjjjjj",
      "kk"};
  const char* const kValues[] = {
      "b", "z", "y", "d", "\" f \"", "zomg", "hhhhhhhhhhhhhhh", "llr", "", ""};
  ASSERT_EQ(std::size(kNames), cookies.size());
  ASSERT_EQ(std::size(kValues), cookies.size());
  RequestHeaders::CookieMultimapConstIter iter = cookies.begin();
  for (int i = 0, n = cookies.size(); i < n; ++i, ++iter) {
    EXPECT_STREQ(kNames[i], iter->first);
    EXPECT_STREQ(kValues[i], iter->second.first);
  }
}

TEST_F(RequestHeadersTest, HasCookie) {
  request_headers_.Clear();
  EXPECT_FALSE(request_headers_.HasCookie("cookie"));
  request_headers_.Add(HttpAttributes::kCookie, "cookie=a;x=b;cookie=c;");
  request_headers_.Add(HttpAttributes::kCookie, "cookie=d;");
  EXPECT_TRUE(request_headers_.HasCookie("cookie"));
  EXPECT_TRUE(request_headers_.HasCookieValue("cookie", "a"));
  EXPECT_FALSE(request_headers_.HasCookieValue("cookie", "b"));
  EXPECT_TRUE(request_headers_.HasCookieValue("cookie", "c"));
  EXPECT_TRUE(request_headers_.HasCookieValue("cookie", "d"));
  EXPECT_TRUE(request_headers_.HasCookieValue("x", "b"));
}

TEST_F(RequestHeadersTest, RemoveCookieMatchesNameCaseSensitively) {
  // Cookie names are case-sensitive, so removing VICTIM must leave a
  // cookie named Victim in place (and vice versa).
  request_headers_.Clear();
  request_headers_.Add(HttpAttributes::kCookie, "VICTIM=1; Victim=2");
  request_headers_.RemoveCookie("VICTIM");
  EXPECT_STREQ("Victim=2", request_headers_.Lookup1(HttpAttributes::kCookie));

  request_headers_.Clear();
  request_headers_.Add(HttpAttributes::kCookie, "VICTIM=1; Victim=2");
  request_headers_.RemoveCookie("Victim");
  EXPECT_STREQ("VICTIM=1", request_headers_.Lookup1(HttpAttributes::kCookie));
}

TEST_F(RequestHeadersTest, MethodFromStringMapsEveryMethodCaseInsensitively) {
  EXPECT_EQ(RequestHeaders::kGet, RequestHeaders::MethodFromString("GET"));
  EXPECT_EQ(RequestHeaders::kGet, RequestHeaders::MethodFromString("get"));
  EXPECT_EQ(RequestHeaders::kHead, RequestHeaders::MethodFromString("HEAD"));
  EXPECT_EQ(RequestHeaders::kPost, RequestHeaders::MethodFromString("POST"));
  EXPECT_EQ(RequestHeaders::kPut, RequestHeaders::MethodFromString("PUT"));
  EXPECT_EQ(RequestHeaders::kDelete,
            RequestHeaders::MethodFromString("DELETE"));
  EXPECT_EQ(RequestHeaders::kOptions,
            RequestHeaders::MethodFromString("OPTIONS"));
  EXPECT_EQ(RequestHeaders::kTrace, RequestHeaders::MethodFromString("TRACE"));
  EXPECT_EQ(RequestHeaders::kConnect,
            RequestHeaders::MethodFromString("CONNECT"));
  EXPECT_EQ(RequestHeaders::kPatch, RequestHeaders::MethodFromString("PATCH"));
  EXPECT_EQ(RequestHeaders::kPurge, RequestHeaders::MethodFromString("PURGE"));
  EXPECT_EQ(RequestHeaders::kError, RequestHeaders::MethodFromString("BREW"));
  EXPECT_EQ(RequestHeaders::kError, RequestHeaders::MethodFromString(""));
}

namespace {

// Fills headers with kMaxHeaders filler lines, so that the next Add() is
// dropped.
void FillToHeaderCap(RequestHeaders* headers) {
  for (int i = headers->NumAttributes(); i < RequestHeaders::kMaxHeaders; ++i) {
    headers->Add(StrCat("X-Filler-", IntegerToString(i)), "v");
  }
}

}  // namespace

TEST_F(RequestHeadersTest, HeadersAtTheCapAreNotOverflowed) {
  FillToHeaderCap(&request_headers_);
  EXPECT_EQ(RequestHeaders::kMaxHeaders, request_headers_.NumAttributes());
  EXPECT_FALSE(request_headers_.HeadersOverflowed());
  RequestHeaders::Properties properties = request_headers_.GetProperties();
  EXPECT_FALSE(properties.has_cookie);
  EXPECT_FALSE(properties.has_cookie2);
  EXPECT_FALSE(properties.has_authorization);
  EXPECT_FALSE(properties.headers_overflowed);
  EXPECT_FALSE(properties.has_no_store);
}

TEST_F(RequestHeadersTest, PropertiesTellWhetherTheRequestSaidNoStore) {
  request_headers_.Add(HttpAttributes::kCacheControl, "no-cache, max-age=0");
  EXPECT_FALSE(request_headers_.GetProperties().has_no_store);
  request_headers_.Add(HttpAttributes::kCacheControl, "No-Store");
  EXPECT_TRUE(request_headers_.GetProperties().has_no_store);
}

// Lines past the cap are dropped, and with them perhaps a Cookie, Cookie2 or
// Authorization: an overflowed request reports all three present.
TEST_F(RequestHeadersTest, OverflowedHeadersReportCookieAndAuthorization) {
  FillToHeaderCap(&request_headers_);
  request_headers_.Add(HttpAttributes::kCookie, "session=1");
  request_headers_.Add(HttpAttributes::kAuthorization, "Bearer token");
  EXPECT_EQ(RequestHeaders::kMaxHeaders, request_headers_.NumAttributes());
  EXPECT_FALSE(request_headers_.Has(HttpAttributes::kCookie));
  EXPECT_FALSE(request_headers_.Has(HttpAttributes::kAuthorization));
  EXPECT_TRUE(request_headers_.HeadersOverflowed());
  RequestHeaders::Properties properties = request_headers_.GetProperties();
  EXPECT_TRUE(properties.has_cookie);
  EXPECT_TRUE(properties.has_cookie2);
  EXPECT_TRUE(properties.has_authorization);
  EXPECT_TRUE(properties.headers_overflowed);
}

TEST_F(RequestHeadersTest, OverflowIsCopiedAndCleared) {
  FillToHeaderCap(&request_headers_);
  request_headers_.Add("X-One-Too-Many", "v");
  ASSERT_TRUE(request_headers_.HeadersOverflowed());

  // Removing lines does not make the headers whole again.
  request_headers_.RemoveAll("X-Filler-0");
  EXPECT_TRUE(request_headers_.HeadersOverflowed());

  RequestHeaders copy;
  copy.CopyFrom(request_headers_);
  EXPECT_TRUE(copy.HeadersOverflowed());
  EXPECT_TRUE(copy.GetProperties().headers_overflowed);

  // A line-by-line rebuild stays under the cap and must carry it over.
  RequestHeaders rebuilt;
  for (int i = 0; i < request_headers_.NumAttributes(); ++i) {
    rebuilt.Add(request_headers_.Name(i), request_headers_.Value(i));
  }
  EXPECT_FALSE(rebuilt.HeadersOverflowed());
  rebuilt.MarkHeadersOverflowed();
  EXPECT_TRUE(rebuilt.HeadersOverflowed());

  RequestHeaders updated;
  updated.UpdateFrom(request_headers_);
  EXPECT_TRUE(updated.HeadersOverflowed());

  request_headers_.Clear();
  EXPECT_FALSE(request_headers_.HeadersOverflowed());
  EXPECT_FALSE(request_headers_.GetProperties().headers_overflowed);
}

}  // namespace net_instaweb

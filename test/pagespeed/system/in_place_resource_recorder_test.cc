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

// Unit tests for InPlaceResourceRecorder.

#include "pagespeed/system/in_place_resource_recorder.h"

#include <memory>
#include <vector>

#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "test/net/instaweb/rewriter/notifying_fetch.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"
#include "test/pagespeed/kernel/thread/worker_test_base.h"

namespace net_instaweb {

namespace {

const int kMaxResponseBytes = 1024;
const char kTestUrl[] = "http://www.example.com/";
const char kHello[] = "Hello, IPRO.";
const char kBye[] = "Bye IPRO.";

const char kUncompressedData[] = "Hello";

// This was generated with 'xxd -i hello.gz' after gzipping a file with "Hello".
const unsigned char kGzippedData[] = {
    0x1f, 0x8b, 0x08, 0x08, 0x3b, 0x3a, 0xf3, 0x4e, 0x00, 0x03, 0x68,
    0x65, 0x6c, 0x6c, 0x6f, 0x00, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x07,
    0x00, 0x82, 0x89, 0xd1, 0xf7, 0x05, 0x00, 0x00, 0x00};

class InPlaceResourceRecorderTest : public RewriteTestBase {
 protected:
  enum GzipHeaderTime { kPrelimGzipHeader, kLateGzipHeader };

  void SetUp() override {
    RewriteTestBase::SetUp();
    InPlaceResourceRecorder::InitStats(statistics());
  }

  InPlaceResourceRecorder* MakeRecorder(StringPiece url) {
    return MakeRecorderWithLimit(url, kMaxResponseBytes);
  }

  InPlaceResourceRecorder* MakeRecorderWithLimit(StringPiece url,
                                                 int max_response_bytes) {
    RequestHeaders headers;
    return new InPlaceResourceRecorder(
        RequestContext::NewTestRequestContext(
            server_context()->thread_system()),
        url, rewrite_driver_->CacheFragment(), headers.GetProperties(),
        max_response_bytes, 4, /* max_concurrent_recordings*/
        http_cache(), statistics(), message_handler());
  }

  void TestWithGzip(GzipHeaderTime header_time) {
    ResponseHeaders prelim_headers;
    prelim_headers.set_status_code(HttpStatus::kOK);
    if (header_time == kPrelimGzipHeader) {
      prelim_headers.Add(HttpAttributes::kContentEncoding,
                         HttpAttributes::kGzip);
    }

    ResponseHeaders final_headers;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
    if ((header_time == kLateGzipHeader) ||
        (header_time == kPrelimGzipHeader)) {
      final_headers.Add(HttpAttributes::kContentEncoding,
                        HttpAttributes::kGzip);
    }
    final_headers.ComputeCaching();

    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);

    StringPiece gzipped(reinterpret_cast<const char*>(&kGzippedData[0]),
                        sizeof(kGzippedData));
    recorder->Write(gzipped, message_handler());
    recorder.release()->DoneAndSetHeaders(&final_headers,
                                          true /* complete response */);

    HTTPValue value_out;
    ResponseHeaders headers_out;
    EXPECT_EQ(kFoundResult, HttpBlockingFind(kTestUrl, http_cache(), &value_out,
                                             &headers_out));
    StringPiece contents;
    EXPECT_TRUE(value_out.ExtractContents(&contents));
    EXPECT_EQ(headers_out.IsGzipped() ? gzipped : kUncompressedData, contents);

    // We should not have a content-encoding header since we either decompressed
    // data ourselves or captured it before data was saved.
    EXPECT_FALSE(headers_out.Has(HttpAttributes::kContentEncoding));
    EXPECT_TRUE(headers_out.DetermineContentType()->IsCompressible());

    // TODO(jcrowell): Add test for non-compressible type.
  }

  void CheckCacheableContentType(const ContentType* content_type) {
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(content_type, &headers);
    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &headers);
    EXPECT_FALSE(recorder->failed());
    HTTPValue value_out;
    ResponseHeaders headers_out;
    EXPECT_EQ(
        kNotFoundResult,  // Check it wasn't cached as 'not cacheable'.
        HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  }

  // Returns the HTTP-Cache result associated with requesting a content-type
  // that is not cacheable.
  HTTPCache::FindResult NotCacheableContentType(
      const ContentType* content_type,
      InPlaceResourceRecorder::HeadersKind headers_kind, bool expect_failure) {
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(content_type, &headers);
    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(headers_kind, &headers);
    EXPECT_EQ(expect_failure, recorder->failed());
    HTTPValue value_out;
    ResponseHeaders headers_out;
    return HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out);
  }

  const char* BailsForContentType(const char* mime_type) {
    ResponseHeaders headers;
    headers.set_status_code(HttpStatus::kOK);
    SetDefaultLongCacheHeaders(&kContentTypeCss, &headers);
    if (mime_type == nullptr) {
      headers.RemoveAll(HttpAttributes::kContentType);
    } else {
      headers.Replace(HttpAttributes::kContentType, mime_type);
    }
    headers.ComputeCaching();

    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &headers);
    if (recorder->failed()) {
      return "prelim";
    }
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &headers);
    if (recorder->failed()) {
      return "full";
    }
    return "none";
  }

  int64 IproVar(const char* name) {
    return statistics()->GetVariable(name)->Get();
  }

  // Every recording ends in exactly one terminal outcome: it is either
  // inserted into cache or lands in one specific counter. The specific
  // counters are mutually exclusive, so their sum plus the inserts must equal
  // the number of recordings started. Valid for scenarios where every
  // recorder that was constructed is driven to a terminal state.
  void ExpectTerminalInvariant() {
    int64 terminal = IproVar("ipro_recorder_inserted_into_cache") +
                     IproVar("ipro_recorder_not_cacheable") +
                     IproVar("ipro_recorder_failed") +
                     IproVar("ipro_recorder_dropped_due_to_load") +
                     IproVar("ipro_recorder_dropped_due_to_size") +
                     IproVar("ipro_recorder_dropped_content_type") +
                     IproVar("ipro_recorder_error_status") +
                     IproVar("ipro_recorder_skipped_transient") +
                     IproVar("ipro_recorder_empty") +
                     IproVar("ipro_recorder_dropped_cors_specific");
    EXPECT_EQ(IproVar("ipro_recorder_resources"), terminal);
  }

  GoogleString MessageDump() {
    GoogleString messages;
    StringWriter writer(&messages);
    message_handler()->Dump(&writer);
    return messages;
  }
};

TEST_F(InPlaceResourceRecorderTest, BasicOperation) {
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);

  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder->Write(kHello, message_handler());
  recorder->Write(kBye, message_handler());
  recorder.release()->DoneAndSetHeaders(&ok_headers,
                                        true /* complete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(kFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  StringPiece contents;
  EXPECT_TRUE(value_out.ExtractContents(&contents));
  EXPECT_EQ(StrCat(kHello, kBye), contents);

  // A successful recording inserts into cache and touches no failure/skip
  // counter.
  EXPECT_EQ(1, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderTest, IncompleteResponse) {
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);

  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder->Write(kHello, message_handler());
  recorder.release()->DoneAndSetHeaders(&ok_headers,
                                        false /* incomplete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));

  // A truncated response is a genuine recording failure: it bumps failed and
  // no more-specific counter, and logs a warning naming the URL.
  EXPECT_EQ(1, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(0, IproVar("ipro_recorder_empty"));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(),
              ::testing::HasSubstr("incomplete/truncated response"));
}

TEST_F(InPlaceResourceRecorderTest,
       RefusedRecordingDoesNotWarnAboutTruncation) {
  // A recorder that refused the response at the preliminary headers is
  // finished by the server before the body ends, so it is handed an
  // incomplete response.  That is not a truncated recording and must not be
  // logged as one: the refusal keeps its own counter and its own message.
  ResponseHeaders headers;
  headers.set_status_code(HttpStatus::kOK);
  SetDefaultLongCacheHeaders(&kContentTypeHtml, &headers);
  headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &headers);
  ASSERT_TRUE(recorder->failed());
  recorder.release()->DoneAndSetHeaders(&headers,
                                        false /* incomplete response */);

  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_content_type"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("content type is not"));
  EXPECT_THAT(MessageDump(),
              ::testing::Not(::testing::HasSubstr("incomplete/truncated")));
}

TEST_F(InPlaceResourceRecorderTest, CheckCacheableContentTypes) {
  CheckCacheableContentType(&kContentTypeJpeg);
  CheckCacheableContentType(&kContentTypeCss);
  CheckCacheableContentType(&kContentTypeJavascript);
  CheckCacheableContentType(&kContentTypeJson);
}

TEST_F(InPlaceResourceRecorderTest, NotCacheableContentTypeFull) {
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure,
                                  kFetchStatusUncacheable200),
            NotCacheableContentType(&kContentTypePdf,
                                    InPlaceResourceRecorder::kFullHeaders,
                                    true /* expect_failure */));
  // A non-rewritable content type is an expected bail, not a failure.
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_content_type"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("content type is not"));
}

TEST_F(InPlaceResourceRecorderTest, NotCacheableContentTypePreliminary) {
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kNotFound, kFetchStatusNotSet),
            NotCacheableContentType(
                &kContentTypePdf, InPlaceResourceRecorder::kPreliminaryHeaders,
                true /* expect_failure */));
  // The preliminary-headers content-type bail also counts as a dropped
  // content type, never as a failure.
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_content_type"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
}

TEST_F(InPlaceResourceRecorderTest, UnknownContentTypeFull) {
  EXPECT_EQ(
      HTTPCache::FindResult(HTTPCache::kRecentFailure,
                            kFetchStatusUncacheable200),
      NotCacheableContentType(nullptr, InPlaceResourceRecorder::kFullHeaders,
                              true /* expect_failure */));
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_content_type"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderTest, UnknownContentTypePreliminary) {
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kNotFound, kFetchStatusNotSet),
            NotCacheableContentType(
                nullptr, InPlaceResourceRecorder::kPreliminaryHeaders,
                false /* expect_failure */));
}

TEST_F(InPlaceResourceRecorderTest, BasicOperationFullHeaders) {
  // Deliver full headers initially. This is how nginx works.
  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &ok_headers);
  recorder->Write(kHello, message_handler());
  recorder->Write(kBye, message_handler());
  recorder.release()->DoneAndSetHeaders(&ok_headers,
                                        true /* complete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(kFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  StringPiece contents;
  EXPECT_TRUE(value_out.ExtractContents(&contents));
  EXPECT_EQ(StrCat(kHello, kBye), contents);
}

// A seam that offers its full headers early may state a length there that
// the response itself does not carry.  What is stored comes from the headers
// handed over at the end: the stated length is used to judge the size and is
// not stored.
TEST_F(InPlaceResourceRecorderTest, ALengthStatedAtTheHeadersIsNotStored) {
  GoogleString stored[2];
  for (int with_length = 0; with_length < 2; ++with_length) {
    const GoogleString url = StrCat(kTestUrl, with_length ? "?a" : "?b");
    ResponseHeaders offered;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &offered);
    if (with_length) {
      offered.SetContentLength(STATIC_STRLEN(kHello) + STATIC_STRLEN(kBye));
    }
    ResponseHeaders final_headers;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);

    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(url));
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &offered);
    recorder->Write(kHello, message_handler());
    recorder->Write(kBye, message_handler());
    recorder.release()->DoneAndSetHeaders(&final_headers,
                                          true /* complete response */);

    HTTPValue value_out;
    ResponseHeaders headers_out;
    ASSERT_EQ(kFoundResult,
              HttpBlockingFind(url, http_cache(), &value_out, &headers_out));
    StringPiece contents;
    EXPECT_TRUE(value_out.ExtractContents(&contents));
    EXPECT_EQ(StrCat(kHello, kBye), contents);
    stored[with_length] = headers_out.ToString();
  }
  EXPECT_EQ(stored[0], stored[1]);
}

// A length stated at the full headers that is over the limit refuses the
// recording there, and the refusal is remembered for the URL.
TEST_F(InPlaceResourceRecorderTest, ALengthOverTheLimitIsRefusedAtTheHeaders) {
  ResponseHeaders offered;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &offered);
  offered.SetContentLength(kMaxResponseBytes + 1);
  InPlaceResourceRecorder* recorder = MakeRecorder(kTestUrl);
  EXPECT_TRUE(recorder->wants_body());
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &offered);
  EXPECT_FALSE(recorder->wants_body());
  ResponseHeaders final_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
  recorder->DoneAndSetHeaders(&final_headers, false);
  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(
      HTTPCache::FindResult(HTTPCache::kRecentFailure,
                            kFetchStatusUncacheable200),
      HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
}

TEST_F(InPlaceResourceRecorderTest, DontRemember304) {
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);

  // 304
  ResponseHeaders not_modified_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &not_modified_headers);
  not_modified_headers.SetStatusAndReason(HttpStatus::kNotModified);
  not_modified_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder.release()->DoneAndSetHeaders(&not_modified_headers,
                                        true /* complete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  // This should be not found, not one of the RememberNot... statuses
  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));

  // A 304 is a transient non-200: counted as skipped, not failed.
  EXPECT_EQ(1, IproVar("ipro_recorder_skipped_transient"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(0, IproVar("ipro_recorder_error_status"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("transient status"));
}

TEST_F(InPlaceResourceRecorderTest, Remember500AsFetchFailed) {
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);

  ResponseHeaders error_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &error_headers);
  error_headers.SetStatusAndReason(HttpStatus::kInternalServerError);
  error_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder.release()->DoneAndSetHeaders(&error_headers,
                                        true /* complete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  // For 500 we do remember fetch failed, as a transient failure: a 5xx says
  // something about the origin right now, not about the resource.
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure,
                                  kFetchStatusTransientError),
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));

  // A 5xx origin response is a broken-resource signal, counted separately
  // from genuine recorder failures.
  EXPECT_EQ(1, IproVar("ipro_recorder_error_status"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("origin returned 500"));
}

TEST_F(InPlaceResourceRecorderTest, RememberEmpty) {
  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  // No contents written.
  recorder.release()->DoneAndSetHeaders(&ok_headers,
                                        true /* complete response */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  // Remember recent empty.
  EXPECT_EQ(HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusEmpty),
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));

  // A legal empty 200 is a deliberate cache-the-skip, not a malfunction.
  EXPECT_EQ(1, IproVar("ipro_recorder_empty"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("empty 200 response"));
}

TEST_F(InPlaceResourceRecorderTest, DecompressGzipIfNeeded) {
  // Test where we get already-gzip'd content, as shown by preliminary headers.
  // This corresponds to reverse proxy cases.
  DisableGzip();
  TestWithGzip(kPrelimGzipHeader);
}

TEST_F(InPlaceResourceRecorderTest, SplitOperationWithGzip) {
  // Test that gzip on non-prelim headers don't cause gunzip'ing.
  // This is to permit capture of headers after mod_deflate has run.
  DisableGzip();
  TestWithGzip(kLateGzipHeader);
}

TEST_F(InPlaceResourceRecorderTest, DecompressGzipIfNeededWithCompressedCache) {
  // Test where we get already-gzip'd content, as shown by preliminary headers.
  // This corresponds to reverse proxy cases.
  TestWithGzip(kPrelimGzipHeader);
}

TEST_F(InPlaceResourceRecorderTest, SplitOperationWithGzipWithCompressedCache) {
  // Test that gzip on non-prelim headers don't cause gunzip'ing.
  // This is to permit capture of headers after mod_deflate has run.
  TestWithGzip(kLateGzipHeader);
}

TEST_F(InPlaceResourceRecorderTest, BrotliResponseIsNotRecorded) {
  // A reverse-proxied response in a coding the inflater cannot undo must not
  // be recorded: stored byte for byte, it would be served as the identity
  // form of the URL to every later client.  The coding is negotiated per
  // request, so the URL is not remembered as uncacheable either.
  DisableGzip();
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  prelim_headers.Add(HttpAttributes::kContentEncoding, "br");

  ResponseHeaders final_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
  final_headers.Add(HttpAttributes::kContentEncoding, "br");
  final_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  EXPECT_TRUE(recorder->failed());
  // Stands in for a compressed body: bytes that are not the stylesheet.
  recorder->Write("not the identity form of the resource", message_handler());
  recorder.release()->DoneAndSetHeaders(&final_headers, true /* complete */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_EQ(kNotFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(1, IproVar("ipro_recorder_skipped_transient"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(),
              ::testing::HasSubstr("unsupported Content-Encoding"));
}

TEST_F(InPlaceResourceRecorderTest, CodingFromAHeaderRuleIsNotRecorded) {
  // brotli and zstd of ".a { color: red }\n" repeated 20 times.  The coding
  // is in the final headers only (Apache) or in none (IIS).
  DisableGzip();
  const unsigned char kBrotli[] = {0x1f, 0x67, 0x01, 0xf8, 0x1d, 0x87, 0xb1, 0xb3, 0xa5, 0x53, 0xca, 0x5f, 0x39, 0x32, 0x52, 0x0d, 0xe2, 0xa2, 0x23, 0xb7, 0xf6, 0xfa, 0x5a, 0x21, 0x8c, 0xac, 0x4c, 0xad, 0xc2, 0x5b, 0x85, 0x30, 0x85, 0xc4, 0x20, 0xe6, 0x27, 0x00};
  const unsigned char kZstd[] = {0x28, 0xb5, 0x2f, 0xfd, 0x04, 0x68, 0xcd, 0x00, 0x00, 0x90, 0x2e, 0x61, 0x20, 0x7b, 0x20, 0x63, 0x6f, 0x6c, 0x6f, 0x72, 0x3a, 0x20, 0x72, 0x65, 0x64, 0x20, 0x7d, 0x0a, 0x01, 0x00, 0xa6, 0x4a, 0x9d, 0x61, 0x83, 0x15, 0x2c, 0x82};
  const struct {
    const char* coding;
    StringPiece body;
  } kCases[] = {
      {"br", StringPiece(reinterpret_cast<const char*>(kBrotli),
                         sizeof(kBrotli))},
      {"zstd",
       StringPiece(reinterpret_cast<const char*>(kZstd), sizeof(kZstd))}};
  int skipped = 0;
  for (const auto& c : kCases) {
    for (bool in_final_headers : {true, false}) {
      SCOPED_TRACE(StrCat(c.coding, in_final_headers ? " final" : " none"));
      ResponseHeaders prelim_headers;
      prelim_headers.set_status_code(HttpStatus::kOK);
      ResponseHeaders final_headers;
      SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
      if (in_final_headers) {
        final_headers.Add(HttpAttributes::kContentEncoding, c.coding);
        final_headers.ComputeCaching();
      }
      std::unique_ptr<InPlaceResourceRecorder> recorder(
          MakeRecorder(kTestUrl));
      recorder->ConsiderResponseHeaders(
          InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
      recorder->Write(c.body, message_handler());
      recorder.release()->DoneAndSetHeaders(&final_headers, true);

      HTTPValue value_out;
      ResponseHeaders headers_out;
      EXPECT_EQ(kNotFoundResult, HttpBlockingFind(kTestUrl, http_cache(),
                                                  &value_out, &headers_out));
      EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
      EXPECT_EQ(++skipped, IproVar("ipro_recorder_skipped_transient"));
    }
  }
}

TEST_F(InPlaceResourceRecorderTest, FileNamedAsCompressedIsNotRecorded) {
  const GoogleString url = "http://www.example.com/style.css.gz?v=1";
  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &headers);
  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(url));
  EXPECT_TRUE(recorder->failed());
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &headers);
  recorder->Write("a{b:c}", message_handler());
  recorder.release()->DoneAndSetHeaders(&headers, true);
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(1, IproVar("ipro_recorder_skipped_transient"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderTest, StackedContentCodingsAreNotRecorded) {
  // The inflater undoes only the last coding of a list, so a stacked list --
  // in one header value, one coding per header line, or two gzip layers -- is
  // as unrecordable as a coding it does not know.
  struct Case {
    std::vector<GoogleString> codings;
  } const cases[] = {
      {{"br"}},         {{"zstd"}},         {{"gzip, br"}},
      {{"gzip", "br"}}, {{"gzip", "gzip"}}, {{"gzip, deflate"}},
  };
  for (const Case& c : cases) {
    ResponseHeaders prelim_headers;
    prelim_headers.set_status_code(HttpStatus::kOK);
    for (const GoogleString& coding : c.codings) {
      prelim_headers.Add(HttpAttributes::kContentEncoding, coding);
    }
    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
    EXPECT_TRUE(recorder->failed())
        << "Content-Encoding: " << JoinCollection(c.codings, ", ");
  }
}

TEST_F(InPlaceResourceRecorderTest, SingleGzipOrDeflateCodingStillRecords) {
  // What the inflater does undo keeps recording: no coding, identity, a lone
  // gzip or deflate, also when identity is stated on its own header line.
  // DecompressGzipIfNeeded above carries the gzip case through to the cache.
  struct Case {
    std::vector<GoogleString> codings;
  } const cases[] = {
      {{}}, {{"gzip"}}, {{"deflate"}}, {{"identity"}}, {{"identity", "gzip"}},
  };
  for (const Case& c : cases) {
    ResponseHeaders prelim_headers;
    prelim_headers.set_status_code(HttpStatus::kOK);
    for (const GoogleString& coding : c.codings) {
      prelim_headers.Add(HttpAttributes::kContentEncoding, coding);
    }
    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
    EXPECT_FALSE(recorder->failed())
        << "Content-Encoding: " << JoinCollection(c.codings, ", ");
  }
}

TEST_F(InPlaceResourceRecorderTest, BailEarlyOnUnexpectedContentType) {
  EXPECT_STREQ("prelim", BailsForContentType(kContentTypeHtml.mime_type()));
  EXPECT_STREQ("prelim", BailsForContentType(kContentTypePdf.mime_type()));
  EXPECT_STREQ("prelim", BailsForContentType(kContentTypeText.mime_type()));
  EXPECT_STREQ("prelim", BailsForContentType("bogus"));
  EXPECT_STREQ("none", BailsForContentType(kContentTypeCss.mime_type()));
  EXPECT_STREQ("none", BailsForContentType(kContentTypeJavascript.mime_type()));
  EXPECT_STREQ("none", BailsForContentType(kContentTypeGif.mime_type()));
  EXPECT_STREQ("none", BailsForContentType(kContentTypePng.mime_type()));
  EXPECT_STREQ("none", BailsForContentType(kContentTypeJpeg.mime_type()));
  EXPECT_STREQ("none", BailsForContentType(kContentTypeWebp.mime_type()));

  // Note that if the content-type is missing in the first round, we
  // don't bail early, but we will bail late.  This is because in
  // the preliminary round, we may not know the correct content type
  // yet, so we need to be conservative and let the processing continue.
  EXPECT_STREQ("full", BailsForContentType(nullptr));
}

TEST_F(InPlaceResourceRecorderTest,
       NotCacheableCacheControlCountsNotCacheable) {
  // A rewritable content type (CSS) whose Cache-Control forbids proxy caching
  // reaches the is-cacheable check and bails there: an expected policy
  // outcome, counted as not-cacheable and never as a failure.
  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &headers);
  headers.Replace(HttpAttributes::kCacheControl, "private, max-age=300");
  headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &headers);
  EXPECT_TRUE(recorder->failed());
  recorder.release()->DoneAndSetHeaders(&headers, true /* complete response */);

  EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(0, IproVar("ipro_recorder_dropped_content_type"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("not cacheable"));
}

TEST_F(InPlaceResourceRecorderTest, OversizeCountsDroppedDueToSize) {
  // Writing more than max_response_bytes bumps the size counter, not failed.
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  const GoogleString too_big(kMaxResponseBytes + 100, 'a');
  recorder->Write(too_big, message_handler());
  recorder.release()->DoneAndSetHeaders(&ok_headers, true /* complete */);

  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_due_to_size"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("exceeds the size limit"));
}

TEST_F(InPlaceResourceRecorderTest, UnlimitedResponseBytesRecordsLargeBody) {
  // A limit of 0 means "unlimited": a positive Content-Length must not make
  // the recorder drop the response.
  const GoogleString body(4 * kMaxResponseBytes, 'a');
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  prelim_headers.Add(HttpAttributes::kContentLength,
                     Integer64ToString(body.size()));
  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);

  std::unique_ptr<InPlaceResourceRecorder> recorder(
      MakeRecorderWithLimit(kTestUrl, 0));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder->Write(body, message_handler());
  recorder.release()->DoneAndSetHeaders(&ok_headers, true /* complete */);

  EXPECT_EQ(0, IproVar("ipro_recorder_dropped_due_to_size"));
  EXPECT_EQ(1, IproVar("ipro_recorder_inserted_into_cache"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderTest, OversizeContentLengthDropsEarly) {
  // With a positive limit, a Content-Length above it is rejected as soon as
  // the headers are seen, before any body is written.
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  prelim_headers.Add(HttpAttributes::kContentLength,
                     Integer64ToString(kMaxResponseBytes + 100));

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);

  // The early rejection happens before the response completes.
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_due_to_size"));
  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);
  recorder.release()->DoneAndSetHeaders(&ok_headers, true /* complete */);
}

TEST_F(InPlaceResourceRecorderTest, LoadShedCountsDroppedDueToLoad) {
  // MakeRecorder allows 4 concurrent recordings. Hold 4 alive to fill the
  // slots so the 5th is load-shed at construction: it counts as dropped due
  // to load, never as a failure. (No terminal invariant here -- the 4
  // blockers are deliberately abandoned mid-recording.)
  std::vector<std::unique_ptr<InPlaceResourceRecorder>> blockers;
  for (int i = 0; i < 4; ++i) {
    blockers.emplace_back(MakeRecorder(kTestUrl));
  }
  InPlaceResourceRecorder* shed = MakeRecorder(kTestUrl);
  EXPECT_TRUE(shed->failed());

  ResponseHeaders ok_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &ok_headers);
  shed->DoneAndSetHeaders(&ok_headers, true /* complete response */);

  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_due_to_load"));
  EXPECT_EQ(0, IproVar("ipro_recorder_failed"));
  EXPECT_THAT(MessageDump(),
              ::testing::HasSubstr("too many concurrent recordings"));
}

TEST_F(InPlaceResourceRecorderTest, WriteInflateFailureCountsFailed) {
  // A response declared gzip whose body is not valid gzip makes the inflater
  // error: a genuine recording malfunction, counted as failed and logged at
  // warning severity with the URL.
  DisableGzip();
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  prelim_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);

  ResponseHeaders final_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
  final_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  final_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder->Write("this is definitely not valid gzip data, no magic bytes",
                  message_handler());
  recorder.release()->DoneAndSetHeaders(&final_headers, true /* complete */);

  EXPECT_EQ(1, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(0, IproVar("ipro_recorder_dropped_due_to_size"));
  EXPECT_EQ(0, IproVar("ipro_recorder_empty"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(), ::testing::HasSubstr("write/inflate error"));
}

TEST_F(InPlaceResourceRecorderTest, TruncatedGzipBodyIsNotRecorded) {
  // The response arrives whole, but its gzip body stops before the end of the
  // compressed stream (here: no trailer). What inflated is only part of the
  // resource, so it is not recorded; it counts as failed, like a truncation.
  DisableGzip();
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  prelim_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);

  ResponseHeaders final_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
  final_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  final_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  const size_t kGzipTrailerSize = 8;
  StringPiece truncated(reinterpret_cast<const char*>(&kGzippedData[0]),
                        sizeof(kGzippedData) - kGzipTrailerSize);
  EXPECT_TRUE(recorder->Write(truncated, message_handler()));
  recorder.release()->DoneAndSetHeaders(&final_headers, true /* complete */);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  // Nothing is stored; the failure is remembered instead.
  EXPECT_EQ(
      HTTPCache::FindResult(HTTPCache::kRecentFailure, kFetchStatusOtherError),
      HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  EXPECT_EQ(1, IproVar("ipro_recorder_failed"));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  ExpectTerminalInvariant();
  EXPECT_THAT(MessageDump(),
              ::testing::HasSubstr("ends before the end of its stream"));
}

// A compressed body that cannot be inflated whole is remembered as a failure:
// within the remember window the in-place lookup no longer asks the server to
// record the URL, so it is neither inflated nor warned about again. Once the
// window passes, the URL is recorded again.
TEST_F(InPlaceResourceRecorderTest, InflateFailureIsNotRetriedForAWhile) {
  const char kCssUrl[] = "http://www.example.com/styles.css";
  options()->EnableFilter(RewriteOptions::kRewriteCss);
  options()->set_in_place_rewriting_enabled(true);
  rewrite_driver()->AddFilters();

  // Looks kCssUrl up in place, as a server module does before deciding to
  // record it; returns the status the lookup answers with.
  auto lookup_status = [this, kCssUrl]() {
    WorkerTestBase::SyncPoint sync(server_context()->thread_system());
    ResponseHeaders response;
    NotifyingFetch fetch(RequestContext::NewTestRequestContext(
                             server_context()->thread_system()),
                         options(), kCssUrl, &sync, &response);
    rewrite_driver()->SetRequestHeaders(*fetch.request_headers());
    rewrite_driver()->FetchInPlaceResource(GoogleUrl(kCssUrl), false, &fetch);
    sync.Wait();
    rewrite_driver()->WaitForShutDown();
    mock_scheduler()->AwaitQuiescence();
    ClearRewriteDriver();
    return response.status_code();
  };

  const size_t kGzipTrailerSize = 8;
  const GoogleString gzipped(reinterpret_cast<const char*>(&kGzippedData[0]),
                             sizeof(kGzippedData));
  const struct {
    const char* name;
    GoogleString body;
  } cases[] = {
      {"truncated", gzipped.substr(0, gzipped.size() - kGzipTrailerSize)},
      {"corrupt", "this is definitely not valid gzip data, no magic bytes"},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.name);
    // Starts with a cache that knows nothing of the URL.
    lru_cache()->Clear();
    ClearStats();

    // A miss asks the server to record the URL.
    ASSERT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus, lookup_status());

    ResponseHeaders prelim_headers;
    prelim_headers.set_status_code(HttpStatus::kOK);
    prelim_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
    ResponseHeaders final_headers;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
    final_headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
    final_headers.ComputeCaching();
    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kCssUrl));
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
    recorder->Write(c.body, message_handler());
    recorder.release()->DoneAndSetHeaders(&final_headers, true /* complete */);
    EXPECT_EQ(1, IproVar("ipro_recorder_failed"));

    HTTPValue value_out;
    ResponseHeaders headers_out;
    EXPECT_EQ(
        HTTPCache::FindResult(HTTPCache::kRecentFailure,
                              kFetchStatusOtherError),
        HttpBlockingFind(kCssUrl, http_cache(), &value_out, &headers_out));

    // Within the window the lookup no longer asks for a recording.
    EXPECT_NE(CacheUrlAsyncFetcher::kNotInCacheStatus, lookup_status());

    // After it, the URL is recorded again.
    AdvanceTimeMs(301 * Timer::kSecondMs);
    EXPECT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus, lookup_status());
  }
}

// The seam hands the recorder the caching headers as the origin sent them;
// the final headers carry the server's.  Storing needs both to allow it, for
// the shorter of the two lifetimes.
class InPlaceResourceRecorderCorsTest : public InPlaceResourceRecorderTest {
 protected:
  // Records kHello at kTestUrl with final headers carrying the given CORS
  // headers (none for a null one), with `guard` as InPlaceCorsGuard, and
  // returns what the cache then holds for the URL.
  HTTPCache::FindResult Record(const char* acao, const char* vary,
                               bool guard = true) {
    ResponseHeaders final_headers;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
    if (acao != nullptr) {
      final_headers.Add(HttpAttributes::kAccessControlAllowOrigin, acao);
    }
    if (vary != nullptr) {
      final_headers.Add(HttpAttributes::kVary, vary);
    }
    final_headers.ComputeCaching();
    HttpOptions http_options = options()->ComputeHttpOptions();
    http_options.ipro_cors_guard = guard;
    RequestContextPtr request_context(new RequestContext(
        http_options, server_context()->thread_system()->NewMutex(), timer()));
    RequestHeaders headers;
    std::unique_ptr<InPlaceResourceRecorder> recorder(
        new InPlaceResourceRecorder(
            request_context, kTestUrl, rewrite_driver_->CacheFragment(),
            headers.GetProperties(), kMaxResponseBytes, 4, http_cache(),
            statistics(), message_handler()));
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &final_headers);
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&final_headers,
                                          true /* complete response */);
    HTTPValue value_out;
    ResponseHeaders headers_out;
    return HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out);
  }
};

// A response whose Access-Control-Allow-Origin names one origin is not
// recorded, and nothing is remembered against the URL.
TEST_F(InPlaceResourceRecorderCorsTest, OriginSpecificResponseNotRecorded) {
  EXPECT_EQ(kNotFoundResult, Record("https://a.example", nullptr));
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_cors_specific"));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderCorsTest, VaryOriginResponseNotRecorded) {
  EXPECT_EQ(kNotFoundResult, Record("*", "Accept-Encoding, Origin"));
  EXPECT_EQ(1, IproVar("ipro_recorder_dropped_cors_specific"));
  ExpectTerminalInvariant();
}

// A response every origin may use is recorded as before.
TEST_F(InPlaceResourceRecorderCorsTest, WildcardResponseRecorded) {
  EXPECT_EQ(kFoundResult, Record("*", nullptr));
  EXPECT_EQ(0, IproVar("ipro_recorder_dropped_cors_specific"));
  ExpectTerminalInvariant();
}

// With InPlaceCorsGuard off it is recorded, as before.
TEST_F(InPlaceResourceRecorderCorsTest, GuardOffRecordsOriginSpecific) {
  EXPECT_EQ(kFoundResult, Record("https://a.example", nullptr, false));
  EXPECT_EQ(0, IproVar("ipro_recorder_dropped_cors_specific"));
}

// The whole sequence at the origin: a script is optimized; a request with
// Origin is declined, and the server's answer to it (made for that origin)
// reaches the recorder, as it does in every server module.  The entry the
// other requests are served from is unchanged, and a request without Origin
// still gets the optimized version.
TEST_F(InPlaceResourceRecorderCorsTest,
       DeclinedOriginRequestKeepsCleanEntryAndOptimizedCopy) {
  const char kJsUrl[] = "http://www.example.com/script.js";
  const char kJs[] = "var  answer = 42 ;\n";
  options()->EnableFilter(RewriteOptions::kRewriteJavascriptExternal);
  options()->set_in_place_rewriting_enabled(true);
  rewrite_driver()->AddFilters();
  ResponseHeaders clean;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &clean);
  clean.ComputeCaching();
  SetFetchResponse(kJsUrl, clean, kJs);
  http_cache()->Put(kJsUrl, rewrite_driver_->CacheFragment(),
                    RequestHeaders::Properties(),
                    ResponseHeaders::GetVaryOption(options()->respect_vary()),
                    &clean, kJs, message_handler());

  // Serves kJsUrl in place at the origin; returns the body ("" if the
  // request was left to the server) and sets *status.
  auto serve = [this, kJsUrl](const char* origin, int* status) {
    WorkerTestBase::SyncPoint sync(server_context()->thread_system());
    ResponseHeaders response;
    NotifyingFetch fetch(RequestContext::NewTestRequestContext(
                             server_context()->thread_system()),
                         options(), kJsUrl, &sync, &response);
    if (origin != nullptr) {
      fetch.request_headers()->Add(HttpAttributes::kOrigin, origin);
    }
    rewrite_driver()->SetRequestHeaders(*fetch.request_headers());
    rewrite_driver()->FetchInPlaceResource(GoogleUrl(kJsUrl), false, &fetch);
    sync.Wait();
    rewrite_driver()->WaitForShutDown();
    mock_scheduler()->AwaitQuiescence();
    *status = response.status_code();
    GoogleString body = fetch.content().as_string();
    ClearRewriteDriver();
    return body;
  };

  int status = 0;
  EXPECT_EQ(kJs, serve(nullptr, &status));  // Optimization starts.
  const GoogleString optimized = serve(nullptr, &status);
  ASSERT_NE(kJs, optimized);

  HTTPValue before_value;
  ResponseHeaders before;
  ASSERT_EQ(kFoundResult,
            HttpBlockingFind(kJsUrl, http_cache(), &before_value, &before));
  StringPiece before_body;
  before_value.ExtractContents(&before_body);
  const GoogleString before_text = StrCat(before.ToString(), before_body);

  EXPECT_EQ("", serve("https://a.example", &status));
  EXPECT_EQ(CacheUrlAsyncFetcher::kNotInCacheStatus, status);
  // The server answers it, adding the header for that origin, and records.
  ResponseHeaders for_a;
  SetDefaultLongCacheHeaders(&kContentTypeJavascript, &for_a);
  for_a.Add(HttpAttributes::kAccessControlAllowOrigin, "https://a.example");
  for_a.Add(HttpAttributes::kVary, "Origin");
  for_a.ComputeCaching();
  std::unique_ptr<InPlaceResourceRecorder> recorder(new InPlaceResourceRecorder(
      RequestContext::NewTestRequestContext(server_context()->thread_system()),
      kJsUrl, rewrite_driver_->CacheFragment(),
      RequestHeaders().GetProperties(), kMaxResponseBytes, 4, http_cache(),
      statistics(), message_handler()));
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &for_a);
  recorder->Write(kJs, message_handler());
  recorder.release()->DoneAndSetHeaders(&for_a, true /* complete response */);

  HTTPValue after_value;
  ResponseHeaders after;
  ASSERT_EQ(kFoundResult,
            HttpBlockingFind(kJsUrl, http_cache(), &after_value, &after));
  StringPiece after_body;
  after_value.ExtractContents(&after_body);
  EXPECT_EQ(before_text, StrCat(after.ToString(), after_body));
  EXPECT_FALSE(after.Has(HttpAttributes::kAccessControlAllowOrigin));

  EXPECT_EQ(optimized, serve(nullptr, &status));
  EXPECT_EQ(HttpStatus::kOK, status);
}

class InPlaceResourceRecorderOriginCachingTest
    : public InPlaceResourceRecorderTest {
 protected:
  // Records kHello with final headers whose Cache-Control the server set
  // (`server_cache_control`), and, when `origin_cache_control` is not null,
  // the origin's Cache-Control handed over by the seam.  Returns what the
  // cache holds for the URL afterwards.
  HTTPCache::FindResult RecordUnderDirective(
      const char* origin_cache_control, ResponseHeaders* headers_out,
      const char* server_cache_control = "max-age=3600") {
    ResponseHeaders prelim_headers;
    prelim_headers.set_status_code(HttpStatus::kOK);

    ResponseHeaders final_headers;
    SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
    final_headers.Replace(HttpAttributes::kCacheControl, server_cache_control);
    final_headers.ComputeCaching();

    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    if (origin_cache_control != nullptr) {
      ResponseHeaders origin;
      origin.Add(HttpAttributes::kCacheControl, origin_cache_control);
      recorder->SetOriginCachingHeaders(origin);
    }
    recorder->ConsiderResponseHeaders(
        InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&final_headers,
                                          true /* complete response */);

    HTTPValue value_out;
    return HttpBlockingFind(kTestUrl, http_cache(), &value_out, headers_out);
  }
};

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       ThePremiseTheDirectiveAloneIsStored) {
  ResponseHeaders headers_out;
  EXPECT_EQ(kFoundResult, RecordUnderDirective(nullptr, &headers_out));
  EXPECT_EQ(3600 * Timer::kSecondMs, headers_out.cache_ttl_ms());
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       AnOriginPrivateResponseIsNotStored) {
  ResponseHeaders headers_out;
  EXPECT_NE(kFoundResult,
            RecordUnderDirective("private, max-age=600", &headers_out));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       AnOriginNoStoreResponseIsNotStored) {
  ResponseHeaders headers_out;
  EXPECT_NE(kFoundResult, RecordUnderDirective("no-store", &headers_out));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       AnOriginPublicResponseIsStoredWithTheOriginsLifetime) {
  ResponseHeaders headers_out;
  ASSERT_EQ(kFoundResult,
            RecordUnderDirective("public, max-age=600", &headers_out));
  EXPECT_EQ(600 * Timer::kSecondMs, headers_out.cache_ttl_ms());
  EXPECT_TRUE(headers_out.HasValue(HttpAttributes::kCacheControl, "public"));
  EXPECT_TRUE(
      headers_out.HasValue(HttpAttributes::kCacheControl, "max-age=600"));
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       AServerNoStoreRefusesAnOriginPublicResponse) {
  ResponseHeaders headers_out;
  EXPECT_NE(kFoundResult, RecordUnderDirective("public, max-age=600",
                                               &headers_out, "no-store"));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
  ExpectTerminalInvariant();
}

TEST_F(InPlaceResourceRecorderOriginCachingTest, TheShorterLifetimeIsStored) {
  ResponseHeaders headers_out;
  ASSERT_EQ(kFoundResult, RecordUnderDirective("public, max-age=600",
                                               &headers_out, "max-age=60"));
  EXPECT_EQ(60 * Timer::kSecondMs, headers_out.cache_ttl_ms());
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       AServerLifetimeClampsAnOriginThatStatesNone) {
  // A storable origin with no lifetime would get the implicit one.
  ResponseHeaders headers_out;
  ASSERT_EQ(kFoundResult,
            RecordUnderDirective("public", &headers_out, "max-age=60"));
  EXPECT_EQ(60 * Timer::kSecondMs, headers_out.cache_ttl_ms());
}

TEST_F(InPlaceResourceRecorderOriginCachingTest,
       TheOriginsHeadersOutrankASavedCacheControl) {
  ResponseHeaders final_headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &final_headers);
  final_headers.Replace(HttpAttributes::kCacheControl,
                        "max-age=3600, s-maxage=10");
  final_headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  ResponseHeaders origin;
  origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
  recorder->SetOriginCachingHeaders(origin);
  recorder->SaveCacheControl("max-age=3600");
  ResponseHeaders prelim_headers;
  prelim_headers.set_status_code(HttpStatus::kOK);
  recorder->ConsiderResponseHeaders(
      InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
  recorder->Write(kHello, message_handler());
  recorder.release()->DoneAndSetHeaders(&final_headers, true);

  HTTPValue value_out;
  ResponseHeaders headers_out;
  ASSERT_EQ(kFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  EXPECT_EQ(600 * Timer::kSecondMs, headers_out.cache_ttl_ms());
}

// The recorder captures the response the server produced for one client's
// request, with that client's own Accept, Origin and User-Agent.  An answer
// the origin says varies on any of them is that client's alone: with
// RespectVary off (the default) it must still not be stored for the next
// client, while answers that vary on nothing beyond Accept-Encoding still are.
class InPlaceResourceRecorderVaryTest : public InPlaceResourceRecorderTest {
 protected:
  // Records kHello for a client that sends Accept and Origin, with `vary` as
  // the response's Vary (none when empty); `full_headers_first` delivers the
  // full headers up front, as nginx does.  When `origin_vary` is not null the
  // seam also hands over the origin's caching headers, with that Vary (none
  // when empty).  Returns what the cache holds.
  // `cors_guard` is InPlaceCorsGuard.
  HTTPCache::FindResult RecordWithVary(StringPiece vary,
                                       bool full_headers_first,
                                       const char* origin_vary = nullptr,
                                       bool cors_guard = true) {
    ResponseHeaders headers;
    SetDefaultLongCacheHeaders(&kContentTypeJpeg, &headers);
    if (!vary.empty()) {
      headers.Add(HttpAttributes::kVary, vary);
    }
    headers.ComputeCaching();

    RequestHeaders client;
    client.Add(HttpAttributes::kAccept, "image/webp,*/*");
    client.Add(HttpAttributes::kOrigin, "http://one.example.com");
    HttpOptions http_options = kDefaultHttpOptionsForTests;
    http_options.ipro_cors_guard = cors_guard;
    std::unique_ptr<InPlaceResourceRecorder> recorder(
        new InPlaceResourceRecorder(
            RequestContextPtr(new RequestContext(
                http_options, server_context()->thread_system()->NewMutex(),
                timer())),
            kTestUrl, rewrite_driver_->CacheFragment(), client.GetProperties(),
            kMaxResponseBytes, 4 /* max_concurrent_recordings */, http_cache(),
            statistics(), message_handler()));
    EXPECT_FALSE(recorder->http_options().respect_vary);
    if (origin_vary != nullptr) {
      ResponseHeaders origin;
      origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
      if (*origin_vary != '\0') {
        origin.Add(HttpAttributes::kVary, origin_vary);
      }
      recorder->SetOriginCachingHeaders(origin);
    }
    if (full_headers_first) {
      recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                        &headers);
    } else {
      ResponseHeaders prelim_headers;
      prelim_headers.set_status_code(HttpStatus::kOK);
      recorder->ConsiderResponseHeaders(
          InPlaceResourceRecorder::kPreliminaryHeaders, &prelim_headers);
    }
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&headers,
                                          true /* complete response */);

    HTTPValue value_out;
    ResponseHeaders headers_out;
    return HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out);
  }
};

TEST_F(InPlaceResourceRecorderVaryTest, AnswerVaryingOnTheRequestIsNotStored) {
  for (bool full_headers_first : {false, true}) {
    for (const char* vary : {"Accept", "Origin", "User-Agent", "accept",
                             "Accept-Encoding, Accept", "*"}) {
      SCOPED_TRACE(StrCat(vary, full_headers_first ? " full" : " prelim"));
      lru_cache()->Clear();
      ClearStats();
      const HTTPCache::FindResult found =
          RecordWithVary(vary, full_headers_first);
      EXPECT_NE(kFoundResult, found);
      EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
      if (StringCaseEqual(vary, "Origin")) {
        // Made for one origin (InPlaceCorsGuard): skipped without remembering
        // anything against the URL, so it cannot displace the entry other
        // requests are served from.
        EXPECT_EQ(kNotFoundResult, found);
        EXPECT_EQ(1, IproVar("ipro_recorder_dropped_cors_specific"));
        EXPECT_EQ(0, IproVar("ipro_recorder_not_cacheable"));
      } else {
        EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
      }
      ExpectTerminalInvariant();
    }
  }
}

// With InPlaceCorsGuard off, an answer varying on Origin is refused like any
// other answer varying on the request: not stored, remembered as such.
TEST_F(InPlaceResourceRecorderVaryTest, AnswerVaryingOnOriginWithGuardOff) {
  for (bool full_headers_first : {false, true}) {
    SCOPED_TRACE(full_headers_first ? "full" : "prelim");
    lru_cache()->Clear();
    ClearStats();
    EXPECT_NE(kFoundResult,
              RecordWithVary("Origin", full_headers_first, nullptr, false));
    EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
    EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
    EXPECT_EQ(0, IproVar("ipro_recorder_dropped_cors_specific"));
    ExpectTerminalInvariant();
  }
}

// With the origin's caching headers handed over by the seam, the response is
// judged as the server finalized it and again with the origin's fields in
// place; a Vary on the request from either side refuses it.
TEST_F(InPlaceResourceRecorderVaryTest,
       AnswerVaryingOnTheRequestIsNotStoredWithOriginCachingHeaders) {
  struct Case {
    const char* server_vary;
    const char* origin_vary;
  };
  for (const Case& c : {Case{"Accept", ""}, Case{"", "Origin"},
                        Case{"Accept-Encoding", "User-Agent"}}) {
    SCOPED_TRACE(StrCat("server=", c.server_vary, " origin=", c.origin_vary));
    lru_cache()->Clear();
    ClearStats();
    const HTTPCache::FindResult found =
        RecordWithVary(c.server_vary, true, c.origin_vary);
    EXPECT_NE(kFoundResult, found);
    EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
    if (StringCaseEqual(c.origin_vary, "Origin")) {
      // The origin's Vary: Origin is carried onto the final headers, which
      // then were made for one origin: skipped, nothing remembered.
      EXPECT_EQ(kNotFoundResult, found);
      EXPECT_EQ(1, IproVar("ipro_recorder_dropped_cors_specific"));
      EXPECT_EQ(0, IproVar("ipro_recorder_not_cacheable"));
    } else {
      EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
    }
  }
  // Control: neither side varies on the request.
  lru_cache()->Clear();
  ClearStats();
  EXPECT_EQ(kFoundResult, RecordWithVary("Accept-Encoding", true, ""));
}

TEST_F(InPlaceResourceRecorderVaryTest, AnswerVaryingOnlyOnEncodingIsStored) {
  for (const char* vary : {"", "Accept-Encoding"}) {
    SCOPED_TRACE(vary);
    lru_cache()->Clear();
    ClearStats();
    EXPECT_EQ(kFoundResult, RecordWithVary(vary, true));
    EXPECT_EQ(1, IproVar("ipro_recorder_inserted_into_cache"));
  }
}

// The recorder stores the response the server produced for one visitor's
// request.  When that request carried a cookie the response may be the
// visitor's own: it is stored only when the origin marks it shareable.
class InPlaceResourceRecorderCookieTest : public InPlaceResourceRecorderTest {
 protected:
  HTTPCache::FindResult Record(const RequestHeaders& request,
                               const char* content_type,
                               const char* cache_control) {
    ResponseHeaders headers;
    headers.SetStatusAndReason(HttpStatus::kOK);
    headers.SetDate(timer()->NowMs());
    headers.Add(HttpAttributes::kContentType, content_type);
    if (cache_control != nullptr) {
      headers.Add(HttpAttributes::kCacheControl, cache_control);
    }
    headers.ComputeCaching();
    std::unique_ptr<InPlaceResourceRecorder> recorder(
        new InPlaceResourceRecorder(
            RequestContext::NewTestRequestContext(
                server_context()->thread_system()),
            kTestUrl, rewrite_driver_->CacheFragment(), request.GetProperties(),
            kMaxResponseBytes, 4 /* max_concurrent_recordings */, http_cache(),
            statistics(), message_handler()));
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &headers);
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&headers,
                                          true /* complete response */);
    HTTPValue value_out;
    ResponseHeaders headers_out;
    return HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out);
  }
};

TEST_F(InPlaceResourceRecorderCookieTest, StoredOnlyWhenTheOriginMarksIt) {
  struct Case {
    const char* content_type;
    const char* cache_control;
    bool stored_for_cookie;
  };
  const Case kCases[] = {
      {"application/json", "max-age=600", false},
      {"application/json", "public, max-age=600", true},
      {"application/json", "max-age=600, s-maxage=600", true},
      {"application/json", "max-age=600, s-maxage=600, s-maxage=600", false},
      {"image/png", "max-age=600", true},
      {"text/css", "max-age=600", true},
      {"image/png", nullptr, false},  // the implicit lifetime only
  };
  RequestHeaders cookie;
  cookie.Add(HttpAttributes::kCookie, "session=1");
  RequestHeaders empty_cookie;
  empty_cookie.Add(HttpAttributes::kCookie, "");
  RequestHeaders no_cookie;
  for (const Case& c : kCases) {
    for (const RequestHeaders* request : {&cookie, &empty_cookie, &no_cookie}) {
      SCOPED_TRACE(
          StrCat(c.content_type, " / ",
                 c.cache_control == nullptr ? "(none)" : c.cache_control,
                 request == &no_cookie ? " / no cookie" : " / cookie"));
      lru_cache()->Clear();
      ClearStats();
      const bool expect_stored = request == &no_cookie || c.stored_for_cookie;
      EXPECT_EQ(expect_stored, Record(*request, c.content_type,
                                      c.cache_control) == kFoundResult);
      EXPECT_EQ(expect_stored ? 1 : 0,
                IproVar("ipro_recorder_inserted_into_cache"));
    }
  }
}

// Judged without the in-place s-maxage (SaveCacheControl holds what was there
// before): a response with no lifetime of its own, to a request with a
// cookie, is not stored.
TEST_F(InPlaceResourceRecorderCookieTest,
       StoreDecisionUsesTheSavedCacheControl) {
  for (const char* saved : {"", "max-age=600"}) {
    SCOPED_TRACE(saved);
    lru_cache()->Clear();
    ClearStats();
    RequestHeaders cookie;
    cookie.Add(HttpAttributes::kCookie, "session=1");
    ResponseHeaders headers;
    headers.SetStatusAndReason(HttpStatus::kOK);
    headers.SetDate(timer()->NowMs());
    headers.Add(HttpAttributes::kContentType, "application/json");
    headers.Add(
        HttpAttributes::kCacheControl,
        *saved == '\0' ? "s-maxage=10" : StrCat(saved, ", s-maxage=10"));
    headers.ComputeCaching();
    std::unique_ptr<InPlaceResourceRecorder> recorder(
        new InPlaceResourceRecorder(
            RequestContext::NewTestRequestContext(
                server_context()->thread_system()),
            kTestUrl, rewrite_driver_->CacheFragment(), cookie.GetProperties(),
            kMaxResponseBytes, 4 /* max_concurrent_recordings */, http_cache(),
            statistics(), message_handler()));
    recorder->SaveCacheControl(*saved == '\0' ? nullptr : saved);
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &headers);
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&headers,
                                          true /* complete response */);
    HTTPValue value_out;
    ResponseHeaders headers_out;
    EXPECT_NE(kFoundResult, HttpBlockingFind(kTestUrl, http_cache(), &value_out,
                                             &headers_out));
    EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  }
}

// A response that sets a cookie is not recorded, whatever its caching
// headers say, whether the cookie is in the final headers or only in the
// origin's.
TEST_F(InPlaceResourceRecorderCookieTest, AResponseThatSetsACookieIsNotStored) {
  for (const char* name :
       {HttpAttributes::kSetCookie, HttpAttributes::kSetCookie2}) {
    for (bool only_at_origin : {false, true}) {
      SCOPED_TRACE(StrCat(name, only_at_origin ? " at the origin" : ""));
      lru_cache()->Clear();
      ClearStats();
      ResponseHeaders headers;
      headers.SetStatusAndReason(HttpStatus::kOK);
      headers.SetDate(timer()->NowMs());
      headers.Add(HttpAttributes::kContentType, "text/css");
      headers.Add(HttpAttributes::kCacheControl, "public, max-age=600");
      ResponseHeaders origin;
      origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
      origin.Add(name, "session=1");
      if (!only_at_origin) {
        headers.Add(name, "session=1");
      }
      headers.ComputeCaching();
      RequestHeaders no_cookie;
      std::unique_ptr<InPlaceResourceRecorder> recorder(
          new InPlaceResourceRecorder(
              RequestContext::NewTestRequestContext(
                  server_context()->thread_system()),
              kTestUrl, rewrite_driver_->CacheFragment(),
              no_cookie.GetProperties(), kMaxResponseBytes,
              4 /* max_concurrent_recordings */, http_cache(), statistics(),
              message_handler()));
      recorder->SetOriginCachingHeaders(origin);
      recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                        &headers);
      recorder->Write(kHello, message_handler());
      recorder.release()->DoneAndSetHeaders(&headers,
                                            true /* complete response */);
      HTTPValue value_out;
      ResponseHeaders headers_out;
      EXPECT_NE(kFoundResult, HttpBlockingFind(kTestUrl, http_cache(),
                                               &value_out, &headers_out));
      EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
    }
  }
}

// A request with more header lines than RequestHeaders keeps is not fully
// known: its response is not stored, whatever its own caching headers allow.
// The same response to the same request without the excess lines is, when
// the origin marks it public.
TEST_F(InPlaceResourceRecorderCookieTest,
       RequestWithTooManyHeadersIsNotStored) {
  for (const char* cache_control : {"max-age=600", "public, max-age=600"}) {
    for (bool overflow : {false, true}) {
      SCOPED_TRACE(StrCat(cache_control, overflow ? " / overflowed" : ""));
      lru_cache()->Clear();
      ClearStats();
      RequestHeaders request;
      if (overflow) {
        for (int i = 0; i < RequestHeaders::kMaxHeaders; ++i) {
          request.Add(StrCat("X-Filler-", IntegerToString(i)), "v");
        }
      }
      request.Add(HttpAttributes::kAuthorization, "Bearer token");
      ASSERT_EQ(overflow, request.HeadersOverflowed());
      const bool expect_stored =
          !overflow && StringPiece(cache_control).starts_with("public");
      EXPECT_EQ(expect_stored,
                Record(request, "text/css", cache_control) == kFoundResult);
      EXPECT_EQ(expect_stored ? 1 : 0,
                IproVar("ipro_recorder_inserted_into_cache"));
    }
  }
}

// The origin's own header lines (SetOriginCachingHeaders) did not all fit:
// the response is not stored, though the final headers are whole and allow
// it.  With the origin's lines whole, it is.
TEST_F(InPlaceResourceRecorderTest, OriginWithTooManyHeadersIsNotStored) {
  for (bool overflow : {false, true}) {
    SCOPED_TRACE(overflow ? "origin overflowed" : "origin whole");
    lru_cache()->Clear();
    ClearStats();
    ResponseHeaders origin;
    origin.Add(HttpAttributes::kCacheControl, "public, max-age=600");
    if (overflow) {
      for (int i = origin.NumAttributes(); i <= ResponseHeaders::kMaxHeaders;
           ++i) {
        origin.Add(StrCat("X-Filler-", IntegerToString(i)), "v");
      }
    }
    ASSERT_EQ(overflow, origin.HeadersOverflowed());

    ResponseHeaders headers;
    headers.SetStatusAndReason(HttpStatus::kOK);
    headers.SetDate(timer()->NowMs());
    headers.Add(HttpAttributes::kContentType, "text/css");
    headers.Add(HttpAttributes::kCacheControl, "public, max-age=600");
    headers.ComputeCaching();
    ASSERT_FALSE(headers.HeadersOverflowed());

    std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
    recorder->SetOriginCachingHeaders(origin);
    recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                      &headers);
    recorder->Write(kHello, message_handler());
    recorder.release()->DoneAndSetHeaders(&headers,
                                          true /* complete response */);
    HTTPValue value_out;
    ResponseHeaders headers_out;
    EXPECT_EQ(!overflow,
              kFoundResult == HttpBlockingFind(kTestUrl, http_cache(),
                                               &value_out, &headers_out));
    EXPECT_EQ(overflow ? 0 : 1, IproVar("ipro_recorder_inserted_into_cache"));
  }
}

// A response with more header lines than ResponseHeaders keeps is not
// stored either: a lost line may have been one that limits its caching.
TEST_F(InPlaceResourceRecorderTest, ResponseWithTooManyHeadersIsNotStored) {
  ResponseHeaders headers;
  SetDefaultLongCacheHeaders(&kContentTypeCss, &headers);
  for (int i = headers.NumAttributes(); i <= ResponseHeaders::kMaxHeaders;
       ++i) {
    headers.Add(StrCat("X-Filler-", IntegerToString(i)), "v");
  }
  ASSERT_TRUE(headers.HeadersOverflowed());
  headers.ComputeCaching();

  std::unique_ptr<InPlaceResourceRecorder> recorder(MakeRecorder(kTestUrl));
  recorder->ConsiderResponseHeaders(InPlaceResourceRecorder::kFullHeaders,
                                    &headers);
  recorder->Write(kHello, message_handler());
  recorder.release()->DoneAndSetHeaders(&headers, true /* complete response */);
  HTTPValue value_out;
  ResponseHeaders headers_out;
  EXPECT_NE(kFoundResult,
            HttpBlockingFind(kTestUrl, http_cache(), &value_out, &headers_out));
  EXPECT_EQ(0, IproVar("ipro_recorder_inserted_into_cache"));
  EXPECT_EQ(1, IproVar("ipro_recorder_not_cacheable"));
}

}  // namespace

}  // namespace net_instaweb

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

// Unit-test InflatingFetch.

#include "net/instaweb/http/public/inflating_fetch.h"

#include <cstddef>
#include <memory>

#include "net/instaweb/http/public/async_fetch.h"  // for StringAsyncFetch
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/request_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/kernel/util/platform.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace {

const char kClearData[] = "Hello";

// This was generated with 'xxd -i hello.gz' after gzipping a file with "Hello".
const unsigned char kGzippedData[] = {
    0x1f, 0x8b, 0x08, 0x08, 0x3b, 0x3a, 0xf3, 0x4e, 0x00, 0x03, 0x68,
    0x65, 0x6c, 0x6c, 0x6f, 0x00, 0xf3, 0x48, 0xcd, 0xc9, 0xc9, 0x07,
    0x00, 0x82, 0x89, 0xd1, 0xf7, 0x05, 0x00, 0x00, 0x00};

bool binary_data_same(const void* left, size_t left_len, const void* right,
                      size_t right_len) {
  return left_len == right_len && memcmp(left, right, left_len) == 0;
}

}  // namespace

namespace net_instaweb {

class MockFetch : public StringAsyncFetch {
 public:
  explicit MockFetch(const RequestContextPtr& ctx) : StringAsyncFetch(ctx) {}
  ~MockFetch() override {}

  void ExpectAcceptEncoding(const StringPiece& encoding) {
    encoding.CopyToString(&accept_encoding_);
  }

  void HandleHeadersComplete() override {
    if (!accept_encoding_.empty()) {
      EXPECT_TRUE(request_headers()->HasValue(HttpAttributes::kAcceptEncoding,
                                              accept_encoding_));
    }
    StringAsyncFetch::HandleHeadersComplete();
  }

 private:
  // If non-empty, EXPECT that each request must accept this encoding.
  GoogleString accept_encoding_;

  MockFetch(const MockFetch&) = delete;
  MockFetch& operator=(const MockFetch&) = delete;
};

// Counts the body bytes it is given rather than keeping them.
class CountingFetch : public StringAsyncFetch {
 public:
  explicit CountingFetch(const RequestContextPtr& ctx)
      : StringAsyncFetch(ctx) {}
  ~CountingFetch() override {}

  bool HandleWrite(const StringPiece& content,
                   MessageHandler* handler) override {
    bytes_ += content.size();
    return true;
  }

  int64 bytes() const { return bytes_; }

 private:
  int64 bytes_ = 0;

  CountingFetch(const CountingFetch&) = delete;
  CountingFetch& operator=(const CountingFetch&) = delete;
};

// Returns the given number of blanks, gzipped.
GoogleString GzippedBlanks(int64 size) {
  GoogleString gzipped;
  StringWriter writer(&gzipped);
  EXPECT_TRUE(GzipInflater::Deflate(GoogleString(size, ' '),
                                    GzipInflater::kGzip, &writer));
  return gzipped;
}

class InflatingFetchTest : public testing::Test {
 protected:
  InflatingFetchTest()
      : inflating_fetch_(nullptr),
        gzipped_data_(reinterpret_cast<const char*>(kGzippedData),
                      sizeof(kGzippedData)),
        thread_system_(Platform::CreateThreadSystem()) {}

  void SetUp() override {
    mock_fetch_ = std::make_unique<MockFetch>(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    inflating_fetch_ = new InflatingFetch(mock_fetch_.get());
  }

  // Swaps the mock fetch for one that only counts the bytes it is given, so
  // that a large inflated body is never held in memory.
  void UseCountingFetch() {
    inflating_fetch_->Done(false);  // Self-deletes.
    counting_fetch_ = std::make_unique<CountingFetch>(
        RequestContext::NewTestRequestContext(thread_system_.get()));
    inflating_fetch_ = new InflatingFetch(counting_fetch_.get());
  }

  std::unique_ptr<MockFetch> mock_fetch_;
  std::unique_ptr<CountingFetch> counting_fetch_;
  // Self-deletes in Done(), so no need to deallocate.
  InflatingFetch* inflating_fetch_;
  GoogleMessageHandler message_handler_;
  StringPiece gzipped_data_;
  std::unique_ptr<ThreadSystem> thread_system_;
};

// Tests that if we ask for clear text & get it, we pass through the data
// unchanged.
TEST_F(InflatingFetchTest, ClearRequestResponse) {
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(kClearData, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(kClearData, mock_fetch_->buffer());
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// Tests that if we ask for clear text, and get a response that claims to
// be gzipped but is actually garbage, our mock callback gets HandleDone(false)
// called, despite the fact that the fetcher (mocked by this code below) called
// Done(true).
TEST_F(InflatingFetchTest, AutoInflateGarbage) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write("this garbage won't inflate", &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

const int64 kTestLimit = 1 << 20;

// Tests that a body past the limit fails the fetch at the limit.
TEST_F(InflatingFetchTest, AutoInflateStopsAtLimit) {
  UseCountingFetch();
  inflating_fetch_->set_max_inflated_bytes(kTestLimit);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  EXPECT_FALSE(inflating_fetch_->Write(
      GzippedBlanks(16 * kTestLimit), &message_handler_));
  EXPECT_FALSE(inflating_fetch_->Write("more", &message_handler_));
  inflating_fetch_->Done(true);
  EXPECT_LT(0, counting_fetch_->bytes());
  EXPECT_GE(kTestLimit, counting_fetch_->bytes());
  EXPECT_TRUE(counting_fetch_->done());
  EXPECT_FALSE(counting_fetch_->success());
}

// Tests that a body that inflates to exactly the limit is let through.
TEST_F(InflatingFetchTest, AutoInflateUpToLimit) {
  UseCountingFetch();
  inflating_fetch_->set_max_inflated_bytes(kTestLimit);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  EXPECT_TRUE(inflating_fetch_->Write(
      GzippedBlanks(kTestLimit), &message_handler_));
  inflating_fetch_->Done(true);
  EXPECT_EQ(kTestLimit, counting_fetch_->bytes());
  EXPECT_TRUE(counting_fetch_->done());
  EXPECT_TRUE(counting_fetch_->success());
}

// Writes `body` as a gzipped response, in `writes` pieces, and finishes the
// fetch as the fetcher would for a response that arrived whole.
void InflatingFetchTestWriteGzipped(InflatingFetch* fetch, StringPiece body,
                                    int writes, MessageHandler* handler) {
  fetch->response_headers()->Add(HttpAttributes::kContentEncoding,
                                 HttpAttributes::kGzip);
  fetch->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  size_t piece = (body.size() + writes - 1) / writes;
  for (size_t pos = 0; pos < body.size(); pos += piece) {
    fetch->Write(body.substr(pos, piece), handler);
  }
  fetch->Done(true);
}

// The gzip trailer: CRC32 of the data, then its size (ISIZE), 4 bytes each.
const size_t kGzipTrailerSize = 8;

// A gzipped body that stops before the end of the compressed stream fails the
// fetch, so what was inflated is not taken for the whole resource.
TEST_F(InflatingFetchTest, AutoInflateTruncatedMidStream) {
  StringPiece truncated =
      gzipped_data_.substr(0, gzipped_data_.size() - kGzipTrailerSize - 2);
  InflatingFetchTestWriteGzipped(inflating_fetch_, truncated, 1,
                                 &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, AutoInflateMissingTrailer) {
  StringPiece truncated =
      gzipped_data_.substr(0, gzipped_data_.size() - kGzipTrailerSize);
  InflatingFetchTestWriteGzipped(inflating_fetch_, truncated, 2,
                                 &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, AutoInflateBadCrc) {
  GoogleString body(gzipped_data_.data(), gzipped_data_.size());
  body[body.size() - kGzipTrailerSize] ^= 0x01;
  InflatingFetchTestWriteGzipped(inflating_fetch_, body, 1, &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, AutoInflateBadSize) {
  GoogleString body(gzipped_data_.data(), gzipped_data_.size());
  body[body.size() - 4] ^= 0x01;
  InflatingFetchTestWriteGzipped(inflating_fetch_, body, 1, &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

// A body of two gzip members fails the fetch rather than being cut to the
// first, whether the second arrives in the same write or a later one.
TEST_F(InflatingFetchTest, AutoInflateMultiMemberOneWrite) {
  InflatingFetchTestWriteGzipped(inflating_fetch_,
                                 StrCat(gzipped_data_, gzipped_data_), 1,
                                 &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, AutoInflateMultiMemberTwoWrites) {
  InflatingFetchTestWriteGzipped(inflating_fetch_,
                                 StrCat(gzipped_data_, gzipped_data_), 2,
                                 &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_FALSE(mock_fetch_->success());
}

// A valid body written in pieces inflates as before.
TEST_F(InflatingFetchTest, AutoInflateValidInPieces) {
  InflatingFetchTestWriteGzipped(inflating_fetch_, gzipped_data_, 5,
                                 &message_handler_);
  EXPECT_EQ(kClearData, mock_fetch_->buffer());
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// A response that says gzip but carries no body (a HEAD, a 304) is fine.
TEST_F(InflatingFetchTest, AutoInflateNoBody) {
  InflatingFetchTestWriteGzipped(inflating_fetch_, StringPiece(), 1,
                                 &message_handler_);
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// Tests that if we ask for clear text but get a properly compressed buffer,
// that our inflating-fetch will make this transparent to our Expect callback.
TEST_F(InflatingFetchTest, AutoInflate) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->response_headers()->Add(
      HttpAttributes::kContentLength, IntegerToString(gzipped_data_.size()));
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(kClearData, mock_fetch_->buffer())
      << "data should be auto-inflated.";
  EXPECT_TRUE(mock_fetch_->response_headers()->Lookup1(
                  HttpAttributes::kContentEncoding) == nullptr)
      << "Content encoding should be stripped since we inflated the data.";
  // Content-length shouldn't be there (since we don't know the uncompressed
  // size early enough).
  EXPECT_FALSE(
      mock_fetch_->response_headers()->Has(HttpAttributes::kContentLength));
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// Gzipped bytes delivered over the shared-storage write path must still be
// inflated for the wrapped fetch, not forwarded by reference.
TEST_F(InflatingFetchTest, AutoInflateWriteShared) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  GoogleString gzipped(gzipped_data_.data(), gzipped_data_.size());
  SharedString storage(gzipped);
  inflating_fetch_->WriteShared(storage.Value(), storage, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(kClearData, mock_fetch_->buffer())
      << "data should be auto-inflated.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// Tests that if we asked for a gzipped response in the first place that
// we don't inflate or strip the content-encoding header.
TEST_F(InflatingFetchTest, ExpectGzipped) {
  inflating_fetch_->request_headers()->Add(HttpAttributes::kAcceptEncoding,
                                           HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_TRUE(binary_data_same(gzipped_data_.data(), gzipped_data_.length(),
                               mock_fetch_->buffer().data(),
                               mock_fetch_->buffer().size()))
      << "data should be untouched.";
  EXPECT_STREQ(HttpAttributes::kGzip, mock_fetch_->response_headers()->Lookup1(
                                          HttpAttributes::kContentEncoding))
      << "content-encoding not stripped.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// Check that empty blacklist is processed correctly and everything is inflated.
// The blacklist feature has been removed since after this test was written,
// but behavior should be unchanged.
TEST_F(InflatingFetchTest, ExpectUnGzippedOnEmptyBlacklist) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);

  // We need to set Content-Type to one of the octet-streams types.
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentType,
                                            "binary/octet-stream");
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_STREQ(kClearData, mock_fetch_->buffer())
      << "data should be uncompressed when blacklist filter is empty.";
  EXPECT_FALSE(
      mock_fetch_->response_headers()->Has(HttpAttributes::kContentEncoding))
      << "content-encoding is not stripped.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());

  // Check some other type.
  mock_fetch_->Reset();
  inflating_fetch_ = new InflatingFetch(mock_fetch_.get());

  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentType,
                                            "image/gif");
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_STREQ(kClearData, mock_fetch_->buffer())
      << "data should be inflated when content-type is not in blacklist.";
  EXPECT_FALSE(
      mock_fetch_->response_headers()->Has(HttpAttributes::kContentEncoding))
      << "content-encoding is not stripped.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

// "identity" is not a coding of its own.
TEST_F(InflatingFetchTest, GzipWithIdentityIsInflated) {
  inflating_fetch_->Done(false);  // Self-deletes.
  for (const char* codings : {"identity, gzip", "gzip, identity"}) {
    SCOPED_TRACE(codings);
    mock_fetch_->Reset();
    inflating_fetch_ = new InflatingFetch(mock_fetch_.get());
    inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                              codings);
    inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
    inflating_fetch_->Write(gzipped_data_, &message_handler_);
    inflating_fetch_->Done(true);
    EXPECT_EQ(kClearData, mock_fetch_->buffer());
    EXPECT_FALSE(mock_fetch_->response_headers()->IsGzipped());
    EXPECT_TRUE(mock_fetch_->success());
  }
}

// A body with more than one coding is passed on as it is.
TEST_F(InflatingFetchTest, SeveralCodingsNotChanged) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kDeflate);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(gzipped_data_, mock_fetch_->buffer());
  ConstStringStarVector encodings;
  ASSERT_TRUE(mock_fetch_->response_headers()->Lookup(
      HttpAttributes::kContentEncoding, &encodings));
  ASSERT_EQ(2, encodings.size());
  EXPECT_STREQ(HttpAttributes::kDeflate, *encodings[0]);
  EXPECT_STREQ(HttpAttributes::kGzip, *encodings[1]);
  EXPECT_TRUE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, GzippedTwiceNotChanged) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            "gzip, gzip");
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  GoogleString twice;
  StringWriter writer(&twice);
  ASSERT_TRUE(
      GzipInflater::Deflate(gzipped_data_, GzipInflater::kGzip, 9, &writer));
  inflating_fetch_->Write(twice, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(twice, mock_fetch_->buffer());
  EXPECT_TRUE(mock_fetch_->success());
}

// Tests that content that was first gzipped, and then encoded with
// some encoder ("frob") unknown to our system does not get touched.
// We should not attempt to gunzip the 'frob' data.
TEST_F(InflatingFetchTest, GzippedAndFrobbedNotChanged) {
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            "frob");
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);

  EXPECT_EQ(gzipped_data_, mock_fetch_->buffer())
      << "data should be not be altered (even though it happens to be gzipped)";
  ConstStringStarVector encodings;
  ASSERT_TRUE(mock_fetch_->response_headers()->Lookup(
      HttpAttributes::kContentEncoding, &encodings))
      << "deflate encoding remains though gzip encoding is stripped.";
  ASSERT_EQ(2, encodings.size());
  EXPECT_STREQ(HttpAttributes::kGzip, *encodings[0]);
  EXPECT_STREQ("frob", *encodings[1]);
}

TEST_F(InflatingFetchTest, TestEnableGzipFromBackend) {
  mock_fetch_->ExpectAcceptEncoding(HttpAttributes::kGzip);
  inflating_fetch_->EnableGzipFromBackend();
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(kClearData, mock_fetch_->buffer())
      << "data should be auto-inflated.";
  EXPECT_TRUE(mock_fetch_->response_headers()->Lookup1(
                  HttpAttributes::kContentEncoding) == nullptr)
      << "Content encoding should be stripped since we inflated the data.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, TestEnableGzipFromBackendWithCleartext) {
  mock_fetch_->ExpectAcceptEncoding(HttpAttributes::kGzip);
  inflating_fetch_->EnableGzipFromBackend();

  // We are going to ask the mock server for gzip, but we'll get cleartext.
  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(kClearData, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_EQ(kClearData, mock_fetch_->buffer());
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

TEST_F(InflatingFetchTest, TestEnableGzipFromBackendExpectingGzip) {
  inflating_fetch_->request_headers()->Add(HttpAttributes::kAcceptEncoding,
                                           HttpAttributes::kGzip);
  inflating_fetch_->response_headers()->Add(HttpAttributes::kContentEncoding,
                                            HttpAttributes::kGzip);

  // Calling EnableGzipFromBackend here has no effect in this case,
  // because above we declare that we want to see gzipped data coming
  // into our Write methods.
  inflating_fetch_->EnableGzipFromBackend();
  mock_fetch_->ExpectAcceptEncoding(HttpAttributes::kGzip);

  inflating_fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
  inflating_fetch_->Write(gzipped_data_, &message_handler_);
  inflating_fetch_->Done(true);
  EXPECT_TRUE(binary_data_same(gzipped_data_.data(), gzipped_data_.length(),
                               mock_fetch_->buffer().data(),
                               mock_fetch_->buffer().size()))
      << "data should be untouched.";
  EXPECT_STREQ(HttpAttributes::kGzip, mock_fetch_->response_headers()->Lookup1(
                                          HttpAttributes::kContentEncoding))
      << "content-encoding not stripped.";
  EXPECT_TRUE(mock_fetch_->done());
  EXPECT_TRUE(mock_fetch_->success());
}

TEST(StaticInflatingFetchTest, CompressUncompressValue) {
  static const char kHello[] = "hello";
  GoogleMessageHandler handler;
  HTTPValue value;
  value.Write(kHello, &handler);
  ResponseHeaders headers;
  headers.Add(HttpAttributes::kContentType, "text/html");
  value.SetHeaders(&headers);
  HTTPValue compressed_value;
  EXPECT_TRUE(InflatingFetch::GzipValue(9, value, &compressed_value, &headers,
                                        &handler));
  StringPiece contents;
  compressed_value.ExtractContents(&contents);
  // Extract the compressed version, it shouldn't be the same as the initial
  // text.
  EXPECT_NE(kHello, contents);
  EXPECT_STREQ(HttpAttributes::kGzip,
               headers.Lookup1(HttpAttributes::kContentEncoding));
  compressed_value.ExtractHeaders(&headers, &handler);
  HTTPValue uncompressed_value;
  ResponseHeaders temp_headers;
  temp_headers.Add("a", "b");
  uncompressed_value.SetHeaders(&temp_headers);
  ASSERT_TRUE(InflatingFetch::UnGzipValueIfCompressed(
      compressed_value, &headers, &uncompressed_value, &handler));
  uncompressed_value.ExtractContents(&contents);
  // We've unzipped the compressed value, it should now say "hello".
  EXPECT_EQ(kHello, contents);
}

// The same for a cached value.
TEST(StaticInflatingFetchTest, UncompressValueKeepsEarlierCoding) {
  GoogleMessageHandler handler;
  GoogleString twice;
  StringWriter writer(&twice);
  const GoogleString once = GzippedBlanks(1000);
  ASSERT_TRUE(GzipInflater::Deflate(once, GzipInflater::kGzip, 9, &writer));
  HTTPValue compressed_value;
  compressed_value.Write(twice, &handler);
  ResponseHeaders headers;
  headers.Add(HttpAttributes::kContentEncoding, "gzip, gzip");
  compressed_value.SetHeaders(&headers);
  HTTPValue uncompressed_value;
  ASSERT_TRUE(InflatingFetch::UnGzipValueIfCompressed(
      compressed_value, &headers, &uncompressed_value, &handler));
  StringPiece contents;
  uncompressed_value.ExtractContents(&contents);
  EXPECT_EQ(once, contents);
  EXPECT_STREQ(HttpAttributes::kGzip,
               headers.Lookup1(HttpAttributes::kContentEncoding));
}

// Tests that a value that inflates past the limit it is given is left
// compressed.
TEST(StaticInflatingFetchTest, UncompressValueStopsAtLimit) {
  GoogleMessageHandler handler;
  HTTPValue compressed_value;
  compressed_value.Write(GzippedBlanks(16 * kTestLimit), &handler);
  ResponseHeaders headers;
  headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  compressed_value.SetHeaders(&headers);
  HTTPValue uncompressed_value;
  EXPECT_FALSE(InflatingFetch::UnGzipValueIfCompressed(
      compressed_value, &headers, &uncompressed_value, &handler, kTestLimit));
  EXPECT_TRUE(uncompressed_value.Empty());
  EXPECT_TRUE(headers.IsGzipped());
}

// Tests that a value whose compressed body stops early is left compressed.
TEST(StaticInflatingFetchTest, UncompressTruncatedValueFails) {
  GoogleMessageHandler handler;
  GoogleString gzipped = GzippedBlanks(1000);
  gzipped.resize(gzipped.size() - kGzipTrailerSize);
  HTTPValue compressed_value;
  compressed_value.Write(gzipped, &handler);
  ResponseHeaders headers;
  headers.Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
  compressed_value.SetHeaders(&headers);
  HTTPValue uncompressed_value;
  EXPECT_FALSE(InflatingFetch::UnGzipValueIfCompressed(
      compressed_value, &headers, &uncompressed_value, &handler));
  EXPECT_TRUE(uncompressed_value.Empty());
  EXPECT_TRUE(headers.IsGzipped());
}

// TODO(jmarantz): test 'deflate' without gzip

}  // namespace net_instaweb

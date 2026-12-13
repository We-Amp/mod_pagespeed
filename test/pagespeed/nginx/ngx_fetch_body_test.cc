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

#include "pagespeed/nginx/ngx_fetch_body.h"

#include "pagespeed/kernel/http/fetch_limits.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

TEST(NgxFetchBodyTest, ShortBodyAtCloseIsNotComplete) {
  // Headers parsed, 100 bytes announced, 50 received, then the origin
  // closes the connection: the response is incomplete.
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, 100, 0, 50);
  EXPECT_EQ(50u, step.accept);
  EXPECT_FALSE(step.complete);
  EXPECT_FALSE(step.overflow);
  EXPECT_FALSE(NgxFetchCompleteOnClose(true, true, 100, 50));
}

TEST(NgxFetchBodyTest, ExactBodyIsComplete) {
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, 100, 60, 40);
  EXPECT_EQ(40u, step.accept);
  EXPECT_TRUE(step.complete);
  EXPECT_FALSE(step.overflow);
  EXPECT_TRUE(NgxFetchCompleteOnClose(true, true, 100, 100));
}

TEST(NgxFetchBodyTest, LongBodyIsCappedAndFlagged) {
  // 100 bytes announced, 90 already received, 30 more read: only 10 belong
  // to the response.
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, 100, 90, 30);
  EXPECT_EQ(10u, step.accept);
  EXPECT_TRUE(step.complete);
  EXPECT_TRUE(step.overflow);
}

TEST(NgxFetchBodyTest, LongBodyAtCloseIsNotComplete) {
  EXPECT_FALSE(NgxFetchCompleteOnClose(true, true, 100, 150));
}

TEST(NgxFetchBodyTest, ZeroLengthBodyRejectsAnyBytes) {
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, 0, 0, 5);
  EXPECT_EQ(0u, step.accept);
  EXPECT_TRUE(step.complete);
  EXPECT_TRUE(step.overflow);
}

TEST(NgxFetchBodyTest, UnknownLengthAcceptsEverythingUntilClose) {
  // No content-length: a close-delimited body (the fetcher sends HTTP/1.0
  // requests, so it does not negotiate chunked framing). Every byte is
  // accepted and completion is decided at close by the headers alone.
  NgxFetchBodyStep step = NgxFetchAcceptBody(false, -1, 1000, 4096);
  EXPECT_EQ(4096u, step.accept);
  EXPECT_FALSE(step.complete);
  EXPECT_FALSE(step.overflow);
  EXPECT_TRUE(NgxFetchCompleteOnClose(true, false, -1, 5096));
  EXPECT_TRUE(NgxFetchCompleteOnClose(true, false, -1, 0));
}

TEST(NgxFetchBodyTest, HeadResponseIsCompleteWithItsHeaders) {
  // A HEAD response with Content-Length: 100 and no body bytes. The close
  // rule alone would reject it (0 of 100 bytes), so the fetcher finishes it
  // as soon as its headers are complete.
  EXPECT_TRUE(NgxFetchResponseHasNoBody(200, true));
  EXPECT_FALSE(NgxFetchCompleteOnClose(true, true, 100, 0));
  // 204 and 304 carry no body for any method; other GET responses do.
  EXPECT_TRUE(NgxFetchResponseHasNoBody(204, false));
  EXPECT_TRUE(NgxFetchResponseHasNoBody(304, false));
  EXPECT_FALSE(NgxFetchResponseHasNoBody(200, false));
}

TEST(NgxFetchBodyTest, IncompleteHeadersAtCloseAreNotComplete) {
  EXPECT_FALSE(NgxFetchCompleteOnClose(false, false, -1, 0));
}

const int64 kMaxBody = static_cast<int64>(kMaxFetchResponseBodyBytes);

TEST(NgxFetchBodyTest, AnnouncedLengthOverTheLimitIsTooLarge) {
  // Nothing is accepted, from the first byte on.
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, kMaxBody + 1, 0, 4096);
  EXPECT_EQ(0u, step.accept);
  EXPECT_TRUE(step.too_large);
  EXPECT_FALSE(step.complete);
  step = NgxFetchAcceptBody(true, int64{1} << 62, 0, 1);
  EXPECT_EQ(0u, step.accept);
  EXPECT_TRUE(step.too_large);
}

TEST(NgxFetchBodyTest, BodyWithoutLengthPastTheLimitIsTooLarge) {
  NgxFetchBodyStep step = NgxFetchAcceptBody(false, -1, kMaxBody - 10, 11);
  EXPECT_EQ(0u, step.accept);
  EXPECT_TRUE(step.too_large);
  EXPECT_FALSE(step.complete);
  step = NgxFetchAcceptBody(false, -1, kMaxBody, 1);
  EXPECT_TRUE(step.too_large);
}

TEST(NgxFetchBodyTest, BodyExactlyAtTheLimitIsAccepted) {
  // Announced: the last bytes complete the body.
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, kMaxBody, kMaxBody - 10, 10);
  EXPECT_EQ(10u, step.accept);
  EXPECT_TRUE(step.complete);
  EXPECT_FALSE(step.overflow);
  EXPECT_FALSE(step.too_large);
  // Without a length: reaching the limit is fine, passing it is not.
  step = NgxFetchAcceptBody(false, -1, kMaxBody - 10, 10);
  EXPECT_EQ(10u, step.accept);
  EXPECT_FALSE(step.complete);
  EXPECT_FALSE(step.too_large);
}

TEST(NgxFetchBodyTest, OverflowPastAnAnnouncedLengthIsNotTooLarge) {
  // Bytes past an announced length under the limit stay an overflow, even
  // when the bytes read would pass the limit.
  NgxFetchBodyStep step = NgxFetchAcceptBody(true, kMaxBody, kMaxBody - 1, 64);
  EXPECT_EQ(1u, step.accept);
  EXPECT_TRUE(step.complete);
  EXPECT_TRUE(step.overflow);
  EXPECT_FALSE(step.too_large);
}

TEST(NgxFetchBodyTest, BodiesUnderTheLimitAreNeverTooLarge) {
  EXPECT_FALSE(NgxFetchAcceptBody(true, 100, 0, 50).too_large);
  EXPECT_FALSE(NgxFetchAcceptBody(true, 100, 90, 30).too_large);
  EXPECT_FALSE(NgxFetchAcceptBody(true, 0, 0, 5).too_large);
  EXPECT_FALSE(NgxFetchAcceptBody(false, -1, 1000, 4096).too_large);
}

constexpr int64 kMaxHeaders = static_cast<int64>(kMaxFetchResponseHeaderBytes);

TEST(NgxFetchBodyTest, HeadersUpToTheLimitAreAccepted) {
  int64 total = 0;
  EXPECT_TRUE(NgxFetchAcceptHeaderBytes(17, &total));
  EXPECT_EQ(17, total);
  EXPECT_TRUE(NgxFetchAcceptHeaderBytes(kMaxHeaders - 17, &total));
  EXPECT_EQ(kMaxHeaders, total);
  // Nothing more parsed keeps the total where it is.
  EXPECT_TRUE(NgxFetchAcceptHeaderBytes(0, &total));
}

TEST(NgxFetchBodyTest, HeadersPastTheLimitFail) {
  int64 total = kMaxHeaders;
  EXPECT_FALSE(NgxFetchAcceptHeaderBytes(1, &total));
  total = 0;
  EXPECT_FALSE(NgxFetchAcceptHeaderBytes(kMaxHeaders + 1, &total));
}

TEST(NgxFetchBodyTest, HeaderBytesCountTowardTheSameLimit) {
  // Header bytes from several reads count toward the same limit.
  int64 total = 0;
  const size_t kRead = 4096;
  int64 reads = 0;
  while (NgxFetchAcceptHeaderBytes(kRead, &total)) {
    ++reads;
    ASSERT_LE(reads, kMaxHeaders / static_cast<int64>(kRead));
  }
  EXPECT_EQ(kMaxHeaders / static_cast<int64>(kRead), reads);
  EXPECT_GT(total, kMaxHeaders);
}

}  // namespace
}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/critical_finder_support_util.h"

#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {
namespace {

class CriticalFinderSupportUtilTest : public RewriteTestBase {
 protected:
  CriticalFinderSupportUtilTest() {}

  ~CriticalFinderSupportUtilTest() override {}

  void SetUp() override {
    RewriteTestBase::SetUp();
    SetHeaders("Sec-Fetch-Dest", "document");
  }

  void TestPrepareForBeaconInsertionHelper(const StringSet& keys,
                                           BeaconStatus expected_status) {
    BeaconMetadata result;
    if (UpdateCandidateKeys(keys, reports_, &requests_)) {
      AskNextBrowser(&requests_);
    }
    result = Ask();
    EXPECT_EQ(expected_status, result.status);
  }

  // Request headers with one header added, if name is not empty.
  void SetHeaders(StringPiece name, StringPiece value) {
    if (rewrite_driver()->request_headers() != nullptr) {
      ClearRewriteDriver();
    }
    RequestHeaders headers;
    headers.Add(HttpAttributes::kUserAgent,
                UserAgentMatcherTestBase::kChromeUserAgent);
    if (!name.empty()) {
      headers.Add(name, value);
    }
    rewrite_driver()->SetRequestHeaders(headers);
  }

  BeaconMetadata Ask() {
    BeaconMetadata result;
    PrepareForBeaconInsertionHelper(reports_, kLowFreqBeaconMult,
                                    factory()->nonce_generator(),
                                    rewrite_driver(), &requests_, &result);
    return result;
  }

  void AdvanceIntervals(int64 count) {
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs * count);
  }

  void ReceiveReport() {
    RecordCompleteReport(timer()->NowMs(), requests_, &reports_);
    UpdateCriticalKeys(nullptr, StringSet(), 10, &reports_);
  }

  BeaconRequests requests_;
  CriticalKeys reports_;
};

TEST_F(CriticalFinderSupportUtilTest,
       PrepareForBeaconInsertionHelperWithCandidateKeys) {
  StringSet keys;

  keys.insert("a");
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);

  // We shouldn't get another beacon until we either change the keys, or time
  // advances to high frequency beaconing amount.
  TestPrepareForBeaconInsertionHelper(keys, kDoNotBeacon);
  keys.insert("b");
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);
  TestPrepareForBeaconInsertionHelper(keys, kDoNotBeacon);
  factory()->mock_timer()->AdvanceMs(options()->beacon_reinstrument_time_sec() *
                                     Timer::kSecondMs);
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);

  // Verify that if the candidate keys don't change for kHighFreqBeaconCount
  // reports then we transition into low frequency beaconing.
  keys.insert("c");
  for (int i = 0; i < kHighFreqBeaconCount; ++i) {
    TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);
    AdvanceIntervals(1);
    ReceiveReport();
  }
  TestPrepareForBeaconInsertionHelper(keys, kDoNotBeacon);
  AdvanceIntervals(kLowFreqBeaconMult - 1);
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);
  AdvanceIntervals(1);
  TestPrepareForBeaconInsertionHelper(keys, kDoNotBeacon);

  // And changing the keys again should put us back into high frequency
  // beaconing.
  keys.insert("d");
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);
  EXPECT_EQ(0, CurrentReportCount(requests_, reports_));
  AdvanceIntervals(1);
  TestPrepareForBeaconInsertionHelper(keys, kBeaconWithNonce);
}

// Requests that are not answered in time are counted once, however often the
// records are read, until a valid report arrives.
TEST_F(CriticalFinderSupportUtilTest, UnansweredRequestsAreCountedOnce) {
  const GoogleString first = Ask().nonce;
  AdvanceIntervals(1);
  const GoogleString second = Ask().nonce;
  const int64 start_ms = timer()->NowMs();

  SettleNonces(start_ms, reports_, &requests_);
  EXPECT_EQ(2, requests_.pending_nonce_size());
  EXPECT_EQ(0, requests_.browser_lane().unanswered());

  const int64 later_ms = start_ms + kBeaconTimeoutIntervalMs + 1;
  BeaconRequests read_again = requests_;
  SettleNonces(later_ms, reports_, &requests_);
  EXPECT_EQ(0, requests_.pending_nonce_size());
  EXPECT_EQ(2, requests_.browser_lane().unanswered());
  SettleNonces(later_ms, reports_, &requests_);
  EXPECT_EQ(2, requests_.browser_lane().unanswered());

  // The answer to the second one makes both count as settled.
  ASSERT_TRUE(AcceptNonce(start_ms + 1, second, read_again, &reports_));
  RecordCompleteReport(start_ms + 1, read_again, &reports_);
  SettleNonces(later_ms, reports_, &read_again);
  EXPECT_EQ(0, read_again.pending_nonce_size());
  EXPECT_EQ(0, read_again.browser_lane().unanswered());
  SettleNonces(later_ms, reports_, &requests_);
  EXPECT_EQ(0, requests_.browser_lane().unanswered());
}

// While requests are not answered, the page is asked less and less often. Each
// lane has its own count and its own limit.
TEST_F(CriticalFinderSupportUtilTest, UnansweredRequestsSlowBeaconing) {
  const struct {
    bool browser;
    int64 unanswered;
    int64 intervals;
  } kCases[] = {
      {true, 0, 1},   {true, 1, 2},     {true, 2, 4},       {true, 3, 8},
      {true, 4, 12},  {true, 1000, 12}, {false, 0, 1},      {false, 1, 2},
      {false, 6, 64}, {false, 7, 100},  {false, 1000, 100},
  };
  for (const auto& c : kCases) {
    SCOPED_TRACE(StrCat(c.browser ? "browser " : "other ",
                        Integer64ToString(c.unanswered)));
    requests_.Clear();
    // The count of the other lane has no influence.
    requests_.mutable_browser_lane()->set_unanswered(500);
    requests_.mutable_other_lane()->set_unanswered(500);
    (c.browser ? requests_.mutable_browser_lane()
               : requests_.mutable_other_lane())
        ->set_unanswered(c.unanswered);
    SetHeaders(c.browser ? "Sec-Fetch-Dest" : "", "document");
    EXPECT_EQ(kBeaconWithNonce, Ask().status);
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs *
            c.intervals -
        1);
    EXPECT_EQ(kDoNotBeacon, Ask().status);
    factory()->mock_timer()->AdvanceMs(1);
    EXPECT_EQ(kBeaconWithNonce, Ask().status);
  }
}

TEST_F(CriticalFinderSupportUtilTest, BeaconLanes) {
  const char kHttp[] = "http://example.com/";
  const char kHttps[] = "https://example.com/";
  const char kPlain[] =
      "Accept: text/html,*/*;q=0.8|Accept-Language: nl|"
      "Upgrade-Insecure-Requests: 1";
  const struct {
    const char* url;
    GoogleString headers;
    BeaconLane lane;
  } kCases[] = {
      {kHttps, "Sec-Fetch-Dest: document", kBrowserLane},
      {kHttp, "Sec-Fetch-Dest: document", kBrowserLane},
      {kHttps, "Sec-Fetch-Dest: iframe", kOtherLane},
      {kHttps, "Sec-Fetch-Dest: empty|Sec-Fetch-Mode: cors", kOtherLane},
      {kHttps, "", kOtherLane},
      {kHttp, "", kOtherLane},
      // On plain http browsers send no Sec-Fetch headers.
      {kHttp, kPlain, kBrowserLane},
      {kHttps, kPlain, kOtherLane},
      {kHttp, StrCat(kPlain, "|Sec-Fetch-Mode: navigate"), kOtherLane},
      {kHttp, StrCat(kPlain, "|X-Forwarded-Proto: https"), kOtherLane},
      {kHttp, StrCat(kPlain, "|X-Forwarded-Proto: http"), kBrowserLane},
      {kHttp, StrCat(kPlain, "|Forwarded: for=10.0.0.1;proto=https"),
       kOtherLane},
      {kHttp, "Accept: */*|Accept-Language: nl|Upgrade-Insecure-Requests: 1",
       kOtherLane},
      {kHttp, "Accept: text/html|Upgrade-Insecure-Requests: 1", kOtherLane},
      {kHttp, "Accept: text/html|Accept-Language: nl", kOtherLane},
      // Never shown, perhaps.
      {kHttps, "Sec-Fetch-Dest: document|Sec-Purpose: prefetch;prerender",
       kNoLane},
      {kHttps, "Sec-Fetch-Dest: document|Purpose: prefetch", kNoLane},
      {kHttps, "Sec-Fetch-Dest: document|User-Agent: Googlebot/2.1", kNoLane},
  };
  rewrite_driver()->AddFilters();
  for (const auto& c : kCases) {
    SCOPED_TRACE(StrCat(c.url, " ", c.headers));
    ClearRewriteDriver();
    RequestHeaders headers;
    headers.Add(HttpAttributes::kUserAgent,
                UserAgentMatcherTestBase::kChromeUserAgent);
    StringPieceVector lines;
    SplitStringPieceToVector(c.headers, "|", &lines, true);
    for (StringPiece line : lines) {
      const size_t colon = line.find(':');
      headers.Replace(line.substr(0, colon), line.substr(colon + 2));
    }
    rewrite_driver()->SetRequestHeaders(headers);
    ASSERT_TRUE(rewrite_driver()->StartParse(c.url));
    EXPECT_EQ(c.lane, GetBeaconLane(*rewrite_driver()));
    rewrite_driver()->FinishParse();
  }
}

// The set of candidates decides whether reports are current, not the order in
// which keys were found.
TEST_F(CriticalFinderSupportUtilTest, ReportsAreCurrentForTheSameCandidates) {
  StringSet a, b;
  a.insert("a");
  b.insert("b");
  UpdateCandidateKeys(a, reports_, &requests_);
  ReceiveReport();
  EXPECT_EQ(1, CurrentReportCount(requests_, reports_));
  UpdateCandidateKeys(b, reports_, &requests_);
  EXPECT_EQ(0, CurrentReportCount(requests_, reports_));
  ReceiveReport();
  EXPECT_EQ(1, CurrentReportCount(requests_, reports_));

  // The requests are lost, and the same keys are found in another order.
  requests_.Clear();
  EXPECT_EQ(0, CurrentReportCount(requests_, reports_));
  UpdateCandidateKeys(b, reports_, &requests_);
  EXPECT_EQ(0, CurrentReportCount(requests_, reports_));
  UpdateCandidateKeys(a, reports_, &requests_);
  EXPECT_EQ(1, CurrentReportCount(requests_, reports_));

  // Keys that give the same text when put together are different sets.
  BeaconRequests split, joined;
  StringSet ab;
  ab.insert("a1:b");
  UpdateCandidateKeys(ab, reports_, &joined);
  UpdateCandidateKeys(a, reports_, &split);
  UpdateCandidateKeys(b, reports_, &split);
  EXPECT_NE(joined.candidate_fingerprint(), split.candidate_fingerprint());
}

// A page with a key that differs on every view keeps a bounded number of
// the keys it had before.
TEST_F(CriticalFinderSupportUtilTest, UpdateCandidateKeysForgetsStaleKeys) {
  for (int i = 0; i < 10 * kMaxStaleCandidateKeys; ++i) {
    StringSet keys;
    keys.insert("fixed");
    keys.insert(StrCat("changing", IntegerToString(i)));
    EXPECT_TRUE(UpdateCandidateKeys(keys, reports_, &requests_));
    EXPECT_GE(kMaxStaleCandidateKeys + 2, requests_.candidate_size());
    // The keys on the page are still registered candidates.
    EXPECT_FALSE(UpdateCandidateKeys(keys, reports_, &requests_));
  }
}

// A page that alternates between a few variants settles on the union of their
// keys instead of looking changed on every view.
TEST_F(CriticalFinderSupportUtilTest, UpdateCandidateKeysKeepsAFewStaleKeys) {
  StringSet variant_a, variant_b;
  variant_a.insert("a");
  variant_b.insert("b");
  EXPECT_TRUE(UpdateCandidateKeys(variant_a, reports_, &requests_));
  EXPECT_TRUE(UpdateCandidateKeys(variant_b, reports_, &requests_));
  EXPECT_FALSE(UpdateCandidateKeys(variant_a, reports_, &requests_));
  EXPECT_FALSE(UpdateCandidateKeys(variant_b, reports_, &requests_));
}

// The same holds for variants with more keys than kMaxStaleCandidateKeys.
TEST_F(CriticalFinderSupportUtilTest, UpdateCandidateKeysLargeVariantsSettle) {
  StringSet variant_a, variant_b;
  for (int i = 0; i < kMaxStaleCandidateKeys + 50; ++i) {
    variant_a.insert(StrCat("a", IntegerToString(i)));
    variant_b.insert(StrCat("b", IntegerToString(i)));
  }
  EXPECT_TRUE(UpdateCandidateKeys(variant_a, reports_, &requests_));
  EXPECT_TRUE(UpdateCandidateKeys(variant_b, reports_, &requests_));
  EXPECT_FALSE(UpdateCandidateKeys(variant_a, reports_, &requests_));
  EXPECT_FALSE(UpdateCandidateKeys(variant_b, reports_, &requests_));
}

// Support is only ever removed by decay, also for a key that left the page.
TEST_F(CriticalFinderSupportUtilTest, UpdateCandidateKeysKeepsSupportedKeys) {
  StringSet supported;
  supported.insert("supported");
  EXPECT_TRUE(UpdateCandidateKeys(supported, reports_, &requests_));
  UpdateCriticalKeys(&supported, supported, 10, &reports_);
  for (int i = 0; i < 2 * kMaxStaleCandidateKeys; ++i) {
    StringSet keys;
    keys.insert(StrCat("changing", IntegerToString(i)));
    EXPECT_TRUE(UpdateCandidateKeys(keys, reports_, &requests_));
  }
  StringSet critical_keys;
  GetCriticalKeysFromProto(0 /* support_percentage */, reports_,
                           &critical_keys);
  EXPECT_EQ(supported, critical_keys);
  EXPECT_EQ(1, CandidateKeys(requests_).count("supported"));
}

// A page keeps a bounded number of pending nonces however often it is
// instrumented; the newest nonce handed out stays valid.
TEST_F(CriticalFinderSupportUtilTest, PendingNonceListIsBounded) {
  StringSet keys;
  keys.insert("a");
  UpdateCandidateKeys(keys, reports_, &requests_);
  GoogleString first_nonce;
  GoogleString last_nonce;
  for (int i = 0; i < kMaxPendingNonces + 50; ++i) {
    factory()->mock_timer()->AdvanceMs(10);
    AskNextBrowser(&requests_);
    BeaconMetadata result = Ask();
    ASSERT_EQ(kBeaconWithNonce, result.status);
    if (i == 0) {
      first_nonce = result.nonce;
    }
    last_nonce = result.nonce;
    EXPECT_GE(kMaxPendingNonces, requests_.pending_nonce_size());
  }
  const int64 now_ms = timer()->NowMs();
  EXPECT_TRUE(AcceptNonce(now_ms, last_nonce, requests_, &reports_));
  // The oldest nonces made room for the newer ones.
  EXPECT_FALSE(AcceptNonce(now_ms, first_nonce, requests_, &reports_));
}

}  // namespace

TEST_F(CriticalFinderSupportUtilTest, AcceptNonceExactMatchOnly) {
  const int64 now_ms = 1000;
  BeaconRequests::PendingNonce* entry = requests_.add_pending_nonce();
  entry->set_timestamp_ms(now_ms);
  entry->set_nonce("nonce-abc");

  // A near-miss nonce (differing content, prefix, or longer) is refused and
  // uses nothing up.
  EXPECT_FALSE(AcceptNonce(now_ms, "nonce-abd", requests_, &reports_));
  EXPECT_FALSE(AcceptNonce(now_ms, "nonce-ab", requests_, &reports_));
  EXPECT_FALSE(AcceptNonce(now_ms, "nonce-abcd", requests_, &reports_));
  EXPECT_EQ(0, reports_.used_nonce_size());

  // The exact nonce is accepted, once.
  EXPECT_TRUE(AcceptNonce(now_ms, "nonce-abc", requests_, &reports_));
  EXPECT_EQ(1, reports_.used_nonce_size());
  EXPECT_FALSE(AcceptNonce(now_ms, "nonce-abc", requests_, &reports_));
}

// Used nonces are remembered for as long as their age allows them, so the
// list does not grow.
TEST_F(CriticalFinderSupportUtilTest, UsedNoncesAreForgottenWhenTimedOut) {
  const int64 now_ms = 1000;
  BeaconRequests::PendingNonce* entry = requests_.add_pending_nonce();
  entry->set_timestamp_ms(now_ms);
  entry->set_nonce("first");
  entry = requests_.add_pending_nonce();
  entry->set_timestamp_ms(now_ms + 1);
  entry->set_nonce("second");
  EXPECT_TRUE(AcceptNonce(now_ms, "first", requests_, &reports_));
  const int64 later_ms = now_ms + 1 + kBeaconTimeoutIntervalMs;
  EXPECT_FALSE(AcceptNonce(later_ms, "first", requests_, &reports_));
  EXPECT_TRUE(AcceptNonce(later_ms, "second", requests_, &reports_));
  EXPECT_EQ(1, reports_.used_nonce_size());
  EXPECT_FALSE(AcceptNonce(later_ms, "first", requests_, &reports_));
  EXPECT_FALSE(AcceptNonce(later_ms + 1, "second", requests_, &reports_));
}

TEST_F(CriticalFinderSupportUtilTest, AcceptNonceRefusesLongerThanIssued) {
  // A beacon nonce longer than the ones the server hands out is refused before
  // it is compared with any pending entry, so the sender does not choose how
  // much work each comparison does. The server never stores an entry of that
  // length; one is planted here so that the refusal is observable.
  const GoogleString issued = Ask().nonce;
  const GoogleString longer = StrCat(issued, "A");
  const int64 now_ms = timer()->NowMs();
  BeaconRequests::PendingNonce* planted = requests_.add_pending_nonce();
  planted->set_timestamp_ms(now_ms);
  planted->set_nonce(longer);

  EXPECT_FALSE(AcceptNonce(now_ms, longer, requests_, &reports_));
  // The nonce that was issued still works.
  EXPECT_TRUE(AcceptNonce(now_ms, issued, requests_, &reports_));
}

}  // namespace net_instaweb

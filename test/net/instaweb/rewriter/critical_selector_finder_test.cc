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

#include "net/instaweb/rewriter/public/critical_selector_finder.h"

#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/property_cache_util.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/mock_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/http/user_agent_matcher_test_base.h"

namespace net_instaweb {

namespace {

const char kRequestUrl[] = "http://www.example.com";

class CriticalSelectorFinderTest : public RewriteTestBase {
 protected:
  CriticalSelectorFinderTest() {}

  void SetUp() override {
    RewriteTestBase::SetUp();
    SetupBeaconCohorts(page_property_cache());
    finder_ = CreateFinder(server_context()->css_beacon_cohorts());
    server_context()->set_critical_selector_finder(finder_);
    candidates_.insert("#bar");
    candidates_.insert(".a");
    candidates_.insert(".b");
    candidates_.insert("#c");
    candidates_.insert(".foo");
    ResetDriver();
  }

  virtual CriticalSelectorFinder* CreateFinder(const BeaconCohorts& cohorts) {
    return new BeaconCriticalSelectorFinder(
        cohorts, factory()->nonce_generator(), statistics());
  }

  void ResetDriver() {
    ClearRewriteDriver();
    MockPropertyPage* page = NewMockPage(kRequestUrl);
    rewrite_driver()->set_property_page(page);
    PropertyCache* pcache = server_context_->page_property_cache();
    pcache->Read(page);
  }

  void WriteToPropertyCache() {
    rewrite_driver()->property_page()->WriteCohort(
        server_context()->css_beacon_cohorts().reports);
  }

  void WriteBackAndResetDriver() {
    WriteToPropertyCache();
    StartBrowserView();
  }

  // Clears the driver and has it handle a page view by a browser.
  void StartBrowserView() {
    ResetDriver();
    SetCurrentUserAgent(UserAgentMatcherTestBase::kChromeUserAgent);
    AddRequestAttribute("Sec-Fetch-Dest", "document");
    SetDriverRequestHeaders();
  }

  int TimedValue(StringPiece name) {
    return statistics()->GetTimedVariable(name)->Get(TimedVariable::START);
  }

  void CheckCriticalSelectorFinderStats(int hits, int expiries, int not_found) {
    EXPECT_EQ(hits,
              TimedValue(CriticalSelectorFinder::kCriticalSelectorsValidCount));
    EXPECT_EQ(
        expiries,
        TimedValue(CriticalSelectorFinder::kCriticalSelectorsExpiredCount));
    EXPECT_EQ(
        not_found,
        TimedValue(CriticalSelectorFinder::kCriticalSelectorsNotFoundCount));
  }

  GoogleString CriticalSelectorsString() {
    WriteBackAndResetDriver();
    const StringSet& critical_selectors =
        finder_->GetCriticalSelectors(rewrite_driver());
    return JoinCollection(critical_selectors, ",");
  }

  // Write a raw critical selector set to pcache, used to test legacy
  // compatibility since new code won't create legacy protos.
  void WriteCriticalSelectorSetToPropertyCache(
      const CriticalKeys& selector_set) {
    PropertyCacheUpdateResult result = UpdateInPropertyCache(
        selector_set, server_context()->css_beacon_cohorts().reports,
        CriticalSelectorFinder::kCriticalSelectorsPropertyName, true,
        rewrite_driver()->property_page());
    ASSERT_EQ(kPropertyCacheUpdateOk, result);
  }

  void WriteCriticalSelectorsToPropertyCache(const StringSet& selectors) {
    finder_->WriteCriticalSelectorsToPropertyCache(
        selectors, last_beacon_metadata_.nonce, rewrite_driver());
  }

  virtual BeaconStatus ExpectedBeaconStatus() { return kBeaconWithNonce; }

  // Simulate beacon insertion, with candidates_.
  void Beacon() {
    WriteBackAndResetDriver();
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs);
    VerifyBeaconStatus(ExpectedBeaconStatus());
  }

  // Verify that no beacon injection occurs.
  void VerifyNoBeaconing() { VerifyBeaconStatus(kDoNotBeacon); }

  // Verify that beacon injection occurs.
  void VerifyBeaconing() { VerifyBeaconStatus(kBeaconWithNonce); }

  // Helper method used for verifying beacon injection status.
  void VerifyBeaconStatus(BeaconStatus status) {
    last_beacon_metadata_ =
        finder_->PrepareForBeaconInsertion(candidates_, rewrite_driver());
    EXPECT_EQ(status, last_beacon_metadata_.status);
    if (status == kBeaconWithNonce) {
      EXPECT_STREQ(ExpectedNonce(), last_beacon_metadata_.nonce);
    } else {
      EXPECT_TRUE(last_beacon_metadata_.nonce.empty());
    }
  }

  CriticalKeys* RawCriticalSelectorSet(int expected_size) {
    WriteBackAndResetDriver();
    finder_->GetCriticalSelectors(rewrite_driver());
    CriticalKeys* selectors =
        &rewrite_driver()->critical_selector_info()->proto;
    if (selectors != nullptr) {
      EXPECT_EQ(expected_size, selectors->key_evidence_size());
    } else {
      EXPECT_EQ(expected_size, 0);
    }
    return selectors;
  }

  void CheckFooBarBeaconSupport(int support) {
    CheckFooBarBeaconSupport(support, support);
  }

  void CheckFooBarBeaconSupport(int foo_support, int bar_support) {
    // Check for .foo and #bar support, with no support for other beaconed
    // candidates.
    CriticalKeys* read_selectors = RawCriticalSelectorSet(2);
    ASSERT_TRUE(read_selectors != nullptr);
    EXPECT_EQ("#bar", read_selectors->key_evidence(0).key());
    EXPECT_EQ(bar_support, read_selectors->key_evidence(0).support());
    EXPECT_EQ(".foo", read_selectors->key_evidence(1).key());
    EXPECT_EQ(foo_support, read_selectors->key_evidence(1).support());
  }

  CriticalSelectorFinder* finder_;
  StringSet candidates_;
  BeaconMetadata last_beacon_metadata_;
};

TEST_F(CriticalSelectorFinderTest, StoreRestore) {
  // Before beacon insertion, nothing in pcache.
  CheckCriticalSelectorFinderStats(0, 0, 0);
  CriticalSelectorInfo* read_selectors =
      rewrite_driver()->critical_selector_info();
  EXPECT_TRUE(read_selectors == nullptr);
  StringSet critical_selectors =
      finder_->GetCriticalSelectors(rewrite_driver());
  read_selectors = rewrite_driver()->critical_selector_info();
  EXPECT_TRUE(read_selectors != nullptr);
  EXPECT_TRUE(critical_selectors.empty());
  CheckCriticalSelectorFinderStats(0, 0, 1);

  Beacon();
  CheckCriticalSelectorFinderStats(0, 0, 2);
  StringSet selectors;
  selectors.insert(".foo");
  selectors.insert("#bar");
  WriteCriticalSelectorsToPropertyCache(selectors);
  CheckFooBarBeaconSupport(finder_->SupportInterval());
  CheckCriticalSelectorFinderStats(1, 0, 2);

  // Now test expiration.
  WriteBackAndResetDriver();
  AdvanceTimeMs(2 * options()->finder_properties_cache_expiration_time_ms());
  read_selectors = rewrite_driver()->critical_selector_info();
  EXPECT_TRUE(read_selectors == nullptr);
  critical_selectors = finder_->GetCriticalSelectors(rewrite_driver());
  CheckCriticalSelectorFinderStats(1, 1, 2);
}

// Verify that writing multiple beacon results are stored and aggregated. The
// critical selector set should contain all selectors seen in the last
// SupportInterval() beacon responses.  After SupportInterval() responses,
// beacon results only seen once should no longer be considered critical.
TEST_F(CriticalSelectorFinderTest, StoreMultiple) {
  Beacon();
  StringSet selectors;
  selectors.insert(".a");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".a", CriticalSelectorsString());

  selectors.clear();
  selectors.insert(".b");
  for (int i = 0; i < finder_->SupportInterval() - 1; ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(selectors);
    EXPECT_STREQ(".a,.b", CriticalSelectorsString());
    // We are sending enough beacons with the same selector set here that we
    // will enter low frequency beaconing mode, so advance time more to ensure
    // rebeaconing actually occurs.
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs *
        kLowFreqBeaconMult);
  }

  // We send one more beacon response, which should kick .a out of the critical
  // selector set.
  Beacon();
  selectors.clear();
  selectors.insert("#c");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ("#c,.b", CriticalSelectorsString());
}

// Make sure beacon results can arrive out of order (so long as the nonce
// doesn't time out).
TEST_F(CriticalSelectorFinderTest, OutOfOrder) {
  // Make sure that the rebeaconing time is less than the time a nonce is valid,
  // so that we can test having multiple outstanding nonces.
  options()->set_beacon_reinstrument_time_sec(kBeaconTimeoutIntervalMs /
                                              Timer::kSecondMs / 2);
  Beacon();
  GoogleString initial_nonce(last_beacon_metadata_.nonce);
  // A second beacon occurs and the result comes back first.
  Beacon();
  StringSet selectors;
  selectors.insert(".a");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".a", CriticalSelectorsString());
  // Now the first beacon result comes back out of order.  It should still work.
  selectors.clear();
  selectors.insert(".b");
  finder_->WriteCriticalSelectorsToPropertyCache(selectors, initial_nonce,
                                                 rewrite_driver());
  EXPECT_STREQ(".a,.b", CriticalSelectorsString());
  // A duplicate beacon nonce will be dropped.
  selectors.clear();
  selectors.insert("#c");
  finder_->WriteCriticalSelectorsToPropertyCache(selectors, initial_nonce,
                                                 rewrite_driver());
  EXPECT_STREQ(".a,.b", CriticalSelectorsString());
  // As will an entirely bogus nonce (here we use non-base64 characters).
  const char kBogusNonce[] = "*&*";
  finder_->WriteCriticalSelectorsToPropertyCache(selectors, kBogusNonce,
                                                 rewrite_driver());
  EXPECT_STREQ(".a,.b", CriticalSelectorsString());
}

TEST_F(CriticalSelectorFinderTest, NonceTimeout) {
  // Make sure that beacons time out after kBeaconTimeoutIntervalMs.
  Beacon();
  GoogleString initial_nonce(last_beacon_metadata_.nonce);
  // beacon_reinstrument_time_sec() passes (in mock time) before the next call
  // completes:
  Beacon();
  factory()->mock_timer()->AdvanceMs(kBeaconTimeoutIntervalMs);
  StringSet selectors;
  selectors.insert(".a");
  // This beacon arrives right at its deadline, and is OK.
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".a", CriticalSelectorsString());
  // The first beacon arrives after its deadline, and is dropped.
  selectors.clear();
  selectors.insert(".b");
  finder_->WriteCriticalSelectorsToPropertyCache(selectors, initial_nonce,
                                                 rewrite_driver());
  EXPECT_STREQ(".a", CriticalSelectorsString());
}

// When a page gains a selector (its stylesheet was changed), a report that
// was requested before the change says nothing about the new selector. It
// must not count, and the page has no current data until a browser that was
// asked about the new set reports.
TEST_F(CriticalSelectorFinderTest,
       AReportFromBeforeTheSelectorsChangedIsIgnored) {
  Beacon();
  GoogleString nonce_before(last_beacon_metadata_.nonce);

  candidates_.insert(".new");
  Beacon();
  GoogleString nonce_after(last_beacon_metadata_.nonce);
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));

  StringSet selectors;
  selectors.insert(".foo");
  finder_->WriteCriticalSelectorsToPropertyCache(selectors, nonce_before,
                                                 rewrite_driver());
  EXPECT_STREQ("", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));

  finder_->WriteCriticalSelectorsToPropertyCache(selectors, nonce_after,
                                                 rewrite_driver());
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

TEST_F(CriticalSelectorFinderTest, EverySelectorBrowsersWereAskedAboutIsKnown) {
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_STREQ("#bar,#c,.a,.b,.foo",
               JoinCollection(finder_->GetKnownSelectors(rewrite_driver()),
                              ","));
  EXPECT_TRUE(finder_->TracksCandidateSelectors());
}

// Reports stored by earlier releases were collected with a different rule
// for what counts as critical. They are kept under another name and are not
// read.
TEST_F(CriticalSelectorFinderTest, DataCollectedUnderTheOldPropertyNameIsNotRead) {
  CriticalKeys old_data;
  CriticalKeys::KeyEvidence* evidence = old_data.add_key_evidence();
  evidence->set_key(".foo");
  evidence->set_support(10);
  old_data.set_valid_beacons_received(3);
  ASSERT_EQ(kPropertyCacheUpdateOk,
            UpdateInPropertyCache(
                old_data, server_context()->css_beacon_cohorts().reports,
                "critical_selectors", true, rewrite_driver()->property_page()));
  EXPECT_STREQ("", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// A report that was cut short at the beacon's size limit names only part of
// the matching selectors. Counting it would make the rest look unmatched.
// It uses up its nonce, changes no support, and the page has no current
// data until a complete report arrives.
TEST_F(CriticalSelectorFinderTest, ATruncatedReportIsNotCurrent) {
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));

  Beacon();
  GoogleString truncated_nonce(last_beacon_metadata_.nonce);
  StringSet partial;
  partial.insert(".a");
  BeaconCriticalSelectorFinder::WriteCriticalSelectorsToPropertyCacheFromBeacon(
      partial, truncated_nonce, true /* truncated */,
      server_context()->page_property_cache(),
      server_context()->css_beacon_cohorts(), rewrite_driver()->property_page(),
      factory()->mock_timer());
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));

  // The nonce is spent: the same report sent again as complete is refused.
  finder_->WriteCriticalSelectorsToPropertyCache(partial, truncated_nonce,
                                                 rewrite_driver());
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));

  // A complete report makes the data current again. The one that was cut short
  // counts as a request that was not answered, so the next takes longer.
  factory()->mock_timer()->AdvanceMs(options()->beacon_reinstrument_time_sec() *
                                     Timer::kSecondMs);
  Beacon();
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// A selector that no report has named for a while loses its support. It
// stays registered: the next page view must not take it for a new selector,
// which would leave the page without current data.
TEST_F(CriticalSelectorFinderTest,
       ASelectorThatStopsMatchingStaysKnownAndThePageStaysCurrent) {
  Beacon();
  StringSet selectors;
  selectors.insert(".a");
  WriteCriticalSelectorsToPropertyCache(selectors);

  selectors.clear();
  selectors.insert(".b");
  for (int i = 0; i < finder_->SupportInterval(); ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(selectors);
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs *
        kLowFreqBeaconMult);
  }
  EXPECT_STREQ(".b", CriticalSelectorsString());
  EXPECT_STREQ("#bar,#c,.a,.b,.foo",
               JoinCollection(finder_->GetKnownSelectors(rewrite_driver()),
                              ","));

  Beacon();
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// Once reports agree, a page is asked again after twelve intervals, so a
// page whose markup started using an existing rule is not served for long
// without that rule in its inline CSS.
TEST_F(CriticalSelectorFinderTest,
       APageInSteadyStateIsAskedAgainAfterTwelveIntervals) {
  StringSet selectors;
  selectors.insert(".foo");
  for (int i = 0; i < kHighFreqBeaconCount; ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(selectors);
  }

  const int64 interval_ms =
      options()->beacon_reinstrument_time_sec() * Timer::kSecondMs;
  WriteBackAndResetDriver();
  factory()->mock_timer()->AdvanceMs(interval_ms *
                                     (kCriticalSelectorLowFreqBeaconMult - 1));
  VerifyNoBeaconing();
  WriteBackAndResetDriver();
  factory()->mock_timer()->AdvanceMs(interval_ms);
  VerifyBeaconing();
}

// A report that names a selector which had no support is news about the
// page's markup: the very next view is asked again, without waiting out the
// long interval.
TEST_F(CriticalSelectorFinderTest,
       ANewlyMatchingSelectorPutsThePageBackOnTheShortInterval) {
  StringSet selectors;
  selectors.insert(".foo");
  for (int i = 0; i < kHighFreqBeaconCount; ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(selectors);
  }
  // Steady state: the next view would be asked much later.
  factory()->mock_timer()->AdvanceMs(options()->beacon_reinstrument_time_sec() *
                                     Timer::kSecondMs *
                                     kCriticalSelectorLowFreqBeaconMult);
  Beacon();

  selectors.insert(".a");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".a,.foo", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
  VerifyBeaconing();
}

// A page that alternates between two variants has current data once browsers
// reported on both, whichever variant a view shows.
TEST_F(CriticalSelectorFinderTest, AlternatingVariantsStayCurrent) {
  StringSet other;
  other.insert(".other");
  Beacon();
  candidates_.swap(other);
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  for (int i = 0; i < 4; ++i) {
    WriteBackAndResetDriver();
    factory()->mock_timer()->AdvanceMs(Timer::kMinuteMs);
    finder_->PrepareForBeaconInsertion(candidates_, rewrite_driver());
    EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
    candidates_.swap(other);
  }
}

// If what the reports said is lost, the page has no data, and it is asked
// again after the short interval.
TEST_F(CriticalSelectorFinderTest, LostReportsAreCollectedAgain) {
  StringSet selectors;
  selectors.insert(".foo");
  for (int i = 0; i < kHighFreqBeaconCount; ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(selectors);
  }
  WriteBackAndResetDriver();
  rewrite_driver()->property_page()->DeleteProperty(
      server_context()->css_beacon_cohorts().reports,
      CriticalSelectorFinder::kCriticalSelectorsPropertyName);
  WriteToPropertyCache();
  EXPECT_STREQ("", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));
  Beacon();
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// If what browsers were asked is lost, the next view registers the same
// selectors, and the reports count again.
TEST_F(CriticalSelectorFinderTest, LostRequestsAreMadeUpForByTheNextView) {
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  WriteBackAndResetDriver();
  rewrite_driver()->property_page()->DeleteProperty(
      server_context()->css_beacon_cohorts().requests,
      kBeaconRequestsPropertyName);
  rewrite_driver()->property_page()->WriteCohort(
      server_context()->css_beacon_cohorts().requests);
  StartBrowserView();
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));
  finder_->PrepareForBeaconInsertion(candidates_, rewrite_driver());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// A request counts as use: the data of a page that is asked regularly does not
// expire because reports are rare.
TEST_F(CriticalSelectorFinderTest, DataExpiresAfterTheLaterOfTheTwoWrites) {
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  WriteBackAndResetDriver();
  const int64 ttl_ms = options()->finder_properties_cache_expiration_time_ms();
  AdvanceTimeMs(ttl_ms * 3 / 4);
  VerifyBeaconing();
  WriteBackAndResetDriver();
  AdvanceTimeMs(ttl_ms * 3 / 4);
  EXPECT_STREQ(".foo", CriticalSelectorsString());
  AdvanceTimeMs(ttl_ms / 2);
  EXPECT_STREQ("", CriticalSelectorsString());
}

// After a quiet period longer than the lifetime of the data, the first view
// writes a new request. That must not bring the old reports back.
TEST_F(CriticalSelectorFinderTest, ExpiredReportsStayUnusedAfterTheNextView) {
  Beacon();
  StringSet selectors;
  selectors.insert(".foo");
  WriteCriticalSelectorsToPropertyCache(selectors);
  WriteBackAndResetDriver();
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));

  WriteBackAndResetDriver();
  AdvanceTimeMs(options()->finder_properties_cache_expiration_time_ms() * 3 /
                2);
  VerifyBeaconing();
  EXPECT_STREQ("", CriticalSelectorsString());
  EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));

  // Nor may the next report be added to them. One that is cut short leaves
  // the page without data, and its nonce is spent.
  const BeaconCohorts& cohorts = server_context()->css_beacon_cohorts();
  EXPECT_TRUE(BeaconCriticalSelectorFinder::
                  WriteCriticalSelectorsToPropertyCacheFromBeacon(
                      selectors, last_beacon_metadata_.nonce,
                      true /* truncated */, page_property_cache(), cohorts,
                      rewrite_driver()->property_page(), timer()));
  EXPECT_STREQ("", CriticalSelectorsString());
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ("", CriticalSelectorsString());

  AdvanceTimeMs(options()->beacon_reinstrument_time_sec() * Timer::kSecondMs);
  Beacon();
  selectors.clear();
  selectors.insert("#bar");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ("#bar", CriticalSelectorsString());
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// Views by a crawler or a monitor and views by visitors.
class SelectorLanesTest : public CriticalSelectorFinderTest {
 protected:
  // Returns the nonce if this view is asked.
  GoogleString View(bool browser) {
    ResetDriver();
    RequestHeaders headers;
    headers.Add(HttpAttributes::kUserAgent,
                UserAgentMatcherTestBase::kChromeUserAgent);
    if (browser) {
      headers.Add("Sec-Fetch-Dest", "document");
    }
    rewrite_driver()->SetRequestHeaders(headers);
    return finder_->PrepareForBeaconInsertion(candidates_, rewrite_driver())
        .nonce;
  }

  // Whether a report by a browser that got nonce is accepted.
  bool Report(const GoogleString& nonce, bool truncated = false) {
    StringSet selectors;
    selectors.insert(".foo");
    const BeaconCohorts& cohorts = server_context()->css_beacon_cohorts();
    std::unique_ptr<MockPropertyPage> page(NewMockPage(kRequestUrl));
    page_property_cache()->Read(page.get());
    if (!BeaconCriticalSelectorFinder::
            WriteCriticalSelectorsToPropertyCacheFromBeacon(
                selectors, nonce, truncated, page_property_cache(), cohorts,
                page.get(), timer())) {
      return false;
    }
    page->WriteCohort(cohorts.reports);
    return true;
  }
};

TEST_F(SelectorLanesTest, OtherClientsDoNotUseUpTheChancesOfVisitors) {
  for (int i = 0; i < 100; ++i) {
    View(false);
    factory()->mock_timer()->AdvanceMs(10 * Timer::kSecondMs);
  }
  EXPECT_STREQ("", View(false));
  const GoogleString nonce = View(true);
  EXPECT_FALSE(nonce.empty());
  EXPECT_TRUE(Report(nonce));
  View(true);
  EXPECT_TRUE(finder_->HasCurrentBeaconData(rewrite_driver()));
}

// A report that is cut short makes the interval longer once, not a second time
// when the request it answered times out.
TEST_F(SelectorLanesTest, ACutShortReportIsNotAlsoUnanswered) {
  const GoogleString first = View(true);
  factory()->mock_timer()->AdvanceMs(options()->beacon_reinstrument_time_sec() *
                                     Timer::kSecondMs);
  const GoogleString second = View(true);
  ASSERT_FALSE(second.empty());
  factory()->mock_timer()->AdvanceMs(Timer::kSecondMs);
  EXPECT_TRUE(Report(first, true /* truncated */));
  // The first request has timed out by now, the second one has not.
  factory()->mock_timer()->AdvanceMs(kBeaconTimeoutIntervalMs -
                                     2 * Timer::kSecondMs);
  EXPECT_TRUE(Report(second, true /* truncated */));
  factory()->mock_timer()->AdvanceMs(1);
  ResetDriver();
  finder_->GetCriticalSelectors(rewrite_driver());
  const CriticalSelectorInfo& info =
      *rewrite_driver()->critical_selector_info();
  EXPECT_EQ(2, info.proto.cut_short_beacons());
  EXPECT_EQ(0, info.requests.pending_nonce_size());
  EXPECT_EQ(0, info.requests.browser_lane().unanswered());
}

// A report puts both lanes back on the short interval.
TEST_F(SelectorLanesTest, AReportEndsTheBackOff) {
  for (int i = 0; i < 200; ++i) {
    View(false);
    View(true);
    factory()->mock_timer()->AdvanceMs(Timer::kSecondMs);
  }
  EXPECT_STREQ("", View(false));
  GoogleString nonce;
  while (nonce.empty()) {
    factory()->mock_timer()->AdvanceMs(Timer::kSecondMs);
    nonce = View(true);
  }
  ASSERT_TRUE(Report(nonce));
  for (bool browser : {true, false}) {
    View(browser);
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs);
    EXPECT_FALSE(View(browser).empty());
  }
}

// New selectors are asked about at once when a visitor sees them. A client that
// fetches many variants of the page has to wait, and causes no writes.
TEST_F(SelectorLanesTest, OnlyVisitorsAreAskedAtOnceAboutNewSelectors) {
  EXPECT_FALSE(View(false).empty());
  const int inserts = lru_cache()->num_inserts();
  for (int i = 0; i < 20; ++i) {
    candidates_.insert(StrCat(".variant", IntegerToString(i)));
    EXPECT_STREQ("", View(false));
    EXPECT_FALSE(finder_->HasCurrentBeaconData(rewrite_driver()));
  }
  EXPECT_EQ(inserts, lru_cache()->num_inserts());
  EXPECT_FALSE(View(true).empty());
  candidates_.insert(".new");
  EXPECT_FALSE(View(true).empty());
}

// Nobody ever reports, for example because something blocks the reports. An
// hour with a view per second in each lane asks and writes a bounded number of
// times: until the first requests time out one per interval, and after that
// one per minute for visitors and one per 500 seconds for others.
TEST_F(SelectorLanesTest, WritesInAnHourWithoutReports) {
  int asked[2] = {0, 0};
  const int inserts = lru_cache()->num_inserts();
  for (int second = 0; second < 3600; ++second) {
    for (bool browser : {false, true}) {
      asked[browser] += !View(browser).empty();
    }
    factory()->mock_timer()->AdvanceMs(Timer::kSecondMs);
  }
  RecordProperty("asked_browser_lane", asked[1]);
  RecordProperty("asked_other_lane", asked[0]);
  EXPECT_GE(12 + 1 + 60, asked[1]);
  EXPECT_GE(12 + 8 + 8, asked[0]);
  EXPECT_LE(55, asked[1]);
  EXPECT_LE(7, asked[0]);
  EXPECT_EQ(asked[0] + asked[1], lru_cache()->num_inserts() - inserts);
}

// Nine out of ten clients that look like browsers never report. The page
// still gets its first report within a reasonable time.
TEST_F(SelectorLanesTest, FirstReportWhenMostBrowsersAreSilent) {
  const int kRuns = 200;
  int64 total_ms = 0;
  int64 longest_ms = 0;
  uint32 random = 1;
  for (int run = 0; run < kRuns; ++run) {
    lru_cache()->Clear();
    const int64 start_ms = timer()->NowMs();
    for (;;) {
      const GoogleString nonce = View(true);
      random = random * 1103515245 + 12345;
      if (!nonce.empty() && (random >> 16) % 10 == 0) {
        ASSERT_TRUE(Report(nonce));
        break;
      }
      factory()->mock_timer()->AdvanceMs(2 * Timer::kSecondMs);
    }
    const int64 waited_ms = timer()->NowMs() - start_ms;
    total_ms += waited_ms;
    longest_ms = std::max(longest_ms, waited_ms);
  }
  const int64 mean_ms = total_ms / kRuns;
  LOG(INFO) << "First report after " << mean_ms / 1000 << " s on average, "
            << longest_ms / 1000 << " s at most";
  EXPECT_GT(10 * Timer::kMinuteMs, mean_ms);
  // The data of a page lives this long.
  EXPECT_GT(options()->finder_properties_cache_expiration_time_ms(),
            longest_ms);
}

// Make sure that inserting a non-candidate critical selector has no effect.
TEST_F(CriticalSelectorFinderTest, StoreNonCandidate) {
  Beacon();
  StringSet selectors;
  selectors.insert(".a");
  selectors.insert(".noncandidate");
  selectors.insert("#noncandidate");
  WriteCriticalSelectorsToPropertyCache(selectors);
  EXPECT_STREQ(".a", CriticalSelectorsString());
}

// Make sure we aggregate duplicate beacon results.
TEST_F(CriticalSelectorFinderTest, DuplicateEntries) {
  Beacon();
  StringSet beacon_result;
  beacon_result.insert("#bar");
  beacon_result.insert(".foo");
  beacon_result.insert(".a");
  WriteCriticalSelectorsToPropertyCache(beacon_result);
  Beacon();
  beacon_result.clear();
  beacon_result.insert("#bar");
  beacon_result.insert(".foo");
  beacon_result.insert(".b");
  WriteCriticalSelectorsToPropertyCache(beacon_result);

  // Now cross-check the critical selector set.
  CriticalKeys* read_selectors = RawCriticalSelectorSet(4);
  ASSERT_TRUE(read_selectors != nullptr);
  EXPECT_EQ("#bar", read_selectors->key_evidence(0).key());
  EXPECT_EQ(".a", read_selectors->key_evidence(1).key());
  EXPECT_EQ(".b", read_selectors->key_evidence(2).key());
  EXPECT_EQ(".foo", read_selectors->key_evidence(3).key());
  EXPECT_EQ(2 * finder_->SupportInterval() - 1,
            read_selectors->key_evidence(0).support());
  EXPECT_EQ(finder_->SupportInterval() - 1,
            read_selectors->key_evidence(1).support());
  EXPECT_EQ(finder_->SupportInterval(),
            read_selectors->key_evidence(2).support());
  EXPECT_EQ(2 * finder_->SupportInterval() - 1,
            read_selectors->key_evidence(3).support());
}

// Make sure overflow of evidence can't happen, otherwise an attacker can
// convince us CSS is so critical it's not critical at all.
TEST_F(CriticalSelectorFinderTest, EvidenceOverflow) {
  // Set up pcache entry to be ready to overflow.
  CriticalKeys selectors;
  CriticalKeys::KeyEvidence* evidence = selectors.add_key_evidence();
  evidence->set_key(".a");
  evidence->set_support(kint32max);
  WriteCriticalSelectorSetToPropertyCache(selectors);
  // Now create a new critical selector set and add it repeatedly.
  StringSet new_selectors;
  new_selectors.insert(".a");
  for (int i = 0; i < finder_->SupportInterval(); ++i) {
    Beacon();
    WriteCriticalSelectorsToPropertyCache(new_selectors);
    EXPECT_STREQ(".a", CriticalSelectorsString());
    // We are sending enough beacons with the same selector set here that we
    // will enter low frequency beaconing mode, so advance time more to ensure
    // rebeaconing actually occurs.
    factory()->mock_timer()->AdvanceMs(
        options()->beacon_reinstrument_time_sec() * Timer::kSecondMs *
        kLowFreqBeaconMult);
  }
}

// Make sure we don't beacon if we have an empty set of candidate selectors.
TEST_F(CriticalSelectorFinderTest, NoCandidatesNoBeacon) {
  WriteBackAndResetDriver();
  StringSet empty;
  BeaconMetadata last_beacon_metadata =
      finder_->PrepareForBeaconInsertion(empty, rewrite_driver());
  EXPECT_EQ(kDoNotBeacon, last_beacon_metadata.status);
}

TEST_F(CriticalSelectorFinderTest, DontRebeaconBeforeTimeout) {
  Beacon();
  // Now simulate a beacon insertion attempt without timing out.
  WriteBackAndResetDriver();
  factory()->mock_timer()->AdvanceMs(options()->beacon_reinstrument_time_sec() *
                                     Timer::kSecondMs / 2);
  BeaconMetadata last_beacon_metadata =
      finder_->PrepareForBeaconInsertion(candidates_, rewrite_driver());
  EXPECT_EQ(kDoNotBeacon, last_beacon_metadata.status);
  // But we'll re-beacon if some more time passes.
  Beacon();  // beacon_reinstrument_time_sec() passes in Beacon() call.
}

TEST_F(CriticalSelectorFinderTest, RebeaconBeforeTimeoutWithHeader) {
  Beacon();

  // Write a dummy value to the property cache.
  WriteToPropertyCache();

  // If downstream caching is disabled, any beaconing key configuration and/or
  // presence of PS-ShouldBeacon header should be ignored. In such situations,
  // unless the reinstrumentation time interval is exceeded, beacon injection
  // should not happen.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "", kConfiguredBeaconingKey);
  SetShouldBeaconHeader(kConfiguredBeaconingKey);
  VerifyNoBeaconing();
  // Advance the timer past the beacon interval.
  factory()->mock_timer()->AdvanceMs(
      options()->beacon_reinstrument_time_sec() * Timer::kSecondMs + 1);
  // When the reinstrumentation time interval is exceeded, beacon injection
  // should happen as usual.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "", kConfiguredBeaconingKey);
  SetShouldBeaconHeader(kConfiguredBeaconingKey);
  VerifyBeaconing();

  // Beacon injection should not happen when rebeaconing key is not configured.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", "");
  SetShouldBeaconHeader(kConfiguredBeaconingKey);
  VerifyNoBeaconing();

  // Beacon injection should not happen when the PS-ShouldBeacon header is
  // absent and both downstream caching and the associated rebeaconing key
  // are configured.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", kConfiguredBeaconingKey);
  SetDriverRequestHeaders();
  VerifyNoBeaconing();

  // Beacon injection should not happen when the PS-ShouldBeacon header is
  // incorrect.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", kConfiguredBeaconingKey);
  SetShouldBeaconHeader(kWrongBeaconingKey);
  VerifyNoBeaconing();

  // Beacon injection happens when the PS-ShouldBeacon header is present even
  // when the pcache value has not expired and the reinstrumentation time
  // interval has not been exceeded.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", kConfiguredBeaconingKey);
  SetShouldBeaconHeader(kConfiguredBeaconingKey);
  VerifyBeaconing();

  // Advance the timer past the beacon interval.
  factory()->mock_timer()->AdvanceMs(
      options()->beacon_reinstrument_time_sec() * Timer::kSecondMs + 1);
  // Beacon injection should happen after reinstrumentation time interval has
  // passed when downstream caching is enabled but rebeaconing key is not
  // configured.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", "");
  SetShouldBeaconHeader(kConfiguredBeaconingKey);
  VerifyBeaconing();

  // Advance the timer past the beacon interval.
  factory()->mock_timer()->AdvanceMs(
      options()->beacon_reinstrument_time_sec() * Timer::kSecondMs + 1);
  // Beacon injection should not happen when the PS-ShouldBeacon header is
  // incorrect even if the reinstrumentation time interval has been exceeded.
  ResetDriver();
  AddRequestAttribute("Sec-Fetch-Dest", "document");
  SetDownstreamCacheDirectives("", "localhost:80", kConfiguredBeaconingKey);
  SetShouldBeaconHeader(kWrongBeaconingKey);
  VerifyNoBeaconing();
}

// If ShouldReplacePriorResult returns true, then a beacon result
// replaces any previous results.
class UnverifiedCriticalSelectorFinder : public CriticalSelectorFinder {
 public:
  UnverifiedCriticalSelectorFinder(const BeaconCohorts& cohorts,
                                   Statistics* stats)
      : CriticalSelectorFinder(cohorts, nullptr, stats) {}
  ~UnverifiedCriticalSelectorFinder() override {}

  int SupportInterval() const override { return 10; }

 protected:
  bool ShouldReplacePriorResult() const override { return true; }

 private:
  UnverifiedCriticalSelectorFinder(const UnverifiedCriticalSelectorFinder&) = delete;
  UnverifiedCriticalSelectorFinder& operator=(const UnverifiedCriticalSelectorFinder&) = delete;
};

// Test that unverified results apply.
class UnverifiedSelectorsTest : public CriticalSelectorFinderTest {
 protected:
  BeaconStatus ExpectedBeaconStatus() override { return kBeaconNoNonce; }
  CriticalSelectorFinder* CreateFinder(const BeaconCohorts& cohorts) override {
    return new UnverifiedCriticalSelectorFinder(cohorts, statistics());
  }
};

TEST_F(UnverifiedSelectorsTest, NonCandidatesAreStored) {
  Beacon();
  StringSet selectors;
  selectors.insert(".a");
  selectors.insert(".noncandidate");
  selectors.insert("#noncandidate");
  finder_->WriteCriticalSelectorsToPropertyCache(
      selectors, StringPiece() /* no nonce */, rewrite_driver());
  EXPECT_STREQ("#noncandidate,.a,.noncandidate", CriticalSelectorsString());
}

// Each beacon replaces previous results.
TEST_F(UnverifiedSelectorsTest, MultipleResultsReplace) {
  Beacon();
  StringSet selectors;
  selectors.insert(".noncandidate");
  finder_->WriteCriticalSelectorsToPropertyCache(
      selectors, StringPiece() /* no nonce */, rewrite_driver());
  EXPECT_STREQ(".noncandidate", CriticalSelectorsString());

  selectors.clear();
  selectors.insert(".another");
  Beacon();
  finder_->WriteCriticalSelectorsToPropertyCache(
      selectors, StringPiece() /* no nonce */, rewrite_driver());
  EXPECT_STREQ(".another", CriticalSelectorsString());
}

}  // namespace

}  // namespace net_instaweb

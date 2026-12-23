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

#include <map>
#include <memory>

#include "base/logging.h"
#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/property_cache_util.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// "_v2": reports stored under the earlier name were collected with a
// different rule for what counts as critical, and are not read.
const char CriticalSelectorFinder::kCriticalSelectorsPropertyName[] =
    "critical_selectors_v2";

const char CriticalSelectorFinder::kCriticalSelectorsValidCount[] =
    "critical_selectors_valid_count";

const char CriticalSelectorFinder::kCriticalSelectorsExpiredCount[] =
    "critical_selectors_expired_count";

const char CriticalSelectorFinder::kCriticalSelectorsNotFoundCount[] =
    "critical_selectors_not_found_count";

CriticalSelectorFinder::CriticalSelectorFinder(const BeaconCohorts& cohorts,
                                               NonceGenerator* nonce_generator,
                                               Statistics* statistics)
    : cohorts_(cohorts), nonce_generator_(nonce_generator) {
  critical_selectors_valid_count_ =
      statistics->GetTimedVariable(kCriticalSelectorsValidCount);
  critical_selectors_expired_count_ =
      statistics->GetTimedVariable(kCriticalSelectorsExpiredCount);
  critical_selectors_not_found_count_ =
      statistics->GetTimedVariable(kCriticalSelectorsNotFoundCount);
}

CriticalSelectorFinder::~CriticalSelectorFinder() {}

void CriticalSelectorFinder::InitStats(Statistics* statistics) {
  statistics->AddTimedVariable(kCriticalSelectorsValidCount,
                               Statistics::kDefaultGroup);
  statistics->AddTimedVariable(kCriticalSelectorsExpiredCount,
                               Statistics::kDefaultGroup);
  statistics->AddTimedVariable(kCriticalSelectorsNotFoundCount,
                               Statistics::kDefaultGroup);
}

bool CriticalSelectorFinder::IsCriticalSelector(RewriteDriver* driver,
                                                const GoogleString& selector) {
  const StringSet& critical_selectors = GetCriticalSelectors(driver);
  return (critical_selectors.find(selector) != critical_selectors.end());
}

const StringSet& CriticalSelectorFinder::GetCriticalSelectors(
    RewriteDriver* driver) {
  UpdateCriticalSelectorInfoInDriver(driver);
  return driver->critical_selector_info()->critical_selectors;
}

const StringSet& CriticalSelectorFinder::GetKnownSelectors(
    RewriteDriver* driver) {
  UpdateCriticalSelectorInfoInDriver(driver);
  return driver->critical_selector_info()->known_selectors;
}

bool CriticalSelectorFinder::HasCurrentBeaconData(RewriteDriver* driver) {
  UpdateCriticalSelectorInfoInDriver(driver);
  const CriticalSelectorInfo& info = *driver->critical_selector_info();
  return CurrentReportCount(info.requests, info.proto) > 0;
}

bool CriticalSelectorFinder::AddReport(
    const StringSet& selector_set, StringPiece nonce, bool truncated,
    int support_interval, const PropertyCache* cache,
    const BeaconCohorts& cohorts, AbstractPropertyPage* page, Timer* timer) {
  PropertyCacheDecodeResult result;
  std::unique_ptr<BeaconRequests> requests(
      DecodeFromPropertyCache<BeaconRequests>(cache, page, cohorts.requests,
                                              kBeaconRequestsPropertyName, -1,
                                              &result));
  if (requests == nullptr) {
    return false;
  }
  std::unique_ptr<CriticalKeys> reports(DecodeFromPropertyCache<CriticalKeys>(
      cache, page, cohorts.reports, kCriticalSelectorsPropertyName, -1,
      &result));
  if (reports == nullptr) {
    reports = std::make_unique<CriticalKeys>();
  }
  if (ReportsPredateExpiry(*requests, *reports)) {
    reports->Clear();
  }
  const int64 now_ms = timer->NowMs();
  if (!AcceptNonce(now_ms, nonce, *requests, reports.get())) {
    return false;
  }
  if (truncated) {
    // No complete report describes the page any more. Counting this one like
    // those that did not arrive makes a page that never fits its selectors
    // into one report fall back to the long interval instead of being
    // instrumented at the short one for ever.
    reports->set_valid_beacons_received(0);
    reports->set_cut_short_beacons(reports->cut_short_beacons() + 1);
    reports->set_last_cut_short_ms(now_ms);
  } else {
    RecordCompleteReport(now_ms, *requests, reports.get());
    UpdateCandidateSupport(now_ms, CandidateKeys(*requests), selector_set,
                           support_interval, reports.get());
  }
  return UpdateInPropertyCache(
             *reports, cohorts.reports, kCriticalSelectorsPropertyName,
             false /* write_cohort */, page) == kPropertyCacheUpdateOk;
}

void CriticalSelectorFinder::WriteCriticalSelectorsToPropertyCache(
    const StringSet& selector_set, StringPiece nonce, RewriteDriver* driver) {
  DCHECK(cohorts_.reports != nullptr);
  if (ShouldReplacePriorResult()) {
    CriticalKeys reports;
    UpdateCriticalKeys(nullptr /* any key */, selector_set, SupportInterval(),
                       &reports);
    UpdateInPropertyCache(reports, driver, cohorts_.reports,
                          kCriticalSelectorsPropertyName,
                          false /* write_cohort */);
    return;
  }
  AddReport(selector_set, nonce, false /* truncated */, SupportInterval(),
            driver->server_context()->page_property_cache(), cohorts_,
            driver->property_page(), driver->timer());
}

void CriticalSelectorFinder::UpdateCriticalSelectorInfoInDriver(
    RewriteDriver* driver) {
  if (driver->critical_selector_info() != nullptr) {
    return;
  }

  // NOTE: if any of these checks fail you probably didn't set up your test
  // environment carefully enough.  Figuring that out based on test failures
  // alone will drive you nuts and take hours out of your life, thus DCHECKs.
  DCHECK(driver != nullptr);
  DCHECK(cohorts_.reports != nullptr);
  auto info = std::make_unique<CriticalSelectorInfo>();
  const PropertyCache* cache = driver->server_context()->page_property_cache();
  AbstractPropertyPage* page = driver->property_page();
  PropertyCacheDecodeResult result;
  std::unique_ptr<CriticalKeys> reports(DecodeFromPropertyCache<CriticalKeys>(
      cache, page, cohorts_.reports, kCriticalSelectorsPropertyName, -1,
      &result));
  const int64 ttl_ms =
      driver->options()->finder_properties_cache_expiration_time_ms();
  if (BeaconDataExpired(cache, cohorts_, kCriticalSelectorsPropertyName, ttl_ms,
                        page)) {
    StartAfterExpiry(driver->timer()->NowMs(), ttl_ms, &info->requests);
    if (result == kPropertyCacheDecodeOk) {
      result = kPropertyCacheDecodeExpired;
    }
  } else {
    if (reports != nullptr) {
      info->proto.Swap(reports.get());
    }
    PropertyCacheDecodeResult requests_result;
    std::unique_ptr<BeaconRequests> requests(
        DecodeFromPropertyCache<BeaconRequests>(cache, page, cohorts_.requests,
                                                kBeaconRequestsPropertyName, -1,
                                                &requests_result));
    if (requests != nullptr) {
      info->requests.Swap(requests.get());
      if (ReportsPredateExpiry(info->requests, info->proto)) {
        info->proto.Clear();
        if (result == kPropertyCacheDecodeOk) {
          result = kPropertyCacheDecodeExpired;
        }
      }
      SettleNonces(driver->timer()->NowMs(), info->proto, &info->requests);
    }
  }
  switch (result) {
    case kPropertyCacheDecodeNotFound:
      critical_selectors_not_found_count_->IncBy(1);
      break;
    case kPropertyCacheDecodeExpired:
      critical_selectors_expired_count_->IncBy(1);
      break;
    case kPropertyCacheDecodeParseError:
      driver->message_handler()->Message(
          kWarning,
          "Unable to parse Critical Selectors PropertyValue; "
          "url: %s",
          driver->url());
      break;
    case kPropertyCacheDecodeOk:
      critical_selectors_valid_count_->IncBy(1);
  }

  GetCriticalKeysFromProto(0 /* support_percentage */, info->proto,
                           &info->critical_selectors);
  info->known_selectors = CandidateKeys(info->requests);
  driver->set_critical_selector_info(info.release());
}

BeaconMetadata CriticalSelectorFinder::PrepareForBeaconInsertion(
    const StringSet& selectors, RewriteDriver* driver) {
  UpdateCriticalSelectorInfoInDriver(driver);
  BeaconMetadata result;
  result.status = kDoNotBeacon;
  if (selectors.empty()) {
    return result;
  }
  if (ShouldReplacePriorResult()) {
    // The computed critical keys will not require a nonce as we trust all
    // beacon results.
    result.status = kBeaconNoNonce;
    return result;
  }
  const CriticalKeys& reports = driver->critical_selector_info()->proto;
  BeaconRequests* requests = &driver->critical_selector_info()->requests;
  // If the candidate keys changed, the next browser is asked. A report that is
  // still on its way was requested for the old set of selectors and says
  // nothing about the new ones, so the nonces handed out before the change are
  // dropped: only a browser that is asked from here on can make the page's data
  // current again.
  if (UpdateCandidateKeys(selectors, reports, requests)) {
    AskNextBrowser(requests);
    requests->clear_pending_nonce();
  }
  // For selectors the long interval is how long a page whose markup changed is
  // served with rules missing from its inline CSS, so it is kept shorter than
  // for images.
  PrepareForBeaconInsertionHelper(reports, kCriticalSelectorLowFreqBeaconMult,
                                  nonce_generator_, driver, requests, &result);
  if (result.status != kDoNotBeacon) {
    DCHECK(cohorts_.requests != nullptr);
    UpdateInPropertyCache(*requests, cohorts_.requests,
                          kBeaconRequestsPropertyName, true /* write_cohort */,
                          driver->property_page());
  }
  return result;
}

bool BeaconCriticalSelectorFinder::
    WriteCriticalSelectorsToPropertyCacheFromBeacon(
        const StringSet& selector_set, StringPiece nonce, bool truncated,
        const PropertyCache* cache, const BeaconCohorts& cohorts,
        AbstractPropertyPage* page, Timer* timer) {
  return AddReport(selector_set, nonce, truncated, kDefaultSupportInterval,
                   cache, cohorts, page, timer);
}

}  // namespace net_instaweb

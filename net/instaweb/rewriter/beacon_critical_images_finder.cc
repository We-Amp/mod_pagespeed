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

#include "net/instaweb/rewriter/public/beacon_critical_images_finder.h"

#include <memory>

#include "base/logging.h"
#include "net/instaweb/rewriter/critical_images.pb.h"
#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/property_cache_util.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/rendered_image.pb.h"
#include "net/instaweb/util/public/fallback_property_page.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_hash.h"
#include "pagespeed/kernel/base/timer.h"

namespace net_instaweb {

BeaconCriticalImagesFinder::BeaconCriticalImagesFinder(
    const BeaconCohorts& cohorts, NonceGenerator* nonce_generator,
    Statistics* stats)
    : CriticalImagesFinder(cohorts.reports, stats),
      cohorts_(cohorts),
      nonce_generator_(nonce_generator) {}

BeaconCriticalImagesFinder::~BeaconCriticalImagesFinder() {}

bool BeaconCriticalImagesFinder::UpdateCriticalImagesCacheEntry(
    const StringSet* html_critical_images_set,
    const StringSet* css_critical_images_set,
    const RenderedImages* rendered_images_set, const StringPiece& nonce,
    const BeaconCohorts& cohorts, AbstractPropertyPage* page, Timer* timer) {
  DCHECK(page != nullptr);
  PropertyCacheDecodeResult status;
  std::unique_ptr<BeaconRequests> requests(
      DecodeFromPropertyCache<BeaconRequests>(
          nullptr /* no TTL check */, page, cohorts.requests,
          kBeaconRequestsPropertyName, -1, &status));
  if (requests == nullptr || !page->HasCohort(cohorts.reports)) {
    return false;
  }
  CriticalImages critical_images;
  PopulateCriticalImagesFromPropertyValue(
      page->GetProperty(cohorts.reports, kCriticalImagesPropertyName),
      &critical_images);
  if (ReportsPredateExpiry(*requests,
                           critical_images.html_critical_image_support())) {
    critical_images.Clear();
  }
  CriticalKeys* reports = critical_images.mutable_html_critical_image_support();
  if (!AcceptNonce(timer->NowMs(), nonce, *requests, reports)) {
    return false;
  }
  RecordCompleteReport(timer->NowMs(), *requests, reports);
  // The images on the page were registered as candidate keys by
  // UpdateCandidateImagesForBeaconing when the page was instrumented. Beacon
  // results for any other key are ignored, like those of the critical
  // selector beacon, so a beacon cannot add entries of its own choosing.
  const StringSet candidates = CandidateKeys(*requests);
  RenderedImages candidate_rendered_images;
  if (rendered_images_set != nullptr) {
    for (int i = 0; i < rendered_images_set->image_size(); ++i) {
      const RenderedImages::Image& image = rendered_images_set->image(i);
      if (candidates.find(image.src()) != candidates.end()) {
        *candidate_rendered_images.add_image() = image;
      }
    }
    rendered_images_set = &candidate_rendered_images;
  }
  return CriticalImagesFinder::UpdateAndWriteBackCriticalImagesCacheEntry(
      html_critical_images_set, css_critical_images_set, rendered_images_set,
      kBeaconImageSupportInterval, &candidates, cohorts.reports, page,
      &critical_images);
}

void BeaconCriticalImagesFinder::UpdateCriticalImagesSetInDriver(
    RewriteDriver* driver) {
  if (driver->critical_images_info() != nullptr) {
    return;
  }
  CriticalImagesFinder::UpdateCriticalImagesSetInDriver(driver);
  const PropertyCache* cache = driver->server_context()->page_property_cache();
  AbstractPropertyPage* page = driver->fallback_property_page();
  const int64 ttl_ms =
      driver->options()->finder_properties_cache_expiration_time_ms();
  if (BeaconDataExpired(cache, cohorts_, kCriticalImagesPropertyName, ttl_ms,
                        page)) {
    StartAfterExpiry(driver->timer()->NowMs(), ttl_ms,
                     &driver->critical_images_info()->requests);
    return;
  }
  PropertyCacheDecodeResult status;
  std::unique_ptr<BeaconRequests> requests(
      DecodeFromPropertyCache<BeaconRequests>(cache, page, cohorts_.requests,
                                              kBeaconRequestsPropertyName, -1,
                                              &status));
  if (requests != nullptr) {
    CriticalImagesInfo* info = driver->critical_images_info();
    info->requests.Swap(requests.get());
    SettleNonces(driver->timer()->NowMs(),
                 info->proto.html_critical_image_support(), &info->requests);
  }
}

bool BeaconCriticalImagesFinder::IsExpired(
    RewriteDriver* driver, const PropertyValue* property_value) {
  const PropertyCache* cache = driver->server_context()->page_property_cache();
  AbstractPropertyPage* page = driver->fallback_property_page();
  if (BeaconDataExpired(
          cache, cohorts_, kCriticalImagesPropertyName,
          driver->options()->finder_properties_cache_expiration_time_ms(),
          page)) {
    return true;
  }
  PropertyCacheDecodeResult status;
  std::unique_ptr<BeaconRequests> requests(
      DecodeFromPropertyCache<BeaconRequests>(cache, page, cohorts_.requests,
                                              kBeaconRequestsPropertyName, -1,
                                              &status));
  CriticalImages images;
  return requests != nullptr &&
         PopulateCriticalImagesFromPropertyValue(property_value, &images) &&
         ReportsPredateExpiry(*requests, images.html_critical_image_support());
}

GoogleString BeaconCriticalImagesFinder::GetKeyForUrl(StringPiece url) {
  unsigned int hash_val =
      HashString<CasePreserve, unsigned int>(url.data(), url.size());
  return UintToString(hash_val);
}

CriticalImagesFinder::Availability BeaconCriticalImagesFinder::Available(
    RewriteDriver* driver) {
  if (DisabledByConfiguration(driver)) {
    return CriticalImagesFinder::kDisabled;
  }
  Availability availability = CriticalImagesFinder::Available(driver);
  if (availability == kAvailable) {
    const CriticalImagesInfo& info = *driver->critical_images_info();
    if (CurrentReportCount(info.requests,
                           info.proto.html_critical_image_support()) == 0) {
      return kNoDataYet;
    }
  }
  return availability;
}

bool BeaconCriticalImagesFinder::DisabledByConfiguration(
    const RewriteDriver* driver) const {
  return !(driver->options()->critical_images_beacon_enabled() &&
           driver->server_context()->factory()->UseBeaconResultsInFilters());
}

bool BeaconCriticalImagesFinder::ShouldBeacon(RewriteDriver* driver) {
  UpdateCriticalImagesSetInDriver(driver);
  const CriticalImagesInfo& info = *driver->critical_images_info();
  return net_instaweb::ShouldBeacon(info.requests,
                                    info.proto.html_critical_image_support(),
                                    kLowFreqBeaconMult, *driver);
}

BeaconMetadata BeaconCriticalImagesFinder::PrepareForBeaconInsertion(
    RewriteDriver* driver) {
  BeaconMetadata metadata;
  UpdateCriticalImagesSetInDriver(driver);
  CriticalImagesInfo* info = driver->critical_images_info();
  net_instaweb::PrepareForBeaconInsertionHelper(
      info->proto.html_critical_image_support(), kLowFreqBeaconMult,
      nonce_generator_, driver, &info->requests, &metadata);
  if (metadata.status != kDoNotBeacon) {
    WriteRequests(driver);
  }
  return metadata;
}

void BeaconCriticalImagesFinder::UpdateCandidateImagesForBeaconing(
    const StringSet& images, RewriteDriver* driver, bool beaconing) {
  UpdateCriticalImagesSetInDriver(driver);
  CriticalImagesInfo* info = driver->critical_images_info();
  if (UpdateCandidateKeys(images, info->proto.html_critical_image_support(),
                          &info->requests)) {
    if (!beaconing) {
      if (GetBeaconLane(*driver) != kBrowserLane) {
        // A client that fetches many variants of a page should not cause a
        // write for each.
        return;
      }
      AskNextBrowser(&info->requests);
    }
    WriteRequests(driver);
  }
}

void BeaconCriticalImagesFinder::WriteRequests(RewriteDriver* driver) {
  FallbackPropertyPage* page = driver->fallback_property_page();
  UpdateInPropertyCache(driver->critical_images_info()->requests,
                        cohorts_.requests, kBeaconRequestsPropertyName,
                        true /* write_cohort */, page);
  if (page == nullptr ||
      page->property_page_with_fallback_values() == nullptr ||
      !page->HasCohort(cohorts_.reports)) {
    return;
  }
  const PropertyValue* reports = page->actual_property_page()->GetProperty(
      cohorts_.reports, kCriticalImagesPropertyName);
  PropertyPage* fallback = page->property_page_with_fallback_values();
  if (reports->has_value() &&
      reports->value() !=
          fallback->GetProperty(cohorts_.reports, kCriticalImagesPropertyName)
              ->value() &&
      !IsExpired(driver, reports)) {
    fallback->UpdateValue(cohorts_.reports, kCriticalImagesPropertyName,
                          reports->value());
    fallback->WriteCohort(cohorts_.reports);
  }
}

}  // namespace net_instaweb

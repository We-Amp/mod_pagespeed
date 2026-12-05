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

#include "net/instaweb/rewriter/public/critical_images_finder.h"

#include <map>
#include <memory>
#include <tuple>

#include "base/logging.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/critical_images.pb.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/property_cache_util.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/rendered_image.pb.h"
#include "net/instaweb/util/public/fallback_property_page.h"
#include "net/instaweb/util/public/property_cache.h"
#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/proto_util.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/opt/logging/log_record.h"

namespace net_instaweb {

namespace {

const char kRenderedImageJsonWidthKey[] = "rw";
const char kRenderedImageJsonHeightKey[] = "rh";
const char kOriginalImageJsonWidthKey[] = "ow";
const char kOriginalImageJsonHeightKey[] = "oh";
const char kEmptyValuePlaceholder[] = "\n";

// Upper bound on a beacon-supplied image side, in pixels. The beacon JSON is
// untrusted; capping each dimension here keeps the width*height and the
// subsequent 100*area and area*percent products comfortably within int64,
// while still being far larger than any real rendered image (a ~1M-pixel side).
constexpr int kMaxBeaconImageDim = 1 << 20;

// Create CriticalImagesInfo object from the value of property_value.  NULL if
// no value is found, or if the property value reflects that no results are
// available.  Result is owned by caller.
CriticalImagesInfo* CriticalImagesInfoFromPropertyValue(
    int percent_seen_for_critical, const PropertyValue* property_value) {
  DCHECK(property_value != nullptr);
  std::unique_ptr<CriticalImagesInfo> info =
      std::make_unique<CriticalImagesInfo>();
  if (!CriticalImagesFinder::PopulateCriticalImagesFromPropertyValue(
          property_value, &info->proto)) {
    return nullptr;
  }
  // Fill in map fields based on proto value so that image lookups are O(lg n).
  GetCriticalKeysFromProto(percent_seen_for_critical,
                           info->proto.html_critical_image_support(),
                           &info->html_critical_images);
  GetCriticalKeysFromProto(percent_seen_for_critical,
                           info->proto.css_critical_image_support(),
                           &info->css_critical_images);
  return info.release();
}

// Setup a map for RenderedImages and their dimensions. A size is used only
// once enough beacon results were merged into the stored value and the size
// has at least support_percentage of the maximum possible support, the rule
// that GetCriticalKeysFromProto applies to critical images. With a percentage
// above 50 at most one size per image qualifies.
void SetupRenderedImageDimensionsMap(const RenderedImages& rendered_images,
                                     int support_percentage,
                                     RenderedImageDimensionsMap* map) {
  if (rendered_images.beacons_received() <
      CriticalImagesFinder::kMinBeaconsForRenderedDimensions) {
    return;
  }
  const int64 support_threshold =
      (support_percentage == 0)
          ? 1
          : static_cast<int64>(support_percentage) *
                rendered_images.maximum_possible_support();
  for (int i = 0; i < rendered_images.image_size(); ++i) {
    const RenderedImages_Image& images = rendered_images.image(i);
    const int64 support = images.support();
    if (support <= 0 || support * 100 < support_threshold) {
      continue;
    }
    // In case of beacons returning these rendered dimensions, images.src()
    // will be a hash of the image url. Hence when we do a lookup in
    // rendered_images_map we need to hash the url.
    (*map)[images.src()] =
        std::make_pair(images.rendered_width(), images.rendered_height());
  }
}

// Decay a support value by support_interval / (support_interval + 1),
// rounding down, as critical keys do.
int32 DecayRenderedSupport(int support_interval, int64 support) {
  support *= support_interval;
  support /= support_interval + 1;
  return static_cast<int32>(support);
}

int32 SaturatingAdd(int32 a, int64 b) {
  int64 sum = a + b;
  return sum > kint32max ? kint32max : static_cast<int32>(sum);
}

// Merge the rendered sizes of one beacon result into the stored value: the
// support of every stored size decays (a size whose support falls to 0 is
// dropped), and each size the result reports gains support_interval. A
// result counts once per image. Stored entries without support (written by
// an earlier version, which kept only the last result) are dropped.
void MergeRenderedImages(const RenderedImages& report, int support_interval,
                         RenderedImages* stored) {
  RenderedImages merged;
  std::map<std::tuple<GoogleString, int32, int32>, int> index;
  for (int i = 0; i < stored->image_size(); ++i) {
    const RenderedImages_Image& image = stored->image(i);
    const int32 support =
        DecayRenderedSupport(support_interval, image.support());
    if (support <= 0) {
      continue;
    }
    RenderedImages_Image* kept = merged.add_image();
    *kept = image;
    kept->set_support(support);
    index[std::make_tuple(image.src(), image.rendered_width(),
                          image.rendered_height())] = merged.image_size() - 1;
  }
  merged.set_maximum_possible_support(
      SaturatingAdd(DecayRenderedSupport(support_interval,
                                         stored->maximum_possible_support()),
                    support_interval));
  merged.set_beacons_received(SaturatingAdd(stored->beacons_received(), 1));
  StringSet reported;
  for (int i = 0; i < report.image_size(); ++i) {
    const RenderedImages_Image& image = report.image(i);
    if (!reported.insert(image.src()).second) {
      continue;
    }
    auto key = std::make_tuple(image.src(), image.rendered_width(),
                               image.rendered_height());
    auto found = index.find(key);
    if (found != index.end()) {
      RenderedImages_Image* entry = merged.mutable_image(found->second);
      entry->set_support(SaturatingAdd(entry->support(), support_interval));
    } else {
      RenderedImages_Image* entry = merged.add_image();
      entry->set_src(image.src());
      entry->set_rendered_width(image.rendered_width());
      entry->set_rendered_height(image.rendered_height());
      entry->set_support(support_interval);
      index[key] = merged.image_size() - 1;
    }
  }
  stored->Swap(&merged);
}

}  // namespace

const char CriticalImagesFinder::kCriticalImagesPropertyName[] =
    "critical_images";

const char CriticalImagesFinder::kCriticalImagesValidCount[] =
    "critical_images_valid_count";

const char CriticalImagesFinder::kCriticalImagesExpiredCount[] =
    "critical_images_expired_count";

const char CriticalImagesFinder::kCriticalImagesNotFoundCount[] =
    "critical_images_not_found_count";

const char CriticalImagesFinder::kRenderedImageDimensionsProperty[] =
    "rendered_image_dimensions";

CriticalImagesFinder::CriticalImagesFinder(const PropertyCache::Cohort* cohort,
                                           Statistics* statistics)
    : cohort_(cohort) {
  critical_images_valid_count_ =
      statistics->GetVariable(kCriticalImagesValidCount);
  critical_images_expired_count_ =
      statistics->GetVariable(kCriticalImagesExpiredCount);
  critical_images_not_found_count_ =
      statistics->GetVariable(kCriticalImagesNotFoundCount);
}

CriticalImagesFinder::~CriticalImagesFinder() {}

void CriticalImagesFinder::InitStats(Statistics* statistics) {
  statistics->AddVariable(kCriticalImagesValidCount);
  statistics->AddVariable(kCriticalImagesExpiredCount);
  statistics->AddVariable(kCriticalImagesNotFoundCount);
}

namespace {

bool IsCriticalImage(const GoogleString& image_url,
                     const StringSet& critical_images_set) {
  return (critical_images_set.find(image_url) != critical_images_set.end());
}

}  // namespace

bool CriticalImagesFinder::IsHtmlCriticalImage(StringPiece image_url,
                                               RewriteDriver* driver) {
  return IsCriticalImage(GetKeyForUrl(image_url),
                         GetHtmlCriticalImages(driver));
}

bool CriticalImagesFinder::IsCssCriticalImage(StringPiece image_url,
                                              RewriteDriver* driver) {
  return IsCriticalImage(GetKeyForUrl(image_url), GetCssCriticalImages(driver));
}

bool CriticalImagesFinder::GetRenderedImageDimensions(
    RewriteDriver* driver, const GoogleUrl& image_src_gurl,
    std::pair<int32, int32>* dimensions) {
  UpdateCriticalImagesSetInDriver(driver);
  const CriticalImagesInfo* info = driver->critical_images_info();
  CHECK(info != nullptr);
  RenderedImageDimensionsMap::const_iterator iterator =
      info->rendered_images_map.find(GetKeyForUrl(image_src_gurl.spec_c_str()));
  if (iterator != info->rendered_images_map.end()) {
    *dimensions = iterator->second;
    return true;
  }
  return false;
}

const StringSet& CriticalImagesFinder::GetHtmlCriticalImages(
    RewriteDriver* driver) {
  UpdateCriticalImagesSetInDriver(driver);
  const CriticalImagesInfo* info = driver->critical_images_info();
  CHECK(info != nullptr);

  return info->html_critical_images;
}

const StringSet& CriticalImagesFinder::GetCssCriticalImages(
    RewriteDriver* driver) {
  UpdateCriticalImagesSetInDriver(driver);
  const CriticalImagesInfo* info = driver->critical_images_info();
  CHECK(info != nullptr);

  return info->css_critical_images;
}

StringSet* CriticalImagesFinder::mutable_html_critical_images(
    RewriteDriver* driver) {
  DCHECK(driver != nullptr);
  CriticalImagesInfo* driver_info = driver->critical_images_info();
  // Preserve CSS critical images if they have been updated already.
  if (driver_info == nullptr) {
    driver_info = new CriticalImagesInfo;
    driver->set_critical_images_info(driver_info);
  }
  return &driver_info->html_critical_images;
}

StringSet* CriticalImagesFinder::mutable_css_critical_images(
    RewriteDriver* driver) {
  DCHECK(driver != nullptr);
  CriticalImagesInfo* driver_info = driver->critical_images_info();
  // Preserve CSS critical images if they have been updated already.
  if (driver_info == nullptr) {
    driver_info = new CriticalImagesInfo;
    driver->set_critical_images_info(driver_info);
  }
  return &driver_info->css_critical_images;
}

// Copy the critical images for this request from the property cache into the
// RewriteDriver. The critical images are not stored in CriticalImageFinder
// because the ServerContext holds the CriticalImageFinder and hence is shared
// between requests.
void CriticalImagesFinder::UpdateCriticalImagesSetInDriver(
    RewriteDriver* driver) {
  // Don't update critical_images_info if it's already been set.
  if (driver->critical_images_info() != nullptr) {
    return;
  }
  CriticalImagesInfo* info = nullptr;
  // Fallback properties can be used for critical images.
  AbstractPropertyPage* page = driver->fallback_property_page();
  if (page != nullptr && cohort() != nullptr) {
    PropertyValue* property_value =
        page->GetProperty(cohort(), kCriticalImagesPropertyName);
    info = ExtractCriticalImagesFromCache(driver, property_value);
    if (info != nullptr) {
      info->is_critical_image_info_present = true;
      if (driver->request_context().get() != nullptr) {
        driver->log_record()->SetNumHtmlCriticalImages(
            info->html_critical_images.size());
        driver->log_record()->SetNumCssCriticalImages(
            info->css_critical_images.size());
      }
    }
  }

  // Store an empty CriticalImagesInfo back into the driver if we don't have any
  // beacon results yet.
  if (info == nullptr) {
    info = new CriticalImagesInfo;
  }

  if (driver->options()->Enabled(
          RewriteOptions::kResizeToRenderedImageDimensions)) {
    std::unique_ptr<RenderedImages> rendered_images(
        ExtractRenderedImageDimensionsFromCache(driver));
    if (rendered_images != nullptr) {
      SetupRenderedImageDimensionsMap(*rendered_images,
                                      PercentSeenForCritical(),
                                      &info->rendered_images_map);
    }
  }

  driver->set_critical_images_info(info);
}

bool CriticalImagesFinder::UpdateCriticalImagesCacheEntryFromDriver(
    const StringSet* html_critical_images_set,
    const StringSet* css_critical_images_set, RewriteDriver* driver) {
  // Update property cache if above the fold critical images are successfully
  // determined.
  // Fallback properties will be updated for critical images.
  AbstractPropertyPage* page = driver->fallback_property_page();
  return UpdateCriticalImagesCacheEntry(
      html_critical_images_set, css_critical_images_set,
      nullptr /* RenderedImages Proto */, SupportInterval(), cohort(), page);
}

// Setup the HTML and CSS critical image sets in *critical_images using
// *property_value.  Return true if property_value had a value, and
// deserialization of it succeeded.
bool CriticalImagesFinder::PopulateCriticalImagesFromPropertyValue(
    const PropertyValue* property_value, CriticalImages* critical_images) {
  DCHECK(property_value != nullptr);
  DCHECK(critical_images != nullptr);
  if (!property_value->has_value()) {
    return false;
  }
  // Check if we have the placeholder string value, indicating an empty value.
  // This will be stored when we have an empty set of critical images, since the
  // property cache doesn't store empty values.
  if (property_value->value() == kEmptyValuePlaceholder) {
    critical_images->Clear();
    return true;
  }
  // Having dealt with the unusual cases, parse the proto.
  ArrayInputStream input(property_value->value().data(),
                         property_value->value().size());
  return critical_images->ParseFromZeroCopyStream(&input);
}

bool CriticalImagesFinder::UpdateCriticalImagesCacheEntry(
    const StringSet* html_critical_images_set,
    const StringSet* css_critical_images_set,
    const RenderedImages* rendered_images_set, int support_interval,
    const PropertyCache::Cohort* cohort, AbstractPropertyPage* page) {
  // Update property cache if above the fold critical images are successfully
  // determined.
  if (page == nullptr) {
    return false;
  }
  if (cohort == nullptr) {
    LOG(WARNING) << "Critical Images Cohort is NULL.";
    return false;
  }
  PropertyValue* property_value =
      page->GetProperty(cohort, kCriticalImagesPropertyName);
  // Read in the current critical images, and preserve the current HTML or
  // CSS critical images if they are not being updated.
  CriticalImages critical_images;
  PopulateCriticalImagesFromPropertyValue(property_value, &critical_images);
  return UpdateAndWriteBackCriticalImagesCacheEntry(
      html_critical_images_set, css_critical_images_set, rendered_images_set,
      support_interval, false /* require_prior_support */, cohort, page,
      &critical_images);
}

bool CriticalImagesFinder::UpdateAndWriteBackCriticalImagesCacheEntry(
    const StringSet* html_critical_images_set,
    const StringSet* css_critical_images_set,
    const RenderedImages* rendered_images_set, int support_interval,
    bool require_prior_support, const PropertyCache::Cohort* cohort,
    AbstractPropertyPage* page, CriticalImages* critical_images) {
  bool updated = UpdateCriticalImages(html_critical_images_set,
                                      css_critical_images_set, support_interval,
                                      require_prior_support, critical_images);
  // Merge the rendered image sizes into the RenderedImages proto in the
  // property cache, so that the stored sizes reflect recent beacon results
  // rather than the last one.
  if (rendered_images_set != nullptr) {
    PropertyCacheDecodeResult status;
    std::unique_ptr<RenderedImages> stored(
        DecodeFromPropertyCache<RenderedImages>(
            nullptr /* no TTL check */, page, cohort,
            kRenderedImageDimensionsProperty, -1, &status));
    if (stored == nullptr) {
      stored = std::make_unique<RenderedImages>();
    }
    MergeRenderedImages(*rendered_images_set, support_interval, stored.get());
    UpdateInPropertyCache(*stored, cohort, kRenderedImageDimensionsProperty,
                          false /* don't write cohort */, page);
    // critical_images is written back below in this case too, which stores
    // the nonce this result used as used.
    updated = true;
  }
  if (!updated) {
    return false;
  }

  GoogleString buf;
  if (!critical_images->SerializeToString(&buf)) {
    LOG(WARNING) << "Serialization of critical images protobuf failed.";
    return false;
  }
  // The property cache won't store an empty value, which is what an
  // empty CriticalImages will serialize to. If buf is an empty string,
  // repalce with a placeholder that we can then handle when decoding
  // the property_cache value in
  // PopulateCriticalImagesFromPropertyValue.
  if (buf.empty()) {
    buf = kEmptyValuePlaceholder;
  }
  page->UpdateValue(cohort, kCriticalImagesPropertyName, buf);
  return true;
}

bool CriticalImagesFinder::UpdateCriticalImages(
    const StringSet* html_critical_images, const StringSet* css_critical_images,
    int support_interval, bool require_prior_support,
    CriticalImages* critical_images) {
  DCHECK(critical_images != nullptr);
  if (html_critical_images != nullptr) {
    UpdateCriticalKeys(require_prior_support, *html_critical_images,
                       support_interval,
                       critical_images->mutable_html_critical_image_support());
  }
  if (css_critical_images != nullptr) {
    UpdateCriticalKeys(false /* require_prior_support */, *css_critical_images,
                       support_interval,
                       critical_images->mutable_css_critical_image_support());
  }
  // We updated if either StringSet* was set.
  return (html_critical_images != nullptr || css_critical_images != nullptr);
}

RenderedImages* CriticalImagesFinder::ExtractRenderedImageDimensionsFromCache(
    RewriteDriver* driver) {
  PropertyCacheDecodeResult pcache_status;
  std::unique_ptr<RenderedImages> dimensions(
      DecodeFromPropertyCache<RenderedImages>(
          driver, cohort(), kRenderedImageDimensionsProperty,
          driver->options()->finder_properties_cache_expiration_time_ms(),
          &pcache_status));
  if (pcache_status == kPropertyCacheDecodeParseError) {
    driver->message_handler()->Message(
        kWarning, "Unable to parse Critical RenderedImage PropertyValue for %s",
        driver->url());
  }
  return dimensions.release();
}

RenderedImages* CriticalImagesFinder::JsonMapToRenderedImagesMap(
    const GoogleString& str, const RewriteOptions* options) {
  try {
    Json::Value json_rendered_image_map;
    Json::CharReaderBuilder reader;
    // The beacon script sends JSON.stringify output, so accept plain JSON
    // only: no comments, duplicate keys or text after the map.
    Json::CharReaderBuilder::strictMode(&reader.settings_);
    std::stringstream data(str);
    std::string errs;
    if (!Json::parseFromStream(reader, data, &json_rendered_image_map, &errs)) {
      LOG(WARNING) << "Unable to parse Json data for rendered images" << errs;
      return nullptr;
    }
    // Parse json data into a map.
    if (json_rendered_image_map.isNull() ||
        !json_rendered_image_map.isObject()) {
      LOG(WARNING) << "Bad Json rendered image dimensions map";
      return nullptr;
    }
    // Put the extracted map into RenderedImages proto data.
    std::unique_ptr<RenderedImages> rendered_images =
        std::make_unique<RenderedImages>();
    Json::Value::Members imgs = json_rendered_image_map.getMemberNames();
    for (const auto& img_src : imgs) {
      int original_width = json_rendered_image_map[img_src]
                               .get(kOriginalImageJsonWidthKey, 0)
                               .asInt();
      int original_height = json_rendered_image_map[img_src]
                                .get(kOriginalImageJsonHeightKey, 0)
                                .asInt();
      int rendered_width = json_rendered_image_map[img_src]
                               .get(kRenderedImageJsonWidthKey, 0)
                               .asInt();
      int rendered_height = json_rendered_image_map[img_src]
                                .get(kRenderedImageJsonHeightKey, 0)
                                .asInt();
      // The dimensions come from untrusted beacon JSON; reject entries with
      // out-of-range values so the area products below cannot overflow int64.
      if (original_width < 0 || original_width > kMaxBeaconImageDim ||
          original_height < 0 || original_height > kMaxBeaconImageDim ||
          rendered_width < 0 || rendered_width > kMaxBeaconImageDim ||
          rendered_height < 0 || rendered_height > kMaxBeaconImageDim) {
        continue;
      }
      int64 original_area =
          static_cast<int64>(original_width) * original_height;
      int64 rendered_area =
          static_cast<int64>(rendered_width) * rendered_height;
      // Store renderedWidth and renderedHeight for the image only if
      // the rendered sizes are lower than the original sizes by at least the
      // percentage threshold set.
      if (100 * rendered_area <
          original_area * options->image_limit_rendered_area_percent()) {
        RenderedImages_Image* images = rendered_images->add_image();
        images->set_src(img_src);
        images->set_rendered_width(rendered_width);
        images->set_rendered_height(rendered_height);
      }
    }
    return rendered_images.release();
  } catch (std::exception& e) {
    LOG(WARNING) << "Bad Json rendered image dimensions map";
    return nullptr;
  }
}

CriticalImagesInfo* CriticalImagesFinder::ExtractCriticalImagesFromCache(
    RewriteDriver* driver, const PropertyValue* property_value) {
  CriticalImagesInfo* critical_images_info = nullptr;
  const PropertyCache* page_property_cache =
      driver->server_context()->page_property_cache();
  int64 cache_ttl_ms =
      driver->options()->finder_properties_cache_expiration_time_ms();
  // Check if the cache value exists and is not expired.
  if (property_value->has_value()) {
    const bool is_valid =
        !page_property_cache->IsExpired(property_value, cache_ttl_ms);
    if (is_valid) {
      critical_images_info = CriticalImagesInfoFromPropertyValue(
          PercentSeenForCritical(), property_value);
      if (critical_images_info == nullptr) {
        critical_images_not_found_count_->Add(1);
      } else {
        critical_images_valid_count_->Add(1);
      }
    } else {
      critical_images_expired_count_->Add(1);
    }
  } else {
    critical_images_not_found_count_->Add(1);
  }
  return critical_images_info;
}

CriticalImagesFinder::Availability CriticalImagesFinder::Available(
    RewriteDriver* driver) {
  UpdateCriticalImagesSetInDriver(driver);
  CriticalImagesInfo* info = driver->critical_images_info();
  if (info != nullptr && info->is_critical_image_info_present &&
      info->proto.has_html_critical_image_support() &&
      IsBeaconDataAvailable(info->proto.html_critical_image_support())) {
    return kAvailable;
  } else {
    return kNoDataYet;
  }
}

bool CriticalImagesFinder::IsCriticalImageInfoPresent(RewriteDriver* driver) {
  UpdateCriticalImagesSetInDriver(driver);
  return driver->critical_images_info()->is_critical_image_info_present;
}

void CriticalImagesFinder::AddHtmlCriticalImage(const GoogleString& url,
                                                RewriteDriver* driver) {
  mutable_html_critical_images(driver)->insert(GetKeyForUrl(url));
}

}  // namespace net_instaweb

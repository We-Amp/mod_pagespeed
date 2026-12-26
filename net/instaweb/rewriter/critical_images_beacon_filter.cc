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

#include "net/instaweb/rewriter/public/critical_images_beacon_filter.h"

#include <vector>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/critical_images_finder.h"
#include "net/instaweb/rewriter/public/lazyload_images_filter.h"
#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/srcset_slot.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/escaping.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_hash.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/opt/logging/enums.pb.h"

namespace net_instaweb {

// Counters.
const char CriticalImagesBeaconFilter::kCriticalImagesBeaconAddedCount[] =
    "critical_images_beacon_filter_script_added_count";

// Onload code for img elements to detect whether they are critical or not.
// The handler is guarded so that a page whose support script did not run
// (blocked, deferred or stripped by another tool) degrades silently instead
// of throwing a ReferenceError. Nested ifs are used instead of && so that the
// serialized attribute value stays byte-identical to this constant (an
// escaped &amp;&amp; would also execute, but would differ from it).
const char* CriticalImagesBeaconFilter::kImageOnloadCode =
    "if(window.pagespeed){if(pagespeed.CriticalImages){"
    "pagespeed.CriticalImages.checkImageForCriticality(this);}}";

CriticalImagesBeaconFilter::CriticalImagesBeaconFilter(RewriteDriver* driver)
    : CommonFilter(driver), added_beacon_js_(false) {
  Clear();
  Statistics* stats = driver->server_context()->statistics();
  critical_images_beacon_added_count_ =
      stats->GetVariable(kCriticalImagesBeaconAddedCount);
}

CriticalImagesBeaconFilter::~CriticalImagesBeaconFilter() {}

bool CriticalImagesBeaconFilter::ShouldApply(RewriteDriver* driver) {
  // Default to not enabled.
  if (!driver->request_properties()->SupportsCriticalImagesBeacon()) {
    return false;
  }
  CriticalImagesFinder* finder =
      driver->server_context()->critical_images_finder();
  return finder->ShouldBeacon(driver);
}

void CriticalImagesBeaconFilter::DetermineEnabled(
    GoogleString* disabled_reason) {
  // We need the filter to be enabled to track the candidate images on the page,
  // even if we aren't actually inserting the beacon JS.
  set_is_enabled(true);
  // Make sure we don't have stray unused beacon metadata from a previous
  // document.  This has caught bugs in tests / during code modification where
  // the whole filter chain isn't run and cleaned up properly.
  DCHECK_EQ(kDoNotBeacon, beacon_metadata_.status);
  DCHECK(beacon_metadata_.nonce.empty());
  DCHECK(!insert_beacon_js_);

  if (driver()->request_properties()->SupportsCriticalImagesBeacon()) {
    // Check whether we need to beacon, and store the nonce we get.
    CriticalImagesFinder* finder =
        driver()->server_context()->critical_images_finder();
    beacon_metadata_ = finder->PrepareForBeaconInsertion(driver());
    insert_beacon_js_ = (beacon_metadata_.status != kDoNotBeacon);
  }
}

void CriticalImagesBeaconFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kCriticalImagesBeaconAddedCount);
}

void CriticalImagesBeaconFilter::StartDocumentImpl() {
  // Nothing of an earlier page's policy may reach this one, also when that
  // page did not get to EndDocument.
  csp_nonce_.clear();
  has_beacon_image_ = false;
  csp_reason_ = nullptr;
}

void CriticalImagesBeaconFilter::EndDocument() {
  // Re-checked here for pages without images, so the finder isn't told a
  // beacon was initiated when CSP or a hydrated page suppressed the beacon JS.
  CheckBeaconPermitted();
  if (!csp_nonce_.empty() && has_beacon_image_) {
    MaybeAddBeaconJavascript(nullptr);
  }
  if (csp_reason_ != nullptr) {
    InsertCspDebugComment(csp_reason_);
  }
  CriticalImagesFinder* finder =
      driver()->server_context()->critical_images_finder();
  finder->UpdateCandidateImagesForBeaconing(image_url_hashes_, driver(),
                                            insert_beacon_js_);
  Clear();
}

const GoogleString& CriticalImagesBeaconFilter::BeaconUrl() const {
  const RewriteOptions::BeaconUrl& beacons = driver()->options()->beacon_url();
  return driver()->IsHttps() ? beacons.https : beacons.http;
}

void CriticalImagesBeaconFilter::CheckBeaconPermitted() {
  if (!insert_beacon_js_ || added_beacon_js_) {
    return;
  }
  if (driver()->is_hydrated_document()) {
    insert_beacon_js_ = false;
    return;
  }
  OwnInlineScript csp = CspPermitsOwnInlineScript();
  if (!csp.permitted) {
    csp_reason_ = csp.reason;
  } else if (csp.csp_nonce.empty() && !CspPermitsInlineScriptAttribute()) {
    csp_reason_ = kCspBlocksEventHandlers;
  } else if (!CspPermitsBeacon(BeaconUrl())) {
    // The page would be measured again and again without any result.
    csp_reason_ = kCspBlocksBeacon;
  }
  insert_beacon_js_ = (csp_reason_ == nullptr);
  csp_nonce_ = insert_beacon_js_ ? csp.csp_nonce : GoogleString();
}

void CriticalImagesBeaconFilter::MaybeAddBeaconJavascript(
    HtmlElement* element) {
  if (!insert_beacon_js_ || added_beacon_js_) {
    return;
  }
  added_beacon_js_ = true;
  StaticAssetManager* static_asset_manager =
      driver()->server_context()->static_asset_manager();
  GoogleString js = static_asset_manager->GetAsset(
      StaticAssetEnum::CRITICAL_IMAGES_BEACON_JS, driver()->options());

  // Create the init string to append at the end of the static JS.
  GoogleString html_url;
  EscapeToJsStringLiteral(driver()->google_url().Spec(), false, /* no quotes */
                          &html_url);
  // Escape the beacon URL for parity with html_url above. It comes from
  // admin-configured options rather than end-user input, but escaping keeps
  // the value a well-formed JS string literal regardless of its contents.
  GoogleString escaped_beacon_url;
  EscapeToJsStringLiteral(BeaconUrl(), false, /* no quotes */
                          &escaped_beacon_url);
  GoogleString options_signature_hash =
      driver()->server_context()->hasher()->Hash(
          driver()->options()->signature());
  // If lazyload is enabled in JS mode, its loader script will run the beacon
  // after it has loaded all the images. Native-mode lazyload injects no
  // JavaScript, so the beacon must run at page onload, as it does when
  // lazyload is off.
  bool lazyload_will_beacon =
      driver()->options()->Enabled(RewriteOptions::kLazyloadImages) &&
      LazyloadImagesFilter::ShouldApply(driver()) ==
          RewriterHtmlApplication::ACTIVE &&
      !LazyloadImagesFilter::ShouldApplyNativeMode(driver());
  GoogleString send_beacon_at_onload = BoolToString(!lazyload_will_beacon);
  GoogleString resize_rendered_image_dimensions_enabled =
      BoolToString(driver()->options()->Enabled(
          RewriteOptions::kResizeToRenderedImageDimensions));
  StrAppend(&js, "\npagespeed.CriticalImages.Run('", escaped_beacon_url, "','",
            html_url, "','", options_signature_hash, "',");
  StrAppend(&js, send_beacon_at_onload, ",",
            resize_rendered_image_dimensions_enabled, ",'",
            beacon_metadata_.nonce, "');");
  HtmlElement* script = driver()->NewElement(nullptr, HtmlName::kScript);
  AddCspNonce(csp_nonce_, script);
  driver()->AddAttribute(script, HtmlName::kDataPagespeedNoDefer,
                         StringPiece());
  if (element == nullptr) {
    InsertNodeAtBodyEnd(script);
  } else {
    // Add the beacon js before the current node, because the current node
    // might be an img node that needs the beacon js for its
    // checkImageForCriticality onload handler.
    driver()->InsertNodeBeforeNode(element, script);
  }
  AddJsToElement(js, script);
  critical_images_beacon_added_count_->Add(1);
}

void CriticalImagesBeaconFilter::Clear() {
  beacon_metadata_.status = kDoNotBeacon;
  beacon_metadata_.nonce.clear();
  image_url_hashes_.clear();
  insert_beacon_js_ = false;
  added_beacon_js_ = false;
  csp_nonce_.clear();
  has_beacon_image_ = false;
  csp_reason_ = nullptr;
}

void CriticalImagesBeaconFilter::EndElementImpl(HtmlElement* element) {
  // The beacon is an inline script, wired to inline onload handlers unless the
  // page's CSP asks for a nonce; if the CSP forbids that, don't instrument the
  // page. The finder then sees no beacon initiated and keeps following its
  // usual no-data path. Once the beacon JS is committed to the page we keep
  // annotating images so the instrumentation stays consistent. On a page a
  // client-side framework hydrates, the script would land inside the
  // framework's markup, which it compares with what it renders. The filter is
  // not skipped there, because EndDocument() must still clear this document's
  // beacon state.
  CheckBeaconPermitted();
  if (element->keyword() != HtmlName::kImg &&
      element->keyword() != HtmlName::kInput) {
    return;
  }
  // TODO(jud): Verify this logic works correctly with input tags, then remove
  // the check for img tag here.
  // An image inside a <template> is left as it is: the beacon checks images
  // in the main document only, and the beacon script would be inserted
  // before it, inside the template, where it does not run (plain template).
  // An image inside a <noscript>, <noembed> or <noframes> still gets its
  // hash, but CanAddPagespeedOnloadToImage keeps the onload handler and the
  // beacon script out of it.
  if (element->keyword() != HtmlName::kImg ||
      !driver()->IsRewritable(element) ||
      NearestTemplateAncestor(element) != nullptr) {
    return;
  }
  // Add a data-pagespeed-url-hash attribute to the image with the hash of the
  // original URL. This is what the beacon will send back as the identifier
  // for critical images. A srcset-only image has no src to key on; stamp the
  // hashes of all its candidates positionally instead, and the beacon JS
  // reports the one matching currentSrc, i.e. the candidate the browser
  // actually displayed.
  HtmlName::Keyword stamp_attribute = HtmlName::kDataPagespeedUrlHash;
  GoogleString stamp_value;
  HtmlElement::Attribute* src = element->FindAttribute(HtmlName::kSrc);
  if (src != nullptr && src->DecodedValueOrNull() != nullptr) {
    StringPiece url(src->DecodedValueOrNull());
    GoogleUrl gurl(driver()->base_url(), url);
    if (gurl.IsAnyValid()) {
      unsigned int hash_val = HashString<CasePreserve, unsigned int>(
          gurl.spec_c_str(), strlen(gurl.spec_c_str()));
      stamp_value = UintToString(hash_val);
      image_url_hashes_.insert(stamp_value);
    }
  } else if (const HtmlElement::Attribute* srcset =
                 element->FindAttribute(HtmlName::kSrcset)) {
    const char* srcset_value = srcset->DecodedValueOrNull();
    if (srcset_value != nullptr) {
      std::vector<SrcSetSlotCollection::ImageCandidate> candidates;
      SrcSetSlotCollection::ParseSrcSet(srcset_value, &candidates);
      bool any_valid = false;
      for (int i = 0, n = candidates.size(); i < n; ++i) {
        if (i != 0) {
          StrAppend(&stamp_value, ",");
        }
        if (!candidates[i].url.empty()) {
          GoogleUrl gurl(driver()->base_url(), candidates[i].url);
          if (gurl.IsAnyValid()) {
            unsigned int hash_val = HashString<CasePreserve, unsigned int>(
                gurl.spec_c_str(), strlen(gurl.spec_c_str()));
            GoogleString hash_str = UintToString(hash_val);
            image_url_hashes_.insert(hash_str);
            StrAppend(&stamp_value, hash_str);
            any_valid = true;
          }
        }
        // Candidates without a resolvable URL leave an empty segment so the
        // list stays positionally aligned with the srcset attribute.
      }
      if (any_valid) {
        stamp_attribute = HtmlName::kDataPagespeedSrcsetUrlHashes;
      } else {
        stamp_value.clear();
      }
    }
  }
  if (stamp_value.empty() || !insert_beacon_js_) {
    return;
  }
  driver()->AddAttribute(element, stamp_attribute, stamp_value);
  if (!csp_nonce_.empty()) {
    has_beacon_image_ |= !IsInsideSometimesLiteralElement(element);
    return;
  }
  if (CanAddPagespeedOnloadToImage(*element)) {
    // Add an onload handler only if one is not already specified on the
    // non-rewritten page.
    driver()->AddAttribute(element, HtmlName::kOnload, kImageOnloadCode);
    // TODO(sligocki): Should we add onerror handler here too?
    // If beacon javascript has not been added yet, we need to add it
    // before the current node because we are going to use the js for
    // the image criticality check on image-onload.
    MaybeAddBeaconJavascript(element);
  }
}

}  // namespace net_instaweb

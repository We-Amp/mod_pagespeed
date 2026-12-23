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

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_IMAGES_BEACON_FILTER_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_IMAGES_BEACON_FILTER_H_

#include "net/instaweb/rewriter/public/common_filter.h"
#include "net/instaweb/rewriter/public/critical_finder_support_util.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_filter.h"

namespace net_instaweb {

// Inject javascript for detecting above the fold images after the page has
// loaded. Also adds data-pagespeed-url-hash attributes (or, for srcset-only
// images, data-pagespeed-srcset-url-hashes with the candidate hashes
// positionally aligned with srcset) that the beacon sends back to the
// server. This allows the beacon to work despite image URL rewriting or
// inlining.
class CriticalImagesBeaconFilter : public CommonFilter {
 public:
  static const char* kImageOnloadCode;
  // Counters.
  static const char kCriticalImagesBeaconAddedCount[];

  explicit CriticalImagesBeaconFilter(RewriteDriver* driver);
  ~CriticalImagesBeaconFilter() override;

  void DetermineEnabled(GoogleString* disabled_reason) override;

  static void InitStats(Statistics* statistics);

  void StartDocumentImpl() override;
  void EndDocument() override;
  void StartElementImpl(HtmlElement* element) override {}
  void EndElementImpl(HtmlElement* element) override;
  const char* Name() const override { return "CriticalImagesBeacon"; }
  ScriptUsage GetScriptUsage() const override { return kWillInjectScripts; }

  // Returns true if this filter is going to inject a beacon. Filters that need
  // to disabled when beaconing run, like the rendered_image_dimensions filter,
  // can check this function.
  static bool ShouldApply(RewriteDriver* rewrite_driver);

 private:
  // Clear all state associated with filter.
  void Clear();

  // Clears insert_beacon_js_ if the page's policy, or a client-side framework,
  // rules the beacon out, and chooses where the script goes. A policy can
  // still arrive in a <meta> tag, so this runs again until the script is in.
  void CheckBeaconPermitted();

  // Adds the beaconing javascript if it has not already been added and
  // insert_beacon_js_ is true: just before the given element, or at the end of
  // the body if that is null.
  void MaybeAddBeaconJavascript(HtmlElement* element);

  // The beacon URL for the page's scheme, as configured.
  const GoogleString& BeaconUrl() const;

  BeaconMetadata beacon_metadata_;
  StringSet image_url_hashes_;
  bool insert_beacon_js_;
  // The total number of times the beacon is added.
  Variable* critical_images_beacon_added_count_;

  bool added_beacon_js_;

  // The nonce the script needs under the page's policy; empty if none. Such a
  // policy does not cover event handler attributes, so the images get none and
  // the script, which also checks all images once the page has loaded, goes at
  // the end of the body.
  GoogleString csp_nonce_;
  // An image that the script can check has been seen.
  bool has_beacon_image_;
  // Why the policy ruled the beacon out; null if it did not.
  const char* csp_reason_;

  CriticalImagesBeaconFilter(const CriticalImagesBeaconFilter&) = delete;
  CriticalImagesBeaconFilter& operator=(const CriticalImagesBeaconFilter&) =
      delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_IMAGES_BEACON_FILTER_H_

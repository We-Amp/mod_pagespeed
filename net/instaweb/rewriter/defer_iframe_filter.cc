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

#include "net/instaweb/rewriter/public/defer_iframe_filter.h"

#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"

namespace net_instaweb {

const char DeferIframeFilter::kDeferIframeInit[] =
    "pagespeed.deferIframeInit();";
// Runs in its own script, so it first checks that the support script ran.
const char DeferIframeFilter::kDeferIframeIframeJs[] =
    "\nif(window.pagespeed){if(pagespeed.deferIframe){"
    "pagespeed.deferIframe.convertToIframe();}}";

DeferIframeFilter::DeferIframeFilter(RewriteDriver* driver)
    : CommonFilter(driver),
      static_asset_manager_(driver->server_context()->static_asset_manager()),
      script_inserted_(false) {}

DeferIframeFilter::~DeferIframeFilter() {}

void DeferIframeFilter::DetermineEnabled(GoogleString* disabled_reason) {
  set_is_enabled(driver()->request_properties()->SupportsJsDefer(
      driver()->options()->enable_aggressive_rewriters_for_mobile()));
}

bool DeferIframeFilter::SkippedOnHydratedPages() const {
  return driver()->SkipJsDeferralOnHydratedPage();
}

void DeferIframeFilter::StartDocumentImpl() { script_inserted_ = false; }

void DeferIframeFilter::StartElementImpl(HtmlElement* element) {
  // Browsers read the content of <noscript>, <noembed> and <noframes> as text
  // (<noscript> when scripts run): an iframe there is left as it is, and the
  // runtime script is not inserted there, where it would never run.
  if (IsInsideSometimesLiteralElement(element)) {
    return;
  }
  // An iframe inside a <template> is left as it is: the conversion runtime
  // looks for deferred iframes in the main document only, and the runtime
  // script would be inserted inside the template, where it does not run
  // (plain template).
  if (element->keyword() == HtmlName::kIframe &&
      NearestTemplateAncestor(element) == nullptr) {
    // Deferral renames the iframe to <pagespeed_iframe> and restores it
    // from injected inline scripts; if the page's CSP forbids inline
    // scripts the rename would break the iframe outright, so leave it
    // alone. Checked before the first mutation because a meta-tag policy
    // can arrive mid-document. Iframes renamed before the policy arrived
    // still get their conversion script in EndElementImpl.
    if (!CspPermitsInlineScript()) {
      return;
    }
    if (!script_inserted_) {
      HtmlElement* script =
          driver()->NewElement(element->parent(), HtmlName::kScript);
      driver()->InsertNodeBeforeNode(element, script);

      GoogleString js =
          StrCat(static_asset_manager_->GetAsset(StaticAssetEnum::DEFER_IFRAME,
                                                 driver()->options()),
                 kDeferIframeInit);
      AddJsToElement(js, script);
      script_inserted_ = true;
    }
    element->set_name(driver()->MakeName(HtmlName::kPagespeedIframe));
    driver()->set_js_deferral_started();
  }
}

void DeferIframeFilter::EndElementImpl(HtmlElement* element) {
  if (IsInsideSometimesLiteralElement(element)) {
    return;
  }
  if (element->keyword() == HtmlName::kPagespeedIframe &&
      NearestTemplateAncestor(element) == nullptr) {
    HtmlElement* script = driver()->NewElement(element, HtmlName::kScript);
    driver()->AddAttribute(script, HtmlName::kType, "text/javascript");
    HtmlCharactersNode* script_content =
        driver()->NewCharactersNode(script, kDeferIframeIframeJs);
    driver()->AppendChild(element, script);
    driver()->AppendChild(script, script_content);
  }
}

void DeferIframeFilter::CharactersImpl(HtmlCharactersNode* characters) {
  // A deferred iframe is restored from its attributes; its content is not
  // kept.
  const HtmlElement* parent = characters->parent();
  if (parent != nullptr && parent->keyword() == HtmlName::kPagespeedIframe) {
    driver()->DeleteNode(characters);
  }
}

}  // namespace net_instaweb

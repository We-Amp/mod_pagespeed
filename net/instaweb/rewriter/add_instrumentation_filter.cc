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

#include "net/instaweb/rewriter/public/add_instrumentation_filter.h"

#include "base/logging.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/request_timing_info.h"
#include "net/instaweb/rewriter/public/experiment_util.h"
#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "pagespeed/kernel/base/escaping.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

namespace {

const char kHeadScriptJs[] = "window.mod_pagespeed_start = Number(new Date());";

// The javascript tag to insert in the top of the <head> element.  We want this
// as early as possible in the html.  It must be short and fast.
const char kHeadScriptPedantic[] =
    "<script type='text/javascript'>"
    "window.mod_pagespeed_start = Number(new Date());"
    "</script>";

// script tag without type attribute
const char kHeadScriptNonPedantic[] =
    "<script>"
    "window.mod_pagespeed_start = Number(new Date());"
    "</script>";

}  // namespace

// Counters.
const char AddInstrumentationFilter::kInstrumentationScriptAddedCount[] =
    "instrumentation_filter_script_added_count";
AddInstrumentationFilter::AddInstrumentationFilter(RewriteDriver* driver)
    : CommonFilter(driver), found_head_(false), added_head_script_(false) {
  Statistics* stats = driver->server_context()->statistics();
  instrumentation_script_added_count_ =
      stats->GetVariable(kInstrumentationScriptAddedCount);
}

AddInstrumentationFilter::~AddInstrumentationFilter() {}

void AddInstrumentationFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kInstrumentationScriptAddedCount);
}

void AddInstrumentationFilter::StartDocumentImpl() {
  found_head_ = false;
  added_head_script_ = false;
}

void AddInstrumentationFilter::AddHeadScript(HtmlElement* element) {
  // IE doesn't like tags other than title or meta at the start of the
  // head. The MSDN page says:
  //   The X-UA-Compatible header isn't case sensitive; however, it must appear
  //   in the header of the webpage (the HEAD section) before all other elements
  //   except for the title element and other meta elements.
  // Reference: http://msdn.microsoft.com/en-us/library/jj676915(v=vs.85).aspx
  if (element->keyword() != HtmlName::kTitle &&
      element->keyword() != HtmlName::kMeta) {
    // The timing snippet is an inline script; when the page's CSP forbids
    // inline scripts, don't add it (and don't mark it added: permission
    // only shrinks as policies accumulate, so this stays blocked).
    const OwnInlineScript csp = CspPermitsInstrumentation();
    if (!csp.permitted) {
      return;
    }
    added_head_script_ = true;
    if (!csp.csp_nonce.empty()) {
      HtmlElement* script = driver()->NewElement(nullptr, HtmlName::kScript);
      AddCspNonce(csp.csp_nonce, script);
      driver()->InsertNodeBeforeCurrent(script);
      AddJsToElement(kHeadScriptJs, script);
      instrumentation_script_added_count_->Add(1);
      return;
    }
    // TODO(abliss): add an actual element instead, so other filters can
    // rewrite this JS
    HtmlCharactersNode* script = nullptr;
    if (driver()->options()->Enabled(RewriteOptions::kPedantic)) {
      script = driver()->NewCharactersNode(nullptr, kHeadScriptPedantic);
    } else {
      script = driver()->NewCharactersNode(nullptr, kHeadScriptNonPedantic);
    }
    driver()->InsertNodeBeforeCurrent(script);
    instrumentation_script_added_count_->Add(1);
  }
}

void AddInstrumentationFilter::StartElementImpl(HtmlElement* element) {
  if (found_head_ && !added_head_script_) {
    AddHeadScript(element);
  }
  if (!found_head_ && element->keyword() == HtmlName::kHead) {
    found_head_ = true;
  }
}

void AddInstrumentationFilter::EndElementImpl(HtmlElement* element) {
  // Note: ReportUnloadTime used to inject a second, beforeunload-driven
  // beacon script here.  The collector now always sends on page-hide, which
  // covers pre-onload abandonment without an unload handler (and without
  // breaking the back/forward cache), so the option is a deprecated no-op.
  if (found_head_ && element->keyword() == HtmlName::kHead &&
      !added_head_script_) {
    AddHeadScript(element);
  }
}

void AddInstrumentationFilter::EndDocument() {
  // We relied on the existence of a <head> element.  This should have been
  // assured by add_head_filter.
  if (!found_head_) {
    LOG(WARNING) << "No <head> found for URL " << driver()->url();
    return;
  }
  const OwnInlineScript csp = CspPermitsInstrumentation();
  if (!csp.permitted) {
    // The beacon collector runs from an inline script the page's CSP would
    // block; injecting it would only add dead bytes.
    InsertCspDebugComment(csp.reason);
    return;
  }
  GoogleString js = GetScriptJs();
  HtmlElement* script = driver()->NewElement(nullptr, HtmlName::kScript);
  AddCspNonce(csp.csp_nonce, script);
  if (!driver()->defer_instrumentation_script()) {
    driver()->AddAttribute(script, HtmlName::kDataPagespeedNoDefer,
                           StringPiece());
  }
  InsertNodeAtBodyEnd(script);
  AddJsToElement(js, script);
}

const GoogleString& AddInstrumentationFilter::BeaconUrl() const {
  const RewriteOptions::BeaconUrl& beacons = driver()->options()->beacon_url();
  return driver()->IsHttps() ? beacons.https : beacons.http;
}

CommonFilter::OwnInlineScript
AddInstrumentationFilter::CspPermitsInstrumentation() const {
  OwnInlineScript csp = CspPermitsOwnInlineScript();
  // The collector reports on every page view, so where the policy blocks that
  // each view would cost the site a violation report. Without a nonce the
  // scripts are added as before: there the image request it falls back to may
  // still be allowed.
  if (!csp.csp_nonce.empty() && !CspPermitsBeacon(BeaconUrl())) {
    csp.permitted = false;
    csp.csp_nonce.clear();
    csp.reason = kCspBlocksBeacon;
  }
  return csp;
}

GoogleString AddInstrumentationFilter::GetScriptJs() {
  GoogleString js;
  StaticAssetManager* static_asset_manager =
      driver()->server_context()->static_asset_manager();
  if (driver()->options()->enable_extended_instrumentation()) {
    js = static_asset_manager->GetAsset(
        StaticAssetEnum::EXTENDED_INSTRUMENTATION_JS, driver()->options());
  }
  StrAppend(&js,
            static_asset_manager->GetAsset(
                StaticAssetEnum::ADD_INSTRUMENTATION_JS, driver()->options()));

  GoogleString extra_params;
  if (driver()->options()->running_experiment()) {
    int experiment_state = driver()->options()->experiment_id();
    if (experiment_state != experiment::kExperimentNotSet &&
        experiment_state != experiment::kNoExperiment) {
      StrAppend(&extra_params, "&exptid=",
                IntegerToString(driver()->options()->experiment_id()));
    }
  }

  const RequestTimingInfo& timing_info =
      driver()->request_context()->timing_info();
  int64 header_fetch_ms;
  if (timing_info.GetFetchHeaderLatencyMs(&header_fetch_ms)) {
    // If time taken to fetch the http header is not set, then the response
    // came from cache.
    StrAppend(&extra_params, "&hft=", Integer64ToString(header_fetch_ms));
  }
  int64 fetch_ms;
  if (timing_info.GetFetchLatencyMs(&fetch_ms)) {
    // If time taken to fetch the resource is not set, then the response
    // came from cache.
    StrAppend(&extra_params, "&ft=", Integer64ToString(fetch_ms));
  }
  int64 ttfb_ms;
  if (timing_info.GetTimeToFirstByte(&ttfb_ms)) {
    StrAppend(&extra_params, "&s_ttfb=", Integer64ToString(ttfb_ms));
  }

  // Append the http response code.
  if (driver()->response_headers() != nullptr &&
      driver()->response_headers()->status_code() > 0 &&
      driver()->response_headers()->status_code() != HttpStatus::kOK) {
    StrAppend(&extra_params, "&rc=",
              IntegerToString(driver()->response_headers()->status_code()));
  }
  // Append the request id.
  if (driver()->request_context()->request_id() > 0) {
    StrAppend(&extra_params, "&id=",
              Integer64ToString(driver()->request_context()->request_id()));
  }

  GoogleString html_url;
  EscapeToJsStringLiteral(driver()->google_url().Spec(), false, /* no quotes */
                          &html_url);
  GoogleString escaped_beacon_url;
  EscapeToJsStringLiteral(BeaconUrl(), false, /* no quotes */
                          &escaped_beacon_url);

  StrAppend(&js, "\npagespeed.addInstrumentationInit(");
  StrAppend(&js, "'", escaped_beacon_url, "', ");
  StrAppend(&js, "'", extra_params, "', ");
  StrAppend(&js, "'", html_url, "');");

  return js;
}

void AddInstrumentationFilter::DetermineEnabled(GoogleString* disabled_reason) {
  set_is_enabled(!driver()->request_properties()->IsBot());
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/js_disable_filter.h"

#include "net/instaweb/rewriter/public/js_defer_disabled_filter.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/escaping.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/user_agent_matcher.h"
#include "pagespeed/opt/logging/enums.pb.h"
#include "pagespeed/opt/logging/log_record.h"

namespace net_instaweb {

namespace {

// Holds an element's original onload handler for the deferJs runtime.
const char kPagespeedOnload[] = "data-pagespeed-onload";

}  // namespace

const char JsDisableFilter::kEnableJsExperimental[] =
    "window.pagespeed = window.pagespeed || {};"
    "window.pagespeed.defer_js_experimental=true;";
const char JsDisableFilter::kElementOnloadCode[] =
    "var elem=this;"
    "if (this==window) elem=document.querySelector('body');"
    "elem.pagespeedLoaded=true";

JsDisableFilter::JsDisableFilter(RewriteDriver* driver,
                                 bool after_defer_javascript)
    : CommonFilter(driver),
      script_tag_scanner_(driver),
      index_(0),
      ie_meta_tag_written_(false),
      after_defer_javascript_(after_defer_javascript) {}

JsDisableFilter::~JsDisableFilter() {}

void JsDisableFilter::DetermineEnabled(GoogleString* disabled_reason) {
  bool should_apply = JsDeferDisabledFilter::ShouldApply(driver());
  set_is_enabled(should_apply);
  AbstractLogRecord* log_record = driver()->log_record();
  if (should_apply) {
    log_record->LogRewriterHtmlStatus(
        RewriteOptions::FilterId(RewriteOptions::kDisableJavascript),
        RewriterHtmlApplication::ACTIVE);
  } else {
    log_record->LogRewriterHtmlStatus(
        RewriteOptions::FilterId(RewriteOptions::kDisableJavascript),
        RewriterHtmlApplication::USER_AGENT_NOT_SUPPORTED);
  }
}

bool JsDisableFilter::SkippedOnHydratedPages() const {
  return driver()->SkipJsDeferralOnHydratedPage();
}

void JsDisableFilter::StartDocumentImpl() {
  index_ = 0;
  ie_meta_tag_written_ = false;
}

void JsDisableFilter::InsertJsDeferExperimentalScript() {
  bool defer_js_experimental =
      driver()->options()->enable_defer_js_experimental();
  if (!defer_js_experimental) {
    return;
  }
  // We are not adding this code in js_defer_disabled_filter to avoid
  // duplication of code for blink and critical line code.
  HtmlElement* script_node = driver()->NewElement(nullptr, HtmlName::kScript);

  driver()->AddAttribute(script_node, HtmlName::kType, "text/javascript");
  driver()->AddAttribute(script_node, HtmlName::kDataPagespeedNoDefer,
                         StringPiece());
  HtmlNode* script_code =
      driver()->NewCharactersNode(script_node, kEnableJsExperimental);
  InsertNodeAtBodyEnd(script_node);
  driver()->AppendChild(script_node, script_code);
}

void JsDisableFilter::InsertMetaTagForIE(HtmlElement* element) {
  if (ie_meta_tag_written_) {
    return;
  }
  ie_meta_tag_written_ = true;
  if (!driver()->user_agent_matcher()->IsIe(driver()->user_agent())) {
    return;
  }

  HtmlElement* head_node = element;
  if (element->keyword() != HtmlName::kHead) {
    head_node = driver()->NewElement(element->parent(), HtmlName::kHead);
    driver()->InsertNodeBeforeCurrent(head_node);
  }
  // TODO(ksimbili): Don't add the following if there is already a meta tag
  // and if it's content is greater than IE8 (deferJs supported version).
  HtmlElement* meta_tag = driver()->NewElement(head_node, HtmlName::kMeta);

  driver()->AddAttribute(meta_tag, HtmlName::kHttpEquiv, "X-UA-Compatible");
  driver()->AddAttribute(meta_tag, HtmlName::kContent, "IE=edge");
  driver()->PrependChild(head_node, meta_tag);
}

void JsDisableFilter::StartElementImpl(HtmlElement* element) {
  const HtmlName::Keyword keyword = element->keyword();
  if ((keyword == HtmlName::kHead || keyword == HtmlName::kBody ||
       keyword == HtmlName::kScript ||
       element->FindAttribute(HtmlName::kOnload) != nullptr) &&
      NearestTemplateAncestor(element) != nullptr) {
    // Template content is left as it is: the deferJs runtime finds deferred
    // scripts and onload handlers only in the main document, so a script or
    // handler disabled inside a <template> would never run. A plain
    // template's scripts are inert anyway. Scripts in a declarative shadow
    // root (<template shadowrootmode>) run as the page is parsed, so they
    // now run before the page's deferred scripts; one that depends on a
    // deferred script runs too early, which is still better than never.
    return;
  }
  if (element->keyword() == HtmlName::kHead) {  // NOLINT(bugprone-branch-clone)
    if (!ie_meta_tag_written_) {
      InsertMetaTagForIE(element);
    }
  } else if (element->keyword() == HtmlName::kBody) {
    if (!ie_meta_tag_written_) {
      InsertMetaTagForIE(element);
    }
  } else {
    HtmlElement::Attribute* src;
    ScriptTagScanner::ScriptClassification classification =
        script_tag_scanner_.ParseScriptElement(element, &src);
    if (classification == ScriptTagScanner::kJavaScriptModule) {
      // Modules are already deferred by spec, and the deferJs runtime
      // re-executes script bodies via injected inline JS/eval, where
      // import/export are SyntaxErrors; a re-typed src'd module would also
      // be re-fetched as a classic script. Leave module elements alone.
      // No log record: LogJsDisableFilter's only payload is
      // has_pagespeed_no_defer, and logging a module skip there would
      // conflate two distinct skip reasons in log analysis.
      return;
    }
    if (classification == ScriptTagScanner::kJavaScript) {
      // The deferJs runtime re-executes disabled scripts via injected inline
      // JS; if the page's CSP forbids inline scripts, disabling this script
      // would leave it dead in the browser. Back off, matching
      // JsDeferDisabledFilter::ShouldApply().
      if (!CspPermitsInlineScript()) {
        return;
      }
      if (element->FindAttribute(HtmlName::kDataPagespeedNoDefer) ||
          element->FindAttribute(HtmlName::kPagespeedNoDefer)) {
        driver()->log_record()->LogJsDisableFilter(
            RewriteOptions::FilterId(RewriteOptions::kDisableJavascript), true);
        return;
      }

      // Honor disallow.
      if (src != nullptr && src->DecodedValueOrNull() != nullptr) {
        GoogleUrl abs_url(driver()->base_url(), src->DecodedValueOrNull());
        if (abs_url.IsWebValid() &&
            !driver()->options()->IsAllowed(abs_url.Spec())) {
          // No log record: LogJsDisableFilter's only payload is
          // has_pagespeed_no_defer, and logging a disallow skip there would
          // conflate an admin-config skip with an author opt-out (the same
          // conflation the module skip path above avoids).
          return;
        }
      }

      // TODO(rahulbansal): Add a separate bool to track the inline
      // scripts till first external script which aren't deferred.1
      driver()->log_record()->LogJsDisableFilter(
          RewriteOptions::FilterId(RewriteOptions::kDisableJavascript), false);

      // TODO(rahulbansal): Add logging for prioritize scripts
      HtmlElement::Attribute* type = element->FindAttribute(HtmlName::kType);
      if (type != nullptr) {
        type->set_name(driver()->MakeName(HtmlName::kDataPagespeedOrigType));
      }
      // Delete all type attributes if any. Some sites have more than one type
      // attribute(duplicate). Chrome and firefox picks up the first type
      // attribute for the node.
      while (element->DeleteAttribute(HtmlName::kType)) {
      }
      HtmlElement::Attribute* prioritize_attr =
          element->FindAttribute(HtmlName::kDataPagespeedPrioritize);
      if (prioritize_attr != nullptr &&
          driver()->options()->enable_prioritizing_scripts()) {
        element->AddAttribute(driver()->MakeName(HtmlName::kType),
                              "text/prioritypsajs", HtmlElement::DOUBLE_QUOTE);
      } else {
        element->AddAttribute(driver()->MakeName(HtmlName::kType), "text/psajs",
                              HtmlElement::DOUBLE_QUOTE);
      }
      element->AddAttribute(
          driver()->MakeName(HtmlName::kDataPagespeedOrigIndex),
          IntegerToString(index_++), HtmlElement::DOUBLE_QUOTE);
      driver()->set_js_deferral_started();
    }
  }

  HtmlElement::Attribute* onload = element->FindAttribute(HtmlName::kOnload);
  // The replacement onload handler is an inline event-handler attribute
  // whose original is only re-triggered by the deferJs runtime; leave the
  // handler alone when the page's CSP forbids either.
  // After defer_javascript's instance, a handler that is already the
  // replacement was moved by that instance and stays as it is.
  const bool moved_by_earlier_instance =
      after_defer_javascript_ && onload != nullptr &&
      onload->DecodedValueOrNull() != nullptr &&
      StringPiece(onload->DecodedValueOrNull()) == kElementOnloadCode;
  if (onload != nullptr && !moved_by_earlier_instance &&
      CspPermitsInlineScript() && CspPermitsInlineScriptAttribute()) {
    // The onload value can be any script. It's not necessary that it is
    // always javascript. But we don't have any way of identifying it.
    // For now let us assume it is JS, which is the case in majority.
    // TODO(ksimbili): Try fixing not adding non-Js code, if we can.
    // TODO(ksimbili): Call onloads on elements in the same order as they are
    // triggered.
    // See the test file js_defer_onload_in_html.html
    // The moved handler is the element's only data-pagespeed-onload.
    HtmlElement::AttributeList* attrs = element->mutable_attributes();
    for (HtmlElement::AttributeIterator i(attrs->begin()); i != attrs->end();) {
      if (StringCaseEqual(i->name_str(), kPagespeedOnload)) {
        attrs->Erase(&i);
      } else {
        ++i;
      }
    }
    onload->set_name(driver()->MakeName(kPagespeedOnload));
    driver()->AddEscapedAttribute(element, HtmlName::kOnload,
                                  kElementOnloadCode);
    driver()->set_js_deferral_started();
    // TODO(sligocki): Should we add onerror handler here too?
  }
}

void JsDisableFilter::EndElementImpl(HtmlElement* element) {}

void JsDisableFilter::EndDocument() {
  if (!CspPermitsInlineScript()) {
    // The experimental-defer marker is an inline script; the CSP that
    // suppressed script disabling above blocks it as well.
    return;
  }
  InsertJsDeferExperimentalScript();
}

}  // namespace net_instaweb

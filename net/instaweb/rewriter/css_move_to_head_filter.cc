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

#include "net/instaweb/rewriter/public/css_move_to_head_filter.h"

#include "net/instaweb/rewriter/public/css_tag_scanner.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"

namespace {

// Names for Statistics variables.
const char kCssElementsMoved[] = "css_elements_moved";

}  // namespace

namespace net_instaweb {

CssMoveToHeadFilter::CssMoveToHeadFilter(RewriteDriver* driver)
    : CommonFilter(driver),
      move_css_to_head_(
          driver->options()->Enabled(RewriteOptions::kMoveCssToHead)),
      move_css_above_scripts_(
          driver->options()->Enabled(RewriteOptions::kMoveCssAboveScripts)),
      element_is_head_(false),
      parent_scoped_style_(nullptr) {
  Statistics* stats = driver->statistics();
  css_elements_moved_ = stats->GetVariable(kCssElementsMoved);
}

CssMoveToHeadFilter::~CssMoveToHeadFilter() {}

void CssMoveToHeadFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kCssElementsMoved);
}

void CssMoveToHeadFilter::StartDocumentImpl() {
  move_to_element_ = nullptr;
  element_is_head_ = false;
  parent_scoped_style_ = nullptr;
}

void CssMoveToHeadFilter::CharactersImpl(HtmlCharactersNode* characters) {
  HtmlElement* parent = characters->parent();
  if (parent != nullptr && parent->keyword() == HtmlName::kStyle &&
      CssTagScanner::HasParentScopedRule(characters->contents())) {
    parent_scoped_style_ = parent;
  }
}

void CssMoveToHeadFilter::EndElementImpl(HtmlElement* element) {
  HtmlElement::Attribute* href;
  const char* media;
  switch (element->keyword()) {
    case HtmlName::kHead:
    case HtmlName::kScript:
    case HtmlName::kStyle:
    case HtmlName::kLink:
      if (NearestTemplateAncestor(element) != nullptr) {
        // Template content is inert, and a declarative shadow root's styles
        // apply only inside that shadow tree. Nothing in it is moved out
        // (styles around it still move: it is no barrier), and a <script>
        // or </head> in it is no anchor to move page styles to.
        return;
      }
      break;
    default:
      return;
  }
  // Content of a <noscript>, <noembed> or <noframes> may be read as text by
  // browsers: nothing is moved out of it, and a </head> or <script> in it is
  // no anchor to move page styles to.
  const bool in_literal = IsInsideSometimesLiteralElement(element);
  if (move_to_element_ == nullptr) {
    // We record the first we see, either </head> or <script>. That will be
    // the anchor for where to move all styles.
    if (in_literal) {
      return;
    }
    if (move_css_to_head_ && element->keyword() == HtmlName::kHead) {
      move_to_element_ = element;
      element_is_head_ = true;
    } else if (move_css_above_scripts_ &&
               element->keyword() == HtmlName::kScript) {
      move_to_element_ = element;
      element_is_head_ = false;
    }
  } else if (element->keyword() == HtmlName::kStyle ||
             CssTagScanner::ParseCssElement(element, &href, &media)) {
    if (in_literal || (element->keyword() == HtmlName::kStyle &&
                       (element->FindAttribute(HtmlName::kScoped) != nullptr ||
                        element == parent_scoped_style_))) {
      // Do not move anything out of a <noscript>, <noembed> or <noframes>
      // element, and do not move <style scoped> elements or a <style>
      // holding an @scope rule without a scope-start selector (that rule
      // styles only the subtree of the style's parent; moved, it would
      // style the whole page). These act as a barrier preventing subsequent
      // styles from moving to head: moved above such a style, they would
      // change order with its other rules.
      // A <link> to a parent-scoped stylesheet cannot be told apart here,
      // since its content is not known yet; it is moved like any other.
      move_to_element_ = nullptr;
    } else {
      // MoveCurrent* methods will check that that we are allowed to move these
      // elements into the approriate places. Only a style that was moved is
      // counted.
      const bool moved = element_is_head_
                             // Move styles to end of head.
                             ? driver()->MoveCurrentInto(move_to_element_)
                             // Move styles directly before that first script.
                             : driver()->MoveCurrentBefore(move_to_element_);
      if (moved) {
        css_elements_moved_->Add(1);
      }
    }
  }
}

}  // namespace net_instaweb

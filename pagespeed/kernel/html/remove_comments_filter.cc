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

#include "pagespeed/kernel/html/remove_comments_filter.h"

#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/html_parse.h"

namespace net_instaweb {

RemoveCommentsFilter::~RemoveCommentsFilter() {}

namespace {

// Whether node is inside a <noscript>, <noembed> or <noframes>, whose
// content browsers may read as text (as CommonFilter does for scripts and
// styles).  An SVG or MathML element of those names has no keyword.
bool IsInsideTextInBrowsersElement(const HtmlNode* node) {
  for (const HtmlElement* ancestor = node->parent(); ancestor != nullptr;
       ancestor = ancestor->parent()) {
    switch (ancestor->keyword()) {
      case HtmlName::kNoembed:
      case HtmlName::kNoframes:
      case HtmlName::kNoscript:
        return true;
      default:
        break;
    }
  }
  return false;
}

}  // namespace

void RemoveCommentsFilter::Comment(HtmlCommentNode* comment) {
  // Browsers may read a comment inside a <noscript>, <noembed> or
  // <noframes> as part of the element's text, so it is kept as written.
  if (IsInsideTextInBrowsersElement(comment)) {
    return;
  }
  if ((options_ == nullptr) ||
      !options_->IsRetainedComment(comment->contents())) {
    html_parse_->DeleteNode(comment);
  }
}

RemoveCommentsFilter::OptionsInterface::~OptionsInterface() {}

}  // namespace net_instaweb

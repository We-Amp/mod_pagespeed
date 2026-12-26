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

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_SCAN_FILTER_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_SCAN_FILTER_H_

#include <vector>

#include "net/instaweb/rewriter/public/integrity_pins.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/empty_html_filter.h"
#include "pagespeed/kernel/html/html_element.h"

namespace net_instaweb {

class HtmlCdataNode;
class HtmlCharactersNode;
class HtmlCommentNode;
class HtmlDirectiveNode;
class HtmlElement;
class HtmlIEDirectiveNode;
class RewriteDriver;

// Filter that is run before any other, to help track base-tag usage and
// changes to help identify and deal conservatively with situation where HTML
// files update the base-tag more than once or use the base-tag prior to it
// being changed.  Such situations are not well-defined and what we want to
// do is avoid rewriting any resources whose interpretation might be hard
// to predict due to browser differences.
class ScanFilter : public EmptyHtmlFilter {
 public:
  explicit ScanFilter(RewriteDriver* driver);
  ~ScanFilter() override;

  void StartDocument() override;
  void StartElement(HtmlElement* element) override;
  void EndElement(HtmlElement* element) override;
  void Cdata(HtmlCdataNode* cdata) override;
  void Comment(HtmlCommentNode* comment) override;
  void IEDirective(HtmlIEDirectiveNode* directive) override;
  void Characters(HtmlCharactersNode* characters) override;
  void Directive(HtmlDirectiveNode* directive) override;
  void Flush() override;

  const char* Name() const override { return "Scan"; }

 private:
  // Splits a (possibly comma-coalesced) Content-Security-Policy value
  // into its constituent serialized policies and adds each to the
  // driver's CSP context.
  void AddCspPolicies(StringPiece value);
  void LatchHydratedDocument();
  // Tells the driver which images are in a <picture> that opted out.
  void NotePictureOptOut(HtmlElement* element);
  // Marks the page's base URL as not known once the parser passes the rest
  // of the page through (see HtmlParse::passing_through() and
  // hidden_end_tag_seen()).  Called at the end of each flush window.
  void NoteHiddenEndTag();

  RewriteDriver* driver_;
  bool seen_any_nodes_;
  bool seen_refs_;
  bool seen_base_;
  bool seen_plaintext_ = false;  // an HTML <plaintext> start tag was seen
  // Which <base> browsers may drop or move (see BaseOrderTracker).
  BaseOrderTracker base_order_;
  // The current <base> may be the page's (checked again at its end tag).
  bool base_is_candidate_ = false;
  // The last bytes of text passed through, see Characters().
  GoogleString pass_through_tail_;
  bool seen_meta_tag_charset_;
  bool detect_hydration_ = false;
  // The current <picture>, or an <img> in it, asks not to be transformed.
  bool picture_opted_out_ = false;
  // The <source> elements of the current <picture> in this flush window.
  std::vector<const HtmlElement*> picture_sources_;
  IntegrityPageScanner integrity_scanner_;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_SCAN_FILTER_H_

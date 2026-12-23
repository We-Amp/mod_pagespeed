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

#include "net/instaweb/rewriter/public/scan_filter.h"

#include <memory>

#include "net/instaweb/rewriter/public/common_filter.h"
#include "net/instaweb/rewriter/public/csp.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/hydration_signals.h"
#include "net/instaweb/rewriter/public/resource_tag_scanner.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

ScanFilter::ScanFilter(RewriteDriver* driver)
    : driver_(driver), integrity_scanner_(driver) {}

ScanFilter::~ScanFilter() {}

void ScanFilter::StartDocument() {
  // TODO(jmarantz): consider having rewrite_driver access the url in this
  // class, rather than poking it into rewrite_driver.
  seen_any_nodes_ = false;
  seen_refs_ = false;
  seen_base_ = false;
  seen_plaintext_ = false;
  base_order_.Reset();
  base_is_candidate_ = false;
  seen_meta_tag_charset_ = false;
  pass_through_tail_.clear();

  // Set the driver's containing charset to whatever the headers set it to; if
  // they don't set it to anything, blank the driver's so we know it's not set.
  const ResponseHeaders* headers = driver_->response_headers();
  driver_->set_containing_charset(
      headers == nullptr ? "" : headers->DetermineCharset());
  driver_->set_document_bom_charset("");
  integrity_scanner_.StartDocument();

  picture_opted_out_ = false;
  picture_sources_.clear();
  detect_hydration_ = driver_->options()->detect_hydrated_pages();
  if (detect_hydration_ && headers != nullptr &&
      HydrationSignalInHeaders(*headers)) {
    LatchHydratedDocument();
  }

  driver_->ClearCspPolicies();
  if (driver_->options()->honor_csp() && headers != nullptr) {
    ConstStringStarVector values;
    if (headers->Lookup(HttpAttributes::kContentSecurityPolicy, &values)) {
      for (const GoogleString* policy : values) {
        AddCspPolicies(*policy);
      }
    }
  }
  if (driver_->options()->honor_csp()) {
    for (const GoogleString& policy : driver_->server_csp_headers()) {
      AddCspPolicies(policy);
    }
  }
}

void ScanFilter::LatchHydratedDocument() {
  driver_->set_is_hydrated_document();
  // The latch is one way, so the rest of the document needs no more checks.
  detect_hydration_ = false;
}

void ScanFilter::AddCspPolicies(StringPiece value) {
  // Multiple CSP header lines may be coalesced into a single
  // comma-separated header value. A comma cannot occur inside a
  // serialized policy, so split on it and enforce each segment as a
  // separate policy; parsing the coalesced value as one policy would
  // corrupt the directives around the comma.
  StringPieceVector policies;
  SplitStringPieceToVector(value, ",", &policies, true);
  for (StringPiece policy : policies) {
    driver_->AddCspPolicy(CspPolicy::Parse(policy));
  }
}

void ScanFilter::NoteHiddenEndTag() {
  // Once the parser passes the rest of the page through as text, that text
  // may hold a <base> that browsers use and the parser does not see, so the
  // page's base URL is not known.  This covers a noscript, noembed or
  // noframes element that browsers end at an end tag the parser reads as
  // something else (in a comment, say; see HtmlParse::hidden_end_tag_seen()),
  // where also what a browser that runs no scripts reads in a noscript may
  // hold one, and every other point where the parser passes the rest through.
  // The parser switches as soon as it reads that point, and this runs at the
  // end of each flush window, after ScanFilter has seen all of its events and
  // before any other filter rewrites it.  A <base> adopted in that window
  // comes before the point (no element follows it).  Once a <base> has been
  // adopted, the base URL is kept, as on any other page.
  if (!seen_base_ &&
      (driver_->passing_through() || driver_->hidden_end_tag_seen())) {
    driver_->set_other_base_problem();
  }
}

void ScanFilter::Cdata(HtmlCdataNode* cdata) { seen_any_nodes_ = true; }

void ScanFilter::Comment(HtmlCommentNode* comment) {
  seen_any_nodes_ = true;
  if (detect_hydration_ && HydrationSignalInComment(comment->contents())) {
    LatchHydratedDocument();
  }
}

void ScanFilter::IEDirective(HtmlIEDirectiveNode* directive) {
  seen_any_nodes_ = true;
}

void ScanFilter::Directive(HtmlDirectiveNode* directive) {
  seen_any_nodes_ = true;
}

void ScanFilter::Characters(HtmlCharactersNode* characters) {
  // Check for a BOM at the start of the document. All other event handlers
  // set the flag to false without using it, so if it's true on entry then
  // this must be the first event.
  if (!seen_any_nodes_) {
    StringPiece charset = GetCharsetForBom(characters->contents());
    driver_->set_document_bom_charset(charset);
    if (!charset.empty() && driver_->containing_charset().empty()) {
      driver_->set_containing_charset(charset);
    }
  }
  seen_any_nodes_ = true;  // ignore any subsequent BOMs.
  integrity_scanner_.Characters(*characters);
  // Text the parser passes through may hold a <frameset> start tag, which
  // may drop the page's <base> in browsers (see BaseOrderTracker); without a
  // <base>, NoteHiddenEndTag() already leaves the base URL not known. The
  // tail of the previous text keeps a tag split between two nodes.
  if (seen_base_ && driver_->passing_through()) {
    GoogleString text = StrCat(pass_through_tail_, characters->contents());
    if (FindIgnoreCase(text, "<frameset") != StringPiece::npos) {
      driver_->set_other_base_problem();
    }
    const size_t keep = sizeof("<frameset") - 2;
    pass_through_tail_ =
        text.size() > keep ? text.substr(text.size() - keep) : text;
  }
  if (detect_hydration_ && characters->parent() != nullptr &&
      characters->parent()->keyword() == HtmlName::kScript &&
      HydrationSignalInInlineScript(characters->contents())) {
    LatchHydratedDocument();
  }
}

void ScanFilter::NotePictureOptOut(HtmlElement* element) {
  const HtmlName::Keyword keyword = element->keyword();
  if (keyword == HtmlName::kPicture) {
    picture_opted_out_ = false;
    picture_sources_.clear();
  } else if ((keyword != HtmlName::kImg && keyword != HtmlName::kSource) ||
             element->parent() == nullptr ||
             element->parent()->keyword() != HtmlName::kPicture) {
    // Only an <img> or a <source> names images of a picture, and only as a
    // direct child of the <picture>: a <source> can also be in <video>.
    return;
  }
  const bool marked =
      element->HasAttribute(HtmlName::kDataPagespeedNoTransform) ||
      element->HasAttribute(HtmlName::kPagespeedNoTransform);
  if (keyword == HtmlName::kSource) {
    picture_sources_.push_back(element);
    if (marked || picture_opted_out_) {
      driver_->set_images_opted_out(element);
    }
    return;
  }
  if (marked) {
    picture_opted_out_ = true;
    // The <img> comes after its sources.
    for (const HtmlElement* source : picture_sources_) {
      driver_->set_images_opted_out(source);
    }
  }
  if (picture_opted_out_ && keyword == HtmlName::kImg) {
    driver_->set_images_opted_out(element);
  }
}

void ScanFilter::StartElement(HtmlElement* element) {
  seen_any_nodes_ = true;
  if (driver_->options()->rewrite_picture_sources()) {
    NotePictureOptOut(element);
  }
  integrity_scanner_.StartElement(element);
  if (detect_hydration_ && HydrationSignalInElement(*element)) {
    LatchHydratedDocument();
  }
  // A browser reads everything after an HTML <plaintext> start tag as text,
  // up to the end of the input.  (An SVG or MathML one has no keyword.)
  if (element->keyword() == HtmlName::kPlaintext) {
    seen_plaintext_ = true;
  }
  // A <frameset> after the page's <base> may drop it in browsers that act on
  // the <frameset>, and a <base> this parser reads as SVG or MathML may be
  // HTML to them; see BaseOrderTracker.
  if (base_order_.NoteStartTag(element)) {
    driver_->InsertDebugComment(
        "A frameset may drop the page's base, proceeding conservatively.",
        element);
    driver_->set_other_base_problem();
  } else if (base_order_.ForeignBaseIsUnknown(element)) {
    driver_->InsertDebugComment(
        "A base in SVG or MathML after a table, select or frameset may be the "
        "page's base, proceeding conservatively.",
        element);
    driver_->set_other_base_problem();
  }
  // <base>
  if (element->keyword() == HtmlName::kBase) {
    base_is_candidate_ = false;
    // Browsers ignore some <base> elements; see
    // CommonFilter::BrowsersIgnoreBase.
    if (seen_plaintext_ || CommonFilter::BrowsersIgnoreBase(element)) {
      // Inside a <template> a <base> is never the page's. Inside a <noscript>,
      // <noembed> or <noframes>, or after a <plaintext>, it is not either, but
      // a browser may still see it as the page's: one that runs no scripts
      // (to which a <plaintext> inside a <noscript> is an element), or one
      // that ends that element at a point this parser does not. So the
      // page's base URL is not known, and URLs are not made relative to it.
      // Like a late <base>, this affects only what the rewriter has not yet
      // written: a <base> in a later flush window does not change the URLs
      // of earlier windows.
      // This includes a <base> this parser sees inside a <template> that is
      // itself inside a <noscript>, as in <noscript><template></noscript>
      // <base>: a browser that runs scripts ends the <noscript> at that end
      // tag (its content is text) and uses the <base>.
      if ((seen_plaintext_ ||
           CommonFilter::IsInsideSometimesLiteralElement(element)) &&
          element->FindAttribute(HtmlName::kHref) != nullptr) {
        driver_->InsertDebugComment(
            seen_plaintext_
                ? "A base after a plaintext element may be the page's base, "
                  "proceeding conservatively."
                : "A base inside a noscript, noembed or noframes element may "
                  "be the page's base, proceeding conservatively.",
            element);
        driver_->set_other_base_problem();
      }
      return;
    }
    // After a <table>, <select> or <frameset> start tag, browsers may drop
    // or move a <base>, or close an element this parser keeps open; see
    // BaseOrderTracker. Unless the page's <base> came before all of them,
    // whether this one is the page's is not known, so neither is the page's
    // base URL.
    const BaseOrderTracker::Verdict verdict = base_order_.Classify();
    if (verdict != BaseOrderTracker::Verdict::kCandidate) {
      if (verdict == BaseOrderTracker::Verdict::kUnknown &&
          element->FindAttribute(HtmlName::kHref) != nullptr) {
        driver_->InsertDebugComment(
            "A base after a table, select or frameset may not be the page's "
            "base, proceeding conservatively.",
            element);
        driver_->set_other_base_problem();
      }
      return;
    }
    base_is_candidate_ = true;
    HtmlElement::Attribute* href = element->FindAttribute(HtmlName::kHref);
    // See http://www.whatwg.org/specs/web-apps/current-work/multipage
    // /semantics.html#the-base-element
    //
    if (href != nullptr) {
      if (href->DecodedValueOrNull() == nullptr) {
        // Can't decode base well, so give up on using.
        driver_->set_other_base_problem();
        return;
      }

      // A CSP base-uri directive governs whether the browser honors this
      // <base>. We cannot reliably reconstruct the previous_origin needed to
      // evaluate an arbitrary base-uri source list against this specific
      // <base href>, so in general we stay conservative and bail. The one
      // case we can prove without previous_origin is a base-uri that matches
      // nothing (e.g. base-uri 'none'): there the browser ignores every
      // <base> element, so the tag cannot affect relative-URL resolution.
      // We then treat it as inert --- skipping it entirely, exactly as the
      // browser does --- and let rewriting proceed instead of bailing.
      if (driver_->content_security_policy().HasDirective(
              CspDirective::kBaseUri)) {
        if (driver_->content_security_policy().IsBaseNeutralizedByCsp()) {
          driver_->InsertDebugComment(
              "CSP base-uri neutralizes this base (the browser ignores it), "
              "so it is treated as inert and rewriting proceeds.",
              element);
          return;
        }
        driver_->InsertDebugComment(
            "Unable to check safety of a base with CSP base-uri, "
            "proceeding conservatively.",
            element);
        driver_->set_other_base_problem();
        return;
      }

      // Don't adopt a base longer than any URL we would produce ourselves.
      if (static_cast<int>(StringPiece(href->DecodedValueOrNull()).size()) >
          driver_->options()->max_url_size()) {
        driver_->InsertDebugComment(
            "The base URL is too long, proceeding conservatively.", element);
        driver_->set_other_base_problem();
        return;
      }

      // TODO(jmarantz): consider having rewrite_driver access the url in this
      // class, rather than poking it into rewrite_driver.
      GoogleString new_base = href->DecodedValueOrNull();
      driver_->options()->domain_lawyer()->AddProxySuffix(driver_->google_url(),
                                                          &new_base);
      driver_->SetBaseUrlIfUnset(new_base);
      base_order_.NoteAdopted();
      seen_base_ = true;
      if (seen_refs_) {
        driver_->set_refs_before_base();
      }
    }
    // TODO(jmarantz): handle base targets in addition to hrefs.
  } else {
    resource_tag_scanner::UrlCategoryVector attributes;
    resource_tag_scanner::ScanElement(element, driver_->options(), &attributes);
    for (auto& attribute : attributes) {
      // Don't count <html manifest=...> as a ref for the purpose of determining
      // if there are refs before base.  It's also important not to count <head
      // profile=...> but ScanElement skips that.
      if (!seen_refs_ && !seen_base_ &&
          !(element->keyword() == HtmlName::kHtml &&
            attribute.url->keyword() == HtmlName::kManifest)) {
        seen_refs_ = true;
      }
    }
  }

  if (driver_->options()->honor_csp() &&
      element->keyword() == HtmlName::kMeta) {
    // Note:
    // https://html.spec.whatwg.org/multipage/semantics.html#attr-meta-http-equiv-content-security-policy
    // requires us to check whether the meta element is a child of a <head>.
    // We cannot do it reliably since we don't do full HTML5 parsing (complete
    // with inventing missing nodes), so we conservatively assume that the
    // policy applies.
    const char* equiv = element->AttributeValue(HtmlName::kHttpEquiv);
    const char* content = element->AttributeValue(HtmlName::kContent);
    if (equiv && content &&
        StringCaseEqual(equiv, HttpAttributes::kContentSecurityPolicy) &&
        !StringPiece(content).empty()) {
      // A meta tag carries a single serialized policy per the HTML spec,
      // but commas cannot occur inside one either, so splitting here as
      // well is safe and strictly conservative (it can only tighten).
      AddCspPolicies(content);
    }
  }

  // Get/set the charset of the containing HTML page.
  // HTTP1.1 says the default charset is ISO-8859-1 but as the W3C says (in
  // http://www.w3.org/International/O-HTTP-charset.en.php) not many browsers
  // actually do this so we default to "" instead so that we can tell if it
  // has been set. The following logic is taken from
  // http://www.whatwg.org/specs/web-apps/current-work/multipage/parsing.html#
  // determining-the-character-encoding:
  // 1. If the UA specifies an encoding, use that (not relevant to us).
  // 2. If the transport layer specifies an encoding, use that.
  //    Implemented by using the charset from any Content-Type header.
  // 3. If there is a BOM at the start of the file, use the relevant encoding.
  // 4. If there is a meta tag in the HTML, use the encoding specified if any.
  // 5. There are various other heuristics listed which are not implemented.
  // 6. Otherwise, use no charset or default to something "sensible".
  if (!seen_meta_tag_charset_ && driver_->containing_charset().empty() &&
      element->keyword() == HtmlName::kMeta) {
    GoogleString content, mime_type, charset;
    if (CommonFilter::ExtractMetaTagDetails(*element, nullptr, &content,
                                            &mime_type, &charset)) {
      if (!charset.empty()) {
        driver_->set_containing_charset(charset);
        seen_meta_tag_charset_ = true;
      }
    }
  }
}

void ScanFilter::EndElement(HtmlElement* element) {
  integrity_scanner_.EndElement(element);
  if (element->keyword() == HtmlName::kBase && base_is_candidate_ &&
      !driver_->options()->domain_lawyer()->proxy_suffix().empty()) {
    HtmlElement::Attribute* href = element->FindAttribute(HtmlName::kHref);
    if (href != nullptr) {
      href->SetValue(driver_->base_url().AllExceptQuery());
    }
  }
}

void ScanFilter::Flush() {
  // The elements do not outlive the window.
  picture_sources_.clear();
  NoteHiddenEndTag();
  driver_->server_context()->rewrite_stats()->num_flushes()->Add(1);
}

}  // namespace net_instaweb

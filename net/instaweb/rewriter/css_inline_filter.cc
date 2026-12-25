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

#include "net/instaweb/rewriter/public/css_inline_filter.h"

#include "base/logging.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/css_tag_scanner.h"
#include "net/instaweb/rewriter/public/css_util.h"
#include "net/instaweb/rewriter/public/inline_rewrite_context.h"
#include "net/instaweb/rewriter/public/inline_style_util.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/inline_style_text.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/util/gzip_inflater.h"

namespace net_instaweb {

class MessageHandler;

const char CssInlineFilter::kNumCssInlined[] = "num_css_inlined";

class CssInlineFilter::Context : public InlineRewriteContext {
 public:
  Context(CssInlineFilter* filter, const GoogleUrl& base_url,
          HtmlElement* element, HtmlElement::Attribute* src)
      : InlineRewriteContext(filter, element, src), filter_(filter) {
    base_url_.Reset(base_url);
    const char* charset = element->AttributeValue(HtmlName::kCharset);
    if (charset != nullptr) {
      attrs_charset_ = GoogleString(charset);
    }
    // Taken now, while the page is parsed: the cache key and the decision in
    // ShouldInline() are both made later and must see the same page charset.
    filter->driver()->containing_charset().CopyToString(&htmls_charset_);
    // Likewise how CSS may be written into this document.
    mode_ = InlineStyleModeForDocument(filter->driver(), filter->meta_charset_);
  }

  bool ShouldInline(const ResourcePtr& resource,
                    GoogleString* reason) const override {
    return filter_->ShouldInline(resource, attrs_charset_, htmls_charset_,
                                 mode_, reason);
  }

  // ShouldInline() depends on the charsets of the page and of the <link>
  // element, not only on the stylesheet, so pages that differ in either must
  // not share a metadata cache entry. Both values are page text, so they enter
  // the key as a hash. The decision also depends on the mode (and on the
  // rules of InlineStyleText, through their version).
  GoogleString CacheKeySuffix() const override {
    GoogleString charsets =
        StrCat(htmls_charset_, "/", attrs_charset_, "/",
               kInlineStyleScanVersion, InlineStyleModeKey(mode_));
    LowerString(&charsets);
    return FindServerContext()->lock_hasher()->Hash(charsets);
  }

  bool PolicyPermitsRendering() const override {
    return Driver()->content_security_policy().PermitsInlineStyle();
  }

  void RenderInline(const ResourcePtr& resource, const StringPiece& text,
                    HtmlElement* element) override {
    filter_->RenderInline(resource, *(output_partition(0)), base_url_, text,
                          mode_, element);
  }

  ResourcePtr CreateResource(const char* url, bool* is_authorized) override {
    return filter_->CreateResource(url, is_authorized);
  }

  const char* id() const override { return filter_->id_; }
  RewriteDriver::InputRole InputRole() const override {
    return RewriteDriver::InputRole::kStyle;
  }

 private:
  CssInlineFilter* filter_;
  GoogleUrl base_url_;
  GoogleString attrs_charset_;
  GoogleString htmls_charset_;
  InlineStyleMode mode_;

  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
};

CssInlineFilter::CssInlineFilter(RewriteDriver* driver)
    : CommonFilter(driver),
      id_(RewriteOptions::kCssInlineId),
      size_threshold_bytes_(driver->options()->css_inline_max_bytes()),
      in_body_(false) {
  Statistics* stats = server_context()->statistics();
  num_css_inlined_ = stats->GetVariable(kNumCssInlined);
}

void CssInlineFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kNumCssInlined);
}

void CssInlineFilter::StartDocumentImpl() {
  in_body_ = false;
  meta_charset_.Clear();
}

CssInlineFilter::~CssInlineFilter() {}

void CssInlineFilter::StartElementImpl(HtmlElement* element) {
  meta_charset_.NoteElement(*element);
  if (element->keyword() == HtmlName::kBody) {
    in_body_ = true;
  }
}

void CssInlineFilter::EndElementImpl(HtmlElement* element) {
  // Don't inline if the CSS element is under <noscript>.
  if (noscript_element() != nullptr) {
    return;
  }

  HtmlElement::Attribute* href = nullptr;
  const char* media = nullptr;
  if (CssTagScanner::ParseCssElement(element, &href, &media) &&
      !driver()->HasChildrenInFlushWindow(element)) {
    if (driver()->is_amp_document()) {
      // Don't inline into AMP documents. Those do permit font loading CSS,
      // which we could in principle inline, but they also restrict the document
      // to a single <style> tag, and we don't really have a good way of
      // coordinating everything into that.
      driver()->InsertDebugComment(
          "CSS inlining not supported by PageSpeed for AMP documents", element);
      return;
    }

    // Inlining copies integrity= onto a <style> element, where browsers
    // ignore it, so the check the author asked for would silently stop
    // happening. Leave the link alone.
    if (ScriptTagScanner::HasIntegrityAttribute(element)) {
      driver()->InsertDebugComment(
          "CSS not inlined because of the integrity attribute", element);
      return;
    }

    // A disabled stylesheet does not apply until a script enables it, and
    // <style> has no disabled attribute: once inlined, it would always apply.
    if (element->FindAttribute(HtmlName::kDisabled) != nullptr) {
      driver()->InsertDebugComment(
          "CSS not inlined because of the disabled attribute", element);
      return;
    }

    // Only inline if the media type affects "screen".  We don't inline other
    // types since they're very unlikely to change the initial page view, and
    // inlining them would actually slow down the 99% case of "screen".
    if (!css_util::CanMediaAffectScreen(media)) {
      driver()->InsertDebugComment(
          "CSS not inlined because media does not match screen", element);
      return;
    }

    // Dont inline if style <link> element is in html body
    // with pedantic filter enabled AND
    // move_css_to_head is not enabled.
    // This is to maintain w3c validation since style element is
    // not recommended in html body. Issue fix #1153.
    if (in_body_ && driver()->options()->Enabled(RewriteOptions::kPedantic) &&
        !driver()->options()->Enabled(RewriteOptions::kMoveCssToHead)) {
      driver()->InsertDebugComment(
          "CSS not inlined because style link element in html body", element);
      return;
    }

    // StartInlining() transfers possession of ctx to RewriteDriver or
    // deletes it on failure.
    Context* ctx = new Context(this, base_url(), element, href);
    ctx->StartInlining();
  }
}

ResourcePtr CssInlineFilter::CreateResource(const char* url,
                                            bool* is_authorized) {
  return CreateInputResource(url, RewriteDriver::InputRole::kStyle,
                             is_authorized);
}

bool CssInlineFilter::ShouldInline(const ResourcePtr& resource,
                                   const StringPiece& attrs_charset,
                                   const StringPiece& htmls_charset,
                                   InlineStyleMode mode,
                                   GoogleString* reason) const {
  StringPiece contents(resource->ExtractUncompressedContents());
  // If the contents are bigger than our threshold, don't inline. The text
  // written is never shorter than the contents, so check those first.
  auto too_big = [this, reason]() {
    *reason = StrCat("CSS not inlined since it's bigger than ",
                     Integer64ToString(size_threshold_bytes_), " bytes");
    return false;
  };
  if (contents.size() > size_threshold_bytes_) {
    return too_big();
  }
  // Nor if browsers may not use it as a stylesheet.
  if (!RewriteFilter::IsServedAsCss(*resource.get())) {
    *reason = "CSS not inlined because of its content type";
    return false;
  }
  // Not if the contents could not be written into a <style> element of this
  // document. The text is prepared again at render time, from the final
  // bytes; here it decides, and gives the size that is written.
  InlineStyleText prepared;
  const bool can_write =
      InlineStyleText::Prepare(contents, mode, &prepared, nullptr);
  if (can_write && prepared.text().size() > size_threshold_bytes_) {
    return too_big();
  }
  // Also don't inline if it looks gzipped.
  if (GzipInflater::HasGzipMagicBytes(contents)) {
    *reason = "CSS not inlined because it appears to be gzip-encoded";
    return false;
  }
  if (!can_write) {
    *reason = contents.find('<') != StringPiece::npos
                  ? "CSS not inlined since it contains a less-than sign"
                  : "CSS not inlined since it could be read as markup";
    return false;
  }

  // If the charset is incompatible with the HTML's, we may not be able to
  // inline.
  GoogleString css_charset = RewriteFilter::GetCharsetForStylesheet(
      resource.get(), attrs_charset, htmls_charset);
  if (!StringCaseEqual(htmls_charset, css_charset)) {
    // Check if everything is in <= 127 range, we may still be able to
    // inline if it keeps to the ASCII subset (also potentially dropping the
    // BOM, since we'll strip it anyway).
    StringPiece contents = resource->ExtractUncompressedContents();
    StringPiece clean_contents(contents);
    StripUtf8Bom(&clean_contents);

    bool has_non_ascii = false;
    for (char ch : clean_contents) {
      if (static_cast<unsigned char>(ch) >= 0x80) {
        has_non_ascii = true;
        break;
      }
    }

    if (has_non_ascii) {
      *reason = StrCat(
          "CSS not inlined due to apparent charset incompatibility;"
          " we think the HTML is ",
          htmls_charset, " while the CSS is ", css_charset);
      return false;
    }
  }

  return true;
}

void CssInlineFilter::RenderInline(const ResourcePtr& resource,
                                   const CachedResult& /* cached */,
                                   const GoogleUrl& base_url,
                                   const StringPiece& contents,
                                   InlineStyleMode mode, HtmlElement* element) {
  MessageHandler* message_handler = driver()->message_handler();

  // Absolutify the URLs in the CSS -- relative URLs will break otherwise.
  // Note that we have to do this at rendering stage, since the same stylesheet
  // may be included from HTML in different directories.
  // TODO(jmarantz): fix bug 295:  domain-rewrite & shard here.
  StringPiece clean_contents(contents);
  StripUtf8Bom(&clean_contents);
  GoogleString rewritten_contents;
  StringWriter writer(&rewritten_contents);
  GoogleUrl resource_url(resource->url());
  bool resolved_ok = true;
  switch (driver()->ResolveCssUrls(resource_url, base_url.Spec(),
                                   clean_contents, &writer, message_handler)) {
    case RewriteDriver::kNoResolutionNeeded:
      // We don't need to absolutify URLs if input directory is same as base.
      if (!writer.Write(clean_contents, message_handler)) {
        resolved_ok = false;
      }
      break;
    case RewriteDriver::kWriteFailed:
      resolved_ok = false;
      break;
    case RewriteDriver::kSuccess:
      break;
  }

  if (!resolved_ok) {
    return;
  }

  // The bytes written are the final ones, after URL resolution, whatever the
  // cache held.
  InlineStyleText prepared;
  if (!InlineStyleText::Prepare(rewritten_contents, mode, &prepared, nullptr)) {
    driver()->InsertDebugComment(
        "CSS not inlined since it contains a less-than sign", element);
    return;
  }

  // Inline the CSS.
  HtmlElement* style_element =
      driver()->NewElement(element->parent(), HtmlName::kStyle);
  if (!driver()->ReplaceNode(element, style_element)) {
    DCHECK(false) << "!driver()->ReplaceNode(element, style_element)";
    return;
  }
  AppendInlineStyleText(driver(), style_element, prepared);

  // Copy over most attributes from the original link, discarding those that
  // we convert (href, rel), and dropping those that are irrelevant (type).
  const HtmlElement::AttributeList& attrs = element->attributes();
  for (const auto& attr : attrs) {
    switch (attr.keyword()) {
      case HtmlName::kHref:
      case HtmlName::kRel:
      case HtmlName::kType:
        break;
      default:
        style_element->AddAttribute(attr);
        break;
    }
  }
  if (driver()->options()->Enabled(RewriteOptions::kComputeCriticalCss)) {
    // If compute_critical_css is enabled, add 'href' attribute to the style
    // node.
    //
    // compute_critical_css was used only for a google-internal system for
    // computing critical css with a headless browser and storing it in pcache.
    // It is never enabled for user requests.
    //
    // Computing critical css needs this url to store the critical
    // css in the map.
    driver()->AddAttribute(style_element, HtmlName::kDataPagespeedHref,
                           resource_url.Spec());
  }
  num_css_inlined_->Add(1);
}

}  // namespace net_instaweb

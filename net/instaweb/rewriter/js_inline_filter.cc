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

#include "net/instaweb/rewriter/public/js_inline_filter.h"

#include "base/logging.h"
#include "net/instaweb/rewriter/public/inline_rewrite_context.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/util/gzip_inflater.h"

namespace net_instaweb {

namespace {

// Elements whose content a browser reads as text that runs up to the
// element's end tag. An inlined script can sit inside any of them (for
// <script> itself, always), so its text must not contain such an end tag.
const char* const kTextElementNames[] = {
    "script", "noscript", "noembed", "noframes", "textarea",
    "title",  "style",    "iframe",  "xmp",
};

// Copies contents to *out, writing the first letter of each "</name" (for
// the names above, in any case) and of each "<script" as a \uNNNN escape;
// see RenderInline for why that keeps the script's meaning. Returns whether
// anything was escaped.
bool EscapeTextElementTags(StringPiece contents, GoogleString* out) {
  static const char kHex[] = "0123456789abcdef";
  bool escaped = false;
  out->clear();
  out->reserve(contents.size());
  for (size_t i = 0; i < contents.size(); ++i) {
    out->push_back(contents[i]);
    if (contents[i] != '<') {
      continue;
    }
    size_t letter = i + 1;
    const bool end_tag = letter < contents.size() && contents[letter] == '/';
    if (end_tag) {
      ++letter;
    }
    const StringPiece rest = contents.substr(letter);
    for (const char* name : kTextElementNames) {
      if ((end_tag || StringPiece(name) == "script") &&
          StringCaseStartsWith(rest, name)) {
        if (end_tag) {
          out->push_back('/');
        }
        const unsigned char ch = static_cast<unsigned char>(contents[letter]);
        out->append("\\u00");
        out->push_back(kHex[ch >> 4]);
        out->push_back(kHex[ch & 0xf]);
        i = letter;
        escaped = true;
        break;
      }
    }
  }
  return escaped;
}

}  // namespace

const char JsInlineFilter::kNumJsInlined[] = "num_js_inlined";

class JsInlineFilter::Context : public InlineRewriteContext {
 public:
  Context(JsInlineFilter* filter, HtmlElement* element,
          HtmlElement::Attribute* src)
      : InlineRewriteContext(filter, element, src), filter_(filter) {
    const char* charset = element->AttributeValue(HtmlName::kCharset);
    if (charset != nullptr) {
      attrs_charset_ = GoogleString(charset);
    }
    // Taken now, while the page is parsed: the cache key and the decision in
    // ShouldInline() are both made later and must see the same page charset.
    filter->driver()->containing_charset().CopyToString(&htmls_charset_);
  }

  bool ShouldInline(const ResourcePtr& resource,
                    GoogleString* reason) const override {
    return filter_->ShouldInline(resource, attrs_charset_, htmls_charset_,
                                 reason);
  }

  void RenderInline(const ResourcePtr& resource, const StringPiece& text,
                    HtmlElement* element) override {
    filter_->RenderInline(resource, text, element);
  }

  const char* id() const override {
    return RewriteOptions::kJavascriptInlineId;
  }

  // ShouldInline() depends on the charsets of the page and of the <script>
  // element, not only on the script, so pages that differ in either must not
  // share a metadata cache entry. Both values are page text, so they enter
  // the key as a hash.
  GoogleString CacheKeySuffix() const override {
    // The last part is changed when ShouldInline() refuses more.
    GoogleString charsets = StrCat(htmls_charset_, "/", attrs_charset_, "/3");
    LowerString(&charsets);
    return FindServerContext()->lock_hasher()->Hash(charsets);
  }

  bool PolicyPermitsRendering() const override {
    return Driver()->content_security_policy().PermitsInlineScript();
  }

  RewriteDriver::InputRole InputRole() const override {
    return RewriteDriver::InputRole::kScript;
  }

 private:
  JsInlineFilter* filter_;
  GoogleString attrs_charset_;
  GoogleString htmls_charset_;
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
};

JsInlineFilter::JsInlineFilter(RewriteDriver* driver)
    : CommonFilter(driver),
      size_threshold_bytes_(driver->options()->js_inline_max_bytes()),
      script_tag_scanner_(driver),
      should_inline_(false) {
  Statistics* stats = server_context()->statistics();
  num_js_inlined_ = stats->GetVariable(kNumJsInlined);
}

JsInlineFilter::~JsInlineFilter() {}

void JsInlineFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kNumJsInlined);
}

void JsInlineFilter::StartDocumentImpl() {
  should_inline_ = false;
  seen_frameset_ = false;
}

void JsInlineFilter::EndDocument() {}

void JsInlineFilter::StartElementImpl(HtmlElement* element) {
  DCHECK(!should_inline_);
  seen_frameset_ |= IsFramesetBrowsersMayHonor(element);

  HtmlElement::Attribute* src;
  ScriptTagScanner::ScriptClassification classification =
      script_tag_scanner_.ParseScriptElement(element, &src);
  if (classification == ScriptTagScanner::kJavaScript) {
    should_inline_ = (src != nullptr) && (src->DecodedValueOrNull() != nullptr);
    // The script's text would be written where browsers may read it as the
    // text of the enclosing element, which its bytes could then end early;
    // and the script never runs there anyway.
    if (should_inline_ && IsInsideSometimesLiteralElement(element)) {
      should_inline_ = false;
    }
    // Nor does it run after a <frameset>.
    if (seen_frameset_) {
      should_inline_ = false;
    }
    // Inlining drops integrity= enforcement (browsers ignore it on an inline
    // script), so the check the author asked for would silently stop
    // happening. Leave the script alone.
    if (should_inline_ && ScriptTagScanner::HasIntegrityAttribute(element)) {
      should_inline_ = false;
      driver()->InsertDebugComment(
          "JS not inlined because of the integrity attribute", element);
    }
    // Browsers fire the load event only for a script that comes from a URL, so
    // the handler would never run.
    if (should_inline_ &&
        element->FindAttribute(HtmlName::kOnload) != nullptr) {
      should_inline_ = false;
      driver()->InsertDebugComment(
          "JS not inlined because of the onload attribute", element);
    }
    // Inlining a script with async/defer (or IE for/event) would change its
    // execution semantics: async/defer are ignored on scripts without src=,
    // so the script would run synchronously mid-parse instead.
    if (should_inline_ && script_tag_scanner_.ExecutionMode(element) !=
                              ScriptTagScanner::kExecuteSync) {
      should_inline_ = false;
      driver()->InsertDebugComment(
          "JS not inlined because of the async, defer, for, "
          "or event attribute",
          element);
    }
  } else if (classification == ScriptTagScanner::kJavaScriptModule &&
             src != nullptr && src->DecodedValueOrNull() != nullptr) {
    // Inlining a module would change the base URL its relative imports
    // resolve against (script URL -> document base URL, including any
    // <base href>), change import.meta.url, and drop the CORS-mode fetch
    // context of the original response.
    driver()->InsertDebugComment(
        "JS not inlined: module scripts are never inlined (import "
        "resolution and fetch semantics would change)",
        element);
  }
}

void JsInlineFilter::EndElementImpl(HtmlElement* element) {
  // A script whose text is in the passed-through rest of the page is not
  // inlined: the file would go before that text, which would then run after
  // it.
  if (should_inline_ && driver()->IsRewritable(element) &&
      !driver()->IsPassedThroughElement(element)) {
    DCHECK(element->keyword() == HtmlName::kScript);
    HtmlElement::Attribute* attr = element->FindAttribute(HtmlName::kSrc);
    CHECK(attr != nullptr);
    const char* src = attr->DecodedValueOrNull();
    DCHECK(src != nullptr)
        << "should_inline_ should be false if attr val is null";

    // StartInlining() transfers ownership of ctx to RewriteDriver, or deletes
    // it on failure.
    Context* ctx = new Context(this, element, attr);
    ctx->StartInlining();
  }
  should_inline_ = false;
}

bool JsInlineFilter::ShouldInline(const ResourcePtr& resource,
                                  const StringPiece& attrs_charset,
                                  const StringPiece& htmls_charset,
                                  GoogleString* reason) const {
  // Don't inline if it's too big.
  StringPiece contents(resource->ExtractUncompressedContents());
  if (contents.size() > size_threshold_bytes_) {
    *reason = StrCat("JS not inlined since it's bigger than ",
                     Integer64ToString(size_threshold_bytes_), " bytes");
    return false;
  }
  // Or if browsers may not run it as a script.
  if (!RewriteFilter::IsServedAsScript(*resource.get())) {
    *reason = "JS not inlined because of its content type";
    return false;
  }
  // Or if it has an escape character, which switches the character set in
  // ISO-2022-JP: then the bytes are not what they look like here.
  if (contents.find('\x1b') != StringPiece::npos) {
    *reason = "JS not inlined because it has an escape character";
    return false;
  }
  // Or if it looks like it's gzip encoded.
  if (GzipInflater::HasGzipMagicBytes(contents)) {
    *reason = "JS not inlined because it appears to be gzip-encoded";
    return false;
  }
  // Or if it looks like it's trying to get at its own url.
  if (driver()->options()->avoid_renaming_introspective_javascript() &&
      JavascriptCodeBlock::UnsafeToRename(contents)) {
    *reason = "JS not inlined since it may be looking for its source";
    return false;
  }
  if (driver()->options()->avoid_renaming_introspective_javascript() &&
      JavascriptCodeBlock::DependsOnOwnUrl(contents)) {
    *reason = "JS not inlined since it may use its own URL";
    return false;
  }

  // Escaping changes the raw text of a template literal (see RenderInline).
  GoogleString escaped;
  if (contents.find('`') != StringPiece::npos &&
      EscapeTextElementTags(contents, &escaped)) {
    *reason =
        "JS not inlined since it has a template literal and text that would "
        "need escaping";
    return false;
  }

  // The bytes are copied into the page as they are, so a script in a different
  // charset than the page is only safe to inline when every byte means the
  // same in both (plain ASCII; NUL bytes betray UTF-16/32).
  StringPiece script_charset = RewriteFilter::GetCharsetForScript(
      resource.get(), attrs_charset, htmls_charset);
  if (!StringCaseEqual(htmls_charset, script_charset)) {
    StringPiece clean_contents(contents);
    StripUtf8Bom(&clean_contents);
    for (char ch : clean_contents) {
      const unsigned char c = static_cast<unsigned char>(ch);
      if (c == 0 || c >= 0x80) {
        *reason = StrCat(
            "JS not inlined due to apparent charset incompatibility; we think "
            "the HTML is ",
            htmls_charset, " while the JS is ", script_charset);
        return false;
      }
    }
  }

  return true;
}

void JsInlineFilter::RenderInline(const ResourcePtr& resource,
                                  const StringPiece& contents,
                                  HtmlElement* element) {
  // If it contains '</script' we need to escape.  The standard way to do this
  // is to replace </script with <\/script, but escaping / with \ is only valid
  // inside strings, and the following is legal javascript:
  //
  //   pathological.js:
  //     if(2</script>/) {
  //       alert("foo");
  //     } else {
  //       alert("bar");
  //     }
  //
  // This checks whether 2 is less than the regexp "/script>/".  While I would
  // be fine just abandoning this as too unlikely to worry about, we can
  // actually support this by encoding 's' as \x73 and using <\x73cript instead.
  // The html parser won't read that as </script> but the js parser will.
  //
  // Unfortunately escaping </script> can expose a different bug where browsers
  // treat <script> specially inside inline scripts after <!--.  So if we
  // currently have:
  //
  //   nested.js:
  //     <!--
  //     document.write("<script>...</script>");
  //
  // and we inline it as:
  //
  //   <script><!--
  //     document.write("<script>...</\x73cript>");
  //   </script>
  //
  // then the browser will treat the </script> tag as closing the <script>
  // that's inside the document.write, and will continue parsing the rest of the
  // document as javascript.  We were already open to this bug with code that
  // included <script> without </script> but that's probably less common.  So we
  // should escape <script> too.
  //
  // Because there are legitimate uses of "<script" where it's part of an
  // identifier we can't use the shorter \xNN notation but need \uNNNN notation
  // instead.  I don't know why they decided \uNNNN would be good for both
  // strings and identifiers but \xNN would be good only for strings, but that's
  // the way it is.  For clarity (and gzip?) we'll just use \uNNNN everywhere.
  //
  // The same holds for the end tag of any element whose content a browser
  // reads as text, such as </textarea or </noscript: the script may sit inside
  // one, and its text must not end it. In valid JavaScript such a "</name"
  // can only be inside a string, a regular expression, a comment or a
  // template literal: outside them, "</" is "<" followed by a regular
  // expression, whose first letter is inside it, or the end of a regular
  // expression followed by its flags, and none of these names is made of
  // flag letters only. The \uNNNN escape reads as the letter in strings,
  // regular expressions and the cooked text of template literals, and a
  // comment's text is unused.
  // A tag function also sees a template literal's raw text, which the escape
  // does change, so ShouldInline() leaves a script with a template literal
  // external when it needs any escape.
  GoogleString contents_for_escaping;
  StringPiece escaped_contents = contents;
  if (EscapeTextElementTags(contents, &contents_for_escaping)) {
    escaped_contents = contents_for_escaping;
  }

  // If we're in XHTML, we should wrap the script in a <!CDATA[...]]>
  // block to ensure that we don't break well-formedness.  Since XHTML is
  // sometimes interpreted as HTML (which will ignore CDATA delimiters),
  // we have to hide the CDATA delimiters behind Javascript comments.
  // See http://lachy.id.au/log/2006/11/xhtml-script
  // and http://github.com/apache/incubator-pagespeed-mod/issues/125
  bool did_inline = false;
  if (driver()->MimeTypeXhtmlStatus() != RewriteDriver::kIsNotXhtml) {
    // CDATA sections cannot be nested because they end with the first
    // occurrence of "]]>", so if the script contains that string
    // anywhere (and we're in XHTML) we can't inline.
    // TODO(mdsteele): We should consider escaping somehow.
    if (escaped_contents.find("]]>") == StringPiece::npos) {
      HtmlCharactersNode* node =
          driver()->NewCharactersNode(element, "//<![CDATA[\n");
      node->Append(escaped_contents);
      node->Append("\n//]]>");
      driver()->AppendChild(element, node);
      element->DeleteAttribute(HtmlName::kSrc);
      did_inline = true;
    }
  } else {
    // If we're not in XHTML, we can simply paste in the external script
    // verbatim.
    driver()->AppendChild(
        element, driver()->NewCharactersNode(element, escaped_contents));
    element->DeleteAttribute(HtmlName::kSrc);
    did_inline = true;
  }
  // Only count scripts we actually inlined; the XHTML "]]>" skip above leaves
  // the script external, so it must not increment num_js_inlined_.
  if (did_inline) {
    num_js_inlined_->Add(1);
  }
}

void JsInlineFilter::CharactersImpl(HtmlCharactersNode* characters) {
  if (should_inline_) {
    HtmlElement* script_element = characters->parent();
    DCHECK(script_element != nullptr);
    DCHECK_EQ(HtmlName::kScript, script_element->keyword());
    if (driver()->IsRewritable(script_element) &&
        OnlyWhitespace(characters->contents())) {
      // If it's just whitespace inside the script tag, it's (probably) safe to
      // just remove it.
      driver()->DeleteNode(characters);
    } else {
      // This script tag isn't empty, despite having a src field.  The contents
      // won't be executed by the browser, but will still be in the DOM; some
      // external scripts like to use this as a place to store data.  So, we'd
      // better not try to inline in this case.
      should_inline_ = false;
    }
  }
}

}  // namespace net_instaweb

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

#include "net/instaweb/rewriter/public/javascript_filter.h"

#include <algorithm>
#include <cstddef>
#include <memory>

#include "base/logging.h"
#include "net/instaweb/http/public/logging_proto.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/rewrite_result.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/single_rewrite_context.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/source_map.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/data_url.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/js/js_keywords.h"
#include "pagespeed/kernel/js/js_tokenizer.h"
#include "pagespeed/opt/logging/enums.pb.h"
#include "pagespeed/opt/logging/log_record.h"

namespace net_instaweb {

namespace {

const char kInlineCspMessage[] =
    "Avoiding modifying inline script with CSP present";

// What an XML 1.0 parser makes of the text of a script element: character
// data, CDATA sections and, where `xml_comments` is set, comments.
struct XmlScriptShape {
  int cdata_sections = 0;
  // A section or comment left open, or "]]>" in character data.
  bool malformed = false;
  bool has_comment = false;
  // "<" or "&" in character data: markup or a reference the XML parser acts
  // on, which the minifier reads as JavaScript.
  bool has_markup = false;
  // Character data other than white space, "/" and "*": text that is not
  // inside a section and is not only the JavaScript comment around one.
  bool has_code_outside_sections = false;
};

XmlScriptShape ScanXmlScript(StringPiece text, bool xml_comments) {
  static const char kCdataStart[] = "<![CDATA[";
  static const char kCdataEnd[] = "]]>";
  static const char kCommentStart[] = "<!--";
  static const char kCommentEnd[] = "-->";
  XmlScriptShape shape;
  size_t pos = 0;
  while (pos < text.size()) {
    const StringPiece rest = text.substr(pos);
    if (rest.starts_with(kCdataStart)) {
      const size_t end = text.find(kCdataEnd, pos + STATIC_STRLEN(kCdataStart));
      if (end == StringPiece::npos) {
        shape.malformed = true;
        return shape;
      }
      ++shape.cdata_sections;
      pos = end + STATIC_STRLEN(kCdataEnd);
    } else if (xml_comments && rest.starts_with(kCommentStart)) {
      shape.has_comment = true;
      const size_t end =
          text.find(kCommentEnd, pos + STATIC_STRLEN(kCommentStart));
      if (end == StringPiece::npos) {
        shape.malformed = true;
        return shape;
      }
      pos = end + STATIC_STRLEN(kCommentEnd);
    } else if (rest.starts_with(kCdataEnd)) {
      shape.malformed = true;
      return shape;
    } else {
      const char c = text[pos];
      if (c == '<' || c == '&') {
        shape.has_markup = true;
      }
      if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '/' &&
          c != '*') {
        shape.has_code_outside_sections = true;
      }
      ++pos;
    }
  }
  return shape;
}

// Whether `rewritten` reads to an XML parser as `original` does: the same
// number of CDATA sections (none or one), nothing left open or ended early,
// and, where there is a section, all of the script inside it. In a page known
// to be XML, comments, markup and references must not occur at all: the
// minifier reads those as JavaScript and would change what the XML parser
// sees.
bool KeepsXmlShape(StringPiece original, StringPiece rewritten,
                   bool known_xml) {
  const XmlScriptShape before = ScanXmlScript(original, known_xml);
  const XmlScriptShape after = ScanXmlScript(rewritten, known_xml);
  if (before.malformed || after.malformed || before.cdata_sections > 1 ||
      after.cdata_sections != before.cdata_sections) {
    return false;
  }
  if (known_xml && (before.has_comment || before.has_markup ||
                    after.has_comment || after.has_markup)) {
    return false;
  }
  return after.cdata_sections == 0 || !after.has_code_outside_sections;
}

// Whether text has an end tag of an element whose content a browser reads as
// text: a script inside one would end it there.
bool HasTextElementEndTag(StringPiece text) {
  static const char* const kEndTags[] = {
      "</script", "</noscript", "</noembed", "</noframes", "</textarea",
      "</title",  "</style",    "</iframe",  "</xmp",
  };
  if (text.find("</") == StringPiece::npos) {
    return false;
  }
  for (const char* end_tag : kEndTags) {
    if (FindIgnoreCase(text, end_tag) != StringPiece::npos) {
      return true;
    }
  }
  return false;
}

void CleanupWhitespaceScriptBody(RewriteDriver* driver,
                                 HtmlCharactersNode* node) {
  // Note that an external script tag might contain body data.  We erase this
  // if it is just whitespace; otherwise we leave it alone.  The script body
  // is ignored by all browsers we know of.  However, various sources have
  // encouraged using the body of an external script element to store a
  // post-load callback.  As this technique is preferable to storing callbacks
  // in, say, html comments, we support it here.
  const GoogleString& contents = node->contents();
  for (char c : contents) {
    if (!IsHtmlSpace(c) && c != 0) {
      driver->InfoHere(
          "Retaining contents of script tag;"
          " probably data for external script.");
      return;
    }
  }
  bool deleted = driver->DeleteNode(node);
  DCHECK(deleted);
}

// Module fetches are CORS-mode and their import.meta.url / relative-import
// resolution is host-sensitive, so a module element must never be pointed at
// a canonical library URL (validated only under classic-script semantics).
bool IsModuleScriptElement(const HtmlElement* element) {
  if (element == nullptr) {
    return false;
  }
  const HtmlElement::Attribute* type = element->FindAttribute(HtmlName::kType);
  return type != nullptr && type->DecodedValueOrNull() != nullptr &&
         ScriptTagScanner::Normalized(type->DecodedValueOrNull()) == "module";
}

}  // namespace

namespace {

bool IsAsciiText(StringPiece text) {
  return std::all_of(text.begin(), text.end(), [](char c) {
    return static_cast<unsigned char>(c) < 0x80 && c != 0 && c != 0x1B;
  });
}

// Whether a script that may be read in another charset than UTF-8 can be
// replaced by its minified form.
bool MayRewriteInAnyCharset(StringPiece original, StringPiece minified,
                            JavascriptRewriteConfig* config) {
  if (IsAsciiText(original)) {
    return true;
  }
  // The minified form is checked too, as it has other neighbours.
  if (!ScriptReadsTheSameInAnyCharset(original) ||
      !ScriptReadsTheSameInAnyCharset(minified)) {
    return false;
  }
  // Outside strings and comments, the minifier drops the white space of
  // Unicode, which is other text in other charsets.
  pagespeed::js::JsTokenizer tokenizer(config->js_tokenizer_patterns(),
                                       original);
  while (true) {
    StringPiece token;
    switch (tokenizer.NextToken(&token)) {
      case pagespeed::JsKeywords::kEndOfInput:
        return true;
      case pagespeed::JsKeywords::kError:
        return false;
      case pagespeed::JsKeywords::kWhitespace:
      case pagespeed::JsKeywords::kLineSeparator:
      case pagespeed::JsKeywords::kSemiInsert:
        if (!IsAsciiText(token)) {
          return false;
        }
        break;
      default:
        break;
    }
  }
}

}  // namespace

JavascriptFilter::JavascriptFilter(RewriteDriver* driver)
    : RewriteFilter(driver),
      script_type_(kNoScript),
      some_missing_scripts_(false),
      script_tag_scanner_(driver) {}

JavascriptFilter::~JavascriptFilter() {}

void JavascriptFilter::InitStats(Statistics* statistics) {
  JavascriptRewriteConfig::InitStats(statistics);
}

class JavascriptFilter::Context : public SingleRewriteContext {
 public:
  Context(RewriteDriver* driver, RewriteContext* parent,
          JavascriptRewriteConfig* config, bool output_source_map,
          StringPiece page_charset)
      : SingleRewriteContext(driver, parent, nullptr),
        config_(config),
        output_source_map_(output_source_map),
        utf8_page_(IsUtf8Name(page_charset)) {}

  // Rewriting JS actually produces 2 output resources. Rewritten JS and a
  // source map, but RewriteContext doesn't really know how to deal with one
  // input producing two outputs, so:
  // * If output_source_map == false -> output is the rewritten JS,
  // * If output_source_map == true  -> output is the source map.
  RewriteResult RewriteJavascript(const ResourcePtr& input,
                                  const OutputResourcePtr& output) {
    OutputResourcePtr rewritten, source_map;
    GoogleString failure_reason;
    if (output_source_map_) {
      // Source map pagespeed resource flow.
      rewritten = Driver()->CreateOutputResourceFromResource(
          id(), encoder(), resource_context(), input, kind(), &failure_reason);
      source_map = output;

      if (rewritten.get() == nullptr) {
        // We do not expect this to happen. This situation would only come up
        // if we successfully created the source map OutputResource, but
        // failed to create the rewritten JS OutputResource.
        // This is in the resource flow, so failure_reason cannot be reported.
        return kRewriteFailed;
      }
    } else {
      // HTML or rewritten JS resource flow.
      rewritten = output;
      source_map = Driver()->CreateOutputResourceFromResource(
          RewriteOptions::kJavascriptMinSourceMapId, encoder(),
          resource_context(), input, kRewrittenResource, &failure_reason);

      if (source_map.get() == nullptr) {
        // We do not expect this to happen. This situation would only come up
        // if we successfully created the rewritten JS OutputResource, but
        // failed to create the source map OutputResource.
        // Since this is unlikely, we don't report failure_reason.
        return kRewriteFailed;
      }
    }
    DCHECK(failure_reason.empty());

    ServerContext* server_context = FindServerContext();
    MessageHandler* message_handler = server_context->message_handler();
    // The output is labelled as script, so only rewrite inputs the origin
    // labelled as script.
    const ContentType* input_type =
        input->response_headers()->DetermineContentType();
    if (input_type == nullptr || !input_type->IsJsLike()) {
      message_handler->Message(
          kInfo, "Script %s not rewritten: origin content type %s.",
          input->UrlForDebug().c_str(),
          (input_type == nullptr ? "[missing or unrecognized]"
                                 : input_type->mime_type()));
      return kRewriteFailed;
    }
    JavascriptCodeBlock code_block(input->ExtractUncompressedContents(),
                                   config_, input->url(), message_handler);
    code_block.Rewrite();
    // Check whether this code should, for various reasons, not be rewritten.
    if (PossiblyRewriteToLibrary(code_block, server_context, rewritten)) {
      // Code was a library, so we will use the canonical url rather than create
      // an optimized version.
      // libraries_identified is incremented internally in
      // PossiblyRewriteToLibrary, so there's no specific failure metric here.
      return kRewriteFailed;
    }
    if (!Options()->Enabled(RewriteOptions::kRewriteJavascriptExternal)) {
      config_->minification_disabled()->Add(1);
      return kRewriteFailed;
    }
    if (!code_block.successfully_rewritten()) {
      // Optimization happened but wasn't useful; the base class will remember
      // this for later so we don't attempt to rewrite twice.
      message_handler->Message(kInfo, "Script %s didn't shrink.",
                               code_block.message_id().c_str());
      config_->did_not_shrink()->Add(1);
      return kRewriteFailed;
    }

    const StringPiece text = input->ExtractUncompressedContents();
    StringPiece charset = input->charset();
    const StringPiece bom_charset = GetCharsetForBom(text);
    const bool has_utf8_bom = bom_charset == kUtf8Charset;
    bool may_rewrite;
    if (!bom_charset.empty()) {
      // This comes before any other charset.
      may_rewrite = has_utf8_bom;
    } else if (!charset.empty() && !IsValidCharsetValue(charset)) {
      // Browsers may understand it, but the rewritten script is served without.
      may_rewrite = IsAsciiText(text);
    } else {
      if (charset.starts_with("\"")) {
        charset = charset.substr(1, charset.size() - 2);
      }
      may_rewrite =
          (charset.empty() ? utf8_page_ : IsUtf8Name(charset)) ||
          MayRewriteInAnyCharset(text, code_block.rewritten_code(), config_);
    }
    if (!may_rewrite) {
      message_handler->Message(kInfo,
                               "Script %s not rewritten: its charset is not "
                               "known to be safe to minify.",
                               code_block.message_id().c_str());
      return kRewriteFailed;
    }

    // Write out source map before rewritten JS so that we can embed the
    // source map URL into the rewritten JS.
    if (code_block.SourceMappings().empty()) {
      if (output_source_map_) {
        // Source map will be empty if we can't construct it correctly.
        // If this fetch is explicitly for a source map, we must fail.
        return kRewriteFailed;
      }
      // If this is not a fetch for a source map, just skip over source map
      // generation code.
    } else if (Options()->Enabled(RewriteOptions::kIncludeJsSourceMaps) ||
               output_source_map_) {
      // We produce a source map if they are enabled or requested.
      GoogleUrl original_gurl(input->url());
      std::unique_ptr<GoogleUrl> source_gurl;
      if (server_context->IsPagespeedResource(original_gurl)) {
        // Do not append Pagespeed=off if input is already a pagespeed resource.
        source_gurl = std::make_unique<GoogleUrl>();
        source_gurl->Reset(original_gurl);
      } else {
        // Note: We append PageSpeed=off query parameter to make sure that
        // the source URL doesn't get rewritten with IPRO.
        source_gurl.reset(original_gurl.CopyAndAddQueryParam(
            RewriteQuery::kPageSpeed, "off"));
      }

      GoogleString source_map_text;
      // Note: We omit rewritten URL because of a chicken-and-egg problem.
      // rewritten URL depends on rewritten content, which depends on
      // source map URL, which depends on source map contents.
      // (So source map contents can't depend on rewritten URL!)
      source_map::Encode("" /* Omit rewritten URL */, source_gurl->Spec(),
                         code_block.SourceMappings(), &source_map_text);

      // TODO(sligocki): Perhaps we should not insert source maps into the
      // cache on every JS rewrite request because they will generally not
      // be used? Note that will make things more complicated because we
      // will have to generate the source map URL in some other way.
      if (WriteSourceMapTo(input, source_map_text, source_map)) {
        code_block.AppendSourceMapUrl(source_map->url());
      }
    }
    // Code block was optimized, so write out the new version. The minifier
    // drops the byte order mark, which can be all that says it is UTF-8.
    GoogleString with_bom;
    StringPiece rewritten_code = code_block.rewritten_code();
    if (has_utf8_bom && !IsAsciiText(rewritten_code) &&
        GetCharsetForBom(rewritten_code).empty()) {
      with_bom = StrCat(kUtf8Bom, rewritten_code);
      rewritten_code = with_bom;
    }
    if (!WriteExternalScriptTo(input, rewritten_code, server_context,
                               rewritten)) {
      config_->failed_to_write()->Add(1);
      return kRewriteFailed;
    }
    // We only check and rule out introspective javascript *after* writing the
    // minified script because we might be performing AJAX rewriting, in which
    // case we'll rewrite without changing the url and can ignore introspection.
    // TODO(jmaessen): Figure out how to distinguish AJAX rewrites so that we
    // don't need the special control flow (and url_relocatable field in
    // cached_result and its treatment in rewrite_context).
    if (Options()->avoid_renaming_introspective_javascript() &&
        JavascriptCodeBlock::UnsafeToRename(code_block.rewritten_code())) {
      CachedResult* result = rewritten->EnsureCachedResultCreated();
      result->set_url_relocatable(false);
      message_handler->Message(kInfo, "Script %s is unsafe to replace.",
                               input->url().c_str());
    }
    return kRewriteOk;
  }

 protected:
  // Implements the asynchronous interface required by SingleRewriteContext.
  //
  // TODO(jmarantz): this should be done as a SimpleTextFilter.
  void RewriteSingle(const ResourcePtr& input,
                     const OutputResourcePtr& output) override {
    bool is_ipro = IsNestedIn(RewriteOptions::kInPlaceRewriteId);
    AttachDependentRequestTrace(is_ipro ? "IproProcessJs" : "ProcessJs");
    if (!IsDataUrl(input->url())) {
      TracePrintf("RewriteJs: %s", input->url().c_str());
    }
    RewriteDone(RewriteJavascript(input, output), 0);
  }

  bool PolicyPermitsRendering() const override {
    return AreOutputsAllowedByCsp(CspDirective::kScriptSrc);
  }

  void Render() override {
    if (num_output_partitions() != 1) {
      return;
    }
    const CachedResult* result = output_partition(0);
    ResourceSlot* output_slot = slot(0).get();
    if (!result->url_relocatable()) {
      Driver()->InsertDebugComment(JavascriptCodeBlock::kIntrospectionComment,
                                   output_slot->element());
      return;
    }
    if (!result->optimizable()) {
      // The canonicalize_url bit is keyed by input URL and may have been
      // written by a classic-script reference to the same URL on another
      // page; module elements must not be swapped to the canonical URL.
      if (result->canonicalize_url() && output_slot->CanDirectSetUrl() &&
          !IsModuleScriptElement(output_slot->element())) {
        // Use the canonical library url and disable the later render step.
        // This permits us to patch in a library url that doesn't correspond to
        // the OutputResource naming scheme.
        // Note that we can't direct set the url during AJAX rewriting, but we
        // have computed and cached the library match for any subsequent visit
        // to the page.
        output_slot->DirectSetUrl(result->url());
      }
      return;
    }
    // The url or script content is changing, so log that fact.
    Driver()->log_record()->SetRewriterLoggingStatus(
        id(), output_slot->resource()->url(), RewriterApplication::APPLIED_OK);
    config_->num_uses()->Add(1);
  }

  OutputResourceKind kind() const override { return kRewrittenResource; }

  bool OptimizationOnly() const override {
    if (output_source_map_) {
      return false;  // Do not return original JS as fallback for source maps!
    } else {
      return true;  // Do return original JS as fallback for rewritten JS.
    }
  }

  // Never empty: results stored without a suffix did not depend on the charset.
  GoogleString CacheKeySuffix() const override {
    return utf8_page_ ? "_u8" : "_x";
  }

  const char* id() const override {
    if (output_source_map_) {
      return RewriteOptions::kJavascriptMinSourceMapId;
    } else {
      return RewriteOptions::kJavascriptMinId;
    }
  }

  bool FailOnHashMismatch() const override {
    if (output_source_map_) {
      // We should never serve a source map that does not refer to the exact
      // contents expected by the user. Such a map is non-sense.
      return true;
    } else {
      return false;
    }
  }

 private:
  // Take script_out, which is derived from the script at script_url,
  // and write it to script_dest.
  // Returns true on success, reports failures itself.
  bool WriteExternalScriptTo(const ResourcePtr& script_resource,
                             StringPiece script_out,
                             ServerContext* server_context,
                             const OutputResourcePtr& script_dest) {
    bool ok = false;
    server_context->MergeNonCachingResponseHeaders(script_resource,
                                                   script_dest);
    // Preserve original content type for the response (e.g. application/json
    // for JSON inputs) so that IPRO serves the correct MIME type. But always
    // use a .js cache key extension via ext_override — without this,
    // SetType(kContentTypeJson) would produce a .json extension, creating a
    // cache key mismatch with the .js URL that clients request.
    const ContentType* content_type = script_resource->type();
    if (content_type == nullptr || !content_type->IsJsLike()) {
      content_type = &kContentTypeJavascript;
    }
    if (Driver()->Write(ResourceVector(1, script_resource), script_out,
                        content_type, script_resource->charset(),
                        script_dest.get(), "js")) {
      ok = true;
    }
    return ok;
  }

  bool WriteSourceMapTo(const ResourcePtr& input_resource, StringPiece contents,
                        const OutputResourcePtr& source_map) {
    source_map->response_headers()->Add(HttpAttributes::kXContentTypeOptions,
                                        HttpAttributes::kNosniff);
    source_map->response_headers()->Add(HttpAttributes::kContentDisposition,
                                        HttpAttributes::kAttachment);
    return Driver()->Write(ResourceVector(1, input_resource), contents,
                           &kContentTypeSourceMap, kUtf8Charset,
                           source_map.get());
  }

  // Decide if given code block is a JS library, and if so set up CachedResult
  // to reflect this fact.
  bool PossiblyRewriteToLibrary(const JavascriptCodeBlock& code_block,
                                ServerContext* server_context,
                                const OutputResourcePtr& output) {
    StringPiece library_url = code_block.ComputeJavascriptLibrary();
    if (library_url.empty()) {
      return false;
    }
    // We expect canonical urls to be protocol relative, and so we use the base
    // to provide a protocol when one is missing (while still permitting
    // absolute canonical urls when they are required).
    GoogleUrl library_gurl(Driver()->base_url(), library_url);
    server_context->message_handler()->Message(
        kInfo, "Canonical script %s is %s", code_block.message_id().c_str(),
        library_gurl.UncheckedSpec().as_string().c_str());
    if (!library_gurl.IsWebValid()) {
      return false;
    }
    // We remember the canonical url in the CachedResult in the metadata cache,
    // but don't actually write any kind of resource corresponding to the
    // rewritten file (since we don't need it).  This means we'll end up with a
    // CachedResult with a url() set, but none of the output resource metadata
    // such as a hash().  We set canonicalize_url to signal the Render() method
    // below to handle this case.  If it's useful for another filter, the logic
    // here can move up to RewriteContext::Propagate(...), but this ought to be
    // sufficient for a single filter-specific path.
    CachedResult* cached = output->EnsureCachedResultCreated();
    cached->set_url(library_gurl.Spec().data(), library_gurl.Spec().size());
    cached->set_canonicalize_url(true);
    ResourceSlotPtr output_slot = slot(0);
    output_slot->set_disable_further_processing(true);
    return true;
  }

  JavascriptRewriteConfig* config_;
  bool output_source_map_;
  // Whether a script that does not say its own charset is read as UTF-8, by
  // the page or the script element.
  bool utf8_page_;
};

void JavascriptFilter::StartElementImpl(HtmlElement* element) {
  DCHECK_EQ(kNoScript, script_type_);
  HtmlElement::Attribute* script_src;
  const RewriteOptions* options = driver()->options();
  const ScriptTagScanner::ScriptClassification classification =
      script_tag_scanner_.ParseScriptElement(element, &script_src);
  // A script carrying integrity= pins its bytes: any rewrite (minify,
  // rename, canonicalize) breaks the browser's subresource-integrity check
  // and the script never executes. This holds for classic and module
  // scripts alike.
  if ((classification == ScriptTagScanner::kJavaScript ||
       classification == ScriptTagScanner::kJavaScriptModule) &&
      ScriptTagScanner::HasIntegrityAttribute(element)) {
    return;
  }
  switch (classification) {
    case ScriptTagScanner::kJavaScript:
      if (script_src != nullptr) {
        if (options->Enabled(RewriteOptions::kRewriteJavascriptExternal) ||
            options->Enabled(
                RewriteOptions::kCanonicalizeJavascriptLibraries)) {
          script_type_ = kExternalScript;
          RewriteExternalScript(element, script_src);
        }
      } else if (options->Enabled(RewriteOptions::kRewriteJavascriptInline)) {
        script_type_ = kInlineScript;
      }
      break;
    case ScriptTagScanner::kJavaScriptModule:
      // An external module keeps its src. Browsers key modules by URL, and
      // other modules (lazy chunks, dynamic imports) import the entry by its
      // original name; a renamed entry is fetched and evaluated twice, so
      // the app runs twice with split state. In-place resource optimization
      // can still serve smaller bytes under the original URL.
      if (script_src == nullptr &&
          options->Enabled(RewriteOptions::kRewriteJavascriptInline)) {
        script_type_ = kInlineScript;
      }
      break;
    case ScriptTagScanner::kUnknownScript: {
      // Data-only <script> blocks (JSON-LD, JSON data islands, import maps,
      // speculation rules, templates) also classify as kUnknownScript because
      // they are not JavaScript, but they are deliberate, well-understood
      // markup -- not an authoring mistake -- so they must not trip the
      // "Unrecognized script" diagnostic. Only genuinely unrecognized types
      // log.
      HtmlElement::Attribute* type_attr =
          element->FindAttribute(HtmlName::kType);
      if (type_attr != nullptr && ScriptTagScanner::IsKnownNonJsScriptType(
                                      type_attr->DecodedValueOrNull())) {
        break;
      }
      GoogleString script_dump = element->ToString();
      driver()->InfoHere("Unrecognized script:'%s'", script_dump.c_str());
      break;
    }
    case ScriptTagScanner::kNonScript:
      break;
  }
}

void JavascriptFilter::CharactersImpl(HtmlCharactersNode* characters) {
  switch (script_type_) {
    case kInlineScript:
      RewriteInlineScript(characters);
      break;
    case kExternalScript:
      CleanupWhitespaceScriptBody(driver(), characters);
      break;
    case kNoScript:
      break;
  }
}

JavascriptRewriteConfig* JavascriptFilter::InitializeConfig(
    RewriteDriver* driver) {
  const RewriteOptions* options = driver->options();
  bool minify = options->Enabled(RewriteOptions::kRewriteJavascriptExternal) ||
                options->Enabled(RewriteOptions::kRewriteJavascriptInline);
  return new JavascriptRewriteConfig(
      driver->server_context()->statistics(), minify,
      options->javascript_library_identification(),
      driver->server_context()->js_tokenizer_patterns());
}

void JavascriptFilter::InitializeConfigIfNecessary() {
  if (config_.get() == nullptr) {
    config_.reset(InitializeConfig(driver()));
  }
}

bool JavascriptFilter::MinifiedScriptMayEndElement(StringPiece original,
                                                   StringPiece minified) {
  // Minification must not change where an HTML parser ends the element (see
  // JsInlineFilter::RenderInline), or the element the script is in. Any such
  // end tag in a changed script counts, wherever it is and whether or not the
  // original had one there.
  return minified != original &&
         (HasTextElementEndTag(minified) ||
          (minified.find("<!--") != StringPiece::npos &&
           FindIgnoreCase(minified, "<script") != StringPiece::npos));
}

void JavascriptFilter::RewriteInlineScript(HtmlCharactersNode* body_node) {
  // A script inside a <noscript>, <noembed> or <noframes> never runs, and
  // browsers may read it as the text of that element, so minification must
  // not change it.
  if (body_node->parent() != nullptr &&
      IsInsideSometimesLiteralElement(body_node->parent())) {
    return;
  }
  if (!driver()->content_security_policy().CanModifyInlineScript()) {
    driver()->InsertDebugComment(kInlineCspMessage, body_node->parent());
    return;
  }

  // Log rewriter activity
  // First buffer up script data and minify it.
  GoogleString* script = body_node->mutable_contents();
  MessageHandler* message_handler = driver()->message_handler();
  JavascriptCodeBlock code_block(*script, config_.get(), driver()->UrlLine(),
                                 message_handler);
  code_block.set_inline_script(true);
  code_block.Rewrite();
  StringPiece library_url = code_block.ComputeJavascriptLibrary();
  if (!library_url.empty()) {
    // TODO(jmaessen): outline and use canonical url.
    driver()->InfoHere("Script is inlined version of %s",
                       library_url.as_string().c_str());
  }
  const bool moves_element_end =
      code_block.successfully_rewritten() &&
      MinifiedScriptMayEndElement(*script, code_block.rewritten_code());
  if (!code_block.successfully_rewritten() || moves_element_end) {
    config_->did_not_shrink()->Add(1);
    return;
  }
  if (!IsUtf8Name(driver()->containing_charset()) &&
      !MayRewriteInAnyCharset(*script, code_block.rewritten_code(),
                              config_.get())) {
    return;
  }
  // In a document that may be read as XML, the script is character data,
  // CDATA sections and comments to the XML parser, and plain text to the
  // minifier. Minification drops comments, with any marker inside them, and
  // can join brackets into "]]>", so the rewritten script is checked against
  // the original as an XML parser reads it, and kept only if that is
  // unchanged (KeepsXmlShape). An XML comment counts only in a document known
  // to be XHTML: by its response headers, or, where those are never finalized
  // (as on Apache), by the type the parse was started with. Elsewhere
  // "<!--" is the common HTML script idiom.
  const RewriteDriver::XhtmlStatus xhtml_status =
      driver()->MimeTypeXhtmlStatus();
  if (xhtml_status == RewriteDriver::kIsNotXhtml) {
    // Swap in the minified code to replace the original code.
    code_block.SwapRewrittenString(script);
    // Note: code_block and rewritten_script are INVALID after this point.
  } else {
    const bool known_xhtml =
        driver()->server_context()->response_headers_finalized()
            ? xhtml_status == RewriteDriver::kIsXhtml
            : driver()->content_type().IsXmlLike();
    const StringPiece rewritten = code_block.rewritten_code();
    // The minifier drops a CDATA section's markers when they are inside
    // JavaScript comments; put the section back around all of the code. A
    // marker left in the minified code stays where the minifier put it, and
    // the check decides. See Issue 542.
    GoogleString wrapped;
    if (ScanXmlScript(*script, known_xhtml).cdata_sections == 1 &&
        rewritten.find("<![CDATA[") == StringPiece::npos &&
        rewritten.find("]]>") == StringPiece::npos) {
      wrapped = StrCat("//<![CDATA[\n", rewritten, "\n//]]>");
    }
    if (!KeepsXmlShape(*script, wrapped.empty() ? rewritten : wrapped,
                       known_xhtml)) {
      config_->did_not_shrink()->Add(1);
      return;
    }
    if (wrapped.empty()) {
      code_block.SwapRewrittenString(script);
      // Note: code_block and rewritten_script are INVALID after this point.
    } else {
      script->swap(wrapped);
    }
  }
  config_->num_uses()->Add(1);
  driver()->log_record()->SetRewriterLoggingStatus(
      id(), RewriterApplication::APPLIED_OK);
}

// External script; minify and replace with rewritten version (also external).
void JavascriptFilter::RewriteExternalScript(
    HtmlElement* script_in_progress, HtmlElement::Attribute* script_src) {
  const StringPiece script_url(script_src->DecodedValueOrNull());
  ResourcePtr resource(CreateInputResourceOrInsertDebugComment(
      script_url, RewriteDriver::InputRole::kScript, script_in_progress));
  if (resource.get() == nullptr) {
    return;
  }

  ResourceSlotPtr slot(
      driver()->GetSlot(resource, script_in_progress, script_src));
  if (driver()->options()->js_preserve_urls()) {
    slot->set_preserve_urls(true);
  }
  StringPiece charset(script_in_progress->AttributeValue(HtmlName::kCharset));
  if (charset.empty()) {
    charset = driver()->containing_charset();
  }
  Context* jrc = new Context(driver(), nullptr, config_.get(),
                             false /* output_source_map */, charset);
  jrc->AddSlot(slot);
  driver()->InitiateRewrite(jrc);
}

void JavascriptFilter::EndElementImpl(HtmlElement* element) {
  script_type_ = kNoScript;
}

void JavascriptFilter::IEDirective(HtmlIEDirectiveNode* directive) {
  CHECK_EQ(kNoScript, script_type_);
  // We presume an IE directive is concealing some js code.
  some_missing_scripts_ = true;
}

RewriteContext* JavascriptFilter::MakeRewriteContext() {
  InitializeConfigIfNecessary();
  // A resource fetch.  This means a client has requested minified content;
  // we'll fail the request (serving the existing content) if minification is
  // disabled for this resource (eg because we've recognized it as a library).
  // This usually happens because the underlying JS content or rewrite
  // configuration changed since the client fetched a rewritten page.
  return new Context(driver(), nullptr, config_.get(), output_source_map(),
                     StringPiece());
}

RewriteContext* JavascriptFilter::MakeNestedRewriteContext(
    RewriteContext* parent, const ResourceSlotPtr& slot) {
  InitializeConfigIfNecessary();
  // A nested rewrite, should work just like an HTML rewrite does.
  Context* context = new Context(nullptr /* driver */, parent, config_.get(),
                                 output_source_map(), StringPiece());
  context->AddSlot(slot);
  return context;
}

JavascriptSourceMapFilter::JavascriptSourceMapFilter(RewriteDriver* driver)
    : JavascriptFilter(driver) {}

JavascriptSourceMapFilter::~JavascriptSourceMapFilter() {}

}  // namespace net_instaweb

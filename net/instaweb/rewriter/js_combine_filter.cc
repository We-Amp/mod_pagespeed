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

//
// Implementation of JsCombineFilter class which combines multiple external JS
// scripts into a single one. JsCombineFilter contains logic to decide when to
// combine based on the HTML event stream, while the actual combining and
// content-based vetoing is delegated to the JsCombineFilter::JsCombiner helper.
// That in turn largely relies on the common logic in its parent classes to
// deal with resource management.

#include "net/instaweb/rewriter/public/js_combine_filter.h"

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/input_info.pb.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/javascript_filter.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_combiner.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/rewrite_context.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_result.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/url_partnership.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/charset_util.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/stl_util.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/js/js_keywords.h"
#include "pagespeed/kernel/js/js_tokenizer.h"

using pagespeed::JsKeywords;

namespace net_instaweb {

class MessageHandler;

const char JsCombineFilter::kJsFileCountReduction[] = "js_file_count_reduction";

// See file comment and ResourceCombiner docs for this class's role.
class JsCombineFilter::JsCombiner : public ResourceCombiner {
 public:
  JsCombiner(JsCombineFilter* filter, RewriteDriver* driver)
      : ResourceCombiner(driver, kContentTypeJavascript.file_extension() + 1,
                         filter),
        filter_(filter),
        combined_js_size_(0) {
    Statistics* stats = server_context_->statistics();
    js_file_count_reduction_ = stats->GetVariable(kJsFileCountReduction);
  }

  ~JsCombiner() override { STLDeleteValues(&code_blocks_); }

  bool ResourceCombinable(Resource* resource, GoogleString* failure_reason,
                          MessageHandler* handler) override {
    if (!HasCombinationContentType(resource, failure_reason)) {
      return false;
    }

    // Get the charset for the given resource.
    StringPiece this_charset = RewriteFilter::GetCharsetForScript(
        resource, attribute_charset_, containing_charset_);

    // This resource's charset must match that of the combination so far.
    // TODO(matterbury): Correctly handle UTF-16 and UTF-32 without the BE/LE
    // suffixes, which are legal if we can determine endianness some other way.
    if (num_urls() == 0) {
      combined_charset_ = this_charset;
    } else if (!StringCaseEqual(combined_charset_, this_charset)) {
      // The charsets come from the page; the reason is logged, so escape
      // them to keep it within one log message.
      *failure_reason = StrCat("Charset mismatch; combination thus far is ",
                               CEscape(combined_charset_), " file is ",
                               CEscape(this_charset));
      return false;
    }

    // WritePiece() wraps the script in a string literal escaped byte by byte,
    // and the combination is served without a charset, so the browser decodes
    // it in the page's. That keeps the script intact only when it is UTF-8 on
    // a UTF-8 page, or plain ASCII (NUL bytes betray UTF-16/32, ESC ISO-2022):
    // in other multi-byte charsets the escaped bytes can also be part of a
    // character, and the literal would then end early.
    if (!StringCaseEqual(this_charset, kUtf8Charset) ||
        !StringCaseEqual(containing_charset_, kUtf8Charset)) {
      for (char ch : resource->ExtractUncompressedContents()) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c == 0 || c == 0x1B || c >= 0x80) {
          // The charsets come from the page; the reason is logged, so
          // escape them to keep it within one log message.
          *failure_reason = StrCat(
              "Cannot combine non-ASCII ", CEscape(this_charset),
              " file for a page in charset ", CEscape(containing_charset_));
          return false;
        }
      }
    }

    // In strict mode of ES262-5 eval runs in a private variable scope,
    // (see 10.4.2 step 3 and 10.4.2.1), so our transformation is not safe.
    if (IsLikelyStrictMode(filter_->server_context()->js_tokenizer_patterns(),
                           resource->ExtractUncompressedContents())) {
      *failure_reason = "Combining strict mode files unsupported";
      return false;
    }
    // Top-level const/let/class declarations made inside the eval() that the
    // combination uses to run each file are scoped to that eval call, so
    // later scripts would no longer see them.
    if (HasTopLevelLexicalDeclaration(
            filter_->server_context()->js_tokenizer_patterns(),
            resource->ExtractUncompressedContents())) {
      *failure_reason =
          "Combining files with top-level const, let or class unsupported";
      return false;
    }
    const RewriteOptions* options = rewrite_driver_->options();
    const StringPiece contents = resource->ExtractUncompressedContents();
    if (options->avoid_renaming_introspective_javascript() &&
        (JavascriptCodeBlock::UnsafeToRename(contents) ||
         JavascriptCodeBlock::ReadsCurrentScriptAddress(contents))) {
      *failure_reason = "File seems to look for its URL";
      return false;
    }

    if (options->Enabled(RewriteOptions::kCanonicalizeJavascriptLibraries)) {
      JavascriptCodeBlock* code_block = BlockForResource(resource);
      if (!code_block->ComputeJavascriptLibrary().empty()) {
        // TODO(morlovich): We may be double-counting some stats here.
        *failure_reason = "Will be handled as standard library";
        return false;
      }
    }

    // TODO(morlovich): define a pragma that javascript authors can
    // include in their source to prevent inclusion in a js combination
    return true;
  }

  bool ContentSizeTooBig() const override {
    int64 combined_js_max_size =
        rewrite_driver_->options()->max_combined_js_bytes();

    if (combined_js_max_size >= 0 && combined_js_size_ > combined_js_max_size) {
      return true;
    }
    // A fetch of the combination is refused once its inputs exceed what can
    // be cached (see RewriteContext::FetchInputs()), so stop there as well.
    return !server_context_->http_cache()->IsCacheableBodySize(
        combined_js_size_);
  }

  void AccumulateCombinedSize(const ResourcePtr& resource) override {
    combined_js_size_ += resource->UncompressedContentsSize();
  }

  void Clear() override {
    ResourceCombiner::Clear();
    STLDeleteValues(&code_blocks_);
    combined_js_size_ = 0;
  }

  // This eventually calls WritePiece().
  bool Write(const ResourceVector& in, const OutputResourcePtr& out) {
    return WriteCombination(in, out, rewrite_driver_->message_handler());
  }

  // Create the output resource for this combination.
  OutputResourcePtr MakeOutput() {
    return Combine(rewrite_driver_->message_handler());
  }

  // Stats.
  void AddFileCountReduction(int files) {
    js_file_count_reduction_->Add(files);
    if (files >= 1) {
      filter_->LogFilterModifiedContent();
    }
  }

  // Set the attribute charset of the resource being combined. This is the
  // charset taken from the resource's element's charset= attribute, if any.
  void set_resources_attribute_charset(StringPiece charset) {
    attribute_charset_ = charset;
  }

  // Set the charset of the page the scripts are combined for. The owning
  // filter sets it when it hands the combination off, so the combination is
  // decided by the charset known at hand-off.
  void set_containing_charset(StringPiece charset) {
    charset.CopyToString(&containing_charset_);
  }
  StringPiece containing_charset() const { return containing_charset_; }

  // For a fetch, the input URLs as the fetched URL names them, by position;
  // nullptr otherwise.  Not owned.
  void set_requested_urls(const StringVector* urls) { requested_urls_ = urls; }

 private:
  using CodeBlockMap = std::map<const Resource*, JavascriptCodeBlock*>;

  const ContentType* CombinationContentType() override {
    return &kContentTypeJavascript;
  }

  bool WritePiece(int index, int num_pieces, const Resource* input,
                  OutputResource* combination, Writer* writer,
                  MessageHandler* handler) override;

  bool WriteUnavailablePiece(int index, int num_pieces, const Resource* input,
                             OutputResource* combination, Writer* writer,
                             MessageHandler* handler) override;

  // The URL that names input number index of the combination: during a
  // fetch, the one the fetched URL names (see set_requested_urls()),
  // otherwise the input's own URL.
  GoogleString NameUrl(int index, const Resource* input) const;

  JavascriptCodeBlock* BlockForResource(const Resource* input);

  JsCombineFilter* filter_;
  int64 combined_js_size_;
  Variable* js_file_count_reduction_;
  // The charset from the resource's element, set by our owning Context's
  // Partition() method each time it checks if a resource can be added to the
  // current combination. The value is only safe to use in ResourceCombinable()
  // since it's set just before that's called and its life past that is not
  // guaranteed.
  StringPiece attribute_charset_;
  // The charset of the page as it was when the combination was handed off.
  GoogleString containing_charset_;
  // The charset of the combination so far.
  StringPiece combined_charset_;
  const StringVector* requested_urls_ = nullptr;

  std::unique_ptr<JavascriptRewriteConfig> config_;
  CodeBlockMap code_blocks_;

  JsCombiner(const JsCombiner&) = delete;
  JsCombiner& operator=(const JsCombiner&) = delete;
};

class JsCombineFilter::Context : public RewriteContext {
 public:
  Context(RewriteDriver* driver, JsCombineFilter* filter)
      : RewriteContext(driver, nullptr, nullptr),
        combiner_(filter, driver),
        filter_(filter),
        fresh_combination_(true) {}

  // Create and add the slot that corresponds to this element.
  bool AddElement(HtmlElement* element, HtmlElement::Attribute* href) {
    ResourcePtr resource(filter_->CreateInputResourceOrInsertDebugComment(
        href->DecodedValueOrNull(), RewriteDriver::InputRole::kScript,
        element));
    if (resource.get() == nullptr) {
      return false;
    }
    ResourceSlotPtr slot(Driver()->GetSlot(resource, element, href));
    AddSlot(slot);
    fresh_combination_ = false;
    elements_.push_back(element);
    // Extract the charset, if any, from the element while it's valid.
    StringPiece elements_charset(element->AttributeValue(HtmlName::kCharset));
    elements_charset.CopyToString(StringVectorAdd(&elements_charsets_));
    return true;
  }

  // If we get a flush in the middle of things, we may have put a
  // script tag on that now can't be re-written and should be removed
  // from the combination.  Remove the corresponding slot as well,
  // because we are no longer handling the resource associated with it.
  void RemoveLastElement() {
    RemoveLastSlot();
    elements_.pop_back();
    elements_charsets_.pop_back();
  }

  bool HasElementLast(HtmlElement* element) {
    return !empty() && elements_.back() == element;
  }

  JsCombiner* combiner() { return &combiner_; }
  bool empty() const { return elements_.empty(); }
  bool fresh_combination() { return fresh_combination_; }

  void Reset() {
    fresh_combination_ = true;
    combiner_.Reset();
  }

 protected:
  void PartitionAsync(OutputPartitions* partitions,
                      OutputResourceVector* outputs) override {
    // Partitioning here requires JS minification, so we want to
    // move it to a different thread.
    Driver()->AddLowPriorityRewriteTask(
        MakeFunction(this, &Context::PartitionImpl, &Context::PartitionCancel,
                     partitions, outputs));
  }

  void PartitionCancel(OutputPartitions* partitions,
                       OutputResourceVector* outputs) {
    CrossThreadPartitionDone(kTooBusy);
  }

  // Divide the slots into partitions according to which js files can
  // be combined together.
  void PartitionImpl(OutputPartitions* partitions,
                     OutputResourceVector* outputs) {
    MessageHandler* handler = Driver()->message_handler();
    CachedResult* partition = nullptr;
    CHECK_EQ(static_cast<int>(elements_.size()), num_slots());
    CHECK_EQ(static_cast<int>(elements_charsets_.size()), num_slots());

    // For each slot, try to add its resource to the current partition.
    // If we can't, then finalize the last combination, and then
    // move on to the next slot.
    for (int i = 0, n = num_slots(); i < n; ++i) {
      bool add_input = false;
      ResourcePtr resource(slot(i)->resource());
      if (resource->IsSafeToRewrite(rewrite_uncacheable())) {
        combiner_.set_resources_attribute_charset(elements_charsets_[i]);
        if (combiner_.AddResourceNoFetch(resource, handler).value) {
          add_input = true;
        } else if (partition != nullptr) {
          FinalizePartition(partitions, partition, outputs);
          partition = nullptr;
          if (combiner_.AddResourceNoFetch(resource, handler).value) {
            add_input = true;
          }
        }
      } else {
        FinalizePartition(partitions, partition, outputs);
        partition = nullptr;
      }
      if (add_input) {
        if (partition == nullptr) {
          partition = partitions->add_partition();
        }
        resource->AddInputInfoToPartition(Resource::kIncludeInputHash, i,
                                          partition);
      }
    }
    FinalizePartition(partitions, partition, outputs);
    CrossThreadPartitionDone(
        partitions->partition_size() != 0 ? kRewriteOk : kRewriteFailed);
  }

  // Actually write the new resource.
  void Rewrite(int partition_index, CachedResult* partition,
               const OutputResourcePtr& output) override {
    RewriteResult result = kRewriteOk;
    if (!output->IsWritten()) {
      ResourceVector resources;
      StringVector requested_urls;
      for (int i = 0, n = num_slots(); i < n; ++i) {
        ResourcePtr resource(slot(i)->resource());
        resources.push_back(resource);
        if (IsFetchRewrite()) {
          // A fetch's slots are all FetchResourceSlots (PrepareFetch).
          requested_urls.push_back(
              static_cast<FetchResourceSlot*>(slot(i).get())->requested_url());
        }
      }
      combiner_.set_requested_urls(IsFetchRewrite() ? &requested_urls
                                                    : nullptr);
      if (!combiner_.Write(resources, output)) {
        result = kRewriteFailed;
      }
      combiner_.set_requested_urls(nullptr);
    }
    RewriteDone(result, partition_index);
  }

  bool PolicyPermitsRendering() const override {
    // The rendered output includes inline <script> bootstraps, which need
    // inline-script permission in addition to the URL being allowed.
    return AreOutputsAllowedByCsp(CspDirective::kScriptSrc) &&
           Driver()->content_security_policy().PermitsInlineScript();
  }

  // For every partition, write a new script tag that points to the
  // combined resource.  Then create new script tags for each slot
  // in the partition that evaluate the variable that refers to the
  // original script for that tag.
  void Render() override {
    for (int p = 0, np = num_output_partitions(); p < np; ++p) {
      const CachedResult* partition = output_partition(p);
      int partition_size = partition->input_size();
      // A partition without a URL (a combination that could not be written)
      // has nothing to render.
      if (partition_size > 1 && partition->optimizable()) {
        // Make sure we can edit every element here.
        bool can_rewrite = true;
        for (int i = 0; i < partition_size; ++i) {
          int slot_index = partition->input(i).index();
          HtmlResourceSlot* html_slot =
              static_cast<HtmlResourceSlot*>(slot(slot_index).get());
          if (!Driver()->IsRewritable(html_slot->element())) {
            can_rewrite = false;
          }
        }

        if (can_rewrite) {
          MakeCombinedElement(partition);
          // we still need to add eval() in place of the
          // other slots.
          for (int i = 0; i < partition_size; ++i) {
            int slot_index = partition->input(i).index();
            MakeScriptElement(slot_index);
          }
          combiner_.AddFileCountReduction(partition_size - 1);
        } else {
          // Disable slot rendering, because we're doing all the rendering here.
          for (int i = 0; i < partition_size; ++i) {
            slot(partition->input(i).index())->set_disable_rendering(true);
          }
        }  // if (can_rewrite)
      }  // if (partition_size > 1)
    }
  }

  const UrlSegmentEncoder* encoder() const override {
    return filter_->encoder();
  }
  const char* id() const override { return filter_->id(); }
  OutputResourceKind kind() const override { return kRewrittenResource; }

  // A fetch concatenates whatever inputs its URL names, while only
  // PartitionImpl() applies the rules that decide which scripts may be
  // combined, so a fetch's result must not become the entry that HTML
  // rewrites of the same inputs read.
  bool FetchWritesPartition() const override { return false; }

  // A script that cannot be fetched is declared empty in the fetched
  // combination (see JsCombiner::WriteUnavailablePiece), so the rest of the
  // page's scripts still run.
  bool FetchCombinesAvailableInputs() const override { return true; }

  // Which scripts may be combined depends on the page's charset and on each
  // <script> element's charset attribute, not only on the scripts, so pages
  // that differ in any of them must not share a metadata cache entry. These
  // values are page text, so they enter the key as a hash.
  GoogleString CacheKeySuffix() const override {
    GoogleString charsets;
    StrAppend(&charsets, IntegerToString(combiner_.containing_charset().size()),
              ":", combiner_.containing_charset());
    for (const GoogleString& charset : elements_charsets_) {
      StrAppend(&charsets, "/", IntegerToString(charset.size()), ":", charset);
    }
    LowerString(&charsets);
    // The version is updated to make sure certain bugfixes actually deploy,
    // and we don't end up using old broken cached version.
    return StrCat("v9_", FindServerContext()->lock_hasher()->Hash(charsets));
  }

 private:
  // If we can combine, put the result into outputs and then reset
  // the context (and the combiner) so we start with a fresh slate
  // for any new slots.
  void FinalizePartition(OutputPartitions* partitions, CachedResult* partition,
                         OutputResourceVector* outputs) {
    if (partition != nullptr) {
      OutputResourcePtr combination_output(combiner_.MakeOutput());
      if (combination_output.get() == nullptr) {
        partitions->mutable_partition()->RemoveLast();
      } else {
        combination_output->UpdateCachedResultPreservingInputInfo(partition);
        outputs->push_back(combination_output);
      }
      Reset();
    }
  }

  // Create an element for the combination of all the elements in the
  // partition. Insert it before first one.
  void MakeCombinedElement(const CachedResult* partition) {
    int first_index = partition->input(0).index();
    HtmlResourceSlot* first_slot =
        static_cast<HtmlResourceSlot*>(slot(first_index).get());
    HtmlElement* combine_element =
        Driver()->NewElement(nullptr,  // no parent yet.
                             HtmlName::kScript);
    Driver()->InsertNodeBeforeNode(first_slot->element(), combine_element);
    Driver()->AddAttribute(
        combine_element, HtmlName::kSrc,
        ResourceSlot::RelativizeOrPassthrough(
            Driver()->options(), partition->url(), first_slot->url_relativity(),
            Driver()->base_url()));
  }

  // Make a script element with eval(<variable name>), and replace
  // the existing element with it.
  void MakeScriptElement(int slot_index) {
    HtmlResourceSlot* html_slot =
        static_cast<HtmlResourceSlot*>(slot(slot_index).get());
    // Create a new element that doesn't have any children the
    // original element had.
    HtmlElement* original = html_slot->element();
    HtmlElement* element = Driver()->NewElement(nullptr, HtmlName::kScript);
    Driver()->InsertNodeBeforeNode(original, element);
    GoogleString var_name =
        filter_->VarName(Driver(), html_slot->resource()->url());
    HtmlNode* script_code =
        Driver()->NewCharactersNode(element, StrCat("eval(", var_name, ");"));
    Driver()->AppendChild(element, script_code);
    html_slot->RequestDeleteElement();
  }

  JsCombineFilter::JsCombiner combiner_;
  JsCombineFilter* filter_;
  bool fresh_combination_;
  // Each of the elements for the resources being combined are added to this
  // vector, but those elements will be free'd after the end of the document,
  // though this context might survive past that (as it's an asynchronous
  // rewriting thread). Therefore the contents of this vector are not usable
  // in any of the rewriting callbacks: Partition, Rewrite, and Render.
  std::vector<HtmlElement*> elements_;
  StringVector elements_charsets_;  // charset for each element added, if any.
};

bool JsCombineFilter::JsCombiner::WritePiece(int index, int num_pieces,
                                             const Resource* input,
                                             OutputResource* combination,
                                             Writer* writer,
                                             MessageHandler* handler) {
  // Minify if needed.
  StringPiece not_escaped = input->ExtractUncompressedContents();

  // TODO(morlovich): And now we're not updating some stats instead.
  // Factor out that bit in JsFilter.
  const RewriteOptions* options = rewrite_driver_->options();
  if (options->Enabled(RewriteOptions::kRewriteJavascriptExternal)) {
    JavascriptCodeBlock* code_block = BlockForResource(input);
    if (code_block->successfully_rewritten()) {
      not_escaped = code_block->rewritten_code();
    }
  }

  // We write out code of each script into a variable, named after the URL the
  // page evaluates (see NameUrl()).
  writer->Write(
      StrCat("var ",
             JsCombineFilter::VarName(rewrite_driver_, NameUrl(index, input)),
             " = "),
      handler);

  GoogleString escaped;
  JavascriptCodeBlock::ToJsStringLiteral(not_escaped, &escaped);

  writer->Write(escaped, handler);
  writer->Write(";\n", handler);
  return true;
}

// The page evaluates one variable per script, so a script left out of the
// combination is declared as empty code: evaluating it does nothing, as when
// the browser cannot load that script.
bool JsCombineFilter::JsCombiner::WriteUnavailablePiece(
    int index, int /*num_pieces*/, const Resource* input,
    OutputResource* /*combination*/, Writer* writer, MessageHandler* handler) {
  return writer->Write(
      StrCat("var ",
             JsCombineFilter::VarName(rewrite_driver_, NameUrl(index, input)),
             " = \"\";\n"),
      handler);
}

// The name comes from the input URL as the combined URL names it, the one the
// page evaluates. An input that is itself a .pagespeed. resource is rebuilt
// into a resource whose URL carries the hash of what was rebuilt; when the
// rebuild falls back to the unoptimized original, or the input changed since
// the page was rewritten, that is not the hash the page uses. When rewriting
// HTML, the page evaluates the name of the slot's resource, which is the input.
GoogleString JsCombineFilter::JsCombiner::NameUrl(int index,
                                                  const Resource* input) const {
  if (requested_urls_ != nullptr && index >= 0 &&
      index < static_cast<int>(requested_urls_->size())) {
    return (*requested_urls_)[index];
  }
  return input->url();
}

JavascriptCodeBlock* JsCombineFilter::JsCombiner::BlockForResource(
    const Resource* input) {
  std::pair<CodeBlockMap::iterator, bool> insert_result =
      code_blocks_.insert(CodeBlockMap::value_type(input, nullptr));

  if (insert_result.second) {
    // Actually inserted, so we need a value.
    if (config_.get() == nullptr) {
      config_.reset(JavascriptFilter::InitializeConfig(rewrite_driver_));
    }

    std::unique_ptr<JavascriptCodeBlock> new_block =
        std::make_unique<JavascriptCodeBlock>(
            input->ExtractUncompressedContents(), config_.get(), input->url(),
            rewrite_driver_->message_handler());
    new_block->Rewrite();
    insert_result.first->second = new_block.release();
  }
  return insert_result.first->second;
}

JsCombineFilter::JsCombineFilter(RewriteDriver* driver)
    : RewriteFilter(driver),
      script_scanner_(driver),
      script_depth_(0),
      current_js_script_(nullptr),
      context_(MakeContext()) {}

JsCombineFilter::~JsCombineFilter() {}

void JsCombineFilter::InitStats(Statistics* statistics) {
  statistics->AddVariable(kJsFileCountReduction);
}

bool JsCombineFilter::IsLikelyStrictMode(
    const pagespeed::js::JsTokenizerPatterns* jstp, StringPiece input) {
  pagespeed::js::JsTokenizer tokenizer(jstp, input);

  // The prolog is spec'd as a sequence of expression statements
  // consisting only of string literals at beginning of a scope.
  // If one of them is 'use strict' then it indicates strict mode.
  // Rather than worry about finer points of the grammar we basically
  // accept any mixture of strings, semicolons and whitespace.
  while (true) {
    StringPiece token_text;
    JsKeywords::Type token_type = tokenizer.NextToken(&token_text);
    switch (token_type) {
      case JsKeywords::kComment:
      case JsKeywords::kWhitespace:
      case JsKeywords::kLineSeparator:
      case JsKeywords::kSemiInsert:
        // All of these can occur in prologue sections (but not quite that
        // freely).
        break;
      case JsKeywords::kOperator:
        // ; may also be OK, but other stuff isn't.
        if (token_text != ";") {
          return false;
        }
        break;
      case JsKeywords::kStringLiteral:
        if (token_text == "'use strict'" || token_text == "\"use strict\"") {
          return true;
        }
        break;
      default:
        return false;
    }
  }
}

bool JsCombineFilter::HasTopLevelLexicalDeclaration(
    const pagespeed::js::JsTokenizerPatterns* jstp, StringPiece input) {
  pagespeed::js::JsTokenizer tokenizer(jstp, input);

  // Count nesting of (), [] and {} (template interpolations are inside the
  // template literal tokens and need no counting). Anything declared at depth
  // zero is a top-level declaration. This errs towards saying yes: a class
  // expression such as "var C = class {}" is reported too, which only costs a
  // missed combination.
  int depth = 0;
  bool after_member_dot = false;
  while (true) {
    StringPiece token_text;
    JsKeywords::Type token_type = tokenizer.NextToken(&token_text);
    switch (token_type) {
      case JsKeywords::kComment:
      case JsKeywords::kWhitespace:
      case JsKeywords::kLineSeparator:
      case JsKeywords::kSemiInsert:
        break;
      case JsKeywords::kEndOfInput:
        return false;
      case JsKeywords::kError:
        // Can't tell what the file does; be conservative.
        return true;
      case JsKeywords::kOperator:
        if (token_text == "(" || token_text == "[" || token_text == "{") {
          ++depth;
        } else if (token_text == ")" || token_text == "]" ||
                   token_text == "}") {
          if (depth > 0) {
            --depth;
          }
        }
        after_member_dot = (token_text == "." || token_text == "?.");
        break;
      case JsKeywords::kConst:
      case JsKeywords::kLet:
      case JsKeywords::kClass:
        if (depth == 0 && !after_member_dot) {
          return true;
        }
        after_member_dot = false;
        break;
      case JsKeywords::kIdentifier:
        // The tokenizer reports "let" as a keyword only in some positions
        // (e.g. not right after "}" on the same line, nor before a non-ASCII
        // name), so also look at the identifier's text.
        if (depth == 0 && !after_member_dot && token_text == "let") {
          return true;
        }
        after_member_dot = false;
        break;
      default:
        after_member_dot = false;
        break;
    }
  }
}

void JsCombineFilter::StartDocumentImpl() {}

void JsCombineFilter::StartElementImpl(HtmlElement* element) {
  HtmlElement::Attribute* src = nullptr;
  ScriptTagScanner::ScriptClassification classification =
      script_scanner_.ParseScriptElement(element, &src);
  switch (classification) {
    case ScriptTagScanner::kNonScript:
      if (script_depth_ > 0) {
        // We somehow got some tag inside a script. Be conservative ---
        // it may be meaningful so we don't want to destroy it;
        // so flush the complete things before us, and call it a day.
        if (context_->HasElementLast(current_js_script_)) {
          context_->RemoveLastElement();
        }
        NextCombination();
      }
      break;

    case ScriptTagScanner::kJavaScript:
      ConsiderJsForCombination(element, src);
      ++script_depth_;
      break;

    case ScriptTagScanner::kUnknownScript:
    case ScriptTagScanner::kJavaScriptModule:
      // Barriers, both deliberately. Unknown types are something like
      // vbscript. Modules have isolated top-level scope, implicit strict
      // mode, and deferred execution, none of which the eval-based
      // combination strategy can represent (import is a SyntaxError inside
      // eval). The depth increment must match EndElementImpl's unconditional
      // decrement for every </script>.
      NextCombination();
      ++script_depth_;
      break;
  }
}

void JsCombineFilter::EndElementImpl(HtmlElement* element) {
  if (element->keyword() == HtmlName::kScript) {
    --script_depth_;
    if (script_depth_ == 0) {
      current_js_script_ = nullptr;
    }
  }
}

void JsCombineFilter::IEDirective(HtmlIEDirectiveNode* directive) {
  NextCombination();
}

void JsCombineFilter::CharactersImpl(HtmlCharactersNode* characters) {
  // If a script has non-whitespace data inside of it, we cannot
  // replace its contents with a call to eval, as they may be needed.
  if (script_depth_ > 0 && !OnlyWhitespace(characters->contents())) {
    if (context_->HasElementLast(current_js_script_)) {
      context_->RemoveLastElement();
      NextCombination();
    }
  }
}

void JsCombineFilter::Flush() {
  // We try to combine what we have thus far the moment we see a flush.
  // This serves two purposes:
  // 1) Let's us edit elements while they are still rewritable,
  //    but as late as possible.
  // 2) Ensures we do combine eventually (as we will get a flush at the end of
  //    parsing).
  NextCombination();
}

// Determine if we can add this script to the combination or not.
// If not, call NextCombination() to write out what we've got and then
// reset.
void JsCombineFilter::ConsiderJsForCombination(HtmlElement* element,
                                               HtmlElement::Attribute* src) {
  // Combining replaces each original <script src> with an inline
  // <script>eval(...)</script> bootstrap, so both eval and inline scripts
  // must be permitted by the page's CSP; otherwise browsers block the
  // bootstraps and the combined scripts silently never execute.
  if (!driver()->content_security_policy().PermitsEval() ||
      !CspPermitsInlineScript()) {
    driver()->InsertDebugComment(
        "Not considering JS combining since CSP forbids eval or inline "
        "scripts",
        element);
    context_->Reset();
    return;
  }

  // Worst-case scenario is if we somehow ended up with nested scripts.
  // In this case, we just give up entirely.
  if (script_depth_ > 0) {
    driver()->WarningHere("Nested <script> elements");
    context_->Reset();
    return;
  }

  // Opening a new script normally...
  current_js_script_ = element;

  // Now we may have something that's not combinable; in those cases we would
  // like to flush as much as possible.
  // TODO(morlovich): if we stick with the current eval-based strategy, this
  // is way too conservative, as we keep multiple script elements for
  // actual execution.

  // If our current script may be inside a <noscript>, <noembed> or
  // <noframes>, which browsers may read as text, we should not be making it
  // runnable, nor combine it with the page's scripts. A script inside a
  // <template> is a barrier too: in a plain template it is inert, and in a
  // declarative shadow root it runs as part of that shadow tree. Combining
  // it would make it run with the page's scripts, or would write the
  // combined script inside the template, where the page's scripts would
  // never run.
  if (IsInsideSometimesLiteralElement(element) ||
      NearestTemplateAncestor(element) != nullptr) {
    NextCombination();
    return;
  }

  // A script whose text is in the passed-through rest of the page is a
  // barrier: replacing it would leave that text as page content.
  if (driver()->IsPassedThroughElement(element)) {
    NextCombination();
    return;
  }

  // An inline script.
  if (src == nullptr || src->DecodedValueOrNull() == nullptr) {
    NextCombination();
    return;
  }

  // Don't combine scripts with the data-pagespeed-no-defer attribute.
  if (element->FindAttribute(HtmlName::kDataPagespeedNoDefer) != nullptr ||
      element->FindAttribute(HtmlName::kPagespeedNoDefer) != nullptr) {
    NextCombination();
    return;
  }

  // We do not try to merge in a <script with async/defer> or for/event.
  // TODO(morlovich): is it worth combining multiple scripts with
  // async/defer if the flags are the same?
  if (script_scanner_.ExecutionMode(element) != script_scanner_.kExecuteSync) {
    NextCombination();
    return;
  }

  // Combining stringifies each script into a variable inside a shared file
  // and deletes the original element along with its integrity= attribute,
  // silently discarding the author's SRI guarantee (the per-file hash could
  // never match the combined bytes anyway). Treat it as a barrier.
  if (ScriptTagScanner::HasIntegrityAttribute(element)) {
    NextCombination();
    return;
  }

  // The combined element is a bare <script>, so an attribute the browser
  // or the page acts on would be lost. nomodule is a barrier: without it a
  // legacy bundle runs in modern browsers too. So are crossorigin (the CORS
  // mode of the fetch), nonce (a nonce-based CSP already stops combining
  // above; this also covers a policy the filter has not seen) and data-*
  // attributes, which document.currentScript.dataset readers depend on.
  // Attributes that change nothing about how the combined code runs are
  // ignored, so that the ids and hints common CMSes put on every script do
  // not turn combining off.
  static const char* const kIgnorableAttributes[] = {
      "src",          "type",           "charset",          "language",
      "id",           "class",          "referrerpolicy",   "fetchpriority",
      "data-cfasync", "data-noptimize", "data-no-optimize", "data-wp-strategy",
  };
  for (const HtmlElement::Attribute& attr : element->attributes()) {
    const StringPiece name = attr.name_str();
    if (StringCaseEqual(name, "nomodule")) {
      NextCombination();
      return;
    }
    bool ignorable = false;
    for (const char* ignorable_name : kIgnorableAttributes) {
      if (StringCaseEqual(name, ignorable_name)) {
        ignorable = true;
        break;
      }
    }
    if (!ignorable) {
      NextCombination();
      return;
    }
  }

  // Now we see if policy permits us merging this element with previous ones.
  context_->AddElement(element, src);
}

GoogleString JsCombineFilter::VarName(const RewriteDriver* driver,
                                      const GoogleString& url) {
  // We want to apply any rewrite mappings, since they can change the directory
  // and hence affect variable names.
  GoogleString output_url;

  GoogleString domain_out;  // ignored.
  GoogleUrl resource_url(url);
  // We can't generally use the preexisting UrlPartnership in the
  // ResourceCombiner since during the .pagespeed. resource fetch it's not
  // filled in.
  UrlPartnership::FindResourceDomain(
      driver->base_url(), driver->server_context()->url_namer(),
      driver->options(), &resource_url, &domain_out, driver->message_handler());
  if (resource_url.IsWebValid()) {
    resource_url.Spec().CopyToString(&output_url);
  } else {
    LOG(DFATAL) << "Somehow got invalid URL in JsCombineFilter::VarName:"
                << resource_url.UncheckedSpec() << " starting from:" << url;
    output_url = url;
  }

  // We hash the non-host portion of URL to keep it consistent when sharding.
  // This is safe since we never include URLs from different hosts in a single
  // combination.
  GoogleString url_hash = JavascriptCodeBlock::JsUrlHash(
      output_url, driver->server_context()->hasher());

  return StrCat("mod_pagespeed_", url_hash);
}

JsCombineFilter::Context* JsCombineFilter::MakeContext() {
  return new Context(driver(), this);
}

RewriteContext* JsCombineFilter::MakeRewriteContext() { return MakeContext(); }

JsCombineFilter::JsCombiner* JsCombineFilter::combiner() const {
  return context_->combiner();
}

// In async flow, tell the rewrite_driver to write out the last
// combination, and reset our context to a new one.
// In sync flow, just write out what we have so far, and then
// reset the context.
void JsCombineFilter::NextCombination() {
  // Re-check the CSP here, since a stricter policy can arrive mid-document
  // after scripts were already accumulated into the context.
  if (!context_->empty() && driver()->content_security_policy().PermitsEval() &&
      CspPermitsInlineScript()) {
    // The combination is decided by the charset known at hand-off.
    context_->combiner()->set_containing_charset(
        driver()->containing_charset());
    driver()->InitiateRewrite(context_.release());
    context_.reset(MakeContext());
  }
  context_->Reset();
}

}  // namespace net_instaweb

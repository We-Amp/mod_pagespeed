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

#include "net/instaweb/rewriter/public/cache_extender.h"

#include <memory>

#include "base/logging.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/javascript_code_block.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/resource_tag_scanner.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/script_tag_scanner.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/single_rewrite_context.h"
#include "net/instaweb/rewriter/public/srcset_slot.h"
#include "net/instaweb/rewriter/public/url_namer.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/semantic_type.h"
#include "pagespeed/opt/logging/enums.pb.h"
#include "pagespeed/opt/logging/log_record.h"

namespace net_instaweb {
class MessageHandler;

// names for Statistics variables.
const char CacheExtender::kCacheExtensions[] = "cache_extensions";
const char CacheExtender::kNotCacheable[] = "not_cacheable";

// We do not want to bother to extend the cache lifetime for any resource
// that is already cached for a month.
const int64 kMinThresholdMs = Timer::kMonthMs;

const char kIntegrityCrossHostMessage[] =
    "Not cache-extending resource with integrity: rewritten URL would be on "
    "another host";
const char kIntegrityOtherOriginMessage[] =
    "Not cache-extending resource with integrity: it is not on the page's "
    "origin";

class CacheExtender::Context : public SingleRewriteContext {
 public:
  // `has_integrity`: the element that names the resource carries integrity=.
  Context(RewriteDriver::InputRole input_role, bool has_integrity,
          CacheExtender* extender, RewriteDriver* driver,
          RewriteContext* parent)
      : SingleRewriteContext(driver, parent, nullptr /* no resource context */),
        input_role_(input_role),
        has_integrity_(has_integrity),
        extender_(extender) {}
  ~Context() override {}

  bool PolicyPermitsRendering() const override;
  void Render() override;
  void RewriteSingle(const ResourcePtr& input,
                     const OutputResourcePtr& output) override;
  const char* id() const override { return extender_->id(); }
  OutputResourceKind kind() const override { return kOnTheFlyResource; }

  // Elements with and without integrity= can get different answers for one
  // resource, so they do not share a metadata entry.
  GoogleString CacheKeySuffix() const override {
    return has_integrity_ ? "integrity" : "";
  }

  // A fetch extends a file of any lifetime. It stores that answer only when
  // an element without integrity= gets the same one: such an element reads
  // the entry, and a file that already has a long lifetime keeps its URL
  // there.
  bool FetchWritesPartition() const override {
    return extends_without_integrity_ &&
           SingleRewriteContext::FetchWritesPartition();
  }

  void FixFetchFallbackHeaders(const CachedResult& cached_result,
                               ResponseHeaders* headers) override {
    SingleRewriteContext::FixFetchFallbackHeaders(cached_result, headers);
    if (num_slots() != 1 || slot(0)->resource().get() == nullptr) {
      return;
    }
    ResourcePtr input_resource(slot(0)->resource());

    if (ShouldAddCanonical(input_resource)) {
      AddLinkRelCanonicalForFallbackHeaders(headers);
    }
  }

  // We only add link: rel = canonical to images and PDF; people don't normally
  // use search engines to look for .css and .js files, so adding it
  // there would just be a waste of bytes.
  bool ShouldAddCanonical(const ResourcePtr& input_resource) {
    return input_resource->type() != nullptr &&
           (input_resource->type()->IsImage() ||
            input_resource->type()->type() == ContentType::kPdf);
  }

 private:
  RewriteDriver::InputRole input_role_;
  const bool has_integrity_;
  // On a fetch: whether the rules for an element without integrity= extend
  // the file too. Set in RewriteSingle().
  bool extends_without_integrity_ = false;
  CacheExtender* extender_;
  Context(const Context&) = delete;
  Context& operator=(const Context&) = delete;
};

CacheExtender::CacheExtender(RewriteDriver* driver) : RewriteFilter(driver) {
  Statistics* stats = server_context()->statistics();
  extension_count_ = stats->GetVariable(kCacheExtensions);
  not_cacheable_count_ = stats->GetVariable(kNotCacheable);
}

CacheExtender::~CacheExtender() {}

void CacheExtender::InitStats(Statistics* statistics) {
  statistics->AddVariable(kCacheExtensions);
  statistics->AddVariable(kNotCacheable);
}

bool CacheExtender::ShouldRewriteResource(const ResponseHeaders* headers,
                                          int64 now_ms,
                                          const ResourcePtr& input_resource,
                                          const StringPiece& url,
                                          bool any_lifetime,
                                          CachedResult* result) const {
  const ContentType* input_resource_type = input_resource->type();
  if (input_resource_type == nullptr) {
    return false;
  }
  if (input_resource_type->type() == ContentType::kJavascript &&
      driver()->options()->avoid_renaming_introspective_javascript() &&
      JavascriptCodeBlock::UnsafeToRename(
          input_resource->ExtractUncompressedContents())) {
    CHECK(result != nullptr);
    result->add_debug_message(JavascriptCodeBlock::kIntrospectionComment);
    return false;
  }
  if ((headers->CacheExpirationTimeMs() - now_ms) < kMinThresholdMs) {
    // This also includes the case where a previous filter rewrote this.
    return true;
  }
  UrlNamer* url_namer = driver()->server_context()->url_namer();
  GoogleUrl origin_gurl(url);

  // We won't initiate a CacheExtender::Context with a pagespeed
  // resource URL.  However, an upstream filter might have rewritten
  // the resource after we queued the request, but before our
  // context is asked to rewrite it.  So we have to check again now
  // that the resource URL is finalized.
  if (server_context()->IsPagespeedResource(origin_gurl)) {
    return false;
  }

  if (any_lifetime) {
    return true;
  }

  if (url_namer->ProxyMode() == UrlNamer::ProxyExtent::kFull) {
    return !url_namer->IsProxyEncoded(origin_gurl);
  }
  const DomainLawyer* lawyer = driver()->options()->domain_lawyer();

  // We return true for IsProxyMapped because when reconstructing
  // MAPPED_DOMAIN/file.pagespeed.ce.HASH.ext we won't be changing
  // the domain (WillDomainChange==false) but we want this function
  // to return true so that we can reconstruct the cache-extension and
  // serve the result with long public caching.  Without IsProxyMapped,
  // we'd serve the result with cache-control:private,max-age=300.
  return lawyer->IsProxyMapped(origin_gurl) ||
         lawyer->WillDomainChange(origin_gurl);
}

void CacheExtender::StartElementImpl(HtmlElement* element) {
  resource_tag_scanner::UrlCategoryVector attributes;
  resource_tag_scanner::ScanElement(element, driver()->options(), &attributes);

  for (auto& attribute : attributes) {
    bool may_load = false;
    RewriteDriver::InputRole input_role = RewriteDriver::InputRole::kUnknown;

    switch (attribute.category) {
      case semantic_type::kStylesheet:
        may_load = driver()->MayCacheExtendCss();
        input_role = RewriteDriver::InputRole::kStyle;
        break;
      case semantic_type::kImage:
        may_load = driver()->MayCacheExtendImages();
        input_role = RewriteDriver::InputRole::kImg;
        break;
      case semantic_type::kScript: {
        may_load = driver()->MayCacheExtendScripts();
        input_role = RewriteDriver::InputRole::kScript;
        // A module keeps its src. Browsers key modules by URL, and other
        // modules import the entry by its original name, so a renamed entry
        // is fetched and evaluated twice. (Under MapRewriteDomain or
        // ShardDomain the new URL would also move it to another host, where
        // its CORS-mode fetch and relative imports break.)
        HtmlElement::Attribute* script_src;
        ScriptTagScanner scanner(driver());
        if (may_load && scanner.ParseScriptElement(element, &script_src) ==
                            ScriptTagScanner::kJavaScriptModule) {
          may_load = false;
        }
        break;
      }
      default:
        // Does the url in the attribute end in .pdf, ignoring query params?
        if (attribute.url->DecodedValueOrNull() != nullptr &&
            driver()->MayCacheExtendPdfs()) {
          GoogleUrl url(driver()->base_url(),
                        attribute.url->DecodedValueOrNull());
          if (url.IsWebValid() &&
              StringCaseEndsWith(url.LeafSansQuery(),
                                 kContentTypePdf.file_extension())) {
            may_load = true;
          }
        }
        break;
    }

    // A cache-extended URL is encoded with UrlNamer::kSharded, so under
    // MapRewriteDomain or ShardDomain it lands on another host. A no-cors
    // script or stylesheet fetch gets an opaque response from the new host,
    // and the browser blocks a subresource whose integrity cannot be
    // enforced — even when the bytes match. Leave a resource carrying
    // integrity= on its origin host. (Modules are never extended; see
    // above.) A resource on another origin than the page's is left alone too:
    // it is fetched in CORS mode, and nothing says that the extended URL
    // answers with the Access-Control-Allow-Origin header that this needs.
    bool has_integrity = false;
    if (may_load && attribute.url->DecodedValueOrNull() != nullptr &&
        (attribute.category == semantic_type::kScript ||
         attribute.category == semantic_type::kStylesheet) &&
        ScriptTagScanner::HasIntegrityAttribute(element)) {
      GoogleUrl integrity_gurl(driver()->base_url(),
                               attribute.url->DecodedValueOrNull());
      if (driver()->options()->domain_lawyer()->WillDomainChange(
              integrity_gurl)) {
        driver()->InsertDebugComment(kIntegrityCrossHostMessage, element);
        may_load = false;
      } else if (integrity_gurl.IsWebValid() &&
                 integrity_gurl.Origin() != driver()->google_url().Origin()) {
        driver()->InsertDebugComment(kIntegrityOtherOriginMessage, element);
        may_load = false;
      }
      has_integrity = true;
    }
    if (!may_load) {
      continue;
    }

    // TODO(jmarantz): We ought to be able to domain-shard even if the
    // resources are non-cacheable or privately cacheable.
    if (driver()->IsRewritable(element)) {
      const char* url_str = attribute.url->DecodedValueOrNull();
      ResourcePtr input_resource(CreateInputResourceOrInsertDebugComment(
          url_str, input_role, element));
      if (input_resource.get() == nullptr) {
        continue;
      }

      GoogleUrl input_gurl(input_resource->url());
      if (server_context()->IsPagespeedResource(input_gurl)) {
        continue;
      }

      ResourceSlotPtr slot(
          driver()->GetSlot(input_resource, element, attribute.url));
      Context* context = new Context(input_role, has_integrity, this, driver(),
                                     nullptr /* not nested */);
      context->AddSlot(slot);
      driver()->InitiateRewrite(context);
    }
  }

  if (element->keyword() == HtmlName::kSource && element->parent() != nullptr &&
      element->parent()->keyword() == HtmlName::kPicture &&
      driver()->options()->rewrite_picture_sources() &&
      driver()->MayCacheExtendImages()) {
    for (HtmlName::Keyword name : {HtmlName::kSrcset, HtmlName::kDataSrcset}) {
      HtmlElement::Attribute* list = element->FindAttribute(name);
      if (list != nullptr && (name == HtmlName::kSrcset ||
                              driver()->options()->rewrite_data_srcset())) {
        ExtendSrcSet(
            driver()->GetCheckedSrcSetSlotCollection(this, element, list));
      }
    }
  }
  if (element->keyword() == HtmlName::kImg &&
      driver()->MayCacheExtendImages()) {
    HtmlElement::Attribute* srcset = element->FindAttribute(HtmlName::kSrcset);
    if (srcset != nullptr) {
      ExtendSrcSet(driver()->GetSrcSetSlotCollection(this, element, srcset));
    }
    HtmlElement::Attribute* data_srcset =
        element->FindAttribute(HtmlName::kDataSrcset);
    if (data_srcset != nullptr && driver()->options()->rewrite_data_srcset()) {
      ExtendSrcSet(
          driver()->GetCheckedSrcSetSlotCollection(this, element, data_srcset));
    }
  }
}

void CacheExtender::ExtendSrcSet(
    const SrcSetSlotCollectionPtr& slot_collection) {
  if (slot_collection.get() == nullptr) {
    return;
  }
  for (int i = 0; i < slot_collection->num_image_candidates(); ++i) {
    SrcSetSlot* slot = slot_collection->slot(i);
    // slot will be null if resource could not be created due to URL parsing
    // or being against our policy (not authorized domain, etc).
    if (slot == nullptr) {
      continue;
    }
    Context* context =
        new Context(RewriteDriver::InputRole::kImg, false /* no integrity */,
                    this, driver(), nullptr /* !nested */);
    context->AddSlot(RefCountedPtr<ResourceSlot>(slot));
    driver()->InitiateRewrite(context);
  }
}

bool CacheExtender::ComputeOnTheFly() const { return true; }

void CacheExtender::Context::RewriteSingle(
    const ResourcePtr& input_resource,
    const OutputResourcePtr& output_resource) {
  if (ShouldAddCanonical(input_resource)) {
    AddLinkRelCanonical(input_resource, output_resource->response_headers());
  }
  // A fetch does not know which element named the URL, so it takes any
  // lifetime: the long lifetime of the answer depends on the hash in the
  // requested URL matching the content.
  if (IsFetchRewrite()) {
    CachedResult unused;
    extends_without_integrity_ = extender_->ShouldRewriteResource(
        input_resource->response_headers(),
        FindServerContext()->timer()->NowMs(), input_resource,
        input_resource->url(), false /* any_lifetime */, &unused);
  }
  RewriteDone(extender_->RewriteLoadedResource(
                  input_resource, output_resource,
                  has_integrity_ || IsFetchRewrite() /* any_lifetime */,
                  has_integrity_, mutable_output_partition(0)),
              0);
}

bool CacheExtender::Context::PolicyPermitsRendering() const {
  if (num_output_partitions() == 1 && output(0).get() != nullptr &&
      output(0)->has_hash()) {
    // This uses the InputRole rather than CspDirective variant to
    // handle kUnknown (and to get bonus handling of kReconstruction,
    // which wouldn't actually call this, but for which we still need to
    // override).
    return Driver()->IsLoadPermittedByCsp(GoogleUrl(output(0)->url()),
                                          input_role_);
  }
  return true;  // e.g. failure cases -> still want to permit error to render.
}

void CacheExtender::Context::Render() {
  if (num_output_partitions() == 1 && output_partition(0)->optimizable()) {
    extender_->extension_count_->Add(1);
    // Log applied rewriter id. Here, we care only about non-nested
    // cache extensions, and that too, those occurring in synchronous
    // flows only.
    if (Driver() != nullptr) {
      ResourceSlotPtr the_slot = slot(0);
      if (the_slot->resource().get() != nullptr &&
          the_slot->resource()->type() != nullptr) {
        const char* filter_id = id();
        const ContentType* type = the_slot->resource()->type();
        if (type->type() == ContentType::kCss) {
          filter_id = RewriteOptions::FilterId(RewriteOptions::kExtendCacheCss);
        } else if (type->type() == ContentType::kJavascript) {
          filter_id =
              RewriteOptions::FilterId(RewriteOptions::kExtendCacheScripts);
        } else if (type->IsImage() || type->IsSvg()) {  // SVG: rename only
          filter_id =
              RewriteOptions::FilterId(RewriteOptions::kExtendCacheImages);
        }
        // TODO(anupama): Log cache extension for pdfs etc.
        Driver()->log_record()->SetRewriterLoggingStatus(
            filter_id, the_slot->resource()->url(),
            RewriterApplication::APPLIED_OK);
      }
    }
  }
}

RewriteResult CacheExtender::RewriteLoadedResource(
    const ResourcePtr& input_resource, const OutputResourcePtr& output_resource,
    // TODO(jmaessen): does this belong in CacheExtender::Context? to this
    // method and ShouldRewriteResource.
    bool any_lifetime, bool has_integrity, CachedResult* result) {
  CHECK(input_resource->loaded());

  MessageHandler* message_handler = driver()->message_handler();
  const ResponseHeaders* headers = input_resource->response_headers();
  GoogleString url = input_resource->url();
  int64 now_ms = server_context()->timer()->NowMs();

  // See if the resource is cacheable; and if so whether there is any need
  // to cache extend it.
  bool ok = false;
  // Assume that it may have cookies; see comment in
  // CacheableResourceBase::IsValidAndCacheableImpl.
  RequestHeaders::Properties req_properties;
  const ContentType* output_type = nullptr;
  if (!server_context()->http_cache()->force_caching() &&
      !headers->IsProxyCacheable(
          req_properties,
          ResponseHeaders::GetVaryOption(driver()->options()->respect_vary()),
          ResponseHeaders::kNoValidator)) {
    // Note: RewriteContextTest.PreserveNoCacheWithFailedRewrites
    // relies on CacheExtender failing rewrites in this case.
    // If you change this behavior that test MUST be updated as it covers
    // security.
    not_cacheable_count_->Add(1);
  } else if (ShouldRewriteResource(headers, now_ms, input_resource, url,
                                   any_lifetime, result)) {
    // We must be careful what Content-Types we allow to be cache extended.
    // Specifically, we do not want to cache extend any Content-Types that
    // could execute scripts when loaded in a browser because that could
    // open XSS vectors in case of system misconfiguration.
    //
    // In particular, if somehow a.com/b.com (incorrectly) authorize each other
    // as trusted in the DomainLawyer an external fetch of
    // a.com/,hb.com,_evil.html.pagespeed.ce.html, would run b.com's content
    // inside a.com's domain, getting access to a.com frames.
    //
    // We whitelist a set of safe Content-Types here.
    //
    // TODO(sligocki): Should we whitelist more Content-Types as well?
    // We would also have to find and rewrite the URLs to these resources
    // if we want to cache extend them.
    const ContentType* input_type = input_resource->type();
    if (input_type->IsImage() ||  // images get sniffed only to other images
        input_type->IsSvg() ||    // renamed only: type and bytes stay unchanged
        (input_type->type() == ContentType::kPdf &&
         driver()->MayCacheExtendPdfs()) ||  // Don't accept PDFs by default.
        input_type->type() == ContentType::kCss ||  // CSS + JS left as-is.
        input_type->type() == ContentType::kJavascript) {
      output_type = input_type;
      ok = true;
    } else {
      // Fail to cache extend a file that isn't an approved type.
      ok = false;

      // If we decide not to fail to cache extend unapproved types, we
      // should convert their Content-Type to text/plain because as per
      // http://mimesniff.spec.whatwg.org/ it will never get turned into
      // anything dangerous.
      output_type = &kContentTypeText;
    }
  }

  if (!ok) {
    return kRewriteFailed;
  }

  GoogleUrl output_base(output_resource->resolved_base());
  if (has_integrity && (driver()->server_context()->url_namer()->ProxyMode() ==
                            UrlNamer::ProxyExtent::kFull ||
                        output_base.Origin() != GoogleUrl(url).Origin())) {
    // The new URL would be on another host.
    return kRewriteFailed;
  }

  StringPiece contents(input_resource->ExtractUncompressedContents());
  GoogleString transformed_contents;
  StringWriter writer(&transformed_contents);
  GoogleUrl input_resource_gurl(input_resource->url());
  if (output_type->type() == ContentType::kCss) {
    switch (driver()->ResolveCssUrls(input_resource_gurl,
                                     output_resource->resolved_base(), contents,
                                     &writer, message_handler)) {
      case RewriteDriver::kNoResolutionNeeded:
        break;
      case RewriteDriver::kWriteFailed:
        return kRewriteFailed;
      case RewriteDriver::kSuccess:
        if (has_integrity && contents != transformed_contents) {
          // The browser checks the hash of the file as the origin sends it.
          return kRewriteFailed;
        }
        // TODO(jmarantz): find a mechanism to write this directly into
        // the HTTPValue so we can reduce the number of times that we
        // copy entire resources.
        contents = transformed_contents;
        break;
    }
  }

  server_context()->MergeNonCachingResponseHeaders(input_resource,
                                                   output_resource);
  if (output_type->IsSvg()) {
    // SVG can carry script. The origin's own policy (copied by the merge
    // above) is kept and sandbox is added: browsers enforce every
    // Content-Security-Policy header, so adding one only tightens. A hashed
    // SVG resource cannot run script in the serving origin if it is opened
    // as a document.
    output_resource->response_headers()->Add(
        HttpAttributes::kContentSecurityPolicy, "sandbox");
  }
  if (driver()->Write(ResourceVector(1, input_resource), contents, output_type,
                      input_resource->charset(), output_resource.get())) {
    return kRewriteOk;
  } else {
    return kRewriteFailed;
  }
}

RewriteContext* CacheExtender::MakeRewriteContext() {
  return new Context(RewriteDriver::InputRole::kReconstruction,
                     false /* no element */, this, driver(),
                     nullptr /*not nested*/);
}

RewriteContext* CacheExtender::MakeNestedContext(RewriteContext* parent,
                                                 const ResourceSlotPtr& slot) {
  Context* context =
      new Context(RewriteDriver::InputRole::kUnknown, false /* no element */,
                  this, nullptr /* driver*/, parent);
  context->AddSlot(slot);
  return context;
}

}  // namespace net_instaweb

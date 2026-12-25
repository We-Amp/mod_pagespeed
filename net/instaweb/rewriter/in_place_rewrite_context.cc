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

#include "net/instaweb/rewriter/public/in_place_rewrite_context.h"

#include <algorithm>
#include <memory>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/cached_result.pb.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_result.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/proto_util.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/base/writer.h"  // for Writer
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

class MessageHandler;

const char InPlaceRewriteResourceSlot::kIproSlotLocation[] = "ipro";

// Names for Statistics variables.
const char InPlaceRewriteContext::kInPlaceOversizedOptStream[] =
    "in_place_oversized_opt_stream";
const char InPlaceRewriteContext::kInPlaceUncacheableRewrites[] =
    "in_place_uncacheable_rewrites";
const char InPlaceRewriteContext::kInPlaceCorsDeclined[] =
    "in_place_cors_declined";

InPlaceRewriteResourceSlot::InPlaceRewriteResourceSlot(
    const ResourcePtr& resource)
    : ResourceSlot(resource) {}

InPlaceRewriteResourceSlot::~InPlaceRewriteResourceSlot() {}

GoogleString InPlaceRewriteResourceSlot::LocationString() const {
  return kIproSlotLocation;
}

void InPlaceRewriteResourceSlot::Render() {
  // Do nothing.
}

RecordingFetch::RecordingFetch(bool proxy_mode, AsyncFetch* async_fetch,
                               const ResourcePtr& resource,
                               InPlaceRewriteContext* context,
                               int desired_s_maxage_sec,
                               MessageHandler* handler)
    : SharedAsyncFetch(async_fetch),
      proxy_mode_(proxy_mode),
      handler_(handler),
      resource_(resource),
      context_(context),
      desired_s_maxage_sec_(desired_s_maxage_sec),
      can_in_place_rewrite_(false),
      streaming_(true),
      cache_value_writer_(&cache_value_,
                          context_->FindServerContext()->http_cache()) {
  Statistics* stats = context->FindServerContext()->statistics();
  in_place_oversized_opt_stream_ =
      stats->GetVariable(InPlaceRewriteContext::kInPlaceOversizedOptStream);
  in_place_uncacheable_rewrites_ =
      stats->GetVariable(InPlaceRewriteContext::kInPlaceUncacheableRewrites);
}

RecordingFetch::~RecordingFetch() {}

bool RecordingFetch::IsCachedResultValid(const ResponseHeaders& headers) {
  return SharedAsyncFetch::IsCachedResultValid(headers) &&
         context_->CorsAllowsServing(request_headers(), headers);
}

void RecordingFetch::HandleHeadersComplete() {
  // At the origin, a response that may not answer this CORS request (a
  // loaded file carries no CORS headers) is left to the server, as one we
  // do not rewrite is.  Stored copies were already checked as cache hits.
  // A request refused a stored copy is answered as fetched for it, and is
  // neither recorded nor optimized.
  const bool cors_declined =
      context_->cors_declined_ ||
      (!proxy_mode_ &&
       !context_->CorsAllowsServing(request_headers(), *response_headers()));
  can_in_place_rewrite_ = !cors_declined && CanInPlaceRewrite();
  streaming_ = ShouldStream();
  if (can_in_place_rewrite_) {
    // Save the headers, and wait to finalize them in HandleDone().
    saved_headers_ = std::make_unique<ResponseHeaders>(*response_headers());
    if (streaming_) {
      if (MayAddSMaxAge()) {
        response_headers()->SetSMaxAge(desired_s_maxage_sec_);
      }
      SharedAsyncFetch::HandleHeadersComplete();
    }
  } else {
    FreeDriver();
    if (proxy_mode_) {
      SharedAsyncFetch::HandleHeadersComplete();
    } else {
      // If we are the origin, we do not have to pass through bytes
      // if we aren't rewriting --- the caller is expected to fall back to
      // the server's native method if FetchInPlaceResource fails.
      //
      // It turns out that passing through HTML bytes in particular can
      // lead to deadlock with MPS + memcached due to blocking property cache
      // lookups getting invoked in a call chain off cache hits, which wedges
      // the CacheBatcher thread. So, to avoid this we get out of the way
      // of things we don't rewrite here, which includes HTML.
      //
      // Note that since that can lead to the fetch we are chained to being
      // deleted, we have to detach the header objects from the parent
      // fetch, since the CacheUrlAsyncFetcher will still be trying to write
      // to us.
      streaming_ = false;
      set_request_headers(nullptr);
      // If we cannot rewrite in-place, we should not serve a 200/OK.  Serve
      // kNotInCacheStatus instead to fall back to the server's native method of
      // serving the url and indicate we do want it recorded.
      if (!response_headers()->IsErrorStatus()) {
        // Clear the response headers to ensure stray headers do not end up
        // being put on the wire:
        // https://github.com/apache/incubator-pagespeed-mod/issues/1496
        response_headers()->Clear();
        response_headers()->set_status_code(
            CacheUrlAsyncFetcher::kNotInCacheStatus);
      }
      set_response_headers(nullptr);
      set_extra_response_headers(nullptr);
      SharedAsyncFetch::HandleDone(false);
    }
  }
}

void RecordingFetch::FreeDriver() {
  // This cleans up the context and frees the driver. Leaving this context
  // around causes problems in the html flow in particular.
  context_->Driver()->FetchComplete();
}

// Reports the module's own load of the in-place resource to its
// RecordingFetch.
class RecordingFetch::FetchedInputCallback : public Resource::AsyncCallback {
 public:
  FetchedInputCallback(const ResourcePtr& resource, RecordingFetch* fetch)
      : AsyncCallback(resource), fetch_(fetch) {}

  void Done(bool lock_failure, bool resource_ok) override {
    // A load that tolerates uncacheable responses also reports an error
    // response as loaded; only a 200 is something to optimize.
    const bool loaded =
        !lock_failure && resource_ok && resource()->HttpStatusOk();
    // The load may finish on a fetcher thread; continue where the driver
    // runs its tasks: the request thread on servers that need it, and the
    // rewrite thread otherwise, like every other step of the rewrite.
    fetch_->context_->Driver()->AddRewriteTask(
        MakeFunction(fetch_, &RecordingFetch::FetchedInputLoaded, loaded));
    delete this;
  }

 private:
  RecordingFetch* fetch_;

  FetchedInputCallback(const FetchedInputCallback&) = delete;
  FetchedInputCallback& operator=(const FetchedInputCallback&) = delete;
};

bool RecordingFetch::ShouldStream() const {
  return !(can_in_place_rewrite_ &&
           context_->Options()->in_place_wait_for_optimized());
}

bool RecordingFetch::HandleWrite(const StringPiece& content,
                                 MessageHandler* handler) {
  bool result = true;
  if (streaming_) {
    result = SharedAsyncFetch::HandleWrite(content, handler);
  }
  if (can_in_place_rewrite_) {
    if (cache_value_writer_.CanCacheContent(content)) {
      result &= cache_value_writer_.Write(content, handler);
      DCHECK(cache_value_writer_.has_buffered());
    } else {
      // Cannot in-place rewrite a resource which is too big to fit in cache.
      // TODO(jkarlin): Do we make note that the resource was too big so that
      // we don't try to cache it later? Test and fix if not.
      can_in_place_rewrite_ = false;
      if (!streaming_) {
        // We need to start streaming now so write out what we've cached so
        // far.  Do not declare a content length: more writes may still
        // follow, so the total length is not known here.  Any Content-Length
        // header from the origin response is forwarded as-is and matches the
        // body we pass through.
        streaming_ = true;
        in_place_oversized_opt_stream_->Add(1);
        StringPiece cache_contents;
        cache_value_.ExtractContents(&cache_contents);
        SharedAsyncFetch::HandleHeadersComplete();
        SharedAsyncFetch::HandleWrite(cache_contents, handler);
        SharedAsyncFetch::HandleWrite(content, handler);
      }
      FreeDriver();
    }
  }
  return result;
}

bool RecordingFetch::HandleFlush(MessageHandler* handler) {
  if (streaming_) {
    return SharedAsyncFetch::HandleFlush(handler);
  }
  return true;
}

void RecordingFetch::HandleDone(bool success) {
  if (success && can_in_place_rewrite_ && resource_->UseHttpCache()) {
    // Extract X-Original-Content-Length from the response headers, which may
    // have been added by the fetcher, and set it in the Resource. This will
    // be used to build the X-Original-Content-Length for rewrites.
    const char* original_content_length_hdr = extra_response_headers()->Lookup1(
        HttpAttributes::kXOriginalContentLength);
    int64 ocl;
    if (original_content_length_hdr != nullptr &&
        StringToInt64(original_content_length_hdr, &ocl)) {
      saved_headers_->SetOriginalContentLength(ocl);
    }
    // Now finalize the headers.
    cache_value_writer_.SetHeaders(saved_headers_.get());
  }

  if (streaming_) {
    SharedAsyncFetch::HandleDone(success);
  } else if (!success && can_in_place_rewrite_) {
    // The headers were held back for the rewrite; answer with the failure.
    SharedAsyncFetch::HandleDone(false);
  }

  if (!success && can_in_place_rewrite_) {
    // No rewrite will run, so nothing else releases the driver.
    FreeDriver();
  } else if (success && can_in_place_rewrite_) {
    if (resource_->UseHttpCache()) {
      // The recorded response is what the server sent this client.  The
      // optimization is built only from the resource as the module loads it
      // itself, so load it (from the cache when the module fetched it
      // before); FetchedInputLoaded continues.
      // Note, if !UseHttpCache() then the value will already be populated.
      // See InPlaceRewriteContext::StartFetchReconstruction.
      resource_->LoadAsync(Resource::kLoadEvenIfNotCacheable,
                           context_->Driver()->request_context(),
                           new FetchedInputCallback(resource_, this));
      return;  // 'this' may be deleted already.
    }
    DCHECK(resource_->loaded());
    FetchedInputLoaded(true);
    return;  // deleted 'this'.
  }
  delete this;
}

void RecordingFetch::FetchedInputLoaded(bool loaded) {
  if (loaded && context_->Options()->in_place_cors_guard()) {
    const ResponseHeaders& input = *resource_->response_headers();
    // An optimized version built from a response made for one origin would
    // be shared with every origin, without its Vary: Origin.  And a response
    // held back for the optimized version is answered with it only if the
    // module's input allows this request's origin; else as recorded.
    if (CacheUrlAsyncFetcher::IsCorsSpecificResponse(input) ||
        (!streaming_ && !CacheUrlAsyncFetcher::CorsAllowsSharedCopy(
                            request_headers(), input))) {
      loaded = false;
    }
  }
  if (loaded) {
    if (streaming_) {
      context_->DetachFetch();
    }
    context_->StartFetchReconstructionParent();
    if (streaming_) {
      context_->Driver()->FetchComplete();
    }
  } else {
    if (!streaming_) {
      // The response was held back for the optimization; serve it as
      // recorded instead.
      if (MayAddSMaxAge()) {
        response_headers()->SetSMaxAge(desired_s_maxage_sec_);
      }
      StringPiece contents;
      cache_value_.ExtractContents(&contents);
      SharedAsyncFetch::HandleHeadersComplete();
      SharedAsyncFetch::HandleWrite(contents, handler_);
      SharedAsyncFetch::HandleDone(true);
    }
    FreeDriver();
  }
  delete this;
}

bool RecordingFetch::MayAddSMaxAge() {
  if (desired_s_maxage_sec_ == -1 || request_headers() == nullptr) {
    return false;
  }
  ResponseHeaders judged(*response_headers());
  judged.ComputeCaching();
  return judged.MayAddSMaxAgeForRequest(request_headers()->GetProperties());
}

bool RecordingFetch::CanInPlaceRewrite() {
  if (context_->FetchOriginalOnly()) {
    return false;
  }
  // A HEAD response carries no body to record or rewrite.
  if (request_headers()->method() == RequestHeaders::kHead) {
    return false;
  }
  // We are rewriting only 200 responses.
  if (response_headers()->status_code() != HttpStatus::kOK) {
    return false;
  }
  // Nor one that sets a cookie.
  if (response_headers()->SetsCookie()) {
    return false;
  }

  const ContentType* type = response_headers()->DetermineContentType();
  if (type == nullptr) {
    VLOG(2) << "CanInPlaceRewrite false. Content-Type is not defined. Url: "
            << resource_->url();
    return false;
  }

  // The rewriters can only see through gzip, and their output is served
  // without the input's Content-Encoding.
  if (response_headers()->HasContentCodingOtherThanSingleGzip()) {
    VLOG(2) << "CanInPlaceRewrite false. Unsupported Content-Encoding. Url: "
            << resource_->url();
    return false;
  }

  // Note that this only checks the length, not the caching headers; the
  // latter are checked in IsProxyCacheable.
  if (!cache_value_writer_.CheckCanCacheElseClear(response_headers())) {
    return false;
  }
  // A response made for one origin is not the basis of a shared optimized
  // version (see FetchedInputLoaded).
  if (context_->Options()->in_place_cors_guard() &&
      CacheUrlAsyncFetcher::IsCorsSpecificResponse(*response_headers())) {
    VLOG(2) << "CanInPlaceRewrite false, response is specific to one origin."
            << " Url: " << resource_->url();
    return false;
  }

  if (type->type() == ContentType::kCss || type->IsJsLike() ||
      type->IsImage()) {
    // When proxying, the response was fetched with the client's own request
    // headers.  One that varies on them beyond Accept-Encoding is passed
    // through as it is: not rewritten, and not loaded again by the module,
    // whose copy would then be served to every client in its place.
    if (proxy_mode_ &&
        response_headers()->IsProxyCacheable(
            request_headers()->GetProperties(),
            ResponseHeaders::kIgnoreVaryOnResources,
            ResponseHeaders::kNoValidator) &&
        !response_headers()->IsProxyCacheable(
            request_headers()->GetProperties(),
            ResponseHeaders::kRespectVaryOnResources,
            ResponseHeaders::kNoValidator)) {
      VLOG(2) << "CanInPlaceRewrite false: the proxied response varies on the "
              << "request. Url: " << resource_->url();
      return false;
    }
    RewriteDriver* driver = context_->Driver();
    HTTPCache* const cache = driver->server_context()->http_cache();
    if (response_headers()->IsProxyCacheable(
            request_headers()->GetProperties(),
            ResponseHeaders::GetVaryOption(driver->options()->respect_vary()),
            ResponseHeaders::kNoValidator) &&
        !cache->IsExpired(*response_headers())) {
      return true;
    } else if (context_->rewrite_uncacheable()) {
      in_place_uncacheable_rewrites_->Add(1);
      return true;
    }
    VLOG(2) << "CanInPlaceRewrite false, since J/I/C resource is not cacheable."
            << " Url: " << resource_->url();
  }
  return false;
}

InPlaceRewriteContext::InPlaceRewriteContext(RewriteDriver* driver,
                                             const StringPiece& url)
    : SingleRewriteContext(driver, nullptr, new ResourceContext),
      url_(url.data(), url.size()),
      is_rewritten_(true),
      proxy_mode_(true),
      cors_declined_(false),
      in_place_cors_declined_(
          driver->server_context()->statistics()->GetVariable(
              kInPlaceCorsDeclined)) {
  set_notify_driver_on_fetch_done(true);
  const RewriteOptions* options = Options();
  set_rewrite_uncacheable(options->rewrite_uncacheable_resources() &&
                          options->in_place_wait_for_optimized());
}

InPlaceRewriteContext::~InPlaceRewriteContext() {}

void InPlaceRewriteContext::InitStats(Statistics* statistics) {
  statistics->AddVariable(kInPlaceOversizedOptStream);
  statistics->AddVariable(kInPlaceUncacheableRewrites);
  statistics->AddVariable(kInPlaceCorsDeclined);
}

int64 InPlaceRewriteContext::GetRewriteDeadlineAlarmMs() const {
  if (Options()->in_place_wait_for_optimized()) {
    return Driver()->options()->in_place_rewrite_deadline_ms();
  }
  return RewriteContext::GetRewriteDeadlineAlarmMs();
}

bool InPlaceRewriteContext::PolicyPermitsRendering() const {
  // Doesn't realy render, so output check isn't relevant.
  return true;
}

void InPlaceRewriteContext::Harvest() {
  if (num_nested() == 1) {
    RewriteContext* const nested_context = nested(0);
    if (nested_context->num_slots() == 1 && num_output_partitions() == 1 &&
        nested_context->slot(0)->was_optimized()) {
      ResourcePtr nested_resource = nested_context->slot(0)->resource();
      CachedResult* partition = mutable_output_partition(0);
      const CachedResult* nested_partition =
          nested_context->output_partition(0);
      VLOG(1) << "In-place rewrite succeeded for " << url_
              << " and the rewritten resource is " << nested_resource->url();
      partition->set_url(nested_resource->url());
      partition->set_optimizable(true);
      CHECK(nested_partition != nullptr);
      // TODO(jmaessen): Does any more state need to find its way into the
      // enclosing CachedResult from the nested one?
      if (nested_partition->has_optimized_image_type()) {
        partition->set_optimized_image_type(
            nested_partition->optimized_image_type());
      }
      if (partitions()->other_dependency_size() == 1 &&
          partition->input_size() == 1 &&
          partitions()->other_dependency(0).input_content_hash() ==
              partition->input(0).input_content_hash()) {
        // A single other dependency on the content this rewrite loaded is
        // already covered by the first partition, which is what freshens
        // update. Any other dependency stays, so this result expires with the
        // content it was made from.
        partitions()->clear_other_dependency();
      }
      if (!FetchContextDetached() && Options()->in_place_wait_for_optimized()) {
        // If we're waiting for the optimized version before responding,
        // prepare the output here. Most of this is translated from
        // RewriteContext::FetchContext::FetchDone
        output_resource_->response_headers()->CopyFrom(
            *(nested_resource->UncompressedHeaders()));
        // The bytes are the nested filter's output, so its size record is
        // this output's too.  It stays off the headers, which are served.
        output_resource_->response_headers()->ClearSizeRecord();
        ResponseHeaders::SizeRecord size_record;
        if (nested_resource->GetSizeRecord(&size_record)) {
          output_resource_->set_size_record(size_record);
        }
        Writer* writer =
            output_resource_->BeginWrite(Driver()->message_handler());
        writer->Write(nested_resource->ExtractUncompressedContents(),
                      Driver()->message_handler());
        output_resource_->EndWrite(Driver()->message_handler());

        is_rewritten_ = true;
        // EndWrite updated the hash in output_resource_.
        output_resource_->full_name().hash().CopyToString(&rewritten_hash_);

        // Use the most conservative Cache-Control considering the input.
        // TODO(jkarlin): Is ApplyInputCacheControl needed here?
        ResourceVector rv(1, input_resource_);
        FindServerContext()->ApplyInputCacheControl(
            rv, output_resource_->response_headers());
      }
      RewriteDone(kRewriteOk, 0);
      return;
    }
  }
  VLOG(1) << "In-place rewrite failed for " << url_;
  RewriteDone(kRewriteFailed, 0);
}

bool InPlaceRewriteContext::CorsAllowsServing(const RequestHeaders* request,
                                              const ResponseHeaders& response) {
  // Only a 200 is ever served as an in-place copy; remembered failures and
  // the not-in-cache answer are left as they are.
  if (!Options()->in_place_cors_guard() ||
      response.status_code() != HttpStatus::kOK ||
      CacheUrlAsyncFetcher::CorsAllowsSharedCopy(request, response)) {
    return true;
  }
  if (!cors_declined_) {
    cors_declined_ = true;
    in_place_cors_declined_->Add(1);
  }
  return false;
}

// The fallback lookup for a request carrying Origin: an entry whose own CORS
// headers do not allow the request's origin is a miss, so the request goes
// on to StartFetchReconstruction before any response header is written.
class InPlaceRewriteContext::CorsCheckedFallbackCallback
    : public OptionsAwareHTTPCacheCallback {
 public:
  explicit CorsCheckedFallbackCallback(InPlaceRewriteContext* context)
      : OptionsAwareHTTPCacheCallback(context->Options(),
                                      context->Driver()->request_context()),
        context_(context) {}

  bool IsCacheValid(const GoogleString& key,
                    const ResponseHeaders& headers) override {
    return OptionsAwareHTTPCacheCallback::IsCacheValid(key, headers) &&
           context_->CorsAllowsServing(
               context_->async_fetch()->request_headers(), headers);
  }

  void Done(HTTPCache::FindResult find_result) override {
    context_->Driver()->AddRewriteTask(
        MakeFunction(context_, &InPlaceRewriteContext::CorsCheckedFallbackDone,
                     find_result, static_cast<HTTPCache::Callback*>(this)));
  }

 private:
  InPlaceRewriteContext* context_;

  CorsCheckedFallbackCallback(const CorsCheckedFallbackCallback&) = delete;
  CorsCheckedFallbackCallback& operator=(const CorsCheckedFallbackCallback&) =
      delete;
};

void InPlaceRewriteContext::CorsCheckedFallbackDone(
    HTTPCache::FindResult find_result, HTTPCache::Callback* data) {
  FetchFallbackCacheDone(find_result, data);
}

void InPlaceRewriteContext::FetchTryFallback(const GoogleString& url,
                                             const StringPiece& hash) {
  const char* request_etag =
      async_fetch()->request_headers()->Lookup1(HttpAttributes::kIfNoneMatch);
  if (request_etag != nullptr && !hash.empty() &&
      (HTTPCache::FormatEtag(StrCat(id(), "-", hash)) == request_etag)) {
    // Serve out a 304.
    async_fetch()->response_headers()->Clear();
    async_fetch()->response_headers()->SetStatusAndReason(
        HttpStatus::kNotModified);
    async_fetch()->Done(true);
    Driver()->FetchComplete();
  } else {
    if (url == url_) {
      // If the fallback url is the same as the original url, no rewriting is
      // happening.
      is_rewritten_ = false;
      // TODO(nikhilmadan): RewriteContext::FetchTryFallback is going to look up
      // the cache. The fetcher may also do so. Should we just call
      // StartFetchReconstruction() here instead?
    } else {
      // Save the hash of the resource.
      rewritten_hash_ = hash.as_string();
    }
    if (Options()->in_place_cors_guard() &&
        async_fetch()->request_headers()->Has(HttpAttributes::kOrigin)) {
      FindServerContext()->http_cache()->Find(
          url, Driver()->CacheFragment(),
          FindServerContext()->message_handler(),
          new CorsCheckedFallbackCallback(this));
    } else {
      RewriteContext::FetchTryFallback(url, hash);
    }
  }
}

void InPlaceRewriteContext::FixFetchFallbackHeaders(
    const CachedResult& cached_result, ResponseHeaders* headers) {
  if (is_rewritten_) {
    if (!rewritten_hash_.empty()) {
      headers->Replace(HttpAttributes::kEtag, HTTPCache::FormatEtag(StrCat(
                                                  id(), "-", rewritten_hash_)));
    }

    // Determine if we need to use the implicit cache ttl ms or the implicit
    // load from file cache ttl ms.
    int64 implicit_ttl_ms = IsLoadFromFileBased()
                                ? Options()->load_from_file_cache_ttl_ms()
                                : Options()->implicit_cache_ttl_ms();

    headers->RemoveAll(HttpAttributes::kLastModified);
    headers->set_implicit_cache_ttl_ms(implicit_ttl_ms);
    headers->ComputeCaching();
    int64 expire_at_ms = protobuf::kint64max;
    int64 date_ms = protobuf::kint64max;
    if (partitions()->other_dependency_size() > 0) {
      UpdateDateAndExpiry(partitions()->other_dependency(), &date_ms,
                          &expire_at_ms);
    } else {
      UpdateDateAndExpiry(output_partition(0)->input(), &date_ms,
                          &expire_at_ms);
    }
    int64 now_ms = FindServerContext()->timer()->NowMs();
    if (expire_at_ms == protobuf::kint64max) {
      // If expire_at_ms is not set, set the cache ttl to the implicit ttl value
      // specified in the response headers.
      expire_at_ms = now_ms + headers->implicit_cache_ttl_ms();
    } else if (stale_rewrite()) {
      // If we are serving a stale rewrite, set the cache ttl to the minimum of
      // the implicit cache TTL and the original ttl.
      // TODO(matterbury): Consider a better way to handle stale resources.
      // Let's say that we get some requests over time for a resource:
      // 1. At 00:00:00 we get a request and the resource has a TTL of 10:00.
      //    We will return it with a max-age of 600 (10 minutes).
      // 2. At 00:09:00 we get a request for the same resource.
      //    We will return it with a max-age of 60 (1 minute) because of the
      //    'expire_at_ms - now_ms' below as we don't trigger either condition
      //    that changes expire_at_ms.
      // 3. At 00:11:00 we get a request for the same resource.
      //    It is now stale because its max age has expired but it's still
      //    within the options()->metadata_cache_staleness_threshold_ms(), or
      //    so we shall assume.
      // In this case, we need to pick a reasonable max age. One possibility is
      // "however much of the cache_staleness_threshold is left", but what do
      // we do if that's none?
      // Currently we set it as the lesser of our implicit cache TTL and the
      // original resource's TTL since that seems to be a reasonable value.
      expire_at_ms = now_ms + std::min(headers->implicit_cache_ttl_ms(),
                                       expire_at_ms - date_ms);
    }
    // Optimized with options from the request's headers or cookies: served
    // private, for no longer than the implicit lifetime.
    StringPiece cache_control_suffix;
    const RequestContextPtr& request_context = Driver()->request_context();
    if (request_context.get() != nullptr &&
        request_context->options_from_request_headers()) {
      cache_control_suffix = ",private";
      expire_at_ms =
          std::min(expire_at_ms, now_ms + headers->implicit_cache_ttl_ms());
    }
    headers->SetDateAndCaching(now_ms, expire_at_ms - now_ms,
                               cache_control_suffix);
  }
  RemoveRedundantRelCanonicalHeader(cached_result, headers);
}

void InPlaceRewriteContext::RemoveRedundantRelCanonicalHeader(
    const CachedResult& cached_result, ResponseHeaders* headers) {
  headers->Remove(HttpAttributes::kLink,
                  ResponseHeaders::RelCanonicalHeaderValue(url_));
}

bool InPlaceRewriteContext::IsLoadFromFileBased() {
  if (num_slots() == 1) {
    ResourcePtr resource(slot(0)->resource());
    if (!resource->UseHttpCache()) {
      return true;
    }
  }
  return false;
}

void InPlaceRewriteContext::UpdateDateAndExpiry(
    const protobuf::RepeatedPtrField<InputInfo>& inputs, int64* date_ms,
    int64* expire_at_ms) {
  for (int j = 0, m = inputs.size(); j < m; ++j) {
    const InputInfo& dependency = inputs.Get(j);
    if (dependency.has_expiration_time_ms() && dependency.has_date_ms()) {
      *date_ms = std::min(*date_ms, static_cast<int64>(dependency.date_ms()));
      *expire_at_ms = std::min(
          *expire_at_ms, static_cast<int64>(dependency.expiration_time_ms()));
    }
  }
}

void InPlaceRewriteContext::FetchCallbackDone(bool success) {
  if (is_rewritten_ && num_output_partitions() == 1) {
    // In-place rewrites always have a single output partition.
    // Freshen the resource if possible. Note that since is_rewritten_ is true,
    // we got a metadata cache hit and a hit on the rewritten resource in cache.
    // TODO(nikhilmadan): Freshening is broken for inplace rewrites on css,
    // since we don't update the other dependencies.
    Freshen();
  }
  RewriteContext::FetchCallbackDone(success);
}

RewriteFilter* InPlaceRewriteContext::GetRewriteFilter(
    const ContentType& type) {
  const RewriteOptions* options = Driver()->options();
  if (type.type() == ContentType::kCss &&
      options->Enabled(RewriteOptions::kRewriteCss)) {
    return Driver()->FindFilter(RewriteOptions::kCssFilterId);
  }
  if (type.IsJsLike() &&
      options->Enabled(RewriteOptions::kRewriteJavascriptExternal)) {
    return Driver()->FindFilter(RewriteOptions::kJavascriptMinId);
  }
  if (type.IsImage() && options->ImageOptimizationEnabled()) {
    // TODO(nikhilmadan): This converts one image format to another. We
    // shouldn't do inter-conversion since we can't change the file extension.
    return Driver()->FindFilter(RewriteOptions::kImageCompressionId);
  }
  return nullptr;
}

void InPlaceRewriteContext::RewriteSingle(const ResourcePtr& input,
                                          const OutputResourcePtr& output) {
  input_resource_ = input;
  output_resource_ = output;
  input->DetermineContentType();
  if (input->type() != nullptr &&
      input->IsSafeToRewrite(rewrite_uncacheable())) {
    const ContentType* type = input->type();
    RewriteFilter* filter = GetRewriteFilter(*type);
    if (filter != nullptr) {
      ResourceSlotPtr in_place_slot(
          new InPlaceRewriteResourceSlot(slot(0)->resource()));
      RewriteContext* context =
          filter->MakeNestedRewriteContext(this, in_place_slot);
      if (context != nullptr) {
        AddNestedContext(context);
        // Propagate the uncacheable resource rewriting settings.
        context->set_rewrite_uncacheable(rewrite_uncacheable());
        if (!is_rewritten_ &&
            !rewritten_hash_.empty()) {  // NOLINT(bugprone-branch-clone)
          // The in-place metadata was found but the rewritten resource is not.
          // Hence, make the nested rewrite skip the metadata and force a
          // rewrite.
          context->set_force_rewrite(true);
        } else if (Options()->in_place_wait_for_optimized()) {
          // The nested rewrite might just return a URL and not the content
          // unless we set this. This would happen if another rewriter just
          // wrote the optimized version to cache (race condition).
          // TODO(jkarlin): Instead of forcing a rewrite we could check the
          // cache.
          context->set_force_rewrite(true);
        }
        StartNestedTasks();
        return;
      } else {
        LOG(ERROR) << "Filter (" << filter->id() << ") does not support "
                   << "nested contexts.";
        in_place_slot.clear();
      }
    }
  }
  // Give up on the rewrite.
  RewriteDone(kRewriteFailed, 0);
  // TODO(nikhilmadan): If the resource is not cacheable, cache this in the
  // metadata so that the fetcher can skip reading from the cache.
}

bool InPlaceRewriteContext::DecodeFetchUrls(
    const OutputResourcePtr& output_resource, MessageHandler* message_handler,
    GoogleUrlStarVector* url_vector) {
  GoogleUrl* url = new GoogleUrl(url_);
  url_vector->push_back(url);
  return true;
}

namespace {

// Callback class used to asynchronously load a non-http resource into
// a RecordingFetch.  There are two types of non-http resources in
// this context: FileInputResource and DataUrlInputResource, but our
// concern for now is FileInputResource.  We do not want to use the
// HTTPCache for such input resources, so the code is forked where
// this is constructed.
//
// TODO(jmarantz): I think we should consider whether it makes sense
// to use CacheFetcher for this; it might make more sense to put
// the decision to use the HTTPCache into UrlInputResource, and
// then this callback would be used in all flows.
class NonHttpResourceCallback : public Resource::AsyncCallback {
 public:
  NonHttpResourceCallback(const ResourcePtr& resource, bool proxy_mode,
                          RewriteContext*, RecordingFetch* fetch,
                          MessageHandler* handler)
      : AsyncCallback(resource),
        proxy_mode_(proxy_mode),
        async_fetch_(fetch),
        message_handler_(handler) {}

  void Done(bool lock_failure, bool resource_ok) override {
    if (!lock_failure && resource_ok) {
      async_fetch_->response_headers()->CopyFrom(
          *resource()->UncompressedHeaders());
      async_fetch_->Done(RewriteContext::WriteWholeResponse(
          resource()->url(), resource()->ExtractUncompressedContents(),
          async_fetch_, message_handler_));
    } else {
      // TODO(jmarantz): If we're in proxy mode, we must always
      // produce the result.  If we're in origin mode, it's OK to fail.
      // But we'll never use load-from-file when acting as a proxy.
      // It would be better to enforce that formally.
      //
      // TODO(jmarantz): We might have to pass stuff through even on lock
      // failure.  Consider the error cases.

      DCHECK(!proxy_mode_) << "Failed to fetch url: " << resource()->url();
      async_fetch_->Done(false);
    }
    delete this;
  }

 private:
  bool proxy_mode_;
  RecordingFetch* async_fetch_;
  MessageHandler* message_handler_;

  NonHttpResourceCallback(const NonHttpResourceCallback&) = delete;
  NonHttpResourceCallback& operator=(const NonHttpResourceCallback&) = delete;
};

}  // namespace

void InPlaceRewriteContext::StartFetchReconstruction() {
  // The in-place metadata or the rewritten resource was not found in cache.
  // Fetch the original resource and trigger an asynchronous rewrite.
  if (num_slots() == 1) {
    ResourcePtr resource(slot(0)->resource());
    // If we get here, the resource must not have been rewritten.
    is_rewritten_ = false;
    RecordingFetch* fetch = new RecordingFetch(
        proxy_mode_, async_fetch(), resource, this,
        Options()->EffectiveInPlaceSMaxAgeSec(), fetch_message_handler());
    if (resource->UseHttpCache()) {
      if (proxy_mode_) {
        cache_fetcher_.reset(Driver()->CreateCacheFetcher());
        // Since we are proxying resources to user, we want to fetch it even
        // if there is a kRecentFetchNotCacheable message in the cache.
        cache_fetcher_->set_ignore_recent_fetch_failed(true);
        // A stored copy that varies on the request beyond Accept-Encoding is
        // not served to this client, whoever fetched it; the origin is asked
        // with the client's own headers instead (see CanInPlaceRewrite).
        cache_fetcher_->set_respect_vary(true);
        cache_fetcher_->set_store_redirects(false);
      } else {
        cache_fetcher_.reset(Driver()->CreateCacheOnlyFetcher());
        // Since we are not proxying resources to user, we can respect
        // kRecentFetchNotCacheable messages.
        cache_fetcher_->set_ignore_recent_fetch_failed(false);
      }
      // A response made for this client's origin is not stored for others.
      cache_fetcher_->set_cors_guard(Options()->in_place_cors_guard());
      cache_fetcher_->Fetch(url_, fetch_message_handler(), fetch);
    } else {
      ServerContext* server_context = resource->server_context();
      MessageHandler* handler = server_context->message_handler();
      NonHttpResourceCallback* callback = new NonHttpResourceCallback(
          resource, proxy_mode_, this, fetch, handler);
      resource->LoadAsync(Resource::kLoadEvenIfNotCacheable,
                          Driver()->request_context(), callback);
    }
  } else {
    LOG(ERROR) << "Expected one resource slot, but found " << num_slots()
               << ".";
    delete this;
  }
}

void InPlaceRewriteContext::StartFetchReconstructionParent() {
  RewriteContext::StartFetchReconstruction();
}

}  // namespace net_instaweb

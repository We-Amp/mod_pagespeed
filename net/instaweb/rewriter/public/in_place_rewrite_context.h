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

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_IN_PLACE_REWRITE_CONTEXT_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_IN_PLACE_REWRITE_CONTEXT_H_

#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/http_value_writer.h"
#include "net/instaweb/rewriter/public/output_resource_kind.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_slot.h"
#include "net/instaweb/rewriter/public/rewrite_context.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "net/instaweb/rewriter/public/single_rewrite_context.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/proto_util.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"

namespace net_instaweb {

class CachedResult;
class CacheUrlAsyncFetcher;
class HtmlElement;
class InputInfo;
class MessageHandler;
class RequestHeaders;
class ResourceContext;
class ResponseHeaders;
class RewriteDriver;
class RewriteFilter;
class Statistics;
class Variable;

// A resource-slot created for an in-place rewrite. This has an empty render
// method. Note that this class is usually used as a RefCountedPtr and gets
//  deleted when there are no references remaining.
class InPlaceRewriteResourceSlot : public ResourceSlot {
 public:
  static const char kIproSlotLocation[];
  explicit InPlaceRewriteResourceSlot(const ResourcePtr& resource);

  HtmlElement* element() const override { return nullptr; }

  // Implements ResourceSlot::Render().
  void Render() override;

  // Implements ResourceSlot::LocationString().
  GoogleString LocationString() const override;

 protected:
  ~InPlaceRewriteResourceSlot() override;

 private:
  InPlaceRewriteResourceSlot(const InPlaceRewriteResourceSlot&) = delete;
  InPlaceRewriteResourceSlot& operator=(const InPlaceRewriteResourceSlot&) =
      delete;
};

// Context that is used for an in-place rewrite.
class InPlaceRewriteContext : public SingleRewriteContext {
 public:
  // Stats variable name to keep track of how often in-place falls back to
  // stream (due to a large resource) when Options->in_place_wait_for_optimized
  // is true.
  static const char kInPlaceOversizedOptStream[];
  static const char kInPlaceUncacheableRewrites[];
  // Requests carrying Origin that were not given an in-place copy, because
  // the copy's own CORS headers do not allow the request's origin.
  static const char kInPlaceCorsDeclined[];

  InPlaceRewriteContext(RewriteDriver* driver, const StringPiece& url);
  ~InPlaceRewriteContext() override;

  // Implements SingleRewriteContext::RewriteSingle().
  void RewriteSingle(const ResourcePtr& input,
                     const OutputResourcePtr& output) override;
  // Implements RewriteContext::id().
  const char* id() const override { return RewriteOptions::kInPlaceRewriteId; }
  // Implements RewriteContext::kind().
  OutputResourceKind kind() const override { return kRewrittenResource; }
  // Implements RewriteContext::DecodeFetchUrls().
  bool DecodeFetchUrls(const OutputResourcePtr& output_resource,
                       MessageHandler* message_handler,
                       GoogleUrlStarVector* url_vector) override;
  // Implements RewriteContext::StartFetchReconstruction().
  void StartFetchReconstruction() override;
  // The in-place output is named by the URL of its own input, which is
  // what DecodeFetchUrls() reads, so its result is always the one to store.
  bool FetchWritesPartition() const override { return true; }

  static void InitStats(Statistics* statistics);

  bool proxy_mode() const { return proxy_mode_; }
  void set_proxy_mode(bool x) { proxy_mode_ = x; }

  // The answer is the original, and no optimized version is made.
  void set_original_only(bool x) { original_only_ = x; }
  bool FetchOriginalOnly() const override { return original_only_; }

  int64 GetRewriteDeadlineAlarmMs() const override;

  // We don't lock for IPRO because IPRO would rather stream back the original
  // resource than wait for the optimization.
  bool CreationLockBeforeStartFetch() const override { return false; }

  // The context nested inside this context can be scheduled via the
  // named-lock rewrite scheduler. See comment in
  // RewriteContext::ObtainLockForCreation.
  bool ScheduleNestedContextViaNamedLockController() const override {
    return true;
  }

  // Whether a stored copy (or loaded file) with these headers may answer a
  // request with these headers: always when InPlaceCorsGuard is off or the
  // request carries no Origin, else only when the copy's
  // Access-Control-Allow-Origin allows the request's origin.  A refusal is
  // counted once per request in in_place_cors_declined.
  bool CorsAllowsServing(const RequestHeaders* request,
                         const ResponseHeaders& response);

 private:
  friend class RecordingFetch;
  class CorsCheckedFallbackCallback;
  // Continues a fallback lookup made by CorsCheckedFallbackCallback.
  void CorsCheckedFallbackDone(HTTPCache::FindResult find_result,
                               HTTPCache::Callback* data);
  bool PolicyPermitsRendering() const override;
  // Implements RewriteContext::Harvest().
  void Harvest() override;
  void StartFetchReconstructionParent();
  // Implements RewriteContext::FixFetchFallbackHeaders().
  void FixFetchFallbackHeaders(const CachedResult& cached_result,
                               ResponseHeaders* headers) override;
  // Implements RewriteContext::FetchTryFallback().
  void FetchTryFallback(const GoogleString& url,
                        const StringPiece& hash) override;
  // Implements RewriteContext::FetchCallbackDone().
  void FetchCallbackDone(bool success) override;
  // The original is the requested URL itself, which the server admitted
  // this client to.
  bool FallbackToInputNeedsFetchedEntry() const override { return false; }

  RewriteFilter* GetRewriteFilter(const ContentType& type);

  // Update the date and expiry time based on the InputInfo's.
  void UpdateDateAndExpiry(const protobuf::RepeatedPtrField<InputInfo>& inputs,
                           int64* date_ms, int64* expiry_ms);
  // Image rewriting adds a Link rel=canonical header.  Because a single cached
  // result can be served from multiple urls we do need to keep generating it.
  // But when serving via IPRO we should remove it if the url hasn't changed.
  void RemoveRedundantRelCanonicalHeader(const CachedResult& cached_result,
                                         ResponseHeaders* headers);

  // Returns true iff the single underlying resource is mapped by LoadFromFile.
  bool IsLoadFromFileBased();

  GoogleString url_;
  // Boolean indicating whether or not the resource was rewritten successfully.
  bool is_rewritten_;
  // The hash of the rewritten resource. Note that this should only be used if
  // is_rewritten_ is true. This may be empty.
  GoogleString rewritten_hash_;

  // Information needed for nested rewrites.
  ResourcePtr input_resource_;
  OutputResourcePtr output_resource_;

  std::unique_ptr<CacheUrlAsyncFetcher> cache_fetcher_;

  // Are we in proxy mode?
  //
  // True means that we are acting as a proxy and the user is depending on us
  // to serve them the resource, thus we will fetch the contents over HTTP if
  // not found in cache and ignore kRecentFetchNotCacheable and
  // kRecentFetchFailed since we'll have to fetch the resource for users anyway.
  //
  // False means we are running on the origin, so we respect kRecent* messages
  // and let the origin itself serve the resource.
  bool proxy_mode_;
  bool original_only_ = false;

  // Set once this request was refused a copy by CorsAllowsServing.
  bool cors_declined_;
  Variable* in_place_cors_declined_;

  InPlaceRewriteContext(const InPlaceRewriteContext&) = delete;
  InPlaceRewriteContext& operator=(const InPlaceRewriteContext&) = delete;
};

// Records the fetch into the provided resource and passes through events to the
// underlying writer, response headers and callback.
class RecordingFetch : public SharedAsyncFetch {
 public:
  RecordingFetch(bool proxy_mode, AsyncFetch* async_fetch,
                 const ResourcePtr& resource, InPlaceRewriteContext* context,
                 int desired_s_maxage_sec, MessageHandler* handler);

  ~RecordingFetch() override;

  // Implements SharedAsyncFetch::HandleHeadersComplete().
  void HandleHeadersComplete() override;
  // Implements SharedAsyncFetch::HandleWrite().
  bool HandleWrite(const StringPiece& content,
                   MessageHandler* handler) override;
  // Implements SharedAsyncFetch::HandleFlush().
  bool HandleFlush(MessageHandler* handler) override;
  // Implements SharedAsyncFetch::HandleDone().
  void HandleDone(bool success) override;
  // A stored copy that may not answer this request is a miss.
  bool IsCachedResultValid(const ResponseHeaders& headers) override;

  // A zero-copy aliased serve must NOT bypass IPRO recording: de-alias
  // with the verified copy (CopyMappedVerified), then run the copying
  // Write() so HandleWrite records the bytes for optimization.  The verify
  // (after the memcpy) matters doubly here: recorded bytes are written back
  // into the cache, so a torn borrow would otherwise become PERSISTENT
  // poisoning, not just one bad response.  Torn => fail the write
  // (recording aborts).
  bool WriteMapped(const StringPiece& mmap_sp,
                   const MappedSharedString& keepalive,
                   MessageHandler* handler) override {
    GoogleString owned;
    if (!CopyMappedVerified(mmap_sp, keepalive, &owned)) {
      return false;
    }
    return Write(owned, handler);
  }

  // A shared-storage serve must not bypass IPRO recording either: force
  // the copying HandleWrite instead of forwarding the reference.
  bool HandleWriteShared(const StringPiece& content,
                         const SharedString& /*storage*/,
                         MessageHandler* handler) override {
    return HandleWrite(content, handler);
  }

 private:
  class FetchedInputCallback;

  void FreeDriver();

  // Called once the module's own load of the resource finished: optimizes
  // what it loaded, or, if it could not load it, does not optimize and (when
  // the response was held back) serves the recorded response as is.
  void FetchedInputLoaded(bool loaded);

  bool CanInPlaceRewrite();

  // True when desired_s_maxage_sec_ is set and the response may carry it for
  // this request (ResponseHeaders::MayAddSMaxAgeForRequest).
  bool MayAddSMaxAge();

  // By default RecordingFetch streams back the original content to the browser.
  // If this returns false then the RecordingFetch should cache the original
  // content but not stream it.
  bool ShouldStream() const;

  bool proxy_mode_;
  MessageHandler* handler_;
  ResourcePtr resource_;
  InPlaceRewriteContext* context_;

  // If this is set to something other than -1, use it to set "Cache-Control:
  // s-maxage=..." on the unoptimized response we send back to the browser.  See
  // https://tools.ietf.org/html/rfc7234#section-5.2.2.9 for the s-maxage
  // specification.
  int desired_s_maxage_sec_;

  // True if resource is of rewritable type and is cacheable or if we're forcing
  // rewriting of uncacheable resources.
  bool can_in_place_rewrite_;

  // True if we're streaming data as it is being fetched.
  bool streaming_;
  HTTPValue cache_value_;
  HTTPValueWriter cache_value_writer_;
  std::unique_ptr<ResponseHeaders> saved_headers_;
  Variable* in_place_oversized_opt_stream_;
  Variable* in_place_uncacheable_rewrites_;
  RecordingFetch(const RecordingFetch&) = delete;
  RecordingFetch& operator=(const RecordingFetch&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_IN_PLACE_REWRITE_CONTEXT_H_

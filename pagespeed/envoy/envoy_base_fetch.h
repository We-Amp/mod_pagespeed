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

#pragma once

#include <atomic>
#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/envoy/envoy_server_context.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/http/headers.h"

namespace Envoy {
namespace Event {
class Dispatcher;
}
namespace Http {
class HttpPageSpeedDecoderFilter;
}
}  // namespace Envoy

namespace net_instaweb {

enum PreserveCachingHeaders {
  kPreserveAllCachingHeaders,  // Cache-Control, ETag, Last-Modified, etc
  kPreserveOnlyCacheControl,   // Only Cache-Control.
  kDontPreserveHeaders,
};

class EnvoyBaseFetch : public AsyncFetch {
 public:
  // 'options' are the server's (or a virtual host's) options and outlive the
  // fetch.  A request with options of its own passes them as
  // 'request_options': the fetch keeps them for as long as it lives and uses
  // them instead of 'options'.
  EnvoyBaseFetch(StringPiece url, EnvoyServerContext* server_context,
                 const RequestContextPtr& request_ctx,
                 const RewriteOptions* options,
                 std::unique_ptr<RewriteOptions> request_options,
                 Envoy::Http::HttpPageSpeedDecoderFilter* decoder);

  // Called by Envoy to decrement the refcount.
  // Returns the new reference count.
  int DecrementRefCount();
  // Called by pagespeed to increment the refcount.
  // Returns the new reference count.
  int IncrementRefCount();
  bool IsCachedResultValid(const ResponseHeaders& headers) override;
  // Called when the filter is being destroyed to prevent use-after-free.
  // Must be called from the dispatcher thread before the filter is destroyed.
  void DetachDecoder() { decoder_.store(nullptr, std::memory_order_release); }

  const GoogleString& url() const { return url_; }

 private:
  bool HandleWrite(const StringPiece& sp, MessageHandler* handler) override;
  bool HandleFlush(MessageHandler* handler) override;
  void HandleHeadersComplete() override;
  void HandleDone(bool success) override;

  // Decrements reference count and deletes if zero. Returns new count.
  int DecrefAndDeleteIfUnreferenced();

  GoogleString url_;
  GoogleString buffer_;
  EnvoyServerContext* server_context_{nullptr};
  std::unique_ptr<RewriteOptions> request_options_;
  const RewriteOptions* options_{nullptr};
  // Reference count using std::atomic for proper thread-safety.
  // Starts at 2: one for the Envoy filter, one for PageSpeed.
  // Uses memory_order_acq_rel for modifications to ensure visibility
  // across threads, and memory_order_acquire for the final read before delete.
  std::atomic<int> references_{2};
  // Whether we have an IPRO response (cache hit with valid status).
  // Atomic: written in HandleHeadersComplete (network thread),
  // read in HandleDone (possibly different thread).
  std::atomic<bool> have_ipro_response_{false};
  // Atomic pointer to avoid race between worker threads and dispatcher thread.
  // Use memory_order_acquire for loads, memory_order_release for stores.
  std::atomic<Envoy::Http::HttpPageSpeedDecoderFilter*> decoder_{nullptr};
  // The dispatcher of the worker that owns the request; outlives the filter.
  // PageSpeed threads post to it without touching the filter.
  Envoy::Event::Dispatcher* dispatcher_{nullptr};

  EnvoyBaseFetch(const EnvoyBaseFetch&) = delete;
  EnvoyBaseFetch& operator=(const EnvoyBaseFetch&) = delete;
};

}  // namespace net_instaweb

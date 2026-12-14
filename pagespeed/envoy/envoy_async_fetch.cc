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

#include "pagespeed/envoy/envoy_async_fetch.h"

#include "pagespeed/envoy/envoy_server_context.h"
#include "pagespeed/envoy/http_filter.h"

namespace net_instaweb {

EnvoyAsyncFetch::EnvoyAsyncFetch(
    const RequestContextPtr& request_ctx,
    Envoy::Http::HttpPageSpeedDecoderFilter* filter,
    Envoy::Event::Dispatcher& dispatcher)
    : BufferingAsyncFetch(request_ctx),
      filter_(filter),
      dispatcher_(dispatcher) {}

EnvoyAsyncFetch::~EnvoyAsyncFetch() {
  // Nothing to clean up - all resources are either owned elsewhere or
  // cleaned up in OnDone.
}

void EnvoyAsyncFetch::MarkFilterDestroyed() {
  filter_destroyed_.store(true, std::memory_order_release);
}

void EnvoyAsyncFetch::StartHtmlRewriting() {
  // Create a self-reference to keep this object alive during HTML rewriting.
  // This is necessary because ProxyFetch runs on worker threads and may
  // access this object (and its response headers) after the Envoy filter
  // is destroyed. The self-reference is cleared in OnDone().
  std::lock_guard<std::mutex> lock(mutex());
  self_reference_ = shared_from_this();
}

void EnvoyAsyncFetch::HandleHeadersComplete() {
  headers_complete_.store(true, std::memory_order_release);
  // Headers will be sent with the body in OnDone.
  // We don't need to do anything here for streaming since ProxyFetch
  // buffers everything anyway when using CreateNewProxyFetch.
}

void EnvoyAsyncFetch::OnDone(bool success) {
  // BufferingAsyncFetch::HandleDone() holds mutex() across this call and
  // unlocks it only after this returns.  Once the filter is gone the
  // self-reference may be the last one, so it is never dropped here: it moves
  // into a dispatcher callback, which first waits for HandleDone() to unlock
  // the mutex (by taking it once) and only then lets the reference go.  The
  // callback may run on the dispatcher before this returns; taking the mutex
  // orders the release after the unlock either way.
  std::shared_ptr<EnvoyAsyncFetch> self = std::move(self_reference_);
  if (self == nullptr) {
    self = shared_from_this();
  }
  const bool filter_valid = IsFilterValid();
  dispatcher_.post([self = std::move(self), success, filter_valid]() {
    self->WaitForHandleDone();
    if (filter_valid) {
      self->SendFinalResponse(success);
    }
  });
}

void EnvoyAsyncFetch::WaitForHandleDone() {
  std::lock_guard<std::mutex> lock(mutex());
}

void EnvoyAsyncFetch::PostToDispatcher(std::function<void()> fn) {
  auto self = shared_from_this();
  dispatcher_.post([self, fn = std::move(fn)]() {
    if (self->IsFilterValid()) {
      fn();
    }
  });
}

void EnvoyAsyncFetch::SendFinalResponse(bool success) {
  // Must be called on dispatcher thread.
  if (!IsFilterValid()) {
    return;
  }

  // Get the accumulated body - use ReleaseBody() which handles locking.
  GoogleString body_content = ReleaseBody();

  // Send the response via the filter.
  // The filter's sendReply method handles converting headers and sending.
  filter_->sendReply(response_headers(), std::move(body_content));

  // Record metrics if this was an HTML rewrite.
  filter_->RecordHtmlRewriteComplete(success, /* timeout= */ false);
}

}  // namespace net_instaweb

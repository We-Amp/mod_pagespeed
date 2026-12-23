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

#ifndef PAGESPEED_SYSTEM_IN_PLACE_RESOURCE_RECORDER_H_
#define PAGESPEED_SYSTEM_IN_PLACE_RESOURCE_RECORDER_H_

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/inflating_fetch.h"
#include "net/instaweb/http/public/request_context.h"
#include "pagespeed/kernel/base/atomic_int32.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/system/ipro_recorder.h"

namespace net_instaweb {

class HTTPCache;
class MessageHandler;
class Statistics;
class Variable;

// Records a copy of a resource streamed through it and saves the result to
// the cache if it's cacheable. Used in the In-Place Resource Optimization
// (IPRO) flow to get resources into the cache.
class InPlaceResourceRecorder : public IproRecorder {
 public:
  // Does not take ownership of request_headers, cache nor handler.
  // Like other callbacks, InPlaceResourceRecorder is self-owned and will
  // delete itself when DoneAndSetHeaders() is called.
  InPlaceResourceRecorder(const RequestContextPtr& request_context,
                          StringPiece url, StringPiece fragment,
                          const RequestHeaders::Properties& request_properties,
                          int max_response_bytes, int max_concurrent_recordings,
                          HTTPCache* cache, Statistics* statistics,
                          MessageHandler* handler);

  // Normally you should use DoneAndSetHeaders rather than deleting this
  // directly.
  ~InPlaceResourceRecorder() override;

  static void InitStats(Statistics* statistics);

  // Number of recorders this process has ever CONSTRUCTED.  Test
  // observability, and specifically for the one property that cannot be
  // asserted any other way: that a serving seam did not build a recorder at
  // all, as opposed to building one and then not using it.  Monotonic; never
  // reset.
  static int64 num_constructed();

  // These take a handler for compatibility with the Writer API, but the handler
  // is not used.
  bool Write(const StringPiece& contents, MessageHandler* handler) override;

  // Flush is a no-op because we have to buffer up the whole contents before
  // writing to cache.
  bool Flush(MessageHandler* handler) override { return true; }

  // Sometimes the response headers prohibit IPRO:
  //  * If it's not an IPRO content type.
  //  * If it's not served as cacheable.
  //  * If there's a content length, and it's over our max.
  // In these cases, shift into the failed state and stop any resource
  // recording.
  //
  // At this time we might also realize that there are too many IPRO recordings
  // going on and skip IPRO for that reason.  In that case we don't mark the
  // resource as not ipro-cacheable.
  //
  // You must call ConsiderResponseHeaders() with whatever information is
  // available before payload. If it's only enough to determine if content
  // is gzip'ed, pass in kPreliminaryHeaders. If it's the complete final
  // headers, pass in kFullHeaders.
  //
  // Call DoneAndSetHeaders() after the entire payload and headers are
  // available. Note that only Content-Encoding: from ConsiderResponseHeaders
  // will be used to determine whether to gunzip content or not. This is done
  // since in Apache we can only capture the full headers after mod_deflate has
  // already run, while content is captured before.
  //
  // Does not take ownership of response_headers.
  void ConsiderResponseHeaders(HeadersKind headers_kind,
                               ResponseHeaders* response_headers) override;

  // We modify the caching headers to add a short s-maxage on unoptimized
  // resources, which includes when we're recording.  We don't want to save the
  // modified caching header to cache, though, so when doing that modification
  // call SaveCacheControl with the existing value first.
  //
  // If the response had no Cache-Control header, supply nullptr here and when
  // we write out to the cache we won't include one.  If Cache-Control is
  // present but empty, supply the empty string and we'll write an empty header
  // to cache.
  //
  // Stores a copy of cache_control.
  void SaveCacheControl(const char* cache_control) override;

  // Call if something went wrong. The results will not be added to cache.  You
  // still need to call DoneAndSetHeaders().
  void Fail() override { failure_ = true; }

  // Call when finished and the final response headers are known.
  // Because of Apache's quirky filter order, we cannot get both the
  // uncompressed final contents and the complete headers at the same time.
  //
  // Set entire_response_received to true if you know that the response data fed
  // into Write() is complete.  For example, if the browser cancelled the
  // download and so this is a partial response, set entire_response_received to
  // false so we know not to cache it.
  //
  // Does not take ownership of response_headers.
  //
  // Deletes itself. Do not use object after calling DoneAndSetHeaders().
  void DoneAndSetHeaders(ResponseHeaders* response_headers,
                         bool entire_response_received) override;

  const GoogleString& url() const override { return url_; }
  MessageHandler* handler() override { return handler_; }

  bool failed() const override { return failure_; }
  bool limit_active_recordings() const {
    return max_concurrent_recordings_ != 0;
  }

  const HttpOptions& http_options() const override { return http_options_; }

 private:
  class HTTPValueFetch : public AsyncFetchUsingWriter {
   public:
    HTTPValueFetch(const RequestContextPtr& request_context, HTTPValue* value)
        : AsyncFetchUsingWriter(request_context, value) {}
    void HandleDone(bool /*ok*/) override {}
    void HandleHeadersComplete() override {}
  };

  bool IsIproContentType(ResponseHeaders* response_headers);

  void DroppedDueToSize();
  void DroppedAsUncacheable();

  // Stops the recording of a response whose body is compressed.
  void RefuseCompressed();

  // Records a specific, non-generic terminal outcome exactly once. The first
  // such outcome wins, which keeps the per-outcome counters mutually
  // exclusive and lets DoneAndSetHeaders() add to num_failed_ only when no
  // specific outcome fired -- so ipro_recorder_failed counts genuine
  // recording malfunctions (write/inflate error, truncated response) and
  // nothing else. Returns true if this call recorded the outcome (i.e. it was
  // the first), false if a prior outcome already claimed this recording.
  bool RecordSpecificOutcome(Variable* counter);

  const GoogleString url_;
  const GoogleString fragment_;
  const RequestHeaders::Properties request_properties_;
  const HttpOptions http_options_;

  int64 max_response_bytes_;
  const int max_concurrent_recordings_;

  HTTPValue resource_value_;
  HTTPValueFetch write_to_resource_value_;
  InflatingFetch inflating_fetch_;

  HTTPCache* cache_;
  MessageHandler* handler_;

  Variable* num_resources_;
  Variable* num_inserted_into_cache_;
  Variable* num_not_cacheable_;
  Variable* num_failed_;
  Variable* num_dropped_due_to_load_;
  Variable* num_dropped_due_to_size_;
  Variable* num_dropped_content_type_;
  Variable* num_error_status_;
  Variable* num_skipped_transient_;
  Variable* num_empty_;
  Variable* num_dropped_cors_specific_;

  // Track how many simultaneous recordings are underway in this process.  Not
  // used when max_concurrent_recordings_ == 0 (unlimited).
  static AtomicInt32 active_recordings_;
  // The status code from the response headers for RememberNotCacheable.
  int status_code_;
  // Something went wrong and this resource shouldn't be saved.
  bool failure_;

  // The body could not be recorded: it failed to inflate, its compressed
  // stream ended early, or the value writer refused it (for instance a
  // chunked body past the size limit). The failure is remembered, so the URL
  // is not recorded again until the failed-fetch retry window passes.
  bool body_write_failed_ = false;

  // True once a specific (non-generic) terminal outcome has fired and bumped
  // its own counter. Guards RecordSpecificOutcome() (first outcome wins) and
  // tells DoneAndSetHeaders() not to also bump num_failed_.
  bool specific_outcome_recorded_;

  // Track that ConsiderResponseHeaders() is called with full headers
  // exactly once.
  bool full_response_headers_considered_;

  // Track that ConsiderResponseHeaders() is called before DoneAndSetHeaders()
  bool consider_response_headers_called_;

  // Track whether SaveCacheControl was called and if so what it was given.  We
  // need both to distinuguish between not calling SaveCacheControl and giving
  // it the empty string.
  bool cache_control_set_;
  GoogleString cache_control_;

  InPlaceResourceRecorder(const InPlaceResourceRecorder&) = delete;
  InPlaceResourceRecorder& operator=(const InPlaceResourceRecorder&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_IN_PLACE_RESOURCE_RECORDER_H_

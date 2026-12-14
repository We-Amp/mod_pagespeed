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

#ifndef NET_INSTAWEB_HTTP_PUBLIC_INFLATING_FETCH_H_
#define NET_INSTAWEB_HTTP_PUBLIC_INFLATING_FETCH_H_

#include <memory>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/http_value.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/gzip_inflater.h"

namespace net_instaweb {

class MessageHandler;

// This Fetch layer helps work with origin servers that serve gzipped
// content even when request-headers do not include
// accept-encoding:gzip.  In that scenario, this class inflates the
// content and strips the content-encoding:gzip response header.
//
// Some servers will serve gzipped content even to clients that didn't
// ask for it.  Depending on the serving environment, we may also want
// to ask backend servers for gzipped content even if we want cleartext
// to be sent to the Write methods.  Users of this class can force this
// by calling EnableGzipFromBackend.
class InflatingFetch : public SharedAsyncFetch {
 public:
  // Largest size a body may inflate to.  A body that would inflate past it
  // fails like a corrupt one, with no more than this many bytes written.
  static const int64 kMaxInflatedBytes = 256 << 20;

  explicit InflatingFetch(AsyncFetch* fetch);
  ~InflatingFetch() override;

  // Adds accept-encoding:gzip to the request headers sent to the
  // origin.  The data is inflated as we Write it.  If deflate
  // or gzip was already in the request then this has no effect.
  void EnableGzipFromBackend();

  // Inflate a GZipped HTTPValue if it has been gzipped-compressed,
  // updating the headers to reflect the new state.  Returns false if
  // the data was not compressed, or inflates past max_inflated_bytes,
  // leaving dest unmodified.
  //
  // Notes: dest and src should not be the same object.  If the
  // unzip fails, you may need to link src into dest.
  static bool UnGzipValueIfCompressed(
      const HTTPValue& src, ResponseHeaders* headers, HTTPValue* dest,
      MessageHandler* handler, int64 max_inflated_bytes = kMaxInflatedBytes);

  // Lowers (or restores) the size a streamed body may inflate to.
  void set_max_inflated_bytes(int64 max_inflated_bytes) {
    max_inflated_bytes_ = max_inflated_bytes;
  }
  // GZip compress HTTPValue, updating the headers reflect the new
  // state, output to compressed_value. Returns true if the value is
  // successfully compressed.
  static bool GzipValue(int compression_level, const HTTPValue& http_value,
                        HTTPValue* compressed_value, ResponseHeaders* headers,
                        MessageHandler* handler);

  // Whether the body being inflated stopped before the end of its compressed
  // stream (or its trailer): it may be only part of the resource. False when
  // nothing is being inflated, or no body arrived.
  bool InflatedBodyIncomplete() const;

  // A memory-mapped (zero-copy) serve must not bypass inflation: de-alias
  // with the verified copy (CopyMappedVerified), then run the copying
  // Write() so HandleWrite can inflate when required.  The inflater (and
  // any port underneath) may hold its input pointer across blocking
  // downstream writes, so raw mapped bytes must not enter it; and a torn
  // borrow (verify fails after the memcpy) fails the fetch rather than
  // inflating garbage.
  bool WriteMapped(const StringPiece& mmap_sp,
                   const MappedSharedString& keepalive,
                   MessageHandler* handler) override {
    GoogleString owned;
    if (!CopyMappedVerified(mmap_sp, keepalive, &owned)) {
      return false;
    }
    return Write(owned, handler);
  }

 protected:
  // If inflation is required, inflates and passes bytes to the linked fetch,
  // otherwise just passes bytes.
  bool HandleWrite(const StringPiece& sp, MessageHandler* handler) override;

  // A shared-storage serve must not bypass inflation either: force the
  // copying HandleWrite instead of forwarding the reference.
  bool HandleWriteShared(const StringPiece& content,
                         const SharedString& /*storage*/,
                         MessageHandler* handler) override {
    return HandleWrite(content, handler);
  }

  // Analyzes headers and depending on the request settings and flags will
  // either setup inflater or not.
  void HandleHeadersComplete() override;
  void HandleDone(bool success) override;
  void Reset() override;

 private:
  void InitInflater(GzipInflater::InflateType, const StringPiece& value);

  // If this returns true, it means that we should not inflate incoming data and
  // pass it to the caller as is, since that is what caller requested.
  bool IsCompressionAllowedInRequest();

  std::unique_ptr<GzipInflater> inflater_;

  // Caching gate inside IsCompressionAllowedInRequest().
  bool request_checked_for_accept_encoding_;

  // Will be set to true if accepted encoding included gzip and/or deflate.
  bool compression_desired_;

  // Whether any kind of error happened to the inflater. Once set to true, never
  // gets reset.
  bool inflate_failure_;

  // Whether the inflater has been given any of the body.
  bool inflater_saw_input_ = false;

  // Largest size this fetch lets a body inflate to.
  int64 max_inflated_bytes_;

  // Number of bytes inflated and passed on to the linked fetch so far.
  int64 inflated_bytes_;

  InflatingFetch(const InflatingFetch&) = delete;
  InflatingFetch& operator=(const InflatingFetch&) = delete;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_HTTP_PUBLIC_INFLATING_FETCH_H_

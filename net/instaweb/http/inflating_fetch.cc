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

#include "net/instaweb/http/public/inflating_fetch.h"

#include <memory>

#include "base/logging.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

const int64 InflatingFetch::kMaxInflatedBytes;

namespace {

// Removes the last content coding equal to `coding`, the one that inflating
// the body once undoes. An earlier one that is the same still applies.
void RemoveLastContentCoding(StringPiece coding, ResponseHeaders* headers) {
  ConstStringStarVector values;
  headers->Lookup(HttpAttributes::kContentEncoding, &values);
  StringVector kept;
  bool removed = false;
  for (int i = values.size() - 1; i >= 0; --i) {
    if (values[i] == nullptr || values[i]->empty()) {
      continue;
    }
    if (!removed && StringCaseEqual(*values[i], coding)) {
      removed = true;
    } else {
      kept.insert(kept.begin(), *values[i]);
    }
  }
  headers->RemoveAll(HttpAttributes::kContentEncoding);
  if (!kept.empty()) {
    headers->Add(HttpAttributes::kContentEncoding, JoinCollection(kept, ", "));
  }
}

}  // namespace

InflatingFetch::InflatingFetch(AsyncFetch* fetch)
    : SharedAsyncFetch(fetch), max_inflated_bytes_(kMaxInflatedBytes) {
  Reset();
}

InflatingFetch::~InflatingFetch() { Reset(); }

bool InflatingFetch::IsCompressionAllowedInRequest() {
  if (!request_checked_for_accept_encoding_) {
    request_checked_for_accept_encoding_ = true;
    ConstStringStarVector v;
    if (request_headers()->Lookup(HttpAttributes::kAcceptEncoding, &v)) {
      for (auto& accept_encoding : v) {
        if (accept_encoding != nullptr) {
          StringPiece value = *accept_encoding;
          if (StringCaseEqual(value, HttpAttributes::kGzip) ||
              StringCaseEqual(value, HttpAttributes::kDeflate)) {
            // TODO(jmarantz): what if we want only deflate, but get gzip?
            // What if we want only gzip, but get deflate?  I think this will
            // rarely happen in practice but we could handle it here.
            compression_desired_ = true;
            break;
          }
        }
      }
    }
  }
  return compression_desired_;
}

void InflatingFetch::EnableGzipFromBackend() {
  if (!IsCompressionAllowedInRequest()) {
    request_headers()->Add(HttpAttributes::kAcceptEncoding,
                           HttpAttributes::kGzip);
  }
}

bool InflatingFetch::HandleWrite(const StringPiece& sp,
                                 MessageHandler* handler) {
  if (inflate_failure_) {
    return false;
  }
  if (inflater_.get() == nullptr) {
    return SharedAsyncFetch::HandleWrite(sp, handler);
  }

  DCHECK(!inflater_->HasUnconsumedInput());
  bool status = false;
  if (!inflater_->error()) {
    status = inflater_->SetInput(sp.data(), sp.size());
    inflater_saw_input_ = inflater_saw_input_ || status;
    if (status && !inflater_->error()) {
      char buf[kStackBufferSize];
      while (inflater_->HasUnconsumedInput()) {
        int size = inflater_->InflateBytes(buf, sizeof buf);
        if (inflater_->error() || (size < 0)) {
          handler->Message(kWarning, "inflation failure, size=%d", size);
          inflate_failure_ = true;
          break;
        } else if (size > max_inflated_bytes_ - inflated_bytes_) {
          // Anything larger is treated like any other broken input.
          handler->Message(kWarning,
                           "inflation failure, body inflates to more than %s "
                           "bytes",
                           Integer64ToString(max_inflated_bytes_).c_str());
          inflate_failure_ = true;
          break;
        } else {
          inflated_bytes_ += size;
          status =
              SharedAsyncFetch::HandleWrite(StringPiece(buf, size), handler);
        }
      }
      if (!inflate_failure_ && inflater_->AnotherGzipMemberFollows()) {
        // Inflating only the first member would silently drop the rest.
        handler->MessageS(kWarning,
                          "inflation failure, gzip body has more than one "
                          "member");
        inflate_failure_ = true;
      }
    } else {
      handler->MessageS(kWarning, "inflation failure SetInput returning false");
      inflate_failure_ = true;
    }
  }
  return status && !inflate_failure_;
}

// Inflate a HTTPValue, if it was gzip compressed.
bool InflatingFetch::UnGzipValueIfCompressed(const HTTPValue& src,
                                             ResponseHeaders* headers,
                                             HTTPValue* dest,
                                             MessageHandler* handler,
                                             int64 max_inflated_bytes) {
  if (!src.Empty() && headers->IsGzipped()) {
    GoogleString inflated;
    StringWriter inflate_writer(&inflated);
    StringPiece content;
    src.ExtractContents(&content);
    if (GzipInflater::InflateWithLimit(content, GzipInflater::kGzip,
                                       max_inflated_bytes, &inflate_writer)) {
      if (!headers->HasValue(HttpAttributes::HttpAttributes::kVary,
                             HttpAttributes::kAcceptEncoding)) {
        headers->Add(HttpAttributes::HttpAttributes::kVary,
                     HttpAttributes::kAcceptEncoding);
      }
      headers->RemoveAll(HttpAttributes::kTransferEncoding);
      RemoveLastContentCoding(HttpAttributes::kGzip, headers);
      headers->SetContentLength(inflated.length());
      content.set(inflated.c_str(), inflated.length());
      dest->Clear();
      dest->Write(content, handler);
      dest->SetHeaders(headers);
      return true;
    }
  }
  return false;
}

bool InflatingFetch::GzipValue(int compression_level,
                               const HTTPValue& http_value,
                               HTTPValue* compressed_value,
                               ResponseHeaders* headers,
                               MessageHandler* handler) {
  StringPiece content;
  GoogleString deflated;
  int64 content_length;
  http_value.ExtractContents(&content);
  StringWriter deflate_writer(&deflated);
  if (!headers->IsGzipped() &&
      GzipInflater::Deflate(content, GzipInflater::kGzip, compression_level,
                            &deflate_writer)) {
    if (!headers->HasValue(HttpAttributes::HttpAttributes::kVary,
                           HttpAttributes::kAcceptEncoding)) {
      headers->Add(HttpAttributes::HttpAttributes::kVary,
                   HttpAttributes::kAcceptEncoding);
    }
    if (!headers->FindContentLength(&content_length)) {
      content_length = content.size();
    }
    headers->RemoveAll(HttpAttributes::kTransferEncoding);
    headers->SetOriginalContentLength(content_length);
    headers->Add(HttpAttributes::kContentEncoding, HttpAttributes::kGzip);
    headers->SetContentLength(deflated.length());
    compressed_value->SetHeaders(headers);
    compressed_value->Write(deflated, nullptr);
    return true;
  }
  return false;
}

// If we did not request gzipped/deflated content but the site gave it
// to us anyway, then interpose an inflating Writer.
//
// As of Dec 6, 2011 this URL serves gzipped content to clients that
// don't claim to accept it:
//   http://cache.boston.com/universal/js/bcom_global_scripts.js
// This is referenced from http://boston.com.
void InflatingFetch::HandleHeadersComplete() {
  ConstStringStarVector v;
  if (!IsCompressionAllowedInRequest() &&
      response_headers()->Lookup(HttpAttributes::kContentEncoding, &v)) {
    // Only a body with a single coding is inflated. When there are more, no
    // coding is removed: the limits on size are for one coding. "identity"
    // stands for none, as in HasContentCodingOtherThanSingleGzip().
    const GoogleString* coding = nullptr;
    int num_codings = 0;
    for (const GoogleString* value : v) {
      if (value != nullptr && !value->empty() &&
          !StringCaseEqual(*value, "identity")) {
        coding = value;
        ++num_codings;
      }
    }
    if (num_codings == 1) {
      if (StringCaseEqual(*coding, HttpAttributes::kGzip)) {
        InitInflater(GzipInflater::kGzip, *coding);
      } else if (StringCaseEqual(*coding, HttpAttributes::kDeflate)) {
        InitInflater(GzipInflater::kDeflate, *coding);
      }
    }
  }
  SharedAsyncFetch::HandleHeadersComplete();
}

void InflatingFetch::InitInflater(GzipInflater::InflateType type,
                                  const StringPiece& value) {
  RemoveLastContentCoding(value, response_headers());
  response_headers()->RemoveAll(HttpAttributes::kContentLength);
  response_headers()->ComputeCaching();

  // TODO(jmarantz): Consider integrating with a free-store of Inflater
  // objects to avoid re-initializing these on every request.
  inflater_ = std::make_unique<GzipInflater>(type);
  if (!inflater_->Init()) {
    inflate_failure_ = true;
    inflater_.reset(nullptr);
  }
}

bool InflatingFetch::InflatedBodyIncomplete() const {
  return inflater_ != nullptr && inflater_saw_input_ && !inflater_->finished();
}

void InflatingFetch::HandleDone(bool success) {
  if (success && !inflate_failure_ && InflatedBodyIncomplete()) {
    // The body ended before the end of the compressed stream, or without its
    // trailer, so what was inflated may be only part of the resource.
    LOG(WARNING) << "inflation failure, compressed body ends before the end "
                    "of its stream";
    inflate_failure_ = true;
  }
  SharedAsyncFetch::HandleDone(success && !inflate_failure_);
  delete this;
}

void InflatingFetch::Reset() {
  if (inflater_.get() != nullptr) {
    inflater_->ShutDown();
    inflater_.reset(nullptr);
  }
  request_checked_for_accept_encoding_ = false;
  compression_desired_ = false;
  inflate_failure_ = false;
  inflater_saw_input_ = false;
  inflated_bytes_ = 0;
  SharedAsyncFetch::Reset();
}

}  // namespace net_instaweb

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

#include "pagespeed/system/in_place_resource_recorder.h"

#include <algorithm>
#include <atomic>
#include <cstdint>

#include "base/logging.h"
#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/http_cache.h"
#include "net/instaweb/http/public/http_cache_failure.h"
#include "net/instaweb/http/public/http_value.h"
#include "net/instaweb/http/public/inflating_fetch.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/compressed_body.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/util/gzip_inflater.h"

namespace net_instaweb {

namespace {

const char kNumResources[] = "ipro_recorder_resources";
const char kNumInsertedIntoCache[] = "ipro_recorder_inserted_into_cache";
const char kNumNotCacheable[] = "ipro_recorder_not_cacheable";
const char kNumFailed[] = "ipro_recorder_failed";
const char kNumDroppedDueToLoad[] = "ipro_recorder_dropped_due_to_load";
const char kNumDroppedDueToSize[] = "ipro_recorder_dropped_due_to_size";
const char kNumDroppedContentType[] = "ipro_recorder_dropped_content_type";
const char kNumErrorStatus[] = "ipro_recorder_error_status";
const char kNumSkippedTransient[] = "ipro_recorder_skipped_transient";
const char kNumEmpty[] = "ipro_recorder_empty";
const char kNumDroppedCorsSpecific[] = "ipro_recorder_dropped_cors_specific";

// Process-wide count of recorders ever CONSTRUCTED.  Deliberately not a
// Statistics variable: it exists so a test can distinguish "the recorder was
// not used" from "the recorder was not built", and a statistics variable
// needs a Statistics object the construction site may not have reached yet.
// Monotonic and never reset, so a test reads it before and after.
std::atomic<int64_t> g_num_constructed{0};

// Whether InflatingFetch turns a body with these headers into its identity
// form.  It does for no content coding at all and for a single gzip or
// deflate, matched as whole header values the way the inflater matches them;
// a body in any other coding -- br, zstd, or a stacked list such as
// "gzip, br" -- passes through it byte for byte.
bool CanDecodeContentEncoding(const ResponseHeaders& headers) {
  ConstStringStarVector codings;
  headers.Lookup(HttpAttributes::kContentEncoding, &codings);
  int num_codings = 0;
  for (const GoogleString* coding : codings) {
    if (coding == nullptr || coding->empty() ||
        StringCaseEqual(*coding, "identity")) {
      continue;
    }
    if (!StringCaseEqual(*coding, HttpAttributes::kGzip) &&
        !StringCaseEqual(*coding, HttpAttributes::kDeflate)) {
      return false;
    }
    ++num_codings;
  }
  return num_codings <= 1;
}

}  // namespace

int64 InPlaceResourceRecorder::num_constructed() {
  return g_num_constructed.load(std::memory_order_relaxed);
}

AtomicInt32 InPlaceResourceRecorder::active_recordings_(0);

InPlaceResourceRecorder::InPlaceResourceRecorder(
    const RequestContextPtr& request_context, StringPiece url,
    StringPiece fragment, const RequestHeaders::Properties& request_properties,
    int max_response_bytes, int max_concurrent_recordings, HTTPCache* cache,
    Statistics* stats, MessageHandler* handler)
    : url_(url.data(), url.size()),
      fragment_(fragment.data(), fragment.size()),
      request_properties_(request_properties),
      http_options_(request_context->options()),
      max_response_bytes_(max_response_bytes),
      max_concurrent_recordings_(max_concurrent_recordings),
      write_to_resource_value_(request_context, &resource_value_),
      inflating_fetch_(&write_to_resource_value_),
      cache_(cache),
      handler_(handler),
      num_resources_(stats->GetVariable(kNumResources)),
      num_inserted_into_cache_(stats->GetVariable(kNumInsertedIntoCache)),
      num_not_cacheable_(stats->GetVariable(kNumNotCacheable)),
      num_failed_(stats->GetVariable(kNumFailed)),
      num_dropped_due_to_load_(stats->GetVariable(kNumDroppedDueToLoad)),
      num_dropped_due_to_size_(stats->GetVariable(kNumDroppedDueToSize)),
      num_dropped_content_type_(stats->GetVariable(kNumDroppedContentType)),
      num_error_status_(stats->GetVariable(kNumErrorStatus)),
      num_skipped_transient_(stats->GetVariable(kNumSkippedTransient)),
      num_empty_(stats->GetVariable(kNumEmpty)),
      num_dropped_cors_specific_(stats->GetVariable(kNumDroppedCorsSpecific)),
      status_code_(-1),
      failure_(false),
      specific_outcome_recorded_(false),
      full_response_headers_considered_(false),
      consider_response_headers_called_(false),
      cache_control_set_(false) {
  g_num_constructed.fetch_add(1, std::memory_order_relaxed);
  num_resources_->Add(1);
  if (limit_active_recordings() &&
      active_recordings_.BarrierIncrement(1) > max_concurrent_recordings_) {
    VLOG(1) << "IPRO: too many recordings in progress, not recording";
    RecordSpecificOutcome(num_dropped_due_to_load_);
    handler_->Message(kInfo,
                      "IPRO: not recording %s: too many concurrent recordings",
                      url_.c_str());
    failure_ = true;
  } else if (UrlNamesCompressedFile(url_)) {
    RefuseCompressed();
  }

  // The http cache also has a maximum response body length that it will accept,
  // so we need to look at max_response_bytes_ and takes the most constraining
  // of the two.
  int64 cache_max_cl = cache_->max_cacheable_response_content_length();
  if (cache_max_cl != -1) {
    if (max_response_bytes_ <= 0) {
      max_response_bytes_ = cache_max_cl;
    } else {
      max_response_bytes_ = std::min(max_response_bytes_, cache_max_cl);
    }
  }
}

InPlaceResourceRecorder::~InPlaceResourceRecorder() {
  if (limit_active_recordings()) {
    active_recordings_.BarrierIncrement(-1);
  }
}

void InPlaceResourceRecorder::InitStats(Statistics* statistics) {
  statistics->AddVariable(kNumResources);
  statistics->AddVariable(kNumInsertedIntoCache);
  statistics->AddVariable(kNumNotCacheable);
  statistics->AddVariable(kNumFailed);
  statistics->AddVariable(kNumDroppedDueToLoad);
  statistics->AddVariable(kNumDroppedDueToSize);
  statistics->AddVariable(kNumDroppedContentType);
  statistics->AddVariable(kNumErrorStatus);
  statistics->AddVariable(kNumSkippedTransient);
  statistics->AddVariable(kNumEmpty);
  statistics->AddVariable(kNumDroppedCorsSpecific);
}

bool InPlaceResourceRecorder::RecordSpecificOutcome(Variable* counter) {
  if (specific_outcome_recorded_) {
    return false;
  }
  specific_outcome_recorded_ = true;
  counter->Add(1);
  return true;
}

void InPlaceResourceRecorder::RefuseCompressed() {
  // Not remembered against the URL: the coding can be negotiated per request,
  // and the next client may well be answered with a plain body.
  if (RecordSpecificOutcome(num_skipped_transient_)) {
    handler_->Message(kInfo, "IPRO: not recording %s: compressed file",
                      url_.c_str());
  }
  failure_ = true;
}

bool InPlaceResourceRecorder::Write(const StringPiece& contents,
                                    MessageHandler* handler) {
  DCHECK(consider_response_headers_called_);
  if (failure_) {
    return false;
  }

  // Write into resource_value_ decompressing if needed. A write/inflate
  // error here is a genuine recording malfunction: leave it uncounted so
  // DoneAndSetHeaders() attributes it to num_failed_. Write() short-circuits
  // once failure_ is set, so this fires at most once per recording.
  failure_ = !inflating_fetch_.Write(contents, handler_);
  if (failure_) {
    body_write_failed_ = true;
    handler_->Message(kWarning,
                      "IPRO: failed to record %s: write/inflate error",
                      url_.c_str());
  }
  if (max_response_bytes_ <= 0 ||
      resource_value_.contents_size() < max_response_bytes_) {
    return !failure_;
  } else {
    DroppedDueToSize();
    VLOG(1) << "IPRO: MaxResponseBytes exceeded while recording " << url_;
    return false;
  }
}

void InPlaceResourceRecorder::ConsiderResponseHeaders(
    HeadersKind headers_kind, ResponseHeaders* response_headers) {
  CHECK(response_headers != nullptr);
  DCHECK(!full_response_headers_considered_);

  if (!consider_response_headers_called_) {
    consider_response_headers_called_ = true;
    // These are the headers of the bytes about to stream past: whether what
    // arrives is the identity form of the resource or an encoding of it.  A
    // body in a coding the inflater cannot undo must not be recorded at all,
    // since DoneAndSetHeaders() would drop its Content-Encoding and store the
    // encoded bytes as the identity form.  Not remembered against the URL:
    // the coding is negotiated per request, and the next client may well be
    // answered with a plain body.  The response itself is untouched.
    if (!CanDecodeContentEncoding(*response_headers)) {
      if (RecordSpecificOutcome(num_skipped_transient_)) {
        handler_->Message(kInfo,
                          "IPRO: not recording %s: unsupported "
                          "Content-Encoding",
                          url_.c_str());
      }
      failure_ = true;
      return;
    }
    // In first call, set up headers for potential deflating. We basically only
    // care about Content-Encoding, plus AsyncFetch gets unhappy with 0
    // status code.
    inflating_fetch_.response_headers()->CopyFrom(*response_headers);
    write_to_resource_value_.response_headers()->set_status_code(
        HttpStatus::kOK);
  }

  status_code_ = response_headers->status_code();

  // Shortcut for bailing out early when the response will be too large.
  int64 content_length;
  if (max_response_bytes_ > 0 &&
      response_headers->FindContentLength(&content_length) &&
      content_length > max_response_bytes_) {
    VLOG(1) << "IPRO: Content-Length header indicates that [" << url_
            << "] is too large to record (" << content_length << " bytes)";
    DroppedDueToSize();
    return;
  }

  // Check if IPRO applies considering the content type, if we have one at
  // this point.  Depending on the server, we may only know the content type
  // after the we are called with kFullHeaders.
  //
  // Note: in a proxy setup it might be desirable to cache HTML and
  // non-rewritable Content-Types to avoid re-fetching from the origin server.
  //
  // If we have the full-headers, then we demand to have a good content type
  // now.
  if (response_headers->Has(HttpAttributes::kContentType) ||
      (headers_kind == kFullHeaders)) {
    const ContentType* content_type = response_headers->DetermineContentType();

    // Bail if not an image, css, or JS.
    if ((content_type == nullptr) ||
        !(content_type->IsImage() || content_type->IsCss() ||
          content_type->IsJsLike())) {
      // Not an image/CSS/JS-like content type: this is an expected, benign
      // bail (HTML, PDF, plain text, ...), not a recording malfunction.
      // Count it in its own bucket so it never inflates num_failed_.
      if (RecordSpecificOutcome(num_dropped_content_type_)) {
        handler_->Message(kInfo,
                          "IPRO: not recording %s: content type is not "
                          "rewritable (image/CSS/JS)",
                          url_.c_str());
      }
      // DroppedAsUncacheable().  If at some point we decide to go this
      // way, we must also change the expected cache_inserts count in
      // test/system/system/test_blocking_rewrite.py's "Blocking rewrite
      // enabled" case.
      if (headers_kind == kFullHeaders) {
        // If we have to wait till we have recorded all the bytes to learn
        // that this content-type is uninteresting, then we should cache
        // that so we don't have to re-record.
        DroppedAsUncacheable();
      } else {
        // If we were able to learn the content-type early then the added
        // caching pressure is not worth short-circuiting the filter, and we can
        // simply bail here on every request.
        // scripts/siege_html_high_entropy.sh saw a 16% benefit with this
        // strategy.
        failure_ = true;
      }
      return;
    }
  }

  if (headers_kind != kFullHeaders) {
    return;
  }
  full_response_headers_considered_ = true;

  // The response is judged with the Cache-Control it had before the
  // in-place s-maxage (SaveCacheControl), as it is stored below.
  if (cache_control_set_) {
    response_headers->RemoveAll(HttpAttributes::kCacheControl);
    if (!cache_control_.empty()) {
      response_headers->Add(HttpAttributes::kCacheControl, cache_control_);
    }
    response_headers->ComputeCaching();
  }

  // Store decisions use the stricter of the origin's and the server's
  // caching headers: the final headers are judged as they stand here, and
  // again below with the origin's caching fields in their place, when the
  // seam supplied them.
  //
  // The recorded response is the one the server produced for THIS client's
  // request, with its own Accept, Origin, User-Agent and so on.  An answer
  // that varies on any of those belongs to this client only, so both checks
  // refuse any Vary beyond Accept-Encoding whatever RespectVary says.
  //
  // A response to a request that carried a cookie may be that visitor's own;
  // both checks also require the origin to mark it shareable.  A response
  // that sets a cookie is not recorded.
  const bool sets_cookie =
      response_headers->SetsCookie() || origin_sets_cookie();
  const bool server_allows_storing =
      !has_origin_caching_headers() ||
      (response_headers->IsProxyCacheable(
           request_properties_, ResponseHeaders::kRespectVaryOnResources,
           ResponseHeaders::kNoValidator) &&
       response_headers->MayShareForRequest(request_properties_));
  ApplyOriginCachingHeaders(response_headers,
                            cache_control_set_ ? &cache_control_ : nullptr);

  // For 4xx and 5xx we can't IPRO, but we can also cache the failure so we
  // don't retry recording for a bit: five minutes for a 4xx, which describes
  // the resource, and the short transient window for a 5xx, which describes
  // the origin's condition right now.
  if (response_headers->IsErrorStatus()) {
    FetchResponseStatus failure_kind = kFetchStatusTransientError;
    if (status_code_ >= 400 && status_code_ < 500) {
      failure_kind = kFetchStatus4xxError;
    }
    cache_->RememberFailure(url_, fragment_, failure_kind, handler_);
    // A 4xx/5xx origin response is a broken-resource signal for the operator,
    // but not a recorder malfunction; it gets its own counter.
    if (RecordSpecificOutcome(num_error_status_)) {
      handler_->Message(kInfo, "IPRO: not recording %s: origin returned %d",
                        url_.c_str(), status_code_);
    }
    failure_ = true;
    return;
  }

  // We can't optimize anything that's not a 200, so say recording failed
  // for such statuses. However, we don't cache the failure here: for statuses
  // like 304 and 206 an another response is likely to be a 200 soon. We group
  // the other stuff with them here since it's the conservative default.
  if (status_code_ != HttpStatus::kOK) {
    // Transient non-200 (304 Not Modified, 206 Partial Content, ...):
    // deliberately not remembered, and not a malfunction. Own counter.
    if (RecordSpecificOutcome(num_skipped_transient_)) {
      handler_->Message(kInfo,
                        "IPRO: not recording %s: transient status %d "
                        "(not a 200)",
                        url_.c_str(), status_code_);
    }
    failure_ = true;
    return;
  }

  // A response made for one origin, such as the server's answer to a CORS
  // request the in-place path declined, is not what other requests get:
  // storing it would replace the entry they are served (and optimized)
  // from.  Nothing is remembered against the URL either, so the next
  // response that suits every request is recorded as usual.
  if (http_options_.ipro_cors_guard &&
      CacheUrlAsyncFetcher::IsCorsSpecificResponse(*response_headers)) {
    if (RecordSpecificOutcome(num_dropped_cors_specific_)) {
      handler_->Message(kInfo,
                        "IPRO: not recording %s: response is specific to one "
                        "origin",
                        url_.c_str());
    }
    failure_ = true;
    return;
  }

  bool is_cacheable =
      server_allows_storing && !sets_cookie &&
      response_headers->IsProxyCacheable(
          request_properties_, ResponseHeaders::kRespectVaryOnResources,
          ResponseHeaders::kNoValidator) &&
      response_headers->MayShareForRequest(request_properties_);
  if (!is_cacheable) {
    DroppedAsUncacheable();
    // Cache-Control forbids caching: an expected policy outcome, not a
    // malfunction. Keeps its existing dedicated counter.
    if (RecordSpecificOutcome(num_not_cacheable_)) {
      handler_->Message(kInfo,
                        "IPRO: not recording %s: response is not cacheable",
                        url_.c_str());
    }
    return;
  }
}

void InPlaceResourceRecorder::DroppedDueToSize() {
  // Oversize responses are a deliberate size-limit policy outcome, not a
  // malfunction; keep their dedicated counter and out of num_failed_.
  if (RecordSpecificOutcome(num_dropped_due_to_size_)) {
    handler_->Message(kInfo,
                      "IPRO: not recording %s: response exceeds the size limit",
                      url_.c_str());
  }
  // Too big == too big to cache.
  DroppedAsUncacheable();
}

void InPlaceResourceRecorder::DroppedAsUncacheable() {
  if (!failure_) {
    cache_->RememberFailure(url_, fragment_,
                            status_code_ == 200 ? kFetchStatusUncacheable200
                                                : kFetchStatusUncacheableError,
                            handler_);
    failure_ = true;
  }
}

void InPlaceResourceRecorder::SaveCacheControl(const char* cache_control) {
  cache_control_set_ = true;
  if (cache_control != nullptr) {
    cache_control_ = cache_control;
  }
}

void InPlaceResourceRecorder::DoneAndSetHeaders(
    ResponseHeaders* response_headers, bool entire_response_received) {
  if (!entire_response_received && !failure_) {
    // To record successfully, we must have a complete response.  Otherwise you
    // get https://github.com/apache/incubator-pagespeed-mod/issues/1081.
    // A truncated response is a genuine recording failure: leave it uncounted
    // by the specific buckets so it lands in num_failed_ below.  A recording
    // that was already refused is finished by the server before the body
    // ends; that is not a truncation, and it has logged its own reason.
    handler_->Message(
        kWarning, "IPRO: failed to record %s: incomplete/truncated response",
        url_.c_str());
    Fail();
  } else if (!failure_ && inflating_fetch_.InflatedBodyIncomplete()) {
    // The whole response arrived, but its compressed body stops before the
    // end of the compressed stream: what was inflated may be only part of
    // the resource. Counted as failed, like a truncated response.
    handler_->Message(kWarning,
                      "IPRO: failed to record %s: compressed body ends "
                      "before the end of its stream",
                      url_.c_str());
    body_write_failed_ = true;
    Fail();
  }

  if (!failure_ && !full_response_headers_considered_) {
    ConsiderResponseHeaders(kFullHeaders, response_headers);
  } else if (!failure_) {
    // A seam that offered its full headers early (IIS) hands a fresh copy
    // here: what is stored carries the stricter caching headers as well.
    ApplyOriginCachingHeaders(response_headers,
                              cache_control_set_ ? &cache_control_ : nullptr);
  }

  // Ignore Empty 200 responses.
  // https://github.com/apache/incubator-pagespeed-mod/issues/1050
  // A legal empty resource is a deliberate cache-the-skip, not a malfunction,
  // so it gets its own counter. Guarded on !failure_ so a truncated or
  // otherwise-failed response that happens to be empty stays a genuine
  // failure rather than being reclassified as "empty".
  if (!failure_ && status_code_ == HttpStatus::kOK &&
      resource_value_.contents_size() == 0) {
    cache_->RememberFailure(url_, fragment_, kFetchStatusEmpty, handler_);
    if (RecordSpecificOutcome(num_empty_)) {
      handler_->Message(kInfo, "IPRO: not recording %s: empty 200 response",
                        url_.c_str());
    }
    failure_ = true;
  }

  // The recorder may not have seen the header that states the coding: a
  // header rule can add it later.  A gzip body whose headers say so is stored
  // with that header, below.
  if (!failure_) {
    StringPiece contents;
    resource_value_.ExtractContents(&contents);
    if (!(GzipInflater::HasGzipMagicBytes(contents) &&
          response_headers->HasValue(HttpAttributes::kContentEncoding,
                                     HttpAttributes::kGzip)) &&
        BodyIsCompressed(contents, *response_headers)) {
      RefuseCompressed();
    }
  }

  if (failure_) {
    if (body_write_failed_) {
      // The same origin answer would fail the same way: do not record the
      // URL again, inflating and warning on every request, until the
      // remembered failure expires.
      cache_->RememberFailure(url_, fragment_, kFetchStatusOtherError,
                              handler_);
    }
    // num_failed_ counts genuine recording malfunctions only. Every expected
    // or policy outcome above recorded a specific counter and set
    // specific_outcome_recorded_, so only write/inflate errors and truncated
    // responses reach this bump.
    if (!specific_outcome_recorded_) {
      num_failed_->Add(1);
    }
  } else {
    // We are skeptical of the correctness of the  content-encoding here,
    // since it can  be captured post-mod_deflate with pre-deflate content.
    // Also note that content-length doesn't have to be accurate either, since
    // it can be due to compression; we do still use it for quickly reject since
    // if gzip'd is too large uncompressed is likely too large, too. We sniff
    // the content to make sure that the headers match the Content-Encoding.
    StringPiece contents;
    resource_value_.ExtractContents(&contents);
    // TODO(jcrowell): remove this sniffing fix, and do a proper fix by merging
    // the IPRO filters in mod_instaweb.cc and in ngx_pagespeed.
    if (!GzipInflater::HasGzipMagicBytes(contents)) {
      // Only remove these headers if the content is not gzipped.
      response_headers->RemoveAll(HttpAttributes::kContentEncoding);
    }
    response_headers->RemoveAll(HttpAttributes::kContentLength);

    if (cache_control_set_ && !has_origin_caching_headers()) {
      // Use the cache control value from SaveCacheControl instead of the one in
      // the response.  When the seam supplied the origin's caching headers,
      // `response_headers` already carries the stricter of them and the
      // server's, and that stands.
      response_headers->RemoveAll(HttpAttributes::kCacheControl);
      if (!cache_control_.empty()) {
        response_headers->Add(HttpAttributes::kCacheControl, cache_control_);
      }
    }

    resource_value_.SetHeaders(response_headers);
    cache_->Put(url_, fragment_, request_properties_, http_options_,
                &resource_value_, handler_);
    // TODO(sligocki): Start IPRO rewrite.
    num_inserted_into_cache_->Add(1);
  }
  delete this;
}

}  // namespace net_instaweb

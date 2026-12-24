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

#include "pagespeed/system/daemon_ipro_recorder.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/atomic_int32.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/compressed_body.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_adapter.h"
#include "pagespeed/system/daemon_health.h"
#include "pagespeed/system/site_cache_fragment.h"

namespace net_instaweb {

AtomicInt32 DaemonIproRecorder::num_constructed_(0);

namespace {

// Joins every value of a repeated header into one comma-separated field
// value.  RFC 9110 says a repeated field IS one list, and the predicates on
// the other side are written against the list -- offering them one line at a
// time accepts combinations the list as a whole is refused for.
GoogleString JoinHeader(const ResponseHeaders& headers, StringPiece name) {
  ConstStringStarVector values;
  if (!headers.Lookup(name, &values)) {
    return GoogleString();
  }
  GoogleString joined;
  for (const GoogleString* value : values) {
    if (value == nullptr) {
      continue;
    }
    if (!joined.empty()) {
      StrAppend(&joined, ",");
    }
    StrAppend(&joined, *value);
  }
  return joined;
}

// Whether the headers state no content coding other than identity, read over
// EVERY value of the field.  Lookup1 answers null for a repeated header, so a
// coding stated on a second line used to read as "no coding" and let a body
// in that coding be captured as the origin's own bytes.  A single value
// is judged as before: anything but identity refuses.
bool StatesIdentityCodingOnly(const ResponseHeaders& headers) {
  ConstStringStarVector values;
  if (!headers.Lookup(HttpAttributes::kContentEncoding, &values)) {
    return true;
  }
  for (const GoogleString* value : values) {
    if (value != nullptr && !StringCaseEqual(*value, "identity")) {
      return false;
    }
  }
  return true;
}

// The header names ReportBlockingHeader has reported in this process, in lower
// case.
std::mutex g_reported_headers_mutex;
StringSet* g_reported_headers = nullptr;

}  // namespace

DaemonIproRecorder::DaemonIproRecorder(const DaemonAbi* abi, void* cache,
                                       StringPiece socket_path,
                                       const DaemonRecordRequest& request,
                                       const HttpOptions& http_options,
                                       Timer* timer, MessageHandler* handler,
                                       RewriteStats* stats)
    : abi_(abi),
      cache_(cache),
      socket_path_(socket_path.data(), socket_path.size()),
      request_(request),
      http_options_(http_options),
      timer_(timer),
      handler_(handler),
      stats_(stats),
      names_compressed_file_(UrlNamesCompressedFile(request.url)),
      constructed_ms_(timer == nullptr ? 0 : timer->NowMs()) {
  num_constructed_.BarrierIncrement(1);
}

DaemonIproRecorder::~DaemonIproRecorder() = default;

int64 DaemonIproRecorder::num_constructed() { return num_constructed_.value(); }

bool DaemonIproRecorder::Write(const StringPiece& contents,
                               MessageHandler* /*handler*/) {
  if (!wants_body()) {
    // Already decided; keep taking the bytes so the response still reaches
    // the client, but stop growing a buffer nothing will use.
    return true;
  }
  if (static_cast<int64>(body_.size() + contents.size()) >
      kDaemonOriginalContentCapBytes) {
    // The cap is applied HERE, at the byte that crosses it, rather than to a
    // finished buffer: the whole point is not to hold the response in memory
    // in order to find out it was too big.  Not a failure -- a response that
    // is too large to keep as a durable original is an ordinary outcome, and
    // the response itself is unaffected.
    over_cap_ = true;
    body_.clear();
    return true;
  }
  contents.AppendToString(&body_);
  return true;
}

void DaemonIproRecorder::ConsiderResponseHeaders(
    HeadersKind headers_kind, ResponseHeaders* response_headers) {
  if (response_headers == nullptr) {
    return;
  }
  // HTML is never recorded on this substrate (see DoneAndSetHeaders), and
  // its content type is known here, before the body.  Deciding now means the
  // body -- for HTML, the rewritten page streaming out to the client -- is
  // never held in memory only to be refused once it has all passed.  Judged
  // with the same classifier, over the same header line, the gate uses, and
  // for either kind of headers: a seam that offers only its full headers
  // (IIS) states the content type just as well.  Sticky once set.
  if (abi_ != nullptr) {
    const char* content_type =
        response_headers->Lookup1(HttpAttributes::kContentType);
    if (abi_->ClassifyContentType(content_type) == kPsContentHtml) {
      html_at_headers_ = true;
      GoogleString().swap(body_);
    }
  }
  // A response that states a length over the cap is refused when its body
  // crosses it (Write).  Decided here instead, for either kind of headers, so
  // a seam that reads the body in order to offer it does not start.  Sticky.
  int64 stated_length = 0;
  if (response_headers->FindContentLength(&stated_length) &&
      stated_length > kDaemonOriginalContentCapBytes) {
    over_cap_ = true;
    GoogleString().swap(body_);
  }
  if (headers_kind != kPreliminaryHeaders) {
    return;
  }
  // The one thing worth knowing before the body arrives: whether what is
  // about to stream past is the origin's bytes or an encoded form of them.
  // Deciding now costs nothing; deciding at the end costs a buffered copy of
  // a body that was never recordable.
  if (!StatesIdentityCodingOnly(*response_headers)) {
    failure_ = true;
  } else {
    // The encoding of the bytes about to be captured, remembered for
    // BuildInput: the capture sits before the server's compressor, so an
    // identity body can still reach finalized headers that carry one.
    captured_identity_ = true;
  }
}

void DaemonIproRecorder::SaveCacheControl(const char* cache_control) {
  cache_control_saved_ = true;
  saved_cache_control_ = cache_control == nullptr ? "" : cache_control;
}

void DaemonIproRecorder::SetOriginHeaders(
    std::unique_ptr<ResponseHeaders> origin) {
  origin_headers_ = std::move(origin);
}

void DaemonIproRecorder::ClearReportedHeadersForTesting() {
  std::lock_guard<std::mutex> lock(g_reported_headers_mutex);
  delete g_reported_headers;
  g_reported_headers = nullptr;
}

void DaemonIproRecorder::ReportBlockingHeader(StringPiece name) const {
  if (handler_ == nullptr) {
    return;
  }
  GoogleString key(name.data(), name.size());
  LowerString(&key);
  {
    std::lock_guard<std::mutex> lock(g_reported_headers_mutex);
    if (g_reported_headers == nullptr) {
      g_reported_headers = new StringSet;
    }
    if (g_reported_headers->size() >= kMaxReportedHeaders ||
        !g_reported_headers->insert(key).second) {
      return;
    }
  }
  // These two count whoever added them, so do not blame the origin.
  const bool from_origin =
      key != "vary" && key != "set-cookie" && key != "set-cookie2";
  handler_->Message(
      kWarning,
      "%s://%s%s is not optimized in place: an answer from the cache cannot "
      "reproduce its response header %s%s. Reported once per header name.",
      request_.scheme.c_str(), request_.hostname.c_str(), request_.url.c_str(),
      name.as_string().c_str(),
      from_origin ? ", which comes from the origin" : "");
}

void DaemonIproRecorder::BuildInput(const ResponseHeaders& response_headers,
                                    DaemonRecordInput* input) {
  input->url = request_.url;
  input->hostname = request_.hostname;
  input->scheme = request_.scheme;
  input->site = request_.site;

  const char* content_type =
      response_headers.Lookup1(HttpAttributes::kContentType);
  if (content_type != nullptr) {
    input->content_type = content_type;
  }
  // THE ENCODING OF THE CAPTURED BYTES, NOT THE FINALIZED HEADERS'.  The
  // capture sits before the server's compressor, so a response the origin
  // sent as identity can reach this point with `Content-Encoding: gzip` --
  // the compressor's statement about the bytes the client receives, not
  // about `body_`, which holds the uncompressed form.  Carrying it to the
  // gate would refuse the record as content-encoded and, worse, would stamp
  // the one field this class exists to keep truthful with a lie.  It is
  // dropped rather than trusted, decided from the headers the seam stated
  // at capture time; the classic recorder reaches its verdict on the same
  // question from the other end, sniffing the captured body, and
  // DoneAndSetHeaders keeps such a check here as the backstop.  A
  // seam that never showed preliminary headers keeps the finalized value
  // and the gate's refusal decides it -- the WHOLE list, as with Vary below:
  // a coding stated one per header line must reach the gate, not read as
  // none.  Into a member, borrowed by the gate after this returns.
  if (!captured_identity_) {
    content_encoding_storage_ =
        JoinHeader(response_headers, HttpAttributes::kContentEncoding);
    if (!content_encoding_storage_.empty()) {
      input->content_encoding = content_encoding_storage_;
    }
  }
  const char* etag = response_headers.Lookup1(HttpAttributes::kEtag);
  if (etag != nullptr) {
    input->etag = etag;
  }

  // Into a MEMBER, and then borrowed.  See the declaration: the gate reads
  // this through a StringPiece after BuildInput returns.
  vary_storage_ = JoinHeader(response_headers, HttpAttributes::kVary);
  input->vary = vary_storage_;

  // THE ORIGIN'S Cache-Control, not the one on the wire.  The serving path
  // rewrites Cache-Control on an unoptimized response, and recording that
  // would record our own answer as the origin's.  When the seam supplied the
  // origin's caching headers, DoneAndSetHeaders has already put the stricter
  // of them and the server's into `response_headers`, and that stands.
  // Otherwise SaveCacheControl is how the original reaches us; only when it
  // was never called does the header itself stand.
  input->cache_control_lines.clear();
  if (cache_control_saved_ && !has_origin_caching_headers()) {
    if (!saved_cache_control_.empty()) {
      input->cache_control_lines.push_back(saved_cache_control_);
    }
  } else {
    ConstStringStarVector values;
    if (response_headers.Lookup(HttpAttributes::kCacheControl, &values)) {
      for (const GoogleString* value : values) {
        if (value != nullptr) {
          input->cache_control_lines.push_back(*value);
        }
      }
    }
  }

  input->last_modified_ms = response_headers.last_modified_time_ms();

  int64 age = 0;
  const char* age_header = response_headers.Lookup1(HttpAttributes::kAge);
  if (age_header != nullptr && StringToInt64(age_header, &age) && age > 0) {
    input->age_seconds = age;
  }

  input->content_length = static_cast<int64>(body_.size());

  // EVERY response header, verbatim, for the reproducible-set predicate.  The
  // pieces point into `response_headers`, which outlives the gate call --
  // DoneAndSetHeaders holds it for the whole of the record.
  //
  // THE WHOLE SET, not a filtered one: the predicate is fail-closed over
  // whatever it is handed, and a seam that pre-filtered would be answering the
  // rule here with a list that drifts from the one the predicate keeps.
  //
  // THESE ARE THE SERVER'S FINALIZED RESPONSE HEADERS, NOT THE ORIGIN'S, and
  // the predicate is written against that fact rather than in spite of it.
  // This seam runs after the server has merged everything it adds to a
  // response -- its own `Date` (set here, a line below the gather, because the
  // server does not put one in the outgoing table), the resource headers it
  // fixes for a static response, and anything a site-wide configuration
  // directive contributes.  So the list below is a superset of what the origin
  // sent, and the members that are not the origin's are exactly the ones the
  // SERVING side will add again on the way out -- which is why they belong in
  // the predicate's serve-generated class rather than being filtered here.
  //
  // Two of those are worth naming because they are the ones that would
  // otherwise mark every response on this server for ever: `Accept-Ranges`,
  // which rides on essentially every static resource, and `Age`, which rides
  // on every response from a proxy- or CDN-fronted origin.  A `Cache-Control`
  // the serving path rewrote (the case SaveCacheControl exists for) is a third
  // and costs nothing: the field is reproducible whatever its value.
  //
  // This list alone does not tell a header a site-wide directive added from
  // one the origin sent; the origin's own list below does, where the seam
  // supplies it (SetOriginHeaders).
  input->response_headers.clear();
  input->response_headers.reserve(response_headers.NumAttributes());
  for (int i = 0, n = response_headers.NumAttributes(); i < n; ++i) {
    input->response_headers.push_back(DaemonOriginHeader{
        response_headers.Name(i), response_headers.Value(i)});
  }

  // Incomplete is the same as unknown: every header is then judged as the
  // origin's.
  input->has_origin_headers =
      origin_headers_ != nullptr && !origin_headers_->HeadersOverflowed();
  input->origin_headers.clear();
  if (input->has_origin_headers) {
    for (int i = 0, n = origin_headers_->NumAttributes(); i < n; ++i) {
      input->origin_headers.push_back(DaemonOriginHeader{
          origin_headers_->Name(i), origin_headers_->Value(i)});
    }
  }

  input->accept = request_.accept;
  input->user_agent = request_.user_agent;
  input->save_data = request_.save_data;
  input->accept_encoding = request_.accept_encoding;
  input->sec_ch_dpr = request_.sec_ch_dpr;
  input->option_context = request_.option_context;
  input->option_signature = request_.option_signature;
  input->ignore_origin_no_transform = request_.ignore_origin_no_transform;
}

void DaemonIproRecorder::DoneAndSetHeaders(ResponseHeaders* response_headers,
                                           bool entire_response_received) {
  DaemonRecordOutcome outcome;
  outcome.done = true;

  // Every path below must reach the delete.  This object is self-owned in the
  // same way the classic recorder is, and a return that skipped it would leak
  // one buffered response body per request.
  do {
    if (abi_ == nullptr || cache_ == nullptr || response_headers == nullptr) {
      break;
    }
    // ---- the site -----------------------------------------------------
    // First, before any cache or notify call to the peer: an entry may be
    // written, and a notification sent, only under the site that admitted
    // the request.  (ConsiderResponseHeaders may already have asked the
    // peer's pure content-type classifier, which touches no state.)
    if (!IsSiteId(request_.site)) {
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kNoSiteId;
      if (stats_ != nullptr) {
        stats_->daemon_record_declined_no_site()->Add(1);
      }
      break;
    }
    // ---- a cross-origin CORS request ----------------------------------
    // The serve arm never answers one, and the server's answer to it is
    // made for that origin (daemon_record_reason::kCorsRequest).
    if (request_.has_origin && http_options_.ipro_cors_guard) {
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kCorsRequest;
      break;
    }
    // ---- HTML, decided at the headers -------------------------------
    // The same refusal the check after the gate makes, reached without a
    // body: nothing was buffered, so there is nothing to judge, store or
    // notify.  After the site and CORS checks, so those keep their order
    // and their counter for HTML as for everything else.
    if (html_at_headers_) {
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kHtmlClassicChain;
      outcome.notify_mask = 0;
      break;
    }
    if (failure_ || over_cap_ || !entire_response_received) {
      // A truncated response is not the origin's answer, and storing it as the
      // durable original would replace a good one with a partial one -- the
      // class has one slot per URL, so there is nowhere for a doubtful copy to
      // sit harmlessly.
      break;
    }
    // ---- status ----------------------------------------------------
    // The same two checks the classic recorder makes, in the same order and
    // for the same reasons.
    //
    // The second one is not redundant with the first, and on THIS substrate
    // it is the load-bearing one. A 301 is a cacheable resource status here,
    // so without it a redirect's body -- often empty, never the resource --
    // would be stored as the durable ORIGINAL for that URL, with no Location
    // anywhere in the entry, and the serving side would later hand it out as
    // if it were the resource.
    if (response_headers->IsErrorStatus() ||
        response_headers->status_code() != HttpStatus::kOK) {
      break;
    }

    // ---- a body that IS compressed is not the original either ---------
    // The backstop for headers that did not state the origin's own coding.
    // The seams state it where they can (ConsiderResponseHeaders and the
    // Apache snapshot that feeds it), but a header rule can add it later: on
    // Apache after the capture, on IIS after the last headers this recorder
    // sees.  The serve arm would later hand the compressed bytes out as plain
    // CSS or JS.
    if (names_compressed_file_ || BodyIsCompressed(body_, *response_headers)) {
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kContentEncoded;
      break;
    }

    // ---- judged without the in-place s-maxage -------------------------
    // The response is judged, and recorded, with the Cache-Control it had
    // before the in-place s-maxage (SaveCacheControl).
    if (cache_control_saved_) {
      response_headers->RemoveAll(HttpAttributes::kCacheControl);
      if (!saved_cache_control_.empty()) {
        response_headers->Add(HttpAttributes::kCacheControl,
                              saved_cache_control_);
      }
      response_headers->ComputeCaching();
    }

    // ---- the stricter of the origin's and the server's caching headers -
    // The final headers are judged as they stand, and then again with the
    // origin's caching fields in their place when the seam supplied them:
    // storing needs both to allow it, and the stored lifetime is the shorter
    // of the two (ApplyOriginCachingHeaders).  Vary and a cookie on the
    // request are judged as below.
    if (has_origin_caching_headers() &&
        (!response_headers->IsProxyCacheable(
             request_.request_properties,
             ResponseHeaders::kRespectVaryOnResources,
             ResponseHeaders::kNoValidator) ||
         !response_headers->MayShareForRequest(request_.request_properties))) {
      break;
    }
    ApplyOriginCachingHeaders(response_headers, cache_control_saved_
                                                    ? &saved_cache_control_
                                                    : nullptr);

    // ---- this module's own cacheability judgement --------------------
    // EXACTLY the call the classic recorder makes, and each argument matters:
    //
    //   request_properties  what the REQUEST carried. The default-constructed
    //       value assumes no authorization, which is the permissive answer on
    //       the one axis where being wrong means an authenticated user's
    //       response reaching another user's request -- through a cache
    //       shared across virtual hosts, at that.
    //   kRespectVaryOnResources  whatever RespectVary says.  The recorded
    //       response is the one the server produced for THIS client's
    //       request, with its own Accept, Origin, User-Agent and so on, and
    //       the peer keeps one original per URL.  An answer that varies on
    //       any of those belongs to this client only, so nothing that varies
    //       beyond Accept-Encoding is recorded -- the same rule the classic
    //       recorder applies.
    //   kNoValidator        this path revalidates nothing, so it must not
    //       claim it can.
    //
    // And, as the classic recorder does, a response to a request that carried
    // a cookie may be that visitor's own: it is handed over only when the
    // origin marks it shareable (ResponseHeaders::MayShareForRequest).  The
    // peer is not told about the cookie, so this gate is the only one.
    //
    // Nor is a response that sets a cookie handed over
    // (ResponseHeaders::SetsCookie).
    //
    // This is the FIRST of two gates. The peer's store-side predicate is the
    // second, and it is applied inside the record gate over the same
    // response. Strictest of both.
    if (response_headers->SetsCookie() || origin_sets_cookie() ||
        !response_headers->IsProxyCacheable(
            request_.request_properties,
            ResponseHeaders::kRespectVaryOnResources,
            ResponseHeaders::kNoValidator) ||
        !response_headers->MayShareForRequest(request_.request_properties)) {
      break;
    }

    DaemonRecordInput input;
    BuildInput(*response_headers, &input);

    // Judged by the clock now; stamped from the request's start, never from
    // later than now.
    const int64 now_ms = timer_ == nullptr ? 0 : timer_->NowMs();
    const int64 start_ms = request_.request_start_ms > 0
                               ? request_.request_start_ms
                               : constructed_ms_;
    const DaemonRecordDecision decision = EvaluateDaemonRecordGate(
        *abi_, input, now_ms / 1000, std::min(start_ms, now_ms) / 1000);
    outcome.gate_ran = true;
    // A recorded response is a daemon fall-through that came back from the
    // origin, and this is the first moment its content class is known for
    // sure -- the origin's own Content-Type, classified by the peer.  The
    // per-class fall-through counters move here rather than at the serve
    // seam, where a cold key leaves the class unread; a fall-through that
    // is never recorded (a HEAD request, an abort, a recorder that could
    // not be built, a response that breaks out above before the gate)
    // stays only in the total.
    RecordDaemonFallthroughClass(stats_, decision.params.content_type);
    outcome.verdict = decision.verdict;
    outcome.reason = decision.reason;
    outcome.notify_mask = decision.notify_mask;
    if (decision.verdict == DaemonRecordVerdict::kRefuse) {
      break;
    }
    if (input.has_origin_headers && !decision.blocking_header.empty()) {
      ReportBlockingHeader(decision.blocking_header);
    }
    if (decision.params.content_type == kPsContentHtml) {
      // The daemon serves no HTML on these ports, so nothing is stored or
      // sent to the worker for it.  Normally decided at the headers
      // (ConsiderResponseHeaders); this is the backstop for a seam whose
      // headers did not state the type until the end.
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kHtmlClassicChain;
      outcome.notify_mask = 0;
      break;
    }

    // ---- an admin purge made after the request started ---------------
    // The response may be what the purge meant to remove: it is not stored,
    // and the optimizer is not asked for it.  Behind a cache that sends
    // `Age`, this also keeps a response older than the purge from being
    // written on every request until that cache's copy is newer.
    const uint32 stamp_s = decision.params.cache_inserted_at;
    if (purge_fence_ != nullptr &&
        purge_fence_->Covers(request_.site, request_.scheme, request_.hostname,
                             request_.url, stamp_s)) {
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kPurged;
      outcome.notify_mask = 0;
      break;
    }

    DaemonRecordWriter writer(abi_, cache_);
    if (writer.Begin(input, decision) != kPsOk) {
      break;
    }
    if (writer.Append(body_.data(), body_.size()) != kPsOk) {
      writer.Abandon();
      break;
    }
    if (writer.Commit() != kPsOk) {
      break;
    }
    // Asked again: a purge noted while the entry was written did not see
    // it, so the entry is taken out again, and nobody is asked for it.
    if (purge_fence_ != nullptr &&
        purge_fence_->Covers(request_.site, request_.scheme, request_.hostname,
                             request_.url, stamp_s)) {
      abi_->CacheRemoveSite(cache_, request_.url.c_str(),
                            request_.hostname.c_str(), request_.scheme.c_str(),
                            request_.site.c_str());
      outcome.verdict = DaemonRecordVerdict::kRefuse;
      outcome.reason = daemon_record_reason::kPurged;
      outcome.notify_mask = 0;
      break;
    }
    outcome.stored = true;

    if (decision.verdict != DaemonRecordVerdict::kStoreAndNotify) {
      break;
    }
    // The original is durable at this point.  A notification that does not
    // arrive costs this response its optimization and nothing else, so it is
    // not an error path -- and it deliberately runs AFTER the commit, so the
    // optimizer is never told about an entry that is not there yet.
    outcome.notified =
        NotifyDaemon(*abi_, socket_path_, input, decision) == kPsOk;
  } while (false);

  if (outcome_ != nullptr) {
    *outcome_ = outcome;
  }
  delete this;
}

namespace {

// The body the two factories share, so they cannot drift: the handle is the
// only thing they obtain differently.  A recorder is built only against a
// handle this process holds and a bound library.
IproRecorder* MakeDaemonIproRecorderWithHandle(
    DaemonAdapter* adapter, const DaemonRecordRequest& request,
    const HttpOptions& http_options, Timer* timer, MessageHandler* handler,
    RewriteStats* stats, DaemonPurgeCheck* fence, void* cache) {
  // Both callers have already checked `adapter` and its health.
  // The response to a request that said no-store is not stored.
  if (cache == nullptr || adapter->abi() == nullptr ||
      request.request_properties.has_no_store) {
    return nullptr;
  }
  DaemonIproRecorder* recorder =
      new DaemonIproRecorder(adapter->abi(), cache, adapter->socket_path(),
                             request, http_options, timer, handler, stats);
  recorder->set_purge_fence(fence);
  return recorder;
}

}  // namespace

IproRecorder* MakeDaemonIproRecorderIfReady(
    DaemonAdapter* adapter, const DaemonRecordRequest& request,
    const HttpOptions& http_options, Timer* timer, MessageHandler* handler,
    RewriteStats* stats, DaemonPurgeCheck* fence) {
  if (adapter == nullptr || adapter->health() != DaemonHealth::kReady) {
    return nullptr;
  }
  // Asked for BEFORE the recorder exists, not after: a recorder built against
  // a volume this process cannot open would buffer a whole response body and
  // then throw it away, once per request.
  return MakeDaemonIproRecorderWithHandle(adapter, request, http_options, timer,
                                          handler, stats, fence,
                                          adapter->RecordCacheForRequest());
}

IproRecorder* MakeDaemonIproRecorderIfOpen(
    DaemonAdapter* adapter, const DaemonRecordRequest& request,
    const HttpOptions& http_options, Timer* timer, MessageHandler* handler,
    RewriteStats* stats, DaemonPurgeCheck* fence) {
  if (adapter == nullptr || adapter->health() != DaemonHealth::kReady) {
    return nullptr;
  }
  // The same question, answered without the open: nullptr whenever this
  // process has no handle yet, and nothing is waited on or logged for it.
  return MakeDaemonIproRecorderWithHandle(adapter, request, http_options, timer,
                                          handler, stats, fence,
                                          adapter->RecordCacheIfOpen());
}

}  // namespace net_instaweb

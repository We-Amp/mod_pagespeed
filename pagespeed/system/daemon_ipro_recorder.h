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

#ifndef PAGESPEED_SYSTEM_DAEMON_IPRO_RECORDER_H_
#define PAGESPEED_SYSTEM_DAEMON_IPRO_RECORDER_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "pagespeed/kernel/base/atomic_int32.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/system/daemon_purge_check.h"
#include "pagespeed/system/daemon_record_arm.h"
#include "pagespeed/system/ipro_recorder.h"

namespace net_instaweb {

class DaemonAbi;
class MessageHandler;
class ResponseHeaders;
class RewriteStats;
class Timer;

// What a serving seam must gather about the REQUEST before the response
// starts, because none of it survives to the end of the response.
//
// The recorder outlives the request handler: it is driven by output filters
// that run after the handler has returned.  Everything here is therefore
// COPIED at construction rather than referenced, and the options context in
// particular is rendered up front -- the resolved options it is rendered from
// may be owned by a rewrite driver that is gone by then.
struct DaemonRecordRequest {
  GoogleString url;  // Path and query; see UrlIsKeySafe.
  GoogleString hostname;
  GoogleString scheme;
  // The site of the server block, virtual host or IIS site that admitted the
  // request: SiteIdFromServerFragment of its SERVER-scope fragment, never of
  // a fragment from per-directory or per-request options.  A request without
  // a site id is recorded nowhere (daemon_record_reason::kNoSiteId).
  GoogleString site;

  GoogleString accept;
  GoogleString user_agent;
  GoogleString save_data;
  GoogleString accept_encoding;
  GoogleString sec_ch_dpr;

  // The canonical options context for this request and its signature, or both
  // empty when it could not be rendered.  Both or neither.
  GoogleString option_context;
  GoogleString option_signature;

  // What the REQUEST carried on the axes that decide whether a response may
  // be kept in a cache shared with other requests: cookies, and above all
  // authorization.  Not derivable from the response, and not defaultable --
  // the default-constructed value says "no authorization", which is the
  // permissive answer on the one axis where being wrong means putting an
  // authenticated user's response where another user's request can reach it.
  RequestHeaders::Properties request_properties;

  // Whether the request carried `Origin` (a cross-origin CORS request).  Such
  // a response is not recorded while InPlaceCorsGuard is on; see
  // daemon_record_reason::kCorsRequest.
  bool has_origin = false;

  // DaemonRecordInput::ignore_origin_no_transform, from the options of the
  // request's directory or location.
  bool ignore_origin_no_transform = false;

  // When the request started, in milliseconds on the server's clock: the
  // time the stored original's age counts from.  0 when the seam could not
  // say, in which case the recorder's own construction time is used.
  int64 request_start_ms = 0;
};

// What one recorder did, copied out before it deletes itself.
//
// A recorder is self-owned and DoneAndSetHeaders destroys it, so an accessor
// on the object is unreadable exactly when the answer exists. A sink the
// caller owns is the only shape that works. Test-only: nothing shipped reads
// this.
struct DaemonRecordOutcome {
  // False until DoneAndSetHeaders has run.
  bool done = false;
  // True once the gate was actually consulted -- distinguishes "the gate said
  // no" from "the response never reached the gate", which the checks before
  // it (status, cacheability, truncation) produce and which would otherwise
  // be indistinguishable from a refusal.
  bool gate_ran = false;
  DaemonRecordVerdict verdict = DaemonRecordVerdict::kRefuse;
  const char* reason = nullptr;
  uint32_t notify_mask = 0;
  bool stored = false;
  bool notified = false;
};

// Records an origin response into the optimizer daemon's shared cache as the
// durable ORIGINAL, and asks the daemon to optimize it.
//
// THE BODY IS ACCUMULATED, not streamed straight through, for a reason that
// is the server's and not this class's: the final response headers are not
// known until after the body has passed, and the write cannot be opened
// without them -- the Cache-Control state and the validators that decide how
// long the entry lives are stamped when the write begins.
//
// The content cap is applied WHILE accumulating, not to a finished buffer.
// The point of a cap is not to discover after holding 16 MB that it was 16 MB.
// For the same reason an HTML response, which is never recorded, is decided
// from its headers and its body is not accumulated at all.
class DaemonIproRecorder : public IproRecorder {
 public:
  // `abi`, `cache`, `timer` and `handler` are borrowed and must outlive this
  // object.  `cache` may be null, which is the "nothing is recorded" state and
  // is not an error here: the health verdict is what decides whether a
  // recorder is built at all.
  //
  // Self-owned in the same way the classic recorder is: DoneAndSetHeaders
  // deletes it.
  //
  // `stats` is borrowed too and may be null (a seam without shared
  // statistics): when set, a recorded response moves the per-class split of
  // the daemon fall-through counter.
  DaemonIproRecorder(const DaemonAbi* abi, void* cache, StringPiece socket_path,
                     const DaemonRecordRequest& request,
                     const HttpOptions& http_options, Timer* timer,
                     MessageHandler* handler, RewriteStats* stats = nullptr);
  ~DaemonIproRecorder() override;

  // Number of daemon recorders this process has ever CONSTRUCTED.  The
  // counterpart of the classic recorder's, and for the same reason: it is the
  // only way to assert that a seam did not build one, as opposed to building
  // one and not using it.  Monotonic; never reset.
  static int64 num_constructed();

  bool Write(const StringPiece& contents, MessageHandler* handler) override;
  bool Flush(MessageHandler* handler) override { return true; }

  void ConsiderResponseHeaders(HeadersKind headers_kind,
                               ResponseHeaders* response_headers) override;
  // Part of the IproRecorder contract. On Apache's daemon substrate the only
  // caller is the fix-headers filter, which is deliberately not attached
  // there, so this does not run in production on that seam today; other seams
  // that do rewrite caching headers need it.
  void SaveCacheControl(const char* cache_control) override;

  void SetOriginHeaders(std::unique_ptr<ResponseHeaders> origin) override;

  void Fail() override { failure_ = true; }
  bool failed() const override { return failure_; }
  // False for HTML decided at the headers, a body past the cap and a failed
  // recording: the three states in which Write keeps nothing.
  bool wants_body() const override {
    return !(failure_ || over_cap_ || html_at_headers_ ||
             names_compressed_file_);
  }

  MessageHandler* handler() override { return handler_; }
  const HttpOptions& http_options() const override { return http_options_; }

  void DoneAndSetHeaders(ResponseHeaders* response_headers,
                         bool entire_response_received) override;

  const GoogleString& url() const override { return request_.url; }

  // Where to copy the outcome just before this object destroys itself.
  // Borrowed; must outlive the response.  Test seam only.
  //
  // A sink rather than accessors, because DoneAndSetHeaders destroys this
  // object -- so an accessor on it is unreadable at exactly the moment the
  // answer exists.
  void set_outcome_sink_for_testing(DaemonRecordOutcome* sink) {
    outcome_ = sink;
  }

  // What tells this recorder that an admin purge covers the response: one
  // made after the request started.  Asked before the write, and again after
  // it, because the purge may land while the entry is being written: a
  // covered response is not stored, or its entry is removed again, and the
  // optimizer is not asked for it (daemon_record_reason::kPurged).
  // Borrowed; must outlive the response.  Unset, nothing is checked.
  void set_purge_fence(DaemonPurgeCheck* fence) { purge_fence_ = fence; }

  // Forgets which header names were reported (kMaxReportedHeaders).
  static void ClearReportedHeadersForTesting();

  // How many header names one process reports as the reason that a file is not
  // served in place.
  static constexpr int kMaxReportedHeaders = 8;

  // Bytes of response body currently held.  Test seam only.
  size_t buffered_bytes_for_testing() const { return body_.size(); }

 private:
  // Builds the gate's input from the final response headers.  `input` borrows
  // from this object and from `response_headers`, so it must not outlive
  // either.
  void BuildInput(const ResponseHeaders& response_headers,
                  DaemonRecordInput* input);

  // Tells the operator, once per header name, which response header keeps this
  // file on the ordinary path.
  void ReportBlockingHeader(StringPiece name) const;

  const DaemonAbi* abi_;
  void* cache_;
  const GoogleString socket_path_;
  const DaemonRecordRequest request_;
  const HttpOptions http_options_;
  Timer* timer_;
  MessageHandler* handler_;
  RewriteStats* stats_ = nullptr;

  GoogleString body_;
  // The encoding the bytes in `body_` are in, as the PRELIMINARY headers
  // stated it.  True means those headers were seen and carried no
  // Content-Encoding (or identity), so what was captured is the origin's own
  // uncompressed form; a Content-Encoding that appears on the FINAL headers
  // after that was added by a compressor later in the server's chain
  // (mod_deflate, mod_brotli, nginx's gzip filter) and describes the bytes
  // the client receives, not the ones recorded.  DoneAndSetHeaders checks
  // the same claim against the body itself: compressed bytes are refused
  // (BodyIsCompressed), as the classic recorder does.
  bool captured_identity_ = false;
  // The request names a compressed file (UrlNamesCompressedFile).
  const bool names_compressed_file_;
  // The response's Vary lines, joined.  A MEMBER, not a local: the gate's
  // input borrows it as a StringPiece and reads it after the call that fills
  // it returns, so a temporary here is a read of freed storage as soon as the
  // joined value is longer than a small string.  Two `Vary: Accept-Encoding`
  // lines -- an ordinary result of two modules each adding one -- are already
  // long enough.
  GoogleString vary_storage_;
  // The finalized Content-Encoding lines, joined, for the same reason.
  GoogleString content_encoding_storage_;
  // What SetOriginHeaders received; borrowed by the gate's input.
  std::unique_ptr<ResponseHeaders> origin_headers_;
  bool failure_ = false;
  // Set when headers offered to ConsiderResponseHeaders classify as HTML.
  // From then on no body is buffered and the record is refused as
  // html-classic-chain.  Distinct from `failure_`: the seams read failed()
  // to cut a recording short, and an HTML response is an ordinary outcome.
  bool html_at_headers_ = false;
  // Set when the body ran past the durable-originals cap.  Distinct from
  // `failure_` so the outcome can be reported as the ordinary thing it is
  // rather than as a malfunction.
  bool over_cap_ = false;

  // Whether SaveCacheControl was called, and with what.  Both are needed:
  // "the serving path did not rewrite Cache-Control" and "the origin sent an
  // empty Cache-Control" are different responses.
  bool cache_control_saved_ = false;
  GoogleString saved_cache_control_;

  DaemonRecordOutcome* outcome_ = nullptr;
  DaemonPurgeCheck* purge_fence_ = nullptr;

  // The clock when this recorder was built, in ms; what the stored entry is
  // stamped from when the request did not carry its start.
  const int64 constructed_ms_;

  static AtomicInt32 num_constructed_;
};

class DaemonAdapter;

// The ONE place in this tree from which a serving seam may construct a
// daemon-side recorder -- the counterpart of the classic recorder's gate, and
// held to the same rule: nullptr is returned WITHOUT constructing a recorder
// first and discarding it, so num_constructed() pins non-instantiation rather
// than non-use.
//
// Returns nullptr unless the adapter's health says the daemon owns the
// in-place cache for this server AND this process has a usable handle on its
// volume.  The caller owns the returned recorder in the same way it owns the
// classic one: DoneAndSetHeaders deletes it.
//
// WHICH FACTORY FOR WHICH PORT.  MakeDaemonIproRecorderIfReady obtains the
// handle through RecordCacheForRequest(), which returns the published handle
// without taking the lock and, when no handle is open, performs the open
// only if it wins a try-lock; a caller that loses it records nothing this
// time instead of waiting.  That is right for a port whose request thread
// may do the open itself (Apache and IIS).  MakeDaemonIproRecorderIfOpen
// obtains it through
// RecordCacheIfOpen(), which never opens and never waits, and reports
// nullptr whenever this process has no open handle: the only choice for a
// caller that must not block, like nginx's event-loop thread.  The open
// itself stays with RecordCache(); such a port primes it from a worker
// thread and reads the handle here.
//
// Either way the recorder BORROWS the handle until DoneAndSetHeaders: a port
// that closes the adapter's handle (CloseRecordCache) must have completed or
// destroyed every recorder first.
//
// `fence`, when not null, is handed to the recorder (set_purge_fence).
IproRecorder* MakeDaemonIproRecorderIfReady(
    DaemonAdapter* adapter, const DaemonRecordRequest& request,
    const HttpOptions& http_options, Timer* timer, MessageHandler* handler,
    RewriteStats* stats = nullptr, DaemonPurgeCheck* fence = nullptr);

IproRecorder* MakeDaemonIproRecorderIfOpen(
    DaemonAdapter* adapter, const DaemonRecordRequest& request,
    const HttpOptions& http_options, Timer* timer, MessageHandler* handler,
    RewriteStats* stats = nullptr, DaemonPurgeCheck* fence = nullptr);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_IPRO_RECORDER_H_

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

#ifndef NGX_PAGESPEED_H_
#define NGX_PAGESPEED_H_

// We might be compiled with syslog.h, which #defines LOG_INFO and LOG_WARNING
// as ints.  But logging.h assumes they're usable as names, within their
// namespace, so we need to #undef them before including logging.h
#ifdef LOG_INFO
#undef LOG_INFO
#endif
#ifdef LOG_WARNING
#undef LOG_WARNING
#endif

extern "C" {
#include <ngx_http.h>
}

#include "base/logging.h"
#include "ngx_cache_control_merge.h"
#include "ngx_caching_header_policy.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

class GzipInflater;
class NgxBaseFetch;
class NgxServerContext;
class ProxyFetch;
class RewriteDriver;
class RequestHeaders;
class ResponseHeaders;
class IproRecorder;
class MappedSharedString;
class Variable;

// Per-drain zero-copy barrier state.  When a
// .pagespeed. resource cache hit is served zero-copy (aliased mmap bytes
// handed into r->out by reference), this pool-scoped struct carries the
// lease pin + the aliased buf so ps_base_fetch_filter can revalidate the
// borrow (intent-checked) and de-alias BEFORE each drain.  Pool-scoped
// (NOT NgxBaseFetch-scoped): a client-paced drain can outlive the base
// fetch, so a pool cleanup owns the pin's lifetime.  buf is the same
// ngx_buf_t linked into r->out, mutated in place on de-alias.
struct PsZeroCopyAlias {
  ngx_buf_t* buf;             // the aliased b->memory=1 buf in r->out
  MappedSharedString* pin;    // heap; released by a request-pool cleanup
  Variable* copied_out_stat;  // nullable
  Variable* renew_fail_stat;  // nullable
  bool done;                  // de-aliased / finalized: barrier is a no-op
};

// Bounded-copy ring for h2/h3 cached serves.  The protocol force-copy
// (see must_copy in NgxBaseFetch::CopyBufferToNginx) stays, but instead of
// one whole-body copy the body is copied out of the pinned mmap region in
// kRingSlotBytes windows through kRingSlotCount recycled slots, bounding
// per-stream worker residency to O(ring) instead of O(body).  2 x 32 KB ~=
// the default h2 stream flow-control window (65535), so a well-paced stream
// always has a full window of bytes in flight between top-filter re-entries
// and never starves.
const size_t kRingSlotBytes = size_t{32} * 1024;
const size_t kRingSlotCount = 2;
// Bodies at or under this keep the single whole-body copy: the per-window
// renew + refill bookkeeping isn't worth four windows or fewer.
const size_t kRingMinBodyBytes = 4 * kRingSlotBytes;

// Bounded-copy ring state, registered as rctx->bounded_ring.  Pool-scoped
// like PsZeroCopyAlias (NOT NgxBaseFetch-scoped, and deliberately a separate
// struct): the drain is client-paced and outlives the base fetch, and the
// request-pool cleanup owning 'pin' is what guarantees a client abort
// mid-stream releases the read lease.
struct PsBoundedCopyRing {
  MappedSharedString* pin;  // heap; released by a request-pool cleanup;
                            // nullptr once every byte left the region
  const char* src;          // borrowed region base (valid while pin is held)
  size_t size;              // borrowed region size in bytes
  size_t cursor;            // bytes copied out of src so far
  ngx_buf_t* slot[kRingSlotCount];  // recycled window bufs (fixed backing)
  size_t next_refill;  // oldest in-flight slot; slots drain in order
  bool done;           // final bytes emitted (or degraded): refill no-op
  // The refill clock.  nginx never re-enters the body-filter chain on its
  // own once downstream has fully consumed the emitted windows: the writer
  // only wakes for flow-control-exhausted resume (r->out backlog), so a
  // fast client whose h2 window covers the in-flight windows would stall
  // until send_timeout without this timer.  1 ms while refills make
  // progress; 25 ms when the in-flight windows have not drained yet (slow
  // clients ride the exhausted-resume writer path, the timer is only their
  // backstop).  Deleted by the pool cleanup on abort.
  ngx_event_t refill_ev;
  Variable* refills_stat;     // nullable
  Variable* copied_out_stat;  // nullable
  Variable* renew_fail_stat;  // nullable
  Variable* stall_stat;       // nullable
  // Stall tracking.  progress_mark is the number of body bytes the
  // downstream has accepted (emitted minus still-in-flight) at the last
  // refill tick that observed progress; stall_since is when that tick ran.
  // A client that stops reading leaves the mark unchanged, and the stream
  // is closed once that lasts send_timeout (see ps_bounded_ring_stalled).
  size_t progress_mark;
  ngx_msec_t stall_since;
  bool progress_seen;
};

// Allocate chain links and buffers from the supplied pool, and copy over the
// data from the string piece.  If the string piece is empty, return
// NGX_DECLINED immediately unless send_last_buf.
ngx_int_t string_piece_to_buffer_chain(ngx_pool_t* pool, StringPiece sp,
                                       ngx_chain_t** link_ptr,
                                       bool send_last_buf, bool send_flush);

StringPiece str_to_string_piece(ngx_str_t s);

// s1: ngx_str_t, s2: string literal
// true if they're equal, false otherwise
#define STR_EQ_LITERAL(s1, s2)     \
  ((s1).len == (sizeof(s2) - 1) && \
   ngx_strncmp((s1).data, (s2), (sizeof(s2) - 1)) == 0)

// s1: ngx_str_t, s2: string literal
// true if they're equal ignoring case, false otherwise
#define STR_CASE_EQ_LITERAL(s1, s2)                                    \
  ((s1).len == (sizeof(s2) - 1) &&                                     \
   ngx_strncasecmp((s1).data,                                          \
                   (reinterpret_cast<u_char*>(const_cast<char*>(s2))), \
                   (sizeof(s2) - 1)) == 0)

// Allocate memory out of the pool for the string piece, and copy the contents
// over.  Returns NULL if we can't get memory.
char* string_piece_to_pool_string(ngx_pool_t* pool, StringPiece sp);

class DaemonHtmlRecording;
struct PsDaemonHtmlRequest;

struct ps_request_ctx_t {
  NgxBaseFetch* base_fetch;

  ngx_http_request_t* r;

  bool html_rewrite;
  bool in_place;

  PreserveCachingHeaders preserve_caching_headers;

  // for html rewrite
  ProxyFetch* proxy_fetch;
  GzipInflater* inflater_;

  // for in place resource
  RewriteDriver* driver;
  IproRecorder* recorder;
  ResponseHeaders* ipro_response_headers;

  // Daemon record arm state.  daemon_record_pending is set by the content
  // handler when the request is one the daemon substrate records, and cleared
  // by the in-place header filter, which builds the recorder there.
  // daemon_recorder marks ctx->recorder as daemon-side: its completion is
  // handed to the low-priority pool rather than run inline, and the s-maxage
  // rewrite stays off.  record_body_bytes accumulates the streamed body size
  // of either record arm for the completion queue's byte cap.
  // DaemonHtmlCache: the HTML cache engine's recording of this HTML response,
  // or nullptr when the option is off.  Finished at the end of the body, or
  // at the latest when this context is released (a response with no body
  // filter pass).
  DaemonHtmlRecording* daemon_html_recording = nullptr;
  // DaemonHtmlCache: the rest of this request's HTML cache state (the
  // origin's lines taken at the first header filter, the port the
  // recording stores through, the Markdown answer being sent).  Owned;
  // released after the recording, which borrows its port.
  PsDaemonHtmlRequest* daemon_html = nullptr;

  bool daemon_record_pending;
  bool daemon_recorder;
  int64_t record_body_bytes;

  // The caching headers as the origin sent them, for the recorder: taken by
  // the origin-caching header filter, which runs ahead of every other header
  // filter, and handed to the recorder by the in-place header filter.
  // Owned; nullptr when not taken.
  ResponseHeaders* origin_caching_headers = nullptr;
  // Every header of the origin, taken at the same point for a response that
  // may be recorded for the optimizer worker.
  ResponseHeaders* origin_headers = nullptr;

  // We need to remember the URL here as well since we may modify what NGX
  // gets by stripping our special query params and honoring X-Forwarded-Proto.
  GoogleString url_string;

  // The URI nginx served the request under when in-place optimization was
  // decided on (r->uri).  A response is recorded only while nginx still
  // serves that URI: try_files can move a request to another file without an
  // internal redirect, and that file's response is not the client URL's.
  GoogleString in_place_uri;
  // And its query (r->args), compared the same way.
  GoogleString in_place_args;
  // Whether url_string's query is that query (InPlaceQueryAgrees); a
  // response is recorded only when it is.
  bool in_place_record_key_agrees = false;

  // We need to remember if the upstream had headers_out->location set, because
  // we should mirror that when we write it back. nginx may absolutify
  // Location: headers that start with '/' without regarding X-Forwarded-Proto.
  bool location_field_set;
  // The private and no-store directives on the Cache-Control lines of an
  // HTML response as the module received it, kept on the rewritten page.
  NgxCacheControlLimits html_cache_control_limits;
  // The module's own Vary lists the Accept-Encoding token (alone or among
  // others): the etag filter withdraws the compressor's own Vary stamp so the
  // token is stated once.
  bool psol_vary_accept_only;
  bool follow_flushes;

  // Per-drain zero-copy barrier (nullptr unless this request is
  // serving a .pagespeed. cache hit zero-copy).  Set by NgxBaseFetch at
  // emit; consulted by ps_base_fetch_filter before every drain.
  PsZeroCopyAlias* zerocopy_alias;

  // Bounded-copy ring (nullptr unless this request is an h2/h3 cached
  // serve running the ring).  Set by NgxBaseFetch at emit; refilled by
  // ps_base_fetch_filter on every invocation while incomplete.  Mutually
  // exclusive with zerocopy_alias.
  PsBoundedCopyRing* bounded_ring;
};

ps_request_ctx_t* ps_get_request_context(ngx_http_request_t* r);

void copy_request_headers_from_ngx(const ngx_http_request_t* r,
                                   RequestHeaders* headers);

void copy_response_headers_from_ngx(const ngx_http_request_t* r,
                                    ResponseHeaders* headers);

ngx_int_t copy_response_headers_to_ngx(
    ngx_http_request_t* r, const ResponseHeaders& pagespeed_headers,
    PreserveCachingHeaders preserve_caching_headers);

StringPiece ps_determine_host(ngx_http_request_t* r);

// Returns the NgxServerContext for this request, or nullptr if pagespeed is not
// active for it. Thin accessor so other translation units (e.g. the Web-Bot-Auth
// glue) can reach the server context without seeing the ps_srv_conf_t internals.
NgxServerContext* ps_get_server_context(ngx_http_request_t* r);

namespace ps_base_fetch {

ngx_int_t ps_base_fetch_handler(ngx_http_request_t* r);

// Bounded-copy ring: copies the next window out of the pinned region
// into the oldest drained slot (or, under wrap pressure, the whole remaining
// tail into a one-shot pool buffer) and returns exactly one chain link in
// *out.  Marks ring->done and releases the pin once the emitted link carries
// the final body bytes.  Returns NGX_ERROR when the borrow verified torn
// after the copy (the stream must be reset) or on allocation failure.
ngx_int_t ps_bounded_ring_emit_next(ngx_http_request_t* r,
                                    PsBoundedCopyRing* ring, ngx_chain_t** out);

// Refill-clock timer handler (PsBoundedCopyRing::refill_ev).
void ps_bounded_ring_refill_event(ngx_event_t* ev);

// True once the ring has made no progress for send_timeout (and
// send_timeout is enabled).  Updates the ring's progress bookkeeping.
bool ps_bounded_ring_stalled(ngx_http_request_t* r, PsBoundedCopyRing* ring);

}  // namespace ps_base_fetch

}  // namespace net_instaweb

#endif  // NGX_PAGESPEED_H_

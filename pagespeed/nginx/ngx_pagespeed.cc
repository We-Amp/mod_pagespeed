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

/*
 * Usage:
 *   server {
 *     pagespeed    on|off;
 *   }
 */

#include "ngx_pagespeed.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <set>
#include <vector>

#include "absl/strings/str_format.h"
#include "log_message_handler.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/cache_url_async_fetcher.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/public/version.h"
#include "net/instaweb/rewriter/public/experiment_matcher.h"
#include "net/instaweb/rewriter/public/experiment_util.h"
#include "net/instaweb/rewriter/public/option_context.h"
#include "net/instaweb/rewriter/public/process_context.h"
#include "net/instaweb/rewriter/public/resource_fetch.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/rewrite_query.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "net/instaweb/rewriter/public/static_asset_manager.h"
#include "net/instaweb/util/public/fallback_property_page.h"
#include "ngx_admin_path_match.h"
#include "ngx_base_fetch.h"
#include "ngx_cache_control_merge.h"
#include "ngx_caching_headers.h"
#include "ngx_daemon_html.h"
#include "ngx_daemon_record_completion.h"
#include "ngx_daemon_serve_emit.h"
#include "ngx_daemon_serve_notify.h"
#include "ngx_etag_match.h"
#include "ngx_gzip_setter.h"
#include "ngx_gzip_type_match.h"
#include "ngx_list_filter.h"
#include "ngx_list_iterator.h"
#include "ngx_message_handler.h"
#include "ngx_request_body.h"
#include "ngx_rewrite_driver_factory.h"
#include "ngx_rewrite_options.h"
#include "ngx_self_fetch_label.h"
#include "ngx_server_context.h"
#include "ngx_static_asset_path.h"
#include "ngx_webbotauth_handler.h"
#include "ngx_worker_hold.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/scoped_signal_block.h"
#include "pagespeed/kernel/base/stack_buffer.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/time_util.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/query_params.h"
#include "pagespeed/kernel/thread/pthread_shared_mem.h"
#include "pagespeed/kernel/util/gzip_inflater.h"
#include "pagespeed/kernel/util/statistics_logger.h"
#include "pagespeed/kernel/webbotauth/key_directory_list.h"
#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/admin_local_request.h"
#include "pagespeed/system/admin_site.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "pagespeed/system/daemon_html_path_rules.h"
#include "pagespeed/system/daemon_ipro_recorder.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "pagespeed/system/file_owner.h"
#include "pagespeed/system/in_place_resource_recorder.h"  // the gate returns it
#include "pagespeed/system/inplace_url_agreement.h"
#include "pagespeed/system/ipro_record_gate.h"
#include "pagespeed/system/ipro_recorder.h"
#include "pagespeed/system/key_directory_fetch.h"
#include "pagespeed/system/key_directory_warmers.h"
#include "pagespeed/system/loopback_route_fetcher.h"
#include "pagespeed/system/module_entity_tags.h"
#include "pagespeed/system/operator_policy.h"
#include "pagespeed/system/optimization_thread_policy.h"
#include "pagespeed/system/serve_host_names.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/system_caches.h"
#include "pagespeed/system/system_request_context.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "pagespeed/system/system_server_context.h"
#include "pagespeed/system/system_thread_system.h"

extern ngx_module_t ngx_pagespeed;
extern ngx_module_t ngx_pagespeed_etag_filter;

// Unused flag, see
// http://lxr.evanmiller.org/http/source/http/ngx_http_request.h#L130
#define NGX_HTTP_PAGESPEED_BUFFERED 0x08
#define ADMIN_MAX_POST_SIZE 8192

// PAGESPEED_SUPPORT_POSIX_SHARED_MEM is defined per platform via -D in
// pagespeed.bazelrc (1 on Linux/macOS, 0 on Windows);
// SystemRewriteDriverFactory reads it there.
#define NGINX_1_13_4 1013004
#define NGINX_1_13_10 1013010

net_instaweb::NgxRewriteDriverFactory* active_driver_factory = nullptr;

namespace net_instaweb {

// The process context takes care of proactively initialising
// a few libraries for us, some of which are not thread-safe
// when they are initialized lazily.
ProcessContext* process_context = new ProcessContext();
bool process_context_cleanup_hooked = false;

// This worker's pool and sequence for daemon record completions: the one
// call a recorder finishes with -- DoneAndSetHeaders -- blocks on the
// daemon's volume, so it is carried here and run off the event thread.
// The pool is this port's OWN, one worker, created in ps_init_child_process
// only for a serving process with at least one server whose startup verdict
// lets it record -- now, or through a recovery recheck while the worker
// serves: a commit stalled in the daemon must never starve an image
// rewrite on the factory's pools, and the master and nginx's cache manager
// and loader -- which serve nothing -- get no pool at all.  ps_exit_child_process
// shuts it down and deletes it after the factory's ShutDown() and before
// the volume-close loop; the sequence is deleted with the pool, so there is
// deliberately no FreeSequence anywhere.  nullptr where no pool exists,
// which the record path reads as "no queue": such a recording is finished
// inline as incomplete.
QueuedWorkerPool* g_daemon_record_pool = nullptr;
QueuedWorkerPool::Sequence* g_daemon_record_sequence = nullptr;

// This worker's pool and sequence for the classic in-place recorder's final
// call: DoneAndSetHeaders ends in the HTTP cache write, which may compress
// the body and wait on the cache's cross-process locks, so it is carried
// here and run off the event thread.  Separate from the daemon pool so a
// daemon commit stalled on a wedged peer never holds up classic writes.
// Created in ps_init_child_process for a serving process with at least one
// server that has no optimizer configured; the thread starts lazily on the
// first Add.  ps_exit_child_process shuts it down after
// NgxBaseFetch::Terminate() and before the factory's ShutDown(), so the
// at most one active write finishes against live caches while everything
// still queued is cancelled and stores nothing.  The sequence is deleted
// with the pool.  nullptr where no pool exists, which the record path reads
// as "no queue": the recording is counted as dropped.
QueuedWorkerPool* g_classic_record_pool = nullptr;
QueuedWorkerPool::Sequence* g_classic_record_sequence = nullptr;

// DaemonHtmlCache serve-variants: the runners that carry the HTML cache
// engine's blocking work -- a store's commit and a refusal's removal
// (bounded by the record arm's queue caps), and a purge's removal, an epoch
// write and the ticks (never turned away) -- onto the daemon record
// sequence above, so nothing the engine does blocks the event thread (see
// ngx_daemon_html.h).  Created in ps_init_child_process for a serving
// process; the process's byte budget for bodies being recorded lives with
// them.  ps_exit_child_process shuts the pool down (joining it) before the
// engines are destroyed and the volume handles close.
NgxDaemonHtmlRunner* g_daemon_html_store_runner = nullptr;
NgxDaemonHtmlRunner* g_daemon_html_admin_runner = nullptr;
DaemonHtmlByteBudget* g_daemon_html_budget = nullptr;

// The HTML cache's serve reads (ngx_daemon_html.h): a one-worker pool of
// their own, so a serve never waits behind a store's commit, created with the
// record pool in a serving process that can use a volume.
// ps_exit_child_process shuts it down first, before the event channel closes
// and before the engines are destroyed; from then on a read that finished
// resumes nothing (g_event_loop_ended).
QueuedWorkerPool* g_daemon_html_serve_pool = nullptr;
NgxDaemonHtmlServeReader* g_daemon_html_serve_reader = nullptr;

// Set as the first thing in ps_exit_child_process, which nginx calls once the
// worker process's event loop is over: from then on nothing can be sent to a
// client.  Not ngx_exiting, which nginx sets when a graceful stop (a reload)
// begins: the loop then goes on until the open requests are answered, and so
// does the module.
bool g_event_loop_ended = false;

// The requests that wait for the module, and the timer that keeps a stopping
// worker process for them (see NgxWorkerHold).
// Every nginx version lets a stopping worker process go only when no ordinary
// (not cancelable) timer is left, so this one needs no version guard.
NgxWorkerHold g_worker_hold;
ngx_event_t g_worker_hold_timer;
const ngx_msec_t kWorkerHoldTickMs = 1000;

// worker_shutdown_timeout in milliseconds, 0 when it is not set.
int64_t ps_worker_shutdown_timeout() {
#if defined(nginx_version) && nginx_version >= 1011011
  const ngx_core_conf_t* ccf = reinterpret_cast<const ngx_core_conf_t*>(
      ngx_get_conf(ngx_cycle->conf_ctx, ngx_core_module));
  if (ccf != nullptr) {
    return static_cast<int64_t>(ccf->shutdown_timeout);
  }
#endif
  return 0;
}

void ps_worker_hold_tick(ngx_event_t* ev) {
  switch (g_worker_hold.OnTimer(ngx_exiting != 0,
                                static_cast<int64_t>(ngx_current_msec),
                                ps_worker_shutdown_timeout())) {
    case NgxWorkerHold::Tick::kIdle:
      break;
    case NgxWorkerHold::Tick::kContinue:
      ngx_add_timer(ev, kWorkerHoldTickMs);
      break;
    case NgxWorkerHold::Tick::kGiveUp:
      ngx_log_error(NGX_LOG_NOTICE, ngx_cycle->log, 0,
                    "pagespeed: this worker process is stopping and no longer "
                    "waits for %d requests in the module",
                    g_worker_hold.waiting());
      break;
  }
}

void ps_worker_hold_acquire() {
  if (g_worker_hold.Acquire() && !g_event_loop_ended) {
    // nginx's debug log reads a connection's descriptor from a timer's data.
    static ngx_connection_t no_connection;
    no_connection.fd = static_cast<ngx_socket_t>(-1);
    g_worker_hold_timer.handler = ps_worker_hold_tick;
    g_worker_hold_timer.data = &no_connection;
    g_worker_hold_timer.log = ngx_cycle->log;
    ngx_add_timer(&g_worker_hold_timer, kWorkerHoldTickMs);
  }
}

void ps_worker_hold_release() {
  if (g_worker_hold.Release() && g_worker_hold_timer.timer_set) {
    ngx_del_timer(&g_worker_hold_timer);
  }
}

StringPiece str_to_string_piece(ngx_str_t s) {
  return StringPiece(reinterpret_cast<char*>(s.data), s.len);
}

// Nginx uses memory pools, like Apache, allocating strings a request needs from
// the pool and then throwing it all away when the request finishes.  Use this
// when you need to pass a short string to nginx and want it to take ownership
// of the string.
char* string_piece_to_pool_string(ngx_pool_t* pool, StringPiece sp) {
  // Need space for the final null.
  ngx_uint_t buffer_size = sp.size() + 1;
  char* s = static_cast<char*>(ngx_palloc(pool, buffer_size));
  if (s == nullptr) {
    LOG(ERROR) << "string_piece_to_pool_string: ngx_palloc() returned NULL";
    DCHECK(false);
    return nullptr;
  }
  sp.copy(s, buffer_size /* max to copy */);
  s[buffer_size - 1] = '\0';  // Null terminate it.
  return s;
}

// When passing the body of http responses between filters Nginx uses a linked
// list of buffers ("buffer chain"), again like Apache.  This constructs one of
// those lists from a StringPiece.  This is what you use when you need to pass a
// (potentially) longer string to nginx and want it to take ownership.
ngx_int_t string_piece_to_buffer_chain(ngx_pool_t* pool, StringPiece sp,
                                       ngx_chain_t** link_ptr,
                                       bool send_last_buf, bool send_flush) {
  // Below, *link_ptr will be NULL if we're starting the chain, and the head
  // chain link.
  *link_ptr = nullptr;

  // If non-null, the current last link in the chain.
  ngx_chain_t* tail_link = nullptr;

  // How far into sp we're currently working on.
  ngx_uint_t offset;

  // Other modules seem to default to ngx_pagesize.
  ngx_uint_t max_buffer_size = ngx_pagesize;
  for (offset = 0;
       offset < sp.size() ||
       // If we need to send the last buffer bit and there's no data, we
       // should send a single empty buffer.  Otherwise we shouldn't
       // generate empty buffers.
       (offset == 0 && sp.size() == 0);
       offset += max_buffer_size) {
    // Prepare a new nginx buffer to put our buffered writes into.
    ngx_buf_t* b = static_cast<ngx_buf_t*>(ngx_calloc_buf(pool));
    if (b == nullptr) {
      return NGX_ERROR;
    }

    if (sp.size() == 0) {
      CHECK(offset == 0);  // NOLINT
      b->pos = b->start = b->end = b->last = nullptr;
      // The purpose of this buffer is just to pass along last_buf.
      b->sync = 1;
    } else {
      CHECK(sp.size() > offset);
      ngx_uint_t b_size = sp.size() - offset;
      if (b_size > max_buffer_size) {
        b_size = max_buffer_size;
      }

      b->start = b->pos = static_cast<u_char*>(ngx_palloc(pool, b_size));
      if (b->pos == nullptr) {
        return NGX_ERROR;
      }

      // Copy our writes over.  We're copying from sp[offset] up to
      // sp[offset + b_size] into b which has size b_size.
      sp.copy(reinterpret_cast<char*>(b->pos), b_size, offset);
      b->last = b->end = b->pos + b_size;

      b->temporary = 1;  // Identify this buffer as in-memory and mutable.
    }

    // Prepare a chain link.
    ngx_chain_t* cl = static_cast<ngx_chain_t*>(ngx_alloc_chain_link(pool));
    if (cl == nullptr) {
      return NGX_ERROR;
    }

    cl->buf = b;
    cl->next = nullptr;

    if (*link_ptr == nullptr) {
      // This is the first link in the returned chain.
      *link_ptr = cl;
    } else {
      // Link us into the chain.
      CHECK(tail_link != nullptr);
      tail_link->next = cl;
    }

    tail_link = cl;
  }

  CHECK(tail_link != nullptr);
  if (send_flush) {
    tail_link->buf->flush = true;
  }
  if (send_last_buf) {
    tail_link->buf->last_buf = true;
  }

  return NGX_OK;
}

// Get the context for this request.  ps_connection_read_handler should already
// have been called to create it.
ps_request_ctx_t* ps_get_request_context(ngx_http_request_t* r) {
  return static_cast<ps_request_ctx_t*>(
      ngx_http_get_module_ctx(r, ngx_pagespeed));
}

// Tell nginx whether we have network activity we're waiting for so that it sets
// a write handler.  See src/http/ngx_http_request.c:2083.
void ps_set_buffered(ngx_http_request_t* r, bool on) {
  if (on) {
    r->buffered |= NGX_HTTP_PAGESPEED_BUFFERED;
  } else {
    r->buffered &= ~NGX_HTTP_PAGESPEED_BUFFERED;
  }
}

namespace {

void ps_release_base_fetch(ps_request_ctx_t* ctx);

void ps_log_cut_short(ngx_http_request_t* r) {
  ngx_log_error(NGX_LOG_ERR, r->connection->log, 0,
                "pagespeed: the origin did not send the whole response for "
                "\"%V\", or not within FetcherTimeOutMs",
                &r->uri);
}

// Whether the client can tell that a response stops before its end.  Without a
// length or framing, the end of the connection is the end of the response.
bool ps_client_sees_missing_end(const ngx_http_request_t* r) {
  return r->headers_out.content_length_n >= 0 || r->chunked ||
         r->http_version >= NGX_HTTP_VERSION_20;
}

void ps_daemon_html_latency_page_end(ngx_http_request_t* r, ngx_chain_t* in);

// nginx requires a content handler that does not use the request body to
// discard it before sending its own response.  Discarding is a no-op for
// subrequests and for a body that was already read (r->request_body set), so
// paths that read the body (admin and beacon POSTs) need no exception.  When
// the body cannot be discarded, the connection must not be reused; a
// lingering close drains the leftover bytes before it is closed.
void ps_discard_request_body(ngx_http_request_t* r) {
  if (ngx_http_discard_request_body(r) != NGX_OK) {
    r->keepalive = 0;
    if (r->headers_in.content_length_n > 0 || r->headers_in.chunked) {
      r->lingering_close = 1;
    }
  }
}

}  // namespace

namespace ps_base_fetch {

ngx_http_output_header_filter_pt ngx_http_next_header_filter;
ngx_http_output_body_filter_pt ngx_http_next_body_filter;

// Forced-wrap safety margin.  Keep aliasing only while a ceiling-
// forced wrap is at least this far off (>> one drain's writev burst); below
// it, de-alias the tail proactively.  Far under the lease ceiling, so a
// normal-speed serve stays aliased its whole life.
const uint64_t kBarrierMarginNs = 1000ULL * 1000 * 1000;  // 1 s

// Per-drain zero-copy barrier.  Runs in the write call stack (this is
// the top body filter, re-entered by ngx_http_writer -> ngx_http_output_filter
// before every socket drain) BEFORE the aliased buf is handed to the write
// filter, so an aliased writev is always immediately preceded (same stack, µs)
// by an intent-checked lease revalidation.  Returns NGX_OK to proceed (the buf
// may have been de-aliased in place) or NGX_ERROR to fail the serve closed (a
// wrap committed -> the unsent tail is torn and Content-Length is already on
// the wire).
ngx_int_t ps_zerocopy_barrier(ngx_http_request_t* r, PsZeroCopyAlias* a) {
  ngx_buf_t* b = a->buf;
  if (a->done || b->memory == 0) {
    return NGX_OK;  // already de-aliased (owned) or finalized.
  }
  if (b->pos >= b->last) {
    a->done = true;  // fully drained while aliased (fast client): spent.
    return NGX_OK;
  }
  // Stamp a fresh lease + Dekker-revalidate: a normal wrap whose lease-load is
  // seq_cst-after ours now defers; kCopyNow = a wrap is in flight (region
  // intact), kTorn = a wrap committed (region may be overwritten), kOk = none.
  const LeaseRenewal res = a->pin->RenewLeaseStrict();
  if (res == LeaseRenewal::kTorn) {
    a->done = true;
    if (a->renew_fail_stat != nullptr) {
      a->renew_fail_stat->Add(1);
    }
    return NGX_ERROR;  // torn tail, Content-Length already promised: RST.
  }
  const bool deadline_near = a->pin->NsUntilForcedWrap() <= kBarrierMarginNs;
  if (res == LeaseRenewal::kOk && !deadline_near) {
    return NGX_OK;  // provably safe to keep aliasing this drain.
  }
  // kCopyNow / kLeasesOff / a ceiling-forced wrap within the margin (which
  // ignores the lease): de-alias the unsent tail into request-owned memory
  // BEFORE the write filter reads it.  Single-threaded loop -> no race with
  // the write filter sending this same buf.
  size_t rem = static_cast<size_t>(b->last - b->pos);
  u_char* owned = static_cast<u_char*>(ngx_pnalloc(r->pool, rem));
  if (owned == nullptr) {
    a->done = true;
    return NGX_ERROR;  // cannot de-alias safely: fail closed (rare).
  }
  ngx_memcpy(owned, b->pos, rem);
  // copy-then-verify: a forced wrap could have raced the memcpy; re-check the
  // borrow AFTER the copy and fail closed if the epoch moved (torn copy).
  if (a->pin->RenewLeaseStrict() == LeaseRenewal::kTorn) {
    a->done = true;
    if (a->renew_fail_stat != nullptr) {
      a->renew_fail_stat->Add(1);
    }
    return NGX_ERROR;
  }
  b->start = b->pos = owned;
  b->last = b->end = owned + rem;
  b->memory = 0;
  b->temporary = 1;
  a->done = true;
  if (a->copied_out_stat != nullptr) {
    a->copied_out_stat->Add(1);
  }
  return NGX_OK;
}

// Ring degrade margin: while refills remain, a ceiling-forced wrap
// (which ignores our lease) reachable within this window means the stripe
// is too hot to keep leaning on the pin -- copy the whole remaining tail
// out now.  Same value and rationale as the emit-time margin
// (kEmitMarginNs) in ngx_base_fetch.cc.
const uint64_t kRingDegradeMarginNs = 500ULL * 1000 * 1000;  // 500 ms

// Bounded-copy ring: copy the next window from the pinned region into
// the oldest slot (or, under wrap pressure, the whole remaining tail into a
// one-shot pool buffer, finishing the ring).  Copy-then-verify per window,
// the same protocol as the whole-body copy path: a forced wrap ignores our
// fresh lease and can race the memcpy, so the borrow is re-checked AFTER
// the bytes were copied and a kTorn verdict fails the serve closed
// (Content-Length is already on the wire).
ngx_int_t ps_bounded_ring_emit_next(ngx_http_request_t* r,
                                    PsBoundedCopyRing* ring,
                                    ngx_chain_t** out) {
  *out = nullptr;
  DCHECK(!ring->done);
  DCHECK(ring->cursor < ring->size);
  const size_t remaining = ring->size - ring->cursor;
  ngx_buf_t* b = ring->slot[ring->next_refill];
  const size_t capacity = static_cast<size_t>(b->end - b->start);
  const size_t n = remaining < capacity ? remaining : capacity;
  ngx_memcpy(b->start, ring->src + ring->cursor, n);
  const LeaseRenewal res = ring->pin->RenewLeaseStrict();
  if (res == LeaseRenewal::kTorn) {
    ring->done = true;
    if (ring->renew_fail_stat != nullptr) {
      ring->renew_fail_stat->Add(1);
    }
    return NGX_ERROR;  // epoch moved: the copied window may be torn.
  }
  if (res == LeaseRenewal::kOk &&
      ring->pin->NsUntilForcedWrap() > kRingDegradeMarginNs) {
    ngx_chain_t* cl = ngx_alloc_chain_link(r->pool);
    if (cl == nullptr) {
      ring->done = true;
      return NGX_ERROR;
    }
    // Recycle the slot buf in place: same descriptor, new window.
    b->pos = b->start;
    b->last = b->start + n;
    b->flush = 0;
    b->shadow = nullptr;
    ring->cursor += n;
    ring->next_refill = (ring->next_refill + 1) % kRingSlotCount;
    if (ring->cursor == ring->size) {
      b->last_buf = 1;
      ring->done = true;
      // Every body byte is in nginx-owned memory now: stop pinning the
      // mapped region without waiting for the final window to drain.
      delete ring->pin;
      ring->pin = nullptr;
    } else {
      b->last_buf = 0;
    }
    if (ring->refills_stat != nullptr) {
      ring->refills_stat->Add(1);
    }
    cl->buf = b;
    cl->next = nullptr;
    *out = cl;
    return NGX_OK;
  }
  // kCopyNow (wrap in flight), kLeasesOff (no verify semantics to lean on),
  // or a ceiling-forced wrap within the margin: stop leaning on the pin.
  // Copy the whole remaining tail once, verify once more, and finish the
  // serve from owned memory (the just-copied slot window is discarded --
  // the tail starts at the unadvanced cursor and includes those bytes).
  u_char* owned = static_cast<u_char*>(ngx_pnalloc(r->pool, remaining));
  ngx_buf_t* tb = static_cast<ngx_buf_t*>(ngx_calloc_buf(r->pool));
  ngx_chain_t* cl = ngx_alloc_chain_link(r->pool);
  if (owned == nullptr || tb == nullptr || cl == nullptr) {
    ring->done = true;
    return NGX_ERROR;
  }
  ngx_memcpy(owned, ring->src + ring->cursor, remaining);
  const LeaseRenewal rv = ring->pin->RenewLeaseStrict();
  delete ring->pin;
  ring->pin = nullptr;
  ring->done = true;
  ring->cursor = ring->size;
  if (rv == LeaseRenewal::kTorn) {
    if (ring->renew_fail_stat != nullptr) {
      ring->renew_fail_stat->Add(1);
    }
    return NGX_ERROR;
  }
  tb->start = tb->pos = owned;
  tb->last = tb->end = owned + remaining;
  tb->temporary = 1;
  tb->last_buf = 1;
  if (ring->copied_out_stat != nullptr) {
    ring->copied_out_stat->Add(1);
  }
  cl->buf = tb;
  cl->next = nullptr;
  *out = cl;
  return NGX_OK;
}

// Bounded-copy ring refill: appends one window per drained slot to *in.
// Driven from the top body filter (ngx_http_writer re-enters it with
// in == NULL when the stream becomes writable again) and from the refill
// timer.  A slot whose buf reads pos == last is fully accepted by the
// socket (verified against nginx 1.30.3: h2 advances the ORIGINAL buf's pos
// only on DATA-frame send completion, via the shadow back-pointer, and only
// then recycles the shadow chunks; QUIC copies at consumption), so no
// downstream reference to the previous window's bytes can remain and the
// slot is reusable.  Slots drain in emission order, so scan from the oldest
// and stop at the first undrained one.
ngx_int_t ps_bounded_ring_refill(ngx_http_request_t* r, PsBoundedCopyRing* ring,
                                 ngx_chain_t** in) {
  ngx_chain_t* refills = nullptr;
  ngx_chain_t** refill_tail = &refills;
  while (!ring->done) {
    ngx_buf_t* slot = ring->slot[ring->next_refill];
    if (slot->pos < slot->last) {
      break;  // oldest window still in flight downstream.
    }
    ngx_chain_t* cl = nullptr;
    if (ps_bounded_ring_emit_next(r, ring, &cl) != NGX_OK) {
      ps_set_buffered(r, false);
      return NGX_ERROR;  // torn window mid-stream: reset fail-closed.
    }
    *refill_tail = cl;
    refill_tail = &cl->next;
  }
  if (refills != nullptr) {
    // Refilled windows go after whatever is already being passed down.
    if (*in == nullptr) {
      *in = refills;
    } else {
      ngx_chain_t* tail = *in;
      while (tail->next != nullptr) {
        tail = tail->next;
      }
      tail->next = refills;
    }
  }
  // Keep our buffered bit set while windows remain so ngx_http_writer
  // stays armed (ngx_http_set_write_handler keys on r->buffered) across
  // h2 window reopens; once the final window is handed down, r->out and
  // the stream's own buffering own completion.  Reuses the same bit
  // ps_base_fetch_handler holds while collecting: the ring only exists
  // after the base fetch was released, so ownership never overlaps.
  ps_set_buffered(r, !ring->done);
  // Re-arm the refill clock: fast cadence while windows are turning over,
  // backed off when the in-flight windows have not drained yet (a slow
  // client's resume rides the exhausted-writer path; the timer is only
  // its backstop).  Disarm on completion -- and on the error return
  // above, request teardown runs the pool cleanup, which disarms.
  if (!ring->done) {
    ngx_add_timer(&ring->refill_ev, refills != nullptr ? 1 : 25);
  } else if (ring->refill_ev.timer_set) {
    ngx_del_timer(&ring->refill_ev);
  }
  return NGX_OK;
}

// Stall detection for the ring.  Every writer pass re-arms nginx's
// send_timeout, and this module's own refill timer drives the writer, so
// without a separate clock a client that stops reading would never time out.
// Progress is the count of body bytes the downstream accepted: bytes emitted
// minus bytes still in flight in the slots.  It only moves when the client
// reads, so a slow client that keeps reading keeps resetting the clock.
bool ps_bounded_ring_stalled(ngx_http_request_t* r, PsBoundedCopyRing* ring) {
  size_t in_flight = 0;
  for (ngx_buf_t* slot : ring->slot) {
    in_flight += static_cast<size_t>(slot->last - slot->pos);
  }
  const size_t accepted = ring->cursor - in_flight;
  if (!ring->progress_seen || accepted != ring->progress_mark) {
    ring->progress_seen = true;
    ring->progress_mark = accepted;
    ring->stall_since = ngx_current_msec;
    return false;
  }
  ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
      ngx_http_get_module_loc_conf(r, ngx_http_core_module));
  if (clcf == nullptr || clcf->send_timeout == 0) {
    return false;
  }
  return ngx_current_msec - ring->stall_since >= clcf->send_timeout;
}

// Refill timer handler: drive the request's write path exactly as a
// write event would -- the writer flushes r->out, re-enters the body-filter
// chain (our refill block) with NULL input, and finalizes the request when
// everything has drained.  ngx_http_run_posted_requests is the standard
// epilogue for request work driven from a raw event.
void ps_bounded_ring_refill_event(ngx_event_t* ev) {
  ngx_http_request_t* r = static_cast<ngx_http_request_t*>(ev->data);
  ngx_connection_t* c = r->connection;
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  PsBoundedCopyRing* ring = ctx != nullptr ? ctx->bounded_ring : nullptr;
  if (ring != nullptr && !ring->done && ps_bounded_ring_stalled(r, ring)) {
    // The client stopped reading: end the stream the way nginx's own writer
    // does on send_timeout.  Finalizing runs the pool cleanup, which drops
    // the cache read reservation; the slot buffers go with the request pool.
    ngx_log_error(NGX_LOG_INFO, c->log, 0,
                  "pagespeed: client stopped reading a zero-copy response, "
                  "closing the stream");
    if (ring->stall_stat != nullptr) {
      ring->stall_stat->Add(1);
    }
    ring->done = true;
    if (ev->timer_set) {
      ngx_del_timer(ev);
    }
    c->timedout = 1;
    ngx_http_finalize_request(r, NGX_HTTP_REQUEST_TIME_OUT);
    ngx_http_run_posted_requests(c);
    return;
  }
  if (ring != nullptr && !ring->done) {
    // nginx's postpone filter drops a NULL-input pass once nothing is queued
    // on the connection, so a client that drained everything in flight would
    // never reach the refill in the body filter.  Refill here and pass the
    // new windows to the next body filter, where the module's own output
    // enters the chain.
    ngx_chain_t* refills = nullptr;
    ngx_int_t rc = ps_bounded_ring_refill(r, ring, &refills);
    if (rc == NGX_OK && refills != nullptr) {
      rc = ngx_http_next_body_filter(r, refills);
    }
    if (rc == NGX_ERROR) {
      ngx_http_finalize_request(r, NGX_ERROR);
      ngx_http_run_posted_requests(c);
      return;
    }
  }
  r->write_event_handler(r);
  ngx_http_run_posted_requests(c);
}

ngx_int_t ps_base_fetch_filter(ngx_http_request_t* r, ngx_chain_t* in) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);

  if (r->header_only) {
    return NGX_OK;
  }
  // Run the per-drain barrier BEFORE the base_fetch-null early return
  // below -- the aliased buf can still be in r->out after the NgxBaseFetch was
  // released mid-drain, and it must be revalidated/de-aliased before any
  // further writev.  Keyed only off the request-scoped ctx + pool-scoped pin.
  if (ctx != nullptr && ctx->zerocopy_alias != nullptr) {
    if (ps_zerocopy_barrier(r, ctx->zerocopy_alias) != NGX_OK) {
      return NGX_ERROR;
    }
  }
  // Bounded-copy ring refill (see ps_bounded_ring_refill).  Like the barrier
  // above it must run before the base_fetch-null early return: the ring
  // outlives the NgxBaseFetch by design.
  if (ctx != nullptr && ctx->bounded_ring != nullptr &&
      !ctx->bounded_ring->done) {
    if (ps_bounded_ring_refill(r, ctx->bounded_ring, &in) != NGX_OK) {
      return NGX_ERROR;  // torn window mid-stream: reset fail-closed.
    }
  }
  // The HTML cache latency sample of the main request's page ends here, as
  // its last buffer leaves the module's output stage for the filters below
  // and the network write (a stored page's rewrite and a miss's alike).  A
  // counted page has a request context (ps_count_agent_class_page).
  if (r == r->main && in != nullptr && ctx != nullptr) {
    ps_daemon_html_latency_page_end(r, in);
  }
  if (ctx == nullptr || ctx->base_fetch == nullptr) {
    return ngx_http_next_body_filter(r, in);
  }

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "http pagespeed write filter \"%V\"", &r->uri);

  // send response body
  if (in || r->connection->buffered) {
    ngx_int_t rc = ngx_http_next_body_filter(r, in);
    // We can't indicate that we are done yet, because we have an active base
    // fetch associated to this request.
    if (rc != NGX_OK) {
      return rc;
    }
  }

  return NGX_AGAIN;
}

// This runs on the nginx event loop in response to seeing the byte PageSpeed
// sent over the pipe to trigger the nginx-side code.  Copy whatever is ready
// from PageSpeed out to the browser (headers and/or body).
ngx_int_t ps_base_fetch_handler(ngx_http_request_t* r) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  ngx_int_t rc;
  ngx_chain_t* cl = nullptr;

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "ps fetch handler: %V", &r->uri);

  if (ngx_terminate || g_event_loop_ended) {
    ps_set_buffered(r, false);
    ps_release_base_fetch(ctx);
    return NGX_ERROR;
  }

  if (!r->header_sent) {
    int status_code = ctx->base_fetch->response_headers()->status_code();
    bool status_ok = (status_code != 0) && (status_code < 400);
    if (status_ok && ctx->base_fetch->CutShort()) {
      ps_log_cut_short(r);
      status_code = NGX_HTTP_BAD_GATEWAY;
      status_ok = false;
    }

    // Pass on error handling for non-success status codes to nginx for
    // responses where PSOL acts as a content generator (pagespeed resource,
    // ipro hit).
    // This generates nginx's default error responses, but also allows header
    // modules running after us to manipulate those responses.
    // Admin pages generate their own error responses (JSON), so we must not
    // delegate those to nginx's error handler.
    if (!status_ok && (ctx->base_fetch->base_fetch_type() != kHtmlTransform &&
                       ctx->base_fetch->base_fetch_type() != kIproLookup &&
                       ctx->base_fetch->base_fetch_type() != kAdminPage)) {
      ps_set_buffered(r, false);
      ps_release_base_fetch(ctx);
      // The request is answered with nginx's error page and finished like
      // any other response; the connection then serves its next request.
      ngx_http_clean_header(r);
      return ngx_http_special_response_handler(r, status_code);
    }

    const bool ipro_lookup_miss =
        ctx->base_fetch->base_fetch_type() == kIproLookup && !status_ok;
    if (ipro_lookup_miss) {
      // This pass only decides: the decline below lets the server answer
      // the request itself.  headers_out may already carry fields set on
      // this request, and they must survive the miss.
    } else if (ctx->preserve_caching_headers != kDontPreserveHeaders) {
      ngx_table_elt_t* header;
      NgxListIterator it(&(r->headers_out.headers.part));
      while ((header = it.Next()) != nullptr) {
        // We need to remember a few headers when ModifyCachingHeaders is off,
        // so we can send them unmodified in copy_response_headers_to_ngx().
        // This just sets the hash to 0 for all other headers. That way, we
        // avoid  some relatively complicated code to reconstruct these headers.
        if (!(STR_CASE_EQ_LITERAL(header->key, "Cache-Control") ||
              (ctx->preserve_caching_headers == kPreserveAllCachingHeaders &&
               (STR_CASE_EQ_LITERAL(header->key, "Etag") ||
                STR_CASE_EQ_LITERAL(header->key, "Date") ||
                STR_CASE_EQ_LITERAL(header->key, "Last-Modified") ||
                STR_CASE_EQ_LITERAL(header->key, "Expires"))))) {
          header->hash = 0;
          if (STR_CASE_EQ_LITERAL(header->key, "Location")) {
            // There's a possible issue with the location header, where setting
            // the hash to 0 is not enough. See:
            // https://github.com/nginx/nginx/blob/master/src/http/ngx_http_header_filter_module.c#L314
            r->headers_out.location = nullptr;
          }
        }
      }
    } else {
      // The charset filter runs ahead of this module in the chain and has
      // already made its decision; cleaning the header would silently drop
      // it from the rewritten document's Content-Type.
      const ngx_str_t charset = r->headers_out.charset;
      ngx_http_clean_header(r);
      if (ctx->base_fetch->base_fetch_type() == kHtmlTransform) {
        r->headers_out.charset = charset;
      }
    }
    // The module is about to answer this request itself, so the request
    // body must be discarded before the response is sent; see
    // ps_discard_request_body.  Two cases do not answer the request: the
    // in-place lookup miss, which declines inside the header filter chain
    // below so the server's own handler answers and may need the body, and
    // the HTML transform, which only rewrites an upstream response whose
    // content handler owns the body.
    if (!ipro_lookup_miss &&
        ctx->base_fetch->base_fetch_type() != kHtmlTransform) {
      ps_discard_request_body(r);
    }
    // collect response headers from pagespeed
    rc = ctx->base_fetch->CollectHeaders(&r->headers_out);
    if (rc == NGX_ERROR) {
      ps_release_base_fetch(ctx);
      return NGX_HTTP_INTERNAL_SERVER_ERROR;
    }

    // Headers for responses this module generates enter the chain at the
    // module's own position, so nginx's not-modified filter (which runs
    // ahead of it) never sees them.  Answer If-None-Match for the module's
    // own resources here, with the weak comparison a GET calls for; the 304
    // conversion mirrors nginx's own not-modified filter.  The in-place path
    // needs it too: the optimization library answers only the tags it
    // minted for optimized copies, and a file stored as the origin sent it
    // (one that was already minified) keeps the origin's own tag.
    if ((ctx->base_fetch->base_fetch_type() == kPageSpeedResource ||
         ctx->base_fetch->base_fetch_type() == kIproLookup) &&
        r->headers_out.status == NGX_HTTP_OK &&
        r->headers_in.if_none_match != nullptr &&
        r->headers_out.etag != nullptr &&
        NgxIfNoneMatchMatches(
            str_to_string_piece(r->headers_in.if_none_match->value),
            str_to_string_piece(r->headers_out.etag->value))) {
      r->headers_out.status = NGX_HTTP_NOT_MODIFIED;
      r->headers_out.status_line.len = 0;
      r->headers_out.content_type.len = 0;
      ngx_http_clear_content_length(r);
      ngx_http_clear_accept_ranges(r);
      if (r->headers_out.content_encoding != nullptr) {
        r->headers_out.content_encoding->hash = 0;
        r->headers_out.content_encoding = nullptr;
      }
    }

    // send response headers
    //
    // Responses the module generates enter the chain HERE, at the module's
    // own position: nginx's headers filter (expires, add_header) runs above
    // it and never sees them. What they carry is INHERITED instead: a
    // rewritten resource merges its input resource's non-caching headers
    // (ServerContext::MergeNonCachingResponseHeaders), a recorded in-place
    // response carries what the recorder saw, and a resource loaded from
    // file has nothing to inherit. The operator's lever for a header on
    // these responses is pagespeed AddResourceHeader.
    rc = ngx_http_next_header_filter(r);

    // standard nginx send header check see ngx_http_send_response
    if (rc == NGX_ERROR || rc > NGX_OK) {
      ps_release_base_fetch(ctx);
      return ngx_http_filter_finalize_request(r, nullptr, rc);
    }

    // for in_place_check_header_filter
    if (rc < NGX_OK && rc != NGX_AGAIN) {
      CHECK(rc == NGX_DONE);
      return NGX_DONE;
    }

    ps_set_buffered(r, true);
  }

  // collect response body from pagespeed
  // Pass the optimized content along to later body filters.
  // From Weibin: This function should be called mutiple times. Store the
  // whole file in one chain buffers is too aggressive. It could consume
  // too much memory in busy servers.

  rc = ctx->base_fetch->CollectAccumulatedWrites(&cl);
  ngx_log_error(NGX_LOG_DEBUG, ctx->r->connection->log, 0,
                "CollectAccumulatedWrites, %d", rc);

  if (rc == NGX_ERROR) {
    const bool cut_short = ctx->base_fetch->CutShort();
    if (cut_short) {
      ps_log_cut_short(r);
    }
    ps_set_buffered(r, false);
    ps_release_base_fetch(ctx);
    if (cut_short && r == r->main && ps_client_sees_missing_end(r)) {
      // nginx holds back a small output (postpone_output), so the headers may
      // still be here.  Send what there is before the connection ends, as
      // proxy_pass does.
      r->keepalive = 0;
      return ngx_http_send_special(r, NGX_HTTP_FLUSH);
    }
    // The headers went out above or in an earlier call, so there is no
    // status left to answer with: end the request and its connection.  For a
    // subrequest that ends the main request too.
    return NGX_ERROR;
  }

  if (rc == NGX_AGAIN && cl == nullptr) {
    // there is no body buffer to send now.
    return NGX_AGAIN;
  }

  if (rc == NGX_OK) {
    ps_set_buffered(r, false);
    ps_release_base_fetch(ctx);
  }

  return ps_base_fetch_filter(r, cl);
}

void ps_base_fetch_filter_init() {
  ngx_http_next_header_filter = ngx_http_top_header_filter;
  ngx_http_next_body_filter = ngx_http_top_body_filter;
  ngx_http_top_body_filter = ps_base_fetch_filter;
}

}  // namespace ps_base_fetch

namespace {

// Setting headers in nginx is tricky because it's not just a matter of adding
// them to a list.  You also need to remove them if there's already one there,
// as well as setting the shortcut pointers (both upper case and lower case).
//
// Based on ngx_http_add_cache_control.
ngx_int_t ps_set_cache_control(ngx_http_request_t* r, char* cache_control) {
#if defined(nginx_version) && nginx_version >= 1023000
  ngx_table_elt_t* cc = r->headers_out.cache_control;

  if (cc == nullptr) {
    cc = reinterpret_cast<ngx_table_elt_t*>(
        ngx_list_push(&r->headers_out.headers));
    if (cc == nullptr) {
      return NGX_ERROR;
    }

    r->headers_out.cache_control = cc;
    cc->next = nullptr;

    cc->hash = 1;
    ngx_str_set(&cc->key, "Cache-Control");

  } else {
    for (cc = cc->next; cc; cc = cc->next) {
      cc->hash = 0;
    }

    cc = r->headers_out.cache_control;
    cc->next = nullptr;
    // Another module may have cleared this entry and left it linked.
    cc->hash = 1;
  }
  cc->value.len = strlen(cache_control);
  cc->value.data = reinterpret_cast<u_char*>(cache_control);

#else
  // First strip existing cache-control headers.
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != NULL) {
    if (STR_CASE_EQ_LITERAL(header->key, "Cache-Control")) {
      // Response headers with hash of 0 are excluded from the response.
      header->hash = 0;
    }
  }
  // Now add our new cache control header.
  if (r->headers_out.cache_control.elts == NULL) {
    ngx_int_t rc = ngx_array_init(&r->headers_out.cache_control, r->pool, 1,
                                  sizeof(ngx_table_elt_t*));
    if (rc != NGX_OK) {
      return NGX_ERROR;
    }
  }
  ngx_table_elt_t** cache_control_headers = static_cast<ngx_table_elt_t**>(
      ngx_array_push(&r->headers_out.cache_control));
  if (cache_control_headers == NULL) {
    return NGX_ERROR;
  }
  cache_control_headers[0] =
      static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
  if (cache_control_headers[0] == NULL) {
    return NGX_ERROR;
  }
  cache_control_headers[0]->hash = 1;
  ngx_str_set(&cache_control_headers[0]->key, "Cache-Control");
  cache_control_headers[0]->value.len = strlen(cache_control);
  cache_control_headers[0]->value.data =
      reinterpret_cast<u_char*>(cache_control);
#endif
  return NGX_OK;
}

bool ps_get_cache_control(ngx_http_request_t* r, GoogleString* cache_control);

// The name of the never-sent entry that carries a device fallback's
// `Cache-Control` from the daemon serve to the module's header filter.
constexpr char kPsFallbackCacheControlKey[] = "X-PageSpeed-Fallback-CC";

ngx_int_t ps_mark_daemon_fallback_cache_control(ngx_http_request_t* r,
                                                StringPiece cache_control) {
  ngx_table_elt_t* h =
      static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
  if (h == nullptr) {
    return NGX_ERROR;
  }
  h->hash = 0;
  h->key.data =
      reinterpret_cast<u_char*>(const_cast<char*>(kPsFallbackCacheControlKey));
  h->key.len = sizeof(kPsFallbackCacheControlKey) - 1;
  h->lowcase_key = nullptr;
  char* value = string_piece_to_pool_string(r->pool, cache_control);
  if (value == nullptr) {
    return NGX_ERROR;
  }
  h->value.data = reinterpret_cast<u_char*>(value);
  h->value.len = cache_control.size();
#if defined(nginx_version) && nginx_version >= 1023000
  h->next = nullptr;
#endif
  return NGX_OK;
}

// Clamps the `Cache-Control` of an image served for another device after
// `expires` or `add_header` replaced it or added to it, as one line, and
// drops `Expires`.  The device
// fallback must not take the configured lifetime: a cache downstream would
// keep it long after the client's own variant is written.  Called from the
// module's header filter, which runs after ngx_http_headers_filter; see
// ps_html_rewrite_fix_headers_filter for why.
ngx_int_t ps_restore_daemon_fallback_cache_control(ngx_http_request_t* r) {
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash != 0 ||
        header->key.len != sizeof(kPsFallbackCacheControlKey) - 1 ||
        header->key.data !=
            reinterpret_cast<const u_char*>(kPsFallbackCacheControlKey)) {
      continue;
    }
    header->key.len = 0;  // One shot.
    if (r->headers_out.status != NGX_HTTP_OK &&
        r->headers_out.status != NGX_HTTP_NOT_MODIFIED &&
        r->headers_out.status != NGX_HTTP_PARTIAL_CONTENT) {
      return NGX_OK;
    }
    // Only ever a shorter lifetime, as ONE line: every directive the
    // configuration left is kept and each lifetime is clamped, so a
    // `max-age` that `add_header` appended after the module's own line cannot
    // outlive it on a cache that reads the last one.  An operator's
    // `private`, `no-store` or `no-cache`, or an `Expires` already passed
    // (`expires -1`, `epoch`, `0`), leaves the response exactly as configured.
    GoogleString existing;
    ps_get_cache_control(r, &existing);
    const ngx_table_elt_t* expires = r->headers_out.expires;
    const int64 expires_seconds =
        expires == nullptr ? -1
                           : static_cast<int64>(ngx_parse_http_time(
                                 expires->value.data, expires->value.len));
    const GoogleString line =
        PsFallbackCacheControl(existing, expires != nullptr, expires_seconds,
                               static_cast<int64>(ngx_time()));
    if (line.empty()) {
      return NGX_OK;
    }
    char* value = string_piece_to_pool_string(r->pool, line);
    if (value == nullptr) {
      return NGX_OK;  // Left as configured.
    }
    if (ps_set_cache_control(r, value) != NGX_OK) {
      return NGX_ERROR;
    }
    if (r->headers_out.expires != nullptr) {
      r->headers_out.expires->hash = 0;
      r->headers_out.expires = nullptr;
    }
    return NGX_OK;
  }
  return NGX_OK;
}

// The name of the never-sent entry that marks an answer from the optimizer
// worker's cache for the module's header filter.
constexpr char kPsWorkerCopyKey[] = "X-PageSpeed-Worker-Copy";

ngx_int_t ps_mark_worker_copy(ngx_http_request_t* r) {
  ngx_table_elt_t* h =
      static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
  if (h == nullptr) {
    return NGX_ERROR;
  }
  h->hash = 0;
  h->key.data = reinterpret_cast<u_char*>(const_cast<char*>(kPsWorkerCopyKey));
  h->key.len = sizeof(kPsWorkerCopyKey) - 1;
  h->lowcase_key = nullptr;
  ngx_str_null(&h->value);
#if defined(nginx_version) && nginx_version >= 1023000
  h->next = nullptr;
#endif
  return NGX_OK;
}

// `add_header` puts its `Cache-Control` and `Vary` lines next to the ones an
// answer from the optimizer worker's cache already has.  States each once:
// several `Cache-Control` lines become one, and a `Vary` line that only repeats
// names is dropped.  Runs after nginx's headers filter, and after
// ps_restore_daemon_fallback_cache_control.
ngx_int_t ps_state_added_headers_once(ngx_http_request_t* r) {
  ngx_table_elt_t* header;
  ngx_table_elt_t* mark = nullptr;
  StringPieceVector cache_control;
  int vary_lines = 0;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash == 0) {
      if (header->key.len == sizeof(kPsWorkerCopyKey) - 1 &&
          header->key.data ==
              reinterpret_cast<const u_char*>(kPsWorkerCopyKey)) {
        mark = header;
      }
    } else if (STR_CASE_EQ_LITERAL(header->key, "Cache-Control")) {
      cache_control.push_back(str_to_string_piece(header->value));
    } else if (STR_CASE_EQ_LITERAL(header->key, "Vary")) {
      ++vary_lines;
    }
  }
  if (mark == nullptr) {
    return NGX_OK;
  }
  mark->key.len = 0;  // One shot.
  if (vary_lines > 1) {
    StringSet listed;
    NgxListIterator vary(&(r->headers_out.headers.part));
    while ((header = vary.Next()) != nullptr) {
      if (header->hash != 0 && STR_CASE_EQ_LITERAL(header->key, "Vary") &&
          PsVaryLineRepeats(str_to_string_piece(header->value), &listed)) {
        header->hash = 0;
      }
    }
  }
  if (cache_control.size() > 1) {
    const GoogleString line = PsOneCacheControlLine(cache_control);
    if (!line.empty()) {
      char* value = string_piece_to_pool_string(r->pool, line);
      if (value == nullptr) {
        return NGX_OK;  // Left as configured.
      }
      return ps_set_cache_control(r, value);
    }
  }
  return NGX_OK;
}

// Returns false if the header wasn't found.  Otherwise sets cache_control and
// returns true;
bool ps_get_cache_control(ngx_http_request_t* r, GoogleString* cache_control) {
  // Use headers_out.cache_control instead of looking for Cache-Control in
  // headers_out.headers, because if an upstream sent multiple Cache-Control
  // headers they're already combined in headers_out.cache_control.
#if defined(nginx_version) && nginx_version >= 1023000
  ngx_table_elt_t* cc = r->headers_out.cache_control;
  bool first_segment = true;

  while (cc != nullptr) {
    if (cc->hash) {
      if (first_segment) {
        first_segment = false;
      } else {
        cache_control->append(", ");
      }
      cache_control->append(reinterpret_cast<char*>(cc->value.data),
                            cc->value.len);
    }
    cc = cc->next;
  }
#else
  auto ccp = static_cast<ngx_table_elt_t**>(r->headers_out.cache_control.elts);
  if (ccp == nullptr) {
    return false;  // Header not present.
  }
  bool first_segment = true;
  for (ngx_uint_t i = 0; i < r->headers_out.cache_control.nelts; i++) {
    if (ccp[i]->hash == 0) {
      continue;  // Elements with a hash of 0 are marked as excluded.
    }
    if (first_segment) {
      first_segment = false;
    } else {
      cache_control->append(", ");
    }
    cache_control->append(reinterpret_cast<char*>(ccp[i]->value.data),
                          ccp[i]->value.len);
  }
#endif
  return true;
}

template <class Headers>
void copy_headers_from_table(const ngx_list_t& from, Headers* to) {
  // Standard nginx idiom for iterating over a list.  See ngx_list.h
  ngx_uint_t i;
  const ngx_list_part_t* part = &from.part;
  const ngx_table_elt_t* header = static_cast<ngx_table_elt_t*>(part->elts);

  for (i = 0; /* void */; i++) {
    if (i >= part->nelts) {
      if (part->next == nullptr) {
        break;
      }

      part = part->next;
      header = static_cast<ngx_table_elt_t*>(part->elts);
      i = 0;
    }
    // Make sure we don't copy over headers that are unset.
    if (header[i].hash == 0) {
      continue;
    }
    StringPiece key = str_to_string_piece(header[i].key);
    StringPiece value = str_to_string_piece(header[i].value);

    to->Add(key, value);
  }
}
}  // namespace

void copy_response_headers_from_ngx(const ngx_http_request_t* r,
                                    ResponseHeaders* headers) {
  headers->set_major_version(r->http_version / 1000);
  headers->set_minor_version(r->http_version % 1000);
  copy_headers_from_table(r->headers_out.headers, headers);

  headers->set_status_code(r->headers_out.status);

  // Manually copy over the content type because it's not included in
  // request_->headers_out.headers.
  headers->Add(HttpAttributes::kContentType,
               str_to_string_piece(r->headers_out.content_type));

  // When we don't have a date header, set one with the current time.
  if (headers->Lookup1(HttpAttributes::kDate) == nullptr) {
    PosixTimer timer;
    headers->SetDate(timer.NowMs());
  }

  // TODO(oschaaf): ComputeCaching should be called in setupforhtml()?
  headers->ComputeCaching();
}

namespace {

void copy_origin_caching_headers_from_ngx(const ngx_http_request_t* r,
                                          ResponseHeaders* headers) {
  // A response from an upstream (proxy, FastCGI, uwsgi, SCGI, gRPC, or the
  // proxy cache): the upstream's own header lines, as received.  These are
  // what proxy_cache judges, and nothing in the header filter chain
  // (expires, add_header) nor proxy_hide_header touches them.  Copied
  // whether or not nginx unset a line on its way to the client.
  if (r->upstream != nullptr &&
      r->upstream->headers_in.headers.last != nullptr) {
    const ngx_list_part_t* part = &r->upstream->headers_in.headers.part;
    const ngx_table_elt_t* header = static_cast<ngx_table_elt_t*>(part->elts);
    for (ngx_uint_t i = 0; /* void */; i++) {
      if (i >= part->nelts) {
        if (part->next == nullptr) {
          break;
        }
        part = part->next;
        header = static_cast<ngx_table_elt_t*>(part->elts);
        i = 0;
      }
      headers->Add(str_to_string_piece(header[i].key),
                   str_to_string_piece(header[i].value));
    }
    return;
  }
  // Any other content handler is the origin itself: its headers as it set
  // them.  The caller runs ahead of every header filter, so no directive has
  // acted on them yet.
  copy_headers_from_table(r->headers_out.headers, headers);
}

}  // namespace

void copy_request_headers_from_ngx(const ngx_http_request_t* r,
                                   RequestHeaders* headers) {
  // TODO(chaizhenhua): only allow RewriteDriver::kPassThroughRequestAttributes?
  headers->set_major_version(r->http_version / 1000);
  headers->set_minor_version(r->http_version % 1000);
  headers->set_method(
      RequestHeaders::MethodFromString(str_to_string_piece(r->method_name)));
  copy_headers_from_table(r->headers_in.headers, headers);
}

// Whether a Vary field value lists the Accept-Encoding token, alone or among
// others (a comma-separated list; tokens compare case-insensitively).
static bool ps_vary_lists_accept_encoding(const ngx_str_t& value) {
  StringPieceVector tokens;
  SplitStringPieceToVector(str_to_string_piece(value), ",", &tokens, true);
  for (StringPiece token : tokens) {
    TrimWhitespace(&token);
    if (StringCaseEqual(token, "Accept-Encoding")) {
      return true;
    }
  }
  return false;
}

// PSOL produces caching headers that need some changes before we can send them
// out.  Make those changes and populate r->headers_out from pagespeed_headers.
ngx_int_t copy_response_headers_to_ngx(
    ngx_http_request_t* r, const ResponseHeaders& pagespeed_headers,
    PreserveCachingHeaders preserve_caching_headers) {
  ngx_http_headers_out_t* headers_out = &r->headers_out;
  headers_out->status = pagespeed_headers.status_code();

  bool has_cache_control = false;
  GoogleString cache_control;
  ngx_int_t i;
  for (i = 0; i < pagespeed_headers.NumAttributes(); i++) {
    // For IPRO cache misses, these gs_ variables may point to freed memory
    // when nginx writes the headers to the output as the NgxBaseFetch instance
    // that owns this memory gets released during request processing. So we
    // copy these strings later on.
    const GoogleString& name_gs = pagespeed_headers.Name(i);
    const GoogleString& value_gs = pagespeed_headers.Value(i);

    if (preserve_caching_headers == kPreserveAllCachingHeaders) {
      if (StringCaseEqual(name_gs, "ETag") ||
          StringCaseEqual(name_gs, "Expires") ||
          StringCaseEqual(name_gs, "Date") ||
          StringCaseEqual(name_gs, "Last-Modified") ||
          StringCaseEqual(name_gs, "Cache-Control")) {
        continue;
      }
    } else if (preserve_caching_headers == kPreserveOnlyCacheControl) {
      // Retain the original Cache-Control header, but send the recomputed
      // values for all other cache-related headers.
      if (StringCaseEqual(name_gs, "Cache-Control")) {
        continue;
      }
    }  // else we don't preserve any headers.

    // A header that is not valid on the wire is left out of the response.
    if (name_gs.find('\0') != GoogleString::npos ||
        value_gs.find('\0') != GoogleString::npos) {
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "pagespeed: dropping response header that holds a NUL");
      continue;
    }

    // A length that cannot be read is left out; nginx then states the length
    // it knows, or sends the body chunked.
    if (StringCaseEqual(name_gs, "Content-Length")) {
      int64 content_length;
      if (!pagespeed_headers.FindContentLength(&content_length) ||
          content_length < 0 ||
          value_gs.find_first_not_of("0123456789") != GoogleString::npos) {
        continue;
      }
      // Transfer-Encoding overrides it (RFC 9112, 6.3), so it need not be the
      // length of the body, which has been decoded.
      if (pagespeed_headers.Has(HttpAttributes::kTransferEncoding)) {
        continue;
      }
    }

    // The allocation has to hold the len bytes nginx reads.
    ngx_str_t name, value;
    value.len = value_gs.size();
    value.data = reinterpret_cast<u_char*>(
        string_piece_to_pool_string(r->pool, value_gs));

    name.len = name_gs.size();
    name.data = reinterpret_cast<u_char*>(
        string_piece_to_pool_string(r->pool, name_gs));

    // In case string_piece_to_pool_string failed:
    if (name.data == nullptr || value.data == nullptr) {
      return NGX_ERROR;
    }

    // TODO(jefftk): If we're setting a cache control header we'd like to
    // prevent any downstream code from changing it.  Specifically, if we're
    // serving a cache-extended resource the url will change if the resource
    // does and so we've given it a long lifetime.  If the site owner has done
    // something like set all css files to a 10-minute cache lifetime, that
    // shouldn't apply to our generated resources.  See Apache code in
    // net/instaweb/apache/header_util:AddResponseHeadersToRequest

    // Make copies of name and value to put into headers_out.
    if (StringCaseEqual(name_gs, HttpAttributes::kCacheControl)) {
      // Several lines mean the same as one line with their values joined
      // (RFC 9110, 5.3).
      has_cache_control = true;
      if (!value_gs.empty()) {
        StrAppend(&cache_control, cache_control.empty() ? "" : ", ", value_gs);
      }
      continue;
    } else if (STR_EQ_LITERAL(name, "Content-Type")) {
      // Unlike all the other headers, content_type is just a string.
      headers_out->content_type = value;

      // We should not include the charset when determining content_type_len, so
      // scan for the ';' that marks the start of the charset part.
      for (ngx_uint_t i = 0; i < value.len; i++) {
        if (value.data[i] == ';') {
          break;
        }
        headers_out->content_type_len = i + 1;
      }

      // In ngx_http_test_content_type() nginx will allocate and calculate
      // content_type_lowcase if we leave it as null.
      headers_out->content_type_lowcase = nullptr;
      continue;
      // TODO(oschaaf): are there any other headers we should not try to
      // copy here?
    } else if (StringCaseEqual(
                   name_gs,
                   "Connection")) {  // NOLINT(bugprone-branch-clone)
      continue;
    } else if (StringCaseEqual(name_gs, "Keep-Alive")) {
      continue;
    } else if (StringCaseEqual(name_gs, "Transfer-Encoding")) {
      continue;
    } else if (STR_EQ_LITERAL(name, "Vary") &&
               ps_vary_lists_accept_encoding(value)) {
      // The module's own Vary already states the encoding token (alone or
      // among others): the etag filter withdraws the compressor's stamp so
      // the token is not stated a second time.
      ps_request_ctx_t* ctx = ps_get_request_context(r);
      ctx->psol_vary_accept_only = true;
    }

    ngx_table_elt_t* header =
        static_cast<ngx_table_elt_t*>(ngx_list_push(&headers_out->headers));
    if (header == nullptr) {
      return NGX_ERROR;
    }

    header->hash = 1;  // Include this header in the output.
    header->key.data = name.data;
    header->key.len = name.len;
    header->value.data = value.data;
    header->value.len = value.len;

    // Populate the shortcuts to commonly used headers.
    if (STR_EQ_LITERAL(name, "Date")) {
      headers_out->date = header;
    } else if (StringCaseEqual(name_gs, "ETag")) {
      // In any spelling: a recorded file carries the origin's "ETag", the
      // optimization library's own is "Etag".
      // Set the shortcut so nginx can handle conditional requests (304).
      // For .pagespeed. resources, gzip is disabled in the location block
      // so it won't change the ETag.  For a file served in place, nginx's
      // gzip filter makes a strong tag weak; the 304 compares weakly.
      headers_out->etag = header;
    } else if (STR_EQ_LITERAL(name, "Expires")) {
      headers_out->expires = header;
    } else if (STR_EQ_LITERAL(name, "Last-Modified")) {
      headers_out->last_modified = header;
    } else if (STR_EQ_LITERAL(name, "Location")) {
      ps_request_ctx_t* ctx = ps_get_request_context(r);
      if (ctx->location_field_set) {
        headers_out->location = header;
      }
    } else if (STR_EQ_LITERAL(name, "Server")) {
      headers_out->server = header;
    } else if (StringCaseEqual(name_gs, "Content-Length")) {
      int64 len;
      if (pagespeed_headers.FindContentLength(&len)) {
        headers_out->content_length_n = len;
        headers_out->content_length = header;
      }
    } else if (STR_EQ_LITERAL(name, "Content-Encoding")) {
      headers_out->content_encoding = header;
    } else if (STR_EQ_LITERAL(name, "Refresh")) {
      headers_out->refresh = header;
    } else if (STR_EQ_LITERAL(name, "Content-Range")) {
      headers_out->content_range = header;
    } else if (STR_EQ_LITERAL(name, "Accept-Ranges")) {
      headers_out->accept_ranges = header;
    } else if (STR_EQ_LITERAL(name, "WWW-Authenticate")) {
      headers_out->www_authenticate = header;
    }
  }

  if (has_cache_control) {
    char* line = string_piece_to_pool_string(r->pool, cache_control);
    if (line == nullptr || ps_set_cache_control(r, line) != NGX_OK) {
      return NGX_ERROR;
    }
  }
  return NGX_OK;
}

namespace {

struct ps_main_conf_t {
  // The driver factory of this configuration cycle.  The cycle owns it: the
  // first server cleanup of the cycle deletes it (so the worker threads stop
  // before the proxy fetch factories go), and the main conf cleanup deletes
  // it when no server did, as for a cycle that never reached ps_init_module.
  NgxRewriteDriverFactory* driver_factory;
  MessageHandler* handler;
  // Set once this cycle's factory has been deleted.
  bool factory_deleted;
  // How much of the automatic gzip setup this configuration uses, copied
  // when it was read completely (the setter itself is shared by all cycles).
  net_instaweb::NgxGZipSetupMode gzip_mode;
};

struct ps_srv_conf_t {
  // The main conf of the cycle this server belongs to.
  ps_main_conf_t* main_conf;
  // If pagespeed is configured in some server block but not this one our
  // per-request code will be invoked but server context will be null.  In those
  // cases we need to short circuit, not changing anything.  Currently our
  // header filter, body filter, and content handler all do this, but if anyone
  // adds another way for nginx to give us a request to process we need to check
  // there as well.
  NgxServerContext* server_context;
  ProxyFetchFactory* proxy_fetch_factory;
  // Only used while parsing config.  After we merge cfg_s and cfg_m you most
  // likely want cfg_s->server_context->config() as options here will be NULL.
  NgxRewriteOptions* options;
  MessageHandler* handler;
  // The names this server{} block is configured with, copied while the
  // configuration is loaded (ps_merge_srv_conf).  nginx keeps a server
  // block's server_names array in the configuration's TEMPORARY pool, which
  // it destroys once the configuration is loaded, so a request must never
  // read that array: it reads this copy.  Null for a server block without
  // pagespeed options, which answers no request of ours.
  ConfiguredHostNames* host_names;
};

// The `pagespeed gzip` directive of a block; kUnset takes the enclosing
// block's.
enum class PsGZipDirective : std::uint8_t { kUnset, kOn, kOff };

struct ps_loc_conf_t {
  NgxRewriteOptions* options;
  MessageHandler* handler;
  PsGZipDirective gzip;
};

namespace RequestRouting {
enum Response : std::uint8_t {
  kError,
  kStaticContent,
  kInvalidUrl,
  kPagespeedDisabled,
  kBeacon,
  kStatistics,
  kGlobalStatistics,
  kConsole,
  kMessages,
  kAdmin,
  kCachePurge,
  kGlobalAdmin,
  kPagespeedSubrequest,
  kErrorResponse,
  // Opt-in counter (experimental): GET/HEAD
  // /.well-known/webbotauth-counter when the mode is non-off. Off (default) never
  // matches -> the request falls through to normal handling (404).
  kWebBotAuthCounter,
  kResource,
};
}  // namespace RequestRouting

char* ps_main_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf);
char* ps_srv_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf);
char* ps_loc_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf);

// We want NGX_CONF_MULTI for some very old versions:
//   https://github.com/apache/incubator-pagespeed-ngx/commit/66f1b9aa
// but it's gone in recent revisions, so provide a compat #define if needed
#ifndef NGX_CONF_MULTI
#define NGX_CONF_MULTI 0
#endif

// TODO(jud): Verify that all the offsets should be NGX_HTTP_SRV_CONF_OFFSET and
// not NGX_HTTP_LOC_CONF_OFFSET or NGX_HTTP_MAIN_CONF_OFFSET.
ngx_command_t ps_commands[] = {
    {ngx_string("pagespeed"),
     NGX_HTTP_MAIN_CONF | NGX_CONF_TAKE1 | NGX_CONF_MULTI | NGX_CONF_TAKE2 |
         NGX_CONF_TAKE3 | NGX_CONF_TAKE4 | NGX_CONF_TAKE5,
     ps_main_configure, NGX_HTTP_SRV_CONF_OFFSET, 0, nullptr},
    {ngx_string("pagespeed"),
     NGX_HTTP_SRV_CONF | NGX_CONF_TAKE1 | NGX_CONF_MULTI | NGX_CONF_TAKE2 |
         NGX_CONF_TAKE3 | NGX_CONF_TAKE4 | NGX_CONF_TAKE5,
     ps_srv_configure, NGX_HTTP_SRV_CONF_OFFSET, 0, nullptr},

    {ngx_string("pagespeed"),
     NGX_HTTP_LOC_CONF | NGX_HTTP_LIF_CONF | NGX_CONF_TAKE1 | NGX_CONF_MULTI |
         NGX_CONF_TAKE2 | NGX_CONF_TAKE3 | NGX_CONF_TAKE4 | NGX_CONF_TAKE5,
     ps_loc_configure, NGX_HTTP_SRV_CONF_OFFSET, 0, nullptr},

    ngx_null_command};

bool ps_disabled(ps_srv_conf_t* cfg_s) {
  return cfg_s->server_context == nullptr ||
         cfg_s->server_context->config()->unplugged();
}

void ps_ignore_sigpipe() {
  struct sigaction act;
  ngx_memzero(&act, sizeof(act));
  act.sa_handler = SIG_IGN;
  sigemptyset(&act.sa_mask);
  act.sa_flags = 0;
  sigaction(SIGPIPE, &act, nullptr);
}

// Directories ps_init_dir created or found while the worker user was not
// known yet: the `user` directive follows the http block, or there is none
// and nginx picks its default once the configuration is complete.
// ps_give_pending_dirs_to_worker_user gives them away from ps_init_module,
// which runs for a configuration test too.
std::vector<GoogleString>* ps_pending_worker_dirs() {
  static std::vector<GoogleString>* dirs = new std::vector<GoogleString>;
  return dirs;
}

// Given a directory path that pagespeed needs, create it and set permissions so
// the worker can access, but only if needed.
char* ps_init_dir(const StringPiece& directive, const StringPiece& path,
                  ngx_conf_t* cf) {
  if (path.size() == 0 || path[0] != '/') {
    return string_piece_to_pool_string(
        cf->pool, StrCat(directive, " ", path, " must start with a slash"));
  }

  net_instaweb::StdioFileSystem file_system;
  net_instaweb::NullMessageHandler message_handler;
  GoogleString gs_path;
  path.CopyToString(&gs_path);
  if (!file_system.IsDir(gs_path.c_str(), &message_handler).is_true()) {
    if (!file_system.RecursivelyMakeDir(path, &message_handler)) {
      return string_piece_to_pool_string(
          cf->pool, StrCat(directive, " path ", path,
                           " does not exist and could not be created."));
    }
    // Directory created, but may not be readable by the worker processes.
  }

  if (geteuid() != 0) {
    return nullptr;  // We're not root, so we're staying whoever we are.
  }

  // Give the directory to the nginx worker user unless that user owns it
  // already; one configured as a symbolic link is left for the operator.
  ngx_core_conf_t* ccf = reinterpret_cast<ngx_core_conf_t*>(
      ngx_get_conf(cf->cycle->conf_ctx, ngx_core_module));
  CHECK(ccf != nullptr);
  if (ccf->user == static_cast<ngx_uid_t>(NGX_CONF_UNSET_UINT)) {
    ps_pending_worker_dirs()->push_back(gs_path);
    return nullptr;
  }
  GoogleString why;
  switch (net_instaweb::SetOwnerThroughDescriptor(
      gs_path, ccf->user, ccf->group, net_instaweb::OwnerMatch::kUserOnly,
      &why)) {
    case net_instaweb::SetOwnerResult::kDone:
      break;
    case net_instaweb::SetOwnerResult::kSymbolicLink:
      ngx_conf_log_error(
          NGX_LOG_WARN, cf, 0, "%s",
          StrCat(directive, " ", path,
                 " is a symbolic link: not changing its owner; make its "
                 "target writable by the worker user")
              .c_str());
      break;
    case net_instaweb::SetOwnerResult::kFailed:
      return string_piece_to_pool_string(
          cf->pool,
          StrCat(directive, " ", path, " unable to set permissions: ", why));
  }

  return nullptr;
}

// We support interpretation of nginx variables in some configuration settings,
// but we also need to support literal dollar signs in those same settings.
// Nginx has no good solution for this, so we define $dollar to expand to '$',
// which lets people include literal dollar signs if they need them.
ngx_int_t ps_dollar(ngx_http_request_t* r, ngx_http_variable_value_t* v,
                    uintptr_t data) {
  v->valid = 1;
  v->no_cacheable = 0;
  v->not_found = 0;
  v->data = reinterpret_cast<u_char*>(const_cast<char*>("$"));
  v->len = 1;
  return NGX_OK;
}

// Parse the configuration option represented by cf and add it to options,
// creating options if necessary.
char* ps_configure(ngx_conf_t* cf, NgxRewriteOptions** options,
                   MessageHandler* handler,
                   net_instaweb::RewriteOptions::OptionScope option_scope) {
  // args[0] is always "pagespeed"; ignore it.
  ngx_uint_t n_args = cf->args->nelts - 1;

  // In ps_commands we only register 'pagespeed' as taking up to
  // five arguments, so this check should never fire.
  CHECK(n_args <= NGX_PAGESPEED_MAX_ARGS);
  StringPiece args[NGX_PAGESPEED_MAX_ARGS];

  ngx_str_t* value = static_cast<ngx_str_t*>(cf->args->elts);
  ngx_uint_t i;
  for (i = 0; i < n_args; i++) {
    args[i] = str_to_string_piece(value[i + 1]);
  }

  if (n_args == 1) {
    if (StringCaseEqual(args[0], "on")) {
      // safe to call if the setter is disabled
      g_gzip_setter.EnableGZipForLocation(cf);
    } else if (StringCaseEqual(args[0], "off")) {
      g_gzip_setter.SetGZipForLocation(cf, false);
    }
  }
  if (n_args == 2 && StringCaseEqual(args[0], "gzip")) {
    // Also recorded, for a configuration with a gzip directive of its own,
    // where the setter leaves the gzip switch alone.
    ps_loc_conf_t* cfg_l = static_cast<ps_loc_conf_t*>(
        ngx_http_conf_get_module_loc_conf(cf, ngx_pagespeed));
    if (StringCaseEqual(args[1], "on")) {
      cfg_l->gzip = PsGZipDirective::kOn;
      g_gzip_setter.SetGZipForLocation(cf, true);
    } else if (StringCaseEqual(args[1], "off")) {
      cfg_l->gzip = PsGZipDirective::kOff;
      g_gzip_setter.SetGZipForLocation(cf, false);
    } else {
      char* error_message = string_piece_to_pool_string(
          cf->pool, StringPiece("Invalid pagespeed gzip setting"));
      return error_message;
    }
    return NGX_CONF_OK;
  }

  // Some options require the worker process to be able to read and write to
  // a specific directory.  Generally the master process is root while the
  // worker is nobody, so we need to change permissions and create the directory
  // if necessary.
  if (n_args == 2 &&
      (net_instaweb::StringCaseEqual("LogDir", args[0]) ||
       net_instaweb::StringCaseEqual("FileCachePath", args[0]))) {
    char* error_message = ps_init_dir(args[0], args[1], cf);
    if (error_message != nullptr) {
      return error_message;
    }
    // The directory has been prepared, but we haven't actually parsed the
    // directive yet.  That happens below in ParseAndSetOptions().
  }

  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cf->cycle, ngx_pagespeed));
  if (*options == nullptr) {
    *options = new NgxRewriteOptions(cfg_m->driver_factory->thread_system());
  }

  ProcessScriptVariablesMode script_mode =
      dynamic_cast<NgxRewriteDriverFactory*>(cfg_m->driver_factory)
          ->process_script_variables();
  if (script_mode != ProcessScriptVariablesMode::kOff) {
    // To be able to use '$', we map '$ps_dollar' to '$' via a script variable.
    ngx_str_t name = ngx_string("ps_dollar");
    ngx_http_variable_t* var =
        ngx_http_add_variable(cf, &name, NGX_HTTP_VAR_CHANGEABLE);

    if (var == nullptr) {
      return const_cast<char*>(
          "Failed to add global configuration variable for '$ps_dollar'");
    }
    var->get_handler = ps_dollar;
  }

  const char* status = (*options)->ParseAndSetOptions(
      args, n_args, cf->pool, handler, cfg_m->driver_factory, option_scope, cf,
      script_mode);

  // nginx expects us to return a string literal but doesn't mark it const.
  return const_cast<char*>(status);
}

char* ps_main_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf) {
  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
      ngx_http_conf_get_module_srv_conf(cf, ngx_pagespeed));
  return ps_configure(cf, &cfg_s->options, cfg_s->handler,
                      net_instaweb::RewriteOptions::kProcessScopeStrict);
}

char* ps_srv_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf) {
  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
      ngx_http_conf_get_module_srv_conf(cf, ngx_pagespeed));
  return ps_configure(cf, &cfg_s->options, cfg_s->handler,
                      net_instaweb::RewriteOptions::kServerScope);
}

char* ps_loc_configure(ngx_conf_t* cf, ngx_command_t* cmd, void* conf) {
  ps_loc_conf_t* cfg_l = static_cast<ps_loc_conf_t*>(
      ngx_http_conf_get_module_loc_conf(cf, ngx_pagespeed));
  return ps_configure(cf, &cfg_l->options, cfg_l->handler,
                      net_instaweb::RewriteOptions::kConfigFileScope);
}

void ps_cleanup_loc_conf(void* data) {
  ps_loc_conf_t* cfg_l = static_cast<ps_loc_conf_t*>(data);
  delete cfg_l->handler;
  cfg_l->handler = nullptr;
  delete cfg_l->options;
  cfg_l->options = nullptr;
}

// Deletes the cycle's factory once.  `active_driver_factory` is cleared only
// when it points at this very factory, so a cycle that is discarded (a failed
// reload) never untracks the factory of the cycle that is still live.
void ps_delete_cycle_factory(ps_main_conf_t* cfg_m) {
  if (cfg_m->factory_deleted || cfg_m->driver_factory == nullptr) {
    return;
  }
  NgxRewriteDriverFactory* factory = cfg_m->driver_factory;
  if (active_driver_factory == factory) {
    active_driver_factory = nullptr;
  }
  delete factory;
  cfg_m->driver_factory = nullptr;
  cfg_m->factory_deleted = true;
}

void ps_cleanup_srv_conf(void* data) {
  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(data);

  // destroy the factory on the first call, causing all worker threads
  // to be shut down when we destroy any proxy_fetch_factories. This
  // will prevent any queued callbacks to destroyed proxy fetch factories
  // from being executed
  if (cfg_s->main_conf != nullptr && cfg_s->server_context != nullptr) {
    ps_delete_cycle_factory(cfg_s->main_conf);
  }
  if (cfg_s->proxy_fetch_factory != nullptr) {
    delete cfg_s->proxy_fetch_factory;
    cfg_s->proxy_fetch_factory = nullptr;
  }
  delete cfg_s->handler;
  cfg_s->handler = nullptr;
  delete cfg_s->options;
  cfg_s->options = nullptr;
  delete cfg_s->host_names;
  cfg_s->host_names = nullptr;
}

void ps_cleanup_main_conf(void* data) {
  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(data);
  delete cfg_m->handler;
  cfg_m->handler = nullptr;

  // A cycle without a pagespeed server (or one discarded before
  // ps_init_module) still owns the factory it created.
  ps_delete_cycle_factory(cfg_m);
  NgxRewriteDriverFactory::Terminate();
  NgxRewriteOptions::Terminate();
}

template <typename ConfT>
ConfT* ps_create_conf(ngx_conf_t* cf) {
  ConfT* cfg = static_cast<ConfT*>(ngx_pcalloc(cf->pool, sizeof(ConfT)));
  if (cfg == nullptr) {
    return nullptr;
  }
  cfg->handler = new GoogleMessageHandler();
  return cfg;
}

void ps_set_conf_cleanup_handler(ngx_conf_t* cf, void(func)(void*),
                                 void* data) {  // NOLINT
  ngx_pool_cleanup_t* cleanup_m = ngx_pool_cleanup_add(cf->pool, 0);
  if (cleanup_m == nullptr) {
    ngx_conf_log_error(NGX_LOG_ERR, cf, 0,
                       "failed to register a cleanup handler");
  } else {
    cleanup_m->handler = func;
    cleanup_m->data = data;
  }
}

void terminate_process_context() {
  if (active_driver_factory != nullptr) {
    // If we got here, that means we are in the cache loader/manager
    // or did not get a chance to cleanup otherwise.
    delete active_driver_factory;
    active_driver_factory = nullptr;
    NgxBaseFetch::Terminate();
  }
  delete process_context;
  process_context = nullptr;
}

void* ps_create_main_conf(ngx_conf_t* cf) {
  if (!process_context_cleanup_hooked) {
    // Note: InitApr() was removed - APR is no longer used
    atexit(terminate_process_context);
    process_context_cleanup_hooked = true;
  }
  ps_main_conf_t* cfg_m = ps_create_conf<ps_main_conf_t>(cf);
  if (cfg_m == nullptr) {
    return nullptr;
  }
  NgxRewriteOptions::Initialize();
  NgxRewriteDriverFactory::Initialize();
  // A DaemonHtmlCacheIgnoreCookie addition the optimizer library refuses
  // fails the configuration, and nginx -t with it.
  RewriteOptions::SetDaemonHtmlIgnoreCookieCheck(
      &DaemonHtmlCheckIgnoreCookieWithLibrary);

  cfg_m->driver_factory = new NgxRewriteDriverFactory(
      *process_context, new SystemThreadSystem(), "" /* hostname, not used */,
      -1 /* port, not used */);
  // active_driver_factory is not retargeted here: this cycle has not
  // succeeded yet, and the live cycle's factory must stay tracked if it
  // fails.  ps_init_module makes it the active one.
  cfg_m->driver_factory->LoggingInit(ngx_cycle->log, false);
  cfg_m->driver_factory->Init();
  ps_set_conf_cleanup_handler(cf, ps_cleanup_main_conf, cfg_m);
  return cfg_m;
}

void* ps_create_srv_conf(ngx_conf_t* cf) {
  ps_srv_conf_t* cfg_s = ps_create_conf<ps_srv_conf_t>(cf);
  if (cfg_s == nullptr) {
    return nullptr;
  }
  cfg_s->main_conf = static_cast<ps_main_conf_t*>(
      ngx_http_conf_get_module_main_conf(cf, ngx_pagespeed));
  ps_set_conf_cleanup_handler(cf, ps_cleanup_srv_conf, cfg_s);
  return cfg_s;
}

void* ps_create_loc_conf(ngx_conf_t* cf) {
  ps_loc_conf_t* cfg_l = ps_create_conf<ps_loc_conf_t>(cf);
  if (cfg_l == nullptr) {
    return nullptr;
  }
  ps_set_conf_cleanup_handler(cf, ps_cleanup_loc_conf, cfg_l);
  return cfg_l;
}

// nginx has hierarchical configuration.  It maintains configurations at many
// levels.  At various points it needs to merge configurations from different
// levels, and then it calls this.  First it creates the configuration at the
// new level, parsing any pagespeed directives, then it merges in the
// configuration from the level above.  This function should merge the parent
// configuration into the child.  It's more complex than options->Merge() both
// because of the cases where the parent or child didn't have any pagespeed
// directives and because merging is order-dependent in the opposite way we'd
// like.
void ps_merge_options(NgxRewriteOptions* parent_options,
                      NgxRewriteOptions** child_options) {
  if (parent_options == nullptr) {
    // Nothing to do.
  } else if (*child_options == nullptr) {
    *child_options = parent_options->Clone();
  } else {  // Both non-null.
    // Unfortunately, merging configuration options is order dependent.  We'd
    // like to just do (*child_options)->Merge(*parent_options)
    // but then if we had:
    //    pagespeed RewriteLevel PassThrough
    //    server {
    //       pagespeed RewriteLevel CoreFilters
    //    }
    // it would always be stuck on PassThrough.
    NgxRewriteOptions* child_specific_options = *child_options;
    *child_options = parent_options->Clone();
    (*child_options)->Merge(*child_specific_options);

    if (child_specific_options->clear_inherited_scripts()) {
      // We don't want to inherit any inherited script lines from the parent
      // options here, so we just stick to the child specific ones.
      child_specific_options->CopyScriptLinesTo(*child_options);
    } else {
      // We append the child specific script lines to the parent's script lines
      // so we preserve the order in which they will be executed at request time
      child_specific_options->AppendScriptLinesTo(*child_options);
    }
    delete child_specific_options;
  }
}

namespace {

int times_ps_merge_srv_conf_called = 0;

// The names a server{} block is configured with: its server_name -- nginx's
// own primary name, a leading "." already dropped, a regular expression's
// "~" put back -- and every server_names entry that is not a regular
// expression, as written.  Wildcard and placeholder ("_") entries are passed
// as they are; VouchedServeHost never treats them as exact names.
//
// CONFIGURATION TIME ONLY.  cscf->server_names lives in the configuration's
// temporary pool (ngx_http_core_create_srv_conf), which nginx destroys when
// the configuration has been loaded; at request time the array points at
// freed memory.  The names are therefore copied here, once per server block,
// and requests read the copy (NgxConfiguredHostNames).
ConfiguredHostNames NgxCollectConfiguredHostNames(
    const ngx_http_core_srv_conf_t* cscf) {
  ConfiguredHostNames names;
  if (cscf == nullptr) {
    return names;
  }
  names.primary = str_to_string_piece(cscf->server_name).as_string();
  const ngx_http_server_name_t* server_names =
      static_cast<const ngx_http_server_name_t*>(cscf->server_names.elts);
  for (ngx_uint_t i = 0; i < cscf->server_names.nelts; ++i) {
    // nginx stores a regular-expression entry WITHOUT its "~": the stored
    // text is a pattern that can look like a host name, never a name, so
    // it is not passed at all.
#if (NGX_PCRE)
    if (server_names[i].regex != nullptr) {
      continue;
    }
#endif
    names.aliases.push_back(
        str_to_string_piece(server_names[i].name).as_string());
  }
  return names;
}

// What a server{} block is, for its cache keyspace.  Names come from
// server_names only, so patterns count and the machine's own name never does.
// CONFIGURATION TIME ONLY: both lists live in the configuration's temporary
// pool.  The core module keeps no list of a block's addresses; each address
// lists its blocks instead.
SiteIdentity NgxCollectSiteIdentity(ngx_conf_t* cf,
                                    const ngx_http_core_srv_conf_t* cscf) {
  SiteIdentity identity;
  const ngx_http_server_name_t* server_names =
      static_cast<const ngx_http_server_name_t*>(cscf->server_names.elts);
  for (ngx_uint_t i = 0; i < cscf->server_names.nelts; ++i) {
    GoogleString name = str_to_string_piece(server_names[i].name).as_string();
#if (NGX_PCRE)
    // nginx stores a regular-expression entry without its "~".
    if (server_names[i].regex != nullptr) {
      name.insert(0, "~");
    }
#endif
    identity.names.push_back(name);
  }

  const ngx_http_core_main_conf_t* cmcf =
      static_cast<ngx_http_core_main_conf_t*>(
          ngx_http_conf_get_module_main_conf(cf, ngx_http_core_module));
  if (cmcf->ports == nullptr) {
    return identity;
  }
  const ngx_http_conf_port_t* ports =
      static_cast<const ngx_http_conf_port_t*>(cmcf->ports->elts);
  for (ngx_uint_t p = 0; p < cmcf->ports->nelts; ++p) {
    const ngx_http_conf_addr_t* addrs =
        static_cast<const ngx_http_conf_addr_t*>(ports[p].addrs.elts);
    for (ngx_uint_t a = 0; a < ports[p].addrs.nelts; ++a) {
      ngx_http_core_srv_conf_t* const* servers =
          static_cast<ngx_http_core_srv_conf_t* const*>(addrs[a].servers.elts);
      for (ngx_uint_t s = 0; s < addrs[a].servers.nelts; ++s) {
        if (servers[s] == cscf) {
          u_char text[NGX_SOCKADDR_STRLEN];
          // From the address itself: opt.addr_text spellings depend on how
          // the listen directive was written.
          size_t len =
              ngx_sock_ntop(addrs[a].opt.sockaddr, addrs[a].opt.socklen, text,
                            sizeof(text), 1 /* port */);
          identity.listen_addresses.push_back(
              GoogleString(reinterpret_cast<const char*>(text), len));
          break;
        }
      }
    }
  }
  return identity;
}

}  // namespace

// Called exactly once per server block to merge the main configuration with the
// configuration for this server.
char* ps_merge_srv_conf(ngx_conf_t* cf, void* parent, void* child) {
  times_ps_merge_srv_conf_called += 1;

  ps_srv_conf_t* parent_cfg_s = static_cast<ps_srv_conf_t*>(parent);
  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(child);

  const bool sets_own_fragment =
      cfg_s->options != nullptr && !cfg_s->options->cache_fragment().empty();

  // A server block that sets any DaemonHtmlCachePolicy rule replaces the
  // http block's rules: said once, a warning when an inherited off rule no
  // longer applies.
  if (parent_cfg_s->options != nullptr && cfg_s->options != nullptr) {
    GoogleString note;
    bool warning = false;
    const ngx_http_core_srv_conf_t* core =
        static_cast<ngx_http_core_srv_conf_t*>(
            ngx_http_conf_get_module_srv_conf(cf, ngx_http_core_module));
    const GoogleString name(
        reinterpret_cast<const char*>(core->server_name.data),
        core->server_name.len);
    if (DaemonHtmlPolicyMergeNote(
            parent_cfg_s->options->daemon_html_cache_policy(),
            cfg_s->options->daemon_html_cache_policy(),
            cfg_s->options->daemon_html_cache_policy_was_set(),
            StrCat("server \"", name, "\""), "the http block", &note,
            &warning)) {
      ngx_conf_log_error(warning ? NGX_LOG_WARN : NGX_LOG_INFO, cf, 0, "%s",
                         note.c_str());
    }
  }

  ps_merge_options(parent_cfg_s->options, &cfg_s->options);

  if (cfg_s->options == nullptr) {
    return NGX_CONF_OK;  // No pagespeed options; don't do anything.
  }

  // ServerContext needs a hostname and port, but I don't see how to get this
  // and it ignores that a server can have multiple names and ports.  Because
  // the server context only needs them to make a unique identifier and to make
  // debugging easier, substitute our own unique identifier.
  // TODO(jefftk): either figure out how to get a hostname and port for this
  // server block or change ServerContext not to ask for them.
  int dummy_port = -times_ps_merge_srv_conf_called;

  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_conf_get_module_main_conf(cf, ngx_pagespeed));
  cfg_m->driver_factory->SetMainConf(parent_cfg_s->options);
  cfg_s->server_context =
      cfg_m->driver_factory->MakeNgxServerContext("dummy_hostname", dummy_port);

  // Copy this server block's names now, while nginx's own list of them is
  // still alive (see NgxCollectConfiguredHostNames).  The core module's
  // merge has already run for this block, so its primary name is settled.
  delete cfg_s->host_names;
  cfg_s->host_names = new ConfiguredHostNames(
      NgxCollectConfiguredHostNames(static_cast<ngx_http_core_srv_conf_t*>(
          ngx_http_conf_get_module_srv_conf(cf, ngx_http_core_module))));

#if (NGX_HTTP_V2)
  // Save the variable index of the "http2" variable, so we can use it
  // at request time to lookup whether that's on. We do this conditionally
  // since NGINX will complain to the user (at [emerg] level!) if it doesn't
  // know about it.
  ngx_str_t name = ngx_string("http2");
  cfg_s->server_context->set_ngx_http2_variable_index(
      ngx_http_get_variable_index(cf, &name));
#endif

  // The server context sets some options when we call global_options(). So
  // let it do that, then merge in options we got from the config file.
  // Once we do that we're done with cfg_s->options.
  cfg_s->server_context->global_options()->Merge(*cfg_s->options);
  cfg_s->server_context->set_server_wide_block_purges(
      parent_cfg_s->options != nullptr ? parent_cfg_s->options->block_purges()
                                       : PurgeFacts::Setting());
  NgxRewriteOptions* ngx_options =
      dynamic_cast<NgxRewriteOptions*>(cfg_s->server_context->global_options());
  cfg_s->options->CopyScriptLinesTo(ngx_options);
  delete cfg_s->options;
  cfg_s->options = nullptr;

  // A block without a CacheFragment gets its own keyspace.  The value is
  // withheld from the options payload, so the log is where it can be read.
  // Locations rebase on these options, so they inherit it.
  ngx_http_core_srv_conf_t* cscf = static_cast<ngx_http_core_srv_conf_t*>(
      ngx_http_conf_get_module_srv_conf(cf, ngx_http_core_module));
  if (ngx_options->cache_fragment().empty()) {
    ngx_options->set_cache_fragment(
        DeriveSiteCacheFragment(NgxCollectSiteIdentity(cf, cscf)));
    ngx_conf_log_error(NGX_LOG_NOTICE, cf, 0,
                       "pagespeed: server \"%V\" uses cache fragment %s",
                       &cscf->server_name,
                       ngx_options->cache_fragment().c_str());
  } else if (!sets_own_fragment) {
    ngx_conf_log_error(
        NGX_LOG_WARN, cf, 0,
        "pagespeed: server \"%V\" inherits CacheFragment from the http block "
        "and shares cache entries with every server that does; set one in "
        "the server block, or remove it, to separate them",
        &cscf->server_name);
  }

  SystemServerContext::ConfiguredSite site;
  site.names = *cfg_s->host_names;
  for (const GoogleString& address :
       NgxCollectSiteIdentity(cf, cscf).listen_addresses) {
    // "address:port"; a Unix socket has no port.
    int port = 0;
    const size_t colon = address.rfind(':');
    if (colon != GoogleString::npos &&
        StringToInt(address.substr(colon + 1), &port) && port > 0) {
      site.ports.push_back(port);
    }
  }
  cfg_s->server_context->AddConfiguredSite(site);

  if (!cfg_s->server_context->global_options()->unplugged()) {
    // Validate FileCachePath
    GoogleMessageHandler handler;
    const char* file_cache_path =
        cfg_s->server_context->config()->file_cache_path().c_str();
    if (file_cache_path[0] == '\0') {
      if (!cfg_s->server_context->global_options()->standby()) {
        return const_cast<char*>("FileCachePath must be set");
      } else {
        return const_cast<char*>("FileCachePath must be set, even for standby");
      }
    } else if (!cfg_m->driver_factory->file_system()
                    ->IsDir(file_cache_path, &handler)
                    .is_true()) {
      return const_cast<char*>(
          "FileCachePath must be an nginx-writeable directory");
    }
  }

  return NGX_CONF_OK;
}

char* ps_merge_loc_conf(ngx_conf_t* cf, void* parent, void* child) {
  ps_loc_conf_t* cfg_l = static_cast<ps_loc_conf_t*>(child);
  ps_loc_conf_t* parent_cfg_l = static_cast<ps_loc_conf_t*>(parent);

  if (cfg_l->gzip == PsGZipDirective::kUnset) {
    cfg_l->gzip = parent_cfg_l->gzip;
  }

  if (cfg_l->options == nullptr) {
    // No pagespeed directives in this block.  nginx calls us with the
    // enclosing location's conf as the parent for a nested location and for
    // an "if" or "limit_except" block inside a location: those are pretend
    // locations on the enclosing location's list (ngx_http_rewrite_if,
    // ngx_http_core_limit_except).  For a top-level location the parent is
    // the server's loc conf, which never holds pagespeed options, since
    // server-level directives land in the srv conf (ps_srv_configure) and
    // ps_merge_srv_conf moves them into the server context before locations
    // merge.  So a parent with options is always an enclosing location, and
    // a block without directives of its own inherits its settings.  Without
    // this the block would fall back to the server-level options and
    // silently lose what the enclosing location configured.
    if (parent_cfg_l->options != nullptr) {
      cfg_l->options = parent_cfg_l->options->Clone();
    }
    return NGX_CONF_OK;
  }

  // This block has its own pagespeed directives, and is nested inside a block
  // that also has some.  Rebase our options off of the ones defined in the
  // parent block, so this block's own directives win.
  if (parent_cfg_l->options != nullptr) {
    ps_merge_options(parent_cfg_l->options, &cfg_l->options);
    return NGX_CONF_OK;
  }

  // Pagespeed options are defined in this location block and its parent block
  // defines none, so the nearest settings above are the server's.  Base our
  // options off of those in the server block.

  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
      ngx_http_conf_get_module_srv_conf(cf, ngx_pagespeed));

  if (ps_disabled(cfg_s)) {
    // Pagespeed options cannot be defined only in location blocks.  There must
    // be at least a single "pagespeed off" in the main block or a server
    // block.
    return NGX_CONF_OK;
  }

  // If we get here we have parent options ("global options") from cfg_s, child
  // options ("directory specific options") from cfg_l, and no options from
  // parent_cfg_l.  Rebase the directory specific options on the global options.
  ps_merge_options(cfg_s->server_context->config(), &cfg_l->options);

  return NGX_CONF_OK;
}

// _ef_ is a shorthand for ETag Filter
ngx_http_output_header_filter_pt ngx_http_ef_next_header_filter;

bool ps_is_https(ngx_http_request_t* r) {
  // Based on ngx_http_variable_scheme.
#if (NGX_HTTP_SSL)
  return r->connection->ssl;
#endif
  return false;
}

int ps_determine_port(ngx_http_request_t* r) {
  // Return -1 if the port isn't specified, the port number otherwise.
  //
  // If a Host header was provided, get the host from that.  Otherwise fall back
  // to the local port of the incoming connection.

  int port = -1;
  ngx_table_elt_t* host = r->headers_in.host;

  if (host != nullptr) {
    // Host headers can look like:
    //
    //   www.example.com        // normal
    //   www.example.com:8080   // port specified
    //   127.0.0.1              // IPv4
    //   127.0.0.1:8080         // IPv4 with port
    //   [::1]                  // IPv6
    //   [::1]:8080             // IPv6 with port
    //
    // The IPv6 ones are the annoying ones, but the square brackets allow us to
    // disambiguate.  To find the port number, we can say:
    //
    //   1) Take the text after the final colon.
    //   2) If all of those characters are digits, that's your port number
    //
    // In the case of a plain IPv6 address with no port number, the text after
    // the final colon will include a ']', so we'll stop processing.

    StringPiece host_str = str_to_string_piece(host->value);
    size_t colon_index = host_str.rfind(":");
    if (colon_index == host_str.npos) {
      return -1;
    }
    // Strip everything up to and including the final colon.
    host_str.remove_prefix(colon_index + 1);

    bool ok = StringToInt(host_str, &port);
    if (!ok) {
      // Might be malformed port, or just IPv6 with no port specified.
      return -1;
    }

    return port;
  }

  // Based on ngx_http_variable_server_port.
#if (NGX_HAVE_INET6)
  if (r->connection->local_sockaddr->sa_family == AF_INET6) {
    port = ntohs(
        reinterpret_cast<struct sockaddr_in6*>(r->connection->local_sockaddr)
            ->sin6_port);
  }
#endif
  if (port == -1 /* still need port */) {
    port = ntohs(
        reinterpret_cast<struct sockaddr_in*>(r->connection->local_sockaddr)
            ->sin_port);
  }

  return port;
}
}  // namespace

StringPiece ps_determine_host(ngx_http_request_t* r) {
  StringPiece host = str_to_string_piece(r->headers_in.server);
  if (host.size() == 0) {
    // If host is unspecified, perhaps because of a pure HTTP 1.0 "GET /path",
    // fall back to server IP address.  Based on ngx_http_variable_server_addr.
    // The buffer must come from r->pool, not the stack: callers read the
    // returned StringPiece after this frame is gone.
    ngx_str_t s;
    u_char* addr =
        static_cast<u_char*>(ngx_pnalloc(r->pool, NGX_SOCKADDR_STRLEN));
    if (addr == nullptr) {
      return host;
    }
    s.len = NGX_SOCKADDR_STRLEN;
    s.data = addr;
    ngx_int_t rc = ngx_connection_local_sockaddr(r->connection, &s, 0);
    if (rc != NGX_OK) {
      s.len = 0;
    }
    host = str_to_string_piece(s);
  }
  return host;
}

// ---------------------------------------------------------------------------
// DaemonHtmlCache serve-variants: the HTML cache engine on nginx.
//
// STORE.  The store view is the origin's header lines at the first header
// filter (ps_origin_caching_header_filter), before nginx's headers filter
// (expires, add_header) or any third-party header filter ran, the
// refusal-class lines taken from an upstream's own lines so
// proxy_hide_header cannot hide them; the stored header block comes from
// that view.  The final view is the response at the input of the module's
// HTML filter (ps_html_rewrite_header_filter), the position the report has
// always read; the body is tapped at the same filter's input.  The engine's
// blocking work goes to the record arm's sequence (ngx_daemon_html.h).
//
// SERVE.  ps_daemon_html_serve, in the module's content-phase handler
// (PRECONTENT from nginx 1.13.4, after every access phase), ahead of the
// in-place gate.  A Markdown answer is composed in the content phase and then
// enforced twice on its way down the header filter chain: by the module's
// fix-headers filter, which runs after nginx's headers filter, and finally by
// the etag filter, the module's last header filter, after the compressors
// (ps_daemon_html_enforce_markdown).

// The port a recording stores through: only its blocking work is used.
class NgxDaemonHtmlStorePort : public DaemonHtmlPort {
 public:
  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& /*result*/,
                               bool /*head*/) override {
    return false;
  }
  void MarkNoCompress() override {}
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override {
    // Without a runner (no record pool in this process) the commit is
    // dropped here, and what it owns with it.
    if (g_daemon_html_store_runner != nullptr) {
      g_daemon_html_store_runner->RunBlocking(std::move(commit));
    }
  }
  // The rule the store decision matched, for $pagespeed_html_cache_rule: a
  // request no lookup saw (a plain one under serve-variants) still names
  // the rule that refused its store.
  void NoteHtmlCacheRule(const GoogleString& rule) override {
    if (note_rule) note_rule(rule);
  }
  // Set where the recording starts, which writes the request's slot.
  std::function<void(const GoogleString&)> note_rule;
};

namespace {
// A serve parked for its reads (defined with the serve point below).
struct PsDaemonHtmlServeWait;
}  // namespace

struct PsDaemonHtmlRequest {
  // The origin's lines at the first header filter (the store view).
  bool has_origin_lines = false;
  DaemonHtmlHeaderLines origin_lines;
  // The upstream sent a caching line, perhaps one nginx hides
  // (DaemonHtmlUpstreamSentCachingLine).
  bool upstream_caching_line = false;
  // Outlives the recording, which borrows it.
  NgxDaemonHtmlStorePort store_port;
  // The Markdown answer this response carries, once the engine had it sent:
  // the header filters enforce exactly its header set.
  bool markdown = false;
  DaemonHtmlServeResult answer;
  DaemonHtmlEngine* engine = nullptr;
  // The never-sent Content-Encoding entry that keeps the compressors off
  // this response (see ps_daemon_html_mark_no_compress); for a coded copy,
  // the answer's own Content-Encoding line, which is sent.
  ngx_table_elt_t* no_compress = nullptr;
  bool no_compress_coded = false;
  // A coded answer replaced by its plain copy, because a body filter would
  // rewrite the coded bytes (ps_daemon_html_final_enforcement).
  bool coded_fallback = false;
  bool conflict_noted = false;
  // serve-cached-html: the cache answered this request with its stored page
  // (the hit's mark).  Nothing is recorded for it -- no store view, no final
  // view, no in-place recorder -- and its facts carry served_from_cache, so
  // the engine refuses a recording that starts anyway.
  bool served_from_cache = false;
  // The serve point's progress on this request (ps_daemon_html_serve).
  enum class Serve {
    kNone,     // not evaluated yet
    kWaiting,  // parked: its reads are on the serve-read queue
    kReady,    // the reads are done: the next pass through the serve point
               // decides (serve_wait is owned here)
    kDone,     // decided: answered, or left to the server
  };
  Serve serve = Serve::kNone;
  // The parked serve while kWaiting (owned by the read in flight) or kReady.
  PsDaemonHtmlServeWait* serve_wait = nullptr;
};

// External-linkage accessor, defined here (OUTSIDE the anonymous namespace
// below) so other translation units -- the Web-Bot-Auth glue in
// ngx_webbotauth_handler.cc -- can link against it. Mirrors the file-local
// ps_get_srv_config lookup but must NOT live in the anonymous namespace, or the
// dynamic module .so would dlopen with an undefined ps_get_server_context.
NgxServerContext* ps_get_server_context(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
      ngx_http_get_module_srv_conf(r, ngx_pagespeed));
  if (cfg_s == nullptr) {
    return nullptr;
  }
  return cfg_s->server_context;
}

namespace {

GoogleString ps_determine_url(ngx_http_request_t* r) {
  int port = ps_determine_port(r);
  GoogleString port_string;
  if ((ps_is_https(r) && (port == 443 || port == -1)) ||
      (!ps_is_https(r) && (port == 80 || port == -1))) {
    // No port specifier needed for requests on default ports.
    port_string = "";
  } else {
    port_string = StrCat(":", IntegerToString(port));
  }

  StringPiece host = ps_determine_host(r);

  return StrCat(ps_is_https(r) ? "https://" : "http://", host, port_string,
                str_to_string_piece(r->unparsed_uri));
}

// True when the Host header names r->headers_in.server, the host of the
// module's URL (InPlaceHostHeaderAgrees, unit-tested).
bool ps_in_place_host_header_agrees(ngx_http_request_t* r) {
  if (r->headers_in.host != nullptr) {
    return InPlaceHostHeaderAgrees(
        str_to_string_piece(r->headers_in.host->value),
        str_to_string_piece(r->headers_in.server));
  }
  // No Host header: agrees from HTTP/2 on (:authority), and before that
  // when the request line names no host either.
  return r->http_version >= NGX_HTTP_VERSION_20 ||
         r->headers_in.server.len == 0;
}

// In-place optimization keys its lookups and recordings on the URL the
// module parsed from the request line; the server selected the location,
// applied its access rules and chooses the response on its own reading of
// that line.  An entry is only right when both readings name the same
// resource, so a request they read differently is left to the server as it
// is: no lookup, no recording.  Decided in InPlaceUrlAgrees (unit-tested)
// from the server's normalized URI and the host the module built its URL
// from, against the path and host of the URL it parsed, with the server
// block's merge_slashes setting.  And the request line must already spell
// the path the way the module keys it (InPlaceRawPathIsCanonical): nginx
// forwards the request line as sent to a proxy_pass origin without a URI
// part, so two spellings of one key could be answered differently there.
// The server's query must also still be the one sent: a rewrite can give
// the request another query, chosen from a request header, and keep its
// path.
bool ps_in_place_url_agrees(ngx_http_request_t* r, const GoogleUrl& url) {
  const ngx_http_core_srv_conf_t* cscf = static_cast<ngx_http_core_srv_conf_t*>(
      ngx_http_get_module_srv_conf(r, ngx_http_core_module));
  const StringPiece target = str_to_string_piece(r->unparsed_uri);
  const size_t query_start = target.find('?');
  const StringPiece sent_query = query_start == StringPiece::npos
                                     ? StringPiece()
                                     : target.substr(query_start + 1);
  if (InPlaceUrlAgrees(str_to_string_piece(r->uri), ps_determine_host(r),
                       url.PathSansQuery(), url.Host(),
                       cscf->merge_slashes != 0) &&
      InPlaceRawPathIsCanonical(target, url.PathSansQuery()) &&
      str_to_string_piece(r->args) == sent_query) {
    return true;
  }
  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "ps in-place left to the server, the server and the module "
                 "read the request differently: %V",
                 &r->uri);
  return false;
}

// we are still at pagespeed phase
ngx_int_t ps_decline_request(ngx_http_request_t* r) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  CHECK(ctx != nullptr);

  ctx->driver->Cleanup();
  ctx->driver = nullptr;
  ctx->location_field_set = false;
  ctx->psol_vary_accept_only = false;

  // re init ctx
  ctx->html_rewrite = true;
  ctx->in_place = false;
  ps_release_base_fetch(ctx);
  ps_set_buffered(r, false);

  r->count++;
  r->phase_handler++;

  //restore read_event_handler to what it was in ps_async_wait_response
  r->read_event_handler = ngx_http_block_reading;
  r->write_event_handler = ngx_http_core_run_phases;
  ngx_http_core_run_phases(r);
  // The posted requests are left to the caller.  This function is reached
  // only from NgxBaseFetch::ReadCallback(), which still uses r after it
  // returns and runs them itself once it is done with it.  When the phases
  // above ended the request -- the client is gone and writing the response
  // failed -- the posted list holds nginx's terminate handler, which frees r
  // whatever its count is; running it here would hand the caller a freed
  // request.
  return NGX_DONE;
}

ngx_int_t ps_async_wait_response(ngx_http_request_t* r) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  CHECK(ctx != nullptr);

  r->count++;
  // While we wait for PSOL to complete an async operation, there is a chance
  // that the underlying connection gets closed,  or a http/2 RST_STREAM is
  // received before the async operation completes. In that case we don't want
  // to continue processing this flow. So we override the requests's read event
  // handler with one that will make nginx abort request processing and execute
  // our cleanup handlers instead of resuming request processing.
  r->read_event_handler = ngx_http_test_reading;
  r->write_event_handler = ngx_http_request_empty_handler;
  ps_set_buffered(r, true);
  // We don't need to add a timer here, as it will be set by nginx.
  return NGX_DONE;
}

// Populate cfg_* with configuration information for this request.
// Thin wrappers around ngx_http_get_module_*_conf and cast.
ps_srv_conf_t* ps_get_srv_config(ngx_http_request_t* r) {
  return static_cast<ps_srv_conf_t*>(
      ngx_http_get_module_srv_conf(r, ngx_pagespeed));
}

ps_loc_conf_t* ps_get_loc_config(ngx_http_request_t* r) {
  return static_cast<ps_loc_conf_t*>(
      ngx_http_get_module_loc_conf(r, ngx_pagespeed));
}

RewriteOptions* ps_determine_remote_options(ps_srv_conf_t* cfg_s) {
  if (!cfg_s || !cfg_s->server_context ||
      !cfg_s->server_context->global_options()) {
    return nullptr;
  }
  NgxServerContext* server_context = cfg_s->server_context;
  if (!server_context->global_options()->remote_configuration_url().empty()) {
    RewriteOptions* remote_options = server_context->global_options()->Clone();
    // With the native fetcher a remote configuration fetch only makes
    // progress on the nginx event loop, which is the very thread the wait in
    // GetRemoteOptions below blocks: every expired cache entry would stall
    // this worker for the full timeout and still not apply the
    // configuration.  Don't wait in that case.  The HTTP cache answers
    // synchronously, so a cached copy is still applied, and the refresh
    // completes on the free event loop for later requests.  A non-blocking
    // cache backend (external memcached or redis) keeps the configured
    // wait, because a timeout of 0 would never apply even a cached copy.
    if (server_context->ngx_rewrite_driver_factory()->use_native_fetcher() &&
        server_context->http_cache() != nullptr &&
        server_context->http_cache()->cache()->IsBlocking()) {
      remote_options->set_remote_configuration_timeout_ms(0);
    }
    // This fetch is blocking for up to remote_configuration_timeout_ms ms.
    server_context->GetRemoteOptions(remote_options, false);
    return remote_options;
  }
  return nullptr;
}

// Whether the module is on in the configuration of the request's location: the
// server block, its remote configuration (`remote_options`, null if it has
// none) and the location itself.
bool ps_enabled_for_location(ngx_http_request_t* r,
                             const RewriteOptions* remote_options) {
  const RewriteOptions* location_options = ps_get_loc_config(r)->options;
  if (remote_options != nullptr && location_options != nullptr) {
    std::unique_ptr<RewriteOptions> merged(remote_options->Clone());
    merged->Merge(*location_options);
    return merged->enabled();
  }
  if (remote_options != nullptr) {
    return remote_options->enabled();
  }
  if (location_options != nullptr) {
    return location_options->enabled();
  }
  return ps_get_srv_config(r)->server_context->global_options()->enabled();
}

// The option scan in GetQueryOptions() strips the option headers it applied
// (PageSpeed, ModPagespeed, PageSpeedFilters, ...) from `scanned`, the copy
// copy_response_headers_from_ngx() made of r->headers_out, and never touches
// r->headers_out itself.  Mark every live r->headers_out entry that no longer
// has a name/value counterpart in `scanned` as unset (hash = 0), so the
// shared scanner alone decides what is stripped.  Only names the scanner can
// strip are eligible; no other header is touched.
void ps_remove_stripped_option_headers(ngx_http_request_t* r,
                                       int num_attributes_before_scan,
                                       const ResponseHeaders& scanned) {
  if (scanned.NumAttributes() >= num_attributes_before_scan) {
    return;  // Nothing was stripped.
  }
  std::vector<bool> matched(scanned.NumAttributes(), false);
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash == 0) {
      continue;
    }
    const StringPiece name = str_to_string_piece(header->key);
    if (!RewriteQuery::HeaderMightBeCustomOption(name)) {
      continue;
    }
    const StringPiece value = str_to_string_piece(header->value);
    bool kept = false;
    for (int i = 0, n = scanned.NumAttributes(); i < n; ++i) {
      if (!matched[i] && StringCaseEqual(scanned.Name(i), name) &&
          scanned.Value(i) == value) {
        matched[i] = true;
        kept = true;
        break;
      }
    }
    if (!kept) {
      // Response headers with hash of 0 are excluded from the response.
      header->hash = 0;
    }
  }
}

// An origin may send the RequestOptionOverride token in its response to have
// its own option headers honoured.  The token is a credential: the option
// scan drops it from the responses it reads, and this drops it from every
// response, including the ones that are never scanned.
void ps_remove_option_override_token(ngx_http_request_t* r) {
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash != 0 && RewriteQuery::IsRequestOptionOverrideName(
                                 str_to_string_piece(header->key))) {
      // Response headers with hash of 0 are excluded from the response.
      header->hash = 0;
    }
  }
}

// Wrapper around GetQueryOptions()
RewriteOptions* ps_determine_request_options(
    ngx_http_request_t* r,
    const RewriteOptions* domain_options, /* may be null */
    RequestHeaders* request_headers, ResponseHeaders* response_headers,
    const RequestContextPtr& request_context, ps_srv_conf_t* cfg_s,
    GoogleUrl* url, GoogleString* pagespeed_query_params,
    GoogleString* pagespeed_option_cookies) {
  // Sets option from request headers and url.
  RewriteQuery rewrite_query;
  const int num_response_attributes = response_headers->NumAttributes();
  const bool parsed = cfg_s->server_context->GetQueryOptions(
      request_context, domain_options, url, request_headers, response_headers,
      &rewrite_query);
  // The scan stripped the option headers from the in-memory copy only; drop
  // them from the response itself too, before any caller returns early.
  ps_remove_stripped_option_headers(r, num_response_attributes,
                                    *response_headers);
  if (!parsed) {
    // Failed to parse query params or request headers.  Treat this as if there
    // were no query params given.
    ngx_log_error(NGX_LOG_INFO, r->connection->log, 0,
                  "ps_determine_request_options: parsing headers or query "
                  "params failed.");
    return nullptr;
  }

  *pagespeed_query_params =
      rewrite_query.pagespeed_query_params().ToEscapedString();
  *pagespeed_option_cookies =
      rewrite_query.pagespeed_option_cookies().ToEscapedString();

  // Will be NULL if there aren't any options set with query params or in
  // headers.
  return rewrite_query.ReleaseOptions();
}

// Check whether this visitor is already in an experiment.  If they're not,
// classify them into one by setting a cookie.  Then set options appropriately
// for their experiment.
//
// See InstawebContext::SetExperimentStateAndCookie()
// Defined with the HTML cache's serve point below.
bool ps_daemon_html_serve_resumes(const ps_request_ctx_t* ctx);

bool ps_set_experiment_state_and_cookie(ngx_http_request_t* r,
                                        RequestHeaders* request_headers,
                                        RewriteOptions* options,
                                        const StringPiece& host) {
  CHECK(options->running_experiment());
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  bool need_cookie =
      cfg_s->server_context->experiment_matcher()->ClassifyIntoExperiment(
          *request_headers, *cfg_s->server_context->user_agent_matcher(),
          options);
  // A request that resumes after the HTML cache's serve reads passes here
  // twice: its cookie is set once.
  bool cookie_set = false;
  if (need_cookie && ps_daemon_html_serve_resumes(ps_get_request_context(r))) {
    NgxListIterator it(&(r->headers_out.headers.part));
    for (ngx_table_elt_t* h = it.Next(); h != nullptr; h = it.Next()) {
      if (h->hash != 0 && STR_CASE_EQ_LITERAL(h->key, "Set-Cookie") &&
          str_to_string_piece(h->value).starts_with(
              StrCat(experiment::kExperimentCookie, "="))) {
        cookie_set = true;
      }
    }
  }
  if (need_cookie && !cookie_set && host.length() > 0) {
    PosixTimer timer;
    int64 time_now_ms = timer.NowMs();
    int64 expiration_time_ms =
        (time_now_ms + options->experiment_cookie_duration_ms());

    // TODO(jefftk): refactor SetExperimentCookie to expose the value we want to
    // set on the cookie.
    int state = options->experiment_id();
    GoogleString expires;
    ConvertTimeToString(expiration_time_ms, &expires);
    GoogleString value = absl::StrFormat(
        "%s=%s; Expires=%s; Domain=.%s; Path=/", experiment::kExperimentCookie,
        experiment::ExperimentStateToCookieString(state).c_str(),
        expires.c_str(), host.as_string().c_str());

    // Set the PagespeedExperiment cookie.
    ngx_table_elt_t* cookie =
        static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
    if (cookie == nullptr) {
      return false;
    }
    cookie->hash = 1;  // Include this header in the response.

    ngx_str_set(&cookie->key, "Set-Cookie");
    // It's not safe to use value.c_str here because cookie header only keeps a
    // pointer to the string data.
    cookie->value.data =
        reinterpret_cast<u_char*>(string_piece_to_pool_string(r->pool, value));
    cookie->value.len = value.size();
  }
  return true;
}

// There are many sources of options:
//  - the request (query parameters, headers, and cookies)
//  - location block
//  - global server options
//  - experiment framework
// Consider them all, returning appropriate options for this request, of which
// the caller takes ownership.  If the only applicable options are global,
// set options to NULL so we can use server_context->global_options().
// On failure every copy made here is freed and *options is NULL: the caller
// serves the request without optimization and takes ownership of nothing.
bool ps_determine_options(
    ngx_http_request_t* r, RequestHeaders* request_headers,
    ResponseHeaders* response_headers, RewriteOptions** options,
    const RequestContextPtr& request_context, ps_srv_conf_t* cfg_s,
    GoogleUrl* url, GoogleString* pagespeed_query_params,
    GoogleString* pagespeed_option_cookies, bool html_rewrite) {
  ps_loc_conf_t* cfg_l = ps_get_loc_config(r);

  // Global options for this server.  Never null.
  RewriteOptions* global_options = cfg_s->server_context->global_options();

  // Directory-specific options, usually null.  They've already been rebased off
  // of the global options as part of the configuration process.
  RewriteOptions* directory_options = cfg_l->options;

  // Request-specific options, nearly always null.  If set they need to be
  // rebased on the directory options or the global options.
  RewriteOptions* request_options = ps_determine_request_options(
      r, directory_options, request_headers, response_headers, request_context,
      cfg_s, url, pagespeed_query_params, pagespeed_option_cookies);
  bool have_request_options = request_options != nullptr;

  // Because the caller takes ownership of any options we return, the only
  // situation in which we can avoid allocating a new RewriteOptions is if the
  // global options are ok as they are and we don't have script variables we
  // need to evaluate at this point.
  NgxRewriteOptions* ngx_global_options =
      dynamic_cast<NgxRewriteOptions*>(global_options);
  if (!have_request_options && directory_options == nullptr &&
      !global_options->running_experiment() &&
      ngx_global_options->script_lines().size() == 0) {
    return true;
  }

  // Start with directory options if we have them, otherwise request options.
  if (directory_options != nullptr) {
    if (*options != nullptr) {
      (*options)->Merge(*directory_options);
    } else {
      *options = directory_options->Clone();
    }
    // The location's options were rebased on the server's when the
    // configuration was read, so the cache invalidation state they carry (the
    // flush timestamp and the purged URLs) is from then.  Purges and flushes
    // are recorded on the server's options as they happen: take the current
    // ones, so they apply under every location.
    (*options)->UpdateCachePurgeSet(global_options->purge_set());
  } else {
    if (*options == nullptr) {
      *options = global_options->Clone();
    }
  }

  NgxRewriteDriverFactory* ngx_factory =
      dynamic_cast<NgxRewriteDriverFactory*>(cfg_s->server_context->factory());
  NgxRewriteOptions* ngx_options = dynamic_cast<NgxRewriteOptions*>(*options);

  // ExecuteScriptVariables() sets 'pagespeed off' on ngx_options when execution
  // fails and then returns false. When that happens we return, as we don't want
  // to allow enabling pagespeed by request and execute without the intended
  // configuration.  The caller serves the request without optimization and
  // takes ownership of nothing, so free the copies made for this request here.
  if (!ngx_options->ExecuteScriptVariables(r, cfg_s->handler, ngx_factory)) {
    delete *options;
    *options = nullptr;
    delete request_options;
    return false;
  }

  // Modify our options in response to request options if specified.
  if (have_request_options) {
    // Off and unplugged ("pagespeed off" is unplugged on nginx) are set by
    // configuration only: a request can neither turn the module back on
    // there nor set unplugged.  A request's "unplugged" means "off", which
    // still serves .pagespeed. resources.
    const bool unplugged_by_config = (*options)->unplugged();
    (*options)->MergeRequestOptions(*request_options);
    delete request_options;
    request_options = nullptr;
    if (!unplugged_by_config && (*options)->unplugged()) {
      (*options)->set_enabled(RewriteOptions::kEnabledOff);
    }
  }

  // If we're running an experiment and processing html then modify our options
  // in response to the experiment.  Except we generally don't want experiments
  // to be contaminated with unexpected settings, so ignore experiments if we
  // have request-specific options.  Unless EnrollExperiment is on, probably set
  // by a query parameter, in which case we want to go ahead and apply the
  // experimental settings even if it means bad data, because we're just seeing
  // what it looks like.
  if ((*options)->running_experiment() && html_rewrite &&
      (!have_request_options || (*options)->enroll_experiment())) {
    bool ok = ps_set_experiment_state_and_cookie(r, request_headers, *options,
                                                 url->Host());
    if (!ok) {
      delete *options;
      *options = nullptr;
      return false;
    }
  }

  return true;
}

// Fix URL based on X-Forwarded-Proto.
// http://code.google.com/p/modpagespeed/issues/detail?id=546 For example, if
// Apache gives us the URL "http://www.example.com/" and there is a header:
// "X-Forwarded-Proto: https", then we update this base URL to
// "https://www.example.com/".  This only ever changes the protocol of the url.
//
// Returns true if it modified url, false otherwise.
bool ps_apply_x_forwarded_proto(ngx_http_request_t* r, GoogleString* url) {
  // First check for an X-Forwarded-Proto header.
  const ngx_str_t* x_forwarded_proto_header = nullptr;

  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_in.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (STR_CASE_EQ_LITERAL(header->key, "X-Forwarded-Proto")) {
      x_forwarded_proto_header = &header->value;
      break;
    }
  }

  if (x_forwarded_proto_header == nullptr) {
    return false;  // No X-Forwarded-Proto header found.
  }

  StringPiece x_forwarded_proto =
      str_to_string_piece(*x_forwarded_proto_header);
  if (!STR_CASE_EQ_LITERAL(*x_forwarded_proto_header, "http") &&
      !STR_CASE_EQ_LITERAL(*x_forwarded_proto_header, "https")) {
    LOG(WARNING) << "Unsupported X-Forwarded-Proto: " << x_forwarded_proto
                 << " for URL " << url << " protocol not changed.";
    return false;
  }

  StringPiece url_sp(*url);
  StringPiece::size_type colon_pos = url_sp.find(":");

  if (colon_pos == StringPiece::npos) {
    return false;  // URL appears to have no protocol; give up.
  }

  // Replace URL protocol with that specified in X-Forwarded-Proto.
  *url = StrCat(x_forwarded_proto, url_sp.substr(colon_pos));

  return true;
}

bool is_pagespeed_subrequest(ngx_http_request_t* r) {
  ngx_table_elt_t* user_agent_header = r->headers_in.user_agent;
  if (user_agent_header == nullptr) {
    return false;
  }
  StringPiece user_agent = str_to_string_piece(user_agent_header->value);
  return (user_agent.find(kModPagespeedSubrequestUserAgent) != user_agent.npos);
}

void ps_release_base_fetch(ps_request_ctx_t* ctx) {
  // In the normal flow BaseFetch doesn't delete itself in HandleDone() because
  // we still need to receive notification via pipe and call
  // CollectAccumulatedWrites.  If there's an error and we're cleaning up early
  // then HandleDone() hasn't been called yet and we need the base fetch to wait
  // for that and then delete itself.
  if (ctx->base_fetch != nullptr) {
    ctx->base_fetch->Detach();
    ctx->base_fetch = nullptr;
    ps_worker_hold_release();
  }
}

// Complete the base fetch of an admin request that is refused before its
// shared handler ran: nothing else will ever call Done() on it, and the
// request cleanup only detaches, which would leave the fetch holding a
// reference until the worker's shutdown drain gives up on it after its full
// budget.  The fetch's headers never reach the client; its status is still
// set to the refusal's so the completion is not counted as a resource 404.
void ps_abandon_admin_base_fetch(ps_request_ctx_t* ctx) {
  ctx->base_fetch->response_headers()->set_status_code(
      HttpStatus::kEntityTooLarge);
  ctx->base_fetch->Done(false /* failure */);
  ps_release_base_fetch(ctx);
}

// TODO(chaizhenhua): merge into NgxBaseFetch ctor
void ps_create_base_fetch(StringPiece url, ps_request_ctx_t* ctx,
                          const RequestContextPtr& request_context,
                          RequestHeaders* request_headers,
                          NgxBaseFetchType type,
                          const RewriteOptions* options) {
  CHECK(ctx->base_fetch == nullptr) << "Pre-existing base fetch!";

  ngx_http_request_t* r = ctx->r;
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);

  // Handles its own deletion.  We need to call Release when we're done with
  // it, and call Done() on the associated parent (Proxy or Resource) fetch. If
  // we fail before creating the associated fetch then we need to call Done() on
  // the BaseFetch ourselves.
  ctx->base_fetch =
      new NgxBaseFetch(url, r, cfg_s->server_context, request_context,
                       ctx->preserve_caching_headers, type, options);
  ctx->base_fetch->SetRequestHeadersTakingOwnership(request_headers);
  ps_worker_hold_acquire();
}

// The client's conditionals as they arrived (defined with the strip
// handler below).
const ClientConditionalStash* ps_client_conditional_stash(
    ngx_http_request_t* r);

// This request's HTML cache state, created on first use.
PsDaemonHtmlRequest* ps_daemon_html_state(ps_request_ctx_t* ctx) {
  if (ctx->daemon_html == nullptr) {
    ctx->daemon_html = new PsDaemonHtmlRequest();
  }
  return ctx->daemon_html;
}

// Every header line of `list`.  Of a response's own list only the lines
// that are sent (hash 0 lines are not); of an upstream's, every line it
// received (`all`), so that no module that zeroed a hash hides one.
void ps_daemon_html_list_lines(const ngx_list_t& list,
                               DaemonHtmlHeaderLines* lines, bool all = false) {
  const ngx_list_part_t* part = &list.part;
  const ngx_table_elt_t* header = static_cast<ngx_table_elt_t*>(part->elts);
  for (ngx_uint_t i = 0; /* void */; i++) {
    if (i >= part->nelts) {
      if (part->next == nullptr) break;
      part = part->next;
      header = static_cast<ngx_table_elt_t*>(part->elts);
      i = 0;
    }
    if (header[i].hash == 0 && !all) continue;
    lines->emplace_back(str_to_string_piece(header[i].key).as_string(),
                        str_to_string_piece(header[i].value).as_string());
  }
}

// The response's header lines as the engine reads them: the list, plus the
// lines nginx renders from fields in its header writer, downstream of every
// module filter (Content-Type, and Last-Modified and Content-Length when
// only their fields are set).
void ps_daemon_html_response_lines(ngx_http_request_t* r,
                                   DaemonHtmlHeaderLines* lines) {
  ps_daemon_html_list_lines(r->headers_out.headers, lines);
  lines->emplace_back(
      HttpAttributes::kContentType,
      str_to_string_piece(r->headers_out.content_type).as_string());
  if (r->headers_out.last_modified_time != -1 &&
      r->headers_out.last_modified == nullptr) {
    u_char date[sizeof("Mon, 28 Sep 1970 06:00:00 GMT")];
    u_char* end = ngx_http_time(date, r->headers_out.last_modified_time);
    lines->emplace_back(
        HttpAttributes::kLastModified,
        GoogleString(reinterpret_cast<char*>(date), end - date));
  }
  if (r->headers_out.content_length_n >= 0 &&
      r->headers_out.content_length == nullptr) {
    lines->emplace_back(HttpAttributes::kContentLength,
                        Integer64ToString(r->headers_out.content_length_n));
  }
}

// The HTML cache engine of the request's server block, or nullptr.
DaemonHtmlEngine* ps_daemon_html_engine(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (cfg_s == nullptr || cfg_s->server_context == nullptr ||
      !cfg_s->server_context->initialized()) {
    return nullptr;
  }
  return cfg_s->server_context->daemon_html_engine();
}

// The agent class of the client request (daemon_html_agent_class.h) lives in
// a cleanup of the request pool, as the conditional stash does: an internal
// redirect keeps the pool (it clears the module contexts) and a subrequest
// shares it, so the class is computed and counted once per client request.
void ps_daemon_html_agent_class_cleanup(void* data) {
  static_cast<DaemonHtmlAgentClassSlot*>(data)->~DaemonHtmlAgentClassSlot();
}

// The client request's slot, or null.  `create` adds and resolves it when the
// request has none yet; resolving reads the User-Agent and the Web Bot Auth
// verdict, so a verdict is ready unless that handler did not run for this
// request.
DaemonHtmlAgentClassSlot* ps_daemon_html_agent_class_slot(ngx_http_request_t* r,
                                                          bool create) {
  ngx_http_request_t* main = r->main;
  for (ngx_pool_cleanup_t* c = main->pool->cleanup; c != nullptr; c = c->next) {
    if (c->handler == ps_daemon_html_agent_class_cleanup) {
      return static_cast<DaemonHtmlAgentClassSlot*>(c->data);
    }
  }
  if (!create) return nullptr;
  ngx_pool_cleanup_t* cln =
      ngx_pool_cleanup_add(main->pool, sizeof(DaemonHtmlAgentClassSlot));
  if (cln == nullptr) return nullptr;
  auto* slot = new (cln->data) DaemonHtmlAgentClassSlot();
  cln->handler = ps_daemon_html_agent_class_cleanup;
  // The first User-Agent line, as nginx keeps it.
  const StringPiece user_agent =
      main->headers_in.user_agent == nullptr
          ? StringPiece()
          : str_to_string_piece(main->headers_in.user_agent->value);
  slot->Resolve(user_agent, ps_webbotauth_agent_signature(main));
  return slot;
}

// The class, computed on the first call for the client request: the phase
// handler calls it first, after the Web Bot Auth handler of the same phase
// (same-phase handlers run in reverse registration order).  A server block
// without an HTML cache engine computes and keeps nothing here (0).  Counts
// nothing: ps_count_agent_class_page counts the page response.
int ps_daemon_html_agent_class(ngx_http_request_t* r) {
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, false);
  if (slot == nullptr && ps_daemon_html_engine(r->main) != nullptr) {
    slot = ps_daemon_html_agent_class_slot(r, true);
  }
  return slot == nullptr ? kDaemonHtmlAgentClassUnknown : slot->agent_class();
}

ngx_uint_t ps_daemon_html_client_method(ngx_http_request_t* r,
                                        GoogleString* name);

// AgentClassCounters: counts the client request once by agent class when the
// main request's response is an HTML page the module handles, a 200 to
// anything but a HEAD: the header filter calls it once it has found an HTML
// type on a response the module rewrites (its request context exists, so
// PageSpeed is on for the request; an internal redirect's final response is
// the one that gets there).  Computes the class first when the phase handler
// did not (no HTML cache engine).  Counting only: no engine, copy or log.
void ps_count_agent_class_page(ngx_http_request_t* r,
                               NgxServerContext* context) {
  const DaemonHtmlAgentClassCounters* counters =
      context == nullptr ? nullptr : context->agent_class_counters();
  if (counters == nullptr || r != r->main ||
      r->headers_out.status != NGX_HTTP_OK ||
      ps_daemon_html_client_method(r, nullptr) == NGX_HTTP_HEAD) {
    return;
  }
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, true);
  if (slot != nullptr) slot->CountOnce(counters);
}

// AgentClassCounters: counts the client request once by agent class for a
// Markdown answer the HTML cache sent it (a 200 to anything but a HEAD, with
// PageSpeed on: ps_daemon_html_finish_serve asks DaemonHtmlAgentAnswerMayCount
// and DaemonHtmlAgentAnswerCounts).  Once per client request, an HTML page
// response included.
void ps_count_agent_class_answer(ngx_http_request_t* r,
                                 NgxServerContext* context) {
  const DaemonHtmlAgentClassCounters* counters =
      context == nullptr ? nullptr : context->agent_class_counters();
  if (counters == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, true);
  if (slot != nullptr) slot->CountOnce(counters);
}

// The host nginx itself answers for (the request line's for an absolute-form
// target), with the Host header's port when the header names that host: the
// port is part of the cache key.  Whether the Host header agrees with it.
bool ps_daemon_html_host(ngx_http_request_t* r, GoogleString* host) {
  StringPiece host_header;
  if (r->headers_in.host != nullptr) {
    host_header = str_to_string_piece(r->headers_in.host->value);
  }
  return DaemonHtmlRequestHost(
      str_to_string_piece(r->headers_in.server),
      r->headers_in.host != nullptr ? &host_header : nullptr, host);
}

// The URL agreement of a first pass, read now: the cache key is the request
// target as sent, so the server's reading of it must be that target itself.
// A path nginx normalised (a dot segment, a percent-escape, merged slashes)
// names a resource under another spelling, and is neither stored nor served
// under this one; so does a path try_files answered from another file
// without a redirect (r->uri changed after the serve point).  An internal
// pass never agrees here: its agreement is the first pass's
// (PsDaemonHtmlClientSlot).
bool ps_daemon_html_live_agreement(ngx_http_request_t* r, const GoogleUrl& url,
                                   bool host_agreed) {
  const StringPiece target = str_to_string_piece(r->unparsed_uri);
  const StringPiece raw_path = target.substr(0, target.find('?'));
  return r == r->main && !r->internal && host_agreed && url.IsWebValid() &&
         raw_path == str_to_string_piece(r->uri) &&
         ps_in_place_url_agrees(r, url);
}

// THE CLIENT'S OWN REQUEST, ACROSS INTERNAL REDIRECTS.  An internal redirect
// (try_files to a URI, index, error_page, X-Accel-Redirect, a named
// location) clears every module's context and runs the phases again for its
// target, and some of them rewrite the method to GET.  What the first pass
// saw is kept in a cleanup of the request pool, which the redirect keeps,
// like the agent class: written at POST_READ for the main request, before
// any rewrite, and written again at the top of the module's PRECONTENT
// handler on the first pass (the main request, not internal), for every
// method, before try_files, which marks it first_pass_seen.  A rewrite marks
// the request internal, so a rewritten first pass, or any redirect before
// PRECONTENT, leaves only the POST_READ reading, which serves the
// unsafe-method invalidation and never vouches.
//
// A later pass is VOUCHED as one front-controller hop, served and stored
// under the client URL and bound to the target it runs (its URI, its
// arguments and the file the location maps the URI to;
// ps_daemon_html_hop_target), when all of these hold: it is the main
// request, internal; the slot exists, its first pass reached PRECONTENT
// with the URL agreement, and made no URI change; this pass made exactly
// one (r->uri_changes counts down from NGX_HTTP_MAX_URI_CHANGES + 1); no
// error status or error page led here; no upstream is attached at
// PRECONTENT (X-Accel-Redirect keeps it across its redirect); and the
// location is not a named one.  The verdict of each later pass is taken at
// its PRECONTENT handler and kept here for its header filter.
struct PsDaemonHtmlClientSlot {
  // The first pass's URL agreement, computed as for a first pass: at
  // POST_READ, and again at the first pass's PRECONTENT handler when the
  // request reaches it unredirected (first_pass_seen).  Only a slot whose
  // first pass reached PRECONTENT vouches for a later pass; the POST_READ
  // reading serves the unsafe-method invalidation of a request redirected
  // before PRECONTENT (a rewrite of a POST to a handler).
  bool url_agreed = false;
  bool first_pass_seen = false;
  // The request line's method.
  GoogleString method_name;
  ngx_uint_t method = 0;
  ngx_uint_t uri_changes = 0;
  // The verdict of the later pass whose r->uri_changes is pass_uri_changes,
  // taken at its PRECONTENT handler: vouched (pass_cause nullptr) or why
  // not.
  bool pass_seen = false;
  ngx_uint_t pass_uri_changes = 0;
  const char* pass_cause = nullptr;
  // The grace window's decision for this client request (DaemonHtmlPort::
  // GraceDecision), taken on the pass that looked the page up and reused
  // by every later pass, and how the HTML cache answered, for
  // $pagespeed_html_cache (a static string, or nullptr).
  DaemonHtmlGraceDecision grace = DaemonHtmlGraceDecision::kUndecided;
  const char* html_cache_answer = nullptr;
  // The DaemonHtmlCachePolicy rule that matched, "<index>:<id>", for
  // $pagespeed_html_cache_rule; empty when none did.
  GoogleString html_cache_rule;
  // When the POST_READ handler first wrote this slot
  // (DaemonHtmlLatencyNowUs), the HTML cache latency histograms' start for
  // the client request; 0 when it wrote none.
  int64 latency_start_us = 0;
};

void ps_daemon_html_client_slot_cleanup(void* data) {
  static_cast<PsDaemonHtmlClientSlot*>(data)->~PsDaemonHtmlClientSlot();
}

// The client request's slot, or nullptr when its first pass wrote none.
PsDaemonHtmlClientSlot* ps_daemon_html_client_slot(ngx_http_request_t* r) {
  ngx_http_request_t* main = r->main;
  for (ngx_pool_cleanup_t* c = main->pool->cleanup; c != nullptr; c = c->next) {
    if (c->handler == ps_daemon_html_client_slot_cleanup) {
      return static_cast<PsDaemonHtmlClientSlot*>(c->data);
    }
  }
  return nullptr;
}

// Why the internal pass `r` is not one vouched front-controller hop, or
// nullptr when it is.  `at_precontent`: read at the pass's PRECONTENT
// handler, where an attached upstream means X-Accel-Redirect brought the
// request here.
const char* ps_daemon_html_pass_cause(ngx_http_request_t* r,
                                      const PsDaemonHtmlClientSlot* slot,
                                      bool at_precontent) {
  if (slot == nullptr || !slot->first_pass_seen) return "no_first_pass";
  // The request after its answer (post_action): its own output is dropped.
  if (r->post_action) return "post_action";
  if (r->err_status != 0 || r->error_page) return "error_page";
  if (at_precontent && r->upstream != nullptr) return "upstream_redirect";
  const ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
      ngx_http_get_module_loc_conf(r, ngx_http_core_module));
  if (clcf != nullptr && clcf->named) return "named_location";
  if (slot->uri_changes != NGX_HTTP_MAX_URI_CHANGES + 1 ||
      r->uri_changes != NGX_HTTP_MAX_URI_CHANGES) {
    return "multi_hop";
  }
  if (!slot->url_agreed) return "url_disagree";
  if (!at_precontent) return "not_checked";
  return nullptr;
}

// Writes the client slot of the main request `r` on its first pass (not
// internal), from what the request is now; nullptr when the server block's
// HTML cache is off or the pool is exhausted.
PsDaemonHtmlClientSlot* ps_daemon_html_write_slot(ngx_http_request_t* r) {
  PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
  if (slot == nullptr) {
    DaemonHtmlEngine* engine = ps_daemon_html_engine(r);
    if (engine == nullptr || engine->config().mode == DaemonHtmlMode::kOff) {
      return nullptr;
    }
    ngx_pool_cleanup_t* cln =
        ngx_pool_cleanup_add(r->pool, sizeof(PsDaemonHtmlClientSlot));
    if (cln == nullptr) return nullptr;
    slot = new (cln->data) PsDaemonHtmlClientSlot();
    cln->handler = ps_daemon_html_client_slot_cleanup;
  }
  GoogleString host;
  const bool host_agreed = ps_daemon_html_host(r, &host);
  slot->url_agreed = ps_daemon_html_live_agreement(
      r, GoogleUrl(ps_determine_url(r)), host_agreed);
  slot->method_name = str_to_string_piece(r->method_name).as_string();
  slot->method = r->method;
  slot->uri_changes = r->uri_changes;
  return slot;
}

// POST_READ, the main request before any rewrite: the client slot, so an
// unsafe request redirected before PRECONTENT still invalidates its URL
// with its own method.  Nothing is vouched from this reading alone.
ngx_int_t ps_daemon_html_post_read_handler(ngx_http_request_t* r) {
  if (r == r->main && !r->internal) {
    ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
    if (!ps_disabled(cfg_s) && cfg_s->server_context->initialized()) {
      // The slot keeps the request's start for the HTML cache latency
      // histograms: the module's first hook for it, as Apache's
      // post_read_request hook is.
      PsDaemonHtmlClientSlot* slot = ps_daemon_html_write_slot(r);
      if (slot != nullptr && slot->latency_start_us == 0) {
        slot->latency_start_us = DaemonHtmlLatencyNowUs();
      }
    }
  }
  return NGX_DECLINED;
}

// At the top of the module's PRECONTENT handler, for the main request: on
// the first pass, writes the client slot (a server block whose HTML cache is
// off writes none) and marks it first_pass_seen; on a later pass, takes that
// pass's verdict.
void ps_daemon_html_note_pass(ngx_http_request_t* r) {
  if (!r->internal) {
    PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
    if (slot != nullptr && slot->first_pass_seen) return;  // A resumed pass.
    slot = ps_daemon_html_write_slot(r);
    if (slot != nullptr) slot->first_pass_seen = true;
    return;
  }
  PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
  if (slot == nullptr) return;
  slot->pass_seen = true;
  slot->pass_uri_changes = r->uri_changes;
  slot->pass_cause = ps_daemon_html_pass_cause(r, slot, /*at_precontent=*/true);
}

// The HTML cache latency histograms (daemon_html_latency.h) on nginx: the
// start, kept on the client request's agent-class slot, which only a server
// block whose HTML cache engine reads the class has here; the outcome after
// the serve point; and one sample as the main request's page leaves the
// module's output stage (ps_daemon_html_latency_page_end).

// At the module's PRECONTENT handler, for the main request: the start the
// POST_READ handler took for the client request (or now, when it took none),
// on a server block whose HTML cache is on.  The first stamp is kept, so an
// internal redirect and a resumed serve keep the client request's.
void ps_daemon_html_stamp_latency_start(ngx_http_request_t* r) {
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, false);
  if (slot == nullptr || slot->latency_start_us() != 0 ||
      ps_daemon_html_engine(r->main) == nullptr ||
      ps_get_srv_config(r)
              ->server_context->global_options()
              ->daemon_html_cache() == RewriteOptions::kDaemonHtmlCacheOff) {
    return;
  }
  const PsDaemonHtmlClientSlot* client = ps_daemon_html_client_slot(r);
  slot->StampLatencyStart(client != nullptr && client->latency_start_us > 0
                              ? client->latency_start_us
                              : DaemonHtmlLatencyNowUs());
}

// After the serve point decided on `result`: keeps what the cache did with
// the request for the page's sample (`looked_up`: DaemonHtmlLatencyLookedUp;
// a stored page served was kept by EmitAsOrigin before the page went to the
// rewriter), and samples a Markdown answer that counted, ending at
// `answer_end_us`, when it was handed to the output filters.  A later pass
// that reaches the serve point (a front controller's hop) replaces the
// outcome with its own decision, the one its response follows.
void ps_daemon_html_latency_after_serve(ngx_http_request_t* r,
                                        const DaemonHtmlServeResult& result,
                                        bool looked_up, int64 answer_end_us) {
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, false);
  if (slot == nullptr) return;
  switch (result.kind) {
    case DaemonHtmlServeResult::kFallThrough:
      // The origin's page follows; its last buffer samples it.
      slot->set_latency_outcome(looked_up
                                    ? DaemonHtmlLatencyOutcomeOf(result)
                                    : DaemonHtmlLatencyOutcome::kUncached);
      break;
    case DaemonHtmlServeResult::kFinal:
      slot->set_latency_outcome(DaemonHtmlLatencyOutcome::kMarkdownServed);
      slot->RecordLatencyOnce(
          ps_get_srv_config(r)
              ->server_context->daemon_html_latency_histograms(),
          answer_end_us);
      break;
    case DaemonHtmlServeResult::kAsOrigin:
      break;
  }
}

// The module's output stage passes `in` on for the main request `r`: when it
// holds the page's last buffer, samples the page, once per client request
// and only for a page the agent-class counters counted.  The clock is read
// only for a sample that is recorded.
void ps_daemon_html_latency_page_end(ngx_http_request_t* r, ngx_chain_t* in) {
  bool last = false;
  for (ngx_chain_t* cl = in; cl != nullptr && !last; cl = cl->next) {
    last = cl->buf != nullptr && cl->buf->last_buf;
  }
  if (!last) return;
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  // A client that went away: the page did not run to its end.
  if (r->connection->error || cfg_s == nullptr || ps_disabled(cfg_s)) return;
  const DaemonHtmlLatencyHistograms* histograms =
      cfg_s->server_context->daemon_html_latency_histograms();
  if (histograms == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r, false);
  if (slot == nullptr || !slot->counted() || slot->latency_start_us() <= 0) {
    return;
  }
  slot->RecordLatencyOnce(histograms, DaemonHtmlLatencyNowUs());
}

// The client's method, as its request line named it: the first pass's,
// whatever a later pass was rewritten to (error_page and X-Accel-Redirect
// make it GET).  `name` may be nullptr.
ngx_uint_t ps_daemon_html_client_method(ngx_http_request_t* r,
                                        GoogleString* name) {
  ngx_http_request_t* main = r->main;
  if (main->internal) {
    if (const PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(main)) {
      if (name != nullptr) *name = slot->method_name;
      return slot->method;
    }
    // No slot: the request line's first token, which no pass rewrites.
    const StringPiece line = str_to_string_piece(main->request_line);
    const StringPiece token = line.substr(0, line.find(' '));
    if (name != nullptr) *name = token.as_string();
    if (token == "GET") return NGX_HTTP_GET;
    if (token == "HEAD") return NGX_HTTP_HEAD;
    return NGX_HTTP_UNKNOWN;
  }
  if (name != nullptr) {
    *name = str_to_string_piece(main->method_name).as_string();
  }
  return main->method;
}

// The target a vouched pass binds: the URI it runs, its arguments, and the
// file its location maps that URI to (root or alias, variables evaluated
// now), each ended by a NUL (none of them holds one), so no two different
// triples bind alike.  A root chosen per request (a map, a variable) gives
// each choice its own target.  False when the location cannot map the URI.
bool ps_daemon_html_hop_target(ngx_http_request_t* r, GoogleString* target) {
  // An alias location whose URI a rewrite changed cannot be mapped (nginx
  // would log an alert for it): refused quietly.
  const ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
      ngx_http_get_module_loc_conf(r, ngx_http_core_module));
  if (clcf->alias && !r->valid_location) return false;
  ngx_str_t path;
  size_t root_length;
  const u_char* last = ngx_http_map_uri_to_path(r, &path, &root_length, 0);
  if (last == nullptr) return false;
  *target = str_to_string_piece(r->uri).as_string();
  target->push_back('\0');
  StrAppend(target, str_to_string_piece(r->args));
  target->push_back('\0');
  target->append(reinterpret_cast<const char*>(path.data), last - path.data);
  return true;
}

// The request as the HTML cache engine reads it.  `url` is the URL this
// module parsed from the request line, before any option or forwarded-proto
// change: the URL agreement compares it with the server's own reading.
// `at_precontent`: built at the module's PRECONTENT handler (the serve
// point), else at a header filter (the store, the unsafe-method check).
void ps_daemon_html_request_facts(ngx_http_request_t* r,
                                  NgxServerContext* server_context,
                                  const GoogleUrl& url,
                                  DaemonHtmlRequestFacts* facts,
                                  bool at_precontent = false) {
  // Every gate reads the client's method, never the one a redirect set.
  ps_daemon_html_client_method(r, &facts->method);
  facts->scheme = ps_is_https(r) ? "https" : "http";
  const bool host_agreed = ps_daemon_html_host(r, &facts->host);
  // The key, the request guard and every client fact read the client's own
  // request (the request line's target, kept across internal redirects).
  facts->path = str_to_string_piece(r->unparsed_uri).as_string();
  facts->site = SiteIdFromServerFragment(
      server_context->global_options()->cache_fragment());
  const StringPiece target = str_to_string_piece(r->unparsed_uri);
  // The target as sent, path and query, for the request guard.
  facts->raw_path = DaemonHtmlRawRequestPath(target);
  if (r != r->main) {
    facts->internal = true;
    facts->internal_cause = "subrequest";
  } else if (!r->internal) {
    // A first pass: the live agreement, read now (at the store, after
    // try_files may have answered from another file), and no target, so
    // its stamp is the vhost's and a bound entry misses here.
    facts->url_agreed = ps_daemon_html_live_agreement(r, url, host_agreed);
  } else {
    // A later pass.  Its verdict comes from its PRECONTENT handler; a pass
    // that never ran it is not vouched.
    const PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
    const char* cause;
    if (at_precontent || slot == nullptr || !slot->pass_seen ||
        slot->pass_uri_changes != r->uri_changes) {
      cause = ps_daemon_html_pass_cause(r, slot, at_precontent);
    } else {
      cause = slot->pass_cause;
      // An error status set on this pass after its PRECONTENT handler.
      if (cause == nullptr && (r->err_status != 0 || r->error_page)) {
        cause = "error_page";
      }
    }
    // The client URL's agreement, read at its first pass: on a vouched
    // pass it stands in for the live comparison, which cannot hold once
    // r->uri is the target; on any other it lets an unsafe request still
    // invalidate the client URL's key.
    facts->url_agreed = slot != nullptr && slot->url_agreed;
    // The target this pass runs, read now: at the serve, the vouched
    // pass's PRECONTENT handler; at the store, the header filter (a remap
    // on this pass after the serve point gives another target, which is a
    // miss, never another page).
    if (cause == nullptr &&
        !ps_daemon_html_hop_target(r, &facts->internal_target)) {
      cause = "unmapped_target";
    }
    if (cause == nullptr) {
      facts->front_controller_hop = true;
    } else {
      facts->internal_target.clear();
      facts->internal = true;
      facts->internal_cause = cause;
    }
  }
  facts->authenticated_user = r->headers_in.user.len != 0;
#if (NGX_HTTP_SSL)
  // A TLS client certificate is a credential too (nginx's own reading, as
  // $ssl_client_verify shows it): such a request is never stored or served.
  if (!facts->authenticated_user && r->connection->ssl != nullptr) {
    ngx_str_t verify = ngx_null_string;
    if (ngx_ssl_get_client_verify(r->connection, r->pool, &verify) != NGX_OK ||
        DaemonHtmlClientCertificateIsCredential(str_to_string_piece(verify))) {
      // A reading that failed counts as one (fail closed).
      facts->authenticated_user = true;
    }
  }
#endif
  std::vector<NgxHeaderLine> lines;
  NgxListIterator it(&r->headers_in.headers.part);
  for (ngx_table_elt_t* h = it.Next(); h != nullptr; h = it.Next()) {
    lines.emplace_back(str_to_string_piece(h->key),
                       str_to_string_piece(h->value));
  }
  FillDaemonHtmlRequestHeaderFacts(lines, ps_client_conditional_stash(r),
                                   facts);
  // The scheme the URL of this module reads (RespectXForwardedProto), so
  // the cache key and the request guard see the scheme the page is for.
  facts->scheme = DaemonHtmlKeyedScheme(
      facts->scheme, facts->request_headers,
      server_context->global_options()->respect_x_forwarded_proto());
  // AgentOptimize and IgnoreClientDirectives for the location this pass runs in (its options were
  // rebased on the server's when the configuration was read), read here so
  // the serve point and the store always read the same value.  A visitor's
  // request cannot set it: it is not a query-scope option.
  const ps_loc_conf_t* cfg_l = ps_get_loc_config(r);
  const RewriteOptions* location_options =
      cfg_l != nullptr && cfg_l->options != nullptr
          ? cfg_l->options
          : server_context->global_options();
  facts->agent_optimize = location_options->agent_optimize();
  facts->ignored_client_directives =
      location_options->ignored_client_directives();
  const SystemRewriteOptions* options =
      SystemRewriteOptions::DynamicCast(server_context->global_options());
  if (options != nullptr &&
      OptionContext::Compute(*options, &facts->option_context,
                             &facts->option_signature) !=
          OptionContextStatus::kOk) {
    facts->option_context.clear();
    facts->option_signature.clear();
  }
  facts->capture_start_ms =
      static_cast<int64>(r->start_sec) * Timer::kSecondMs + r->start_msec;
  facts->agent_class = ps_daemon_html_agent_class(r);
  // The hit's mark (ps_daemon_html_served), for the engine's refusal of a
  // recording that starts anyway.
  const ps_request_ctx_t* ctx = ps_get_request_context(r);
  facts->served_from_cache = ctx != nullptr && ctx->daemon_html != nullptr &&
                             ctx->daemon_html->served_from_cache;
}

// Unsafe-method invalidation: the response to a request whose method is not
// GET, HEAD, OPTIONS or TRACE, seen at the first header filter with its
// final status and its Location and Content-Location lines, before any body
// leaves.  The engine decides (the library's predicate, the URL agreement,
// the host) and fences the keys in this process at once; their removal from
// the volume goes to the record arm's pool, never blocking here.
void ps_daemon_html_note_unsafe(ngx_http_request_t* r) {
  // The client's method: a POST that error_page or X-Accel-Redirect sent on
  // as a GET still invalidates the client URL, once, from this response's
  // one header pass.
  if (r != r->main ||
      (ps_daemon_html_client_method(r, nullptr) &
       (NGX_HTTP_GET | NGX_HTTP_HEAD | NGX_HTTP_OPTIONS | NGX_HTTP_TRACE))) {
    return;
  }
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (cfg_s == nullptr || cfg_s->server_context == nullptr ||
      !cfg_s->server_context->initialized()) {
    return;
  }
  DaemonHtmlEngine* engine = cfg_s->server_context->daemon_html_engine();
  if (engine == nullptr ||
      engine->config().mode < DaemonHtmlMode::kServeVariants) {
    return;
  }
  DaemonHtmlRequestFacts facts;
  ps_daemon_html_request_facts(r, cfg_s->server_context,
                               GoogleUrl(ps_determine_url(r)), &facts);
  std::vector<GoogleString> location;
  std::vector<GoogleString> content_location;
  NgxListIterator it(&(r->headers_out.headers.part));
  for (ngx_table_elt_t* h = it.Next(); h != nullptr; h = it.Next()) {
    if (h->hash == 0) continue;
    if (STR_CASE_EQ_LITERAL(h->key, "Location")) {
      location.push_back(str_to_string_piece(h->value).as_string());
    } else if (STR_CASE_EQ_LITERAL(h->key, "Content-Location")) {
      content_location.push_back(str_to_string_piece(h->value).as_string());
    }
  }
  // No port: the removal runs on the engine's own runner (the admin
  // runner, which never turns work away).
  engine->OnUnsafeRequest(facts, static_cast<int>(r->headers_out.status),
                          location, content_location, nullptr);
}

// Adds one to an nginx-side HTML cache counter of `context`'s statistics.
void ps_daemon_html_count(NgxServerContext* context, const char* name) {
  Statistics* stats = context == nullptr ? nullptr : context->statistics();
  Variable* v = stats == nullptr ? nullptr : stats->FindVariable(name);
  if (v != nullptr) v->Add(1);
}

// Whether the cache answered this request with its stored page.
bool ps_daemon_html_served(const ps_request_ctx_t* ctx) {
  return ctx != nullptr && ctx->daemon_html != nullptr &&
         ctx->daemon_html->served_from_cache;
}

// Takes the store view: the origin's lines at the first header filter, for
// a main request's 200 to a GET that the HTML filter may handle, on a server
// whose engine is on.
void ps_daemon_html_take_origin_lines(ngx_http_request_t* r,
                                      ps_request_ctx_t* ctx) {
  if (r != r->main || ctx == nullptr || !ctx->html_rewrite ||
      r->headers_out.status != NGX_HTTP_OK ||
      ps_daemon_html_client_method(r, nullptr) == NGX_HTTP_HEAD ||
      ps_daemon_html_served(ctx)) {
    return;
  }
  DaemonHtmlEngine* engine = ps_daemon_html_engine(r);
  if (engine == nullptr || engine->config().mode == DaemonHtmlMode::kOff) {
    return;
  }
  DaemonHtmlHeaderLines out;
  ps_daemon_html_response_lines(r, &out);
  const bool has_upstream =
      r->upstream != nullptr && r->upstream->headers_in.headers.last != nullptr;
  DaemonHtmlHeaderLines upstream;
  if (has_upstream) {
    ps_daemon_html_list_lines(r->upstream->headers_in.headers, &upstream,
                              /*all=*/true);
  }
  PsDaemonHtmlRequest* state = ps_daemon_html_state(ctx);
  state->origin_lines = DaemonHtmlOriginLines(out, has_upstream, upstream);
  state->upstream_caching_line =
      DaemonHtmlUpstreamSentCachingLine(has_upstream, upstream);
  state->has_origin_lines = true;
}

// Whether this response is the Markdown answer the engine had sent (an error
// page sent in its place has another status and is left alone).
bool ps_daemon_html_markdown(ngx_http_request_t* r, ps_request_ctx_t* ctx) {
  return r == r->main && ctx != nullptr && ctx->daemon_html != nullptr &&
         ctx->daemon_html->markdown &&
         static_cast<int>(r->headers_out.status) ==
             ctx->daemon_html->answer.status;
}

ngx_table_elt_t* ps_daemon_html_push_line(ngx_http_request_t* r,
                                          StringPiece name, StringPiece value) {
  ngx_table_elt_t* h =
      static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
  if (h == nullptr) return nullptr;
  char* key = string_piece_to_pool_string(r->pool, name);
  char* val = string_piece_to_pool_string(r->pool, value);
  if (key == nullptr || val == nullptr) return nullptr;
  h->hash = 1;
  h->key.data = reinterpret_cast<u_char*>(key);
  h->key.len = name.size();
  h->value.data = reinterpret_cast<u_char*>(val);
  h->value.len = value.size();
  h->lowcase_key = nullptr;
#if defined(nginx_version) && nginx_version >= 1023000
  h->next = nullptr;
#endif
  return h;
}

// Clears every line and field of the response's headers, for a Markdown
// answer composed in the content phase.
ngx_int_t ps_daemon_html_reset_headers(ngx_http_request_t* r) {
  ngx_http_headers_out_t* out = &r->headers_out;
  if (ngx_list_init(&out->headers, r->pool, 20, sizeof(ngx_table_elt_t)) !=
      NGX_OK) {
    return NGX_ERROR;
  }
  out->server = nullptr;
  out->date = nullptr;
  out->content_length = nullptr;
  out->content_encoding = nullptr;
  out->location = nullptr;
  out->refresh = nullptr;
  out->last_modified = nullptr;
  out->content_range = nullptr;
  out->accept_ranges = nullptr;
  out->www_authenticate = nullptr;
  out->expires = nullptr;
  out->etag = nullptr;
#if defined(nginx_version) && nginx_version >= 1023000
  out->cache_control = nullptr;
  out->link = nullptr;
#else
  out->cache_control.elts = nullptr;
  out->cache_control.nelts = 0;
#endif
  ngx_str_null(&out->status_line);
  ngx_str_null(&out->content_type);
  out->content_type_len = 0;
  out->content_type_lowcase = nullptr;
  ngx_str_null(&out->charset);
  out->content_length_n = -1;
  out->last_modified_time = -1;
  return NGX_OK;
}

// No compressor touches this response: nginx's gzip filter reads its test
// as done and failed, and every compressor (gzip, brotli and the like) skips
// a response that already has a Content-Encoding.  For a plain answer that
// one is an entry that is never sent (hash 0), so the client never sees it;
// for a coded copy it is the answer's own Content-Encoding line, sent once.
ngx_int_t ps_daemon_html_mark_no_compress(ngx_http_request_t* r,
                                          PsDaemonHtmlRequest* state) {
#if (NGX_HTTP_GZIP)
  r->gzip_tested = 1;
  r->gzip_ok = 0;
#endif
  const GoogleString* coding = nullptr;
  for (const auto& [name, value] : state->answer.headers) {
    if (StringCaseEqual(name, "Content-Encoding")) coding = &value;
  }
  ngx_table_elt_t* h = ps_daemon_html_push_line(
      r, "Content-Encoding",
      coding == nullptr ? StringPiece("identity") : StringPiece(*coding));
  if (h == nullptr) return NGX_ERROR;
  if (coding == nullptr) h->hash = 0;
#if (NGX_HTTP_GZIP)
  // The client accepts the coding the copy is in (the library chose it):
  // nginx's gunzip filter, which inflates a gzip response for a client it
  // reads as not accepting gzip, passes this one through.
  if (coding != nullptr && StringCaseEqual(*coding, "gzip")) r->gzip_ok = 1;
#endif
  r->headers_out.content_encoding = h;
  state->no_compress = h;
  state->no_compress_coded = coding != nullptr;
  return NGX_OK;
}

void ps_daemon_html_undo_no_compress(ngx_http_request_t* r,
                                     PsDaemonHtmlRequest* state) {
  if (state->no_compress == nullptr) return;  // Never marked.
#if (NGX_HTTP_GZIP)
  r->gzip_tested = 0;
  r->gzip_ok = 0;
#endif
  if (state->no_compress != nullptr &&
      r->headers_out.content_encoding == state->no_compress) {
    r->headers_out.content_encoding = nullptr;
  }
  // A coded answer's own line is withdrawn with it.
  state->no_compress->hash = 0;
  state->no_compress = nullptr;
  state->no_compress_coded = false;
}

// The Markdown answer's header set, on whatever the header stages so far
// made of the response: every line outside the set is removed from the list
// and from the fields nginx renders lines from, the set is written once from
// the answer, and the server core's transport lines stay.  A
// Content-Encoding or Content-Range line some stage added is kept, so the
// body stays readable; `*conflict` says so.  A length an earlier stage
// cleared stays cleared (the answer then goes chunked).  Run by the
// fix-headers filter and, last, by the etag filter.
ngx_int_t ps_daemon_html_enforce_markdown(ngx_http_request_t* r,
                                          PsDaemonHtmlRequest* state,
                                          bool* conflict) {
  ngx_http_headers_out_t* out = &r->headers_out;
  NgxListIterator it(&out->headers.part);
  // A stage removed a coded answer's own Content-Encoding line: the bytes
  // would go out unlabelled.  Kept as it is, and counted.
  if (state->no_compress_coded && !state->coded_fallback &&
      state->no_compress != nullptr && state->no_compress->hash == 0) {
    *conflict = true;
  }
  for (ngx_table_elt_t* h = it.Next(); h != nullptr; h = it.Next()) {
    // The no-compress mark: a coded answer's own Content-Encoding.
    if (h->hash == 0 || h == state->no_compress) continue;
    switch (ClassifyMarkdownLine(str_to_string_piece(h->key))) {
      case NgxMarkdownLine::kTransport:
        break;
      case NgxMarkdownLine::kConflict:
        *conflict = true;
        break;
      case NgxMarkdownLine::kOwned:
      case NgxMarkdownLine::kRemove:
        h->hash = 0;
        break;
    }
  }
  // The fields, each pointing into the list or rendered by nginx's header
  // writer on its own.
  out->content_length = nullptr;
  out->location = nullptr;
  out->refresh = nullptr;
  out->last_modified = nullptr;
  out->last_modified_time = -1;
  out->accept_ranges = nullptr;
  out->www_authenticate = nullptr;
  out->expires = nullptr;
  out->etag = nullptr;
#if defined(nginx_version) && nginx_version >= 1023000
  out->cache_control = nullptr;
  out->link = nullptr;
#else
  out->cache_control.elts = nullptr;
  out->cache_control.nelts = 0;
#endif
  if (out->content_encoding != nullptr &&
      out->content_encoding != state->no_compress &&
      out->content_encoding->hash == 0) {
    out->content_encoding = nullptr;
  }
  if (out->content_range != nullptr && out->content_range->hash == 0) {
    out->content_range = nullptr;
  }
  r->allow_ranges = 0;
  ngx_str_null(&out->charset);
  out->override_charset = nullptr;

  ngx_str_null(&out->content_type);
  out->content_type_len = 0;
  out->content_type_lowcase = nullptr;
  for (const auto& [name, value] : state->answer.headers) {
    if (StringCaseEqual(name, "Content-Type")) {
      char* type = string_piece_to_pool_string(r->pool, value);
      if (type == nullptr) return NGX_ERROR;
      out->content_type.data = reinterpret_cast<u_char*>(type);
      out->content_type.len = value.size();
      const size_t semi = value.find(';');
      out->content_type_len = semi == GoogleString::npos ? value.size() : semi;
    } else if (StringCaseEqual(name, "Content-Length") ||
               StringCaseEqual(name, "Content-Encoding")) {
      // Content-Length is set by the emit and never restored here once a
      // stage cleared it; Content-Encoding is carried by the no-compress mark
      // (ps_daemon_html_mark_no_compress).
    } else if (StringCaseEqual(name, "Cache-Control")) {
      char* cc = string_piece_to_pool_string(r->pool, value);
      if (cc == nullptr || ps_set_cache_control(r, cc) != NGX_OK) {
        return NGX_ERROR;
      }
    } else {
      ngx_table_elt_t* h = ps_daemon_html_push_line(r, name, value);
      if (h == nullptr) return NGX_ERROR;
      if (StringCaseEqual(name, "ETag")) out->etag = h;
    }
  }
  if (DaemonHtmlAnswerContentLength(state->answer) < 0) {
    out->content_length_n = -1;  // A 304.
  }
  return NGX_OK;
}

// One line of a stored page's answer (kAsOrigin), set on the response as
// nginx's proxy module sets a line it received from an upstream, so that
// nginx's own filters see it as they see a miss's: Content-Type and
// Content-Length go to their fields (the type's charset parameter split off
// as ngx_http_upstream_copy_content_type does), Cache-Control and Link are
// chained into their field lists, Expires and Location get their shortcut,
// and the server's own lines (Date, Server and the transport lines) are left
// to the server.  NGX_ERROR when the pool is exhausted.
ngx_int_t ps_daemon_html_set_origin_line(ngx_http_request_t* r,
                                         StringPiece name, StringPiece value) {
  ngx_http_headers_out_t* out = &r->headers_out;
  if (StringCaseEqual(name, HttpAttributes::kContentType)) {
    // NUL-terminated, as the scan below (nginx's own) expects.
    char* type = string_piece_to_pool_string(r->pool, value);
    if (type == nullptr) return NGX_ERROR;
    out->content_type.data = reinterpret_cast<u_char*>(type);
    out->content_type.len = value.size();
    out->content_type_len = value.size();
    out->content_type_lowcase = nullptr;
    ngx_str_null(&out->charset);
    for (u_char* p = out->content_type.data; *p != '\0'; ++p) {
      if (*p != ';') continue;
      u_char* last = p;
      while (*++p == ' ') {
      }
      if (*p == '\0') break;
      if (ngx_strncasecmp(
              p, reinterpret_cast<u_char*>(const_cast<char*>("charset=")), 8) !=
          0) {
        continue;
      }
      p += 8;
      out->content_type_len = last - out->content_type.data;
      if (*p == '"') ++p;
      last = out->content_type.data + out->content_type.len;
      if (last > p && *(last - 1) == '"') --last;
      out->charset.len = last - p;
      out->charset.data = p;
      break;
    }
    return NGX_OK;
  }
  if (StringCaseEqual(name, HttpAttributes::kContentLength)) {
    int64 length = -1;
    if (!StringToInt64(value, &length) || length < 0) return NGX_ERROR;
    out->content_length_n = length;
    return NGX_OK;
  }
  if (StringCaseEqual(name, HttpAttributes::kDate) ||
      StringCaseEqual(name, HttpAttributes::kServer) ||
      StringCaseEqual(name, HttpAttributes::kConnection) ||
      StringCaseEqual(name, "Keep-Alive") ||
      StringCaseEqual(name, HttpAttributes::kTransferEncoding)) {
    return NGX_OK;
  }
  ngx_table_elt_t* h = ps_daemon_html_push_line(r, name, value);
  if (h == nullptr) return NGX_ERROR;
  if (StringCaseEqual(name, HttpAttributes::kCacheControl)) {
#if defined(nginx_version) && nginx_version >= 1023000
    ngx_table_elt_t** next = &out->cache_control;
    while (*next != nullptr) next = &(*next)->next;
    *next = h;
#else
    if (out->cache_control.elts == nullptr &&
        ngx_array_init(&out->cache_control, r->pool, 1,
                       sizeof(ngx_table_elt_t*)) != NGX_OK) {
      return NGX_ERROR;
    }
    ngx_table_elt_t** slot =
        static_cast<ngx_table_elt_t**>(ngx_array_push(&out->cache_control));
    if (slot == nullptr) return NGX_ERROR;
    *slot = h;
#endif
  } else if (StringCaseEqual(name, HttpAttributes::kExpires)) {
    out->expires = h;
  } else if (StringCaseEqual(name, HttpAttributes::kLocation)) {
    out->location = h;
#if defined(nginx_version) && nginx_version >= 1023000
  } else if (StringCaseEqual(name, HttpAttributes::kLink)) {
    ngx_table_elt_t** next = &out->link;
    while (*next != nullptr) next = &(*next)->next;
    *next = h;
#endif
  }
  return NGX_OK;
}

namespace html_rewrite {
// The module's HTML body filter (below): a hit's page enters the body chain
// here, at the filter that captured it on the miss.
ngx_int_t ps_html_rewrite_body_filter(ngx_http_request_t* r, ngx_chain_t* in);
}  // namespace html_rewrite

// The serve's port: sends the Markdown answer from the content phase.
class NgxDaemonHtmlServePort : public DaemonHtmlPort {
 public:
  NgxDaemonHtmlServePort(ngx_http_request_t* r, PsDaemonHtmlRequest* state,
                         DaemonHtmlEngine* engine)
      : r_(r), state_(state), engine_(engine) {}

  ngx_int_t rc() const { return rc_; }

  void MarkNoCompress() override { mark_no_compress_ = true; }

  bool CodedAnswerReplacedByPlain() const override {
    return state_->coded_fallback;
  }
  bool MaySendPlainInstead() const override { return true; }

  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& result,
                               bool head) override {
    // A GET may carry a body; it is discarded before this answer is sent.
    ps_discard_request_body(r_);
    if (ps_daemon_html_reset_headers(r_) != NGX_OK) {
      return false;
    }
    state_->answer = result;
    state_->engine = engine_;
    r_->headers_out.status = result.status;
    const int64 length = DaemonHtmlAnswerContentLength(result);
    r_->headers_out.content_length_n = length;
    bool conflict = false;
    if ((mark_no_compress_ &&
         ps_daemon_html_mark_no_compress(r_, state_) != NGX_OK) ||
        ps_daemon_html_enforce_markdown(r_, state_, &conflict) != NGX_OK) {
      ps_daemon_html_undo_no_compress(r_, state_);
      ps_daemon_html_reset_headers(r_);
      return false;
    }
    state_->markdown = true;
    // The engine answered the conditionals itself: nginx's not-modified
    // filter must not give a second opinion, and no range is served.
    r_->disable_not_modified = 1;
    r_->allow_ranges = 0;
    rc_ = ngx_http_send_header(r_);
    if (rc_ == NGX_ERROR || rc_ > NGX_OK || r_->header_only || head ||
        result.status != NGX_HTTP_OK) {
      return true;
    }
    // The header stages replaced the coded copy by the plain one.
    const GoogleString& body =
        state_->coded_fallback ? result.plain_body : result.body;
    ngx_buf_t* buf = static_cast<ngx_buf_t*>(ngx_calloc_buf(r_->pool));
    if (buf == nullptr) {
      rc_ = NGX_ERROR;
      return true;
    }
    if (!body.empty()) {
      u_char* copy = static_cast<u_char*>(ngx_palloc(r_->pool, body.size()));
      if (copy == nullptr) {
        rc_ = NGX_ERROR;
        return true;
      }
      ngx_memcpy(copy, body.data(), body.size());
      // The pool holds the body from here on; the state keeps the headers.
      state_->answer.body.clear();
      state_->answer.plain_body.clear();
      buf->pos = copy;
      buf->last = copy + body.size();
      buf->temporary = 1;
    } else {
      buf->sync = 1;
    }
    buf->last_buf = 1;
    ngx_chain_t out;
    out.buf = buf;
    out.next = nullptr;
    // The latency histograms' end: the answer is complete and handed over;
    // the network write that follows is not the server's time.
    answer_end_us_ = DaemonHtmlLatencyNowUs();
    rc_ = ngx_http_output_filter(r_, &out);
    return true;
  }

  // When ClearAndEmitAllowlisted handed its answer's body to the output
  // filters (DaemonHtmlLatencyNowUs), 0 if it did not.
  int64 answer_end_us() const { return answer_end_us_; }

  // serve-cached-html: the stored page enters the module's own HTML
  // rewriter as a miss's body does.
  bool ServesAsOrigin() const override { return true; }

  // The stored page, answered from the content phase as nginx's static
  // handler answers a file: its lines set as an upstream's are
  // (ps_daemon_html_set_origin_line), then the header filter chain from the
  // top, whose stages ran after the store view was taken on the miss: the
  // origin-lines filter (which takes no store view for a hit), nginx's
  // headers filter (expires, add_header), then the module's HTML filter,
  // which starts the rewrite and drops the input Content-Length (the
  // rewritten page is sent chunked).  The page goes as one last buffer into
  // the module's HTML body filter, where a miss's body is captured: the body
  // filters ahead of it (ssi, sub) ran on the miss before the capture, and
  // gzip and those below it run on the rewriter's output, as on a miss.
  // Nothing that runs before the content phase on a miss runs again, and
  // nothing is recorded for the request.
  bool EmitAsOrigin(const DaemonHtmlServeResult& result) override {
    ps_request_ctx_t* ctx = ps_get_request_context(r_);
    if (ctx == nullptr || result.status != NGX_HTTP_OK ||
        ps_daemon_html_reset_headers(r_) != NGX_OK) {
      return false;
    }
    for (const auto& [name, value] : result.headers) {
      if (ps_daemon_html_set_origin_line(r_, name, value) != NGX_OK) {
        // Nothing has been sent: the request goes to the origin as a miss,
        // with no line of the answer left behind.
        ps_daemon_html_reset_headers(r_);
        return false;
      }
    }
    r_->headers_out.status = NGX_HTTP_OK;
    // The mark first, before any filter of this response runs.
    state_->served_from_cache = true;
    // The latency sample's outcome, before the page goes to the rewriter,
    // whose output's last buffer records it.
    DaemonHtmlAgentClassSlot* slot = ps_daemon_html_agent_class_slot(r_, false);
    if (slot != nullptr) {
      slot->set_latency_outcome(DaemonHtmlLatencyOutcome::kServed);
    }
    ctx->html_rewrite = true;
    // No second opinion on the conditionals (a conditional request is never
    // answered from the cache), and no range of the rewritten page.
    r_->disable_not_modified = 1;
    r_->allow_ranges = 0;
    // A GET may carry a body; it is discarded before this answer is sent.
    ps_discard_request_body(r_);
    rc_ = ngx_http_send_header(r_);
    if (rc_ == NGX_ERROR || rc_ > NGX_OK || r_->header_only) {
      return true;
    }
    ngx_buf_t* buf = static_cast<ngx_buf_t*>(ngx_calloc_buf(r_->pool));
    if (buf == nullptr) {
      rc_ = NGX_ERROR;
      return true;
    }
    if (!result.body.empty()) {
      u_char* copy =
          static_cast<u_char*>(ngx_palloc(r_->pool, result.body.size()));
      if (copy == nullptr) {
        rc_ = NGX_ERROR;
        return true;
      }
      ngx_memcpy(copy, result.body.data(), result.body.size());
      buf->pos = copy;
      buf->last = copy + result.body.size();
      buf->temporary = 1;
    } else {
      buf->sync = 1;
    }
    buf->last_buf = 1;
    ngx_chain_t out;
    out.buf = buf;
    out.next = nullptr;
    // Into the module's own HTML body filter, not the top of the body chain:
    // the body filters above it (ssi, sub, addition and the like, which nginx
    // runs before this module's) ran on the miss before the page was
    // captured, so they must not run on it again.  Below it everything runs
    // as on a miss, the rewriter's output included.
    rc_ = html_rewrite::ps_html_rewrite_body_filter(r_, &out);
    return true;
  }

  void RemoveClientConditionals() override {
    // Done for every request by the strip handler (POST_READ and REWRITE),
    // which keeps the stash the facts read.
  }

  // Kept in the client slot, which every internal redirect of the request
  // keeps (try_files or index to a front controller, a rewrite, a named
  // location).  Without a slot each pass decides on its own.
  DaemonHtmlGraceDecision GraceDecision() const override {
    const PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r_);
    return slot == nullptr ? DaemonHtmlGraceDecision::kUndecided : slot->grace;
  }
  void SetGraceDecision(DaemonHtmlGraceDecision decision) override {
    PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r_);
    if (slot != nullptr) slot->grace = decision;
  }
  void NoteHtmlCacheAnswer(const char* answer) override {
    PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r_);
    if (slot == nullptr || answer == nullptr) return;
    slot->html_cache_answer = strcmp(answer, "grace") == 0     ? "grace"
                              : strcmp(answer, "refresh") == 0 ? "refresh"
                                                               : "fresh";
  }
  void NoteHtmlCacheRule(const GoogleString& rule) override {
    PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r_);
    if (slot != nullptr) slot->html_cache_rule = rule;
  }

  void RunBlocking(DaemonHtmlCommit commit) override {
    if (g_daemon_html_store_runner != nullptr) {
      g_daemon_html_store_runner->RunBlocking(std::move(commit));
    }
  }

 private:
  ngx_http_request_t* r_;
  PsDaemonHtmlRequest* state_;
  DaemonHtmlEngine* engine_;
  bool mark_no_compress_ = false;
  int64 answer_end_us_ = 0;
  ngx_int_t rc_ = NGX_DECLINED;
};

// A serve parked while its volume reads run off the event thread: the
// engine's pending serve and the port it will emit through.  Owned by the
// read in flight until the request resumes, then by the request's state.
struct PsDaemonHtmlServeWait {
  PsDaemonHtmlServeWait(ngx_http_request_t* r, PsDaemonHtmlRequest* state,
                        DaemonHtmlEngine* engine)
      : r(r), state(state), engine(engine), port(r, state, engine) {}

  ngx_http_request_t* r;
  PsDaemonHtmlRequest* state;
  DaemonHtmlEngine* engine;
  NgxDaemonHtmlServePort port;
  DaemonHtmlPendingServe pending;
  // The request's context was released while the read ran (the client went
  // away): the request is not resumed, only let go.  Event thread only.
  bool orphaned = false;
  // DaemonHtmlAgentAnswerMayCount for the request's facts: a Markdown answer
  // counts as an agent page (ps_count_agent_class_answer).
  bool agent_answer_may_count = false;
  // DaemonHtmlLatencyLookedUp for the request's facts: whether a
  // fall-through's reason is the latency sample's outcome.
  bool latency_looked_up = false;
};

// The serve's decision, on the event thread, once its reads are done (or
// when it needed none): the answer's own result, or NGX_DECLINED to go on
// with the request as before.
ngx_int_t ps_daemon_html_finish_serve(ngx_http_request_t* r,
                                      PsDaemonHtmlRequest* state) {
  std::unique_ptr<PsDaemonHtmlServeWait> wait(state->serve_wait);
  state->serve_wait = nullptr;
  state->serve = PsDaemonHtmlRequest::Serve::kDone;
  if (wait == nullptr) return NGX_DECLINED;
  const DaemonHtmlServeResult result =
      wait->engine->FinishServe(std::move(wait->pending));
  if (wait->agent_answer_may_count && DaemonHtmlAgentAnswerCounts(result)) {
    ps_count_agent_class_answer(r, ps_get_srv_config(r)->server_context);
  }
  // The HTML cache latency histograms: what the cache did with the request,
  // and a Markdown answer's sample (an HTML page's is taken at its end).
  ps_daemon_html_latency_after_serve(r, result, wait->latency_looked_up,
                                     wait->port.answer_end_us());
  if (result.kind == DaemonHtmlServeResult::kFallThrough) {
    state->markdown = false;
    ps_daemon_html_undo_no_compress(r, state);
    return NGX_DECLINED;
  }
  return wait->port.rc();
}

// A serve read finished: on the event thread (NgxBaseFetch's pipe), the
// parked request resumes where it stopped, at the module's phase handler,
// whose next pass through the serve point decides.  As nginx's own thread
// handlers do: a request terminated meanwhile is only let go (its context,
// and with it the state, are gone; the wait is freed here, after the read).
void ps_daemon_html_serve_wake(void* sender) {
  auto* wait = static_cast<PsDaemonHtmlServeWait*>(sender);
  ngx_http_request_t* r = wait->r;
  ngx_connection_t* c = r->connection;
  r->main->blocked--;
  ps_worker_hold_release();
  const bool orphaned = wait->orphaned;
  if (orphaned) {
    delete wait;
  } else {
    // The context that owns the wait frees it, now or at its cleanup.
    wait->state->serve = PsDaemonHtmlRequest::Serve::kReady;
  }
  if (g_event_loop_ended) {
    // The worker exits: its event loop is over, nothing resumes.
    return;
  }
  ngx_http_set_log_request(c->log, r);
  // The context was released: only nginx's terminate does that while the
  // request is blocked (its cleanup runs before it defers on the blocked
  // count, on every nginx version), and it left the request to its
  // finalizer, which the connection's write handler runs now.
  if (orphaned) {
    c->write->handler(c->write);
    return;
  }
#if defined(nginx_version) && nginx_version >= 1025004
  if (r->main->terminated) {
    c->write->handler(c->write);
    return;
  }
#endif
  if (r->done) {
    // Finalized meanwhile, as nginx's own thread handlers check here.  Not
    // reached by any path known: every finalize of a parked request has
    // c->error set and goes through terminate (the branches above).
    c->write->handler(c->write);
    return;
  }
  // The request moved on while it was parked (a post_action redirect after
  // a client abort zeroes the module contexts without a cleanup): its own
  // handlers drive it now, and the wait goes with the context that owns it.
  const ps_request_ctx_t* ctx = ps_get_request_context(r);
  if (ctx == nullptr || ctx->daemon_html != wait->state) {
    return;
  }
  r->read_event_handler = ngx_http_block_reading;
  r->write_event_handler = ngx_http_core_run_phases;
  ngx_http_core_run_phases(r);
  ngx_http_run_posted_requests(c);
}

// Whether the request comes through the serve point again after its reads:
// its context is the one the first pass made.
bool ps_daemon_html_serve_resumes(const ps_request_ctx_t* ctx) {
  return ctx != nullptr && ctx->daemon_html != nullptr &&
         ctx->daemon_html->serve == PsDaemonHtmlRequest::Serve::kReady;
}

// THE SERVE POINT, ahead of the in-place gate: NGX_DECLINED to go on with
// the request as before, NGX_DONE while the request is parked for its reads,
// any other value the answer's own result.  The gates and the request policy
// run here, inline (PrepareServe); the volume reads never do: they are
// posted to the serve-read queue, the request is parked (held by a reference
// and by nginx's blocked count, which keeps a request whose client went away
// alive until the read is done), and it comes back through here once they
// finished (ps_daemon_html_serve_wake), to be decided with the time and the
// purge state at that moment (FinishServe).  A read the queue turns away is
// a request for the origin.
ngx_int_t ps_daemon_html_serve(ngx_http_request_t* r, ps_srv_conf_t* cfg_s,
                               ps_request_ctx_t* ctx,
                               const RewriteOptions* options,
                               const GoogleUrl& url) {
  if (ctx->daemon_html != nullptr) {
    switch (ctx->daemon_html->serve) {
      case PsDaemonHtmlRequest::Serve::kReady:
        return ps_daemon_html_finish_serve(r, ctx->daemon_html);
      case PsDaemonHtmlRequest::Serve::kWaiting:
        // Never reached: a parked request does not run its phases.
        DCHECK(false);
        return NGX_DONE;
      case PsDaemonHtmlRequest::Serve::kDone:
        return NGX_DECLINED;
      case PsDaemonHtmlRequest::Serve::kNone:
        break;
    }
  }
  // The client's method (a later pass may run as GET for a client's POST).
  // An internal pass goes on to the engine, which evaluates a vouched hop
  // like a main request and counts every other refusal.
  // A post_action pass runs after the request was answered: nothing to
  // serve, and no read may hold it.
  const ngx_uint_t method = ps_daemon_html_client_method(r, nullptr);
  if (r != r->main || r->post_action ||
      (method != NGX_HTTP_GET && method != NGX_HTTP_HEAD)) {
    return NGX_DECLINED;
  }
  NgxServerContext* server_context = cfg_s->server_context;
  DaemonHtmlEngine* engine = server_context->daemon_html_engine();
  if (engine == nullptr ||
      engine->config().mode < DaemonHtmlMode::kServeVariants ||
      !engine->config().agent_optimize) {
    return NGX_DECLINED;
  }
#if (nginx_version < NGINX_1_13_10)
  // Before nginx 1.13.4 this handler runs in PREACCESS, and only the module's
  // reordering of the phase engine puts it after the access phase.  Before
  // 1.13.10 an in-memory upstream subrequest (SSI include set=) sends no
  // header, so a page with its output in it could not be kept from being
  // stored (ps_html_rewrite_header_filter).  Nothing is served from the cache
  // there rather than depend on either, and nothing is stored there either
  // (ps_start_daemon_html_recording), so a later upgrade has no entry from
  // such a server to serve.
  static bool logged = false;
  if (!logged) {
    logged = true;
    ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                  "pagespeed: DaemonHtmlCache serves and stores nothing "
                  "before nginx 1.13.10; requests go to the origin");
  }
  return NGX_DECLINED;
#endif
  DaemonHtmlRequestFacts facts;
  ps_daemon_html_request_facts(r, server_context,
                               GoogleUrl(ps_determine_url(r)), &facts,
                               /*at_precontent=*/true);
  facts.options_enabled_and_allowed =
      options->enabled() && options->IsAllowed(url.Spec());
  PsDaemonHtmlRequest* state = ps_daemon_html_state(ctx);
  auto wait = std::make_unique<PsDaemonHtmlServeWait>(r, state, engine);
  wait->latency_looked_up = DaemonHtmlLatencyLookedUp(
      facts, engine->effective_mode() == DaemonHtmlMode::kServeCachedHtml);
  wait->agent_answer_may_count = DaemonHtmlAgentAnswerMayCount(facts);
  wait->pending = engine->PrepareServe(facts, &wait->port);
  if (!wait->pending.needs_read()) {
    // Decided without a read.
    state->serve_wait = wait.release();
    return ps_daemon_html_finish_serve(r, state);
  }
  PsDaemonHtmlServeWait* parked = wait.get();
  auto read = [parked] { parked->pending.Read(); };
  auto hand_back = [parked] {
    // False only when the event channel is gone, which happens once the
    // worker exits; otherwise the request would stay parked, so say so.
    if (!NgxBaseFetch::PostServeRead(parked)) {
      LOG(ERROR) << "pagespeed: a finished HTML cache read could not be "
                    "handed back to the event loop";
    }
  };
  if (g_daemon_html_serve_reader == nullptr ||
      !g_daemon_html_serve_reader->Post(std::move(read),
                                        std::move(hand_back))) {
    // No room for the read: the origin answers, counted as the fall-through
    // serve_queue_full (and daemon_html_read_queue_full); the reads are
    // dropped unrun.
    state->serve = PsDaemonHtmlRequest::Serve::kDone;
    engine->NoteServeQueueFull(std::move(wait->pending));
    DaemonHtmlServeResult queue_full;
    queue_full.reason = "serve_queue_full";
    ps_daemon_html_latency_after_serve(r, queue_full, wait->latency_looked_up,
                                       0);
    return NGX_DECLINED;
  }
  // The read in flight owns it from here (ps_daemon_html_serve_wake).
  state->serve_wait = wait.release();
  state->serve = PsDaemonHtmlRequest::Serve::kWaiting;
  r->main->count++;
  r->main->blocked++;
  ps_worker_hold_acquire();
  // A client that goes away meanwhile ends the request (nginx's terminate,
  // deferred by the blocked count until the read is done).
  r->read_event_handler = ngx_http_test_reading;
  r->write_event_handler = ngx_http_request_empty_handler;
  return NGX_DONE;
}

void ps_release_request_context(void* data) {
  ps_request_ctx_t* ctx = static_cast<ps_request_ctx_t*>(data);

  // proxy_fetch deleted itself if we called Done(), but if an error happened
  // before then we need to tell it to delete itself.
  //
  // If this is a resource fetch then proxy_fetch was never initialized.
  if (ctx->proxy_fetch != nullptr) {
    if (ctx->base_fetch != nullptr) {
      ctx->base_fetch->Abandon();
    }
    ctx->proxy_fetch->Done(false /* failure */);
    ctx->proxy_fetch = nullptr;
  }

  if (ctx->inflater_ != nullptr) {
    delete ctx->inflater_;
    ctx->inflater_ = nullptr;
  }

  if (ctx->daemon_html_recording != nullptr) {
    ctx->daemon_html_recording->Finish(true /* the body never ended here */);
    delete ctx->daemon_html_recording;
    ctx->daemon_html_recording = nullptr;
  }
  // A parked serve: a read still in flight keeps its wait, which the
  // hand-back frees (the request is let go then, not resumed); a wait whose
  // read is done but that was never decided is freed here.
  if (ctx->daemon_html != nullptr && ctx->daemon_html->serve_wait != nullptr) {
    PsDaemonHtmlServeWait* wait = ctx->daemon_html->serve_wait;
    ctx->daemon_html->serve_wait = nullptr;
    if (ctx->daemon_html->serve == PsDaemonHtmlRequest::Serve::kWaiting) {
      wait->orphaned = true;
    } else {
      delete wait;
    }
  }
  // After the recording, which borrows its port.
  delete ctx->daemon_html;
  ctx->daemon_html = nullptr;

  if (ctx->driver != nullptr) {
    ctx->driver->Cleanup();
    ctx->driver = nullptr;
  }

  if (ctx->recorder != nullptr) {
    // Deletes recorder.
    ctx->recorder->DoneAndSetHeaders(nullptr, false /* incomplete response */);
    ctx->recorder = nullptr;
  }

  delete ctx->origin_caching_headers;
  ctx->origin_caching_headers = nullptr;
  delete ctx->origin_headers;
  ctx->origin_headers = nullptr;

  ps_release_base_fetch(ctx);
  delete ctx;
}

// Notes that a request was left to the server although a handler path
// matched it.  Reported at most once a minute per worker, on the cycle log:
// the request itself is deliberately not part of the message.
void ps_note_admin_route_declined() {
  static time_t last_report = 0;
  static ngx_uint_t unreported = 0;
  ++unreported;
  const time_t now = ngx_time();
  if (last_report != 0 && now - last_report < 60) {
    return;
  }
  ngx_log_error(NGX_LOG_INFO, ngx_cycle->log, 0,
                "pagespeed: left %ui request(s) to the server: the server "
                "and the module did not select the same handler for them",
                unreported);
  last_report = now;
  unreported = 0;
}

// Routes admin-style URLs: statistics, global statistics, console, messages,
// admin, and global admin. Returns nullopt if the request selects none.
std::optional<RequestRouting::Response> ps_route_admin_url(
    ngx_http_request_t* r, const GoogleUrl& url,
    const NgxRewriteOptions* options, bool client_is_loopback) {
  // The decision lives in NgxDecideAdminRoute (unit-tested).  The handler is
  // selected from nginx's own normalized URI -- the one the `location`
  // blocks that guard these paths were matched against -- with `location`
  // semantics: exact for every handler, plus the subtree below the two admin
  // handlers.  The path of the URL parsed for this request has to select the
  // same handler, and its host has to be the one nginx chose the server block
  // by; a request nginx redirected internally and a subrequest are left to the
  // server.
  NgxAdminHandlerPaths paths;
  paths.statistics = options->statistics_path();
  paths.global_statistics = options->global_statistics_path();
  paths.console = options->console_path();
  paths.messages = options->messages_path();
  paths.admin = options->admin_path();
  paths.global_admin = options->global_admin_path();
  const StringPiece server_uri = str_to_string_piece(r->uri);
  const StringPiece module_path = url.PathSansQuery();
  const bool server_redirected = r->internal || r != r->main;

  // A handler whose own access check refuses the request is taken out and
  // the lookup repeated, so a later handler on a matching path still gets
  // its turn.  Each pass removes one handler: at most six passes.
  for (;;) {
    const NgxAdminRoute route =
        NgxDecideAdminRoute(server_uri, module_path, server_redirected,
                            ps_determine_host(r), url.Host(), paths);
    if (route.declined) {
      ps_note_admin_route_declined();
      return std::nullopt;
    }
    switch (route.handler) {
      case NgxAdminHandler::kNone:
        return std::nullopt;
      case NgxAdminHandler::kStatistics:
        if (options->StatisticsAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kStatistics;
        }
        paths.statistics = StringPiece();
        break;
      case NgxAdminHandler::kGlobalStatistics:
        if (options->GlobalStatisticsAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kGlobalStatistics;
        }
        paths.global_statistics = StringPiece();
        break;
      case NgxAdminHandler::kConsole:
        if (options->ConsoleAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kConsole;
        }
        paths.console = StringPiece();
        break;
      case NgxAdminHandler::kMessages:
        if (options->MessagesAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kMessages;
        }
        paths.messages = StringPiece();
        break;
      case NgxAdminHandler::kAdmin:
        if (options->AdminAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kAdmin;
        }
        paths.admin = StringPiece();
        break;
      case NgxAdminHandler::kGlobalAdmin:
        if (options->GlobalAdminAccessAllowed(url, client_is_loopback)) {
          return RequestRouting::kGlobalAdmin;
        }
        paths.global_admin = StringPiece();
        break;
    }
  }
}

bool ps_is_cache_purge_request(ngx_http_request_t* r,
                               const NgxRewriteOptions* options) {
  return IsPurgeRequest(str_to_string_piece(r->method_name),
                        options->enable_cache_purge(), options->purge_method());
}

bool ps_is_beacon_request(ngx_http_request_t* r, const GoogleUrl& url,
                          const NgxRewriteOptions* options) {
  const GoogleString& beacon_url =
      ps_is_https(r) ? options->beacon_url().https : options->beacon_url().http;
  return url.PathSansQuery() == StringPiece(beacon_url);
}

// Returns the textual client IP for `r`. nginx pre-populates
// connection->addr_text on accept; copy that ngx_str_t into GoogleString.
// Empty if unavailable.
GoogleString ps_client_ip_for_admin_warning(ngx_http_request_t* r) {
  if (r == nullptr || r->connection == nullptr) {
    return GoogleString();
  }
  const ngx_str_t& addr = r->connection->addr_text;
  if (addr.data == nullptr || addr.len == 0) {
    return GoogleString();
  }
  return GoogleString(reinterpret_cast<const char*>(addr.data), addr.len);
}

// True when the admin request `r` can only have been made on the server
// itself: the connection's own socket peer, which no module rewrites, and the
// client address nginx settled on (realip, the module's self-fetch label) are
// both loopback, and the request was not relayed.  A connection without a
// stream socket of its own, or whose peer cannot be read, has no peer to
// judge and is not local; a Unix-socket peer is not a loopback address.
bool ps_admin_request_is_local(ngx_http_request_t* r) {
  ngx_connection_t* c = r->connection;
  if (c == nullptr || c->sockaddr == nullptr) {
    return false;
  }
  bool socket_peer_is_loopback = false;
  if (c->fd != static_cast<ngx_socket_t>(-1) && !c->shared &&
      c->type == SOCK_STREAM) {
    struct sockaddr_storage peer;
    socklen_t len = sizeof(peer);
    socket_peer_is_loopback =
        getpeername(c->fd, reinterpret_cast<struct sockaddr*>(&peer), &len) ==
            0 &&
        LoopbackRouteFetcher::IsLoopbackAddr(
            reinterpret_cast<const struct sockaddr*>(&peer));
  }
  const bool settled_address_is_loopback =
      LoopbackRouteFetcher::IsLoopbackAddr(c->sockaddr);
#if defined(nginx_version) && nginx_version >= 1017006
  bool relayed = c->proxy_protocol != nullptr;
#else
  bool relayed = c->proxy_protocol_addr.len != 0;
#endif
  NgxListIterator it(&(r->headers_in.headers.part));
  for (ngx_table_elt_t* header = it.Next(); !relayed && header != nullptr;
       header = it.Next()) {
    relayed = IsProxyForwardingHeader(str_to_string_piece(header->key));
  }
  return AdminRequestIsLocal(socket_peer_is_loopback,
                             settled_address_is_loopback, relayed);
}

// Emit the shared admin-exposure warning for an nginx admin request, mapping
// the RequestRouting category to the AdminHandlerFamily + URL handler name.
void ps_warn_admin_exposure(ngx_http_request_t* r,
                            NgxServerContext* server_context,
                            RequestRouting::Response category) {
  AdminHandlerFamily family = AdminHandlerFamily::kAdmin;
  const char* name = "pagespeed_admin";
  switch (category) {
    case RequestRouting::kStatistics:
      family = AdminHandlerFamily::kStatistics;
      name = "mod_pagespeed_statistics";
      break;
    case RequestRouting::kGlobalStatistics:
      family = AdminHandlerFamily::kGlobalStatistics;
      name = "mod_pagespeed_global_statistics";
      break;
    case RequestRouting::kConsole:
      family = AdminHandlerFamily::kConsole;
      name = "pagespeed_console";
      break;
    case RequestRouting::kMessages:
      family = AdminHandlerFamily::kMessages;
      name = "mod_pagespeed_message";
      break;
    case RequestRouting::kAdmin:
      family = AdminHandlerFamily::kAdmin;
      name = "pagespeed_admin";
      break;
    case RequestRouting::kGlobalAdmin:
      family = AdminHandlerFamily::kGlobalAdmin;
      name = "pagespeed_global_admin";
      break;
    default:
      // Defensive: only the admin/statistics families should reach here.
      break;
  }
  WarnIfNonLoopbackAdminAccess(ps_client_ip_for_admin_warning(r), family, name,
                               server_context->message_handler(),
                               server_context->config()->public_admin_access());
}

// THE PASS THE REQUEST LINE STARTED.  The module answers the request line's
// URL itself (a .pagespeed. resource, a MapProxyDomain path, a cache purge)
// only on the pass that request line started.  A pass after an internal
// redirect (error_page, try_files, index, a named location,
// X-Accel-Redirect) is served by the server for its own target; a rewrite in
// the rewrite phases keeps the pass.  The mark is set in POST_READ, in the
// context slot of the etag filter module, which keeps no context of its own.
char ps_request_line_pass_mark;

ngx_int_t ps_request_line_pass_post_read_handler(ngx_http_request_t* r) {
  if (r == r->main) {
    ngx_http_set_ctx(r, &ps_request_line_pass_mark, ngx_pagespeed_etag_filter);
  }
  return NGX_DECLINED;
}

bool ps_on_request_line_pass(ngx_http_request_t* r) {
  return r == r->main &&
         ngx_http_get_module_ctx(r, ngx_pagespeed_etag_filter) ==
             &ps_request_line_pass_mark;
}

// Set us up for processing a request.  Creates a request context and determines
// which handler should deal with the request.
RequestRouting::Response ps_route_request(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);

  if (ps_disabled(cfg_s)) {
    // Not enabled for this server block.
    return RequestRouting::kPagespeedDisabled;
  }

  if (ngx_terminate || g_event_loop_ended) {
    return RequestRouting::kError;
  }
  if (r->err_status != 0) {
    return RequestRouting::kErrorResponse;
  }

  GoogleString url_string = ps_determine_url(r);
  GoogleUrl url(url_string);

  if (!url.IsWebValid()) {
    ngx_log_error(NGX_LOG_ERR, r->connection->log, 0, "invalid url");

    // Let nginx deal with the error however it wants; we will see a NULL ctx in
    // the body filter or content handler and do nothing.
    return RequestRouting::kInvalidUrl;
  }

  if (is_pagespeed_subrequest(r)) {
    return RequestRouting::kPagespeedSubrequest;
  }
  if (url.PathSansLeaf() ==
      dynamic_cast<NgxRewriteDriverFactory*>(cfg_s->server_context->factory())
          ->static_asset_prefix()) {
    return RequestRouting::kStaticContent;
  }

  const NgxRewriteOptions* global_options = cfg_s->server_context->config();

  // Strict-admin gate (opt-in, default off): decide loopback from the validated
  // connection IP, never the client-controlled Host header. With
  // StrictAdminAccess disabled the 3-arg AccessAllowed() overloads behave
  // exactly like the 2-arg forms, so this is a no-op for existing configs.
  const bool client_is_loopback =
      IsLoopbackClientIp(ps_client_ip_for_admin_warning(r));
  if (auto admin_response =
          ps_route_admin_url(r, url, global_options, client_is_loopback)) {
    return *admin_response;
  }
  if (ps_on_request_line_pass(r) &&
      ps_is_cache_purge_request(r, global_options)) {
    return RequestRouting::kCachePurge;
  }
  if (ps_is_beacon_request(r, url, global_options)) {
    return RequestRouting::kBeacon;
  }

  // Opt-in counter endpoint (experimental). Only match GET/HEAD
  // when the mode is non-off; POST/other methods and mode==off fall through to
  // normal handling (so they 404). The token/coarse-vs-exact/hide decision is
  // made in the handler. The fixed well-known path is not an operator option.
  {
    const GoogleString& counter_mode =
        global_options->web_bot_auth_public_counter();
    if ((counter_mode == "public" || counter_mode == "private") &&
        (r->method & (NGX_HTTP_GET | NGX_HTTP_HEAD)) &&
        url.PathSansQuery() == "/.well-known/webbotauth-counter") {
      return RequestRouting::kWebBotAuthCounter;
    }
  }

  return RequestRouting::kResource;
}

// Forward declaration — defined later in this file.
bool ps_request_body_to_string_piece(ngx_http_request_t* r, StringPiece* out);

// Feeds the Web-Bot-Auth verdict already computed at PREACCESS into PageSpeed's
// own bot detection, so a signed agent presenting a browser user-agent is
// classified as the automated client it is. Gated on the default-off
// WebBotAuthBotDetection directive: without it, the verdict keeps reaching
// nothing but $x_verified_bot and the opt-in counters, which is the
// observe-only contract every existing WebBotAuth deployment relies on.
//
// Reads the stored verdict only -- no verification work happens here. Must be
// called after SetRequestHeaders, which recreates the driver's
// RequestProperties and would otherwise discard the verdict. Both directives
// are kServerScope, so the server config is the right place to read them, and
// it is the same config the preaccess handler and the $x_verified_bot variable
// consult.
void ps_apply_webbotauth_verdict(ngx_http_request_t* r, ps_srv_conf_t* cfg_s,
                                 RewriteDriver* driver) {
  const NgxRewriteOptions* config = cfg_s->server_context->config();
  if (config == nullptr || !config->web_bot_auth() ||
      !config->web_bot_auth_bot_detection()) {
    return;
  }
  if (ps_webbotauth_signature_verified(r)) {
    driver->SetWebBotAuthVerdict(true);
  }
}

namespace {

// The request-side strings the daemon serve request borrows from.  The
// request outlives the one Serve() call they feed; the record arm keeps its
// own copies for the same reason (the recorder outlives the handler).
struct PsDaemonServeRequestStrings {
  GoogleString url;
  GoogleString host;
  GoogleString scheme;
  GoogleString site;
  GoogleString accept;
  GoogleString user_agent;
  GoogleString save_data;
  GoogleString accept_encoding;
  GoogleString sec_ch_dpr;
  GoogleString if_none_match;
  GoogleString if_modified_since;
  GoogleString cache_control;
  GoogleString pragma;
  GoogleString origin;
  GoogleString sec_fetch_site;
};

// Fills the daemon serve request the way the record arm fills its own: the
// URL the rest of the module already agreed on (PageSpeed parameters
// stripped, X-Forwarded-Proto honoured -- the SAME source the record key
// uses), the five capability headers verbatim with absent meaning empty,
// the client's conditionals verbatim, and the raw Cache-Control and Pragma
// values, which the arm reads (see ServeRequestForcesRevalidation).  The site
// is the one of the server block that admitted the request, from its
// server-scope fragment (`server_fragment`), never from anything the request
// says.
//
// The headers and the URL come in ALREADY PARSED from the resource handler:
// re-reading them off the request would be a second RequestHeaders
// construction and a second URL parse on every in-place request, including
// every fall-through.
void BuildDaemonServeRequest(const RequestHeaders& request_headers,
                             const GoogleUrl& full_url,
                             const GoogleString& server_fragment,
                             PsDaemonServeRequestStrings* strings,
                             DaemonServeRequest* out) {
  full_url.PathAndLeaf().CopyToString(&strings->url);
  full_url.HostAndPort().CopyToString(&strings->host);
  full_url.Scheme().CopyToString(&strings->scheme);
  strings->site = SiteIdFromServerFragment(server_fragment);

  // LookupJoined, not Lookup1: a comma-split header is several map values,
  // which Lookup1 reports as absent.  For the capability headers
  // ("image/avif,image/webp,*/*", "gzip, deflate, br") the arms would
  // classify every such request as a no-capability client; for
  // Cache-Control ("no-cache, no-store") the forced reload would read as
  // not asked.  EVERY request-header read in this function is joined.
  strings->accept = request_headers.LookupJoined(HttpAttributes::kAccept);
  strings->user_agent =
      request_headers.LookupJoined(HttpAttributes::kUserAgent);
  strings->save_data = request_headers.LookupJoined("Save-Data");
  strings->accept_encoding =
      request_headers.LookupJoined(HttpAttributes::kAcceptEncoding);
  strings->sec_ch_dpr = request_headers.LookupJoined("Sec-CH-DPR");
  strings->if_none_match =
      request_headers.LookupJoined(HttpAttributes::kIfNoneMatch);
  strings->if_modified_since =
      request_headers.LookupJoined(HttpAttributes::kIfModifiedSince);

  out->url = strings->url;
  out->hostname = strings->host;
  out->scheme = strings->scheme;
  out->site = strings->site;
  out->accept = strings->accept;
  out->user_agent = strings->user_agent;
  out->save_data = strings->save_data;
  out->accept_encoding = strings->accept_encoding;
  out->sec_ch_dpr = strings->sec_ch_dpr;
  out->if_none_match = strings->if_none_match;
  out->if_modified_since = strings->if_modified_since;

  // The reload directives, handed over raw: whether they mean a forced
  // reload, and whether that bypasses the cache at all, is the arm's call
  // (DecideClientDirectives and the location's IgnoreClientDirectives), so
  // the three ports cannot drift.
  strings->cache_control =
      request_headers.LookupJoined(HttpAttributes::kCacheControl);
  strings->pragma = request_headers.LookupJoined(HttpAttributes::kPragma);
  out->cache_control = strings->cache_control;
  out->pragma = strings->pragma;

  // A request carrying Origin is a CORS request, which the arm leaves to the
  // plain path (daemon_serve_reason::kCorsRequest) unless it is one to the
  // page's own origin (RequestIsSameOrigin).  With headers dropped, a second
  // line of either one may be missing, so the browser's word is not used.
  strings->origin = request_headers.LookupJoined(HttpAttributes::kOrigin);
  out->origin = strings->origin;
  if (!request_headers.HeadersOverflowed()) {
    strings->sec_fetch_site =
        request_headers.LookupJoined(HttpAttributes::kSecFetchSite);
  }
  out->sec_fetch_site = strings->sec_fetch_site;
}

// The names this request's server{} block is configured with, as copied
// when the configuration was loaded (NgxCollectConfiguredHostNames).  nginx's
// own server_names array is gone by the time a request runs, so this never
// touches it.  Empty for a server block without pagespeed options.
ConfiguredHostNames NgxConfiguredHostNames(ngx_http_request_t* r) {
  const ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (cfg_s == nullptr || cfg_s->host_names == nullptr) {
    return ConfiguredHostNames();
  }
  return *cfg_s->host_names;
}

// Answers an in-place request from the daemon's volume when it has one.
// Returns NGX_DECLINED when it did not answer -- the caller then falls
// through to the record marking, byte-for-byte as today.  Any other return
// is the send's own result, which ps_resource_handler returns to nginx.
//
// The reader is constructed, used and destroyed entirely inside this call,
// on the event thread: the volume close in the worker exit hook runs on the
// same thread after the record pool is shut down, so no reader outlives it
// and no factory call can be in flight at the close.  Never re-run the
// startup check on a live adapter.
ngx_int_t PsServeFromDaemonSubstrate(ngx_http_request_t* r,
                                     ps_srv_conf_t* cfg_s,
                                     const RequestHeaders& request_headers,
                                     const GoogleUrl& full_url,
                                     const RewriteOptions& options) {
  // GET and HEAD only: a POST is never answered from the volume.  The
  // handler's own gates have already excluded subrequests; retested here so
  // the function is honest on its own.
  if (r != r->main ||
      (r->method != NGX_HTTP_GET && r->method != NGX_HTTP_HEAD)) {
    return NGX_DECLINED;
  }

  NgxServerContext* server_context = cfg_s->server_context;
  // A null reader is ordinary: no log line, no alarm.  The skew class and
  // the fall-through counter are recorded exactly as Apache does, and the
  // record side posts the rate-limited open when its own factory returns
  // null -- nothing more is posted from here.
  std::unique_ptr<DaemonServeReader> reader(
      MakeDaemonServeReaderIfOpen(server_context->daemon_adapter()));
  DaemonServeStats* serve_stats = server_context->daemon_serve_stats();
  if (reader == nullptr) {
    if (serve_stats != nullptr) {
      serve_stats->Record(kPsServeClassOriginalSkew);
    }
    server_context->rewrite_stats()->ipro_daemon_fallthrough()->Add(1);
    return NGX_DECLINED;
  }

  // The operator's switch for the optimizer's stored compressed copies
  // (pagespeed DaemonServeStoredEncodings), per server block.  Off, the arm
  // selects and labels exactly as it always has.
  const NgxRewriteOptions* config = server_context->config();
  reader->set_serve_stored_encodings(config != nullptr &&
                                     config->daemon_serve_stored_encodings());
  // The client directives that change nothing (pagespeed
  // IgnoreClientDirectives), as the request's location has them.
  reader->set_ignored_client_directives(options.ignored_client_directives());
  // InPlaceCorsGuard: a CORS request is not answered from the volume.
  reader->set_cors_guard(config == nullptr || config->in_place_cors_guard());
  // An entry an admin purge covers is not served.
  reader->set_purge_fence(server_context->file_purge_fence());
  // Lets the arm notice, while it serves a stored original, that the URL's
  // optimized copy has gone missing.  This worker process's own limiter:
  // one look per URL per window.  The look is one more read of the mapped
  // volume, like the selection it follows; the notification it can lead to
  // is posted below, never sent from this thread.
  reader->set_heal_notify_limiter(ProcessDaemonHealNotifyLimiter());

  PsDaemonServeRequestStrings strings;
  DaemonServeRequest serve_request;
  // The block's own server context: ps_merge_srv_conf set its derived
  // fragment there when the block has none of its own.
  BuildDaemonServeRequest(request_headers, full_url,
                          server_context->global_options()->cache_fragment(),
                          &strings, &serve_request);
  // A file that a page names with an integrity hash is not changed.
  bool vary_on_origin;
  reader->set_original_only(server_context->MustServeOriginal(
      full_url, serve_request.origin, serve_request.sec_fetch_site,
      &vary_on_origin));
  reader->set_vary_on_origin(vary_on_origin);
  const DaemonServeDecision decision =
      reader->Serve(serve_request, server_context->timer()->NowMs() / 1000);
  // One serve class per consultation, including the fall-through below.
  if (serve_stats != nullptr) {
    serve_stats->Record(decision.serve_class);
  }
  if (decision.client_reload_ignored) {
    server_context->rewrite_stats()->client_directives_ignored()->Add(1);
  }
  if (decision.verdict == DaemonServeVerdict::kFallThrough) {
    server_context->rewrite_stats()->ipro_daemon_fallthrough()->Add(1);
    // An age-expired variant set must be purged before the re-record that
    // follows this fall-through, or the URL regresses to origin serving one
    // freshness lifetime after it was optimized (see
    // DaemonServeOriginRefreshedNotify's header).  Posted -- never inline
    // -- to the record arm's one-worker sequence, so it sits in that FIFO
    // ahead of this same request's record completion; the option context
    // is computed only now that the decision says there is something to
    // ask for, on this thread, the way the record arm computes it.  An
    // internal redirect can consult the arm twice and post the sentinel
    // twice; the worker rate-limits it per URL, so that is duplicate
    // traffic, not a defect.
    if (decision.stale_variant_expired_by_age) {
      DaemonAdapter* adapter = server_context->daemon_adapter();
      const SystemRewriteOptions* options =
          SystemRewriteOptions::DynamicCast(server_context->global_options());
      GoogleString option_context, option_signature;
      if (adapter != nullptr && adapter->abi() != nullptr &&
          options != nullptr &&
          OptionContext::Compute(*options, &option_context,
                                 &option_signature) ==
              OptionContextStatus::kOk) {
        RewriteStats* stats = server_context->rewrite_stats();
        PostDaemonServeNotify(
            g_daemon_record_sequence, DaemonServeNotifyKind::kOriginRefreshed,
            adapter->abi(), adapter->socket_path(), serve_request, decision,
            option_context, option_signature,
            stats->ipro_daemon_refresh_notified(),
            stats->ipro_daemon_refresh_notify_failed(),
            server_context->statistics()->FindVariable(
                kIproDaemonNotifyDropped));
      }
    }
    return NGX_DECLINED;
  }

  // The one read of the body's length, captured while the owner of the
  // borrow is alive: every later use -- the composed Content-Length, the
  // pool copy below, the hit record after the reader is gone -- takes this
  // local, never the StringPiece again.
  const size_t body_size = decision.body.size();

  // The media type the response carries: the decision's own when it has
  // one, else nginx's type-map answer for the URI -- asked on BOTH legs,
  // because the answer feeds the Vary compressibility predicate, and the
  // predicate's input must not depend on the leg.  The HEADER stays
  // leg-gated: on the 304 what the type-map call put on r->headers_out is
  // cleared again (value, length, lowcase pointer), so the 304 still
  // carries no Content-Type.  (The type-map call may also lowercase
  // r->exten in place; nothing downstream reads it.)
  GoogleString request_media_type;
  if (decision.content_type.empty() && ngx_http_set_content_type(r) == NGX_OK &&
      r->headers_out.content_type.len > 0) {
    request_media_type.assign(
        reinterpret_cast<char*>(r->headers_out.content_type.data),
        r->headers_out.content_type.len);
    if (decision.not_modified) {
      // Read for the composition only; a 304 invents no Content-Type.
      ngx_str_null(&r->headers_out.content_type);
      r->headers_out.content_type_len = 0;
      r->headers_out.content_type_lowcase = nullptr;
    }
  }

  // Compressible for this server = named by ContentType::IsCompressible()
  // or present in the type list this module's own gzip setter installs
  // (application/pdf, application/postscript, text/csv close that gap);
  // asked about the SERVED type, the same one the compressor would see.
  const char* served_media_type = ServeCompressorMediaType(
      decision,
      request_media_type.empty() ? nullptr : request_media_type.c_str());
  const bool server_compresses_type =
      NgxGZipSetterCompressesType(served_media_type);

  // The composer writes everything into response_headers; the value it
  // returns exists for its unit tests and is not needed here.
  ResponseHeaders response_headers;
  PsComposeDaemonServeHeaders(decision, request_media_type, body_size,
                              server_compresses_type, &response_headers);
  // Vary is the both-legs composition: the arm states the encoding token on
  // the 200 AND the 304 for a compressible served type, with no size floor,
  // because nginx's gzip eligibility (its floor, its type list, the
  // operator's switches) cannot be read from here -- the core gzip filter
  // decides after this module has composed its headers.  The two legs agree
  // and nothing an operator configures can narrow them.  The arm's line is
  // the only one on the wire: copying it into headers_out below marks the
  // request, and the module's filter that runs after the compressor then
  // withdraws the compressor's own `Vary` stamp.

  ngx_buf_t* body_buf = nullptr;
  ngx_chain_t out;
  out.buf = nullptr;
  out.next = nullptr;
  if (!decision.not_modified) {
    // The body, copied into ONE request-pool buffer before the reader that
    // owns the borrow is released.  One buffer, not a chunked chain: nginx's
    // range body filter slices in-memory buffers, and a multipart range
    // across buffers is an error, so the response must be sliceable -- the
    // copy count is still exactly one.  A HEAD copies nothing: the method
    // has been known since the request line, its body is never sent, and
    // the Content-Length above still states the length.
    const bool send_body = (r->method & NGX_HTTP_HEAD) == 0;
    u_char* body_copy = nullptr;
    if (send_body && body_size > 0) {
      body_copy = static_cast<u_char*>(ngx_palloc(r->pool, body_size));
      if (body_copy == nullptr) {
        return NGX_ERROR;
      }
      ngx_memcpy(body_copy, decision.body.data(), body_size);
    }
    body_buf = static_cast<ngx_buf_t*>(ngx_calloc_buf(r->pool));
    if (body_buf == nullptr) {
      return NGX_ERROR;
    }
    body_buf->pos = body_copy;
    body_buf->last = body_copy == nullptr ? nullptr : body_copy + body_size;
    // No bytes in memory is a sync buffer, exactly as
    // string_piece_to_buffer_chain marks it: a non-special zero-size buffer
    // trips ngx_http_write_filter's "zero size buf" alert.
    if (body_copy == nullptr) {
      body_buf->sync = 1;
    } else {
      body_buf->temporary = 1;
    }
    body_buf->last_buf = 1;
    out.buf = body_buf;
  }

  // The reader -- and the peer's read result the body was borrowed from --
  // is released here, before the first byte reaches the socket.
  reader.reset();

  if (copy_response_headers_to_ngx(r, response_headers, kDontPreserveHeaders) !=
      NGX_OK) {
    return NGX_ERROR;
  }
  if (ps_mark_worker_copy(r) != NGX_OK) {
    return NGX_ERROR;
  }
  // Only this response.  Every other daemon serve leaves `Cache-Control` to
  // nginx's headers filter as before.  The field is handed to the module's
  // own header filter as an entry that is never sent (hash 0), because this
  // serve answers before the module's request context exists.  An error page
  // sent in place of this response starts from cleaned headers, so it does
  // not carry the entry.
  if (decision.device_fallback_lifetime &&
      ps_mark_daemon_fallback_cache_control(r, decision.cache_control) !=
          NGX_OK) {
    return NGX_ERROR;
  }
  if (!decision.not_modified) {
    // Range support is nginx's: with a real Content-Length and allow_ranges
    // set, the range filter slices the buffer and emits Accept-Ranges.
    r->allow_ranges = 1;
    // The arm has answered the conditionals by its own rules (a literal "*"
    // is deliberately not honoured); nginx's own not-modified filter runs
    // AHEAD OF this module's and sees this response first, and it must not
    // mint a second opinion for If-None-Match: *, If-Match or
    // If-Unmodified-Since on top of the arm's.
    r->disable_not_modified = 1;
  }

  // Statistics exactly as Apache sets them: the serve counted once for
  // every answered request -- 200, 304 and HEAD alike, by the shared rule
  // that splits optimized serves from stored originals.  It sits BEFORE the
  // send because the send's early return must not skip it; reachable only
  // after ngx_http_output_filter is exactly where it must not be.  The hit
  // is recorded under Apache's exact condition -- optimized, worker
  // processed, origin length known -- and only when the body is sent: never
  // for a 304 or a HEAD, which send none.
  //
  // The sizes of an optimized response are counted by the same call, for a
  // GET that is answered with the whole body.  The method is the test, not
  // r->header_only, which nginx sets in a filter that runs after this.
  DaemonServeSent sent;
  sent.get_request = r->method == NGX_HTTP_GET;
  sent.body_sent = sent.get_request && !decision.not_modified;
  sent.body_size = body_size;
  sent.range_request = r->headers_in.range != nullptr;
  sent.user_agent = serve_request.user_agent;
  RecordDaemonServeCounters(server_context->rewrite_stats(), decision, sent);
  if (serve_stats != nullptr && sent.body_sent &&
      decision.serve_class == kPsServeClassOptimized &&
      decision.worker_processed && decision.origin_content_length > 0) {
    // Attributed to a name this server block lists, never the request's
    // Host value on its own; the entry was looked up for the request's host.
    serve_stats->RecordHit(
        decision.ps_content_type, decision.origin_content_length, body_size,
        decision.stored_mask,
        VouchedServeHost(serve_request.hostname, NgxConfiguredHostNames(r)));
  }
  // A fallback hit is SERVED, and the variant the client's mask really
  // names is asked for with one fire-and-forget notification -- posted to
  // the record arm's one-worker sequence, never inline on the event
  // thread.  It sits where the served counter sits, ahead of the send: a
  // fallback hit answered as a 304 or to a HEAD asks too (as Apache's
  // unconditional block does), or a client holding the fallback bytes would
  // revalidate for ever without ever asking for its own variant.  The
  // option context is computed only now that the decision says fallback: an
  // exact serve, the converged steady state, never pays it.  The two
  // suppressions (the 0x04 gate, an unnameable context) stay inside
  // DaemonServeFallbackRenotify, and a request whose configuration cannot
  // be named asks for nothing, mirroring the record gate.
  if (decision.fallback_hit) {
    DaemonAdapter* adapter = server_context->daemon_adapter();
    const SystemRewriteOptions* options =
        SystemRewriteOptions::DynamicCast(server_context->global_options());
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr && options != nullptr &&
        OptionContext::Compute(*options, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      RewriteStats* stats = server_context->rewrite_stats();
      PostDaemonServeNotify(
          g_daemon_record_sequence, DaemonServeNotifyKind::kFallbackRenotify,
          adapter->abi(), adapter->socket_path(), serve_request, decision,
          option_context, option_signature,
          stats->ipro_daemon_fallback_notified(),
          stats->ipro_daemon_fallback_notify_failed(),
          server_context->statistics()->FindVariable(kIproDaemonNotifyDropped));
    }
  }
  // A stored original served for a URL whose optimized copy went missing is
  // asked for with one fire-and-forget notification, posted like the
  // fallback re-notify above and for the same reason placed ahead of the
  // send: a 304 or a HEAD answered from the stored original asks too.  The
  // arm's limiter has already held it to about once per URL per window, and
  // the same single ask answers an original recorded while the worker was
  // down (renotify_original_only).  The response is not changed by this.
  if (decision.lost_optimized_copy || decision.renotify_original_only) {
    DaemonAdapter* adapter = server_context->daemon_adapter();
    const SystemRewriteOptions* options =
        SystemRewriteOptions::DynamicCast(server_context->global_options());
    GoogleString option_context, option_signature;
    if (adapter != nullptr && adapter->abi() != nullptr && options != nullptr &&
        OptionContext::Compute(*options, &option_context, &option_signature) ==
            OptionContextStatus::kOk) {
      RewriteStats* stats = server_context->rewrite_stats();
      PostDaemonServeNotify(
          g_daemon_record_sequence, DaemonServeNotifyKind::kLostCopy,
          adapter->abi(), adapter->socket_path(), serve_request, decision,
          option_context, option_signature, stats->ipro_daemon_heal_notified(),
          stats->ipro_daemon_heal_notify_failed(),
          server_context->statistics()->FindVariable(kIproDaemonNotifyDropped));
    }
  }
  // Past the fall-through decline the arm is answering this request itself,
  // so the request body must be discarded before the send; see
  // ps_discard_request_body.  (GET and HEAD only, but a GET may still carry
  // a body.)
  ps_discard_request_body(r);
  ngx_int_t rc = ngx_http_send_header(r);
  if (rc == NGX_ERROR || rc > NGX_OK || r->header_only ||
      decision.not_modified) {
    // The 304 is headers only by design (the emit attached no body), and a
    // HEAD skips the body through the same check send_out_headers_and_body
    // makes.
    return rc;
  }
  rc = ngx_http_output_filter(r, &out);
  return rc;
}

}  // namespace

ngx_int_t ps_resource_handler(ngx_http_request_t* r, bool html_rewrite,
                              RequestRouting::Response response_category) {
  if (r != r->main) {
    return NGX_DECLINED;
  }

  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  ps_request_ctx_t* ctx = ps_get_request_context(r);

  // This cycle's server contexts were never child-initialized: a reload in
  // single-process mode (master_process off), which ps_init_module refuses.
  // Decline so nginx serves the request itself instead of dereferencing the
  // unset proxy fetch factory.
  if (cfg_s->proxy_fetch_factory == nullptr) {
    ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                  "pagespeed: proxy fetch factory is not initialized for "
                  "this configuration; serving request without optimization");
    return NGX_DECLINED;
  }

  if (ctx != nullptr) {
    // A request that comes through here again (internal redirect, or the
    // html pass after the resource pass) starts the disposition over: a
    // pending mark from a previous pass must not leak into this one's
    // filters when this pass takes no record branch.
    ctx->daemon_record_pending = false;
  }

  if (ngx_terminate || g_event_loop_ended) {
    cfg_s->server_context->message_handler()->Message(
        kInfo, "ps_resource_handler declining: nginx worker is shutting down");

    if (ctx == nullptr) {
      return NGX_DECLINED;
    }
    ps_release_base_fetch(ctx);
    return NGX_DECLINED;
  }

  CHECK(!(html_rewrite && (ctx == nullptr || ctx->html_rewrite == false)));

  if (!html_rewrite && r->method != NGX_HTTP_GET &&
      r->method != NGX_HTTP_HEAD && r->method != NGX_HTTP_POST &&
      response_category != RequestRouting::kCachePurge) {
    return NGX_DECLINED;
  }

  GoogleString url_string = ps_determine_url(r);
  GoogleUrl url(url_string);

  if (!url.IsWebValid()) {
    ngx_log_error(NGX_LOG_ERR, r->connection->log, 0, "invalid url");
    return NGX_DECLINED;
  }

  std::unique_ptr<RequestHeaders> request_headers =
      std::make_unique<RequestHeaders>();
  std::unique_ptr<ResponseHeaders> response_headers =
      std::make_unique<ResponseHeaders>();

  copy_request_headers_from_ngx(r, request_headers.get());
  copy_response_headers_from_ngx(r, response_headers.get());

  RequestContextPtr request_context(
      cfg_s->server_context->NewRequestContext(r));
  GoogleString pagespeed_query_params;
  GoogleString pagespeed_option_cookies;
  const bool is_an_admin_handler =
      response_category == RequestRouting::kStatistics ||
      response_category == RequestRouting::kGlobalStatistics ||
      response_category == RequestRouting::kConsole ||
      response_category == RequestRouting::kAdmin ||
      response_category == RequestRouting::kGlobalAdmin ||
      response_category == RequestRouting::kCachePurge;
  RewriteOptions* options = ps_determine_remote_options(cfg_s);
  // These handlers follow the configuration: see ps_enabled_for_location().
  if (is_an_admin_handler && !ps_enabled_for_location(r, options)) {
    delete options;
    return NGX_DECLINED;
  }
  if (!ps_determine_options(r, request_headers.get(), response_headers.get(),
                            &options, request_context, cfg_s, &url,
                            &pagespeed_query_params, &pagespeed_option_cookies,
                            html_rewrite)) {
    // This request's options could not be determined (a script variable
    // evaluated to a value the configuration rejects).  Serve the request
    // without optimization rather than failing it.
    return NGX_DECLINED;
  }

  // Take ownership of custom_options.
  std::unique_ptr<RewriteOptions> custom_options(options);
  if (options == nullptr) {
    options = cfg_s->server_context->global_options();
  }

  request_context->set_options(options->ComputeHttpOptions());

  // ps_determine_options modified url, removing any ModPagespeedFoo=Bar query
  // parameters.  Keep url_string in sync with url.
  url.Spec().CopyToString(&url_string);

  if (cfg_s->server_context->global_options()->respect_x_forwarded_proto()) {
    bool modified_url = ps_apply_x_forwarded_proto(r, &url_string);
    if (modified_url) {
      url.Reset(url_string);
      CHECK(url.IsWebValid()) << "The output of ps_apply_x_forwarded_proto"
                              << " should always be a valid url because it only"
                              << " changes the scheme between http and https.";
    }
  }

  bool pagespeed_resource =
      !html_rewrite && cfg_s->server_context->IsPagespeedResource(url);
  // A .pagespeed. URL is answered only on the pass its request line started
  // (see ps_on_request_line_pass); any later pass is left to the server.
  // So is one whose path nginx reads differently.
  const bool path_reads_alike = RequestPathReadsAlike(
      str_to_string_piece(r->unparsed_uri), url.PathSansQuery());
  if (pagespeed_resource && !(ps_on_request_line_pass(r) && path_reads_alike)) {
    return NGX_DECLINED;
  }
  // Normally if we're disabled we won't handle any requests, but if we're in
  // standby mode we do want to handle requests for .pagespeed. resources.
  if (options->unplugged() || (!options->enabled() && !pagespeed_resource)) {
    // Disabled via query params or request headers.
    return NGX_DECLINED;
  }

  if (!html_rewrite && ps_daemon_html_serve_resumes(ctx)) {
    // Back from the HTML cache's serve reads (ps_daemon_html_serve): the
    // context is the one this request's first pass made.
  } else if (!html_rewrite) {
    // create request ctx
    CHECK(ctx == nullptr);
    ctx = new ps_request_ctx_t();

    ctx->r = r;
    ctx->html_rewrite = false;
    ctx->in_place = false;
    ctx->follow_flushes = options->follow_flushes();

    // TODO(jefftk): Is this the right place to be modifying caching headers for
    // html fetches?  Or should that be done later, in the headers flow for
    // filter mode, rather than here in resource fetch mode?
    NgxCachingHeaderRequest caching_request;
    caching_request.modify_caching_headers = options->modify_caching_headers();
    caching_request.downstream_cache_integration =
        options->IsDownstreamCacheIntegrationEnabled();
    caching_request.pagespeed_resource = pagespeed_resource;
    caching_request.admin_handler = is_an_admin_handler;
    caching_request.rebeaconing_key_matches =
        options->MatchesDownstreamCacheRebeaconingKey(
            request_headers->Lookup1(kPsaShouldBeacon));
    ctx->preserve_caching_headers =
        NgxPreserveCachingHeadersFor(caching_request);

    ctx->recorder = nullptr;
    ctx->daemon_record_pending = false;
    ctx->daemon_recorder = false;
    ctx->record_body_bytes = 0;
    ctx->url_string = url_string;
    ctx->location_field_set = false;
    ctx->psol_vary_accept_only = false;

    // Set up a cleanup handler on the request.
    ngx_http_cleanup_t* cleanup = ngx_http_cleanup_add(r, 0);
    if (cleanup == nullptr) {
      ps_release_request_context(ctx);
      return NGX_ERROR;
    }
    cleanup->handler = ps_release_request_context;
    cleanup->data = ctx;
    ngx_http_set_ctx(r, ctx, ngx_pagespeed);
  }

  // DaemonHtmlCache serve-variants: the Markdown copy of a stored page,
  // ahead of every other branch that answers a page and of the in-place
  // gate, which it does not need (in-place rewriting may be off).  This
  // handler runs after nginx's access phases, so access rules and
  // authentication have already been applied.
  if (!html_rewrite && !pagespeed_resource &&
      response_category == RequestRouting::kResource) {
    const ngx_int_t markdown_rc =
        ps_daemon_html_serve(r, cfg_s, ctx, options, url);
    if (markdown_rc != NGX_DECLINED) {
      return markdown_rc;
    }
  }

  if (pagespeed_resource) {
    // TODO(jefftk): Set using_spdy appropriately.  See
    // ProxyInterface::ProxyRequestCallback
    ps_create_base_fetch(url.Spec(), ctx, request_context,
                         request_headers.release(), kPageSpeedResource,
                         options);
    ResourceFetch::Start(
        url, custom_options.release() /* null if there aren't custom options */,
        cfg_s->server_context, ctx->base_fetch);
    return ps_async_wait_response(r);
  } else if (is_an_admin_handler) {
    // Defense-in-depth: log one warning per handler family per process
    // lifetime if a non-loopback client reaches an admin endpoint. The
    // deploying admin's nginx config (allow 127.0.0.1; deny all;) is the
    // real gate. See pagespeed/system/admin_site.h.
    ps_warn_admin_exposure(r, cfg_s->server_context, response_category);

    ps_create_base_fetch(url.Spec(), ctx, request_context,
                         request_headers.release(), kAdminPage, options);
    QueryParams query_params;
    query_params.ParseFromUrl(url);

    PosixTimer timer;
    int64 now_ms = timer.NowMs();
    ctx->base_fetch->response_headers()->SetDateAndCaching(
        now_ms, 0 /* max-age */, ", no-cache");

    if (response_category == RequestRouting::kStatistics ||
        response_category == RequestRouting::kGlobalStatistics) {
      cfg_s->server_context->StatisticsPage(
          response_category == RequestRouting::kGlobalStatistics, query_params,
          cfg_s->server_context->config(), ctx->base_fetch);
    } else if (response_category == RequestRouting::kConsole) {
      cfg_s->server_context->ConsoleHandler(*cfg_s->server_context->config(),
                                            AdminSite::kStatistics,
                                            query_params, ctx->base_fetch);
    } else if (response_category == RequestRouting::kAdmin ||
               response_category == RequestRouting::kGlobalAdmin) {
      // For POST requests, the body was read by ps_admin_body_handler
      // before we got here.
      StringPiece request_body;
      if (r->method == NGX_HTTP_POST && r->request_body != nullptr) {
        // An empty POST has no buffers and proceeds with an empty body. A
        // body that could not be loaded (over the module's in-memory limit,
        // or unreadable; already logged) is refused like an oversized one.
        if (!ps_request_body_to_string_piece(r, &request_body) &&
            r->request_body->bufs != nullptr) {
          ps_abandon_admin_base_fetch(ctx);
          return NGX_HTTP_REQUEST_ENTITY_TOO_LARGE;
        }
        if (request_body.size() > ADMIN_MAX_POST_SIZE) {
          ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                        "admin POST body too large: %uz > %uz",
                        request_body.size(),
                        static_cast<size_t>(ADMIN_MAX_POST_SIZE));
          ps_abandon_admin_base_fetch(ctx);
          return NGX_HTTP_REQUEST_ENTITY_TOO_LARGE;
        }
      }
      ctx->base_fetch->request_headers()->set_method(
          RequestHeaders::MethodFromString(
              str_to_string_piece(r->method_name)));
      // The host this server block records its serves under (the same rule
      // as the serve hit): a per-host console sees that row of the
      // optimizer's serve savings and no other site's.
      cfg_s->server_context->AdminPage(
          response_category == RequestRouting::kGlobalAdmin, url, query_params,
          custom_options == nullptr ? cfg_s->server_context->config()
                                    : custom_options.get(),
          ctx->base_fetch, request_body,
          VouchedServeHost(url.Host(), NgxConfiguredHostNames(r)),
          ps_admin_request_is_local(r));
    } else if (response_category == RequestRouting::kCachePurge) {
      // `options` hold this location's BlockPurges.
      cfg_s->server_context->PurgeMethodRequest(url_string, options,
                                                ctx->base_fetch);
    } else {
      CHECK(false);
    }

    return ps_async_wait_response(r);
  } else if (!html_rewrite && response_category == RequestRouting::kResource) {
    bool is_proxy = false;
    GoogleString mapped_url;
    GoogleString host_header;

    // Only GET and HEAD are answered through the proxy branch (and so from
    // the cache); any other method is left to nginx, and so is any pass but
    // the one the request line started (see ps_on_request_line_pass), and a
    // path that nginx reads differently.
    if ((r->method == NGX_HTTP_GET || r->method == NGX_HTTP_HEAD) &&
        ps_on_request_line_pass(r) && path_reads_alike &&
        options->domain_lawyer()->MapOriginUrl(url, &mapped_url, &host_header,
                                               &is_proxy) &&
        is_proxy) {
      ps_create_base_fetch(url.Spec(), ctx, request_context,
                           request_headers.release(), kPageSpeedProxy, options);

      RewriteDriver* driver;
      if (custom_options.get() == nullptr) {
        driver = cfg_s->server_context->NewRewriteDriver(
            ctx->base_fetch->request_context());
      } else {
        driver = cfg_s->server_context->NewCustomRewriteDriver(
            custom_options.release(), ctx->base_fetch->request_context());
      }

      driver->SetRequestHeaders(*ctx->base_fetch->request_headers());
      ps_apply_webbotauth_verdict(r, cfg_s, driver);
      driver->set_pagespeed_query_params(pagespeed_query_params);
      driver->set_pagespeed_option_cookies(pagespeed_option_cookies);
      cfg_s->proxy_fetch_factory->StartNewProxyFetch(
          mapped_url, ctx->base_fetch, driver, nullptr /*property_callback*/,
          nullptr /*original_content_fetch*/, is_proxy);

      return ps_async_wait_response(r);
    }
  }

  // A worker process that is stopping starts no rewrite of a page and no
  // in-place lookup: nginx has the original to send.
  if (html_rewrite && ngx_exiting) {
    return NGX_DECLINED;
  }

  if (html_rewrite && options->IsAllowed(url.Spec())) {
    // The HTML pipeline runs a HEAD like the GET it answers (the same
    // response headers, Vary included); nginx drops the body of a HEAD
    // response itself.
    if (request_headers->method() == RequestHeaders::kHead) {
      request_headers->set_method(RequestHeaders::kGet);
    }
    ps_create_base_fetch(url.Spec(), ctx, request_context,
                         request_headers.release(), kHtmlTransform, options);
    // Do not store driver in request_context, it's not safe.
    RewriteDriver* driver;

    // If we don't have custom options we can use NewRewriteDriver which reuses
    // rewrite drivers and so is faster because there's no wait to construct
    // them.  Otherwise we have to build a new one every time.

    if (custom_options.get() == nullptr) {
      driver = cfg_s->server_context->NewRewriteDriver(
          ctx->base_fetch->request_context());
    } else {
      // NewCustomRewriteDriver takes ownership of custom_options.
      driver = cfg_s->server_context->NewCustomRewriteDriver(
          custom_options.release(), ctx->base_fetch->request_context());
    }

    driver->SetRequestHeaders(*ctx->base_fetch->request_headers());
    ps_apply_webbotauth_verdict(r, cfg_s, driver);
    driver->set_pagespeed_query_params(pagespeed_query_params);
    driver->set_pagespeed_option_cookies(pagespeed_option_cookies);

    // TODO(jefftk): FlushEarlyFlow would go here.
    ProxyFetchPropertyCallbackCollector* property_callback =
        ProxyFetchFactory::InitiatePropertyCacheLookup(
            !html_rewrite /* is_resource_fetch */, url, cfg_s->server_context,
            options, ctx->base_fetch);

    // Will call StartParse etc.  The rewrite driver will take care of deleting
    // itself if necessary.
    ctx->proxy_fetch = cfg_s->proxy_fetch_factory->CreateNewProxyFetch(
        url_string, ctx->base_fetch, driver, property_callback,
        nullptr /* original_content_fetch */);
    ctx->proxy_fetch->set_trusted_input(true);
    return NGX_OK;
  }

  // In-place optimization considers GET and HEAD only: those are the
  // methods whose responses may be looked up in, and recorded into, the
  // cache.  Any other method takes the path a request takes when in-place
  // rewriting is disabled: no lookup, no recorder mark, and the NGX_DECLINED
  // below lets nginx answer it itself (a POST to a static file gets the
  // static handler's 405).  nginx's method constants are single-bit flags,
  // so the & below tests membership of the one method the request has.
  //
  // In-place optimization also leaves internally redirected requests to the
  // server: it does not look them up and does not record them (r->internal
  // is set on the pass after an internal redirect).  And it leaves a request
  // the server and the module read differently to the server, for the same
  // two reasons (see ps_in_place_url_agrees), and a request whose Host header
  // names another host (ps_in_place_host_header_agrees).
  //
  // A response is recorded only when the URL's query is r->args
  // (InPlaceQueryAgrees) and the request either carries a Host header or
  // names no host at all; lookup is not affected.
  if (!ngx_exiting && options->in_place_rewriting_enabled() &&
      options->enabled() && options->IsAllowed(url.Spec()) &&
      (r->method & (NGX_HTTP_GET | NGX_HTTP_HEAD)) && !r->internal &&
      ps_in_place_url_agrees(r, url) && ps_in_place_host_header_agrees(r)) {
    ctx->in_place_uri = str_to_string_piece(r->uri).as_string();
    ctx->in_place_args = str_to_string_piece(r->args).as_string();
    ctx->in_place_record_key_agrees =
        InPlaceQueryAgrees(str_to_string_piece(r->args), url) &&
        (r->headers_in.host != nullptr || r->headers_in.server.len == 0);
    const IproDisposition disposition =
        IproDispositionFor(cfg_s->server_context->daemon_health());
    if (disposition == IproDisposition::kDaemonSubstrate) {
      // The daemon owns the in-place cache: FIRST ask its volume for a
      // response.  A served request is answered here and never reaches the
      // tail below; a declined request falls through to exactly what
      // happens today -- the in-place header filter builds the recorder on
      // the mark set here, and a served request never carries it.
      // Subrequests never reach here (declined above).
      const ngx_int_t serve_rc =
          PsServeFromDaemonSubstrate(r, cfg_s, *request_headers, url, *options);
      if (serve_rc != NGX_DECLINED) {
        return serve_rc;
      }
      //
      // The method is the HEAD guard, not r->header_only: nginx sets
      // header_only in its core header filter, downstream of this module's,
      // so at the module's own position the flag is not set for a HEAD yet.
      // The method has been known since the request line was parsed, and a
      // HEAD has no body to record; see in_place_record_key_agrees.
      if (ctx->in_place_record_key_agrees && !(r->method & NGX_HTTP_HEAD)) {
        ctx->daemon_record_pending = true;
      }
    } else if (disposition == IproDisposition::kOff) {
      // A daemon was configured and is not usable: in-place optimization is
      // off, exactly as if in_place_rewriting were disabled.  The one
      // verdict that is not final for this worker's life -- the daemon was
      // not running when the start-up check ran -- may recover, so this
      // request posts one recheck.  The probe blocks, so it runs on the
      // record pool, never here; this request still takes the off path, and
      // later requests read the flipped verdict.  The adapter's own retry
      // window keeps the post to about one per interval per server.  The
      // off disposition already proved the adapter exists: an off verdict
      // is never the unconfigured one.
      DaemonAdapter* adapter = cfg_s->server_context->daemon_adapter();
      if (adapter->health() == DaemonHealth::kUnavailable &&
          adapter->unavailable_is_retryable() && adapter->ServingRecheckDue() &&
          g_daemon_record_sequence != nullptr) {
        // The recheck records the state it finds.
        if (ShouldPostDaemonRecheck()) {
          PostDaemonRecheck(g_daemon_record_sequence, adapter);
        }
      } else {
        adapter->NoteUnavailable();
      }
    } else {
      ps_create_base_fetch(url.Spec(), ctx, request_context,
                           request_headers.release(), kIproLookup, options);

      // Do not store driver in request_context, it's not safe.
      RewriteDriver* driver;
      if (custom_options.get() == nullptr) {
        driver = cfg_s->server_context->NewRewriteDriver(
            ctx->base_fetch->request_context());
      } else {
        // NewCustomRewriteDriver takes ownership of custom_options.
        driver = cfg_s->server_context->NewCustomRewriteDriver(
            custom_options.release(), ctx->base_fetch->request_context());
      }

      driver->SetRequestHeaders(*ctx->base_fetch->request_headers());
      ps_apply_webbotauth_verdict(r, cfg_s, driver);
      ctx->driver = driver;

      VLOG(1) << "Trying to serve rewritten resource in-place: " << url_string;

      ctx->in_place = true;
      ctx->driver->FetchInPlaceResource(url, false /* proxy_mode */,
                                        ctx->base_fetch);

      return ps_async_wait_response(r);
    }
  }

  // NOTE: We are using the below debug message as is for some of our system
  // tests. So, be careful about test breakages caused by changing or
  // removing this line.
  ngx_log_error(NGX_LOG_DEBUG, r->connection->log, 0,
                "Passing on content handling for non-pagespeed resource '%s'",
                url_string.c_str());
  CHECK(ctx->base_fetch == nullptr);
  // set html_rewrite flag.
  ctx->html_rewrite = true;
  return NGX_DECLINED;
}

// Send each buffer in the chain to the proxy_fetch for optimization.
// Eventually it will make it's way, optimized, to base_fetch.
void ps_send_to_pagespeed(ngx_http_request_t* r, ps_request_ctx_t* ctx,
                          ps_srv_conf_t* cfg_s, ngx_chain_t* in) {
  ngx_chain_t* cur;
  int last_buf = 0;
#if (NGX_DEBUG)
  // Consumed only by the ngx_log_debug3 below, which compiles away in
  // nginx builds without --with-debug.
  size_t total_bytes = 0;
  int buffer_count = 0;
#endif
  for (cur = in; cur != nullptr; cur = cur->next) {
    last_buf = cur->buf->last_buf;
#if (NGX_DEBUG)
    total_bytes += (cur->buf->last - cur->buf->pos);
    buffer_count++;
#endif
    // Buffers are not really the last buffer until they've been through
    // pagespeed.
    cur->buf->last_buf = 0;

    CHECK(ctx->proxy_fetch != nullptr);
    if (ctx->inflater_ == nullptr) {
      ctx->proxy_fetch->Write(
          StringPiece(reinterpret_cast<char*>(cur->buf->pos),
                      cur->buf->last - cur->buf->pos),
          cfg_s->handler);
    } else {
      char buf[kStackBufferSize];
      ctx->inflater_->SetInput(reinterpret_cast<char*>(cur->buf->pos),
                               cur->buf->last - cur->buf->pos);
      while (ctx->inflater_->HasUnconsumedInput()) {
        int num_inflated_bytes =
            ctx->inflater_->InflateBytes(buf, kStackBufferSize);
        if (num_inflated_bytes < 0) {
          // The rest of the response is dropped either way.
          if (ctx->inflater_->limit_exceeded()) {
            cfg_s->handler->Message(
                kWarning, "Compressed HTML inflates to more than %d bytes",
                static_cast<int>(GzipInflater::kMaxInflatedHtmlBytes));
          } else {
            cfg_s->handler->Message(kWarning, "Corrupted inflation");
          }
        } else if (num_inflated_bytes > 0) {
          ctx->proxy_fetch->Write(StringPiece(buf, num_inflated_bytes),
                                  cfg_s->handler);
        }
      }
    }
    if (cur->buf->flush && ctx->follow_flushes) {
      // Calling ctx->proxy_fetch->Flush(cfg_s->handler) will be a no-op here,
      // unless we have follow_flushes or flush_html enabled. Note that PSOL
      // might aggregate multiple flushes into 1, and actually flush a little bit
      // later due to html parser state and earlier scheduled operations.
      // Also, unless we also set the flush flag on the nginx buffers we won't
      // actually flush.
      // Note that too many flushes could harm optimization over larger html
      // fragments as PSOL gets less context to work with, e.g. it can't combine
      // two css files if a flush happens in between.
      ctx->proxy_fetch->Flush(cfg_s->handler);
    }

    // We're done with buffers as we pass them through, so mark them as sent as
    // we go.
    cur->buf->pos = cur->buf->last;
  }

  ngx_log_debug3(
      NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
      "pagespeed ps_send_to_pagespeed: %d buffers, %uz bytes, last_buf=%d",
      buffer_count, total_bytes, last_buf);

  if (last_buf) {
    ctx->proxy_fetch->Done(true /* success */);
    ctx->proxy_fetch = nullptr;  // ProxyFetch deletes itself on Done().
  }
}

#ifndef ngx_http_clear_etag
// The ngx_http_clear_etag(r) macro was added in 1.3.3.  Backport it if it's not
// present.
#define ngx_http_clear_etag(r)     \
  if (r->headers_out.etag) {       \
    r->headers_out.etag->hash = 0; \
    r->headers_out.etag = NULL;    \
  }
#endif

void ps_strip_html_headers(ngx_http_request_t* r) {
  // We're modifying content, so switch to 'Transfer-Encoding: chunked' and
  // calculate on the fly.
  ngx_http_clear_content_length(r);

  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    // We also need to strip:
    //   Accept-Ranges
    //    - won't work because our html changes
    //   Vary: Accept-Encoding
    //    - our gzip filter will add this later
    if (STR_CASE_EQ_LITERAL(header->key, "Accept-Ranges") ||
        (STR_CASE_EQ_LITERAL(header->key, "Vary") &&
         STR_CASE_EQ_LITERAL(header->value, "Accept-Encoding"))) {
      // Response headers with hash of 0 are excluded from the response.
      header->hash = 0;
    }
  }
}

// Returns true, if the the response headers indicate there are multiple
// content encodings.
bool ps_has_stacked_content_encoding(ngx_http_request_t* r) {
  ngx_uint_t i;
  ngx_list_part_t* part = &(r->headers_out.headers.part);
  ngx_table_elt_t* header = static_cast<ngx_table_elt_t*>(part->elts);
  int field_count = 0;

  for (i = 0; /* void */; i++) {
    if (i >= part->nelts) {
      if (part->next == nullptr) {
        break;
      }

      part = part->next;
      header = static_cast<ngx_table_elt_t*>(part->elts);
      i = 0;
    }

    // Inspect Content-Encoding headers, checking all value fields
    // If an origin returns gzip,foo, that is what we will get here.
    if (STR_CASE_EQ_LITERAL(header[i].key, "Content-Encoding")) {
      if (header[i].value.data != nullptr && header[i].value.len > 0) {
        char* p = reinterpret_cast<char*>(header[i].value.data);
        ngx_uint_t j;
        for (j = 0; j < header[i].value.len; j++) {
          if (p[j] == ',' || j == header[i].value.len - 1) {
            field_count++;
          }
        }
        if (field_count > 1) {
          return true;
        }
      }
    }
  }

  return false;
}

// One Vary line on a rewritten page.  The module's own Vary (the rewriter's
// `Accept` from AgentOptimize, for example) is a list entry, and nginx's
// header writer states the compressor's `Accept-Encoding` as a second line
// of its own; a client reads the two as one list (RFC 9110 5.3), but a cache
// in front may key on the first line alone.  When the page carries exactly
// one Vary line that does not list the token yet, the token is added to it
// and the writer's own line withdrawn.
void ps_merge_compressor_vary(ngx_http_request_t* r, ps_request_ctx_t* ctx) {
#if (NGX_HTTP_GZIP)
  if (r != r->main || ctx == nullptr || !ctx->html_rewrite || !r->gzip_vary) {
    return;
  }
  const ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
      ngx_http_get_module_loc_conf(r, ngx_http_core_module));
  if (clcf == nullptr || !clcf->gzip_vary) {
    return;
  }
  ngx_table_elt_t* vary = nullptr;
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash != 0 && STR_CASE_EQ_LITERAL(header->key, "Vary")) {
      if (vary != nullptr) return;  // Two lines already: left as they are.
      vary = header;
    }
  }
  if (vary == nullptr || ps_vary_lists_accept_encoding(vary->value)) {
    return;
  }
  const GoogleString merged =
      StrCat(str_to_string_piece(vary->value), ", Accept-Encoding");
  char* value = string_piece_to_pool_string(r->pool, merged);
  if (value == nullptr) return;  // The writer's own line stays.
  vary->value.data = reinterpret_cast<u_char*>(value);
  vary->value.len = merged.size();
  r->gzip_vary = 0;
#endif
}

// COMPRESSION OF THE MODULE'S TYPES UNDER THE OPERATOR'S OWN `gzip on`
// (NgxGZipSetupMode::kTypesOnly).  The configuration then holds the module's
// type list next to nginx's defaults for gzip_vary, gzip_proxied and
// gzip_http_version, which go on deciding for HTML.  For the listed types the
// two functions below decide per response: the header filter, just before the
// compressors, whether nginx's gzip filter may compress it, and the etag
// filter, just after them, the Vary line.  Of the list only stylesheets,
// scripts and SVG images are let through (NgxGZipTypeAddedToGZipOn): an
// operator who turned gzip on for HTML did not ask for other types, such as
// an application's JSON answers.

#if (NGX_HTTP_GZIP)
// In the etag filter module's context slot (see ps_request_line_pass_mark,
// which nothing reads any more once the response header is on its way): the
// response is one the module's type list opened to the gzip filter, or the
// stored compressed copy of one.
char ps_module_gzip_types_mark;

static bool ps_has_header_token(ngx_http_request_t* r, StringPiece name,
                                StringPiece token) {
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash == 0 ||
        !StringCaseEqual(str_to_string_piece(header->key), name)) {
      continue;
    }
    StringPieceVector values;
    SplitStringPieceToVector(str_to_string_piece(header->value), ",", &values,
                             true);
    for (StringPiece value : values) {
      TrimWhitespace(&value);
      if (StringCaseEqual(value, token)) return true;
    }
  }
  return false;
}

// A Content-Encoding line in the header list alone (add_header on a file that
// is stored compressed): nginx's gzip filter looks only at the field it sets
// itself and would compress such a body a second time.  The module's own
// setup must not cause that, whichever part of it applies.
static bool ps_has_unseen_content_encoding(ngx_http_request_t* r) {
  ngx_table_elt_t* header;
  NgxListIterator it(&(r->headers_out.headers.part));
  while ((header = it.Next()) != nullptr) {
    if (header->hash != 0 && header != r->headers_out.content_encoding &&
        STR_CASE_EQ_LITERAL(header->key, "Content-Encoding")) {
      return true;
    }
  }
  return false;
}

// Whether the block that serves r has the module on, and no `pagespeed gzip
// off`.  The configuration alone decides: a request's own PageSpeed parameters
// change nothing here.
static bool ps_block_adds_gzip_types(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (ps_disabled(cfg_s)) return false;
  const ps_loc_conf_t* cfg_l = ps_get_loc_config(r);
  if (cfg_l != nullptr && cfg_l->gzip == PsGZipDirective::kOff) return false;
  const RewriteOptions* options = cfg_l != nullptr && cfg_l->options != nullptr
                                      ? cfg_l->options
                                      : cfg_s->server_context->global_options();
  return options != nullptr && options->enabled() && !options->unplugged();
}
#endif  // NGX_HTTP_GZIP

static ngx_http_output_header_filter_pt ps_next_module_gzip_types_filter;

ngx_int_t ps_module_gzip_types_header_filter(ngx_http_request_t* r) {
#if (NGX_HTTP_GZIP)
  const ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_get_module_main_conf(r, ngx_pagespeed));
  if (r != r->main || !g_gzip_setter.GZipIsOn(r)) {
    return ps_next_module_gzip_types_filter(r);
  }
  if (cfg_m->gzip_mode == net_instaweb::NgxGZipSetupMode::kAutomatic &&
      ps_has_unseen_content_encoding(r)) {
    r->gzip_tested = 1;
    r->gzip_ok = 0;
  }
  if (cfg_m->gzip_mode != net_instaweb::NgxGZipSetupMode::kTypesOnly) {
    return ps_next_module_gzip_types_filter(r);
  }
  // A response that is compressed already passes as it is.  gzip_vary is set
  // here on gzip_static's stored copy: the uncompressed copy of that file
  // gets a Vary line below, so this one does too.
  const bool coded = r->headers_out.content_encoding != nullptr &&
                     r->headers_out.content_encoding->value.len != 0;
  if (coded && !r->gzip_vary) {
    return ps_next_module_gzip_types_filter(r);
  }
  const GoogleString media_type(
      str_to_string_piece(r->headers_out.content_type));
  const ContentType* content_type = MimeTypeToContentType(media_type);
  if ((content_type != nullptr && content_type->IsHtmlLike()) ||
      !NgxGZipSetterCompressesType(media_type.c_str())) {
    return ps_next_module_gzip_types_filter(r);
  }
  // No gzip_types is configured in this mode, so only the module's list,
  // here or inherited from a block above, lets this type through.
  if (!NgxGZipTypeAddedToGZipOn(media_type.c_str()) ||
      !ps_block_adds_gzip_types(r) || ps_has_unseen_content_encoding(r) ||
      ps_has_header_token(r, "Cache-Control", "no-transform")) {
    if (!coded) {
      r->gzip_tested = 1;
      r->gzip_ok = 0;
    }
    return ps_next_module_gzip_types_filter(r);
  }
  if (!coded) {
    // nginx's own test, answered as under the module's full setup
    // (gzip_proxied any, gzip_http_version 1.0).
    ngx_table_elt_t* const via = r->headers_in.via;
    const ngx_uint_t http_version = r->http_version;
    r->headers_in.via = nullptr;
    if (r->http_version == NGX_HTTP_VERSION_10) {
      r->http_version = NGX_HTTP_VERSION_11;
    }
    r->gzip_ok = 0;
    ngx_http_gzip_ok(r);
    r->headers_in.via = via;
    r->http_version = http_version;
  }
  ngx_http_set_ctx(r, &ps_module_gzip_types_mark, ngx_pagespeed_etag_filter);
#endif
  return ps_next_module_gzip_types_filter(r);
}

void ps_module_gzip_types_filter_init() {
  ps_next_module_gzip_types_filter = ngx_http_top_header_filter;
  ngx_http_top_header_filter = ps_module_gzip_types_header_filter;
}

// Accept-Encoding is stated in Vary once.  It is added to a response the
// module's type list opened to nginx's gzip filter, whichever copy is sent
// (plain, gzip, gzip_static's or another compressor's).  nginx's own line is
// withdrawn where the module turned gzip_vary on and the response (an origin's
// own Vary, say) already lists the token.
void ps_state_module_gzip_vary(ngx_http_request_t* r) {
#if (NGX_HTTP_GZIP)
  if (r != r->main || !r->gzip_vary) return;
  const ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_get_module_main_conf(r, ngx_pagespeed));
  const bool automatic =
      cfg_m->gzip_mode == net_instaweb::NgxGZipSetupMode::kAutomatic;
  const bool opened = ngx_http_get_module_ctx(r, ngx_pagespeed_etag_filter) ==
                      &ps_module_gzip_types_mark;
  if (!automatic && !opened) return;
  const bool listed = ps_has_header_token(r, "Vary", "Accept-Encoding") ||
                      ps_has_header_token(r, "Vary", "*");
  if (automatic) {
    if (listed) r->gzip_vary = 0;
    return;
  }
  if (listed) return;
  ngx_table_elt_t* vary =
      static_cast<ngx_table_elt_t*>(ngx_list_push(&r->headers_out.headers));
  if (vary == nullptr) return;
  vary->hash = 1;
#if defined(nginx_version) && nginx_version >= 1023000
  vary->next = nullptr;
#endif
  ngx_str_set(&vary->key, "Vary");
  ngx_str_set(&vary->value, "Accept-Encoding");
#endif
}

// The etag filter's work for a Markdown answer of the HTML cache (see
// ps_etag_header_filter): the header set enforced a final time, a transport
// conflict counted once, and no compressor's Vary stamp, as the answer
// states its one Vary line itself.
ngx_int_t ps_daemon_html_final_enforcement(ngx_http_request_t* r,
                                           PsDaemonHtmlRequest* state) {
  // A coded answer whose length a stage cleared: a body filter (sub_filter,
  // ssi, addition and the like, which clear the length when they will
  // rewrite the body) would rewrite the coded bytes.  The plain copy goes
  // out instead, with its own tag, as such a filter expects text.  Nothing
  // has been written to the client yet: this is the last header filter.
  if (state->no_compress_coded && !state->coded_fallback &&
      state->no_compress != nullptr && state->no_compress->hash != 0 &&
      !state->answer.plain_etag.empty() &&
      DaemonHtmlAnswerContentLength(state->answer) >= 0 &&
      r->headers_out.content_length_n < 0) {
    state->coded_fallback = true;
    state->no_compress->hash = 0;
#if (NGX_HTTP_GZIP)
    r->gzip_ok = 0;
#endif
    if (r->headers_out.content_encoding == state->no_compress) {
      r->headers_out.content_encoding = nullptr;
    }
    DaemonHtmlHeaderLines plain;
    for (const auto& [name, value] : state->answer.headers) {
      if (StringCaseEqual(name, "Content-Encoding")) continue;
      if (StringCaseEqual(name, "ETag")) {
        plain.emplace_back(name, state->answer.plain_etag);
      } else if (StringCaseEqual(name, "Content-Length")) {
        // A stage cleared the length; the plain copy goes out chunked.
      } else {
        plain.emplace_back(name, value);
      }
    }
    state->answer.headers = std::move(plain);
  }
  bool conflict = false;
  if (ps_daemon_html_enforce_markdown(r, state, &conflict) != NGX_OK) {
    return NGX_ERROR;
  }
  if (conflict && !state->conflict_noted && state->engine != nullptr) {
    state->conflict_noted = true;
    state->engine->NoteTransportConflict();
  }
#if (NGX_HTTP_GZIP)
  r->gzip_vary = 0;
#endif
  return NGX_OK;
}

// Whether the response r is about to send may be given the in-place s-maxage
// (ResponseHeaders::MayAddSMaxAgeForRequest), judged on its headers as they
// are now and on the request's own properties.
static bool ps_may_add_s_maxage(ngx_http_request_t* r) {
  RequestHeaders request_headers;
  copy_request_headers_from_ngx(r, &request_headers);
  // A copy, with a Date and its caching computed.
  ResponseHeaders unstamped;
  copy_response_headers_from_ngx(r, &unstamped);
  return unstamped.MayAddSMaxAgeForRequest(request_headers.GetProperties());
}

ngx_int_t ps_etag_header_filter(ngx_http_request_t* r) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  // A Markdown answer of the HTML cache: the module's last header filter,
  // after the compressors and every other module filter, enforces the
  // answer's header set a final time, and does none of the Vary and
  // s-maxage work below.  A Content-Encoding or Content-Range some stage
  // added despite the no-compress mark stays, so the body stays readable,
  // and is counted.
  if (ps_daemon_html_markdown(r, ctx)) {
    if (ps_daemon_html_final_enforcement(r, ctx->daemon_html) != NGX_OK) {
      return NGX_ERROR;
    }
    return ngx_http_ef_next_header_filter(r);
  }
  ps_merge_compressor_vary(r, ctx);
  ps_state_module_gzip_vary(r);
#if (NGX_HTTP_GZIP)
  if (ctx && ctx->psol_vary_accept_only) {
    // One shot, and only while the module's Vary is really on this
    // response: a response that replaced the module's (an error page sent
    // after the headers were cleaned) keeps the compressor's own stamp.
    ctx->psol_vary_accept_only = false;
    ngx_table_elt_t* header;
    NgxListIterator it(&(r->headers_out.headers.part));
    while ((header = it.Next()) != nullptr) {
      if (header->hash != 0 && STR_CASE_EQ_LITERAL(header->key, "Vary") &&
          ps_vary_lists_accept_encoding(header->value)) {
        r->gzip_vary = 0;
        break;
      }
    }
  }
#endif

  // The s-maxage rewrite is a classic-substrate mechanism: it shortens a
  // downstream cache's hold on UNOPTIMIZED bytes served from this module's
  // own cache so they are re-fetched once optimized.  A daemon-side recorder
  // changes nothing about how this response is served -- it is the origin's
  // answer passing through -- so its Cache-Control stays the origin's.
  //
  // The daemon conjunct is LOAD-BEARING: with the module in its proper chain
  // position this filter runs after the in-place header filter, so on the
  // daemon path the recorder already exists when this gate is evaluated, and
  // the conjunct is the only thing that keeps the origin's Cache-Control
  // from being rewritten here.
  //
  // Never on the response to a request that carried Authorization.  The
  // recorder refuses to store such a response unless the origin marked it
  // public (ResponseHeaders::IsProxyCacheable), and s-maxage is one of the
  // directives that lets a shared cache store a response to an authenticated
  // request and reuse it for other clients (RFC 9111 section 3.5): adding it
  // here would grant downstream caches a permission the origin did not give.
  // This is the header the recorder's has_authorization is computed from, so
  // the two cannot disagree.  A request with more header lines than the
  // module keeps counts as authorized there too (RequestHeaders::
  // GetProperties), and ps_may_add_s_maxage refuses it.
  //
  // And only where ps_may_add_s_maxage allows it.
  if (ctx && ctx->recorder && !ctx->daemon_recorder &&
      r->headers_in.authorization == nullptr) {
    ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
    int s_maxage_sec =
        cfg_s->server_context->global_options()->EffectiveInPlaceSMaxAgeSec();
    if (s_maxage_sec != -1 && ps_may_add_s_maxage(r)) {
      GoogleString existing_cache_control;
      bool cache_control_present =
          ps_get_cache_control(r, &existing_cache_control);
      GoogleString updated_cache_control;
      if (ResponseHeaders::ApplySMaxAge(s_maxage_sec, existing_cache_control,
                                        &updated_cache_control)) {
        // We're modifing the cache control header; save a copy first.
        // NULL indicates that the header was not present.
        ctx->recorder->SaveCacheControl(
            cache_control_present ? existing_cache_control.c_str() : nullptr);

        // Replace the cache-control with our new s-maxage-including one.
        ps_set_cache_control(
            r, string_piece_to_pool_string(r->pool, updated_cache_control));
      }
    }
  }

  return ngx_http_ef_next_header_filter(r);
}

// Makes sure a body buffer's bytes are in memory.  A defensive fallback: see
// the two cases inside.  Returns NGX_OK on success, NGX_ERROR on failure.
static ngx_int_t ps_read_file_buffer(ngx_http_request_t* r, ngx_buf_t* buf) {
  // With sendfile on, nginx's copy filter hands on a buffer that is in memory
  // AND still marked as file-backed (so an untouched buffer can go out through
  // sendfile).  Such a buffer needs no read: its bytes are already at pos.
  if (!buf->in_file || ngx_buf_in_memory(buf)) {
    return NGX_OK;  // Already in memory
  }

  off_t size = buf->file_last - buf->file_pos;
  if (size <= 0) {
    return NGX_OK;  // Empty file buffer
  }

  // A buffer that is ONLY file-backed.  With the module in its proper chain
  // position the copy filter has read static files into memory before the
  // body filters run, so this is not expected; if some flow still hands over
  // a pure file buffer, the read below happens synchronously on the event
  // thread, and it must stay observable, not silent.
  ngx_log_error(NGX_LOG_INFO, r->connection->log, 0,
                "pagespeed: synchronous read of %O bytes for %V", size,
                &r->uri);

  // Allocate memory for the file content
  u_char* data = static_cast<u_char*>(ngx_palloc(r->pool, size));
  if (data == nullptr) {
    ngx_log_error(NGX_LOG_ERR, r->connection->log, 0,
                  "pagespeed: failed to allocate %O bytes for file buffer",
                  size);
    return NGX_ERROR;
  }

  // Read the file content
  ssize_t n = ngx_read_file(buf->file, data, size, buf->file_pos);
  if (n == NGX_ERROR) {
    ngx_log_error(NGX_LOG_ERR, r->connection->log, ngx_errno,
                  "pagespeed: failed to read file buffer");
    return NGX_ERROR;
  }

  if (n != size) {
    ngx_log_error(NGX_LOG_ERR, r->connection->log, 0,
                  "pagespeed: partial read of file buffer: %z of %O", n, size);
    return NGX_ERROR;
  }

  // Convert the buffer from file-based to memory-based
  buf->pos = data;
  buf->last = data + size;
  buf->start = data;
  buf->end = data + size;
  buf->in_file = 0;
  buf->file_pos = 0;
  buf->file_last = 0;
  buf->file = nullptr;
  buf->memory = 1;
  buf->temporary = 1;

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "pagespeed: read %O bytes from file buffer into memory", size);

  return NGX_OK;
}

namespace html_rewrite {

// DaemonHtmlCache.  The recording of an HTML response by the HTML cache
// engine (daemon_html_engine.h): the final view is what the response carries
// at the input of the module's HTML filter, before ps_resource_handler and
// ps_strip_html_headers change anything, so nginx's headers filter (expires,
// add_header) and every header filter above this one have run; the store
// view was taken at the first header filter, before any of them
// (ps_daemon_html_take_origin_lines).  A line the configuration added that
// the cache could not reproduce refuses as headers:<name>, and one that makes
// the response private, no-store or sets a cookie refuses for that.  Without
// an engine (the option off, or report-only without a library that publishes
// the store policy: DaemonHtmlCacheQuiet) the only things that run are the
// mode and engine checks in ps_html_rewrite_header_filter.
//
// Returns nullptr when the engine records nothing; `*unavailable` then says
// whether that is for want of a library that can classify, which the caller
// counts once it knows the module handles the response.
std::unique_ptr<DaemonHtmlRecording> ps_start_daemon_html_recording(
    ngx_http_request_t* r, ps_request_ctx_t* ctx, NgxServerContext* context,
    bool* unavailable) {
  *unavailable = false;
  DaemonHtmlEngine* engine = context->daemon_html_engine();
  if (engine == nullptr) return nullptr;
#if (NGX_HTTP_CACHE)
  // nginx answered from its own cache (proxy_cache, fastcgi_cache, ...) with
  // a copy that is not the origin's current answer: a stale one, one being
  // updated, or one it revalidated without the body.  Never stored; a miss,
  // a bypass, an expired entry fetched again and a fresh hit are judged by
  // the normal rules.
  if (r->upstream != nullptr &&
      (r->upstream->cache_status == NGX_HTTP_CACHE_STALE ||
       r->upstream->cache_status == NGX_HTTP_CACHE_UPDATING ||
       r->upstream->cache_status == NGX_HTTP_CACHE_REVALIDATED)) {
    ps_daemon_html_count(context, kDaemonHtmlRefusedUpstreamCache);
    return nullptr;
  }
#endif
  DaemonHtmlRequestFacts facts;
  ps_daemon_html_request_facts(r, context, GoogleUrl(ps_determine_url(r)),
                               &facts);
  // The store runs its blocking work through the request's port, which
  // posts it to the record arm's sequence.  Without the store view (taken at
  // the first header filter) the response is only reported, never stored:
  // the final view alone may lack what proxy_hide_header hid.
  PsDaemonHtmlRequest* state = ps_daemon_html_state(ctx);
  // Captures r: the engine calls this only synchronously, inside the
  // StartRecording call below on this request's thread, never from the
  // port's posted work, so r is alive whenever it runs.
  state->store_port.note_rule = [r](const GoogleString& rule) {
    PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
    if (slot != nullptr) slot->html_cache_rule = rule;
  };
  DaemonHtmlPort* store_port =
      state->has_origin_lines ? &state->store_port : nullptr;
#if (nginx_version < NGINX_1_13_10)
  // Below the serve floor (ps_daemon_html_serve) nothing is stored either:
  // the response is only reported, so no entry stored here can be served
  // after an upgrade.
  store_port = nullptr;
#endif
  std::unique_ptr<DaemonHtmlRecording> recording =
      engine->StartRecording(facts, store_port, unavailable);
  if (recording == nullptr) return nullptr;

  recording->set_status(r->headers_out.status);
  // The final view: the response here, after nginx's headers filter
  // (expires, add_header) and every header filter above this one.
  DaemonHtmlHeaderLines final_lines;
  ps_daemon_html_response_lines(r, &final_lines);
  // The store view: the origin's lines at the first header filter.
  recording->SetOriginHeaders(state->has_origin_lines ? state->origin_lines
                                                      : final_lines);
  recording->set_origin_sent_caching_line(state->has_origin_lines &&
                                          state->upstream_caching_line);
  recording->NoteFinalHeaders(std::move(final_lines));
  return recording;
}
ngx_http_output_header_filter_pt ngx_http_next_header_filter;
ngx_http_output_body_filter_pt ngx_http_next_body_filter;

// Ends the page's recording unstored: a subrequest's output is, or may be,
// in the page (see ps_daemon_html_tap_body).
void ps_daemon_html_refuse_subrequest_output(ngx_http_request_t* r,
                                             ps_request_ctx_t* ctx) {
  ctx->daemon_html_recording->Finish(true);
  delete ctx->daemon_html_recording;
  ctx->daemon_html_recording = nullptr;
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  ps_daemon_html_count(cfg_s->server_context,
                       kDaemonHtmlRefusedSubrequestOutput);
}

// An internal pass that error_page sent here with a status of its own
// (`error_page 404 =200 /index.php`): the module leaves an error response
// alone, so this pass never reaches the recording below.  A page answer of
// that kind is still put to the engine's store decision, as the recording
// of any other internal pass is, where it is refused and counted
// (daemon_html_internal_refused, cause error_page); nothing is recorded.
void ps_daemon_html_refuse_error_page(ngx_http_request_t* r,
                                      NgxServerContext* context) {
  DaemonHtmlEngine* engine = context->daemon_html_engine();
  // A serving mode only: where nothing can be stored there is no store
  // decision to refuse at.
  if (engine == nullptr ||
      engine->config().mode < DaemonHtmlMode::kServeVariants ||
      !engine->config().agent_optimize ||
      r->headers_out.status != NGX_HTTP_OK ||
      ps_daemon_html_client_method(r, nullptr) == NGX_HTTP_HEAD) {
    return;
  }
  const ContentType* content_type =
      MimeTypeToContentType(str_to_string_piece(r->headers_out.content_type));
  if (content_type == nullptr || !content_type->IsHtmlLike()) return;
  DaemonHtmlRequestFacts facts;
  ps_daemon_html_request_facts(r, context, GoogleUrl(ps_determine_url(r)),
                               &facts);
  if (!facts.internal) return;  // Never: the pass carries an error status.
  // The port the engine needs to reach its store decision; an internal
  // request is refused there, so nothing ever runs on it.
  NgxDaemonHtmlStorePort port;
  bool unavailable = false;
  // Refused unless serving is unavailable, when a recording for the report
  // comes back: it is dropped unfinished, so it reports nothing either.
  engine->StartRecording(facts, &port, &unavailable);
}

// After pagespeed has had a chance to run, copy the headers it produced to
// nginx so it can send them out to the browser.
ngx_int_t ps_html_rewrite_header_filter(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (ps_disabled(cfg_s)) {
    return ngx_http_next_header_filter(r);
  }

  if (r != r->main) {
    // Don't handle subrequests.  But a subrequest that sends a header while
    // the page is recorded puts (or may put) its output into the page, even
    // when that output never reaches this module's body filter as the
    // subrequest's (an in-memory include read back by SSI echo, or an empty
    // body): the page is not stored.  A background subrequest (mirror, a
    // cache's background update) adds nothing to the page; one made before
    // the page's header (auth_request) finds no recording yet.  Only the
    // subrequest itself is asked: one made under a background subrequest
    // still refuses, which only keeps a page from being stored.
    bool background = false;
#if defined(nginx_version) && nginx_version >= 1013001
    background = r->background;
#endif
    ps_request_ctx_t* main_ctx = ps_get_request_context(r->main);
    if (!background && main_ctx != nullptr &&
        main_ctx->daemon_html_recording != nullptr) {
      ps_daemon_html_refuse_subrequest_output(r->main, main_ctx);
    }
    return ngx_http_next_header_filter(r);
  }
  // Poll for cache flush on every request (polls are rate-limited).  A
  // context that was never child-initialized has no timer or cache path to
  // poll with.
  if (cfg_s->server_context->initialized()) {
    cfg_s->server_context->FlushCacheIfNecessary();
    cfg_s->server_context->MaybeTickDaemonHtmlEngine(
        g_daemon_html_admin_runner);
  }

  if (r->err_status != 0 && r->internal &&
      cfg_s->server_context->initialized()) {
    ps_daemon_html_refuse_error_page(r, cfg_s->server_context);
  }

  ps_request_ctx_t* ctx = ps_get_request_context(r);

  if (ctx == nullptr || ctx->html_rewrite == false) {
    return ngx_http_next_header_filter(r);
  }

  if (r->err_status != 0) {
    ctx->html_rewrite = false;
    return ngx_http_next_header_filter(r);
  }

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "http pagespeed html rewrite header filter \"%V\"", &r->uri);

  // We don't know what this request is, but we only want to send html through
  // to pagespeed.  Check the content type header and find out.
  const ContentType* content_type =
      MimeTypeToContentType(str_to_string_piece(r->headers_out.content_type));
  if (content_type == nullptr || !content_type->IsHtmlLike()) {
    // Unknown or otherwise non-html content type: skip it.
    ctx->html_rewrite = false;
    return ngx_http_next_header_filter(r);
  }

  ps_count_agent_class_page(r, cfg_s->server_context);

  // As on Apache, the report covers a 200 that carries a body: nothing else,
  // a HEAD included, is recorded or counted.  serve-variants records the
  // same responses, and stores those the engine may store.
  // A page the cache answered is never recorded (its facts carry the mark,
  // and the engine would refuse it); the record-hits test seam asks anyway,
  // to prove that refusal.  Without an engine nothing is recorded, as on
  // Apache and IIS.
  const bool daemon_html_served = ps_daemon_html_served(ctx);
  const bool daemon_html_report =
      cfg_s->server_context->global_options()->daemon_html_cache() !=
          RewriteOptions::kDaemonHtmlCacheOff &&
      r->headers_out.status == NGX_HTTP_OK &&
      ps_daemon_html_client_method(r, nullptr) != NGX_HTTP_HEAD &&
      (!daemon_html_served || DaemonHtmlRecordHitsActive()) &&
      cfg_s->server_context->daemon_html_engine() != nullptr;
  std::unique_ptr<DaemonHtmlRecording> daemon_html_recording;
  bool daemon_html_unavailable = false;
  if (daemon_html_report) {
    daemon_html_recording = ps_start_daemon_html_recording(
        r, ctx, cfg_s->server_context, &daemon_html_unavailable);
  }

  ngx_int_t rc = ps_resource_handler(r, true /* html rewrite */,
                                     RequestRouting::kResource);
  if (rc != NGX_OK) {
    ctx->html_rewrite = false;
    return ngx_http_next_header_filter(r);
  }

  if (daemon_html_recording != nullptr) {
    ctx->daemon_html_recording = daemon_html_recording.release();
  } else if (daemon_html_unavailable) {
    cfg_s->server_context->daemon_html_engine()->CountUnavailable();
  }

  if (r->headers_out.content_encoding &&
      r->headers_out.content_encoding->value.len) {
    // headers_out.content_encoding will be set to the exact last
    // Content-Encoding response header value that nginx receives. To
    // check if there were multiple (aka stacked) encodings in the
    // response headers, we must iterate them all.
    if (!ps_has_stacked_content_encoding(r)) {
      StringPiece content_encoding =
          str_to_string_piece(r->headers_out.content_encoding->value);
      GzipInflater::InflateType inflate_type = GzipInflater::kGzip;
      bool is_encoded = false;
      if (StringCaseEqual(content_encoding, "deflate")) {
        is_encoded = true;
        inflate_type = GzipInflater::kDeflate;
      } else if (StringCaseEqual(content_encoding, "gzip")) {
        is_encoded = true;
      }

      if (is_encoded) {
        r->headers_out.content_encoding->hash = 0;
        r->headers_out.content_encoding = nullptr;
        ctx->inflater_ = new GzipInflater(inflate_type);
        ctx->inflater_->Init();
        ctx->inflater_->set_max_inflated_bytes(
            GzipInflater::kMaxInflatedHtmlBytes);
      }
    }
  }

  // Note the private and no-store the operator or the origin stated, before
  // the optimization library computes the page's caching headers: the
  // Cache-Control the module writes on the rewritten page keeps them.
  ctx->html_cache_control_limits = NgxCacheControlLimits();
  {
    ngx_table_elt_t* header;
    NgxListIterator it(&(r->headers_out.headers.part));
    while ((header = it.Next()) != nullptr) {
      if (header->hash != 0 &&
          STR_CASE_EQ_LITERAL(header->key, "Cache-Control")) {
        NgxNoteCacheControlLimits(str_to_string_piece(header->value),
                                  &ctx->html_cache_control_limits);
      }
    }
  }

  ps_strip_html_headers(r);
  // See https://github.com/apache/incubator-pagespeed-ngx/issues/819
  ctx->location_field_set = r->headers_out.location != nullptr;

  // TODO(jefftk): is this thread safe?
  copy_response_headers_from_ngx(r, ctx->base_fetch->response_headers());

  ps_set_buffered(r, true);
  r->filter_need_in_memory = 1;
  return NGX_AGAIN;
}

// The HTML cache's tap on a recorded page's body, at the HTML filter's input
// (file buffers were read into memory above).
void ps_daemon_html_tap_body(ngx_http_request_t* r, ps_request_ctx_t* ctx,
                             ngx_chain_t* in) {
  // A page with a subrequest's output in it (ssi include, the addition
  // module's add_before_body and add_after_body) is never stored: the
  // included part's own freshness and caching rules would not be respected
  // for the page's lifetime.  nginx's postpone filter, ahead of this one,
  // hands a subrequest's output down as the main request's while that
  // subrequest is the connection's active request, so any call made then
  // refuses; a subrequest still pending when the page ends (r->postponed)
  // refuses too; and a subrequest's header refuses already
  // (ps_html_rewrite_header_filter), for output that never passes here as
  // the subrequest's.
  bool page_ends = false;
  for (ngx_chain_t* cl = in; cl != nullptr; cl = cl->next) {
    if (cl->buf->last_buf) page_ends = true;
  }
  if (r->connection->data != r || (page_ends && r->postponed != nullptr)) {
    ps_daemon_html_refuse_subrequest_output(r, ctx);
    return;
  }
  for (ngx_chain_t* cl = in; cl != nullptr; cl = cl->next) {
    const ngx_buf_t* buf = cl->buf;
    if (ngx_buf_in_memory(buf)) {
      ctx->daemon_html_recording->AddBody(reinterpret_cast<char*>(buf->pos),
                                          buf->last - buf->pos);
    }
    if (buf->last_buf) {
      ctx->daemon_html_recording->set_body_ended();
      ctx->daemon_html_recording->Finish(r->connection->error != 0);
    }
  }
}

ngx_int_t ps_html_rewrite_body_filter(ngx_http_request_t* r, ngx_chain_t* in) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (ps_disabled(cfg_s)) {
    return ngx_http_next_body_filter(r, in);
  }

  if (r != r->main) {
    // Don't handle subrequests.
    return ngx_http_next_body_filter(r, in);
  }
  // Don't need to check for a cache flush; already did in
  // ps_html_rewrite_header_filter.

  ps_request_ctx_t* ctx = ps_get_request_context(r);

  if (ctx == nullptr || ctx->html_rewrite == false) {
    // ctx is null iff we've decided to pass through this request unchanged.
    return ngx_http_next_body_filter(r, in);
  }

  // We don't want to handle requests with errors, but we should be dealing with
  // that in the header filter and not initializing ctx.
  CHECK(r->err_status == 0);  // NOLINT

  // Convert any file-based buffers to memory buffers.  This is a defensive
  // fallback: with the module in its proper chain position most responses
  // arrive as memory, and any actual read is logged at info level in
  // ps_read_file_buffer so it cannot pass silently.
  for (ngx_chain_t* cl = in; cl != nullptr; cl = cl->next) {
    if (cl->buf->in_file) {
      ngx_int_t rc = ps_read_file_buffer(r, cl->buf);
      if (rc != NGX_OK) {
        return NGX_ERROR;
      }
    }
  }

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "http pagespeed html rewrite body filter \"%V\"", &r->uri);

  if (ctx->daemon_html_recording != nullptr) {
    ps_daemon_html_tap_body(r, ctx, in);
  }

  if (in != nullptr) {
    // Send all input data to the proxy fetch.
    ps_send_to_pagespeed(r, ctx, cfg_s, in);
  }

  return ngx_http_next_body_filter(r, nullptr);
}

void ps_html_rewrite_filter_init() {
  ngx_http_next_header_filter = ngx_http_top_header_filter;
  ngx_http_top_header_filter = ps_html_rewrite_header_filter;

  ngx_http_next_body_filter = ngx_http_top_body_filter;
  ngx_http_top_body_filter = ps_html_rewrite_body_filter;
}

}  // namespace html_rewrite

using html_rewrite::ps_html_rewrite_filter_init;

namespace in_place {

ngx_http_output_header_filter_pt ngx_http_next_header_filter;
ngx_http_output_body_filter_pt ngx_http_next_body_filter;

ngx_http_output_header_filter_pt ngx_http_next_origin_caching_header_filter;

// Takes the origin's caching headers for a response that is about to be
// recorded.  Installed by ps_install_origin_caching_filter as the FIRST
// header filter of the chain, whatever the module's position in the filter
// list (the Bazel-built module's ngx_module_order, the config build's, a
// static build's), so the headers filter (expires, add_header) and any
// third-party header filter have not run yet.  Only the main request of a
// response one of the recorders will see.
ngx_int_t ps_origin_caching_header_filter(ngx_http_request_t* r) {
  if (r == r->main) {
    // DaemonHtmlCache: an unsafe request's answer invalidates what it names.
    ps_daemon_html_note_unsafe(r);
    ps_request_ctx_t* ctx = ps_get_request_context(r);
    // DaemonHtmlCache: the store view of an HTML response.
    ps_daemon_html_take_origin_lines(r, ctx);
    if (ctx != nullptr &&
        (ctx->daemon_record_pending || ctx->recorder != nullptr)) {
      ResponseHeaders* origin = new ResponseHeaders();
      copy_origin_caching_headers_from_ngx(r, origin);
      delete ctx->origin_caching_headers;
      ctx->origin_caching_headers = origin;
      if (ctx->daemon_record_pending) {
        // The upstream's lines, and with them what the response holds here:
        // a header set before the upstream answered counts as the origin's.
        ResponseHeaders* all = new ResponseHeaders(*origin);
        if (r->upstream != nullptr) {
          copy_headers_from_table(r->headers_out.headers, all);
        }
        delete ctx->origin_headers;
        ctx->origin_headers = all;
      }
    }
  }
  return ngx_http_next_origin_caching_header_filter(r);
}

// Hands the headers ps_origin_caching_header_filter took to the recorder.
void ps_give_origin_caching_headers(ps_request_ctx_t* ctx,
                                    IproRecorder* recorder) {
  if (ctx->origin_caching_headers != nullptr) {
    recorder->SetOriginCachingHeaders(*ctx->origin_caching_headers);
    delete ctx->origin_caching_headers;
    ctx->origin_caching_headers = nullptr;
  }
}

// Whether nginx still serves the request under the URI and query in-place
// optimization was decided on.  A later step of the same pass (try_files
// picking another file, chosen from a request header or a flag file) can
// serve another file's response without an internal redirect; that response
// is never recorded under the client's URL.
bool ps_in_place_uri_kept(ngx_http_request_t* r, const ps_request_ctx_t* ctx) {
  return str_to_string_piece(r->uri) == ctx->in_place_uri &&
         str_to_string_piece(r->args) == ctx->in_place_args;
}

// Header filter to support IPRO.
//
// The control flow here is tricky, probably excessively so.
ngx_int_t ps_in_place_check_header_filter(ngx_http_request_t* r) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);

  // A page the HTML cache answered: no in-place recorder for it.
  if (ctx == nullptr || ps_daemon_html_served(ctx)) {
    return ngx_http_next_header_filter(r);
  }

  if (ctx->daemon_record_pending) {
    // The daemon substrate did no in-place lookup for this request, so this
    // pass is the only one this filter makes for it: build the recorder
    // here, at the same point in the filter chain where the classic path
    // hands its recorder the preliminary headers.
    ctx->daemon_record_pending = false;
    // A response nginx served under another URI than the one the decision
    // was made on is not recorded (ps_in_place_uri_kept).
    //
    // NOT the HEAD guard, and not a 204/304 guard either: nginx's core
    // header filter sets header_only for a HEAD, a 204 and a 304 DOWNSTREAM
    // of this filter, so at this position the flag is effectively never
    // set -- the only main-request setter that can already have run is
    // nginx's post_action.  A HEAD never gets the mark (the method is
    // tested there), and status filtering is the recorder's: it refuses
    // anything but a 200.
    if (!r->header_only && ps_in_place_uri_kept(r, ctx)) {
      ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
      NgxServerContext* server_context = cfg_s->server_context;
      const SystemRewriteOptions* options =
          SystemRewriteOptions::DynamicCast(server_context->global_options());

      DaemonRecordRequest record_request;
      // The URL the rest of the module already agreed on and the classic
      // recorder already keys on: PageSpeed control parameters stripped,
      // X-Forwarded-Proto honoured.  The serve arm will key on the same
      // three fields.
      GoogleUrl full_url(ctx->url_string);
      full_url.PathAndLeaf().CopyToString(&record_request.url);
      full_url.HostAndPort().CopyToString(&record_request.hostname);
      full_url.Scheme().CopyToString(&record_request.scheme);
      // The site of the server block that admitted the request, from its
      // server-scope fragment; a location's CacheFragment does not move it.
      record_request.site = SiteIdFromServerFragment(
          server_context->global_options()->cache_fragment());
      // The stored original's age counts from here, as the HTML cache's does.
      record_request.request_start_ms =
          static_cast<int64>(r->start_sec) * Timer::kSecondMs + r->start_msec;

      RequestHeaders request_headers;
      copy_request_headers_from_ngx(r, &request_headers);
      RequestHeaders::Properties props = request_headers.GetProperties();
      // On nginx today this OR adds nothing: headers_in.user is only ever
      // set from a decodable Authorization: Basic header, which the header
      // test already covers.  It stays as the counterpart of Apache's
      // request_->user in case a module ever populates the field otherwise.
      // The real gap, here as on the classic path, is a request
      // authenticated WITHOUT an Authorization header -- auth_request, a
      // session or token scheme without cookies, client-certificate TLS:
      // such a response is recorded as unauthenticated.  Against that,
      // nginx still runs its access phase per request before any future
      // serve of the recorded entry.
      props.has_authorization =
          props.has_authorization || r->headers_in.user.len > 0;
      record_request.request_properties = props;
      record_request.has_origin = request_headers.Has(HttpAttributes::kOrigin);
      const ps_loc_conf_t* cfg_l = ps_get_loc_config(r);
      const RewriteOptions* location_options =
          cfg_l != nullptr && cfg_l->options != nullptr
              ? cfg_l->options
              : server_context->global_options();
      record_request.ignore_origin_no_transform =
          !location_options->disable_rewrite_on_no_transform();

      // LookupJoined, not Lookup1: the capability headers are routinely
      // multi-token ("image/avif,image/webp,*/*", "gzip, deflate, br"), and
      // a comma-split value is several values, which Lookup1 reports as
      // absent -- the record key would carry a no-capability mask for every
      // such request, and the notification would ask the daemon for the
      // wrong variant family.
      record_request.accept =
          request_headers.LookupJoined(HttpAttributes::kAccept);
      record_request.user_agent =
          request_headers.LookupJoined(HttpAttributes::kUserAgent);
      record_request.save_data = request_headers.LookupJoined("Save-Data");
      record_request.accept_encoding =
          request_headers.LookupJoined(HttpAttributes::kAcceptEncoding);
      record_request.sec_ch_dpr = request_headers.LookupJoined("Sec-CH-DPR");

      // The resolved configuration, stated as a value.  This port renders it
      // from the server-global options rather than from a per-request
      // resolution: a request carrying its own option overrides records
      // under the server's context, which asks the daemon for the server's
      // variants -- a missed optimization for that request, never a wrong
      // one.
      if (options != nullptr &&
          OptionContext::Compute(*options, &record_request.option_context,
                                 &record_request.option_signature) !=
              OptionContextStatus::kOk) {
        record_request.option_context.clear();
        record_request.option_signature.clear();
      }

      IproRecorder* recorder = nullptr;
      if (options != nullptr) {
        recorder = MakeDaemonIproRecorderIfOpen(
            server_context->daemon_adapter(), record_request,
            options->ComputeHttpOptions(), server_context->timer(),
            cfg_s->handler, server_context->rewrite_stats(),
            server_context->file_purge_fence());
      }
      if (recorder != nullptr) {
        ctx->recorder = recorder;
        ctx->daemon_recorder = true;
        ctx->record_body_bytes = 0;
        ps_give_origin_caching_headers(ctx, recorder);
        recorder->SetOriginHeaders(
            std::unique_ptr<ResponseHeaders>(ctx->origin_headers));
        ctx->origin_headers = nullptr;
        ResponseHeaders response_headers;
        copy_response_headers_from_ngx(r, &response_headers);
        recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                          &response_headers);
        // The body is forced into memory (nginx's copy filter, ahead of this
        // module, reads the flag) only for a recorder that still wants it,
        // decided from the headers just offered: a pass-through HTML page is
        // never recorded, so it keeps sendfile.  Never cleared here: another
        // filter may have set it for its own reasons.
        if (recorder->wants_body()) {
          r->filter_need_in_memory = 1;
        }
      } else if (server_context->daemon_health() == DaemonHealth::kReady &&
                 g_daemon_record_sequence != nullptr &&
                 ShouldPostDaemonOpenAttempt()) {
        // The verdict says the daemon is usable but this worker has no open
        // volume handle: record nothing for this request and ask for one
        // open, off the event thread, at most once per latch interval.
        PostDaemonOpenAttempt(g_daemon_record_sequence,
                              server_context->daemon_adapter());
      }
    }
    return ngx_http_next_header_filter(r);
  }

  if (ctx->recorder != nullptr) {
    ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                   "ps in place check header filter recording: %V", &r->uri);

    CHECK(!ctx->in_place);

    // The recorder was built when the lookup missed, before the rest of the
    // pass ran; a response nginx then served under another URI is not this
    // URL's, and nothing is recorded (ps_in_place_uri_kept).
    if (!ps_in_place_uri_kept(r, ctx)) {
      ctx->recorder->Fail();
    }

    // We didn't find this resource in cache originally, so we're recording it
    // as it passes us by.  At this point the headers from things that run
    // before us are set but not things that run after us, which means here is
    // where we need to check whether there's a "Content-Encoding: gzip".  If we
    // waited to do this in ps_in_place_body_filter we wouldn't be able to tell
    // the difference between response headers that have "C-E: gz" because we're
    // proxying for an upstream that gzipped the content and response headers
    // that have it because the gzip filter (which runs after us) is going to
    // produce gzipped output.
    //
    // The recorder will do this checking, so pass it the headers.
    ps_give_origin_caching_headers(ctx, ctx->recorder);
    ResponseHeaders response_headers;
    copy_response_headers_from_ngx(r, &response_headers);
    ctx->recorder->ConsiderResponseHeaders(IproRecorder::kPreliminaryHeaders,
                                           &response_headers);
    return ngx_http_next_header_filter(r);
  }

  if (!ctx->in_place) {
    return ngx_http_next_header_filter(r);
  }

  // If our request was finalized during the IPRO lookup, we decline.
  if (r->connection->error) {
    return ps_decline_request(r);
  }

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "ps in place check header filter initial: %V", &r->uri);

  int status_code = r->headers_out.status;
  bool status_ok = (status_code != 0) && (status_code < 400);

  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  NgxServerContext* server_context = cfg_s->server_context;
  MessageHandler* message_handler = cfg_s->handler;
  GoogleString url = ps_determine_url(r);
  // The URL we use for cache key is a bit different since it may
  // have PageSpeed query params removed.
  GoogleString cache_url = ctx->url_string;

  // continue process
  if (status_ok) {
    ctx->in_place = false;

    server_context->rewrite_stats()->ipro_served()->Add(1);
    // Per-request lines stay out of the shared message history: the
    // ipro_* statistics are the counters.  Visible with error_log debug.
    VLOG(1) << "Serving rewritten resource in-place: " << url;

    return ngx_http_next_header_filter(r);
  }

  if (status_code == CacheUrlAsyncFetcher::kNotInCacheStatus &&
      !r->header_only) {
    server_context->rewrite_stats()->ipro_not_in_cache()->Add(1);
    VLOG(1) << "Could not rewrite resource in-place "
               "because URL is not in cache: "
            << cache_url;
    // A HEAD is a miss like any other, but it gets no recorder: it has no
    // body to record, so a recorder could only end in an
    // incomplete-recording failure at teardown.  The guard is the METHOD,
    // not r->header_only: nginx sets header_only for a HEAD in its core
    // header filter, downstream of this one.  The header_only test above is
    // not dead: nginx's post_action sets the flag before its internal
    // redirect and keeps the method, and such a request has no body either.
    //
    // Nor does a request whose query is not r->args
    // (in_place_record_key_agrees).
    if ((r->method & NGX_HTTP_HEAD) || !ctx->in_place_record_key_agrees) {
      return ps_decline_request(r);
    }
    const SystemRewriteOptions* options =
        SystemRewriteOptions::DynamicCast(ctx->driver->options());

    RequestContextPtr request_context(
        cfg_s->server_context->NewRequestContext(r));
    request_context->set_options(options->ComputeHttpOptions());
    RequestHeaders request_headers;
    copy_request_headers_from_ngx(r, &request_headers);
    // This URL was not found in cache (neither the input resource nor
    // a ResourceNotCacheable entry) so we need to get it into cache
    // (or at least a note that it cannot be cached stored there).
    // The in-place body filter feeds the recorder as the response streams
    // through.
    // The recorder is built through the record gate rather than here: that
    // function is the single place in the tree allowed to construct one, and
    // it returns nullptr for every substrate other than the classic one.
    // nginx passes the literal kClassic, so it always constructs.
    ctx->recorder = MakeIproRecorderIfClassic(
        IproDisposition::kClassic, request_context, cache_url,
        ctx->driver->CacheFragment(), request_headers.GetProperties(),
        options->ipro_max_response_bytes(),
        options->ipro_max_concurrent_recordings(), server_context->http_cache(),
        server_context->statistics(), message_handler);
    // With the literal kClassic the gate always constructs, so this branch
    // is always taken today; it exists because a disposition that returns no
    // recorder must not force the response body into memory.
    if (ctx->recorder != nullptr) {
      ctx->record_body_bytes = 0;
      // set in memory flag for in_place_body_filter.  Unlike the daemon
      // branch this cannot wait for wants_body(): the backend's headers do
      // not exist yet, so the recorder has decided nothing.
      r->filter_need_in_memory = 1;
    }

    // We don't have the response headers at all yet because we haven't yet gone
    // to the backend.
  } else {
    server_context->rewrite_stats()->ipro_not_rewritable()->Add(1);
    VLOG(1) << "Could not rewrite resource in-place: " << url;
  }

  return ps_decline_request(r);
}

// Finishes the request's recorder here, on the event thread, with the final
// headers: the path for a recorder in a state whose DoneAndSetHeaders does
// no I/O (see RecordStep::kFinishInline), so it takes no queue slot.
static void ps_finish_recorder_inline(ngx_http_request_t* r,
                                      ps_request_ctx_t* ctx, bool complete) {
  ResponseHeaders response_headers;
  copy_response_headers_from_ngx(r, &response_headers);
  // Deletes the recorder.
  ctx->recorder->DoneAndSetHeaders(&response_headers, complete);
  ctx->recorder = nullptr;
  ctx->daemon_recorder = false;
}

// If we've decided that we should record this response for future optimization
// with IPRO, then log the bytes as they come through
ngx_int_t ps_in_place_body_filter(ngx_http_request_t* r, ngx_chain_t* in) {
  ps_request_ctx_t* ctx = ps_get_request_context(r);

  if (ctx == nullptr || ctx->recorder == nullptr) {
    return ngx_http_next_body_filter(r, in);
  }

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "ps in place body filter: %V", &r->uri);

  // A recorder that no longer wants the body -- HTML, decided at the
  // headers, above all -- is finished now, before any buffer is read into
  // memory for it and without a completion-queue reservation, so a page
  // that is never recorded cannot use up the queue budget that resource
  // recordings need.  The response passes on untouched.  Finished with the
  // real headers at the first body buffer, so a page refused for having no
  // site is counted as such even if the client aborts later.
  if (NextRecordStep(*ctx->recorder, ctx->daemon_recorder,
                     false /* last_buf */) == RecordStep::kFinishInline) {
    bool last_buf = false;
    for (ngx_chain_t* cl = in; cl != nullptr; cl = cl->next) {
      if (cl->buf->last_buf) {
        last_buf = true;
      }
    }
    ps_finish_recorder_inline(r, ctx, last_buf);
    return ngx_http_next_body_filter(r, in);
  }

  // Convert any file-based buffers to memory buffers for IPRO recording.
  for (ngx_chain_t* cl = in; cl != nullptr; cl = cl->next) {
    if (cl->buf->in_file) {
      ngx_int_t rc = ps_read_file_buffer(r, cl->buf);
      if (rc != NGX_OK) {
        return NGX_ERROR;
      }
    }
  }

  IproRecorder* recorder = ctx->recorder;
  for (ngx_chain_t* cl = in; cl; cl = cl->next) {
    if (ngx_buf_size(cl->buf)) {
      CHECK(ngx_buf_in_memory(cl->buf));
      StringPiece contents(reinterpret_cast<char*>(cl->buf->pos),
                           ngx_buf_size(cl->buf));
      recorder->Write(contents, recorder->handler());
      ctx->record_body_bytes += contents.size();
    }

    if (cl->buf->flush) {
      recorder->Flush(recorder->handler());
    }

    const RecordStep step =
        NextRecordStep(*recorder, ctx->daemon_recorder, cl->buf->last_buf);
    if (step != RecordStep::kFeed) {
      if (step == RecordStep::kQueueDaemon) {
        // DoneAndSetHeaders opens the volume write and may notify the
        // daemon: blocking work, so it runs on the record arm's own pool,
        // not here.  The closure owns the recorder and the copied final
        // headers from here on; the pool's shutdown completes the recorder
        // even if the closure never runs.
        ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
        ResponseHeaders* headers = new ResponseHeaders();
        copy_response_headers_from_ngx(r, headers);
        // The drop counter lives on this server context's statistics object,
        // looked up per completion: there are several statistics objects
        // (the global one and each server's), so a process-wide cached
        // Variable* would count against whichever was registered first.
        // FindVariable, not GetVariable: a statistics object that ever
        // misses the registration degrades to an uncounted drop rather than
        // aborting the worker on GetVariable's CHECK.
        Variable* dropped = cfg_s->server_context->statistics()->FindVariable(
            kIproDaemonRecordDropped);
        // The queue reservation is clamped at the recorder's own content
        // cap: Write() stops buffering there and clears, so the bytes the
        // closure will actually hold never exceed it, and a reservation
        // larger than that only inflates the drop counter.
        const int64_t body_bytes =
            std::min(ctx->record_body_bytes,
                     static_cast<int64_t>(kDaemonOriginalContentCapBytes));
        if (g_daemon_record_sequence != nullptr &&
            TryQueueDaemonCompletion(body_bytes, dropped)) {
          g_daemon_record_sequence->Add(new DaemonRecordCompletion(
              recorder, headers, cl->buf->last_buf, body_bytes));
        } else {
          // No queue room (or no pool): the recording is finished inline as
          // incomplete, which stores nothing.  The response is unaffected.
          // The cap already counted the no-room case; a missing pool counts
          // here, so every refused completion shows up in the drop counter.
          if (g_daemon_record_sequence == nullptr && dropped != nullptr) {
            dropped->Add(1);
          }
          recorder->DoneAndSetHeaders(nullptr, false);
          delete headers;
        }
        ctx->recorder = nullptr;
        ctx->daemon_recorder = false;
      } else if (step == RecordStep::kQueueClassic) {
        // A complete classic recording ends in the HTTP cache write, which
        // may compress the body and wait on cache locks: it runs on the
        // classic record pool, not here.  The closure owns the recorder and
        // a copy of the final headers from here on; the pool's shutdown
        // completes the recorder even if the closure never runs.
        ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
        ResponseHeaders* headers = new ResponseHeaders();
        copy_response_headers_from_ngx(r, headers);
        // Looked up per completion for the same reason as the daemon arm's
        // counter: there are several statistics objects.
        Variable* dropped = cfg_s->server_context->statistics()->FindVariable(
            kIproClassicRecordDropped);
        // No clamp at the response cap is needed here: a recording that
        // reached the cap has failed and does not take this arm.  Nor is
        // ctx->driver available for the options: the request declined to
        // nginx when the recorder was created, which released the driver.
        const int64_t body_bytes = ctx->record_body_bytes;
        if (g_classic_record_sequence != nullptr &&
            TryQueueDaemonCompletion(body_bytes, dropped)) {
          g_classic_record_sequence->Add(
              new DaemonRecordCompletion(recorder, headers, true, body_bytes));
        } else {
          // No queue room (or no pool): finish as incomplete, which stores
          // nothing; the next request records again.  The caps already
          // counted the no-room case; a missing pool counts here.
          if (g_classic_record_sequence == nullptr && dropped != nullptr) {
            dropped->Add(1);
          }
          recorder->DoneAndSetHeaders(nullptr, false);
          delete headers;
        }
        ctx->recorder = nullptr;
      } else {
        // The recorder stopped wanting the body part-way (a failure, or a
        // body past the cap): DoneAndSetHeaders does no I/O on this path
        // (it counts the failure), so it stays inline and takes no queue
        // slot.
        ps_finish_recorder_inline(
            r, ctx,
            cl->buf->last_buf /* response is complete if last_buf is set */);
      }
      break;
    }
  }

  return ngx_http_next_body_filter(r, in);
}

void ps_in_place_filter_init() {
  ngx_http_next_header_filter = ngx_http_top_header_filter;
  ngx_http_top_header_filter = ps_in_place_check_header_filter;

  ngx_http_next_body_filter = ngx_http_top_body_filter;
  ngx_http_top_body_filter = ps_in_place_body_filter;
}

// Puts ps_origin_caching_header_filter at the head of the header filter
// chain.  Called from ps_init_module, which nginx runs once per cycle after
// every module's postconfiguration has built that cycle's chain (the chain
// is rebuilt from nginx's own header filter on every configuration load), so
// nothing is installed ahead of it, and it is installed once per chain.
void ps_install_origin_caching_filter() {
  ngx_http_next_origin_caching_header_filter = ngx_http_top_header_filter;
  ngx_http_top_header_filter = ps_origin_caching_header_filter;
}

}  // namespace in_place

using in_place::ps_in_place_filter_init;
using in_place::ps_install_origin_caching_filter;

ngx_int_t send_out_headers_and_body(ngx_http_request_t* r,
                                    const ResponseHeaders& response_headers,
                                    const GoogleString& output) {
  ngx_int_t rc =
      copy_response_headers_to_ngx(r, response_headers, kDontPreserveHeaders);

  if (rc != NGX_OK) {
    return NGX_ERROR;
  }

  rc = ngx_http_send_header(r);

  if (rc == NGX_ERROR || rc > NGX_OK || r->header_only) {
    return rc;
  }

  // Send the body.
  ngx_chain_t* out;
  rc = string_piece_to_buffer_chain(r->pool, output, &out,
                                    true /* send_last_buf */, false);
  if (rc == NGX_ERROR) {
    return NGX_ERROR;
  }
  CHECK(rc == NGX_OK);

  return ngx_http_output_filter(r, out);
}

// Handle responses where we have the content we need in memory and can just
// send it right out.
ngx_int_t ps_simple_handler(ngx_http_request_t* r,
                            NgxServerContext* server_context,
                            RequestRouting::Response response_category) {
  NgxRewriteDriverFactory* factory =
      static_cast<NgxRewriteDriverFactory*>(server_context->factory());
  NgxMessageHandler* message_handler = factory->ngx_message_handler();
  StringPiece request_uri_path = str_to_string_piece(r->uri);

  GoogleString url_string = ps_determine_url(r);
  GoogleUrl url(url_string);
  QueryParams query_params;
  if (url.IsWebValid()) {
    query_params.ParseFromUrl(url);
  }

  GoogleString output;
  StringWriter writer(&output);
  HttpStatus::Code status = HttpStatus::kOK;
  ContentType content_type = kContentTypeHtml;
  StringPiece cache_control = HttpAttributes::kNoCache;
  // Backing store for cache_control when a case below points it at a
  // fetch's response headers, which do not outlive the switch block.
  GoogleString fetch_cache_control;
  // Backing store for the Allow header, same lifetime rule: the messages
  // handler names the allowed methods on its method-not-allowed answer.
  GoogleString fetch_allow;
  const char* error_message = nullptr;

  switch (response_category) {
    case RequestRouting::kStaticContent: {
      StringPiece file_contents;
      // Answered only when the server's path and the module's own reading of
      // the request path name the same file under the static asset prefix;
      // anything else is left to the server.
      const StringPiece asset_name = NgxStaticAssetName(
          request_uri_path,
          url.IsWebValid() ? url.PathSansQuery() : StringPiece(),
          factory->static_asset_prefix());
      if (asset_name.empty() ||
          !server_context->static_asset_manager()->GetAsset(
              asset_name, &file_contents, &content_type, &cache_control)) {
        return NGX_DECLINED;
      }
      file_contents.CopyToString(&output);
      break;
    }
    case RequestRouting::kMessages: {
      const std::unique_ptr<RewriteOptions> remote_options(
          ps_determine_remote_options(ps_get_srv_config(r)));
      if (!ps_enabled_for_location(r, remote_options.get())) {
        return NGX_DECLINED;
      }
      // Defense-in-depth: warn once per process if a non-loopback client
      // reaches the message-history endpoint. The web-server-layer ACL is
      // expected to gate this; we only signal that it wasn't effective.
      ps_warn_admin_exposure(r, server_context, response_category);
      // Same JSON as the other ports: run the shared handler into a string
      // fetch and hand its body to nginx's writer.
      GoogleString json;
      RequestContextPtr request_context(server_context->NewRequestContext(r));
      request_context->set_options(
          server_context->config()->ComputeHttpOptions());
      StringAsyncFetch fetch(request_context, &json);
      fetch.request_headers()->set_method(RequestHeaders::MethodFromString(
          str_to_string_piece(r->method_name)));
      QueryParams message_query_params;
      message_query_params.ParseFromUntrustedString(
          str_to_string_piece(r->args));
      server_context->MessageHistoryHandler(*server_context->config(),
                                            AdminSite::kOther,
                                            message_query_params, &fetch);
      // ps_simple_handler's shared post-switch code pins status, content_type
      // and cache_control to defaults; take what the shared handler set
      // instead, so its method-not-allowed (405 with Allow) and busy (429)
      // answers keep their status instead of a fixed 200.  Only the numeric
      // status is used: nginx writes its own status line.
      const int fetch_status = fetch.response_headers()->status_code();
      if (fetch_status != 0) {
        status = static_cast<HttpStatus::Code>(fetch_status);
      }
      const ContentType* fetch_content_type =
          fetch.response_headers()->DetermineContentType();
      if (fetch_content_type != nullptr) {
        content_type = *fetch_content_type;
      }
      fetch_cache_control =
          fetch.response_headers()->LookupJoined(HttpAttributes::kCacheControl);
      if (!fetch_cache_control.empty()) {
        cache_control = fetch_cache_control;
      }
      fetch_allow =
          fetch.response_headers()->LookupJoined(HttpAttributes::kAllow);
      writer.Write(json, message_handler);
      break;
    }
    default:
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "ps_simple_handler: unknown RequestRouting.");
      return NGX_ERROR;
  }

  if (error_message != nullptr) {
    status = HttpStatus::kNotFound;
    content_type = kContentTypeHtml;
    output = error_message;
  }

  ResponseHeaders response_headers;
  response_headers.SetStatusAndReason(status);
  response_headers.set_major_version(1);
  response_headers.set_minor_version(1);

  response_headers.Add(HttpAttributes::kContentType, content_type.mime_type());
  // http://msdn.microsoft.com/en-us/library/ie/gg622941(v=vs.85).aspx
  // Script and styleSheet elements will reject responses with
  // incorrect MIME types if the server sends the response header
  // "X-Content-Type-Options: nosniff". This is a security feature
  // that helps prevent attacks based on MIME-type confusion.
  response_headers.Add("X-Content-Type-Options", "nosniff");

  int64 now_ms = factory->timer()->NowMs();
  response_headers.SetDate(now_ms);
  response_headers.SetLastModified(now_ms);
  response_headers.Add(HttpAttributes::kCacheControl, cache_control);
  if (!fetch_allow.empty()) {
    response_headers.Add(HttpAttributes::kAllow, fetch_allow);
  }

  char* cache_control_s = string_piece_to_pool_string(r->pool, cache_control);
  if (cache_control_s != nullptr) {
    if (FindIgnoreCase(cache_control, "private") == StringPiece::npos) {
      response_headers.Add(HttpAttributes::kEtag, "W/\"0\"");
    }
  }

  // Both cases answer this request themselves (the decline points are
  // past), so the request body must be discarded before the send; see
  // ps_discard_request_body.  (No method check on these paths, so a body
  // may be present.)
  ps_discard_request_body(r);
  return send_out_headers_and_body(r, response_headers, output);
}

void ps_beacon_handler_helper(ngx_http_request_t* r, StringPiece beacon_data) {
  // nginx reads the %uz conversion as size_t and the %*s width as size_t;
  // only a plain %d would read an int here.
  ngx_log_debug(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                "ps_beacon_handler_helper: beacon[%uz] %*s", beacon_data.size(),
                beacon_data.size(), beacon_data.data());

  StringPiece user_agent;
  if (r->headers_in.user_agent != nullptr) {
    user_agent = str_to_string_piece(r->headers_in.user_agent->value);
  }

  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  CHECK(cfg_s != nullptr);

  RequestContextPtr request_context(
      cfg_s->server_context->NewRequestContext(r));
  // TODO(sligocki): Do we want custom options here? It probably doesn't matter
  // for beacons.
  request_context->set_options(
      cfg_s->server_context->global_options()->ComputeHttpOptions());

  cfg_s->server_context->HandleBeacon(beacon_data, user_agent, request_context);

  ps_set_cache_control(r, const_cast<char*>("max-age=0, no-cache"));

  // TODO(jefftk): figure out how to insert Content-Length:0 as a response
  // header so wget doesn't hang.
}

// Load the request body into out.  ngx_http_read_client_request_body must
// already have been called.  Return false on failure, true on success.
bool ps_request_body_to_string_piece(ngx_http_request_t* r, StringPiece* out) {
  if (r->request_body == nullptr || r->request_body->bufs == nullptr) {
    ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                  "ps_request_body_to_string_piece: "
                  "empty request body.");
    return false;
  }

  if (r->request_body->temp_file) {
    ngx_file_t* file = &r->request_body->temp_file->file;
    GoogleString tmp;
    NgxRequestBodyStatus status = NgxReadRequestBody(
        [file](char* buf, size_t size, int64 offset) -> int64 {
          return ngx_read_file(file, reinterpret_cast<u_char*>(buf), size,
                               static_cast<off_t>(offset));
        },
        kNgxMaxRequestBodyBytes, &tmp);
    if (status == kNgxRequestBodyTooLarge) {
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "ps_request_body_to_string_piece: "
                    "post body too large.");
      return false;
    } else if (status != kNgxRequestBodyOk) {
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "ps_request_body_to_string_piece: "
                    "error reading post body.");
      return false;
    }

    // We have read the complete post body, copy it to a buffer
    // from the request's pool.
    if (!NgxCopyRequestBody(
            tmp, [r](size_t n) -> void* { return ngx_palloc(r->pool, n); },
            out)) {
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "ps_request_body_to_string_piece: "
                    "failed to allocate memory");
      return false;
    }
    return true;
  } else if (r->request_body->bufs->next == nullptr) {
    // There's just one buffer, so we can simply return a StringPiece pointing
    // to this buffer.
    ngx_buf_t* buffer = r->request_body->bufs->buf;
    CHECK(!buffer->in_file);
    int len = buffer->last - buffer->pos;
    ngx_log_debug(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                  "ngx_pagespeed beacon: single buffer of %d", len);
    *out = StringPiece(reinterpret_cast<char*>(buffer->pos), len);
    return true;
  } else {
    // There are multiple buffers, so we need to allocate memory for a string to
    // hold the whole result.  This should only happen when the POST is sent
    // with "Transfer-Encoding: Chunked".

    // First determine how much data there is.
    int len = 0;
    int buffers = 0;

    ngx_chain_t* chain_link;
    for (chain_link = r->request_body->bufs; chain_link != nullptr;
         chain_link = chain_link->next) {
      len += chain_link->buf->last - chain_link->buf->pos;
      buffers++;
    }

    ngx_log_debug(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                  "ngx_pagespeed beacon: %d buffers totalling %d", buffers,
                  len);

    // Allocate a string to store the combined result.
    u_char* s = static_cast<u_char*>(ngx_palloc(r->pool, len));
    if (s == nullptr) {
      ngx_log_error(NGX_LOG_WARN, r->connection->log, 0,
                    "ps_request_body_to_string_piece: "
                    "failed to allocate memory");
      return false;
    }

    // Copy the data into the combined string.
    u_char* current_position = s;
    int i;
    for (chain_link = r->request_body->bufs, i = 0; chain_link != nullptr;
         chain_link = chain_link->next, i++) {
      ngx_buf_t* buffer = chain_link->buf;
      CHECK(!buffer->in_file);
      current_position =
          ngx_copy(current_position, buffer->pos, buffer->last - buffer->pos);
    }
    CHECK_EQ(current_position, s + len);
    *out = StringPiece(reinterpret_cast<char*>(s), len);
    return true;
  }
}

// Parses out query params from the request.
void ps_query_params_handler(ngx_http_request_t* r, StringPiece* data) {
  StringPiece unparsed_uri = str_to_string_piece(r->unparsed_uri);
  stringpiece_ssize_type question_mark_index = unparsed_uri.find("?");
  if (question_mark_index == StringPiece::npos) {
    *data = "";
  } else {
    *data =
        unparsed_uri.substr(question_mark_index + 1,
                            unparsed_uri.size() - (question_mark_index + 1));
  }
}

// Called after nginx reads the POST body for an admin request.
// Delegates to ps_resource_handler which will find the body in
// r->request_body and pass it to SystemServerContext::AdminPage.
void ps_admin_body_handler(ngx_http_request_t* r) {
  RequestRouting::Response response_category = ps_route_request(r);
  ngx_int_t rc = ps_resource_handler(r, false, response_category);
  // A request-body post handler must finish the request itself, whatever
  // the result. Handing it back to the phase engine with NGX_DECLINED would
  // land in this module's phase again, now with the body already read, so a
  // declined admin POST is answered with the 404 the admin location gives a
  // path it does not handle. The finalize call also runs for NGX_DONE:
  // reading the body took a reference on the request that only this call
  // gives back. An answered admin page returns NGX_DONE while its response
  // is still being written, and holds a reference of its own until then.
  // Without the call the request, and the connection it is on, would never
  // be freed.
  if (rc == NGX_DECLINED) {
    rc = NGX_HTTP_NOT_FOUND;
  }
  ngx_http_finalize_request(r, rc);
}

// Called after nginx reads the request body from the client.  For another
// example processing request buffers, see ngx_http_form_input_module.c
void ps_beacon_body_handler(ngx_http_request_t* r) {
  // Even if the beacon is a POST, the originating url should be in the query
  // params, not the POST body.
  StringPiece query_param_beacon_data;
  ps_query_params_handler(r, &query_param_beacon_data);

  StringPiece request_body;
  bool ok = ps_request_body_to_string_piece(r, &request_body);
  GoogleString beacon_data = StrCat(query_param_beacon_data, "&", request_body);
  if (ok) {
    ps_beacon_handler_helper(r, beacon_data.c_str());
    ngx_http_finalize_request(r, NGX_HTTP_NO_CONTENT);
  } else {
    ngx_http_finalize_request(r, NGX_HTTP_INTERNAL_SERVER_ERROR);
  }
}

// We need to get the beacon data to ps_beacon_body_handler so it can pass it
// along to SystemServerContext::HandleBeacon, but it might have been POSTed.
// If it's posted we need to make an async call to get the data, otherwise just
// read it out of the query params.
ngx_int_t ps_beacon_handler(ngx_http_request_t* r) {
  if (r->method == NGX_HTTP_POST) {
    // Use post body. Handler functions are called before the request body has
    // been read from the client, so we need to ask nginx to read it from the
    // client and then call us back.  Control flow continues in
    // ps_beacon_body_handler unless there's an error reading the request body.
    //
    // See: http://forum.nginx.org/read.php?2,31312,31312
    ngx_int_t rc = ngx_http_read_client_request_body(r, ps_beacon_body_handler);
    if (rc >= NGX_HTTP_SPECIAL_RESPONSE) {
      return rc;
    }
    return NGX_DONE;
  } else {
    // Use query params.
    StringPiece query_param_beacon_data;
    ps_query_params_handler(r, &query_param_beacon_data);
    ps_beacon_handler_helper(r, query_param_beacon_data);
    return NGX_HTTP_NO_CONTENT;
  }
}

// Some things pagespeed filters on the way past (html) and other things it
// actually handles, like requests for resources
// (example.css.pagespeed.ce.LyfcM6Wulf.css) and static content
// (/ngx_pagespeed_static/js_defer.q1EBmcgYOC.js).  This is called once we know
// we need to handle a resource, and it figures out which particular handler can
// supply it to the user.
ngx_int_t ps_content_handler(ngx_http_request_t* r) {
  ps_srv_conf_t* cfg_s = ps_get_srv_config(r);
  if (ps_disabled(cfg_s)) {
    // Pagespeed is not on for this server block.
    return NGX_DECLINED;
  }

  // A server context that was never child-initialized (the new cycle of a
  // reload in single-process mode, which ps_init_module refuses) cannot
  // serve any pagespeed route: its statistics, timers and caches were never
  // set up.  Decline everything, beacons and admin paths included, before
  // touching that state.
  if (!cfg_s->server_context->initialized()) {
    return NGX_DECLINED;
  }

  // Poll for cache flush on every request (polls are rate-limited).
  cfg_s->server_context->FlushCacheIfNecessary();
  cfg_s->server_context->MaybeTickDaemonHtmlEngine(g_daemon_html_admin_runner);

  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "http pagespeed handler \"%V\"", &r->uri);

  RequestRouting::Response response_category = ps_route_request(r);
  switch (response_category) {
    case RequestRouting::kError:
      return NGX_ERROR;
    case RequestRouting::kPagespeedDisabled:
    case RequestRouting::kInvalidUrl:
    case RequestRouting::kPagespeedSubrequest:
    case RequestRouting::kErrorResponse:
      return NGX_DECLINED;
    case RequestRouting::kBeacon:
      return ps_beacon_handler(r);
    case RequestRouting::kWebBotAuthCounter: {
      // Opt-in counter (experimental). Build the coarse/exact doc
      // (or hide it) in the webbotauth handler, then emit it. Hiding (mode
      // private + no valid token) declines -> normal 404. HEAD is honored by
      // send_out_headers_and_body (r->header_only sends headers, no body).
      ResponseHeaders response_headers;
      GoogleString body;
      if (!ps_webbotauth_counter_build_response(r, &response_headers, &body)) {
        return NGX_DECLINED;
      }
      // The counter answers this request itself here, so the request body
      // must be discarded before the send; see ps_discard_request_body.
      ps_discard_request_body(r);
      return send_out_headers_and_body(r, response_headers, body);
    }
    case RequestRouting::kStaticContent:
    case RequestRouting::kMessages:
      return ps_simple_handler(r, cfg_s->server_context, response_category);
    case RequestRouting::kStatistics:
    case RequestRouting::kGlobalStatistics:
    case RequestRouting::kConsole:
    case RequestRouting::kAdmin:
    case RequestRouting::kGlobalAdmin:
      if (r->method == NGX_HTTP_POST) {
        // POST requests need the body read before we can handle them.
        // Control flow continues in ps_admin_body_handler.
        //
        // Arm the body read at most once per request: a second arm of ours
        // would make nginx invoke the post handler synchronously from inside
        // this phase. Only a read this module itself armed carries our post
        // handler, so a body another module already read reaches the arm,
        // which hands it straight to the post handler.
        if (r->request_body != nullptr &&
            r->request_body->post_handler == ps_admin_body_handler) {
          return NGX_DECLINED;
        }
        ngx_int_t rc =
            ngx_http_read_client_request_body(r, ps_admin_body_handler);
        if (rc >= NGX_HTTP_SPECIAL_RESPONSE) {
          return rc;
        }
        return NGX_DONE;
      }
      return ps_resource_handler(r, false /* html rewrite */,
                                 response_category);
    case RequestRouting::kCachePurge:
    case RequestRouting::kResource:
      return ps_resource_handler(r, false /* html rewrite */,
                                 response_category);
  }

  CHECK(0);
  return NGX_ERROR;
}

ngx_int_t ps_phase_handler(ngx_http_request_t* r,
                           ngx_http_phase_handler_t* ph) {
  ngx_log_debug1(NGX_LOG_DEBUG_HTTP, r->connection->log, 0,
                 "pagespeed phase: %ui", r->phase_handler);

  r->write_event_handler = ngx_http_request_empty_handler;

  // The HTML cache's agent class, once per client request, here in the
  // module's PRECONTENT (PREACCESS before nginx 1.13.4) slot, and the HTML
  // cache latency histograms' start on the slot it makes.
  if (r == r->main) {
    ps_daemon_html_agent_class(r);
    ps_daemon_html_stamp_latency_start(r);
    // The client slot on a first pass, a later pass's verdict otherwise
    // (ps_daemon_html_note_pass), before try_files.
    ps_daemon_html_note_pass(r);
  }

  ngx_int_t rc = ps_content_handler(r);
  // Warning: ps_content_handler must return NGX_DECLINED directly when it
  // is not going to handle the request; it never decides that later.  The
  // one exception is the HTML cache's serve point, which returns NGX_DONE
  // while the request is parked for its reads and, once they are done,
  // runs the phases again from this handler (ps_daemon_html_serve_wake),
  // where it either answers or returns NGX_DECLINED.
  if (rc == NGX_DECLINED) {
    r->write_event_handler = ngx_http_core_run_phases;
    r->phase_handler++;
    return NGX_AGAIN;
  }

  ngx_http_finalize_request(r, rc);
  return NGX_OK;
}

namespace fix_headers {
ngx_http_output_header_filter_pt ngx_http_next_header_filter;

// Clear a few headers from html responses.

ngx_int_t ps_html_rewrite_fix_headers_filter(ngx_http_request_t* r) {
  // WHERE THIS RUNS, AND WHY THAT IS AFTER `expires`.  nginx runs header
  // filters in reverse module-list order.  The dynamic module built with
  // Bazel is placed by ngx_module_order (ngx_pagespeed_module.cc): ngx_pagespeed
  // goes immediately before the first of the postpone, ssi, charset, xslt,
  // image, sub, addition, gunzip, userid and headers filter modules, so it is
  // listed before ngx_http_headers_filter_module and runs after it.  A module
  // built from pagespeed/nginx/config takes its place from that file, and only
  // gets the same order when the file places ngx_pagespeed the same way.  A
  // daemon serve enters at the top of the chain (ngx_http_send_header), so on
  // its way down it passes ngx_http_headers_filter (`expires`, `add_header`)
  // first and this filter after.  Nothing below this module's filters sets
  // `Cache-Control`: below them are the compressors, the range header filter
  // and the header writer.
  if (r == r->main && (ps_restore_daemon_fallback_cache_control(r) != NGX_OK ||
                       ps_state_added_headers_once(r) != NGX_OK)) {
    return NGX_ERROR;
  }
  // Every response passes here, after the html header filter's option scan
  // and before in-place recording, so a response is neither sent nor stored
  // with the token.
  if (r == r->main) {
    ps_remove_option_override_token(r);
  }
  ps_request_ctx_t* ctx = ps_get_request_context(r);
  // A Markdown answer of the HTML cache: its exact header set, after
  // `expires` and `add_header` (always or not), on the 200, the HEAD and
  // the 304, and no trailer fields (`add_trailer`).  The etag filter
  // enforces it again after the compressors.
  if (ps_daemon_html_markdown(r, ctx)) {
#if defined(nginx_version) && nginx_version >= 1013002
    r->expect_trailers = 0;
#endif
    bool conflict = false;
    if (ps_daemon_html_enforce_markdown(r, ctx->daemon_html, &conflict) !=
        NGX_OK) {
      return NGX_ERROR;
    }
    return ngx_http_next_header_filter(r);
  }
  if (r != r->main || ctx == nullptr || !ctx->html_rewrite ||
      ctx->preserve_caching_headers == kPreserveAllCachingHeaders) {
    return ngx_http_next_header_filter(r);
  }
  if (ctx->preserve_caching_headers == kDontPreserveHeaders) {
    // Don't cache html.  See mod_instaweb:instaweb_fix_headers_filter.
    // Never more storable than the operator or the origin said: their
    // private and no-store stay on the one line written here.
    NgxCachingHeaders caching_headers(r);
    ps_set_cache_control(
        r, string_piece_to_pool_string(
               r->pool, NgxKeepCacheControlLimits(
                            caching_headers.GenerateDisabledCacheControl(),
                            ctx->html_cache_control_limits)));
  }

  // Pagespeed html doesn't need etags: it should never be cached.
  ngx_http_clear_etag(r);

  // An html page may change without the underlying file changing, because of
  // how resources are included.  Pagespeed adds cache control headers for
  // resources instead of using the last modified header.
  ngx_http_clear_last_modified(r);

  // Clear expires
  if (r->headers_out.expires) {
    r->headers_out.expires->hash = 0;
    r->headers_out.expires = nullptr;
  }

  return ngx_http_next_header_filter(r);
}

void ps_html_rewrite_fix_headers_filter_init() {
  ngx_http_next_header_filter = ngx_http_top_header_filter;
  ngx_http_top_header_filter = ps_html_rewrite_fix_headers_filter;
}

}  // namespace fix_headers

using fix_headers::ps_html_rewrite_fix_headers_filter_init;

// ---------------------------------------------------------------------------
// Runtime nginx-ABI guard.
//
// nginx's dynamic-module load check (NGX_MODULE_SIGNATURE + module->version)
// makes the module and the running nginx agree on TYPE SIZES and build options,
// but NOT on the field layout of core request structs. A distro can insert a
// field into e.g. ngx_http_headers_in_t in a security update WITHOUT changing
// the upstream version or the compat signature -- Ubuntu's CVE-2026-49975 did
// exactly this (+ngx_uint_t count), shifting every ngx_http_request_t field
// after headers_in -- including r->phase_handler -- by 8 bytes. A module built
// against the pre-patch layout then reads r->phase_handler at the wrong offset,
// mis-installs its content checker, and the worker SPINS forever (silent hang).
// `nginx -t` still passes, so nothing catches it at load time.
//
// This module is built against the distro's own patched nginx source, so
// offsets match at ship time; this guard is the backstop for AFTER ship,
// when a customer upgrades nginx past the revision we built against.
//
// We cannot reject at load time: nginx exposes neither its struct layout nor
// its distro revision at runtime, and we cannot change the running nginx's load
// check. We CAN detect it at the first request, cheaply and safely. When nginx
// invokes ps_preaccess_handler via ngx_http_core_generic_phase, r->phase_handler
// MUST index this very handler's slot (ph[r->phase_handler].handler ==
// ps_preaccess_handler). cmcf->phase_engine lives in the core MAIN conf and
// r->ctx sits before headers_in, so both read correctly even under the shift --
// only r->phase_handler (a request field after headers_in) is wrong. If the
// index no longer points back at us, the layout has drifted: we degrade the
// whole module to pass-through (return NGX_DECLINED, letting nginx's generic
// phase advance its OWN phase_handler) and log once. No hang; one clear,
// actionable log line instead of a wedged worker.
ngx_int_t ps_preaccess_handler(
    ngx_http_request_t* r);  // fwd decl for the guard

bool g_ps_abi_mismatch = false;

// Bounded: walk to the NULL-checker terminator so a wild (shifted) index can
// never read out of bounds. Real phase engines have ~a dozen entries.
bool ps_phase_index_is_ours(ngx_http_phase_handler_t* ph, ngx_uint_t i) {
  if (ph == nullptr) {
    return false;
  }
  ngx_uint_t n = 0;
  while (ph[n].checker != nullptr) {
    if (++n > 4096) {  // sanity cap; never reached by a real phase engine
      return false;
    }
  }
  return i < n && ph[i].handler == ps_preaccess_handler;
}

void ps_report_abi_mismatch(ngx_http_request_t* r) {
  if (g_ps_abi_mismatch) {
    return;  // already reported + degraded this worker
  }
  g_ps_abi_mismatch = true;
  ngx_log_error(
      NGX_LOG_ALERT, r->connection->log, 0,
      "ngx_pagespeed: nginx ABI mismatch detected -- r->phase_handler "
      "does not index this module's handler, so the running nginx's "
      "core request-struct layout differs from this module's build "
      "target (nginx %s; the running nginx's exact build is not "
      "introspectable at runtime). This typically means a distro "
      "security update changed nginx's struct layout without a version "
      "bump (see CVE-2026-49975). PageSpeed optimization is "
      "now DISABLED (pass-through) on this worker to prevent a worker "
      "hang. Reinstall nginx-module-pagespeed built for your current "
      "nginx, or contact We-Amp.",
      NGINX_VERSION);
}

// A fetch the module issues to its own server must not pass an access rule
// by address: it arrives from this server's own address (or over loopback)
// whoever the original client was, so `allow 127.0.0.1` and the like would
// admit it.  POST_READ runs before every access rule, so a recognized
// self-fetch is relabeled here to a reserved non-local address for the whole
// request, internal redirects included; the request pool's cleanup puts the
// real address back.  Recognition takes both the module's User-Agent marker
// and a client address that is this server, as realip settled it (the
// handler runs last in POST_READ): a visitor forwarded by a proxy on this
// host keeps its own address.  See ngx_self_fetch_label.h.
struct ps_self_fetch_relabel_t {
  NgxSelfFetchLabel label;
  NgxSelfFetchSaved<ngx_connection_t> saved;
};

void ps_self_fetch_restore(void* data) {
  NgxRestoreSelfFetch(static_cast<ps_self_fetch_relabel_t*>(data)->saved);
}

// The connection's own peer, which realip does not change, is this server and
// the client address realip settled on is another address of this host.
bool ps_self_fetch_settled_on_this_host(ngx_connection_t* c,
                                        const struct sockaddr* local) {
  if (c->fd == static_cast<ngx_socket_t>(-1)) {
    return false;
  }
  struct sockaddr_storage tcp_peer;
  socklen_t len = sizeof(tcp_peer);
  if (getpeername(c->fd, reinterpret_cast<struct sockaddr*>(&tcp_peer), &len) !=
      0) {
    return false;
  }
  return NgxSelfFetchSettledOnThisHost(
      reinterpret_cast<const struct sockaddr*>(&tcp_peer), local, c->sockaddr);
}

ngx_int_t ps_self_fetch_post_read_handler(ngx_http_request_t* r) {
  if (g_ps_abi_mismatch || r != r->main || !is_pagespeed_subrequest(r)) {
    return NGX_DECLINED;
  }
  ngx_connection_t* c = r->connection;
  // Resolves the address a wildcard listener accepted the connection on.
  const struct sockaddr* local =
      ngx_connection_local_sockaddr(c, nullptr, 0) == NGX_OK ? c->local_sockaddr
                                                             : nullptr;
  if (!NgxSelfFetchPeerIsThisServer(c->sockaddr, local) &&
      !ps_self_fetch_settled_on_this_host(c, local)) {
    return NGX_DECLINED;
  }
  ngx_pool_cleanup_t* cln =
      ngx_pool_cleanup_add(r->pool, sizeof(ps_self_fetch_relabel_t));
  if (cln == nullptr) {
    return NGX_HTTP_INTERNAL_SERVER_ERROR;
  }
  auto* relabel = static_cast<ps_self_fetch_relabel_t*>(cln->data);
  NgxRelabelSelfFetch(c, &relabel->label, &relabel->saved);
  cln->handler = ps_self_fetch_restore;
  return NGX_DECLINED;
}

// The module entity tag rule (pagespeed/system/module_entity_tags.h), before
// any handler evaluates or forwards a conditional: when If-None-Match carries
// a tag this module minted, every If-None-Match and If-Modified-Since line
// leaves r->headers_in.headers and the cached pointers are cleared.  Removal
// from the list is what counts: the proxy and the other upstream modules
// send every element of it.  The handler runs in POST_READ and again in
// REWRITE, because a request nginx fails before the phase engine (400 for a
// missing Host, 494 to 497) and sends through error_page to a location or a
// named location starts after POST_READ.  The client's fields as they
// arrived are kept with the request pool, only when either is present; an
// internal redirect keeps the pool (it clears the module contexts) and a
// subrequest shares it.  ps_client_conditional_stash() finds them; null
// means no conditional was recorded, never "read headers_in instead".
void ps_client_conditional_stash_cleanup(void* data) {
  static_cast<ClientConditionalStash*>(data)->~ClientConditionalStash();
}

constexpr char kPsIfNoneMatch[] = "If-None-Match";
constexpr char kPsIfModifiedSince[] = "If-Modified-Since";

bool ps_header_is(const ngx_table_elt_t& h, const char* name, size_t len) {
  return h.key.len == len &&
         ngx_strncasecmp(h.key.data,
                         reinterpret_cast<u_char*>(const_cast<char*>(name)),
                         len) == 0;
}

bool ps_header_is_conditional_to_strip(const ngx_table_elt_t& h) {
  return ps_header_is(h, kPsIfNoneMatch, STATIC_STRLEN(kPsIfNoneMatch)) ||
         ps_header_is(h, kPsIfModifiedSince, STATIC_STRLEN(kPsIfModifiedSince));
}

// The client's conditionals as they arrived, for this request's facts.
const ClientConditionalStash* ps_client_conditional_stash(
    ngx_http_request_t* r) {
  for (ngx_pool_cleanup_t* c = r->pool->cleanup; c != nullptr; c = c->next) {
    if (c->handler == ps_client_conditional_stash_cleanup) {
      return static_cast<const ClientConditionalStash*>(c->data);
    }
  }
  return nullptr;
}

ngx_int_t ps_strip_module_entity_tags_post_read_handler(ngx_http_request_t* r) {
  if (g_ps_abi_mismatch || ps_client_conditional_stash(r) != nullptr) {
    return NGX_DECLINED;
  }
  StringPieceVector if_none_match, if_modified_since;
  NgxListIterator it(&r->headers_in.headers.part);
  for (ngx_table_elt_t* h = it.Next(); h != nullptr; h = it.Next()) {
    if (ps_header_is(*h, kPsIfNoneMatch, STATIC_STRLEN(kPsIfNoneMatch))) {
      if_none_match.push_back(str_to_string_piece(h->value));
    } else if (ps_header_is(*h, kPsIfModifiedSince,
                            STATIC_STRLEN(kPsIfModifiedSince))) {
      if_modified_since.push_back(str_to_string_piece(h->value));
    }
  }
  if (if_none_match.empty() && if_modified_since.empty()) {
    return NGX_DECLINED;  // nothing to keep
  }
  ngx_pool_cleanup_t* cln =
      ngx_pool_cleanup_add(r->pool, sizeof(ClientConditionalStash));
  if (cln == nullptr) {
    return NGX_HTTP_INTERNAL_SERVER_ERROR;
  }
  auto* stash = new (cln->data) ClientConditionalStash();
  cln->handler = ps_client_conditional_stash_cleanup;
  if (!StashClientConditionals(if_none_match, if_modified_since, stash)) {
    return NGX_DECLINED;
  }
  ngx_pool_t* pool = r->pool;
  if (!NgxListRemoveIf<ngx_table_elt_t, ngx_list_part_t>(
          &r->headers_in.headers, ps_header_is_conditional_to_strip,
          [pool](size_t bytes) { return ngx_palloc(pool, bytes); },
          20 /* as nginx sizes the list */)) {
    // Never forward what could not be removed.
    return NGX_HTTP_INTERNAL_SERVER_ERROR;
  }
  r->headers_in.if_none_match = nullptr;
  r->headers_in.if_modified_since = nullptr;
  return NGX_DECLINED;
}

// preaccess_handler should be at generic phase before try_files
ngx_int_t ps_preaccess_handler(ngx_http_request_t* r) {
  ngx_http_core_main_conf_t* cmcf;
  ngx_http_phase_handler_t* ph;
  ngx_uint_t i;

  cmcf = static_cast<ngx_http_core_main_conf_t*>(
      ngx_http_get_module_main_conf(r, ngx_http_core_module));

  ph = cmcf->phase_engine.handlers;

  i = r->phase_handler;

  // Runtime nginx-ABI guard -- BEFORE touching the phase engine.
  // If the running nginx's request-struct layout has drifted from our build
  // target, i (= r->phase_handler, read at this module's offset) no longer
  // points at our own slot; proceeding would corrupt the phase engine and hang
  // the worker. Degrade to pass-through instead. nginx's generic-phase checker
  // (which called us) then advances its OWN r->phase_handler correctly.
  //
  // Note: on a healthy worker this runs only on the FIRST request -- once we
  // install ps_phase_handler below (ph[i].checker), nginx invokes that checker
  // directly on later requests and this handler is not re-entered. The layout
  // is fixed for the worker's lifetime, and g_ps_abi_mismatch latches the
  // degraded state for every subsequent request, so checking once is sufficient.
  if (g_ps_abi_mismatch || !ps_phase_index_is_ours(ph, i)) {
    ps_report_abi_mismatch(r);
    return NGX_DECLINED;
  }

// move handlers before try_files && content phase
// As of nginx 1.13.4 we will be right before the try_files module
#if (nginx_version < NGINX_1_13_4)
  while (ph[i + 1].checker != ngx_http_core_try_files_phase &&
         ph[i + 1].checker != ngx_http_core_content_phase) {
    ph[i] = ph[i + 1];
    ph[i].next--;
    i++;
  }
#endif

  // insert ps phase handler
  ph[i].checker = ps_phase_handler;
  ph[i].handler = nullptr;
  ph[i].next = i + 1;

  // next preaccess handler
  r->phase_handler--;
  return NGX_DECLINED;
}

ngx_int_t ps_etag_filter_init(ngx_conf_t* cf) {
  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_conf_get_module_main_conf(cf, ngx_pagespeed));
  if (cfg_m != nullptr && cfg_m->driver_factory != nullptr) {
    ngx_http_ef_next_header_filter = ngx_http_top_header_filter;
    ngx_http_top_header_filter = ps_etag_header_filter;
  }
  return NGX_OK;
}

// $pagespeed_html_cache: how the HTML cache answered the client request
// (fresh, grace or refresh), for a log_format; not found when it did not.
ngx_int_t ps_html_cache_variable(ngx_http_request_t* r,
                                 ngx_http_variable_value_t* v,
                                 uintptr_t /*data*/) {
  const PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
  if (slot == nullptr || slot->html_cache_answer == nullptr) {
    v->not_found = 1;
    return NGX_OK;
  }
  v->data =
      reinterpret_cast<u_char*>(const_cast<char*>(slot->html_cache_answer));
  v->len = strlen(slot->html_cache_answer);
  v->valid = 1;
  v->no_cacheable = 1;
  v->not_found = 0;
  return NGX_OK;
}

// $pagespeed_html_cache_rule: the DaemonHtmlCachePolicy rule that matched
// the client request's path ("<index>:<id>": its position and a short id),
// for a log_format; not found when none did.
ngx_int_t ps_html_cache_rule_variable(ngx_http_request_t* r,
                                      ngx_http_variable_value_t* v,
                                      uintptr_t /*data*/) {
  const PsDaemonHtmlClientSlot* slot = ps_daemon_html_client_slot(r);
  if (slot == nullptr || slot->html_cache_rule.empty()) {
    v->not_found = 1;
    return NGX_OK;
  }
  v->data = reinterpret_cast<u_char*>(
      const_cast<char*>(slot->html_cache_rule.data()));
  v->len = slot->html_cache_rule.size();
  v->valid = 1;
  v->no_cacheable = 1;
  v->not_found = 0;
  return NGX_OK;
}

// Called before configuration.
ngx_int_t ps_pre_init(ngx_conf_t* cf) {
  // Directories queued by an earlier configuration (one that failed before
  // ps_init_module ran) do not belong to this one.
  ps_pending_worker_dirs()->clear();

  // Setup an intervention setter for gzip configuration and check
  // gzip configuration command signatures.
  g_gzip_setter.Init(cf);

  // Register $x_verified_bot unconditionally so it always resolves (e.g. in
  // log_format / add_header) even before any pagespeed directive is parsed.
  // The get-handler is a no-op (not_found) unless WebBotAuth is enabled.
  ngx_str_t xvb_name = ngx_string("x_verified_bot");
  ngx_http_variable_t* xvb_var =
      ngx_http_add_variable(cf, &xvb_name, NGX_HTTP_VAR_CHANGEABLE);
  if (xvb_var == nullptr) {
    return NGX_ERROR;
  }
  xvb_var->get_handler = ps_x_verified_bot_variable;

  // $pagespeed_html_cache, registered the same way so a log_format naming
  // it always loads.
  ngx_str_t html_cache_name = ngx_string("pagespeed_html_cache");
  ngx_http_variable_t* html_cache_var =
      ngx_http_add_variable(cf, &html_cache_name, NGX_HTTP_VAR_NOCACHEABLE);
  if (html_cache_var == nullptr) {
    return NGX_ERROR;
  }
  html_cache_var->get_handler = ps_html_cache_variable;

  ngx_str_t html_cache_rule_name = ngx_string("pagespeed_html_cache_rule");
  ngx_http_variable_t* html_cache_rule_var = ngx_http_add_variable(
      cf, &html_cache_rule_name, NGX_HTTP_VAR_NOCACHEABLE);
  if (html_cache_rule_var == nullptr) {
    return NGX_ERROR;
  }
  html_cache_rule_var->get_handler = ps_html_cache_rule_variable;

  return NGX_OK;
}

ngx_int_t ps_init(ngx_conf_t* cf) {
  // Only put register pagespeed code to run if there was a "pagespeed"
  // configuration option set in the config file.  With "pagespeed off" we
  // consider every request and choose not to do anything, while with no
  // "pagespeed" directives we won't have any effect after nginx is done loading
  // its configuration.

  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_conf_get_module_main_conf(cf, ngx_pagespeed));

  // The driver factory is on the main config and is non-NULL iff there is a
  // pagespeed configuration option in the main config or a server block.  Note
  // that if any server block has pagespeed 'on' then our header filter, body
  // filter, and content handler will run in every server block.  This is ok,
  // because they will notice that the server context is NULL and do nothing.
  cfg_m->gzip_mode = g_gzip_setter.mode();
  if (cfg_m->driver_factory != nullptr) {
    // The filter init order is important.
    ps_module_gzip_types_filter_init();
    ps_in_place_filter_init();

    ps_html_rewrite_fix_headers_filter_init();
    ps_base_fetch::ps_base_fetch_filter_init();
    ps_html_rewrite_filter_init();

    ngx_http_core_main_conf_t* cmcf = static_cast<ngx_http_core_main_conf_t*>(
        ngx_http_conf_get_module_main_conf(cf, ngx_http_core_module));

    int phase = NGX_HTTP_PREACCESS_PHASE;

    // As of nginx 1.13.4, try_files has changed.
    // https://github.com/nginx/nginx/commit/129b06dc5dfab7b4513a4f274b3778cd9b8a6a22
#if (nginx_version >= NGINX_1_13_4)
    phase = NGX_HTTP_PRECONTENT_PHASE;
#endif

    ngx_http_handler_pt* h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[phase].handlers));

    if (h == nullptr) {
      return NGX_ERROR;
    }
    *h = ps_preaccess_handler;

    // The module's own fetches present as a non-local client to every access
    // rule; see ps_self_fetch_post_read_handler.  nginx runs a phase's
    // handlers from the last registered to the first, so the handler goes
    // first in the list: it runs behind every other POST_READ handler,
    // realip's included.
    ngx_array_t* post_read = &cmcf->phases[NGX_HTTP_POST_READ_PHASE].handlers;
    if (ngx_array_push(post_read) == nullptr) {
      return NGX_ERROR;
    }
    ngx_http_handler_pt* sf_h =
        static_cast<ngx_http_handler_pt*>(post_read->elts);
    ngx_memmove(sf_h + 1, sf_h, (post_read->nelts - 1) * sizeof(*sf_h));
    *sf_h = ps_self_fetch_post_read_handler;

    // Module-minted entity tags never reach a handler or an upstream; see
    // ps_strip_module_entity_tags_post_read_handler.
    ngx_http_handler_pt* strip_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[NGX_HTTP_POST_READ_PHASE].handlers));
    if (strip_h == nullptr) {
      return NGX_ERROR;
    }
    *strip_h = ps_strip_module_entity_tags_post_read_handler;

    // And again in REWRITE, which every request reaches, error_page
    // redirects to a named location included; the handler is idempotent.
    ngx_http_handler_pt* strip_rewrite_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[NGX_HTTP_REWRITE_PHASE].handlers));
    if (strip_rewrite_h == nullptr) {
      return NGX_ERROR;
    }
    *strip_rewrite_h = ps_strip_module_entity_tags_post_read_handler;

    // The HTML cache's client slot, before any rewrite; see
    // ps_daemon_html_post_read_handler.
    ngx_http_handler_pt* dh_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[NGX_HTTP_POST_READ_PHASE].handlers));
    if (dh_h == nullptr) {
      return NGX_ERROR;
    }
    *dh_h = ps_daemon_html_post_read_handler;

    // The mark of the pass the request line started; see
    // ps_on_request_line_pass.
    ngx_http_handler_pt* rl_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[NGX_HTTP_POST_READ_PHASE].handlers));
    if (rl_h == nullptr) {
      return NGX_ERROR;
    }
    *rl_h = ps_request_line_pass_post_read_handler;

    // Observe-only Web-Bot-Auth classifier, default-off. Runs in
    // the same phase; early-returns NGX_DECLINED unless WebBotAuth is enabled.
    ngx_http_handler_pt* wba_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[phase].handlers));
    if (wba_h == nullptr) {
      return NGX_ERROR;
    }
    *wba_h = ps_webbotauth_preaccess_handler;

    // RSL-CAP enforcement, default-off. Registered last, and nginx installs
    // same-phase handlers in REVERSE registration order, so this runs FIRST
    // in the phase (before the observe-only classifier above);
    // early-returns NGX_DECLINED unless RslCapEnforcement is enabled,
    // otherwise maps the validator verdict to an inline 401/402.
    ngx_http_handler_pt* rce_h = static_cast<ngx_http_handler_pt*>(
        ngx_array_push(&cmcf->phases[phase].handlers));
    if (rce_h == nullptr) {
      return NGX_ERROR;
    }
    *rce_h = ps_rsl_cap_preaccess_handler;

    // Index $x_verified_bot so the preaccess handler can store the verdict once
    // (computed-once); the variable get-handler then reads the stored value.
    ngx_str_t xvb_index_name = ngx_string("x_verified_bot");
    ps_webbotauth_set_var_index(
        ngx_http_get_variable_index(cf, &xvb_index_name));
  }

  return NGX_OK;
}

ngx_http_module_t ps_etag_filter_module = {
    nullptr,              // preconfiguration
    ps_etag_filter_init,  // postconfiguration
    nullptr,
    nullptr,  // initialize main configuration
    nullptr,
    nullptr,
    nullptr,
    nullptr};

ngx_http_module_t ps_module = {ps_pre_init,  // preconfiguration
                               ps_init,      // postconfiguration

                               ps_create_main_conf,
                               nullptr,  // initialize main configuration

                               ps_create_srv_conf,
                               ps_merge_srv_conf,

                               ps_create_loc_conf,
                               ps_merge_loc_conf};

// Gives the directories ps_init_dir could not yet give to the worker user
// (see ps_pending_worker_dirs), now that the configuration is complete.
ngx_int_t ps_give_pending_dirs_to_worker_user(ngx_cycle_t* cycle) {
  std::vector<GoogleString> dirs;
  dirs.swap(*ps_pending_worker_dirs());
  if (dirs.empty() || geteuid() != 0) {
    return NGX_OK;
  }
  ngx_core_conf_t* ccf = reinterpret_cast<ngx_core_conf_t*>(
      ngx_get_conf(cycle->conf_ctx, ngx_core_module));
  if (ccf == nullptr ||
      ccf->user == static_cast<ngx_uid_t>(NGX_CONF_UNSET_UINT)) {
    return NGX_OK;
  }
  for (const GoogleString& dir : dirs) {
    GoogleString why;
    switch (net_instaweb::SetOwnerThroughDescriptor(
        dir, ccf->user, ccf->group, net_instaweb::OwnerMatch::kUserOnly,
        &why)) {
      case net_instaweb::SetOwnerResult::kDone:
        break;
      case net_instaweb::SetOwnerResult::kSymbolicLink:
        ngx_log_error(NGX_LOG_WARN, cycle->log, 0,
                      "pagespeed: %s is a symbolic link: not changing its "
                      "owner; make its target writable by the worker user",
                      dir.c_str());
        break;
      case net_instaweb::SetOwnerResult::kFailed:
        ngx_log_error(NGX_LOG_EMERG, cycle->log, 0,
                      "pagespeed: %s unable to set permissions: %s",
                      dir.c_str(), why.c_str());
        return NGX_ERROR;
    }
  }
  return NGX_OK;
}

// The life of this master process: when it started, and how many
// configurations it loaded after the first. nginx keeps a dynamic module
// loaded across a reload, so these last as long as the process. The start
// stays 0, not known, if a reload added the module to a running nginx.
int64 g_server_start_ms = 0;
int64 g_server_reload_generation = 0;

void ps_note_configuration_load(ngx_cycle_t* cycle) {
  if (cycle->old_cycle == nullptr || cycle->old_cycle->conf_ctx == nullptr) {
    g_server_start_ms = PosixTimer().NowMs();
    g_server_reload_generation = 0;
  } else {
    ++g_server_reload_generation;
  }
}

// called after configuration is complete, but before nginx starts forking
ngx_int_t ps_init_module(ngx_cycle_t* cycle) {
  // Threads started here, such as those of an opened cache, live on in the
  // master process and inherit this mask.  At the first start nginx has not
  // blocked its signals yet.  A thread that takes one of them later runs
  // nginx's handler, but does not wake the main thread, which would then
  // ignore a reload until the next signal.
  ScopedSignalBlock no_signals;

  ps_note_configuration_load(cycle);

  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cycle, ngx_pagespeed));

  // See https://github.com/apache/incubator-pagespeed-ngx/issues/1220
  if (cfg_m == nullptr) {
    ps_pending_worker_dirs()->clear();
    return NGX_OK;
  }

  // Before anything else, a configuration test included: a test must not
  // leave a directory behind that the workers cannot use.
  if (ps_give_pending_dirs_to_worker_user(cycle) != NGX_OK) {
    return NGX_ERROR;
  }

  ps_install_origin_caching_filter();

  const bool initial_cycle =
      (cycle->old_cycle == nullptr || cycle->old_cycle->conf_ctx == nullptr);

  // nginx reconfigures a reload in the same process, but in single-process
  // mode (master_process off) it never re-runs the init_process hooks for
  // the new cycle: ngx_single_process_cycle only calls ngx_init_cycle.  The
  // server contexts built for this cycle would then never be
  // child-initialized, and the first HTML request would reach
  // ps_resource_handler with an unset ProxyFetchFactory.  Refuse to bring
  // the module up for such a cycle instead: requests are served unoptimized
  // (ps_resource_handler declines on the unset factory) until nginx is
  // restarted.
  if (!initial_cycle && ngx_process == NGX_PROCESS_SINGLE) {
    ngx_log_error(NGX_LOG_ERR, cycle->log, 0,
                  "ngx_pagespeed: reload with master_process off is not "
                  "supported; optimization will stay off until nginx is "
                  "restarted");
    return NGX_OK;
  }

  // Size the optimization pools from the core budget.  Every worker process
  // inherits this factory and builds its own pools, so worker_processes is
  // the divisor; it is final here, after the core module's defaults were
  // applied, and the NumRewriteThreads / NumExpensiveRewriteThreads read from
  // the http block are already known, so an explicit count still wins.
  ngx_core_conf_t* ccf = reinterpret_cast<ngx_core_conf_t*>(
      ngx_get_conf(cycle->conf_ctx, ngx_core_module));
  // worker_cpu_affinity pins each worker to its own CPUs after the fork, but
  // the budget is read here, in the master, from the master's mask: it would
  // size each pinned worker for the whole machine.  Such a configuration takes
  // the floor; NumRewriteThreads / NumExpensiveRewriteThreads still set the
  // counts.
  const bool workers_pinned = ccf->cpu_affinity_auto || ccf->cpu_affinity_n > 0;
  cfg_m->driver_factory->set_worker_process_count(
      ForkedWorkerProcessCount(static_cast<int>(ccf->worker_processes),
                               ccf->master != 0, workers_pinned));
  cfg_m->driver_factory->FinalizeThreadCounts();
  cfg_m->driver_factory->caches()->set_thread_limit(
      cfg_m->driver_factory->LookupThreadLimit() +
      cfg_m->driver_factory->num_rewrite_threads() +
      cfg_m->driver_factory->num_expensive_rewrite_threads());

  ngx_http_core_main_conf_t* cmcf = static_cast<ngx_http_core_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cycle, ngx_http_core_module));
  ngx_http_core_srv_conf_t** cscfp =
      static_cast<ngx_http_core_srv_conf_t**>(cmcf->servers.elts);
  ngx_uint_t s;

  std::vector<SystemServerContext*> server_contexts;
  // Iterate over all configured server{} blocks to collect the server contexts.
  for (s = 0; s < cmcf->servers.nelts; s++) {
    ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
        cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
    if (cfg_s->server_context != nullptr) {
      server_contexts.push_back(cfg_s->server_context);
    }
  }

  GoogleString error_message;
  int error_index = -1;
  Statistics* global_statistics = nullptr;
  cfg_m->driver_factory->set_server_lifetime(g_server_start_ms,
                                             g_server_reload_generation);
  cfg_m->driver_factory->PostConfig(server_contexts, &error_message,
                                    &error_index, &global_statistics);
  if (error_index != -1) {
    // The per-server handler is only created at child init and is null in the
    // master, so report through the main configuration's handler.
    cfg_m->handler->Message(kError, "ngx_pagespeed is enabled. %s",
                            error_message.c_str());
    return NGX_ERROR;
  }

  // Resolve every server's relationship with the optimizer daemon before any
  // worker is forked, so the serving path only ever reads a verdict.
  //
  // Every daemon problem degrades to in-place optimization off with one loud
  // line, and the server starts.  The check returns no refusal at present; one
  // would fail the whole start.
  //
  // A config test must not touch the daemon at all, and Apache's post_config
  // does not run under -t either.
  if (!ngx_test_config) {
    // A refusal would count only on the initial cycle.  A reload must never
    // exit out of a live master and orphan its workers, so on a later cycle
    // the verdict stays not-ready -- the module records and serves nothing
    // through a volume it did not attach to -- but the configuration keeps
    // running.  The adapter announces each distinct condition once per
    // process, so a refusal repeated across reloads would be silent; the
    // module therefore says so itself, every time.
    for (SystemServerContext* system_server_context : server_contexts) {
      NgxServerContext* server_context =
          dynamic_cast<NgxServerContext*>(system_server_context);
      CHECK(server_context != nullptr);
      if (!server_context->RunDaemonStartupCheck()) {
        if (initial_cycle) {
          return NGX_ERROR;
        }
        cfg_m->handler->Message(
            kError,
            "the optimizer startup check refused this configuration; "
            "this reload keeps running with in-place optimization off");
      }
    }
  }

  if (!server_contexts.empty()) {
    // TODO(oschaaf): this ignores sigpipe messages from memcached.
    // however, it would be better to not have those signals generated
    // in the first place, as suppressing them this way may interfere
    // with other modules that actually are interested in these signals
    ps_ignore_sigpipe();

    // If no shared-mem statistics are enabled, then init using the default
    // NullStatistics.
    if (global_statistics == nullptr) {
      NgxRewriteDriverFactory::InitStats(cfg_m->driver_factory->statistics());
    }

    ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
        ngx_http_conf_get_module_loc_conf((*cscfp), ngx_http_core_module));

    cfg_m->driver_factory->set_resolver(clcf->resolver);
    cfg_m->driver_factory->set_resolver_timeout(clcf->resolver_timeout);

    if (!cfg_m->driver_factory->CheckResolver()) {
      cfg_m->handler->Message(
          kError, "UseNativeFetcher is on, please configure a resolver.");
      return NGX_ERROR;
    }

    cfg_m->driver_factory->LoggingInit(cycle->log, true);
    // A configuration test validates the configuration and must not create
    // cache volumes: RootInit registers every cache path and opens (creating
    // and syncing, on a fresh directory) its volumes, which takes over a
    // minute on a slow disk.  Nothing below depends on it.
    if (!ngx_test_config) {
      // The volumes RootInit opens (creating them on a fresh directory)
      // are created for the worker user.
      if (geteuid() == 0 &&
          ccf->user != static_cast<ngx_uid_t>(NGX_CONF_UNSET_UINT) &&
          ccf->user != 0) {
        cfg_m->driver_factory->caches()->set_cache_file_owner(
            static_cast<uint32_t>(ccf->user),
            static_cast<uint32_t>(ccf->group));
      }
      // This is the master, before it starts the workers.
      cfg_m->driver_factory->caches()->set_remove_old_cache_files(true);
      cfg_m->driver_factory->RootInit();
    }

    // Interim mitigation for the native fetcher (#301): a remote
    // configuration refresh can only progress on the nginx event loop, so
    // waiting for it on the request path holds up every connection on the
    // worker for the full RemoteConfigurationTimeoutMs.  With a blocking
    // HTTP cache the request path does not wait (see
    // ps_determine_remote_options); on a non-blocking (external) cache
    // backend the configured wait is kept, because a timeout of 0 would
    // never apply even a cached copy.  One warning per affected server.
    // This runs in the master, where the per-server message handler and
    // the caches are wired only later, at ChildInit in the workers: log
    // through the main conf's handler (as the resolver check above does)
    // and decide the cache case from configuration, with the same
    // external-cache condition SystemCaches::NewExternalCache applies.
    for (SystemServerContext* server_context : server_contexts) {
      const RewriteOptions* options = server_context->global_options();
      if (!cfg_m->driver_factory->use_native_fetcher() || options == nullptr ||
          options->remote_configuration_url().empty()) {
        continue;
      }
      const SystemRewriteOptions* system_options =
          SystemRewriteOptions::DynamicCast(options);
      bool external_cache = false;
      if (system_options != nullptr) {
        external_cache = !system_options->redis_server().empty();
#if PAGESPEED_ENABLE_MEMCACHED
        // Memcached with zero threads answers synchronously as well;
        // warning conservatively in that corner costs one needless line.
        external_cache =
            external_cache || !system_options->memcached_servers().empty();
#endif
      }
      if (external_cache) {
        cfg_m->handler->Message(
            kWarning,
            "RemoteConfigurationUrl %s is set and UseNativeFetcher is on: "
            "requests may stall up to RemoteConfigurationTimeoutMs while "
            "the remote configuration refreshes.",
            options->remote_configuration_url().c_str());
      } else {
        cfg_m->handler->Message(
            kWarning,
            "RemoteConfigurationUrl %s is set and UseNativeFetcher is on: "
            "pagespeed will not wait for a remote configuration refresh on "
            "the request path; requests during a refresh are served with "
            "the local configuration.",
            options->remote_configuration_url().c_str());
      }
    }

    // Web Bot Auth / RSL-CAP: with more than one key source configured for
    // a server, tell the operator about verified-bot entries and an issuer
    // pin that are not bound to a key or a source (one warning each).  Runs
    // for a configuration test too.
    for (s = 0; s < cmcf->servers.nelts; s++) {
      ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
          cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
      if (cfg_s->server_context == nullptr) {
        continue;
      }
      ps_webbotauth_check_key_sources(cfg_s->server_context->config(),
                                      cycle->log);
      ps_webbotauth_check_key_fetch(cfg_s->server_context->config(),
                                    cycle->log);
    }

    // Opt-in counter (experimental): map (or create on first run)
    // the shared counter file HERE in the master, before workers fork, so the
    // MAP_SHARED region is inherited by every worker and they all increment the
    // same physical counters. Only when some server has Web Bot Auth enabled or
    // a non-off counter mode (no file is created when the feature is unused).
    // The path is PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE if set (read from the
    // master's launch environment), else derived from the first configured
    // FileCachePath (a guaranteed nginx-writable directory).  A
    // configuration test creates no counter file, and a master running as
    // root gives the file to the worker user, as it does the cache volumes.
    if (!ngx_test_config) {
      bool want_counter = false;
      GoogleString cache_dir;
      for (s = 0; s < cmcf->servers.nelts; s++) {
        ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
            cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
        if (cfg_s->server_context == nullptr) {
          continue;
        }
        NgxRewriteOptions* opt = cfg_s->server_context->config();
        if (opt == nullptr) {
          continue;
        }
        const GoogleString& mode = opt->web_bot_auth_public_counter();
        if (opt->web_bot_auth() || mode == "public" || mode == "private") {
          want_counter = true;
        }
        if (cache_dir.empty() && !opt->file_cache_path().empty()) {
          cache_dir = opt->file_cache_path();
        }
      }
      if (want_counter) {
        GoogleString counter_path;
        const char* env_file = getenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE");
        if (env_file != nullptr && env_file[0] != '\0') {
          counter_path = env_file;
        } else if (!cache_dir.empty()) {
          counter_path = webbotauth::WebBotAuthCounterPath(
              std::string(cache_dir.data(), cache_dir.size()));
        }
        if (!counter_path.empty()) {
          ps_webbotauth_counter_map(counter_path);
          if (geteuid() == 0 &&
              ccf->user != static_cast<ngx_uid_t>(NGX_CONF_UNSET_UINT) &&
              ccf->user != 0) {
            GoogleString why;
            if (net_instaweb::SetOwnerThroughDescriptor(
                    counter_path, ccf->user, ccf->group,
                    net_instaweb::OwnerMatch::kUserOnly,
                    &why) != net_instaweb::SetOwnerResult::kDone) {
              ngx_log_error(NGX_LOG_WARN, cycle->log, 0,
                            "pagespeed: web-bot-auth counter file %s not "
                            "given to the worker user: %s",
                            counter_path.c_str(), why.c_str());
            }
          }
        } else {
          // The feature is enabled but no path resolved (no FileCachePath on any
          // server AND PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE unset): the endpoint
          // will serve an all-zero document. Tell the operator.
          ngx_log_error(
              NGX_LOG_WARN, cycle->log, 0,
              "pagespeed: web-bot-auth opt-in counter is enabled but "
              "no counter file path could be resolved (set "
              "FileCachePath or "
              "PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE); the endpoint will "
              "serve an all-zero document");
        }
      }
    }
    // This cycle is the live one now.
    active_driver_factory = cfg_m->driver_factory;
  } else {
    // No pagespeed server in this cycle.  The previous cycle's factory, if
    // any, stays the tracked one until that cycle's own cleanup deletes it.
    ps_delete_cycle_factory(cfg_m);
  }
  return NGX_OK;
}

// This worker's background key-directory warmers (one per fetched key
// directory and cache path). Each forked nginx worker has its own (fork
// semantics); stopped and joined in ps_exit_child_process BEFORE the factory
// tears down the caches they write into. Populated in ps_init_child_process.
KeyDirectoryWarmers* g_key_directory_warmers = nullptr;

void ps_exit_child_process(ngx_cycle_t* cycle) {
  g_event_loop_ended = true;
  if (g_worker_hold.waiting() != 0) {
    ngx_log_error(NGX_LOG_INFO, cycle->log, 0,
                  "pagespeed: worker process leaves with %d requests waiting "
                  "for the module",
                  g_worker_hold.waiting());
  }
  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cycle, ngx_pagespeed));
  // Stop+join the warmer threads BEFORE the factory tears down the
  // caches they write into.
  delete g_key_directory_warmers;
  g_key_directory_warmers = nullptr;
  // The serve reads first: the one running read finishes, the queued ones
  // are cancelled, and a read handed back from here on resumes nothing (the
  // event loop is over).  Before the event channel closes and before the
  // engines the reads use are destroyed.
  if (g_daemon_html_serve_pool != nullptr) {
    g_daemon_html_serve_pool->ShutDown();
    delete g_daemon_html_serve_pool;
    g_daemon_html_serve_pool = nullptr;
  }
  delete g_daemon_html_serve_reader;
  g_daemon_html_serve_reader = nullptr;
  // An operator who limits the stop with worker_shutdown_timeout does not
  // wait half a minute more for a fetch that hangs.
  if (ps_worker_shutdown_timeout() > 0) {
    NgxBaseFetch::Terminate(NgxWorkerHold::kShutdownTimeoutSlackMs);
  } else {
    NgxBaseFetch::Terminate();
  }
  // The classic record pool goes down after Terminate() and before the
  // factory's ShutDown(): the one active cache write finishes against live
  // caches, and queued completions are cancelled and store nothing.  Only
  // the event thread posts to this sequence and the event loop has stopped
  // by now, so nothing posts after this point.
  if (g_classic_record_pool != nullptr) {
    g_classic_record_pool->ShutDown();
    delete g_classic_record_pool;
    g_classic_record_pool = nullptr;
    g_classic_record_sequence = nullptr;
  }
  if (cfg_m != nullptr && cfg_m->driver_factory != nullptr) {
    cfg_m->driver_factory->ShutDown();
  }
  // Shut down and delete the record arm's own pool HERE, between the
  // factory's shutdown and the volume close below: it is a port-owned pool,
  // so the factory never touches it, and the close loop's contract -- every
  // thread that can still touch an adapter, or hold a handle it handed out,
  // is finished or joined first -- covers it exactly.  The join is
  // UNBOUNDED in the same way the close is: it waits out the one active
  // item, while everything still queued is cancelled and sends nothing.
  // That active item is bounded on every shape it can take: a record
  // completion's volume commit is bounded by the storage layer at tens of
  // seconds against a stopped peer; a posted notification is the client
  // library's notify call, which does not wait for the daemon: against a
  // stopped daemon it returned in microseconds, and once the daemon's accept
  // queue was full it was refused at once (both measured with the serve
  // benchmark under tools/parity); a posted open attempt is one RecordCache()
  // volume open, bounded by the same storage layer; and a posted recheck is
  // the adapter's probe -- a shared-config read, a cache-directory listing
  // and a socket connect under its 2 s deadline -- followed, when the daemon
  // answers, by that same volume open.  So the join waits out nothing that
  // can stall.  The sequence is deleted with the pool; no FreeSequence
  // anywhere.
  if (g_daemon_record_pool != nullptr) {
    g_daemon_record_pool->ShutDown();
    delete g_daemon_record_pool;
    g_daemon_record_pool = nullptr;
    g_daemon_record_sequence = nullptr;
  }
  // DaemonHtmlCache: the pool above was the only thread running the HTML
  // cache engines' work, and it is joined, so no commit, removal or epoch
  // write is in flight; the engines go before the volume handles they read
  // through close below.  Each leaves its cache path's purge observers
  // first.
  if (cfg_m != nullptr) {
    ngx_http_core_main_conf_t* cmcf = static_cast<ngx_http_core_main_conf_t*>(
        ngx_http_cycle_get_module_main_conf(cycle, ngx_http_core_module));
    ngx_http_core_srv_conf_t** cscfp =
        static_cast<ngx_http_core_srv_conf_t**>(cmcf->servers.elts);
    for (ngx_uint_t s = 0; s < cmcf->servers.nelts; s++) {
      ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
          cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
      if (cfg_s->server_context != nullptr) {
        cfg_s->server_context->ShutDownDaemonHtmlEngine();
      }
    }
  }
  delete g_daemon_html_store_runner;
  g_daemon_html_store_runner = nullptr;
  delete g_daemon_html_admin_runner;
  g_daemon_html_admin_runner = nullptr;
  delete g_daemon_html_budget;
  g_daemon_html_budget = nullptr;
  // Close every server context's daemon volume handle HERE rather than
  // leaving it to the adapter's destructor.  The destructor only runs when
  // the cycle pool is destroyed and its cleanup handler deletes the factory,
  // an ordering this module does not control; here the close sits at a point
  // the module does control, after the driver factory has shut down.  It is
  // not bounded by nginx either way: the close joins the storage layer's
  // background threads with no deadline, and the event loop (and with it
  // worker_shutdown_timeout) is already over when exit hooks run.
  //
  // What the factory shutdown guarantees is that the PSOL worker pools are
  // joined.  It does NOT cover drivers that outlive its bounded wait, nor any
  // thread this port owns itself: anything that can still touch an adapter,
  // or hold a handle it handed out, has to be finished or joined BEFORE this
  // loop.  The close invalidates a raw handle that holders copied.
  //
  // No process-kind gate: closing is a no-op where nothing was opened.  A
  // null driver factory means there are no server contexts, which the
  // per-server null check below covers, and a non-null main conf for this
  // module implies an http{} block, so the core main conf exists.
  if (cfg_m != nullptr) {
    ngx_http_core_main_conf_t* cmcf = static_cast<ngx_http_core_main_conf_t*>(
        ngx_http_cycle_get_module_main_conf(cycle, ngx_http_core_module));
    ngx_http_core_srv_conf_t** cscfp =
        static_cast<ngx_http_core_srv_conf_t**>(cmcf->servers.elts);
    for (ngx_uint_t s = 0; s < cmcf->servers.nelts; s++) {
      ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
          cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
      if (cfg_s->server_context != nullptr &&
          cfg_s->server_context->daemon_adapter() != nullptr) {
        cfg_s->server_context->daemon_adapter()->CloseRecordCache();
      }
    }
  }
  // Route any further LOG() to stderr and drop the NgxGLogSink (the nginx
  // counterpart of Apache's pagespeed_child_exit shutdown ordering).
  // Placement differs from Apache deliberately: cycle->log stays valid for the
  // whole hook, so teardown diagnostics above still reach the error log. The
  // hazard window this closes is AFTER the hook — a worker thread the factory
  // shutdown did not join that LOG()s after the cycle pool is destroyed. (The
  // spdlog path is already safe via the immortal held logger; the
  // flag protects the registered-sink path into ngx_log.)
  pagespeed_logging::ShutDownLogging();
  log_message_handler::ShutDown();
}

// If a feature's remote key directories are configured, start a warmer for
// each (realm, directory) in this worker. No-op when not configured
// (default-off). The warmers fetch over dedicated curl transports of their
// own, whichever fetcher serves origin fetches, and need a blocking metadata
// cache. A server whose fetch settings the startup check refuses gets no
// warmer; the master logged why (ps_webbotauth_check_key_fetch).
void MaybeStartKeyDirectoryWarmers(NgxRewriteDriverFactory* factory,
                                   NgxServerContext* server_context,
                                   const GoogleString& realm,
                                   const GoogleString& host,
                                   const GoogleString& urls,
                                   const GoogleString& allowlist_spec,
                                   const GoogleString& refresh_spec) {
  NgxRewriteOptions* opt = server_context->config();
  if (opt == nullptr || urls.empty() || allowlist_spec.empty()) {
    return;  // default-off: warm-fetch not configured
  }
  std::vector<webbotauth::KeyDirectoryEntry> directories;
  GoogleString error;
  if (!webbotauth::ParseKeyDirectoryList(urls, host, &directories, &error)) {
    // The master logged it (ps_webbotauth_check_key_fetch).
    return;
  }
  KeyDirectoryWarmerSite site;
  site.cache = server_context->metadata_cache();
  // Worker processes on this FileCachePath share one lease per directory,
  // so only one of them fetches it per refresh interval.
  site.lock_manager = factory->caches()->GetLockManager(opt);
  site.statistics = server_context->statistics();
  site.thread_system = server_context->thread_system();
  site.timer = server_context->timer();
  site.handler = factory->message_handler();
  site.fetch_https = opt->https_options();
  site.fetcher_proxy = opt->fetcher_proxy();
  site.ssl_cert_file = opt->ssl_cert_file();
  site.ssl_cert_dir = opt->ssl_cert_directory();
  site.cache_path = opt->file_cache_path();
  if (g_key_directory_warmers == nullptr) {
    g_key_directory_warmers = new KeyDirectoryWarmers;
  }
  // Per-worker jitter so workers don't stampede the directory at once.
  g_key_directory_warmers->Start(site, realm, directories, allowlist_spec,
                                 refresh_spec,
                                 static_cast<int64_t>(ngx_pid) % 30);
}

// Called when nginx forks worker processes.  No threads should be started
// before this.
ngx_int_t ps_init_child_process(ngx_cycle_t* cycle) {
  ps_main_conf_t* cfg_m = static_cast<ps_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cycle, ngx_pagespeed));
  if (cfg_m == nullptr || cfg_m->driver_factory == nullptr) {
    return NGX_OK;
  }

  // Build-provenance breadcrumb: records the nginx version this
  // module was compiled against, so an operator debugging an ABI-guard
  // pass-through (see ps_report_abi_mismatch) can see at a glance what to
  // rebuild against. Cheap: one NOTICE line per worker at startup.
  ngx_log_error(NGX_LOG_NOTICE, cycle->log, 0,
                "ngx_pagespeed: worker init, built against nginx %s "
                "(runtime ABI guard active)",
                NGINX_VERSION);

  if (!NgxBaseFetch::Initialize(cycle)) {
    return NGX_ERROR;
  }

  // Opt-in counter (experimental): read the SECRET bearer token
  // gating the exact counter document from this worker's environment (populated
  // by nginx's `env` directive). Never logged as a value. The counter file was
  // already mapped by the master (ps_init_module) and inherited across fork.
  ps_webbotauth_counter_read_token();

  // ChildInit() will initialise all ServerContexts, which we need to
  // create ProxyFetchFactories below
  cfg_m->driver_factory->LoggingInit(cycle->log, true);
  // Not the cache manager or loader, which run this hook too.
  cfg_m->driver_factory->set_is_serving_process(
      ngx_process == NGX_PROCESS_WORKER || ngx_process == NGX_PROCESS_SINGLE);
  cfg_m->driver_factory->ChildInit();

  ngx_http_core_main_conf_t* cmcf = static_cast<ngx_http_core_main_conf_t*>(
      ngx_http_cycle_get_module_main_conf(cycle, ngx_http_core_module));
  ngx_http_core_srv_conf_t** cscfp =
      static_cast<ngx_http_core_srv_conf_t**>(cmcf->servers.elts);
  ngx_uint_t s;

  // Iterate over all configured server{} blocks, and find our context in it,
  // so we can create and set a ProxyFetchFactory for it.
  bool any_daemon_ready = false;
  bool any_daemon_retryable = false;
  bool any_classic_record = false;
  for (s = 0; s < cmcf->servers.nelts; s++) {
    ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
        cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
    // Some server{} blocks may not have a ServerContext in that case we must
    // not instantiate a ProxyFetchFactory.
    if (cfg_s->server_context != nullptr) {
      cfg_s->proxy_fetch_factory = new ProxyFetchFactory(cfg_s->server_context);
      ngx_http_core_loc_conf_t* clcf = static_cast<ngx_http_core_loc_conf_t*>(
          cscfp[s]->ctx->loc_conf[ngx_http_core_module.ctx_index]);
      cfg_m->driver_factory->SetServerContextMessageHandler(
          cfg_s->server_context, clcf->error_log);

      // The optimizer-daemon start-up check ran in the master, before the
      // shared message buffer existed; a serving worker repeats a refusal so
      // the admin console's message history shows it.  Not in the cache
      // manager or loader, which run this hook too but serve nothing.
      if ((ngx_process == NGX_PROCESS_WORKER ||
           ngx_process == NGX_PROCESS_SINGLE) &&
          cfg_s->server_context->daemon_adapter() != nullptr) {
        DaemonAdapter* adapter = cfg_s->server_context->daemon_adapter();
        adapter->ReannounceStartupRefusal();
        adapter->PublishVolumeState(cfg_m->driver_factory->statistics(),
                                    cfg_s->server_context->global_options()
                                        ->in_place_rewriting_enabled());
      }

      // Open this worker's own handle on the daemon's shared cache volume
      // for every server whose startup verdict says the daemon is usable.
      // The first open starts background threads and waits (up to a few
      // seconds) for the volume-open lock that workers starting together
      // take in turn, so it happens here -- in a serving worker, after
      // fork and off the event loop -- never lazily inside a request, and
      // never in the master (the master only resolved the verdict) or in
      // nginx's cache manager and cache loader, which run this hook too but
      // serve no request.  A null result is fine: the adapter has its own
      // retry schedule.
      if ((ngx_process == NGX_PROCESS_WORKER ||
           ngx_process == NGX_PROCESS_SINGLE) &&
          cfg_s->server_context->daemon_health() == DaemonHealth::kReady) {
        cfg_s->server_context->daemon_adapter()->RecordCacheAtWorkerStart();
        any_daemon_ready = true;
      }

      // A server whose start-up verdict was only "the daemon was not
      // running yet" may recover while this worker serves: requests post
      // that recheck onto the record pool, so the pool has to exist even
      // though no volume handle opens here.  Same serving-process gate as
      // the open above, and an unavailable verdict is never the
      // unconfigured one, so the adapter exists.
      if ((ngx_process == NGX_PROCESS_WORKER ||
           ngx_process == NGX_PROCESS_SINGLE) &&
          cfg_s->server_context->daemon_health() ==
              DaemonHealth::kUnavailable &&
          cfg_s->server_context->daemon_adapter()->unavailable_is_retryable()) {
        any_daemon_retryable = true;
      }

      // A serving process records in place on the classic substrate for
      // every server with no optimizer configured; IPRO can be switched on
      // per location, so this does not look at the option.
      if ((ngx_process == NGX_PROCESS_WORKER ||
           ngx_process == NGX_PROCESS_SINGLE) &&
          cfg_s->server_context->daemon_health() ==
              DaemonHealth::kNotConfigured) {
        any_classic_record = true;
      }

      // Start the background key-directory warmer(s) for any server
      // whose feature is enabled AND has a remote directory configured. No-op
      // (default-safe) otherwise. The curl fetcher's poll thread is already up
      // by here (created during ChildInit), which the blocking fetch relies on.
      // Serving processes only: nginx's cache manager and cache loader run
      // this hook too, serve nothing, and leave through exit(0) without
      // running ps_exit_child_process, so a warmer there would fetch for
      // nothing and never be stopped in order.
      NgxRewriteOptions* opt = cfg_s->server_context->config();
      if (ngx_process == NGX_PROCESS_WORKER ||
          ngx_process == NGX_PROCESS_SINGLE) {
        if (opt != nullptr && opt->web_bot_auth()) {
          MaybeStartKeyDirectoryWarmers(
              cfg_m->driver_factory, cfg_s->server_context, "wba",
              opt->web_bot_auth_directory_host(),
              opt->web_bot_auth_key_directory_url(),
              opt->web_bot_auth_key_directory_allowlist(),
              opt->web_bot_auth_key_directory_refresh_sec());
        }
        // The RSL-CAP validator reads keys under RslCapDirectoryHost, so its
        // directory is fetched only with that host set.
        if (opt != nullptr && opt->rsl_cap_enforcement() &&
            !opt->rsl_cap_directory_host().empty()) {
          MaybeStartKeyDirectoryWarmers(
              cfg_m->driver_factory, cfg_s->server_context, "rsl",
              opt->rsl_cap_directory_host(), opt->rsl_cap_key_directory_url(),
              opt->rsl_cap_key_directory_allowlist(),
              opt->rsl_cap_key_directory_refresh_sec());
        }
      }
    }
  }

  // The record arm's own one-worker pool, created only for a serving
  // process that can use the daemon's volume: a server whose start-up
  // verdict was ready opened its handle above (any_daemon_ready), and one
  // whose verdict was only "not running yet" can flip to ready while the
  // worker serves -- requests post that recheck onto this pool
  // (any_daemon_retryable) -- so the pool exists for either.  A commit
  // stalled in the daemon -- a volume lock, a wedged peer -- must never
  // starve an image rewrite on the factory's pools, and the master and
  // nginx's cache manager and loader, which serve nothing, get no pool at
  // all.  ps_exit_child_process shuts it down and deletes it; the sequence
  // is deleted with the pool.  The pool's single thread is created lazily,
  // on the event thread, by the first Add -- a completion, an open attempt
  // or a recheck -- under the pool mutex: bounded, no I/O, once per pool
  // lifetime.
  if (any_daemon_ready || any_daemon_retryable) {
    g_daemon_record_pool = new QueuedWorkerPool(
        1, "daemon_record", cfg_m->driver_factory->thread_system());
    g_daemon_record_sequence = g_daemon_record_pool->NewSequence();
  }

  // DaemonHtmlCache: the runners onto the record sequence and every server's
  // engine, in a serving process.  After the pool, so the engines' first
  // epoch write has somewhere to go, and after every server's volume handle
  // opened above.  The global purge epoch is written for every site on a
  // cache path, so each engine is given those of its own path, read from the
  // configuration.
  if (ngx_process == NGX_PROCESS_WORKER || ngx_process == NGX_PROCESS_SINGLE) {
    if (!DaemonHtmlCommitHoldFile().empty()) {
      ngx_log_error(NGX_LOG_ERR, cycle->log, 0,
                    "pagespeed: test hook active: HTML cache commits wait "
                    "while %s exists (%s)",
                    DaemonHtmlCommitHoldFile().c_str(),
                    kDaemonHtmlCommitHoldEnv);
    }
    Statistics* stats = cfg_m->driver_factory->statistics();
    Variable* posted = stats == nullptr
                           ? nullptr
                           : stats->FindVariable(kDaemonHtmlCommitsPosted);
    Variable* finished = stats == nullptr
                             ? nullptr
                             : stats->FindVariable(kDaemonHtmlCommitsFinished);
    Variable* dropped = stats == nullptr
                            ? nullptr
                            : stats->FindVariable(kDaemonHtmlCommitsDropped);
    g_daemon_html_budget = new DaemonHtmlByteBudget();
    g_daemon_html_store_runner =
        new NgxDaemonHtmlRunner(/*bounded=*/true, posted, finished, dropped);
    g_daemon_html_admin_runner =
        new NgxDaemonHtmlRunner(/*bounded=*/false, posted, finished, dropped);
    g_daemon_html_store_runner->set_sequence(g_daemon_record_sequence);
    g_daemon_html_admin_runner->set_sequence(g_daemon_record_sequence);
    std::map<SystemCachePath*, std::vector<GoogleString>> sites;
    for (s = 0; s < cmcf->servers.nelts; s++) {
      ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
          cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
      if (cfg_s->server_context == nullptr) continue;
      const GoogleString site = SiteIdFromServerFragment(
          cfg_s->server_context->global_options()->cache_fragment());
      std::vector<GoogleString>& list =
          sites[cfg_s->server_context->cache_path()];
      if (IsSiteId(site) &&
          std::find(list.begin(), list.end(), site) == list.end()) {
        list.push_back(site);
      }
    }
    for (s = 0; s < cmcf->servers.nelts; s++) {
      ps_srv_conf_t* cfg_s = static_cast<ps_srv_conf_t*>(
          cscfp[s]->ctx->srv_conf[ngx_pagespeed.ctx_index]);
      if (cfg_s->server_context == nullptr) continue;
      cfg_s->server_context->InitDaemonHtmlEngine(
          cfg_s->host_names == nullptr ? ConfiguredHostNames()
                                       : *cfg_s->host_names,
          sites[cfg_s->server_context->cache_path()],
          g_daemon_html_admin_runner, g_daemon_html_budget);
      // Whatever the HTML cache does: a purge reaches the optimizer's copies
      // of this server's files from the first request on.
      cfg_s->server_context->InitDaemonFilePurgeFence(
          g_daemon_html_admin_runner);
      DaemonHtmlEngine* engine = cfg_s->server_context->daemon_html_engine();
      // Test equipment, read once per process (the engine logs one error
      // line while it is set).
      const char* planted = getenv(kDaemonHtmlPlantedForbiddenLineEnv);
      if (engine != nullptr && planted != nullptr && *planted != '\0') {
        engine->SetPlantedForbiddenLineFileForTesting(planted);
      }
      // Where every serve's reads start: this thread (the event loop's) must
      // never be one of them.
      if (engine != nullptr) {
        engine->set_serve_read_observer(NgxDaemonHtmlServeReadObserver(
            pthread_self(),
            stats == nullptr ? nullptr
                             : stats->FindVariable(kDaemonHtmlServeReadsInline),
            DaemonHtmlServeReadDelayMs()));
      }
    }
    // The serve reads: a queue of their own, wherever a volume can be read.
    if (g_daemon_record_pool != nullptr) {
      g_daemon_html_serve_pool = new QueuedWorkerPool(
          1, "daemon_html_serve", cfg_m->driver_factory->thread_system());
      g_daemon_html_serve_reader = new NgxDaemonHtmlServeReader(
          stats == nullptr ? nullptr
                           : stats->FindVariable(kDaemonHtmlServeReadsPosted),
          stats == nullptr ? nullptr
                           : stats->FindVariable(kDaemonHtmlServeReadsFinished),
          stats == nullptr ? nullptr
                           : stats->FindVariable(kDaemonHtmlReadQueueFull));
      g_daemon_html_serve_reader->set_sequence(
          g_daemon_html_serve_pool->NewSequence());
      NgxBaseFetch::set_serve_read_handler(ps_daemon_html_serve_wake);
    }
    for (const char* env :
         {kDaemonHtmlServeReadHoldEnv, kDaemonHtmlServeReadDelayEnv,
          kDaemonHtmlRecordHitsEnv}) {
      const char* value = getenv(env);
      if (value != nullptr && *value != '\0') {
        ngx_log_error(NGX_LOG_ERR, cycle->log, 0,
                      "pagespeed: test hook active: %s=%s", env, value);
      }
    }
  }

  // The classic record pool: see its globals for the lifetime.
  if (any_classic_record) {
    g_classic_record_pool = new QueuedWorkerPool(
        1, "classic_record", cfg_m->driver_factory->thread_system());
    g_classic_record_sequence = g_classic_record_pool->NewSequence();
  }

  cfg_m->driver_factory->StartThreads();
  return NGX_OK;
}

}  // namespace

}  // namespace net_instaweb

// This module keeps no context of its own: its ctx slot is reserved for the
// request-line pass mark (see ps_on_request_line_pass).
ngx_module_t ngx_pagespeed_etag_filter = {
    NGX_MODULE_V1, &net_instaweb::ps_etag_filter_module,
    nullptr,       NGX_HTTP_MODULE,
    nullptr,       nullptr,
    nullptr,       nullptr,
    nullptr,       nullptr,
    nullptr,       NGX_MODULE_V1_PADDING};

ngx_module_t ngx_pagespeed = {NGX_MODULE_V1,
                              &net_instaweb::ps_module,
                              net_instaweb::ps_commands,
                              NGX_HTTP_MODULE,
                              nullptr,
                              net_instaweb::ps_init_module,
                              net_instaweb::ps_init_child_process,
                              nullptr,
                              nullptr,
                              net_instaweb::ps_exit_child_process,
                              nullptr,
                              NGX_MODULE_V1_PADDING};

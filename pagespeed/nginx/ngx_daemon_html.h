// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The nginx-free half of the HTML cache adapter (DaemonHtmlCache
// serve-variants on nginx): the pieces of ngx_pagespeed.cc's HTML cache glue
// that need no nginx structure, so they are unit tested standalone
// (//test/pagespeed/nginx:ngx_daemon_html_test).
//
// THREADING.  nginx's event thread may not block, and the engine's store
// path does volume I/O (DaemonHtmlPort::RunBlocking).  Every piece of that
// work -- a store's commit, a refusal's removal, a URL purge's removal, an
// epoch write, a tick -- is posted onto the record arm's one-worker sequence
// (the record-completion pool) through NgxDaemonHtmlRunner, which owns it
// until it has run or the pool cancelled it.  A commit owns the engine's byte
// budget reservation for its body, so a commit the pool drops releases it.
// The pool is shut down, and so joined, before the engines are destroyed and
// before the volume handles close (ps_exit_child_process); the posted and
// finished counters below say at any moment whether work is in flight.

#ifndef PAGESPEED_NGINX_NGX_DAEMON_HTML_H_
#define PAGESPEED_NGINX_NGX_DAEMON_HTML_H_

#include <pthread.h>

#include <atomic>
#include <functional>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/thread/queued_worker_pool.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_engine.h"

namespace net_instaweb {

class Statistics;
class Variable;
struct ClientConditionalStash;

// nginx-side counters of the work NgxDaemonHtmlRunner posts: every item
// posted, every item that left the pool (run or cancelled), and every item
// the queue caps or a missing pool turned away (a store that is simply not
// made; the next request stores again).  posted == finished means nothing is
// in flight.  Registered by ps_daemon_record_completion_init_stats.
extern const char kDaemonHtmlCommitsPosted[];
extern const char kDaemonHtmlCommitsFinished[];
extern const char kDaemonHtmlCommitsDropped[];
void NgxDaemonHtmlInitStats(Statistics* statistics);

// A test seam, read once per process: when the environment names a file in
// PAGESPEED_TEST_HTML_COMMIT_HOLD_FILE, every posted item waits on the pool
// thread while that file exists (up to 60 s) before it runs, so a system test
// can prove that a read made before the work finished sees nothing.  Unset,
// it costs nothing.
extern const char kDaemonHtmlCommitHoldEnv[];
// The seam's file, or empty when it is not set (read once per process).  A
// worker logs one error-level line at start when it is set; nginx passes the
// variable to its workers only when an `env` directive names it.
const GoogleString& DaemonHtmlCommitHoldFile();

// Runs the engine's blocking work on the record arm's sequence.
class NgxDaemonHtmlRunner : public DaemonHtmlBlockingRunner {
 public:
  // `bounded`: a store's commit or a refusal's removal, which the shared
  // queue caps may turn away (dropped, counted).  Not bounded: the admin
  // path's and the ticks' work, which is never turned away (an admin purge
  // answers only once it ran).  A shutdown cancels either unrun.
  // The variables may be null.
  NgxDaemonHtmlRunner(bool bounded, Variable* posted, Variable* finished,
                      Variable* dropped);

  // The record arm's sequence for this process, or null where there is no
  // pool; set once at worker start, before any request.
  void set_sequence(QueuedWorkerPool::Sequence* sequence) {
    sequence_ = sequence;
  }

  // Never runs `commit` on the calling thread when a sequence is set.
  // Without one, bounded work is dropped and unbounded work runs inline:
  // there is no pool only where no volume handle exists, so the engine
  // posts nothing that blocks.
  void RunBlocking(DaemonHtmlCommit commit) override;

 private:
  const bool bounded_;
  Variable* posted_;
  Variable* finished_;
  Variable* dropped_;
  QueuedWorkerPool::Sequence* sequence_ = nullptr;
};

// THE SERVE READS (serve-cached-html, and the Markdown copies).  A serve's
// volume reads (DaemonHtmlPendingServe::Read) never run on nginx's event
// thread: the request is parked, its reads are posted to a queue of their
// own, apart from the store's commits so a read never waits behind a store,
// and the request resumes on the event thread once they are done.
//
// nginx-side counters: every read posted, every read that left the queue (run
// or cancelled), and every read turned away because kDaemonHtmlServeReadsMax
// were already pending in this process (that request goes to the origin).
// posted == finished means no read is pending.  Registered by
// NgxDaemonHtmlInitStats.
extern const char kDaemonHtmlServeReadsPosted[];
extern const char kDaemonHtmlServeReadsFinished[];
extern const char kDaemonHtmlReadQueueFull[];
// Serve reads that ran on the event thread, counted where every serve's
// volume reads start (NgxDaemonHtmlServeReadObserver).  Must stay 0: every
// read goes through the queue.
extern const char kDaemonHtmlServeReadsInline[];
// Pages not stored because nginx answered them from its own cache in a state
// that is not the origin's current answer (proxy_cache and the like: STALE,
// UPDATING, REVALIDATED), and pages not stored because a subrequest added
// output the recording cannot see (ssi include, add_before_body).
extern const char kDaemonHtmlRefusedUpstreamCache[];
extern const char kDaemonHtmlRefusedSubrequestOutput[];
// The most serve reads pending in one process (queued or running).
constexpr int kDaemonHtmlServeReadsMax = 64;

// A test seam, read once per process, like the commit hold: while the file
// PAGESPEED_TEST_HTML_SERVE_READ_HOLD_FILE names exists, every serve read
// waits on its thread (up to 60 s) before it reads, so a system test can
// hold a request with its read pending.  Unset, it costs nothing.
extern const char kDaemonHtmlServeReadHoldEnv[];
const GoogleString& DaemonHtmlServeReadHoldFile();
// A test seam, read once per process: PAGESPEED_TEST_HTML_SERVE_READ_DELAY_MS
// delays every serve's volume reads by that many milliseconds (at most
// 10 s), on whatever thread they run, standing in for a slow disk.
extern const char kDaemonHtmlServeReadDelayEnv[];
int DaemonHtmlServeReadDelayMs();

// A test seam, read once per process: while the file
// PAGESPEED_TEST_HTML_RECORD_HITS_FILE names exists, a request answered from
// the cache also asks the engine to record it.  The engine refuses every such
// recording and counts it (daemon_html_hit_recorded), which trips the site's
// circuit breaker; the seam lets a system test prove that path.  Unset, it
// costs one string compare per answered request.
extern const char kDaemonHtmlRecordHitsEnv[];
const GoogleString& DaemonHtmlRecordHitsFile();
// Whether that file exists now (false when the seam is unset).
bool DaemonHtmlRecordHitsActive();

// The queue the serve reads run on: one sequence of its own.
class NgxDaemonHtmlServeReader {
 public:
  // The variables may be null.
  NgxDaemonHtmlServeReader(Variable* posted, Variable* finished,
                           Variable* queue_full);

  // This process's serve-read sequence, or null where there is none; set
  // once at worker start, before any request.
  void set_sequence(QueuedWorkerPool::Sequence* sequence) {
    sequence_ = sequence;
  }

  // Runs `read` and then `done` on the sequence's thread, in that order,
  // never on the calling thread.  False when there is no sequence, or when
  // kDaemonHtmlServeReadsMax reads are pending already (counted on
  // kDaemonHtmlReadQueueFull): then neither runs.  A read's room is free
  // again before `done` runs.  When the pool is shut down before the
  // item ran, neither runs either: that happens only once the event loop has
  // stopped, with nothing left to resume.
  bool Post(std::function<void()> read, std::function<void()> done);

  // Reads posted and not yet finished.
  int pending() const { return pending_.load(); }

 private:
  class Task;
  Variable* posted_;
  Variable* finished_;
  Variable* queue_full_;
  QueuedWorkerPool::Sequence* sequence_ = nullptr;
  std::atomic<int> pending_{0};
};

// The engine's serve-read observer for nginx (DaemonHtmlEngine::
// set_serve_read_observer): counts a read that starts on `event_thread` on
// `inline_reads` (may be null), and then waits `delay_ms` (the delay seam;
// 0: none), so a read on the event thread both counts and stalls the loop.
std::function<void()> NgxDaemonHtmlServeReadObserver(pthread_t event_thread,
                                                     Variable* inline_reads,
                                                     int delay_ms);

// One request header line as the port reads it.
using NgxHeaderLine = std::pair<StringPiece, StringPiece>;

// Whether a TLS client certificate counts as a credential for the HTML
// cache, from nginx's own reading of it (ngx_ssl_get_client_verify, as the
// $ssl_client_verify variable shows it): "SUCCESS" or "FAILED:<reason>" when
// the client presented one, "NONE" when it did not, empty without TLS.  Any
// certificate the client presented counts, verified or not: the origin may
// answer by it, so the request is neither stored nor served from the cache.
bool DaemonHtmlClientCertificateIsCredential(StringPiece client_verify);

// What the Web Bot Auth verifier says about a request when its agent class
// is computed (pagespeed/system/daemon_html_agent_class.h).  `enabled`:
// WebBotAuth is on for the server.  `verdict`: the $x_verified_bot value the
// verifier stored for the client request, null when it stored none yet.
// "signed-agent" and a value ending in `verified_bot_suffix` are verified;
// "unknown" (signature material that did not verify) failed; "unverified"
// (an unknown signer WebBotAuthAcceptUnknownSigners accepts) unverified;
// "key-not-ready" not ready; "human" (no web-bot-auth signature) is none.
DaemonHtmlAgentSignature NgxDaemonHtmlAgentSignature(
    bool enabled, const StringPiece* verdict, StringPiece verified_bot_suffix);

// The request-side facts that come from the request's own header lines, in
// order, every line counted: Authorization or Proxy-Authorization, Cookie or
// Cookie2, every Accept and every Accept-Encoding line, Cache-Control and
// Pragma joined with ", ",
// If-Match, If-Unmodified-Since, Range, If-Range and Origin.  If-None-Match
// and If-Modified-Since are never read here: they come from the client
// conditional stash (`stash`, null when the request carried neither), as
// they arrived, before the module's own entity tags were stripped.
void FillDaemonHtmlRequestHeaderFacts(const std::vector<NgxHeaderLine>& lines,
                                      const ClientConditionalStash* stash,
                                      DaemonHtmlRequestFacts* facts);

// The header lines that decide whether a response may be stored and that a
// stored page's header block is made from: refuse it (Set-Cookie,
// Cache-Control, Vary, Pragma).
bool IsDaemonHtmlRefusalClassHeader(StringPiece name);

// The origin's lines at the first header filter.  Without an upstream:
// `out_lines` (the response as the handler set it).  With one, the
// refusal-class lines come from the upstream's own lines as received
// (`upstream_lines`) instead of from `out_lines`, so proxy_hide_header and
// the like cannot hide a Set-Cookie, Cache-Control, Vary or Pragma from the
// store's verdict; every other line comes from `out_lines`.
DaemonHtmlHeaderLines DaemonHtmlOriginLines(
    const DaemonHtmlHeaderLines& out_lines, bool has_upstream,
    const DaemonHtmlHeaderLines& upstream_lines);

// Whether the upstream's own lines as received carry a caching line
// (DaemonHtmlIsCachingLine), for DaemonHtmlRecording::
// set_origin_sent_caching_line.  Only the refusal class comes from the
// upstream (DaemonHtmlOriginLines); every other caching line is read after
// proxy_hide_header and the like, and nginx hides X-Accel-Expires by
// default, so a page whose upstream sent one is never taken for one with no
// caching header.  False without an upstream.
bool DaemonHtmlUpstreamSentCachingLine(
    bool has_upstream, const DaemonHtmlHeaderLines& upstream_lines);

// What the Markdown answer's final enforcement does with one header line it
// finds on the response (after every other header stage has run).
enum class NgxMarkdownLine {
  // A line of the answer's own set (Content-Type, Content-Length,
  // Cache-Control, Vary, X-Robots-Tag, Age, ETag): cleared, and set again
  // from the answer exactly once.
  kOwned,
  // The server core's transport lines, kept: Date, Server, Connection,
  // Keep-Alive, Transfer-Encoding.
  kTransport,
  // Content-Encoding or Content-Range: a stage that did not honour the
  // no-compress mark changed the body.  Kept so the body stays parseable,
  // and counted (DaemonHtmlEngine::NoteTransportConflict).
  kConflict,
  // Anything else: removed.
  kRemove,
};
NgxMarkdownLine ClassifyMarkdownLine(StringPiece name);

// The host a request names, as nginx itself reads it: `server` is nginx's
// own reading (r->headers_in.server: the request line's host for an
// absolute-form target, else the Host header's, without its port, as nginx
// selected the server block by it); `host_header` the Host field value, or
// null when there is none.  `*host` gets the Host header as received (its
// port is part of the cache key) when its host part is `server`
// (case-insensitive), else `server`.  Returns false when the two disagree:
// nginx answered for another host than the header names, and the request
// is neither stored nor served.
bool DaemonHtmlRequestHost(StringPiece server, const StringPiece* host_header,
                           GoogleString* host);

// The value of the answer's Content-Length line, or -1 when it has none (a
// 304).
int64 DaemonHtmlAnswerContentLength(const DaemonHtmlServeResult& result);

}  // namespace net_instaweb

#endif  // PAGESPEED_NGINX_NGX_DAEMON_HTML_H_

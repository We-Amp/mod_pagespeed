// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The HTML cache engine: one port-neutral implementation of storing a page
// this module served, serving its Markdown copy, and fencing both against
// purges, for every server port.
//
// WHAT IS DECIDED WHERE.  Every policy verdict -- may this response be
// stored, may this request be answered with the Markdown copy, which entity
// tag does the copy carry, does an If-None-Match match it -- comes from the
// optimizer library through the HTML serve set of the C API (see
// daemon_abi.h).  The engine decides nothing about HTTP caching itself.  What
// it owns is everything the library cannot see:
//
//   * the request's standing: whether the server and this module read the
//     URL the same way (url_agreed), whether the host is one of the site's
//     exact configured names (HostExactlyConfigured), whether PageSpeed is on
//     for the URL;
//   * the two header views a store is classified on, with this module's own
//     header lines taken out of both;
//   * the order of the writes, the purge fence around them and the per-site
//     purge epoch;
//   * the re-store skip, the refusal removal, the notification limiter and
//     the process-wide byte budget;
//   * the exact header set a Markdown answer carries, and with a library
//     that publishes C API 1.16 the coded copy it carries: the coding the
//     library chose from the request's Accept-Encoding, read by exact id and
//     sent as stored, never compressed here.
//
// WHEN IT ACTS AT ALL.  Only in the serve-variants mode or a later one
// (serve-cached-html) with AgentOptimize on (for the server, and for the
// location or directory that answers the request), on every server only with a
// library that binds the C API 1.15 set (DaemonAbi::HasHtmlServe15Set,
// fixed when the library is loaded), and only while these conditions hold,
// read at creation and on every purge-poll tick (never per request): the
// library binds the whole HTML serve set (DaemonAbi::HasHtmlServeSet), the
// worker's HTML mode is one of the two markdown modes, and the worker
// reports agent-optimize on.  Any other state is report-only: nothing is
// written or served, a
// counter moves for each HTML response (daemon_html_serve_unavailable, or
// daemon_html_serve_cached_html_unavailable for serve-cached-html below
// 1.15), and one line is logged for each change of state, naming the
// condition.
//
// REPORT-ONLY.  In report-only (the mode, or the state above) every HTML
// response a port records is classified, counted (daemon_html_evaluated,
// daemon_html_would_store, daemon_html_refused_<reason>, ...) and logged to
// the decision log, whatever its host or URL, and nothing else happens: no
// volume call, no byte of the response changed.  The line carries the
// final view's verdict, the view the report has always read; with a library
// that publishes C API 1.14 it also names, in vhost_added, the header lines
// the server's own configuration added after the store snapshot.  When the
// engine stores and serves, the same log takes a line for each store, each
// Markdown answer and each purge that removed an entry, through the same
// writer thread and under the same per-second limit.
//
// THE PURGE FENCE.  An entry is purged when its insert time (the request's
// start, floored to the second and moved back by the inbound Age) is at or
// before the newest purge that covers it: a URL purge, the global purge this
// process observed (clamped to the time it was observed, so a future-dated
// cache.flush cannot fence what is stored after it), or the per-site purge
// epoch persisted beside the optimizer's volume.  A store is re-checked
// against the fence after its write and removed when a purge covers it; a
// serve passes the fence to the library as the PURGED fact.  An epoch read
// that fails fences every entry of the site until a read succeeds.
//
// The engine is thread-safe.  Blocking volume I/O on the store path is
// handed to the port (DaemonHtmlPort::RunBlocking) so an event-driven server
// can run it off its event thread.  The engine must outlive every commit it
// handed to a port or runner, and an engine registered as a purge observer
// (SystemCachePath::AddPurgeObserver) must be removed before it is
// destroyed.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_ENGINE_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_ENGINE_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_breaker.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "pagespeed/system/daemon_html_path_rules.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "pagespeed/system/daemon_html_serve_gaps.h"
#include "pagespeed/system/daemon_markdown_reasons.h"
#include "pagespeed/system/serve_host_names.h"

namespace net_instaweb {

class DaemonAbi;
class DaemonHealNotifyLimiter;
struct PsHtmlServeRequest;
struct PsHtmlServeVerdict;
struct PsHtmlStoredFacts;
class DaemonHtmlDecisionLog;
class MessageHandler;
class Statistics;
class Timer;
class Variable;

enum class DaemonHtmlMode {
  kOff,
  kReportOnly,
  kServeVariants,
  // Serves the Markdown copies exactly as kServeVariants does, and answers
  // an HTML request from the stored page, which the port replays through
  // the rewriter (DaemonHtmlPort::EmitAsOrigin), when the library says the
  // page is fresh and shareable for it.  Like kServeVariants, it runs
  // report-only while the library lacks the 1.15 set.
  kServeCachedHtml,
};

// The engine mode a DaemonHtmlCache setting asks for.
DaemonHtmlMode DaemonHtmlModeFor(RewriteOptions::DaemonHtmlCacheMode mode);

// Whether a DaemonHtmlCache setting stores pages and serves from them
// (serve-variants or any later mode).  Every port asks this, never `==` or
// `!=` against one mode, so a mode added later is accepted wherever
// serve-variants is.
inline bool DaemonHtmlCacheServes(RewriteOptions::DaemonHtmlCacheMode mode) {
  return mode >= RewriteOptions::kDaemonHtmlCacheServeVariants;
}

using DaemonHtmlHeaderLines =
    std::vector<std::pair<GoogleString, GoogleString>>;

// Test equipment (DaemonHtmlEngine::SetPlantedForbiddenLineFileForTesting):
// the environment variable a port reads the file's path from, once per
// process, and the name of the line the file plants (its value is never
// read: the name alone refuses the hit).
inline constexpr char kDaemonHtmlPlantedForbiddenLineEnv[] =
    "PAGESPEED_TEST_HTML_FORBIDDEN_LINE_FILE";
inline constexpr char kDaemonHtmlPlantedForbiddenLineName[] = "Set-Cookie";

// One request, as the port reads it.  Owned copies, filled once.
struct DaemonHtmlRequestFacts {
  GoogleString method;
  GoogleString scheme;  // "http" or "https"
  GoogleString host;    // as received, port included
  // The request target's path, with its query string when there is one.
  GoogleString path;
  // The site of the server block, virtual host or IIS site that admitted the
  // request (a site id, see IsSiteId).
  GoogleString site;
  // The port's in-place URL agreement: the server and this module name the
  // same path on the same host.  Main requests only.
  bool url_agreed = false;
  bool has_authorization = false;  // Authorization or Proxy-Authorization
  bool authenticated_user = false;
  bool has_cookie = false;  // Cookie or Cookie2
  // Every Accept line, in order; joined with ", " for the library.
  std::vector<GoogleString> accept_lines;
  // Every Accept-Encoding line as received, in order (none: the field was
  // absent).  Read only with the library's 1.16 set, for the coding of a
  // Markdown answer.
  std::vector<GoogleString> accept_encoding_lines;
  // Every Cache-Control and Pragma line, joined with ", "; `has_*` tells an
  // absent field from an empty one.
  GoogleString cache_control;
  bool has_cache_control = false;
  GoogleString pragma;
  bool has_pragma = false;
  // The client's conditionals AS THEY ARRIVED, read from the per-request
  // stash the port fills before it removes this module's own entity tags
  // from the request to the origin.
  GoogleString if_none_match;
  bool has_if_none_match = false;
  GoogleString if_modified_since;
  bool has_if_modified_since = false;
  bool has_if_match = false;
  bool has_if_unmodified_since = false;
  bool has_range = false;
  bool has_if_range = false;
  bool has_origin = false;
  // The first AJAX marker the request carries (DaemonHtmlAjaxMarker), or
  // empty.  A request with one is never stored and never served.  With a
  // library that publishes C API 1.15 the request guard reads the markers
  // too, from request_headers, and refuses either way.
  GoogleString ajax_marker;
  // Every request header line as received, name and value, unfiltered: what
  // the request guard (ps_html_request_guard) reads for the headers a cache
  // key does not contain.  Read only with C API 1.15.
  DaemonHtmlHeaderLines request_headers;
  // The request target as received, path and query, not normalised: what
  // the request guard reads for the shape of the path.
  GoogleString raw_path;
  // Every Cookie line's value, in order: what ps_html_classify_cookies sorts
  // into none, ignorable-only or blocking.  has_cookie is still set for any
  // Cookie or Cookie2 line; a cookie the lines do not show is blocking.
  std::vector<GoogleString> cookie_lines;
  // The options context, passed through to a notification.
  GoogleString option_context;
  GoogleString option_signature;
  // When the request was sent to the origin (or entered the handler), Unix
  // milliseconds; never a later moment.
  int64 capture_start_ms = 0;
  // options->enabled() and options->IsAllowed(url) for this request.
  bool options_enabled_and_allowed = false;
  // AgentOptimize as the options of the location or directory that answers
  // the request read it.  The engine serves and stores only when both this
  // and the server's value (Config::agent_optimize) are on, so `AgentOptimize
  // off` below the server keeps that path out of the HTML cache: nothing is
  // stored there and nothing is served there, which matches the HTML there
  // carrying no Vary: Accept.  Each port fills it from the same options at
  // the serve point and at the store; a port that does not leaves the
  // server's value to decide alone.
  bool agent_optimize = true;
  // IgnoreClientDirectives, a mask of ClientDirectiveBit, from the same
  // options.  It decides only whether a stored page answers a reload; what
  // the request says about storing is always read.
  int ignored_client_directives = kDefaultIgnoredClientDirectives;
  // The request's agent class (daemon_html_agent_class.h): 0 unknown, 1 a
  // signed agent, 3 a known agent's User-Agent token; 2 is never produced.
  // The port computes it once per client request.  Sent in the
  // serve-cached-html mode.
  int agent_class = 0;
  // A subrequest or an internal redirect the port does not vouch for.  The
  // engine never looks one up or stores it (daemon_html_internal_refused,
  // with internal_cause in the decision line); an unsafe request among
  // them still invalidates the client URL's key when url_agreed holds (the
  // client URL agreed).
  bool internal = false;
  // Why the port marked the request internal: a closed-set name such as
  // subrequest, error_document or multi_hop (empty: "internal").
  GoogleString internal_cause;
  // The target this request's answer comes from, as the port binds it (on
  // Apache the handler, file, path info and query the request runs; on IIS
  // and nginx the rewritten URL).  With C API 1.15 every stored page and
  // every lookup carries the per-request stamp DaemonHtmlBoundPolicyStamp
  // (the vhost's stamp, bound to this target; the vhost's stamp itself when
  // empty), so a page is only ever served to a request the server sends to
  // the same target.
  GoogleString internal_target;
  // The port vouches for this request as one front-controller hop: an
  // internal redirect, keyed and guarded on the client's request, evaluated
  // like a main request.  Needs a non-empty internal_target and the 1.15
  // set, or it is refused (empty_target, no_binding).
  bool front_controller_hop = false;
  // The port binds every request to its target, so a request with an
  // empty internal_target (the port could not read the target, for example
  // a response another module's handler answered before this module's ran)
  // is refused (empty_target).  Below C API 1.15 nothing can bind, and
  // every server runs report-only then.
  bool target_required = false;
  // The port saw the target differ from the client's own path: an internal
  // rewrite answered the request.  Informational only, for the
  // daemon_html_internal_* counters; it decides nothing.
  bool target_rewritten = false;
  // The port's per-request mark that the cache answered this request (the
  // same mark that keeps its capture from starting).  A recording start
  // whose facts carry it is refused and counted (daemon_html_hit_recorded):
  // a served page is never recorded again, so it is never stored again from
  // its own cached bytes.
  bool served_from_cache = false;
};

// The name of the AJAX marker one request header line is, or nullptr: an
// X-Requested-With whose value contains XMLHttpRequest (compared
// case-insensitively), or an X-MicrosoftAjax or X-Prototype-Version with any
// non-empty value.  A
// script's request for a page may get a fragment from the origin, so the
// HTML cache neither stores the answer under the page's key nor answers the
// request from the cache.  Each port feeds every request header line here and
// keeps the first match in DaemonHtmlRequestFacts::ajax_marker.
const char* DaemonHtmlAjaxMarker(StringPiece name, StringPiece value);

// The per-request stamp of a request bound to `target`
// (DaemonHtmlRequestFacts::internal_target): `stamp` (the vhost's) when the
// target is empty, else the first 8 bytes, read big-endian, of
// SHA-256("mod_pagespeed html target v1" NUL, `stamp` as 8 bytes big-endian,
// `target`), never 0.  The library compares stamps for equality only, so an
// entry stored for one target is never served to a request bound to
// another.
uint64 DaemonHtmlBoundPolicyStamp(uint64 stamp, StringPiece target);

// The stamp the first 8 bytes of a digest give, read big-endian, with 0 (no
// stamp) read as 1 (exposed for its test).
uint64 DaemonHtmlStampFromDigest(const uint8_t digest[8]);

// The stamp a page stored under DaemonHtmlCacheAgentDefaultMaxAge records in
// place of the request's own `stamp` (DaemonHtmlBoundPolicyStamp's value):
// the first 8 bytes, read big-endian, of SHA-256("mod_pagespeed html agent
// default v1" NUL, `stamp` as 8 bytes big-endian, `lifetime_s` as 4 bytes
// big-endian), never 0, and never `stamp` itself.  A lookup sends it only
// under the agents scope with the same lifetime configured, so such a page
// is a policy_mismatch for every other lookup.
uint64 DaemonHtmlAgentDefaultStamp(uint64 stamp, uint32_t lifetime_s);

// The stamp a page stored under a DaemonHtmlCachePolicy rule's
// default-max-age records in place of the request's own `stamp`: the first
// 8 bytes, read big-endian, of SHA-256("mod_pagespeed html path rule v1"
// NUL, `stamp` as 8 bytes big-endian, `lifetime_s` as 4 bytes big-endian),
// never 0, never `stamp` and never DaemonHtmlAgentDefaultStamp(stamp,
// lifetime_s).  It records the stored lifetime alone: the rule's pattern,
// position, grace and scope are read at each lookup, so only a change of
// the lifetime the path's rule fills (or of what the stamp derives from)
// makes such a page a policy_mismatch.
uint64 DaemonHtmlRuleFillStamp(uint64 stamp, uint32_t lifetime_s);

// `derived`, unless it is `stamp`: then another value that is neither
// `stamp` nor 0 (DaemonHtmlAgentDefaultStamp's last step, exposed for its
// test).
uint64 DaemonHtmlStampOtherThan(uint64 derived, uint64 stamp);

// `derived`, unless it is 0, `stamp` or `other`: then another value that is
// none of the three (DaemonHtmlRuleFillStamp's last step, with `other` the
// agent-default stamp; exposed for its test).
uint64 DaemonHtmlStampOtherThanBoth(uint64 derived, uint64 stamp, uint64 other);

// Whether a response line of this name states, or denies, a lifetime:
// Cache-Control and every targeted cache control (a name ending in
// "Cache-Control", such as CDN-Cache-Control), Edge-Control, Expires,
// Pragma, Surrogate-Control and X-Accel-Expires.  A response with any of
// them, even an empty or unparseable one, is not a response with no caching
// header at all (the no_lifetime_absent refusal, which
// DaemonHtmlCacheAgentDefaultMaxAge lifts).
bool DaemonHtmlIsCachingLine(StringPiece name);
bool DaemonHtmlHasCachingLine(const DaemonHtmlHeaderLines& lines);

// The origin Cache-Control flags a stored page keeps from its two views (the
// store view and the final view): the more restrictive reading.  A widening
// bit (public, immutable, s-maxage) is kept only when both views carry it,
// every restricting bit when either does.  kPsCcOriginNoCacheVerified, which
// lets a Set-Cookie-only no-cache be reused while fresh, is kept only when
// every view with any no-cache carries a verified field-qualified one.
uint16_t DaemonHtmlMergeCcFlags(uint16_t a, uint16_t b);

// The request target as the client sent it, for DaemonHtmlRequestFacts::
// raw_path: path and query, with the scheme and authority of an
// absolute-form target taken off; "/" for an empty one.
GoogleString DaemonHtmlRawRequestPath(StringPiece target);

// A Location or Content-Location reference resolved against the request
// URL `scheme`://`host``path_and_query` (RFC 3986 section 5.2, dot segments
// removed, the fragment dropped): an absolute URL, or empty for a reference
// that names no http or https URL.  Percent-encoding is kept as given.
GoogleString DaemonHtmlResolveReference(StringPiece scheme, StringPiece host,
                                        StringPiece path_and_query,
                                        StringPiece reference);

// The scheme the HTML cache keys a request on: the connection's
// (`connection_scheme`), or, with RespectXForwardedProto on
// (`respect_forwarded_proto`), the first X-Forwarded-Proto line of
// `request_headers` when it names http or https (any case), as the URL this
// module builds for the request reads it.
GoogleString DaemonHtmlKeyedScheme(StringPiece connection_scheme,
                                   const DaemonHtmlHeaderLines& request_headers,
                                   bool respect_forwarded_proto);

// What the engine asks the port to do with one request.
//
// kFinal: a Markdown answer the port emits as it is (ClearAndEmitAllowlisted).
//
// kAsOrigin: the stored origin page (serve-cached-html), which the port hands
// to its own response chain at the rewriter's input (EmitAsOrigin), so the
// page is rewritten and the server's own header and compression stages run
// as they do on a miss.  Status 200; `headers` are the stored header block's
// lines in stored order (the origin's Cache-Control and Expires among them,
// verbatim), then Content-Type and Content-Length of the stored page and Age;
// never Set-Cookie, ETag or Last-Modified.  `body` is the stored page (empty
// for a HEAD), never compressed.  These are the headers at the rewriter's
// input (see DaemonHtmlPort::EmitAsOrigin): Content-Length is the stored
// page's length, not the length of what the rewriter sends.
// suppress_recording is set: the port marks
// the request (DaemonHtmlRequestFacts::served_from_cache) so that nothing is
// recorded, stored or notified for it.
struct DaemonHtmlServeResult {
  enum Kind { kFallThrough, kFinal, kAsOrigin };
  Kind kind = kFallThrough;
  // A closed-set name: the counter suffix of a fall-through.
  GoogleString reason;
  int status = 0;  // 200 or 304 with kFinal
  // Exactly the lines to send, in order.  The port clears every line of
  // these names and removes every other header from all of its tables.
  DaemonHtmlHeaderLines headers;
  GoogleString body;  // Empty for a HEAD and a 304.
  // kAsOrigin: the port must record nothing for this request.
  bool suppress_recording = false;
  // With a coded copy (a Content-Encoding line in `headers`): the plain
  // copy's entity tag and, for a GET, its bytes, for a port that finds, once
  // the server's own header stages ran, that a body filter would rewrite the
  // answer: it sends the plain copy instead (CodedAnswerReplacedByPlain).
  GoogleString plain_etag;
  GoogleString plain_body;
};

// AgentClassCounters: a Markdown answer counts as an agent page, as an HTML
// page response does, once per client request, under the same gates.
// Whether a request with `facts` may count: PageSpeed is on and the URL
// allowed for it, and its method is not HEAD.
bool DaemonHtmlAgentAnswerMayCount(const DaemonHtmlRequestFacts& facts);
// Whether `result` is a Markdown answer that counts: kFinal with status 200
// (never a 304).
bool DaemonHtmlAgentAnswerCounts(const DaemonHtmlServeResult& result);

// What the HTML cache did with a request it answered `result` to, for the
// latency histograms (daemon_html_latency.h): kServed for the stored page,
// kMarkdownServed for a Markdown answer, else the fall-through reason's group
// (DaemonHtmlLatencyOutcomeOfFallThrough).
DaemonHtmlLatencyOutcome DaemonHtmlLatencyOutcomeOf(
    const DaemonHtmlServeResult& result);

// Whether the HTML cache looks a request with `facts` up at all, for the
// outcome a port keeps for its latency sample: always where the port serves
// the stored page (`serves_page`: serve-cached-html on a port that answers
// with it), else only when an Accept line names Markdown, the one answer
// the cache has there.  A request it does not look up keeps kUncached
// whatever its fall-through reason says, as on Apache, which skips the
// engine for it.
bool DaemonHtmlLatencyLookedUp(const DaemonHtmlRequestFacts& facts,
                               bool serves_page);

// A unit of blocking volume I/O.  Runs at most once.
class DaemonHtmlCommit {
 public:
  DaemonHtmlCommit() = default;
  explicit DaemonHtmlCommit(std::function<void()> work)
      : work_(std::move(work)) {}
  DaemonHtmlCommit(DaemonHtmlCommit&&) = default;
  DaemonHtmlCommit& operator=(DaemonHtmlCommit&&) = default;
  DaemonHtmlCommit(const DaemonHtmlCommit&) = delete;
  DaemonHtmlCommit& operator=(const DaemonHtmlCommit&) = delete;

  void Run() {
    std::function<void()> work = std::move(work_);
    work_ = nullptr;
    if (work) work();
  }
  bool empty() const { return !work_; }

 private:
  std::function<void()> work_;
};

// Something that can run blocking work: inline on a thread that may block,
// or on a pool for an event-driven server.
class DaemonHtmlBlockingRunner {
 public:
  virtual ~DaemonHtmlBlockingRunner() = default;
  virtual void RunBlocking(DaemonHtmlCommit commit) = 0;
};

// What the grace window decided for one client request, kept by the port
// across the passes an internal redirect makes (DaemonHtmlPort::
// GraceDecision): a later pass reuses it, so a client request takes at most
// one token and a leaked request is never answered stale by a later pass.
enum class DaemonHtmlGraceDecision { kUndecided, kLeaked, kServedStale };

// What a server port provides for one request.
class DaemonHtmlPort : public DaemonHtmlBlockingRunner {
 public:
  ~DaemonHtmlPort() override = default;
  // Clear every header the response carries in every table the server
  // writes from, then emit exactly result.headers and, unless `head`,
  // result.body.  False when the port could not; the request then falls
  // through, and the port must undo MarkNoCompress first, so the HTML
  // answer is sent exactly as it would have been.
  virtual bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& result,
                                       bool head) = 0;
  // No compression for this response, whatever the server configures.
  virtual void MarkNoCompress() = 0;
  // Whether this port answers with a stored page (EmitAsOrigin).  Until it
  // does, the engine leaves a request without a Markdown preference alone
  // in every mode: no request policy, no counter, no read, exactly as
  // below serve-cached-html; and a Markdown fall-through is not classified
  // again for the page.
  virtual bool ServesAsOrigin() const { return false; }
  // A kAsOrigin result: hand the stored page to the server's own chain at
  // the rewriter's input, after setting result.headers, so everything after
  // that point runs as on a miss (and compression with it).  The headers
  // are the response's headers AT THE REWRITER'S INPUT, not what goes to the
  // client: Content-Length is the stored page's length, which is the length
  // of the rewriter's input.  A port whose chain rewrites the body must
  // handle that line as it handles the origin's on a miss and must never
  // send it with a body of another length; a HEAD carries no body.  Nothing that
  // ran before the rewriter on a miss may run again.  The port marks the
  // request served_from_cache first.  False when it cannot (for example, no
  // rewriter in the chain for this response): the request then goes to the
  // origin as a miss and is recorded as one, so the port must leave no mark
  // and no header behind.
  virtual bool EmitAsOrigin(const DaemonHtmlServeResult& /*result*/) {
    return false;
  }
  // Remove the client's conditionals from the request to the origin, after
  // stashing them (the stash is what DaemonHtmlRequestFacts reads).
  virtual void RemoveClientConditionals() = 0;
  // After ClearAndEmitAllowlisted: the port sent the result's plain copy in
  // place of its coded one (a body filter of the server would have rewritten
  // the coded bytes).
  virtual bool CodedAnswerReplacedByPlain() const { return false; }
  // Whether the port may do so: only then is the plain copy read and carried
  // beside a coded answer (DaemonHtmlServeResult::plain_body, plain_etag).
  virtual bool MaySendPlainInstead() const { return false; }
  // The grace decision of the client request this pass belongs to, kept
  // across its internal redirects (nginx: the client-request slot; Apache:
  // a note on the client request).  A port without such state answers
  // kUndecided and drops the setting: each pass then decides on its own,
  // so a pass after a leaked one could be served stale.  No port is: IIS
  // serves only Markdown, which never leaks, and Apache and nginx keep it.
  virtual DaemonHtmlGraceDecision GraceDecision() const {
    return DaemonHtmlGraceDecision::kUndecided;
  }
  virtual void SetGraceDecision(DaemonHtmlGraceDecision /*decision*/) {}
  // How the HTML cache answered this request, for the server's access log:
  // "fresh", "grace" (a stored page past its lifetime, inside the grace
  // window) or "refresh" (the request that goes to the origin to store the
  // page again).  Apache: the note pagespeed-html-cache; nginx: the variable
  // $pagespeed_html_cache.  Never sent to the client.
  virtual void NoteHtmlCacheAnswer(const char* /*answer*/) {}
  // Which DaemonHtmlCachePolicy rule matched this request's path, for the
  // server's access log: "<index>:<id>" (DaemonHtmlRuleLogValue), the
  // rule's position and a short id.  Apache: the note
  // pagespeed-html-cache-rule; nginx: the variable $pagespeed_html_cache_rule.
  // Not called when no rule matched.
  virtual void NoteHtmlCacheRule(const GoogleString& /*rule*/) {}
};

// The optimizer's shared volume, through the run-time binding.
struct DaemonHtmlSubstrate {
  const DaemonAbi* abi = nullptr;
  void* cache = nullptr;
  // When set, asked for the handle at each use instead of `cache`, and
  // `cache` is ignored.  A handle it returned must stay valid until the
  // engine is destroyed (a replaced handle is set aside, not closed).  For a server whose handle can change while the
  // engine lives: a volume the optimizer replaced is reopened, and while no
  // handle can be vouched for the answer is null, so nothing is written,
  // removed or served (DaemonAdapter::RecordCacheForRequest).  Each store,
  // serve, removal and tick asks once and keeps that handle to its end.
  std::function<void*()> cache_source;
  // When set: the time at which the optimizer last emptied its whole cache,
  // as this process knows it, in milliseconds since the epoch; 0 for never
  // (DaemonAdapter::VolumeReplacedAtMs).  Must not wait.
  std::function<int64()> volume_replaced_ms;
  // The directory the worker publishes its shared configuration under.
  GoogleString cache_path;
  // The worker's notification socket.
  GoogleString notify_socket;
};

// Where the purge state of this process comes from.
class DaemonHtmlPurgeSource {
 public:
  virtual ~DaemonHtmlPurgeSource() = default;
  // False when `url` was purged by URL at or after `time_ms`.  The global
  // invalidation timestamp is NOT consulted here.
  virtual bool IsUrlValidIgnoringGlobal(const GoogleString& url,
                                        int64 time_ms) const = 0;
  // The global invalidation timestamp this process holds, or a negative
  // value for none.
  virtual int64 GlobalInvalidationTimestampMs() const = 0;
  // The cache.flush file's modification time, when it exists.
  virtual bool FlushFileMtimeMs(int64* mtime_ms) const = 0;
};

// The purge fence: URL purges, the global purge as observed and clamped,
// and the site's persisted epoch.  Thread-safe.
class DaemonHtmlPurgeOracle {
 public:
  DaemonHtmlPurgeOracle(const DaemonHtmlPurgeSource* source, Timer* timer);

  // Takes in the source's global timestamp and the flush file's time.  A
  // value seen for the first time counts as min(value, now): a future
  // value cannot fence what is stored after the moment it was observed.
  // Returns the clamped global purge time, or a negative value for none.
  int64 Observe();
  // A global purge made by this process, at `purge_ms`.
  void NoteGlobalPurge(int64 purge_ms);
  // The result of reading the site's epoch file: a failed read fences the
  // whole site until a read succeeds.
  void SetSiteEpoch(bool read_ok, uint64 epoch_s);
  // An epoch this process wrote for the site.
  void RaiseSiteEpoch(uint64 epoch_s);
  // A URL purge this process carried out (the admin path), at `purge_ms`
  // (never later than now), under the cache key `url`: fenced here at once,
  // before the purge set the source reads has polled the purge in.
  // Bounded: when the oldest has to go, everything stored at or before it
  // stays fenced.
  void NoteUrlPurge(const GoogleString& url, int64 purge_ms);
  static constexpr size_t kLocalUrlPurgesMax = 1024;
  // Everything stored at or before `ms` (never later than now) is purged.
  void RaiseFloor(int64 ms);

  // An unsafe request (a POST, PUT, DELETE, ...) this process saw answered
  // with a non-error status, for the cache key `url`, at `fence_ms` (never
  // later than now): every entry stored at or before it under the volume
  // entry `url` names is fenced in this process for the retention below.
  // The fence is keyed on that entry (scheme, host name without its port,
  // path and query, as the volume keys it), so every port spelling of the
  // same entry is fenced, and is held as a fixed-size digest, so the map's
  // memory is bounded in bytes whatever the URLs' lengths.  Kept apart from the
  // URL purges: the map is bounded by kUnsafeFencesMax, and when it is full
  // the oldest fence is dropped, so that key falls back to the bound every
  // other process has (the page's lifetime, capped by DaemonHtmlCacheMaxAge).
  // A flood of unsafe requests therefore never fences more than its own
  // keys: it never moves the global purge time and never writes the epoch.
  void NoteUnsafeInvalidation(const GoogleString& url, int64 fence_ms);
  static constexpr size_t kUnsafeFencesMax = 4096;
  // How long an unsafe fence lasts: twice the larger of `cap_s` (the
  // DaemonHtmlCacheMaxAge cap) and 60 s.  With no cap (0) a fence is never
  // dropped for its age, because a stored page stays fresh for the origin's
  // own lifetime, however long; it goes only as the oldest when the map is
  // full.
  void SetUnsafeRetentionCap(uint32 cap_s);
  // Whether an unsafe fence covers an entry of `url` inserted at
  // `stored_at_s` (also part of Purged).
  bool UnsafeFenced(const GoogleString& url, uint32 stored_at_s);
  // The unsafe fences held now (tests).
  size_t unsafe_fences_size();

  // Whether an entry inserted at `stored_at_s` under `url` (the cache key,
  // normalised) is covered by a purge.  Refreshes the global first.
  bool Purged(const GoogleString& url, uint32 stored_at_s);

  // Where the time comes from at which the optimizer last emptied its whole
  // cache, as this process knows it (DaemonAdapter::VolumeReplacedAtMs); 0
  // or less for never.  Asked at every Purged and VolumeReplacedSince, so it
  // must be cheap and must not wait.  Everything inserted at or before that
  // time counts as purged: a response that was on its way while the cache
  // was emptied is not stored into the new one.  Set once, before use.
  void set_volume_replaced_source(std::function<int64()> source);
  // Whether an entry inserted at `stored_at_s` is from before the optimizer
  // last emptied its whole cache (also part of Purged).
  bool VolumeReplacedSince(uint32 stored_at_s);

  // For a re-check that must not see more than this process observed.
  void set_recheck_disabled_for_testing(bool v) { recheck_disabled_ = v; }
  bool recheck_disabled() const { return recheck_disabled_; }

 private:
  int64 ObserveLocked();
  // The time the optimizer last emptied its whole cache, never later than
  // now; negative for never.
  int64 VolumeReplacedMsLocked();
  bool UnsafeFencedLocked(const GoogleString& url, int64 stored_ms);
  int64 UnsafeRetentionMsLocked() const;
  // The digest an unsafe fence is kept under: the volume entry `url` names.
  static GoogleString UnsafeFenceKey(const GoogleString& url);

  const DaemonHtmlPurgeSource* source_;
  Timer* timer_;
  std::mutex mutex_;
  int64 last_raw_global_ms_ = -1;
  int64 last_raw_flush_ms_ = -1;
  int64 clamped_global_ms_ = -1;
  bool site_epoch_ok_ = true;
  uint64 site_epoch_s_ = 0;
  std::map<GoogleString, int64> local_url_purges_;
  // Every entry stored at or before this is purged: the newest purge the
  // bounded map above had to forget.
  int64 local_url_floor_ms_ = -1;
  // The unsafe fences, oldest first, and each key's place in that order.
  std::list<std::pair<GoogleString, int64>> unsafe_order_;
  std::map<GoogleString, std::list<std::pair<GoogleString, int64>>::iterator>
      unsafe_fences_;
  uint32 unsafe_cap_s_ = 3600;
  std::function<int64()> volume_replaced_source_;
  std::atomic<bool> recheck_disabled_{false};
};

// The process-wide budget of bytes the engine may hold for bodies being
// recorded.  Thread-safe.
class DaemonHtmlByteBudget {
 public:
  static constexpr int64 kDefaultBytes = 64 << 20;

  explicit DaemonHtmlByteBudget(int64 capacity = kDefaultBytes)
      : capacity_(capacity) {}
  bool TryReserve(int64 bytes);
  // Only while no more than half of the budget is in use with it.
  bool TryReserveHalf(int64 bytes);
  void Release(int64 bytes);
  int64 in_use() const { return in_use_.load(std::memory_order_relaxed); }
  void set_capacity(int64 bytes) {
    capacity_.store(bytes, std::memory_order_relaxed);
  }

 private:
  bool TryReserveWithin(int64 bytes, int64 capacity);

  std::atomic<int64> capacity_;
  std::atomic<int64> in_use_{0};
};

// The budget every engine of this process shares (never destroyed).
DaemonHtmlByteBudget* ProcessDaemonHtmlByteBudget();

// The keys this process asked the optimizer to compress the Markdown copy
// of: each at most once, in a bounded set that forgets its oldest key first.
// A key is kept as its SHA-256 digest, so the set's memory is bounded by its
// capacity whatever the URLs' lengths.  Thread-safe.
class DaemonMarkdownCompressDemands {
 public:
  static constexpr size_t kDefaultCapacity = 4096;

  explicit DaemonMarkdownCompressDemands(size_t capacity = kDefaultCapacity)
      : capacity_(capacity) {}
  // True the first time `key` is seen (or seen again after it was dropped):
  // the caller sends the demand.  False while the key is in the set.
  bool Admit(const GoogleString& key);
  // The demand for `key` was not sent: the next request may ask again.
  void Forget(const GoogleString& key);
  size_t size() const;

 private:
  static GoogleString Digest(const GoogleString& key);

  const size_t capacity_;
  mutable std::mutex mutex_;
  std::set<GoogleString> keys_;
  std::deque<GoogleString> order_;
};

// The set every engine of this process shares (never destroyed).
DaemonMarkdownCompressDemands* ProcessDaemonMarkdownCompressDemands();

// The grace window's refresh leak (DaemonHtmlCacheGrace): of the requests a
// stored page would answer past its lifetime, one per kWindowS per stored
// entry goes to the origin instead, so the page is stored again.  Keyed on
// the entry (its volume identity and the second it was stored), so a peer's
// re-store ends the window at once.  Bounded: the oldest key goes first.
// No reservation is held: the leaked request gets the origin's answer, as
// it would without grace.  Thread-safe.
class DaemonHtmlGraceLeak {
 public:
  static constexpr size_t kDefaultCapacity = 4096;
  static constexpr int64 kWindowS = 30;

  explicit DaemonHtmlGraceLeak(size_t capacity = kDefaultCapacity)
      : capacity_(capacity) {}
  // True when this request takes the entry's token: no token was taken for
  // `identity` stored at `stored_at` in the last kWindowS seconds.
  bool TryTake(const GoogleString& identity, uint32_t stored_at, int64 now_s);
  size_t size() const;

 private:
  const size_t capacity_;
  mutable std::mutex mutex_;
  // key -> when its token was last taken.
  std::map<GoogleString, int64> taken_;
  std::deque<GoogleString> order_;
};

// The leak every engine of this process shares (never destroyed).
DaemonHtmlGraceLeak* ProcessDaemonHtmlGraceLeak();

class DaemonHtmlEngine;

// Looks for the values of ignore-listed cookies in a page, as they are or
// percent-decoded, in a body fed piece by piece without keeping it.  One
// automaton over every value form (Aho-Corasick), built once, reads each
// byte once in each reading, so the cost is linear in the body whatever
// values a request sends; the decoded reading keeps at most two bytes of an
// escape between pieces.
class DaemonHtmlCookieEchoScan {
 public:
  // The most bytes the value forms looked for may take together; a request
  // whose listed values need more is refused before anything is read
  // (DaemonHtmlEngine treats it as carrying a blocking cookie, "capacity").
  static constexpr size_t kMaxNeedleBytes = 4096;
  // The bytes the value forms of `cookies` take (what Init would build).
  static size_t NeedleBytes(
      const std::vector<std::pair<GoogleString, GoogleString>>& cookies);

  // The (name, value) pairs looked for; a value shorter than the minimum is
  // never looked for.  Starts the scan again.
  void Init(const std::vector<std::pair<GoogleString, GoogleString>>& cookies);
  // Whether there is anything to look for.
  bool active() const { return nodes_.size() > 1; }
  // The next piece of the body.
  void Add(StringPiece piece);
  // Whether a value occurs in the body fed so far or in a value of
  // `headers`, with that cookie's name in *name.
  bool Echoed(const DaemonHtmlHeaderLines& headers, GoogleString* name) const;

 private:
  struct Node {
    std::vector<std::pair<unsigned char, int>> next;
    int fail = 0;
    // The first value form that ends here (itself or by its fail chain).
    int match = -1;
  };
  // One reading of a text: the automaton's state, and for the decoded
  // reading the escape read so far ('%' and at most one hex digit).
  struct Reader {
    int state = 0;
    char pending[2] = {0, 0};
    int pending_len = 0;
  };
  int Child(int node, unsigned char c) const;
  int Step(int node, unsigned char c) const;
  // Feeds one byte to `r`; returns the value form that ends there, or -1.
  int Feed(Reader* r, unsigned char c) const;
  int FeedDecoded(Reader* r, unsigned char c) const;
  int FlushDecoded(Reader* r) const;
  int ScanText(StringPiece text) const;

  std::vector<Node> nodes_;
  std::vector<size_t> owner_;
  std::vector<GoogleString> names_;
  Reader raw_;
  Reader decoded_;
  int found_ = -1;
};

// The capture of one response: created by StartRecording, fed by the port,
// finished once.  Not thread-safe; one request.
class DaemonHtmlRecording {
 public:
  ~DaemonHtmlRecording();
  DaemonHtmlRecording(const DaemonHtmlRecording&) = delete;
  DaemonHtmlRecording& operator=(const DaemonHtmlRecording&) = delete;

  void set_status(int status) { status_ = status; }
  // The origin's headers at the rewriter's input.
  void SetOriginHeaders(DaemonHtmlHeaderLines lines);
  // The port's word that the origin sent a caching line
  // (DaemonHtmlIsCachingLine) that the origin headers above do not carry,
  // because the server hid it before the module saw the response (nginx's
  // proxy_hide_header, and the X-Accel-Expires nginx hides by default).
  // Such a page is never one with no caching header; the views are
  // unchanged.
  void set_origin_sent_caching_line(bool sent) {
    origin_sent_caching_line_ = sent;
  }
  // The header set the rewriter started from; the origin's when not set.
  void SetBaselineHeaders(DaemonHtmlHeaderLines lines);
  // The lines this module itself added (X-Mod-Pagespeed, its Vary tokens).
  // They are taken out of both views.
  void SetModuleHeaders(DaemonHtmlHeaderLines lines);
  // The header set at the store snapshot (the store view is the origin plus
  // the change from the baseline to this set).
  void NoteStoreHeaders(DaemonHtmlHeaderLines lines);
  // The header set at the final view (the origin plus the change from the
  // baseline to this set, transport changes ignored).  Only the first call
  // counts.
  void NoteFinalHeaders(DaemonHtmlHeaderLines lines);

  // Bounded by the engine's max bytes and the process-wide budget.  A
  // recording that cannot store keeps only the prefix the body scan reads,
  // the first 64 KiB of it outside the budget.
  void AddBody(const char* data, size_t size);
  // The server's word that the body ended: a report of a body that never
  // ended reads as incomplete.
  void set_body_ended() { body_ended_ = true; }
  // Whether a baseline was set and the final view has not been noted yet.
  bool needs_final_headers() const {
    return has_baseline_ && !has_final_lines_;
  }

  // Classifies both views and stores, or removes a refused entry, as the
  // library and the rules allow.  `aborted` is the server's word that the
  // client went away; nothing is stored then.  Blocking work goes through
  // the port given to StartRecording.
  void Finish(bool aborted);

  bool budget_refused() const { return budget_refused_; }

 private:
  friend class DaemonHtmlEngine;
  DaemonHtmlRecording(DaemonHtmlEngine* engine,
                      const DaemonHtmlRequestFacts& facts, DaemonHtmlPort* port,
                      bool may_store);
  void ReleaseBudget();

  DaemonHtmlEngine* engine_;
  DaemonHtmlRequestFacts facts_;
  DaemonHtmlPort* port_;
  bool may_store_;
  int status_ = 0;
  DaemonHtmlHeaderLines origin_;
  bool origin_sent_caching_line_ = false;
  DaemonHtmlHeaderLines baseline_;
  bool has_baseline_ = false;
  DaemonHtmlHeaderLines module_;
  DaemonHtmlHeaderLines store_lines_;
  bool has_store_lines_ = false;
  DaemonHtmlHeaderLines final_lines_;
  bool has_final_lines_ = false;
  GoogleString body_;
  uint64 body_bytes_ = 0;
  int64 reserved_ = 0;
  bool budget_refused_ = false;
  bool over_size_ = false;
  bool body_ended_ = false;
  bool finished_ = false;
  // With C API 1.15: the request's cookie class decides HAS_COOKIE (only a
  // blocking cookie sets it), and the ignore-listed cookies (name, value)
  // are what the echo check looks for in the page before it is stored.
  bool cookie_classified_ = false;
  bool blocking_cookie_ = false;
  std::vector<std::pair<GoogleString, GoogleString>> ignorable_cookies_;
  // A recording that only reports keeps the body's prefix alone, so the echo
  // check reads the body as it arrives: the report refuses what a store
  // would.
  DaemonHtmlCookieEchoScan echo_scan_;
  // With C API 1.15: the stamp the stored page records, bound to the
  // request's target (DaemonHtmlBoundPolicyStamp).
  uint64 request_stamp_ = 0;
  // The lifetime this request's page is stored with when the origin sent no
  // caching line (DaemonHtmlEngine::FillFor), or 0: the path's
  // DaemonHtmlCachePolicy default-max-age (rule_fill_), else
  // DaemonHtmlCacheAgentDefaultMaxAge under the scope resolved for the
  // path.  Decided when the recording starts.
  uint32_t fill_s_ = 0;
  bool rule_fill_ = false;
};

// One serve, split for a server that must not block its event thread
// (DaemonHtmlEngine::PrepareServe and FinishServe): what PrepareServe
// decided, the reads it asks for, and what FinishServe needs to decide.
// Move-only; owns the read results until it is finished or dropped (a
// dropped one, say for a client that went away, frees them and decides
// nothing).  The engine must outlive it.
class DaemonHtmlPendingServe {
 public:
  DaemonHtmlPendingServe();
  ~DaemonHtmlPendingServe();
  DaemonHtmlPendingServe(DaemonHtmlPendingServe&&) noexcept;
  DaemonHtmlPendingServe& operator=(DaemonHtmlPendingServe&&) noexcept;
  DaemonHtmlPendingServe(const DaemonHtmlPendingServe&) = delete;
  DaemonHtmlPendingServe& operator=(const DaemonHtmlPendingServe&) = delete;

  // Whether Read must run before FinishServe.  False when PrepareServe
  // already decided (a fall-through it returns at once, with no read).
  bool needs_read() const;
  // The blocking volume reads.  May run on any thread, at most once, and
  // must have returned before FinishServe is called.  While it runs on
  // another thread the pending serve must be neither finished nor destroyed
  // (a client that went away included: drop it once the read returned), and
  // the engine and the port must outlive it.
  void Read();

 private:
  friend class DaemonHtmlEngine;
  struct State;
  std::unique_ptr<State> state_;
};

class DaemonHtmlEngine : public DaemonHtmlPurgeObserver,
                         public DaemonHtmlBreakerControl {
 public:
  using PendingServe = DaemonHtmlPendingServe;

  struct Config {
    DaemonHtmlMode mode = DaemonHtmlMode::kOff;
    // Set only by a port that runs a serving configuration report-only
    // (NewDaemonHtmlEngineForPort): the DaemonHtmlCache mode and
    // AgentOptimize as configured.  They never change what is stored or
    // served; they only let the engine name what is missing
    // (daemon_html_serve_gaps.h).
    DaemonHtmlMode configured_mode = DaemonHtmlMode::kOff;
    bool configured_agent_optimize = false;
    // DaemonHtmlMaxBytes: the largest body recorded.
    int64 max_bytes = 2 << 20;
    // AgentOptimize at the server's own scope.  A location or directory
    // below it narrows it per request (DaemonHtmlRequestFacts::
    // agent_optimize); it never turns serving on where this is off.
    bool agent_optimize = false;
    // The serve-cached-html settings (FillDaemonHtmlServeSettings).
    // DaemonHtmlCacheServeScope: kPsHtmlServeScopeAgents or ...All.
    int serve_scope = 0;
    // DaemonHtmlCacheMaxAge: 0 = no cap; it only shortens the origin's
    // lifetime, and only on the HTML path.
    uint32_t max_age_s = 3600;
    // DaemonHtmlCacheAgentDefaultMaxAge: 0 = off.  The lifetime a page is
    // stored with when the origin sent no caching line at all
    // (DaemonHtmlIsCachingLine, including one the server hid, as the
    // origin sent it and in both views; see AgentDefaultLifetime), with or
    // without a validator (ETag, Last-Modified), for an
    // anonymous request, in a configuration that serves under the agents
    // scope with the C API 1.15 set.  Capped by max_age_s.  Such a page is
    // recorded under its own stamp (DaemonHtmlAgentDefaultStamp), which only
    // a lookup under the agents scope sends, so it is never answered under
    // the scope all, nor after the value changes.  Every other refusal
    // still applies.
    uint32_t agent_default_max_age_s = 0;
    // DaemonHtmlCacheGrace: seconds, or -1 (auto, the default): 3600 under
    // the agents scope, 0 under the scope all.  Auto gives an entry stored
    // under agent_default_max_age_s no grace; an explicit value applies to
    // every entry.  Applies only under serve-cached-html (see
    // markdown_grace_when_serving for IIS): in every other mode grace_s 0
    // is sent and no stale entry is removed on a revoking answer.  Sent
    // only to a library with the C API 1.18 set, which never serves past
    // max_age_s (a hard ceiling) nor past the origin's
    // stale-while-revalidate, and refuses grace for the entries and
    // requests it must; without the set only fresh entries are answered.
    int64 grace_s = -1;
    // IIS: the port answers no HTML from the store, only Markdown copies,
    // and grace_s applies to them in either serving mode (serve-variants
    // or serve-cached-html), as do the stale removals.  Apache and nginx
    // leave it false: grace there is for serve-cached-html only.
    bool markdown_grace_when_serving = false;
    // DaemonHtmlCacheCredentialed: kPsHtmlCredentialedAnonymousOnly or
    // ...ExplicitPublic.
    int credentialed = 0;
    // DaemonHtmlCacheIgnoreCookies (the built-in list of analytics cookies),
    // and the DaemonHtmlCacheIgnoreCookie additions.  Applied with a library
    // that publishes C API 1.15: a request whose every cookie is ignorable
    // counts as anonymous.  Below 1.15 every cookie counts as a cookie.
    bool ignore_cookies = true;
    std::vector<GoogleString> ignore_cookie;
    // The stamp of the credentialed policy (ApplyPolicySettings), written
    // into every stored page's header block and sent as the request's
    // policy_stamp; 0 = none (a library below 1.15).
    uint64_t policy_stamp = 0;
    // The names this vhost's configuration lists.
    ConfiguredHostNames host_names;
    // This vhost's site id.
    GoogleString site;
    // Every site configured on this engine's cache path, from the
    // configuration (not from the engines created so far): the global purge
    // epoch is written for each of them.  Empty means `site` alone.
    std::vector<GoogleString> epoch_sites;
    // DaemonHtmlCachePolicy (FillDaemonHtmlPathRules): the virtual host's
    // rules, first match decides.  With any rule, a path that is not in
    // canonical form is kept out of the cache too (rule_noncanonical).  A
    // rule's grace= and scope= replace grace_s and serve_scope for the
    // paths it matches (ResolvePagePolicy); every read of either goes
    // through the request's resolved values.  A rule's default-max-age=
    // replaces agent_default_max_age_s there (FillFor): a page stored with
    // it records DaemonHtmlRuleFillStamp, and is answered under the scope
    // all only when the rule itself says scope=all (EntryServeScope).
    std::vector<DaemonHtmlPathRule> path_rules;
    // The first refused DaemonHtmlCachePolicy line and its reason, or empty
    // (RewriteOptions::daemon_html_cache_policy_refused).  When set, the
    // engine runs report-only whatever `mode` says, and names the gap
    // policy_rule_refused: the rules in force are not the ones written.
    GoogleString policy_rule_refused;
  };

  struct Deps {
    DaemonHtmlSubstrate substrate;
    const DaemonHtmlPurgeSource* purge_source = nullptr;
    Statistics* statistics = nullptr;
    Timer* timer = nullptr;
    MessageHandler* handler = nullptr;
    // One per process (ProcessDaemonHealNotifyLimiter); keyed here on the
    // URL and whether the request asked for the Markdown copy.
    DaemonHealNotifyLimiter* limiter = nullptr;
    DaemonHtmlByteBudget* budget = nullptr;
    // Runs the admin path's and the ticks' volume I/O; inline when null.
    DaemonHtmlBlockingRunner* runner = nullptr;
    // The grace window's refresh tokens: one per process
    // (ProcessDaemonHtmlGraceLeak); the engine's own when null.
    DaemonHtmlGraceLeak* grace_leak = nullptr;
    // The compress demands sent; the process's own when null.
    DaemonMarkdownCompressDemands* compress_demands = nullptr;
    // Pages stored at or before this time are not used: they may name files
    // with an integrity hash that the server no longer knows about
    // (IntegrityPins::created_ms).
    int64 integrity_pins_created_ms = 0;
    // The decision log goes to <log_dir>/daemon-html/; none when empty.
    GoogleString log_dir;
    // Tests only: the store of the breaker's record, given its path (empty
    // without a volume path); the record file itself when null.
    std::function<std::unique_ptr<DaemonHtmlTripStore>(const GoogleString&)>
        trip_store_factory;
  };

  // Points inside a commit, for tests that interleave a purge.
  class TestHooks {
   public:
    virtual ~TestHooks() = default;
    virtual void AtPoint(const char* point) = 0;  // after_commit, after_recheck
  };

  // The engine's counters are registered by RewriteStats::InitStats
  // (kDaemonHtmlEngineCounters, kDaemonMarkdownFallthroughReasons).

  // Reads the four serving conditions, the site's purge epoch and the purge
  // state, and writes the epoch when that state is newer than what this
  // process wrote.  Logs only what the configuration itself leaves missing
  // (NoteConfiguredGaps); the first HTML response or tick logs the rest.
  DaemonHtmlEngine(Config config, Deps deps);
  ~DaemonHtmlEngine() override;

  // Configuration load, run by every port before it creates the engine:
  // checks each ignore-list addition with the library's guard
  // (ps_html_ignore_cookie_guard), keeps the additions as a sorted set, and
  // computes config->policy_stamp (ps_html_policy_stamp).  False, with
  // *error naming the addition, when the guard refuses one or the stamp
  // cannot be computed: the port must not store or serve with this
  // configuration.  With a library below 1.15 the settings have no effect:
  // true, and the stamp stays 0.
  static bool ApplyPolicySettings(const DaemonAbi& abi, Config* config,
                                  GoogleString* error);

  DaemonHtmlEngine(const DaemonHtmlEngine&) = delete;
  DaemonHtmlEngine& operator=(const DaemonHtmlEngine&) = delete;

  // A recording for an HTML response, or nullptr when there is nothing the
  // engine may do with it: mode off, a request the cache answered
  // (facts.served_from_cache: refused and counted as daemon_html_hit_recorded,
  // which must stay 0), or no library that can classify (then
  // `*unavailable` is set, when given; the port counts it with
  // CountUnavailable once it knows it handles the response).  While the
  // engine stores, a request it may not store for gets nullptr too: a URL
  // disagreement, a host the site does not list, no site.  Otherwise
  // (report-only) every response is recorded and reported.  `port` must
  // outlive the recording; with a null port nothing is ever stored, as there
  // is nowhere to run the blocking work, and the recording only reports.
  std::unique_ptr<DaemonHtmlRecording> StartRecording(
      const DaemonHtmlRequestFacts& facts, DaemonHtmlPort* port,
      bool* unavailable = nullptr);

  // An HTML response the report covers that no installed library could
  // classify (daemon_html_unavailable).
  void CountUnavailable();

  // The serve: a fall-through, a Markdown answer the port has been asked to
  // emit (kFinal), or, in serve-cached-html, the stored page the port has
  // been asked to replay through its rewriter (kAsOrigin).  Reads the volume
  // only past the serve gate and the request policy, and, under scope
  // `agents`, never for a request that neither prefers Markdown nor comes
  // from a known agent (one in kShadowSampleEvery such requests is read and
  // classified as scope `all` to measure, and still falls through).  The
  // reads run inline: PrepareServe, Read and FinishServe in one call.
  DaemonHtmlServeResult Serve(const DaemonHtmlRequestFacts& facts,
                              DaemonHtmlPort* port);
  // Serve, split (nginx): PrepareServe runs the gates and the request policy
  // and returns either a decided fall-through or a pending read; the port
  // runs PendingServe::Read off its event thread and then FinishServe on it,
  // which classifies, fences against purges and judges freshness at the time
  // it runs, and asks the port to emit.  `port` must outlive the pending
  // serve.
  PendingServe PrepareServe(const DaemonHtmlRequestFacts& facts,
                            DaemonHtmlPort* port);
  DaemonHtmlServeResult FinishServe(PendingServe pending);
  // One pre-gated request in this many is read and classified as scope
  // `all`, counted (daemon_html_shadow_sampled, daemon_html_would_serve_html
  // or daemon_html_would_fallthrough_<reason>) and still falls through.
  static constexpr uint64 kShadowSampleEvery = 16;
  // A server that reads off its event thread (nginx) could not queue a
  // pending serve's reads: the request goes to the origin as a fall-through
  // with reason serve_queue_full (daemon_html_fallthrough_serve_queue_full),
  // and the pending serve is dropped unread.  A Markdown request among them
  // is counted in daemon_markdown_unconditional_excluded when unconditional.
  void NoteServeQueueFull(PendingServe pending);
  // Runs on the reading thread at the start of every serve's volume reads
  // (PendingServe::Read, and an inline read in FinishServe), for a port that
  // proves where its reads run (nginx: never on the event thread).  Set
  // once, before the engine serves.
  void set_serve_read_observer(std::function<void()> observer) {
    serve_read_observer_ = std::move(observer);
  }

  // The response to an unsafe request (any method but GET, HEAD, OPTIONS and
  // TRACE, as the library's ps_html_unsafe_method_invalidates decides with
  // the final status): fences the request target's key, and up to
  // kUnsafeTargetsMax same-host targets its Location and Content-Location
  // lines name, in this process at once (DaemonHtmlPurgeOracle::
  // NoteUnsafeInvalidation), then removes each from the volume through the
  // port's blocking runner.  A main request on an exactly configured host
  // whose URL the server and this module agree on, in serve-variants or a
  // later mode, with C API 1.15; nothing otherwise.  Ports call it once the
  // final status and those lines are known, before the body leaves.
  void OnUnsafeRequest(const DaemonHtmlRequestFacts& facts, int status,
                       const std::vector<GoogleString>& location,
                       const std::vector<GoogleString>& content_location,
                       DaemonHtmlPort* port);
  static constexpr size_t kUnsafeTargetsMax = 2;

  // DaemonHtmlPurgeObserver: removes the URL's entry, or writes the epoch
  // for a global purge, before `done` is called.
  void OnAdminPurge(StringPiece url, bool global, int64 now_ms,
                    Done done) override;
  // Whether OnAdminPurge removes and writes anything: the engine is bound and
  // configured to serve variants or more.
  bool RemovesOnAdminPurge() const;

  // The purge-poll tick: re-reads the serving conditions (logging a
  // change) and writes the epoch when the observed purge state advanced.
  void OnPurgePollTick();
  // The statistics tick: as above for the purge state, re-reads the site's
  // epoch, and counts keys whose header block stayed unpaired for longer
  // than their lifetime.
  void OnStatisticsTick();

  // THE CIRCUIT BREAKER (daemon_html_breaker.h).  The first local move of an
  // invariant counter trips this site: the content class to report-only,
  // the hit-path class to serve-variants, in this process at once and, once
  // written to the record beside the volume, in every process at its next
  // breaker tick.  The record is read at creation and on each breaker tick.
  //
  // Whether a breaker tick is due: at most every
  // BreakerTickIntervalMs(cache_flush_poll_interval_sec), claimed by one
  // caller at a time (no I/O).  The port then runs OnBreakerTick, on a thread that
  // may block.  Ports ask on every request that reaches their tick, while
  // the configured mode is serve-variants or later, whatever the trip has
  // lowered the mode to.
  bool BreakerTickDue(int64 cache_flush_poll_interval_sec);
  // min(max(1, poll_s), 5) seconds: never more than 5 s, whatever the
  // purge-poll setting.
  static int64 BreakerTickIntervalMs(int64 cache_flush_poll_interval_sec);
  // The tick: writes a waiting trip of this process, reads the record and
  // adopts it; adopting a new generation or leaving report-only re-reads
  // the site's purge epoch first.
  void OnBreakerTick();
  // For a port that runs OnBreakerTick off its event thread (nginx): before
  // each serve decision, when the last tick or peek is older than one
  // breaker tick for `cache_flush_poll_interval_sec`, the record is read
  // without waiting (DaemonHtmlBreaker::PeekRaise), which can only raise
  // the trip; when that read tells nothing, the request is not answered
  // from the cache.  Off by default (the port ticks inline).
  void set_breaker_peek_before_serve(int64 cache_flush_poll_interval_sec);
  // With set_breaker_peek_before_serve: reads the record without waiting
  // when the last read is a tick old, and says whether the state is recent
  // enough to decide a request on.  The port calls it on its tick path
  // before it posts OnBreakerTick (so the two never contend for the
  // record), and the serve decision calls it again only if still stale.
  // True when the peek is off.  When given, *needs_tick says whether the
  // read told nothing because the record is of another generation (a
  // re-arm), which only OnBreakerTick can adopt.
  bool RefreshBreakerBeforeServe(bool* needs_tick = nullptr);
  // DaemonHtmlBreakerControl.  A content-class re-arm purges the site
  // first (its purge epoch, as a global purge writes it).
  DaemonHtmlBreakerStatus BreakerStatus() const override;
  const char* BreakerModeName() const override;
  void RearmBreaker(uint64 generation, int64 trip_time_s,
                    RearmDone done) override;
  DaemonHtmlBreaker* breaker() { return breaker_.get(); }

  // For the port: enforcing the Markdown header set found a
  // Content-Encoding or Content-Range line it had to keep so the body stays
  // parseable (a compressor that ignored the no-compress mark).  Counted as
  // daemon_markdown_transport_conflict, which must stay 0.
  void NoteTransportConflict();

  // Whether the engine stores and serves now: never below C API 1.15
  // (Serve15SetMissing), as read with the serving conditions.
  bool serving() const;
  // What keeps agent serving off, as read with the serving conditions
  // (daemon_html_serve_gaps.h): one bit per missing piece, each also a
  // daemon_html_serve_gap_<code> gauge: the time (Unix seconds) a virtual
  // host was last seen with that gap.
  DaemonHtmlServeGaps serve_gaps() const;
  // The mode the engine runs: the configured one, except that
  // serve-cached-html reads as serve-variants while the library lacks the
  // 1.15 set (DaemonAbi::HasHtmlServe15Set), read with the other serving
  // conditions, so the library is never sent the serve-cached-html mode
  // then, and that a tripped breaker caps it (serve-variants for the
  // hit-path class, report-only for the content class).  Below 1.15
  // nothing is stored or served in any mode (Serve15SetMissing).  The
  // binding is fixed when the library is loaded, so in a server that part
  // changes only with a server restart.
  DaemonHtmlMode effective_mode() const;
  const Config& config() const { return config_; }
  // The agent class counters, resolved once for this engine's statistics;
  // the port counts each request's class with them.
  const DaemonHtmlAgentClassCounters& agent_class_counters() const {
    return agent_class_counters_;
  }

  void set_test_hooks(TestHooks* hooks) { test_hooks_ = hooks; }
  // Tests only (no directive, option or environment variable reaches it):
  // the request-credential skip before any read is turned off, so the
  // refusal at emit can be reached.  The credentials are still classified.
  void set_credential_skip_disabled_for_testing(bool v) {
    credential_skip_disabled_ = v;
  }
  DaemonHtmlPurgeOracle* oracle() { return &oracle_; }

  // Test equipment, for the live circuit-breaker rows: while the file `path`
  // names exists, a stored page's header block reads as if it also carried a
  // kDaemonHtmlPlantedForbiddenLineName line, one a stored page is never
  // answered with.  The hit is refused before anything is emitted (the line never
  // reaches a client), counted as daemon_html_hit_forbidden_header, and
  // trips the site's circuit breaker to report-only.  Nothing else changes.
  // A port sets it once, from kDaemonHtmlPlantedForbiddenLineEnv, before the
  // engine serves; setting a non-empty path logs one error line.  The
  // optimizer library never stores such a line, so without this a live row
  // cannot reach the check.
  void SetPlantedForbiddenLineFileForTesting(const GoogleString& path);

 private:
  friend class DaemonHtmlRecording;
  friend class DaemonHtmlPendingServe;
  friend struct DaemonHtmlPendingServe::State;
  struct Counters;
  struct StoreVerdict;
  struct RequestPolicy;

  // What the DaemonHtmlCachePolicy rules say about one request's path.
  struct PagePolicy {
    // The index of the rule that matched, or -1, and its id.
    int rule = -1;
    uint32_t rule_id = 0;
    // "rule_off" or "rule_noncanonical" when the path is kept out of the
    // HTML cache, nullptr otherwise.
    const char* off_reason = nullptr;
    // The serve scope (kPsHtmlServeScope*) and the grace (seconds, or -1
    // for auto, resolved against serve_scope) for this path: the matched
    // rule's grace= and scope=, else the virtual host's.  A rule that sets
    // scope=all on a virtual host whose scope is agents widens the
    // audience, and does not inherit the virtual host's explicit grace:
    // its grace is its own grace=, else auto (0 under all).
    int serve_scope = 0;
    int64 grace_s = -1;
    // The matched rule itself says scope=all.
    bool rule_says_all = false;
    // The matched rule's default-max-age: seconds, 0 (no lifetime filled on
    // this path, the agent default's included), or -1 when the rule has
    // none (the agent default applies, under serve_scope).
    int64 fill_s = -1;
    // The matched rule has default-max-age=, grace= or scope=, which this
    // path does not get: it holds ";" or "\\"
    // (DaemonHtmlPathRulePositiveApplies).
    bool positive_ignored = false;
  };
  // Memoized per thread for the last path this engine resolved, so the
  // lookup, the store and each decision line of one request match once.
  PagePolicy ResolvePagePolicy(const GoogleString& path) const;
  PagePolicy MatchPagePolicy(StringPiece path) const;
  // The policy of a path no rule matches: the virtual host's values.
  PagePolicy VhostPagePolicy() const;
  // The policy of a path rule `index` matches; `positive` false for a path
  // whose rule may only keep it out (DaemonHtmlPathRulePositiveApplies).
  PagePolicy RulePagePolicy(int index, bool positive) const;
  // Tells the port, for its access log, which rule matched (none: nothing).
  static void NoteRule(const PagePolicy& page, DaemonHtmlPort* port);
  // Counts and logs a store an off rule (or a non-canonical path) refused.
  void NoteRuleRefused(const DaemonHtmlRequestFacts& facts,
                       const PagePolicy& page, const char* mode);
  // Removes the page stored for a path the rules now keep out (`reason`
  // rule_off or rule_noncanonical), at a clean GET: the gates of
  // MaybeRemoveOnRefusal, at most once a minute per key.
  void RemoveForRule(const DaemonHtmlRequestFacts& facts, const char* reason,
                     DaemonHtmlPort* port);
  // The decision line's `rule` value for a request path: the rule that
  // matched, only for a library whose grammar has the key; else empty.
  GoogleString RuleLogField(const GoogleString& path) const;
  // A plain GET nothing about the client changes the answer of: the only
  // request whose response removes a stored page.
  static bool CleanRequestForRemoval(const DaemonHtmlRequestFacts& facts);

  // The credentialed policy, the request guard and the cookie classes of one
  // request (C API 1.15 only; see RequestPolicy).
  void EvaluateRequestPolicy(const DaemonHtmlRequestFacts& facts,
                             RequestPolicy* out);
  // Counts and logs a request the policy refused before any read.
  void NoteRequestRefused(const DaemonHtmlRequestFacts& facts,
                          const RequestPolicy& policy,
                          const GoogleString& reason,
                          const GoogleString& detail, const char* mode);
  // A response the request policy refused at the store, before it was
  // recorded: evaluated and refused, as a library refusal is.
  void NoteEvaluatedRefused();
  // Why the engine does not evaluate this request as an internal request
  // or by its target binding (DaemonHtmlRequestFacts::internal,
  // front_controller_hop, target_required), or nullptr: the cause, which
  // the decision line carries in its detail.
  const char* BindingRefusal(const DaemonHtmlRequestFacts& facts) const;
  // Counts (daemon_html_internal_refused) and logs one such refusal: once,
  // when its response would otherwise be stored (the store decision); the
  // lookup refuses without counting, so a HEAD, a 304, a response that is
  // not a 200 HTML page and a subrequest are refused but not counted.
  void NoteInternalRefused(const DaemonHtmlRequestFacts& facts,
                           const char* cause);
  // A configuration that serves (serve-variants or serve-cached-html) with a
  // library that binds the HTML serve set but not the C API 1.15 set:
  // nothing can bind a stored page to its target or check its record, so
  // on every server the vhost runs report-only.  Counted per request
  // (daemon_html_serve_cached_html_unavailable for serve-cached-html,
  // daemon_html_serve_unavailable for serve-variants) and logged once per
  // state (NoteServe15Unavailable).
  bool Serve15SetMissing() const;
  void NoteServe15SetMissing();
  // Logs once per vhost that a request carried an X-Original-URL (the header
  // IIS URL Rewrite adds to a rewritten request) other than its target.
  void NoteRewrittenUrlRefused();

  // The cache key of a request: scheme://host[:port]path, the host
  // lowercased and a default port dropped; and that host.
  static void CacheKey(const DaemonHtmlRequestFacts& facts, GoogleString* url,
                       GoogleString* hostname);

  // The volume handle for one operation (Substrate::cache_source).
  void* Cache() const;

  // The serving conditions: every missing piece is collected
  // (EvaluateDaemonHtmlServe), and, when `log_change`, a change of state
  // logs one line per piece, never one per request.
  void ReadConditions(bool log_change);
  // The library and worker gaps a line names now: all but the missing 1.15
  // set of a serving configuration, which NoteServe15Unavailable names.
  DaemonHtmlServeGaps LoggedRuntimeGaps(DaemonHtmlServeGaps gaps) const;
  void LogRuntimeGaps(DaemonHtmlServeGaps gaps, bool policy_unstamped) const;
  // Once, when the engine is built: the gaps of the configuration itself
  // (AgentOptimize off with a serve mode; report-only with AgentOptimize
  // on, at info level), and, for a port that runs a serving configuration
  // report-only, the library's.
  void NoteConfiguredGaps();
  // The daemon_html_serve_gap_<code> gauges: the time (Unix seconds) a
  // virtual host was last seen with each gap.  Set at each reading of the
  // serving conditions and, at most every kServeGapRestampMs, from the
  // request path and the statistics tick; never written at teardown.
  void SetServeGapStatistics(DaemonHtmlServeGaps gaps);
  void RefreshServeGapStamps();
  static constexpr int64 kServeGapRestampMs = 30 * 1000;
  // Logs the not-serving reason once per state.  `no_cache_reason`, when
  // set, is the reason to log while the serving conditions hold but no
  // volume handle is to be had; without one, nothing is logged while the
  // conditions hold.
  void NoteUnavailable(const char* no_cache_reason = nullptr);
  // The 1.15 set: read with the serving conditions, and its absence logged
  // once per state for a configuration that serves (Serve15SetMissing).
  void ReadServe15Condition(bool log_change);
  void NoteServe15Unavailable();
  // Logs once per vhost that a request carried an X-Forwarded-Proto that is
  // not the scheme this module keys on.
  void NoteForwardedProtoMismatch();
  // The mode name a decision line carries for a store or serve.
  const char* ServeModeName() const;
  void ObservePurgeState();
  void WriteEpoch(void* cache, uint64 epoch_s, bool* all_ok);
  // Whether the read succeeded (false too with no volume or set to read it
  // with; then the fence is unchanged).
  bool ReadSiteEpoch();
  // Logs a failed purge-epoch read or write as a warning, at most once per
  // kEpochFailureLogIntervalMs for that operation (`logged_ms` is when the
  // operation last logged).  Thread-safe.
  void NoteEpochFailure(std::atomic<int64>* logged_ms, const char* operation,
                        const GoogleString& site, const GoogleString& error);

  // The two views and the store path.
  void FinishRecording(DaemonHtmlRecording* recording, bool aborted);
  bool Classify(const DaemonHtmlRecording& r, const DaemonHtmlHeaderLines& view,
                int mode, bool body_complete, StoreVerdict* out);
  // The lifetime DaemonHtmlCacheAgentDefaultMaxAge gives a page whose path
  // resolves to `serve_scope` (PagePolicy::serve_scope), capped by
  // DaemonHtmlCacheMaxAge; 0 when it gives none (off, a resolved scope
  // other than agents, no C API 1.15 set or no policy stamp).
  uint32_t AgentDefaultLifetime(int serve_scope) const;
  // The lifetime a page of a path a rule's default-max-age=`fill_s` covers
  // is stored with: capped by DaemonHtmlCacheMaxAge; 0 when it gives none
  // (fill_s 0, a configuration that does not serve or has AgentOptimize
  // off, no C API 1.15 set or no policy stamp).  No scope is required: the
  // scope a lookup sends for such a page is decided per entry
  // (EntryServeScope).
  uint32_t RuleFillLifetime(int64 fill_s) const;
  // The lifetime a page whose path resolves to `page` is stored with when
  // the origin sent no caching line, and whether it is a rule's: the rule's
  // default-max-age when it has one (0 included), else the agent default.
  struct Fill {
    uint32_t seconds = 0;
    bool rule = false;
  };
  Fill FillFor(const PagePolicy& page) const;
  // Logs once, from the constructor, that DaemonHtmlCacheAgentDefaultMaxAge
  // is set but gives no lifetime here, and why.
  void NoteAgentDefaultIgnored() const;
  // Whether `verdict` (of `r`'s view) is one the fill lifetime (a rule's
  // default-max-age, or the agent default) lifts: no_lifetime, or a store
  // with no lifetime kept for the validators alone
  // (StoreVerdict::validators_only), with no caching line in the view or in
  // the origin's lines, for an anonymous request evaluated under the 1.15
  // request policy.
  bool FillLifts(const DaemonHtmlRecording& r,
                 const StoreVerdict& verdict) const;
  // Classifies `view` again with the fill lifetime stated, into `out`
  // (agent_default or rule_fill set), keeping `plain`'s Cache-Control bits:
  // the stored entry records the lifetime, never a directive the origin did
  // not send, and the stored header block is the view itself.  False, with
  // `out` untouched, when the call fails.
  bool ClassifyWithFill(const DaemonHtmlRecording& r,
                        const DaemonHtmlHeaderLines& view, int mode,
                        bool body_complete, const StoreVerdict& plain,
                        StoreVerdict* out);
  // What a stored entry is to a lookup with this policy, by the stamp it
  // records: one the origin gave its lifetime (or one this lookup cannot
  // match), one stored with the path's rule's default-max-age, or one
  // stored with the agent default.
  enum class EntryKind { kOwn, kRuleFill, kAgentDefault };
  // What one lookup knows of the entry it found, computed once per lookup
  // (MatchEntry) and read by every step that depends on it, so a lookup
  // derives a fill stamp at most once.
  struct EntryMatch {
    EntryKind kind = EntryKind::kOwn;
    // The stamp the lookup sends: the request's own (RequestPolicy::stamp);
    // the rule-fill stamp when the entry records it and the path's rule
    // fills the same lifetime today; the agent-default stamp when the entry
    // records it and the agent default applies to the path (a resolved
    // agents scope, no default-max-age of the rule's) with the same
    // lifetime.
    uint64 stamp = 0;
    // The request's own stamp, which the shadow sample always sends.
    uint64 own = 0;
    // An agent-default entry on a path whose rule says scope=all, where it
    // is a policy_mismatch by its stamp (EntryServeScope).
    bool agent_default_under_rule_all = false;
  };
  EntryMatch MatchEntry(const RequestPolicy& policy,
                        const PsHtmlStoredFacts& stored) const;
  // The stamp a lookup sends for the entry it matched, but always the
  // request's own for the shadow sample, which asks what the scope all
  // would answer.
  static uint64 ServeStamp(const EntryMatch& match, bool shadow) {
    return shadow ? match.own : match.stamp;
  }
  // The serve scope a lookup sends for the entry it matched.  A rule-filled
  // entry: all only when the path's rule itself says scope=all, else agents
  // (this is the control: its stamp is offered under any resolved scope).
  // An agent-default entry on a path whose rule says scope=all: agents (a
  // second barrier: its stamp is offered only under a resolved agents
  // scope, so it is a policy_mismatch there).  Any other: the path's
  // resolved scope.
  static int EntryServeScope(const RequestPolicy& policy,
                             const EntryMatch& match);
  // Whether a lookup in this mode may be sent a grace window: one under
  // serve-cached-html, or any serving lookup with
  // Config::markdown_grace_when_serving (IIS).
  bool GraceAppliesTo(bool cached_html) const;
  // The grace window a lookup sends for the entry it matched (the path's
  // resolved grace, GraceCeilingFor): 0 without the C API 1.18 set, for a
  // lookup GraceAppliesTo refuses, for the shadow sample, and, under auto,
  // for an entry stored with a fill lifetime (a rule's default-max-age or
  // the agent default).
  uint32_t GraceFor(const RequestPolicy& policy, const EntryMatch& match,
                    bool shadow, bool cached_html) const;
  // The grace window a path with this policy may be sent: its resolved
  // grace (auto: 3600 under a resolved agents scope, 0 under all), capped
  // at the option's limit; 0 without the C API 1.18 set, and 0 unless the
  // configured mode is serve-cached-html (or a serving mode, with
  // Config::markdown_grace_when_serving).
  uint32_t GraceCeilingFor(const PagePolicy& page) const;
  // The longest grace window any entry of this vhost is sent: the largest
  // GraceCeilingFor over the virtual host's own values and every rule's,
  // auto included under the rule's own scope.  The unsafe-method fence and
  // stale revocation use it.  Computed once, in the constructor: the
  // configuration and the rules do not change after it.
  uint32_t MaxGraceS() const { return max_grace_s_; }
  uint32_t ComputeMaxGraceS() const;
  // Counts why a lookup that found an entry past its lifetime got no grace
  // (daemon_html_grace_vetoed_<cause>), when grace was asked for.
  void CountGraceVeto(const DaemonHtmlRequestFacts& facts,
                      const RequestPolicy& policy,
                      const PsHtmlStoredFacts& stored, const EntryMatch& match,
                      uint32_t grace_s);
  // The report of one recording: the counters, and a decision line.
  void Report(const DaemonHtmlRecording& r, const StoreVerdict& verdict,
              bool classified, const DaemonHtmlHeaderLines& store_view,
              const DaemonHtmlHeaderLines& final_view, bool serve_line);
  // Queues one decision line (absent values left out).  `request_path` is a
  // thread a server's message handler may be called from.
  void QueueLine(const std::vector<std::pair<const char*, GoogleString>>& f,
                 const GoogleString& dedup_key, int64 now_ms,
                 bool request_path);
  void LogServeSide(const char* action, const GoogleString& reason,
                    const GoogleString& host, const GoogleString& path,
                    int status, uint64 size, uint32 lifetime_s,
                    const char* variant, int64 age_s,
                    // nullptr: the mode that runs (ServeModeName).
                    const char* mode = nullptr,
                    // The name a refusal is about (a cookie or a request
                    // header, never a value); written from C API 1.15.
                    const GoogleString& detail = GoogleString(),
                    // A served page's agent class and scope (C API 1.15);
                    // -1: none.
                    int agent_class = -1, int serve_scope = -1);
  // `request_stamp`: the stamp the entry records (RequestPolicy::stamp; 0
  // below C API 1.15).
  void Commit(const DaemonHtmlRequestFacts& facts, const GoogleString& url,
              const GoogleString& hostname, const StoreVerdict& verdict,
              const DaemonHtmlHeaderLines& store_view,
              const std::vector<GoogleString>& age_lines,
              const GoogleString& body, bool agent_request,
              uint64 request_stamp);
  void MaybeRemoveOnRefusal(const DaemonHtmlRequestFacts& facts,
                            const GoogleString& url,
                            const GoogleString& hostname, int status,
                            const StoreVerdict& store,
                            const StoreVerdict& final_view,
                            DaemonHtmlPort* port);
  bool RecentlyRemoved(const GoogleString& key, int64 now_s);
  void NoteRemoved(const GoogleString& key, int64 now_s);
  void ForgetRemoved(const GoogleString& key);
  void TrackUnpaired(const GoogleString& url, const GoogleString& hostname,
                     const GoogleString& scheme);
  void Notify(const DaemonHtmlRequestFacts& facts, const GoogleString& url,
              const GoogleString& hostname, bool agent_request);
  // Asks the worker, once per key, to write the coded copies of the page's
  // Markdown copy (1.16).
  void DemandCompress(const DaemonHtmlRequestFacts& facts,
                      const GoogleString& url, const GoogleString& hostname);
  // A Markdown request's fall-through: counted under
  // daemon_markdown_fallthrough_<reason> and, for an unconditional request,
  // in its bucket (CountUnconditional).  `page` says what was read.  `busy`:
  // a read that failed as busy is the cause, counted under
  // daemon_markdown_fallthrough_busy instead.
  void CountFallThrough(
      const DaemonHtmlRequestFacts& facts, const GoogleString& reason,
      const DaemonMarkdownBucketFacts& page = DaemonMarkdownBucketFacts(),
      bool busy = false);
  // An unconditional Markdown request (a GET with neither If-None-Match nor
  // If-Modified-Since) counted in the bucket daemon_markdown_reasons.h gives
  // `reason`; one without a row in daemon_markdown_unconditional_unmapped,
  // logged once per name.  Anything else counts nothing.
  void CountUnconditional(const DaemonHtmlRequestFacts& facts,
                          const GoogleString& reason,
                          const DaemonMarkdownBucketFacts& page);
  // A fall-through of an HTML lookup: counted under daemon_html_fallthrough_
  // (a reason with no counter of its own under "other"), never under the
  // Markdown counters.
  void CountHtmlFallThrough(const GoogleString& reason);
  void Hook(const char* point);

  // The codings the request accepts for the Markdown copy, and so which
  // coded copies the serve reads.
  void SelectMarkdownCodings(DaemonHtmlPendingServe::State* s);
  // The serve, past PrepareServe.
  void ReadForServe(DaemonHtmlPendingServe::State* s);
  DaemonHtmlServeResult FinishMarkdownServe(DaemonHtmlPendingServe::State* s);
  DaemonHtmlServeResult FinishHtmlServe(DaemonHtmlPendingServe::State* s);
  // The fields of a serve request every path sends.
  void FillServeRequest(const DaemonHtmlRequestFacts& facts,
                        const RequestPolicy& policy, bool cached_html,
                        int64 now_s, PsHtmlServeRequest* request) const;
  // Whether the credentialed policy forbids answering `facts` from an entry
  // with these stored facts, whatever the library said.  A filled entry
  // (MatchEntry) never answers a request with a blocking cookie.
  // A served answer to a reload that the setting says to ignore.
  void CountIgnoredReload(const DaemonHtmlRequestFacts& facts);
  bool CredentialedForbids(const RequestPolicy& policy,
                           const PsHtmlStoredFacts& stored,
                           const EntryMatch& match) const;
  // The stored page as a kAsOrigin answer, emitted through the port; a
  // fall-through when a check at emit refuses it or the port cannot.
  DaemonHtmlServeResult EmitStoredPage(DaemonHtmlPendingServe::State* s,
                                       const PsHtmlStoredFacts& stored,
                                       const EntryMatch& match,
                                       const PsHtmlServeVerdict& verdict,
                                       bool markdown_preference);
  // A sampled would-serve page: its stored body hash, compared with the
  // next recording of the same key while that entry would still have been
  // fresh (daemon_html_would_serve_body_differs).
  void NoteShadowWouldServe(const GoogleString& identity,
                            const uint8_t* stored_hash, int64 fresh_until_s);
  void CheckShadowBody(const GoogleString& identity, const uint8_t* hash,
                       int64 capture_s);
  // A hit-path invariant moved: logged once per engine.
  void NoteHitPathInvariant(const char* what);
  // An invariant counter moved here: trips the breaker (and writes the
  // trip through the blocking runner).
  void NoteInvariant(DaemonHtmlInvariant counter);
  // The mode without the breaker's cap (effective_mode is this, capped).
  DaemonHtmlMode UncappedMode() const;
  // The content re-arm's purge: the site's epoch, written as a global purge
  // writes it, and raised here.  False when it could not be written.
  bool PurgeSiteForRearm();

  Config config_;
  // Tells this engine's memoized page policies from another's.
  const uint64 policy_memo_key_;
  Deps deps_;
  DaemonHtmlPurgeOracle oracle_;
  std::unique_ptr<Counters> counters_;
  // MaxGraceS(), set in the constructor.
  uint32_t max_grace_s_ = 0;
  // Used when Deps::grace_leak is null.
  DaemonHtmlGraceLeak grace_leak_;
  const DaemonHtmlAgentClassCounters agent_class_counters_;
  std::shared_ptr<DaemonHtmlDecisionLog> log_;
  TestHooks* test_hooks_ = nullptr;

  mutable std::mutex mutex_;
  // The serving conditions: the serve set and the worker's state.
  bool set_bound_ = false;
  // Serve15SetMissing, as read with the conditions.
  bool serve15_missing_ = false;
  // EvaluateDaemonHtmlServe's verdict and what it found missing.
  bool serving_ = false;
  DaemonHtmlServeGaps gaps_ = 0;
  bool policy_unstamped_ = false;
  bool unavailable_logged_ = false;
  // When this engine last stamped the gap gauges.
  std::atomic<int64> gap_stamped_ms_{0};
  // The reason names counted as unmapped that were logged.
  std::set<GoogleString> unmapped_logged_;
  // The 1.15 set, and why it is absent (empty while bound).
  bool set15_bound_ = false;
  GoogleString set15_reason_;
  // Read without the lock on the per-request path; written under it.
  std::atomic<bool> set15_logged_{false};
  // The 1.16 set, and the codings the worker publishes
  // (ReadSharedConfigMarkdownCodings; -1 = none, or the set is unbound).
  bool set16_bound_ = false;
  int markdown_codings_ = -1;
  bool xfp_logged_ = false;
  bool rewritten_url_logged_ = false;
  bool hit_invariant_logged_ = false;
  // NoteEpochFailure's limits: when each operation last logged, one per
  // operation so that failing writes do not hide a failing read.  Updated on
  // whichever thread runs the epoch call.
  static constexpr int64 kEpochFailureLogIntervalMs = 60 * 1000;
  static constexpr int64 kEpochFailureNeverLogged =
      std::numeric_limits<int64>::min();
  std::atomic<int64> epoch_read_failure_logged_ms_{kEpochFailureNeverLogged};
  std::atomic<int64> epoch_write_failure_logged_ms_{kEpochFailureNeverLogged};
  // Pre-gated requests seen, for the shadow sample.
  std::atomic<uint64> pregated_{0};
  // Sampled would-serve pages, by volume identity, with their stored body
  // hash; bounded (oldest dropped).
  std::map<GoogleString, std::pair<GoogleString, int64>> shadow_would_serve_;
  std::deque<GoogleString> shadow_order_;
  std::atomic<bool> credential_skip_disabled_{false};
  std::function<void()> serve_read_observer_;
  std::unique_ptr<DaemonHtmlBreaker> breaker_;
  // SetPlantedForbiddenLineFileForTesting; empty: off.
  GoogleString planted_forbidden_line_file_;
  std::atomic<int64> breaker_tick_ms_{0};
  // When the record was last read (tick or peek), and the peek's interval
  // (0: off).
  std::atomic<int64> breaker_fresh_ms_{0};
  std::atomic<int64> breaker_peek_interval_ms_{0};
  // The newest global purge (seconds) this process wrote as an epoch.
  int64 epoch_written_s_ = -1;
  // The handle epoch_written_s_ was written through.
  void* epoch_cache_ = nullptr;
  // Keys this process removed (or found absent) on a refusal, with the
  // second; bounded.
  std::map<GoogleString, int64> recently_removed_;
  // Keys whose header block was found unpaired, with their entry's insert
  // time and lifetime; bounded.
  struct Unpaired {
    GoogleString url, hostname, scheme;
  };
  std::map<GoogleString, Unpaired> unpaired_;
};

// Copies the serve-cached-html settings (scope, cap, credentialed policy,
// ignore list) and the path rules (FillDaemonHtmlPathRules) from `options`
// into `config`.
void FillDaemonHtmlServeSettings(const RewriteOptions& options,
                                 DaemonHtmlEngine::Config* config);

// Copies the DaemonHtmlCachePolicy rules, and the refusal of a line, from
// `options` into `config`.  Stored rules that cannot be read again (never
// expected: each line was checked as it was read) count as a refusal.
void FillDaemonHtmlPathRules(const RewriteOptions& options,
                             DaemonHtmlEngine::Config* config);

// The decision-log value naming a rule: "<index>:<id as 8 hex digits>".
GoogleString DaemonHtmlRuleLogValue(int index, uint32_t id);

// A RewriteOptions::DaemonHtmlIgnoreCookieCheck backed by the optimizer
// library under its default name, loaded for each check and released after it:
// ps_html_ignore_cookie_guard refuses an addition that is `*` alone, has fewer
// than 3 characters before its `*`, or matches or would cover a well-known
// session cookie name.  With no library, or one below C API 1.15, the setting
// has no effect and every addition the syntax check passed is accepted.  A
// port installs it with RewriteOptions::SetDaemonHtmlIgnoreCookieCheck before
// it reads a configuration, so a refused addition fails the configuration and
// its test.
bool DaemonHtmlCheckIgnoreCookieWithLibrary(StringPiece addition,
                                            GoogleString* error);

// Configuration load for a port, after FillDaemonHtmlServeSettings:
// DaemonHtmlEngine::ApplyPolicySettings with the library the port loaded
// (none: nothing to apply).  When it refuses, logs the error naming the
// addition and runs the configuration report-only: nothing is stored or
// served under a policy the library refused.  Returns whether it applied.
// When it applies, logs a warning for each name the library accepted with a
// warning (a session-shaped name, which has no effect since a session cookie
// is never ignored) and a note for each such prefix (the library flags every
// prefix: it may match session-shaped names).
// When given, *error receives the error on a refusal (a port that must also
// report it elsewhere, such as the IIS event log).
bool ApplyDaemonHtmlPolicySettingsForPort(const DaemonAbi* abi,
                                          DaemonHtmlEngine::Config* config,
                                          MessageHandler* handler,
                                          GoogleString* error_out = nullptr);

// Whether a port builds no HTML cache engine for this setting: off, or
// report-only without an optimizer library that publishes the HTML store
// policy (`abi` null or DaemonAbi::PublishesHtmlStorePolicy false; every
// library the module loads, C API 1.14 or later, publishes it, so in
// practice: no optimizer library).  A server without one pays nothing for
// report-only:
// no engine, no per-request work, no warning.  The
// serving modes are never quiet: an operator who asked for one is told,
// in the log and the counters, that it cannot serve.
bool DaemonHtmlCacheQuiet(RewriteOptions::DaemonHtmlCacheMode mode,
                          const DaemonAbi* abi);

// The engine a server port builds from its DaemonHtmlCache settings, or
// nullptr when DaemonHtmlCacheQuiet.  Until the port stores and serves,
// serve-variants runs exactly as report-only: the response is never changed
// and nothing is written to the volume.  An empty `log_dir` leaves the
// counters and logs one warning.  `abi` may be null for a serving mode (no
// optimizer library: every HTML response counts as daemon_html_unavailable).
// `agent_optimize` is the configuration's AgentOptimize: with `mode`, it
// names what keeps agent serving off, logged once when the engine is built.
// All pointers must outlive the engine.
std::unique_ptr<DaemonHtmlEngine> NewDaemonHtmlEngineForPort(
    RewriteOptions::DaemonHtmlCacheMode mode, int64 max_bytes,
    const GoogleString& log_dir, const DaemonAbi* abi, Statistics* statistics,
    Timer* timer, MessageHandler* handler, bool agent_optimize = false,
    // The configuration, for its DaemonHtmlCachePolicy rules, so that an
    // off rule shapes the report too; none: no rules.
    const RewriteOptions* options = nullptr);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_ENGINE_H_

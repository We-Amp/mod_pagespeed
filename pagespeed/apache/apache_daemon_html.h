// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// DaemonHtmlCache serve-variants on Apache: what the port gives the HTML
// cache engine (pagespeed/system/daemon_html_engine.h).
//
// STORE.  The HTML output filter records the origin's response at the
// rewriter's input; the store view is noted at AP_FTYPE_CONTENT_SET - 1
// (after mod_expires, before mod_headers) and the final view at
// AP_FTYPE_CONTENT_SET + 1 (mod_instaweb.cc).  The commit runs inline, on
// the request's own thread, after the response's last brigade went down the
// filter chain.
//
// SERVE.  The handler answers a request for the Markdown copy itself, ahead
// of in-place optimization and after httpd's access, authentication and
// authorization hooks have run (InstawebHandler::handle_as_resource).  The
// answer carries exactly the engine's header set:
//   * every request output filter below the protocol filters is removed, so
//     no compressor, body rewriter (SUBSTITUTE, INCLUDES, sed) or header
//     filter (mod_headers, mod_expires) runs on it;
//   * both header tables are cleared before the set is written, and
//     r->content_languages is cleared, since the core header filter writes
//     Content-Language from it;
//   * no-gzip and no-brotli are set in subprocess_env;
//   * a last filter, just ahead of the core header filter, applies the set
//     again, so a filter added after the handler cannot add a line either.
// A 304 is built the same way; httpd's core header filter then writes only
// its fixed list for a 304 (ETag, Cache-Control and Vary among it).
//
// SERVE, THE STORED PAGE (serve-cached-html).  In the same handler slot, a
// request the engine answers from the stored origin page is replayed at the
// rewriter's input: the stored header lines go into headers_out, the type
// and length are set as a handler sets them, and the page is passed, with
// its end, to the rewriter's own filter instance in the request's chain
// (MOD_PAGESPEED_OUTPUT_FILTER, added directly or through mod_filter's
// by-type harness).  Every filter before that one was already run on the
// miss that stored the page and is not run again; every filter after it
// (mod_expires, mod_headers, mod_deflate, ...) runs as on a miss.  No filter
// is removed and compression is not turned off.  Without that filter in the
// chain there is no answer from the stored page: the request goes to the
// origin (daemon_html_fallthrough_no_rewriter_filter).  A request answered
// this way carries a request note (ApacheDaemonHtmlServedFromCache) that
// keeps the HTML cache recording, the in-place recording and the report from
// starting for it, so a served page is never recorded or stored again.
//
// A HEAD answered from the stored page passes no body, so the stages after
// the rewriter add no Content-Encoding and no Content-Length, where a HEAD
// sent to the origin runs the origin's body through them (both are allowed
// for HEAD, RFC 9110 9.3.2).
//
// UNSAFE METHODS.  A request whose client method (InstawebContext::
// ClientMethod) is not GET, HEAD, OPTIONS or TRACE, and every request of its
// internal redirect chain, gets a small output filter, on the normal chain
// and on the error chain (an ap_die redirect: mod_alias, mod_rewrite [R], a
// CGI Location), that hands the final status and the Location and
// Content-Location lines to the engine at its first brigade, before the body
// leaves (ApacheDaemonHtmlNoteUnsafeRequest).  The log_transaction hook calls
// the same function as a backstop; it reports once per client request, from
// the request that answers it (a request that sent output and was redirected
// after it reported for itself, and the answering request reports again).
//
// Main requests, and one front-controller hop: the final request of a
// per-directory RewriteRule to a local URL (ApacheDaemonHtmlClassifyPass),
// answered at that request's handler, after its own access, authentication
// and authorization hooks ran, keyed and checked on the client's request and
// bound to the final request's target.  Never a subrequest, an ErrorDocument,
// a second redirect or a redirect another handler made; those are counted
// as internal refusals with their cause.  A DirectoryIndex or
// FallbackResource fast redirect stays the main request, and the client's
// conditionals stay readable through it (apache_conditional_stash.h).  On
// the hop, a DirectoryIndex or MultiViews fast redirect of its target is
// part of that one hop: it runs before the handler, so the target bound is
// the file that ran.  An
// unsafe request is reported once per client request, from the request that
// answers it, with the client's method.

#ifndef PAGESPEED_APACHE_APACHE_DAEMON_HTML_H_
#define PAGESPEED_APACHE_APACHE_DAEMON_HTML_H_

#include <atomic>

#include "pagespeed/apache/apache_httpd_includes.h"  // NOLINT
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "util_filter.h"  // NOLINT

namespace net_instaweb {

class ApacheServerContext;
class GoogleUrl;
class RewriteOptions;

// The output filter that applies the Markdown header set a last time.
extern const char kApacheMarkdownHeadersFilterName[];
// The output filter that reports an unsafe method's answer to the engine.
extern const char kApacheDaemonHtmlUnsafeFilterName[];
// Its place: after mod_headers (AP_FTYPE_CONTENT_SET), so the Location and
// Content-Location lines are the ones the client receives.
constexpr int kApacheDaemonHtmlUnsafeFilterType = AP_FTYPE_CONTENT_SET + 2;
// Its place: after every content filter, ahead of the core header filter.
constexpr int kApacheMarkdownHeadersFilterType = AP_FTYPE_PROTOCOL - 1;

// Counts the engine's work in flight on this server context, so the context
// can wait for it before the engine goes away.  Lock-free: a prefork child
// told to stop exits from its signal handler, on the request thread, where
// a frame between Enter and Leave never resumes.
class ApacheDaemonHtmlInFlight {
 public:
  void Enter() { count_.fetch_add(1, std::memory_order_acq_rel); }
  void Leave() { count_.fetch_sub(1, std::memory_order_acq_rel); }
  // Whether nothing was in flight within `timeout_ms` (polled).
  bool WaitIdleFor(int64 timeout_ms);

 private:
  std::atomic<int> count_{0};
};

// Whether httpd's normalized, percent-decoded request path can be a cache
// key as it is: it starts with "/" and holds no "?", "#", control byte,
// space or DEL, so the first "?" of a key is always the boundary between
// the path and the raw query.
bool ApacheDaemonHtmlKeyablePath(StringPiece decoded_path);

// Whether the request target as the client sent it (`unparsed_uri`, origin
// or absolute form) spells its path exactly as httpd's decoded path reads:
// no escape, dot segment or slash run httpd normalized away, and no
// fragment anywhere.  Only then is
// the decoded path the one spelling the cache keys a page under, and the
// one an application reading the raw target sees.
bool ApacheDaemonHtmlPathSentAsKeyed(StringPiece unparsed_uri,
                                     StringPiece decoded_path);

// The site id the optimizer's volume keys `server`'s entries under: the
// keyspace of the record (its own cache fragment, or its configuration's).
GoogleString ApacheDaemonHtmlSiteId(const server_rec* server,
                                    ApacheServerContext* context);

// Whether `r` is a main request that was not redirected.
bool ApacheDaemonHtmlMainRequest(const request_rec* r);

// How the HTML cache reads one request (FillApacheDaemonHtmlRequestFacts):
//   kMain      a main request that was not redirected;
//   kHop       the final request of one front-controller hop: a
//              per-directory RewriteRule (.htaccess or <Directory>) to a
//              local URL, which mod_rewrite runs as redirect-handler and an
//              internal redirect.  Vouched only when the request it follows
//              is the client's own (no earlier redirect, not a subrequest),
//              ran redirect-handler on a "redirect:" filename, and was not
//              answering an error (its status is 200, so not an
//              ErrorDocument), on the same server;
//   kInternal  every other subrequest or internal redirect, with the cause
//              in `*cause`: subrequest, multi_hop, error_document or
//              not_rewrite (an Action handler, a CGI script's local
//              Location, ...).
// Keyed and checked on the client's request either way; the target is the
// final request's (ApacheDaemonHtmlTarget).
enum class ApacheDaemonHtmlPass { kMain, kHop, kInternal };
ApacheDaemonHtmlPass ApacheDaemonHtmlClassifyPass(const request_rec* r,
                                                  const char** cause);

// Whether the client's method (InstawebContext::ClientMethod) is GET or
// HEAD: httpd sets the method of some internal redirects to GET, so a
// redirected request's own method is not the client's.  True for a request
// that was not redirected (its own method is the client's).
bool ApacheDaemonHtmlClientMethodIsGet(request_rec* r);

// Whether httpd authenticated a user on any request of r's chain: r, the
// requests it redirects from, and the main request of a subrequest (httpd
// runs authentication again for a redirected request, or copies its result).
bool ApacheDaemonHtmlChainUser(const request_rec* r);

// Whether the HTML cache may answer `r`: kMain or kHop.
bool ApacheDaemonHtmlServable(const request_rec* r);

// Whether `r` is the first pass of a per-directory rewrite, which mod_rewrite
// answers with an internal redirect (r->handler is redirect-handler): the
// HTML cache steps aside and reads nothing, the final request is the one
// evaluated.
bool ApacheDaemonHtmlRewriteFirstPass(const request_rec* r);

// The target binding (DaemonHtmlRequestFacts::internal_target).  Every
// request is bound to what httpd runs for it: r->handler, r->filename,
// r->path_info and r->args, each as <decimal length>:<bytes> (so no two sets
// of fields give the same target), read at the module handler's entry,
// where httpd has set r->handler and no handler has run yet (a balancer
// member choice included), and kept in a note of `r`.  The serve and the
// store read that note and nothing else, so both bind the same target, and
// a rewrite that sends a request to another handler, file, path info or
// query (a server-level RewriteRule, FallbackResource, a condition on a
// cookie, header or address) never serves another target's page.
void ApacheDaemonHtmlNoteTarget(request_rec* r);
// The note ApacheDaemonHtmlNoteTarget wrote for `r` itself, or empty.
GoogleString ApacheDaemonHtmlTarget(const request_rec* r);
// The note's value for these fields (exposed for its test).
GoogleString ApacheDaemonHtmlTargetOf(const char* handler, const char* filename,
                                      const char* path_info, const char* args);

// The request's agent class for the HTML cache serve scope
// (pagespeed/system/daemon_html_agent_class.h), computed once per client
// request.  It is kept with the pool of the request the client sent, where an
// internal redirect (ErrorDocument, a rewrite's internal redirect; it shares
// that pool and runs post_read_request again) and a subrequest find it.  The
// post_read_request hook computes it first where the HTML cache engine reads
// it (ApacheDaemonHtmlAgentClassAtRequest).  httpd has no signature verifier
// here, so the class is the User-Agent's own (3 or 0).  `compute` false
// neither computes nor keeps anything and gives 0.  Counts nothing.
int ApacheDaemonHtmlAgentClass(request_rec* r, bool compute);

// Whether `context`'s HTML cache engine reads the class, so the request hook
// computes it: DaemonHtmlCache is on and the server has an engine.
bool ApacheDaemonHtmlAgentClassAtRequest(ApacheServerContext* context);

// Counts the client request once in `counters` (the server context's,
// AgentClassCounters), for its HTML page response: the output filter calls
// it for a 200 of an HTML type.  Computes the class first when no request
// hook did.  An internal redirect or a second call counts nothing; null
// `counters` (counting off) computes and counts nothing.
void ApacheCountDaemonHtmlAgentPage(
    request_rec* r, const DaemonHtmlAgentClassCounters* counters);

// Counts the client request once in `counters` for the HTML cache's answer
// `result` to the request with `facts`, when it is a Markdown answer that
// counts (DaemonHtmlAgentAnswerMayCount, DaemonHtmlAgentAnswerCounts): a 200
// to anything but a HEAD, with PageSpeed on.  Once per client request, an
// HTML page response included.
void ApacheCountDaemonHtmlAgentAnswer(
    request_rec* r, const DaemonHtmlRequestFacts& facts,
    const DaemonHtmlServeResult& result,
    const DaemonHtmlAgentClassCounters* counters);

// The HTML cache latency histograms (pagespeed/system/daemon_html_latency.h).
// The request hook stamps the start, `start_us` (DaemonHtmlLatencyNowUs), on
// the client request's agent-class slot, where the hook computes the class
// (ApacheDaemonHtmlAgentClassAtRequest); an internal redirect's second pass
// keeps the first stamp.
void ApacheDaemonHtmlStampLatencyStart(request_rec* r, int64 start_us);

// After the HTML cache's lookup answered `result`: keeps what the cache did
// with the request for the HTML page response's sample (a stored page served
// was kept by EmitAsOrigin before it went to the rewriter), and records a
// Markdown answer that counted (ApacheCountDaemonHtmlAgentAnswer), with
// `answer_end_us` the moment the answer was handed to the output filters.
// Null `histograms` records nothing.
void ApacheDaemonHtmlLatencyAfterServe(
    request_rec* r, const DaemonHtmlServeResult& result, int64 answer_end_us,
    const DaemonHtmlLatencyHistograms* histograms);

// Records the HTML page response's sample, now, as its end of stream leaves
// the rewriter's output filter: once per client request, only for a request
// the agent-class counters counted, never for a subrequest.  Null
// `histograms` records nothing.
void ApacheRecordDaemonHtmlLatencyPage(
    request_rec* r, const DaemonHtmlLatencyHistograms* histograms);

// The first AJAX marker (DaemonHtmlAjaxMarker) among the request's header
// lines, or empty.
GoogleString ApacheDaemonHtmlAjaxMarker(const apr_table_t* headers_in);

// Whether the client presented a TLS client certificate on `r`'s
// connection (mod_ssl's SSL_CLIENT_VERIFY is anything but NONE): a credential
// like an authenticated user, so the request is never stored or served from
// the HTML cache.  False without mod_ssl.
bool ApacheDaemonHtmlClientCertificate(request_rec* r);
// Tests only: the lookup ApacheDaemonHtmlClientCertificate uses in place of
// mod_ssl's ssl_var_lookup (null: mod_ssl's).
void SetApacheDaemonHtmlSslVarLookupForTesting(
    char* (*lookup)(apr_pool_t*, server_rec*, conn_rec*, request_rec*, char*));

// Whether the HTML cache answered `r` from a stored page (EmitAsOrigin):
// nothing is recorded or stored for it.
bool ApacheDaemonHtmlServedFromCache(const request_rec* r);

// The rewriter's own filter instance in `r`'s output chain: the HTML output
// filter added directly, or mod_filter's by-type harness for it (names
// compared ignoring case).  Null when the chain has neither, for example when
// the filter sits inside an operator-named FilterChain.
ap_filter_t* ApacheDaemonHtmlRewriterFilter(request_rec* r);

// Whether `method` is one an answer to may invalidate the stored page of its
// target: anything but GET, HEAD, OPTIONS and TRACE, compared
// case-sensitively (RFC 9110 9.1), and a null or empty method.
bool ApacheDaemonHtmlUnsafeMethod(const char* method);

// insert_filter and insert_error_filter: adds the unsafe-method filter to a
// main request with an unsafe method on a server whose HTML cache serves.
void ApacheDaemonHtmlInsertUnsafeFilter(request_rec* r);

// The unsafe-method filter (kApacheDaemonHtmlUnsafeFilterName).
apr_status_t ApacheDaemonHtmlUnsafeFilter(ap_filter_t* filter,
                                          apr_bucket_brigade* bb);

// Hands `r`'s final status and its Location and Content-Location lines to
// the engine (DaemonHtmlEngine::OnUnsafeRequest), once per request: the
// filter above calls it before the body leaves, and the log_transaction hook
// calls it again as a backstop, which then does nothing.
void ApacheDaemonHtmlNoteUnsafeRequest(request_rec* r);

// The engine's view of one request.  `context` is the request's server
// context, `url` the module's reading of the request URL (the scheme comes
// from it), `options` the request's options (null leaves
// options_enabled_and_allowed false, agent_optimize at the server's value
// and the option context empty).  The
// path is httpd's normalized, percent-decoded path (the one its access
// checks ran on) and the raw query; a path ApacheDaemonHtmlKeyablePath
// refuses leaves url_agreed false.  The method is the client's
// (InstawebContext::ClientMethod), the target the handler-entry note
// (ApacheDaemonHtmlTarget), and every request is bound (target_required).
void FillApacheDaemonHtmlRequestFacts(request_rec* r,
                                      ApacheServerContext* context,
                                      const RewriteOptions* options,
                                      const GoogleUrl& url,
                                      DaemonHtmlRequestFacts* facts);

// What the engine asks of Apache for one request.  The store's blocking work
// runs inline (an Apache request thread may block); the Markdown answer is
// written as described above.  Lives as long as the request.
class ApacheDaemonHtmlPort : public DaemonHtmlPort {
 public:
  ApacheDaemonHtmlPort(request_rec* r, DaemonHtmlEngine* engine,
                       ApacheDaemonHtmlInFlight* in_flight);
  ~ApacheDaemonHtmlPort() override;

  bool ClearAndEmitAllowlisted(const DaemonHtmlServeResult& result,
                               bool head) override;
  // When ClearAndEmitAllowlisted handed its answer to the output filters
  // (DaemonHtmlLatencyNowUs), 0 if it did not.
  int64 answer_end_us() const { return answer_end_us_; }
  void MarkNoCompress() override;
  bool ServesAsOrigin() const override { return true; }
  // The stored page at the rewriter's input (see SERVE, THE STORED PAGE).
  bool EmitAsOrigin(const DaemonHtmlServeResult& result) override;
  // The post_read_request hook has already done it, before any handler.
  void RemoveClientConditionals() override {}
  void RunBlocking(DaemonHtmlCommit commit) override;
  // Kept in a note on the client request, so the per-directory rewrite hop
  // (an internal redirect) reuses the first pass's decision.
  DaemonHtmlGraceDecision GraceDecision() const override;
  void SetGraceDecision(DaemonHtmlGraceDecision decision) override;
  // The note pagespeed-html-cache, on the client request and on this one,
  // for %{pagespeed-html-cache}n in a LogFormat.
  void NoteHtmlCacheAnswer(const char* answer) override;
  // The note pagespeed-html-cache-rule, on the client request and this one.
  void NoteHtmlCacheRule(const GoogleString& rule) override;

 private:
  void UndoNoCompress();

  request_rec* r_;
  DaemonHtmlEngine* engine_;
  ApacheDaemonHtmlInFlight* in_flight_;
  bool marked_no_compress_ = false;
  int64 answer_end_us_ = 0;
  // subprocess_env's values before MarkNoCompress (null: unset).
  const char* prior_no_gzip_ = nullptr;
  const char* prior_no_brotli_ = nullptr;
};

// Removes every request output filter below AP_FTYPE_PROTOCOL from `r`'s
// chain except the Markdown header filter: whatever a handler's response
// would have gone through on its way to the protocol filters.
void ApacheRemoveContentFilters(request_rec* r);

// The final pass: no configured content filter can run on a Markdown
// answer (all are removed), so a kept Content-Encoding or Content-Range
// line here comes only from a filter declared at protocol level or above.
// Makes `r`'s header tables carry exactly `lines`: clears every line of
// both tables and writes `lines` to headers_out (Content-Type and
// Content-Length through the request's own fields, as httpd writes them),
// keeping a Content-Encoding or Content-Range line that is there, since the
// body would otherwise not be readable; `*transport_conflict` says whether
// one was.  Also clears r->content_languages and r->content_encoding when
// nothing encoded the body.
void ApacheApplyMarkdownHeaders(request_rec* r,
                                const DaemonHtmlHeaderLines& lines,
                                bool* transport_conflict);

// The Markdown header filter (kApacheMarkdownHeadersFilterName).
apr_status_t ApacheMarkdownHeadersFilter(ap_filter_t* filter,
                                         apr_bucket_brigade* bb);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_DAEMON_HTML_H_

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// DaemonHtmlCache serve-variants on IIS: the rules of the port that are free
// of the IIS headers, so they are unit-tested on every platform.
//
// THE ONE SPELLING OF A PATH.  IIS reaches one file under many spellings:
// it matches paths without regard to case, decodes percent-escapes
// (an encoded slash included) and merges slashes before it routes, and the
// file system adds its own aliases (8.3 short names, a trailing dot or
// space, "::$DATA" streams).  The engine keys a page on the request target
// as sent, and a URL purge names one spelling, so a page stored or served
// under another one could outlive a purge of the page.  The port therefore
// stores and serves only the one spelling IisHtmlCachePathIsCanonical
// accepts; every other one is url_disagree.  For a site whose URLs carry
// capitals that means no Markdown copy for them on IIS.
//
// FINALISING THE MARKDOWN ANSWER.  IIS writes the site's customHeaders and
// runs dynamic compression after the main registration's send, so the
// Markdown header set can only be enforced from the final-view
// registration, whose send runs after those stages.  The main registration
// therefore never sends the Markdown answer itself: it keeps it in its own
// module context and leaves a placeholder in its place, an empty response
// with the answer's own status (200 or 304) that no cache may store
// (IisMarkdownPlaceholderLines).  The placeholder is never an error: IIS
// takes the status for its log, its failed request tracing and the ASP.NET
// request counters before the final-view registration's send runs, so an
// error there would record every correct answer as a failed request.
//
// The main registration leaves a placeholder only for a request the
// final-view registration marked when it began (IisFinalViewMark), so the
// entry that has to replace it is known to run for this very request.  The
// final-view registration replaces the placeholder with the answer, and
// only while it is still that untouched placeholder (PlanIisMarkdownFinal).
// When the response still has the placeholder's status but is not the
// placeholder any more (a body, a type or an encoding that is not the
// module's), or a step of the replacement fails, the client gets a plain
// 500, which is also what the server's log shows, and never an empty
// success or a Markdown answer with the site's own headers on it.  A
// response another module gave a status of its own is that module's answer
// and goes out as it is.  In each of these cases, and when the final-view
// entry did not run after all, the site answers later Markdown requests
// with their HTML.

#ifndef PAGESPEED_IIS_IIS_DAEMON_HTML_SERVE_H_
#define PAGESPEED_IIS_IIS_DAEMON_HTML_SERVE_H_

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_html_latency.h"

namespace net_instaweb {

// Whether `target` (a request target's path, with its query when there is
// one) is the one spelling of its path: absolute, lowercase, no
// percent-escape at all (a non-ASCII path folds case and can be read in the
// system code page, so it has more than one spelling), no empty,
// "." or ".." segment, no segment ending in ".", and none of
// \ ; : ~ * " < > | space or control bytes.  The query is read only for
// raw bytes outside printable ASCII, which no valid target carries.
bool IisHtmlCachePathIsCanonical(StringPiece target);

// The Vary value of an HTML response whose page can be answered with its
// Markdown copy: `existing` with the Accept token added, unless it is there
// already (or the value is "*").
GoogleString IisVaryWithAccept(StringPiece existing);

// `existing` without the repeats of a Vary token (compared without case,
// after trimming white space), keeping the first of each in its order.  A
// value with no repeat is returned as it came; one with a repeat is
// rejoined with ", ".  Dynamic compression appends Accept-Encoding after
// the module has written it.
GoogleString IisVaryWithoutDuplicates(StringPiece existing);

// The first AJAX marker (DaemonHtmlAjaxMarker) of a request, or empty.
// `header` gives the value IIS holds for a request header name (one value
// per name, repeated lines joined with commas) and returns false when the
// request has none.
GoogleString IisDaemonHtmlAjaxMarker(
    const std::function<bool(const char* name, StringPiece* value)>& header);

// The server variable the global GL_PRE_BEGIN_REQUEST notification sets to
// the request target as the client sent it, before any module (an inbound
// URL Rewrite rule) changes the request: the HTML cache's key.  Each byte of
// the target is one wide character.  Not a name a request header maps to.
inline constexpr char kIisPristineTargetVariable[] = "X-PRISTINE-TARGET";

// The value the hook stores: each byte of the raw target as one wide
// character of the same value (0x00 to 0xFF).
std::wstring IisWidenRawTarget(const char* raw, size_t length);

// The request target, path and query, from that variable's value: false
// when it is empty or holds a character that is not a byte.  An
// absolute-form target loses its scheme and authority; one without a path
// after its authority is refused.
bool IisPristineTarget(const wchar_t* value, size_t length, GoogleString* out);

// The server variable the final-view registration sets on a request when it
// begins, read by the main registration before it keeps a Markdown answer
// for that registration's send.  Not a name a request header maps to, and
// only the final-view registration sets it.
inline constexpr char kIisFinalViewMarkVariable[] =
    "PAGESPEED_FINAL_VIEW_MARKED_REQUEST";

// The variable's value for the request HTTP.sys numbered `request_id`: bound
// to that one request, so a value left from elsewhere never counts.
std::wstring IisFinalViewMark(unsigned long long request_id);

// Whether `value` is the mark of the request numbered `request_id`.
bool IisFinalViewMarked(const wchar_t* value, size_t length,
                        unsigned long long request_id);

// The Markdown answer, as the engine composed it (DaemonHtmlServeResult).
struct IisMarkdownAnswer {
  int status = 0;  // 200 or 304
  DaemonHtmlHeaderLines headers;
  GoogleString body;  // Empty for a HEAD and a 304.
};

// The status of the placeholder the main registration leaves for `answer`:
// the answer's own, 200 or 304, and 0 for an answer that is neither (no
// placeholder is left for it).  Never an error status.
int IisMarkdownPlaceholderStatus(const IisMarkdownAnswer& answer);

// The header lines of that placeholder, which has no body: it is never
// stored, and never taken for the page's HTML.
DaemonHtmlHeaderLines IisMarkdownPlaceholderLines();

// What the client gets, and what the server's log shows, when an answer
// could not be finalised.
inline constexpr int kIisMarkdownFailedStatus = 500;

struct IisMarkdownFinalPlan {
  // The response is still the placeholder: replace it with the answer.
  bool finalize = false;
  // The response has the placeholder's status but is not the placeholder
  // any more: it is replaced with a plain kIisMarkdownFailedStatus.  Never
  // set together with `finalize`.  With both false the response has another
  // status, which another module gave it: it goes out as it is.
  bool fail = false;
  // The names to delete before the answer's own lines are set, each once.
  std::vector<GoogleString> remove;
  // A Content-Encoding or Content-Range line is present (a compressor that
  // ignored the no-compress mark): the answer, whose body is written after
  // that stage, is not sent, and the conflict is counted.
  bool transport_conflict = false;
};

// What the final-view registration does with the response it holds when a
// Markdown answer is pending: `status` and `entity_chunks` are the
// response's, `current` every header line it carries, and `more_data` says
// that this send does not end the response (a body follows in later sends,
// which the placeholder never has).
IisMarkdownFinalPlan PlanIisMarkdownFinal(int status, size_t entity_chunks,
                                          bool more_data,
                                          const DaemonHtmlHeaderLines& current,
                                          const IisMarkdownAnswer& answer);

// The HTML cache latency histograms (pagespeed/system/daemon_html_latency.h)
// on IIS.  The start is stamped where the request's one context is created
// for a site whose HTML cache engine reads the class; what the cache did is
// kept after the engine answered; and the sample is taken here, at the
// final-view registration's send, the last stage before IIS writes the
// response: at the send that ends it (no more data follows: `more_data`
// false), of the main request (`main_request`, never a child request, which
// finds its parent's context), while the client is still connected, once,
// and only for a response the agent-class counters counted.  The clock is
// read only for a sample that is recorded.  Returns whether it recorded.
// So a site takes samples only where the final-view registration runs (as
// its Markdown answers need it too); a client that went away before the
// last send leaves its response unsampled, as an aborted response is.
bool IisRecordDaemonHtmlLatencyAtSend(
    DaemonHtmlAgentClassSlot* slot,
    const DaemonHtmlLatencyHistograms* histograms, bool main_request,
    bool more_data, bool connected);

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_DAEMON_HTML_SERVE_H_

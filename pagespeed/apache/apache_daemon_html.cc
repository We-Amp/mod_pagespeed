// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_daemon_html.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>
#include <vector>

#include "net/instaweb/rewriter/public/option_context.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/apache/apache_child_exit.h"
#include "pagespeed/apache/apache_conditional_stash.h"
#include "pagespeed/apache/apache_config.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/apache/apache_server_context.h"
#include "pagespeed/apache/apache_webbotauth.h"
#include "pagespeed/apache/instaweb_context.h"
#include "pagespeed/apache/mod_instaweb.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "pagespeed/system/inplace_url_agreement.h"
#include "pagespeed/system/site_cache_fragment.h"
// httpd after the module's own headers (see apache_httpd_includes.h).
#include "apr_optional.h"   // NOLINT
#include "apr_strings.h"    // NOLINT
#include "http_protocol.h"  // NOLINT
#include "httpd.h"          // NOLINT

namespace net_instaweb {

const char kApacheMarkdownHeadersFilterName[] =
    "MOD_PAGESPEED_MARKDOWN_HEADERS";
const char kApacheDaemonHtmlUnsafeFilterName[] =
    "MOD_PAGESPEED_DAEMON_HTML_UNSAFE";

namespace {

// The request note a stored-page answer leaves (ApacheDaemonHtmlServedFromCache)
// and the one that says an unsafe method's answer was reported.  A request
// note is not reachable from a client.
const char kServedFromCacheNote[] = "mod_pagespeed_daemon_html_served";
const char kUnsafeReportedNote[] = "mod_pagespeed_daemon_html_unsafe";
// The grace window's decision for one client request ("leaked" or
// "stale"), on the client request's notes, and the access-log note.
const char kGraceDecisionNote[] = "mod_pagespeed_daemon_html_grace";
const char kHtmlCacheAnswerNote[] = "pagespeed-html-cache";
// Which DaemonHtmlCachePolicy rule matched, "<index>:<id>", for a LogFormat
// (%{pagespeed-html-cache-rule}n).
const char kHtmlCacheRuleNote[] = "pagespeed-html-cache-rule";
// On the request that reported it: the request that answers.
const char kUnsafeReporterNote[] = "mod_pagespeed_daemon_html_unsafe_reporter";
// mod_ssl's variable lookup, as it registers it (mod_ssl.h).
using SslVarLookupFn = char* (*)(apr_pool_t*, server_rec*, conn_rec*,
                                 request_rec*, char*);
SslVarLookupFn ssl_var_lookup_for_testing = nullptr;

// The fall-through counter of a stored page with no rewriter to replay it to.
const char kNoRewriterFilterCounter[] =
    "daemon_html_fallthrough_no_rewriter_filter";

const char kContentEncoding[] = "Content-Encoding";
const char kContentRange[] = "Content-Range";

int CollectLine(void* rec, const char* /*key*/, const char* value) {
  static_cast<std::vector<GoogleString>*>(rec)->push_back(
      value == nullptr ? GoogleString() : GoogleString(value));
  return 1;
}

std::vector<GoogleString> Lines(const apr_table_t* table, const char* name) {
  std::vector<GoogleString> lines;
  if (table != nullptr) {
    apr_table_do(CollectLine, &lines, table, name, nullptr);
  }
  return lines;
}

bool Has(const apr_table_t* table, const char* name) {
  return table != nullptr && apr_table_get(table, name) != nullptr;
}

int CollectHeaderLine(void* rec, const char* key, const char* value) {
  static_cast<DaemonHtmlHeaderLines*>(rec)->emplace_back(
      key == nullptr ? "" : key, value == nullptr ? "" : value);
  return 1;
}

int FindAjaxMarker(void* rec, const char* key, const char* value) {
  const char* marker = DaemonHtmlAjaxMarker(key == nullptr ? "" : key,
                                            value == nullptr ? "" : value);
  if (marker == nullptr) return 1;
  *static_cast<GoogleString*>(rec) = marker;
  return 0;  // The first one is kept.
}

// A transport line one of the two tables carries (the first one found).
const char* FindLine(const request_rec* r, const char* name) {
  const char* value = apr_table_get(r->headers_out, name);
  if (value == nullptr) value = apr_table_get(r->err_headers_out, name);
  return value;
}

// The Markdown header filter's state: the lines to apply and whom to tell
// about a transport conflict.
struct MarkdownFilterContext {
  DaemonHtmlHeaderLines lines;
  DaemonHtmlEngine* engine = nullptr;
};

apr_status_t DeleteMarkdownFilterContext(void* data) {
  if (ApacheChildEndsInRequest()) return APR_SUCCESS;
  delete static_cast<MarkdownFilterContext*>(data);
  return APR_SUCCESS;
}

// Writes the set to a cleared request.  `keep_transport`: a Content-Encoding
// or Content-Range line found is kept (the body is already encoded).  The
// set's own Content-Encoding (a coded copy, sent as stored) is the set's,
// not a conflict: it is written once from the set.
void ApplyHeaders(request_rec* r, const DaemonHtmlHeaderLines& lines,
                  bool keep_transport, bool* transport_conflict) {
  *transport_conflict = false;
  const char* own_encoding = nullptr;
  for (const auto& line : lines) {
    if (StringCaseEqual(line.first, kContentEncoding)) {
      own_encoding = line.second.c_str();
    }
  }
  const char* encoding = nullptr;
  const char* range = nullptr;
  if (keep_transport) {
    // Every Content-Encoding line a stage left, and the field the core
    // header filter writes one from: any but the set's own is a conflict.
    std::vector<GoogleString> found = Lines(r->headers_out, kContentEncoding);
    for (const GoogleString& e : Lines(r->err_headers_out, kContentEncoding)) {
      found.push_back(e);
    }
    if (r->content_encoding != nullptr) found.push_back(r->content_encoding);
    for (const GoogleString& e : found) {
      if (own_encoding == nullptr || !StringCaseEqual(e, own_encoding)) {
        encoding = apr_pstrdup(r->pool, e.c_str());
        break;
      }
    }
    range = FindLine(r, kContentRange);
    if (range != nullptr) range = apr_pstrdup(r->pool, range);
  }
  apr_table_clear(r->headers_out);
  apr_table_clear(r->err_headers_out);
  // The core header filter writes Content-Language from this, and
  // Content-Encoding from r->content_encoding.
  r->content_languages = nullptr;
  r->content_encoding = nullptr;
  // A "no-etag" note (FileETag None for the path) would drop the copy's own
  // entity tag in the core header filter.
  apr_table_unset(r->notes, "no-etag");
  // force-no-vary (BrowserMatch, SetEnvIf) would drop the copy's one Vary
  // line in the core header filter.
  apr_table_unset(r->subprocess_env, "force-no-vary");
  bool has_type = false;
  for (const auto& [name, value] : lines) {
    if (StringCaseEqual(name, HttpAttributes::kContentType)) {
      ap_set_content_type(r, apr_pstrdup(r->pool, value.c_str()));
      has_type = true;
    } else if (StringCaseEqual(name, HttpAttributes::kContentLength)) {
      ap_set_content_length(r, apr_atoi64(value.c_str()));
    } else {
      apr_table_addn(r->headers_out, apr_pstrdup(r->pool, name.c_str()),
                     apr_pstrdup(r->pool, value.c_str()));
    }
  }
  if (!has_type) {
    // A 304 names no type; nothing of the page's type goes out with it.
    r->content_type = nullptr;
  }
  if (encoding != nullptr) {
    // On a coded copy the stage encoded on top of it: both codings, in the
    // order applied.  A value that already starts with the copy's coding
    // (a stage that merged its own into the line) is that list already.
    StringPiece first(encoding);
    const size_t comma = first.find(',');
    if (comma != StringPiece::npos) first = first.substr(0, comma);
    TrimWhitespace(&first);
    if (own_encoding != nullptr && !StringCaseEqual(first, own_encoding)) {
      apr_table_mergen(r->headers_out, kContentEncoding, encoding);
    } else {
      apr_table_setn(r->headers_out, kContentEncoding, encoding);
    }
    *transport_conflict = true;
  }
  if (range != nullptr) {
    apr_table_setn(r->headers_out, kContentRange, range);
    *transport_conflict = true;
  }
}

}  // namespace

bool ApacheDaemonHtmlInFlight::WaitIdleFor(int64 timeout_ms) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  while (count_.load(std::memory_order_acquire) != 0) {
    if (std::chrono::steady_clock::now() >= deadline) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

bool ApacheDaemonHtmlKeyablePath(StringPiece decoded_path) {
  if (decoded_path.empty() || decoded_path[0] != '/') return false;
  for (const char c : decoded_path) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (c == '?' || c == '#' || u <= 0x20 || u == 0x7f) return false;
  }
  return true;
}

GoogleString ApacheDaemonHtmlSiteId(const server_rec* server,
                                    ApacheServerContext* context) {
  const GoogleString* fragment =
      context->apache_factory()->site_cache_fragment(server);
  return SiteIdFromServerFragment(
      fragment != nullptr ? *fragment
                          : context->global_config()->cache_fragment());
}

bool ApacheDaemonHtmlPathSentAsKeyed(StringPiece unparsed_uri,
                                     StringPiece decoded_path) {
  // A fragment, wherever it starts, is dropped from the key but may be
  // forwarded with the target.
  if (unparsed_uri.find('#') != StringPiece::npos) return false;
  const StringPiece sent = InPlaceRequestTargetPath(unparsed_uri);
  return !sent.empty() && sent == decoded_path;
}

bool ApacheDaemonHtmlMainRequest(const request_rec* r) {
  return r->main == nullptr && r->prev == nullptr;
}

namespace {

// mod_rewrite's handler for a per-directory rewrite, and the prefix it gives
// the filename of the request it redirects (mod_rewrite.c).
const char kRewriteRedirectHandler[] = "redirect-handler";
const char kRewriteRedirectPrefix[] = "redirect:";

}  // namespace

ApacheDaemonHtmlPass ApacheDaemonHtmlClassifyPass(const request_rec* r,
                                                  const char** cause) {
  *cause = nullptr;
  if (r->main != nullptr) {
    *cause = "subrequest";
    return ApacheDaemonHtmlPass::kInternal;
  }
  const request_rec* prev = r->prev;
  if (prev == nullptr) return ApacheDaemonHtmlPass::kMain;
  if (prev->prev != nullptr || prev->main != nullptr) {
    *cause = "multi_hop";
    return ApacheDaemonHtmlPass::kInternal;
  }
  // An ErrorDocument pass, the same rule the handler and map_to_storage
  // decline on.  The verdict depends on r->status, which a handler may
  // change later: it is safe because a recording starts only on a 200.
  if (InstawebContext::IsErrorPass(r)) {
    *cause = "error_document";
    return ApacheDaemonHtmlPass::kInternal;
  }
  if (prev->handler == nullptr ||
      strcmp(prev->handler, kRewriteRedirectHandler) != 0 ||
      prev->filename == nullptr ||
      strncmp(prev->filename, kRewriteRedirectPrefix,
              sizeof(kRewriteRedirectPrefix) - 1) != 0) {
    *cause = "not_rewrite";
    return ApacheDaemonHtmlPass::kInternal;
  }
  // httpd keeps the server across an internal redirect; refused should that
  // ever change.
  if (r->server != prev->server) {
    *cause = "other_server";
    return ApacheDaemonHtmlPass::kInternal;
  }
  return ApacheDaemonHtmlPass::kHop;
}

bool ApacheDaemonHtmlClientMethodIsGet(request_rec* r) {
  if (r->prev == nullptr && r->main == nullptr) return true;
  const char* method = InstawebContext::ClientMethod(r);
  return strcmp(method, "GET") == 0 || strcmp(method, "HEAD") == 0;
}

bool ApacheDaemonHtmlChainUser(const request_rec* r) {
  for (const request_rec* q = r; q != nullptr;
       q = q->main != nullptr ? q->main : q->prev) {
    if (q->user != nullptr) return true;
  }
  return false;
}

bool ApacheDaemonHtmlServable(const request_rec* r) {
  const char* cause = nullptr;
  return ApacheDaemonHtmlClassifyPass(r, &cause) !=
         ApacheDaemonHtmlPass::kInternal;
}

bool ApacheDaemonHtmlRewriteFirstPass(const request_rec* r) {
  return r->handler != nullptr &&
         strcmp(r->handler, kRewriteRedirectHandler) == 0;
}

namespace {

// The request notes of the target binding: the target, and a mark that the
// request's URI was not the client's path at the handler's entry.
const char kTargetNote[] = "mod_pagespeed_daemon_html_target";
const char kTargetRewrittenNote[] =
    "mod_pagespeed_daemon_html_target_rewritten";

void AppendTargetField(GoogleString* out, const char* field) {
  const StringPiece value(field == nullptr ? "" : field);
  StrAppend(out, IntegerToString(static_cast<int>(value.size())), ":", value);
}

}  // namespace

GoogleString ApacheDaemonHtmlTargetOf(const char* handler, const char* filename,
                                      const char* path_info, const char* args) {
  GoogleString target;
  AppendTargetField(&target, handler);
  AppendTargetField(&target, filename);
  AppendTargetField(&target, path_info);
  AppendTargetField(&target, args);
  return target;
}

void ApacheDaemonHtmlNoteTarget(request_rec* r) {
  const GoogleString target =
      ApacheDaemonHtmlTargetOf(r->handler, r->filename, r->path_info, r->args);
  apr_table_set(r->notes, kTargetNote, target.c_str());
  // Informational (the daemon_html_internal_* counters): an internal
  // rewrite changed the URI (FallbackResource, DirectoryIndex, [PT]).
  const char* path = r->parsed_uri.path;
  if (r->uri != nullptr && path != nullptr && strcmp(r->uri, path) != 0) {
    apr_table_setn(r->notes, kTargetRewrittenNote, "1");
  } else {
    apr_table_unset(r->notes, kTargetRewrittenNote);
  }
}

GoogleString ApacheDaemonHtmlTarget(const request_rec* r) {
  const char* target = apr_table_get(r->notes, kTargetNote);
  return target == nullptr ? GoogleString() : GoogleString(target);
}

namespace {

// The pool user-data key of the agent class.  A pool's user data is not
// reachable from a client.
const char kAgentClassKey[] = "mod_pagespeed_daemon_html_agent_class";

// The request the client sent (apache_conditional_stash.cc).
const request_rec* ClientRequest(const request_rec* r) {
  while (r->main != nullptr || r->prev != nullptr) {
    r = r->main != nullptr ? r->main : r->prev;
  }
  return r;
}

}  // namespace

namespace {

// The client request's slot, created and resolved on the first call.  Null
// only when the pool cannot hold it.
DaemonHtmlAgentClassSlot* AgentClassSlot(request_rec* r) {
  const request_rec* client = ClientRequest(r);
  apr_pool_t* pool = client->pool;
  void* data = nullptr;
  if (apr_pool_userdata_get(&data, kAgentClassKey, pool) == APR_SUCCESS &&
      data != nullptr) {
    return static_cast<DaemonHtmlAgentClassSlot*>(data);
  }
  // The client request's first User-Agent line, as every other reader of
  // it takes it.
  const char* user_agent =
      client->headers_in == nullptr
          ? nullptr
          : apr_table_get(client->headers_in, HttpAttributes::kUserAgent);
  void* memory = apr_palloc(pool, sizeof(DaemonHtmlAgentClassSlot));
  if (memory == nullptr) return nullptr;
  // Trivially destructible: the pool's own release frees it.
  DaemonHtmlAgentClassSlot* slot = new (memory) DaemonHtmlAgentClassSlot();
  // The Web Bot Auth verdict the post_read_request hook stored for the
  // client request (apache_webbotauth.h); none when Web Bot Auth is off.
  ApacheServerContext* context =
      client->server == nullptr
          ? nullptr
          : InstawebContext::ServerContextFromServerRec(client->server);
  slot->Resolve(user_agent == nullptr ? "" : user_agent,
                ApacheWebBotAuthAgentSignature(
                    client, context != nullptr &&
                                context->web_bot_auth_service() != nullptr));
  apr_pool_userdata_setn(slot, kAgentClassKey, apr_pool_cleanup_null, pool);
  return slot;
}

// The client request's slot when one was made, else null; never makes one.
DaemonHtmlAgentClassSlot* ExistingAgentClassSlot(request_rec* r) {
  void* data = nullptr;
  if (apr_pool_userdata_get(&data, kAgentClassKey, ClientRequest(r)->pool) ==
      APR_SUCCESS) {
    return static_cast<DaemonHtmlAgentClassSlot*>(data);
  }
  return nullptr;
}

}  // namespace

bool ApacheDaemonHtmlAgentClassAtRequest(ApacheServerContext* context) {
  return context != nullptr &&
         context->global_config()->daemon_html_cache() !=
             RewriteOptions::kDaemonHtmlCacheOff &&
         context->daemon_html_engine() != nullptr;
}

int ApacheDaemonHtmlAgentClass(request_rec* r, bool compute) {
  if (r == nullptr || !compute) return kDaemonHtmlAgentClassUnknown;
  DaemonHtmlAgentClassSlot* slot = AgentClassSlot(r);
  return slot == nullptr ? kDaemonHtmlAgentClassUnknown : slot->agent_class();
}

void ApacheCountDaemonHtmlAgentPage(
    request_rec* r, const DaemonHtmlAgentClassCounters* counters) {
  if (r == nullptr || counters == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = AgentClassSlot(r);
  if (slot != nullptr) slot->CountOnce(counters);
}

void ApacheCountDaemonHtmlAgentAnswer(
    request_rec* r, const DaemonHtmlRequestFacts& facts,
    const DaemonHtmlServeResult& result,
    const DaemonHtmlAgentClassCounters* counters) {
  if (!DaemonHtmlAgentAnswerMayCount(facts) ||
      !DaemonHtmlAgentAnswerCounts(result)) {
    return;
  }
  ApacheCountDaemonHtmlAgentPage(r, counters);
}

void ApacheDaemonHtmlStampLatencyStart(request_rec* r, int64 start_us) {
  if (r == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = AgentClassSlot(r);
  if (slot != nullptr) slot->StampLatencyStart(start_us);
}

void ApacheDaemonHtmlLatencyAfterServe(
    request_rec* r, const DaemonHtmlServeResult& result, int64 answer_end_us,
    const DaemonHtmlLatencyHistograms* histograms) {
  if (r == nullptr || histograms == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = ExistingAgentClassSlot(r);
  if (slot == nullptr) return;
  switch (result.kind) {
    case DaemonHtmlServeResult::kFallThrough:
      // The origin's page follows; its end of stream records it.
      slot->set_latency_outcome(DaemonHtmlLatencyOutcomeOf(result));
      break;
    case DaemonHtmlServeResult::kFinal:
      // A Markdown answer: recorded only when it counted as a page, with
      // the end stamped before it was handed over (this runs after, still
      // before the request's log line).
      slot->set_latency_outcome(DaemonHtmlLatencyOutcome::kMarkdownServed);
      slot->RecordLatencyOnce(histograms, answer_end_us);
      break;
    case DaemonHtmlServeResult::kAsOrigin:
      // Kept by EmitAsOrigin, and already recorded at the replay's end.
      break;
  }
}

void ApacheRecordDaemonHtmlLatencyPage(
    request_rec* r, const DaemonHtmlLatencyHistograms* histograms) {
  if (r == nullptr || r->main != nullptr || histograms == nullptr) return;
  DaemonHtmlAgentClassSlot* slot = ExistingAgentClassSlot(r);
  // The clock is read only for a sample that will be recorded.
  if (slot == nullptr || !slot->counted() || slot->latency_start_us() <= 0) {
    return;
  }
  slot->RecordLatencyOnce(histograms, DaemonHtmlLatencyNowUs());
}

void SetApacheDaemonHtmlSslVarLookupForTesting(
    char* (*lookup)(apr_pool_t*, server_rec*, conn_rec*, request_rec*, char*)) {
  ssl_var_lookup_for_testing = lookup;
}

bool ApacheDaemonHtmlClientCertificate(request_rec* r) {
  if (r == nullptr || r->connection == nullptr) return false;
  SslVarLookupFn lookup = ssl_var_lookup_for_testing;
  if (lookup == nullptr) {
    lookup = reinterpret_cast<SslVarLookupFn>(
        apr_dynamic_fn_retrieve("ssl_var_lookup"));
  }
  if (lookup == nullptr) return false;  // No mod_ssl: no certificate.
  char name[] = "SSL_CLIENT_VERIFY";
  const char* verify = lookup(r->pool, r->server, r->connection, r, name);
  // NONE (or nothing) is a connection without a client certificate; every
  // other value (SUCCESS, GENEROUS, FAILED:...) is one that presented one.
  return verify != nullptr && *verify != '\0' && strcmp(verify, "NONE") != 0;
}

bool ApacheDaemonHtmlServedFromCache(const request_rec* r) {
  return r != nullptr && r->notes != nullptr &&
         apr_table_get(r->notes, kServedFromCacheNote) != nullptr;
}

ap_filter_t* ApacheDaemonHtmlRewriterFilter(request_rec* r) {
  const GoogleString by_type = StrCat("BYTYPE:", kModPagespeedFilterName);
  for (ap_filter_t* filter = r->output_filters; filter != nullptr;
       filter = filter->next) {
    if (filter->r != r || filter->frec == nullptr ||
        filter->frec->name == nullptr) {
      continue;
    }
    if (StringCaseEqual(filter->frec->name, kModPagespeedFilterName) ||
        StringCaseEqual(filter->frec->name, by_type)) {
      return filter;
    }
  }
  return nullptr;
}

bool ApacheDaemonHtmlUnsafeMethod(const char* method) {
  if (method == nullptr || *method == '\0') return true;
  return strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0 &&
         strcmp(method, "OPTIONS") != 0 && strcmp(method, "TRACE") != 0;
}

GoogleString ApacheDaemonHtmlAjaxMarker(const apr_table_t* headers_in) {
  GoogleString marker;
  if (headers_in != nullptr) {
    apr_table_do(FindAjaxMarker, &marker, headers_in, nullptr);
  }
  return marker;
}

void FillApacheDaemonHtmlRequestFacts(request_rec* r,
                                      ApacheServerContext* context,
                                      const RewriteOptions* options,
                                      const GoogleUrl& url,
                                      DaemonHtmlRequestFacts* facts) {
  // The client's request: an internal redirect re-parses the URI to its
  // target, so the key, the guards and every header read come from the
  // request the client sent (an internal redirect shares its header table).
  const request_rec* client = ClientRequest(r);
  const apr_table_t* in = client->headers_in;
  // The client's method: httpd rewrites the method of some internal
  // redirects to GET.
  facts->method = InstawebContext::ClientMethod(r);
  if (url.IsWebValid()) {
    url.Scheme().CopyToString(&facts->scheme);
  }
  // The Host field as the client sent it, a port included (httpd's own
  // reading when there is none).  A name that is not one of the record's
  // own is neither stored nor served, whatever else the request says.
  const char* host = apr_table_get(in, HttpAttributes::kHost);
  if (host == nullptr) host = client->hostname;
  facts->host = host == nullptr ? "" : host;
  // httpd's normalized, percent-decoded path (r->parsed_uri.path is the
  // buffer httpd decodes in place before any handler runs) and the raw
  // query.  Decoding is lossy at the path/query boundary ("/a%3Fb" decodes
  // to "/a?b"), so a decoded path that could be read as another key is
  // refused below.
  const char* decoded =
      client->parsed_uri.path == nullptr ? "" : client->parsed_uri.path;
  const bool keyable = ApacheDaemonHtmlKeyablePath(decoded);
  facts->path = decoded;
  if (client->parsed_uri.query != nullptr) {
    StrAppend(&facts->path, "?", client->parsed_uri.query);
  }
  facts->site = ApacheDaemonHtmlSiteId(r->server, context);
  // The client URL's agreement, saved at the first request's translate_name
  // and read through the chain: never one a later request computed for its
  // own URL, which would agree with itself.
  // The target as sent must spell the path as the key does: "/a//b" or
  // "/f%6Fo" decode to the key of "/a/b" or "/foo", yet an application that
  // routes on the raw target may answer them differently.
  facts->url_agreed =
      keyable &&
      ApacheDaemonHtmlPathSentAsKeyed(
          client->unparsed_uri == nullptr ? "" : client->unparsed_uri,
          decoded) &&
      InstawebContext::ClientUrlAgreed(r);
  // A subrequest or an internal redirect is evaluated only as one vouched
  // front-controller hop; any other is refused by the engine with its cause.
  const char* cause = nullptr;
  switch (ApacheDaemonHtmlClassifyPass(r, &cause)) {
    case ApacheDaemonHtmlPass::kMain:
      break;
    case ApacheDaemonHtmlPass::kHop:
      facts->front_controller_hop = true;
      break;
    case ApacheDaemonHtmlPass::kInternal:
      facts->internal = true;
      facts->internal_cause = cause;
      break;
  }
  // Every request is bound to the target its handler-entry note names; a
  // request without the note is never stored or served (empty_target).
  facts->internal_target = ApacheDaemonHtmlTarget(r);
  facts->target_required = true;
  facts->target_rewritten =
      facts->front_controller_hop ||
      apr_table_get(r->notes, kTargetRewrittenNote) != nullptr;
  facts->has_authorization = Has(in, HttpAttributes::kAuthorization) ||
                             Has(in, HttpAttributes::kProxyAuthorization);
  // A client certificate is a credential too: an application can answer
  // from its subject (SSL_CLIENT_*) without httpd setting r->user.
  // A user on any request of the chain counts.
  facts->authenticated_user =
      ApacheDaemonHtmlChainUser(r) || ApacheDaemonHtmlClientCertificate(r);
  facts->has_cookie =
      Has(in, HttpAttributes::kCookie) || Has(in, HttpAttributes::kCookie2);
  facts->accept_lines = Lines(in, HttpAttributes::kAccept);
  facts->accept_encoding_lines = Lines(in, HttpAttributes::kAcceptEncoding);
  const std::vector<GoogleString> cache_control =
      Lines(in, HttpAttributes::kCacheControl);
  facts->has_cache_control = !cache_control.empty();
  facts->cache_control = JoinCollection(cache_control, ", ");
  const std::vector<GoogleString> pragma = Lines(in, HttpAttributes::kPragma);
  facts->has_pragma = !pragma.empty();
  facts->pragma = JoinCollection(pragma, ", ");
  // The conditionals as they arrived: the post_read_request hook may have
  // removed them from headers_in.
  const ClientConditionalStash* stash = ApacheClientConditionalStash(r);
  if (stash != nullptr) CopyClientConditionals(*stash, facts);
  facts->has_if_match = Has(in, "If-Match");
  facts->has_if_unmodified_since = Has(in, "If-Unmodified-Since");
  facts->has_range = Has(in, "Range");
  facts->has_if_range = Has(in, "If-Range");
  facts->has_origin = Has(in, HttpAttributes::kOrigin);
  facts->agent_class = ApacheDaemonHtmlAgentClass(
      r, ApacheDaemonHtmlAgentClassAtRequest(context));
  facts->ajax_marker = ApacheDaemonHtmlAjaxMarker(in);
  // For the request guard and the cookie classes (C API 1.15): every
  // request header line, the target as the client sent it, and the Cookie
  // lines.
  facts->request_headers.clear();
  if (in != nullptr) {
    apr_table_do(CollectHeaderLine, &facts->request_headers, in, nullptr);
  }
  facts->raw_path = DaemonHtmlRawRequestPath(
      client->unparsed_uri == nullptr ? "" : client->unparsed_uri);
  facts->cookie_lines = Lines(in, HttpAttributes::kCookie);
  // When the request entered httpd, so never later than the origin's fetch.
  facts->capture_start_ms = apr_time_as_msec(client->request_time);
  // The same mark that keeps the capture from starting: a recording start
  // that ignored it is refused by the engine and counted.
  facts->served_from_cache = ApacheDaemonHtmlServedFromCache(r);
  if (options != nullptr) {
    facts->options_enabled_and_allowed = options->enabled() &&
                                         url.IsWebValid() &&
                                         options->IsAllowed(url.Spec());
    // The <Location>, <Directory> or .htaccess value: read from the same
    // per-directory options at the serve point and at the store.
    facts->agent_optimize = options->agent_optimize();
    facts->ignored_client_directives = options->ignored_client_directives();
    if (OptionContext::Compute(*options, &facts->option_context,
                               &facts->option_signature) !=
        OptionContextStatus::kOk) {
      facts->option_context.clear();
      facts->option_signature.clear();
    }
  }
}

ApacheDaemonHtmlPort::ApacheDaemonHtmlPort(request_rec* r,
                                           DaemonHtmlEngine* engine,
                                           ApacheDaemonHtmlInFlight* in_flight)
    : r_(r), engine_(engine), in_flight_(in_flight) {}

ApacheDaemonHtmlPort::~ApacheDaemonHtmlPort() = default;

void ApacheDaemonHtmlPort::MarkNoCompress() {
  if (!marked_no_compress_) {
    prior_no_gzip_ = apr_table_get(r_->subprocess_env, "no-gzip");
    prior_no_brotli_ = apr_table_get(r_->subprocess_env, "no-brotli");
    marked_no_compress_ = true;
  }
  apr_table_setn(r_->subprocess_env, "no-gzip", "1");
  apr_table_setn(r_->subprocess_env, "no-brotli", "1");
}

void ApacheDaemonHtmlPort::UndoNoCompress() {
  if (!marked_no_compress_) return;
  marked_no_compress_ = false;
  if (prior_no_gzip_ == nullptr) {
    apr_table_unset(r_->subprocess_env, "no-gzip");
  } else {
    apr_table_setn(r_->subprocess_env, "no-gzip", prior_no_gzip_);
  }
  if (prior_no_brotli_ == nullptr) {
    apr_table_unset(r_->subprocess_env, "no-brotli");
  } else {
    apr_table_setn(r_->subprocess_env, "no-brotli", prior_no_brotli_);
  }
}

bool ApacheDaemonHtmlPort::ClearAndEmitAllowlisted(
    const DaemonHtmlServeResult& result, bool head) {
  // Nothing may have gone out yet, and the answer must be one the engine
  // builds; anything else falls through with the request untouched.
  if (r_->sent_bodyct != 0 || r_->bytes_sent != 0 ||
      !ApacheDaemonHtmlServable(r_) ||
      (result.status != HTTP_OK && result.status != HTTP_NOT_MODIFIED)) {
    UndoNoCompress();
    return false;
  }
  in_flight_->Enter();
  ApacheRemoveContentFilters(r_);
  bool unused = false;
  ApplyHeaders(r_, result.headers, /*keep_transport=*/false, &unused);
  r_->status = result.status;
  r_->status_line = nullptr;

  MarkdownFilterContext* filter_context = new MarkdownFilterContext;
  filter_context->lines = result.headers;
  filter_context->engine = engine_;
  apr_pool_cleanup_register(r_->pool, filter_context,
                            DeleteMarkdownFilterContext, apr_pool_cleanup_null);
  ap_add_output_filter(kApacheMarkdownHeadersFilterName, filter_context, r_,
                       r_->connection);

  apr_bucket_alloc_t* alloc = r_->connection->bucket_alloc;
  apr_bucket_brigade* bb = apr_brigade_create(r_->pool, alloc);
  if (!head && result.status == HTTP_OK && !result.body.empty()) {
    // Copied: the result goes away with the handler's stack.
    APR_BRIGADE_INSERT_TAIL(
        bb, apr_bucket_heap_create(result.body.data(), result.body.size(),
                                   nullptr, alloc));
  }
  APR_BRIGADE_INSERT_TAIL(bb, apr_bucket_eos_create(alloc));
  // The latency histograms' end: the answer is complete and handed over; the
  // network write that follows is not the server's time.
  answer_end_us_ = DaemonHtmlLatencyNowUs();
  // Once the headers are in the chain the answer is this one, whatever the
  // network does with it: a failed write is a client that went away.
  ap_pass_brigade(r_->output_filters, bb);
  in_flight_->Leave();
  return true;
}

bool ApacheDaemonHtmlPort::EmitAsOrigin(const DaemonHtmlServeResult& result) {
  // Nothing may have gone out yet; anything else falls through with the
  // request untouched.
  if (r_->sent_bodyct != 0 || r_->bytes_sent != 0 ||
      !ApacheDaemonHtmlServable(r_) || result.status != HTTP_OK ||
      result.kind != DaemonHtmlServeResult::kAsOrigin) {
    return false;
  }
  const char* content_type = nullptr;
  for (const auto& [name, value] : result.headers) {
    if (StringCaseEqual(name, HttpAttributes::kContentType)) {
      content_type = value.c_str();
    }
  }
  if (content_type == nullptr) return false;
  // The type first, as a handler sets it; then the rewriter's own filter
  // instance, which the stored page is replayed to.  Without it there is no
  // answer from the stored page: the type is put back and the request goes
  // to the origin.
  const char* prior_type = r_->content_type;
  ap_set_content_type(r_, apr_pstrdup(r_->pool, content_type));
  ap_filter_t* rewriter = ApacheDaemonHtmlRewriterFilter(r_);
  if (rewriter == nullptr) {
    r_->content_type = prior_type;
    ApacheServerContext* context =
        r_->server == nullptr
            ? nullptr
            : InstawebContext::ServerContextFromServerRec(r_->server);
    Variable* counter =
        context == nullptr || context->statistics() == nullptr
            ? nullptr
            : context->statistics()->FindVariable(kNoRewriterFilterCounter);
    if (counter != nullptr) counter->Add(1);
    return false;
  }
  // The mark first: every recording start reads it.  (The caller holds the
  // in-flight count for the whole serve.)
  apr_table_setn(r_->notes, kServedFromCacheNote, "1");
  // The latency sample's outcome, before the replay: the rewriter records it
  // at the replay's end of stream, inside the ap_pass_brigade below.
  DaemonHtmlAgentClassSlot* slot = ExistingAgentClassSlot(r_);
  if (slot != nullptr) {
    slot->set_latency_outcome(DaemonHtmlLatencyOutcome::kServed);
  }
  for (const auto& [name, value] : result.headers) {
    if (StringCaseEqual(name, HttpAttributes::kContentType)) continue;
    if (StringCaseEqual(name, HttpAttributes::kContentLength)) {
      // The stored page's length: the length of the rewriter's input, which
      // the rewriter's own header handling replaces as on a miss.
      ap_set_content_length(r_, apr_atoi64(value.c_str()));
      continue;
    }
    apr_table_addn(r_->headers_out, apr_pstrdup(r_->pool, name.c_str()),
                   apr_pstrdup(r_->pool, value.c_str()));
  }
  r_->status = HTTP_OK;
  r_->status_line = nullptr;
  apr_bucket_alloc_t* alloc = r_->connection->bucket_alloc;
  apr_bucket_brigade* bb = apr_brigade_create(r_->pool, alloc);
  if (!r_->header_only && !result.body.empty()) {
    // Copied: the result goes away with the handler's stack.
    APR_BRIGADE_INSERT_TAIL(
        bb, apr_bucket_heap_create(result.body.data(), result.body.size(),
                                   nullptr, alloc));
  }
  APR_BRIGADE_INSERT_TAIL(bb, apr_bucket_eos_create(alloc));
  // Once the page is in the chain the answer is this one, whatever the
  // network does with it: a failed write is a client that went away.
  ap_pass_brigade(rewriter, bb);
  return true;
}

namespace {

// The server context of `r` when its HTML cache stores and serves (so an
// unsafe request may invalidate), else null.
ApacheServerContext* UnsafeRequestContext(request_rec* r) {
  ApacheServerContext* context =
      InstawebContext::ServerContextFromServerRec(r->server);
  if (context == nullptr) return nullptr;
  const ApacheConfig* config = context->global_config();
  if (config->unplugged() ||
      !DaemonHtmlCacheServes(config->daemon_html_cache()) ||
      !config->agent_optimize()) {
    return nullptr;
  }
  return context;
}

}  // namespace

void ApacheDaemonHtmlInsertUnsafeFilter(request_rec* r) {
  // Every request of a redirect chain gets the filter: only the one that
  // answers runs it, and the note on the client's request makes it once.
  if (r->main != nullptr ||
      !ApacheDaemonHtmlUnsafeMethod(InstawebContext::ClientMethod(r)) ||
      apr_table_get(ClientRequest(r)->notes, kUnsafeReportedNote) != nullptr ||
      UnsafeRequestContext(r) == nullptr) {
    return;
  }
  ap_add_output_filter(kApacheDaemonHtmlUnsafeFilterName, nullptr, r,
                       r->connection);
}

apr_status_t ApacheDaemonHtmlUnsafeFilter(ap_filter_t* filter,
                                          apr_bucket_brigade* bb) {
  ApacheDaemonHtmlNoteUnsafeRequest(filter->r);
  ap_remove_output_filter(filter);
  return ap_pass_brigade(filter->next, bb);
}

void ApacheDaemonHtmlNoteUnsafeRequest(request_rec* r) {
  // Once per client request, from the request that answers it (the last of
  // an internal redirect chain; the log hook passes the first), on the
  // client's URL with the client's method: httpd sets the method of some
  // internal redirects to GET.
  if (r == nullptr || r->main != nullptr) return;
  while (r->next != nullptr) r = r->next;
  apr_table_t* client_notes = ClientRequest(r)->notes;
  // Once, by the request that answers.  A request that reported at its
  // first brigade and was redirected after it (a handler that sent output
  // first) reported with its own status: the request that answers reports
  // again, from the log hook.
  if (!ApacheDaemonHtmlUnsafeMethod(InstawebContext::ClientMethod(r)) ||
      apr_table_get(r->notes, kUnsafeReporterNote) != nullptr) {
    return;
  }
  apr_table_setn(client_notes, kUnsafeReportedNote, "1");
  apr_table_setn(r->notes, kUnsafeReporterNote, "1");
  ApacheServerContext* context = UnsafeRequestContext(r);
  if (context == nullptr) return;
  const ApacheConfig* config = context->global_config();
  DaemonHtmlEngine* engine = context->daemon_html_engine();
  if (engine == nullptr) return;
  const char* url = InstawebContext::MakeRequestUrl(*config, r);
  GoogleUrl gurl;
  if (url == nullptr || !gurl.Reset(url)) return;
  DaemonHtmlRequestFacts facts;
  FillApacheDaemonHtmlRequestFacts(r, context, /*options=*/nullptr, gurl,
                                   &facts);
  std::vector<GoogleString> location = Lines(r->headers_out, "Location");
  for (const GoogleString& line : Lines(r->err_headers_out, "Location")) {
    location.push_back(line);
  }
  std::vector<GoogleString> content_location =
      Lines(r->headers_out, "Content-Location");
  for (const GoogleString& line :
       Lines(r->err_headers_out, "Content-Location")) {
    content_location.push_back(line);
  }
  // The fence and the removal both run inside the in-flight count, so the
  // engine outlives them at child exit (a threaded MPM included).
  ApacheDaemonHtmlInFlight* in_flight = context->daemon_html_in_flight();
  ApacheDaemonHtmlPort port(r, engine, in_flight);
  in_flight->Enter();
  engine->OnUnsafeRequest(facts, r->status, location, content_location, &port);
  in_flight->Leave();
}

// Inline, on the request's thread, before the request is logged: the live
// conformance provider's settle() relies on it (a logged request's store or
// removal has finished).  Moving it to a runner needs a new signal there.
void ApacheDaemonHtmlPort::RunBlocking(DaemonHtmlCommit commit) {
  in_flight_->Enter();
  commit.Run();
  in_flight_->Leave();
}

DaemonHtmlGraceDecision ApacheDaemonHtmlPort::GraceDecision() const {
  const char* note =
      apr_table_get(ClientRequest(r_)->notes, kGraceDecisionNote);
  if (note == nullptr) return DaemonHtmlGraceDecision::kUndecided;
  return strcmp(note, "leaked") == 0 ? DaemonHtmlGraceDecision::kLeaked
                                     : DaemonHtmlGraceDecision::kServedStale;
}

void ApacheDaemonHtmlPort::SetGraceDecision(DaemonHtmlGraceDecision decision) {
  if (decision == DaemonHtmlGraceDecision::kUndecided) return;
  // The client request's notes outlive every internal redirect of it.
  apr_table_t* notes = const_cast<request_rec*>(ClientRequest(r_))->notes;
  apr_table_setn(
      notes, kGraceDecisionNote,
      decision == DaemonHtmlGraceDecision::kLeaked ? "leaked" : "stale");
}

void ApacheDaemonHtmlPort::NoteHtmlCacheAnswer(const char* answer) {
  if (answer == nullptr) return;
  // A static string: the tables keep the pointer.
  const char* value = strcmp(answer, "grace") == 0     ? "grace"
                      : strcmp(answer, "refresh") == 0 ? "refresh"
                                                       : "fresh";
  apr_table_setn(const_cast<request_rec*>(ClientRequest(r_))->notes,
                 kHtmlCacheAnswerNote, value);
  apr_table_setn(r_->notes, kHtmlCacheAnswerNote, value);
}

void ApacheDaemonHtmlPort::NoteHtmlCacheRule(const GoogleString& rule) {
  // Copied: the value outlives this call in the tables.
  apr_table_set(const_cast<request_rec*>(ClientRequest(r_))->notes,
                kHtmlCacheRuleNote, rule.c_str());
  apr_table_set(r_->notes, kHtmlCacheRuleNote, rule.c_str());
}

void ApacheRemoveContentFilters(request_rec* r) {
  ap_filter_t* filter = r->output_filters;
  while (filter != nullptr) {
    ap_filter_t* next = filter->next;
    if (filter->r == r && filter->frec->ftype < AP_FTYPE_PROTOCOL &&
        !StringCaseEqual(filter->frec->name,
                         kApacheMarkdownHeadersFilterName)) {
      ap_remove_output_filter(filter);
    }
    filter = next;
  }
}

void ApacheApplyMarkdownHeaders(request_rec* r,
                                const DaemonHtmlHeaderLines& lines,
                                bool* transport_conflict) {
  ApplyHeaders(r, lines, /*keep_transport=*/true, transport_conflict);
}

apr_status_t ApacheMarkdownHeadersFilter(ap_filter_t* filter,
                                         apr_bucket_brigade* bb) {
  MarkdownFilterContext* context =
      static_cast<MarkdownFilterContext*>(filter->ctx);
  if (context != nullptr) {
    bool conflict = false;
    ApacheApplyMarkdownHeaders(filter->r, context->lines, &conflict);
    if (conflict && context->engine != nullptr) {
      context->engine->NoteTransportConflict();
    }
  }
  ap_remove_output_filter(filter);
  return ap_pass_brigade(filter->next, bb);
}

}  // namespace net_instaweb

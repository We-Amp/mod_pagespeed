// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Implementation of the nginx Web-Bot-Auth (RFC 9421) wiring -- observe-only
// unless WebBotAuthBotDetection is on, in which case a verified signature also
// classifies the request as an automated client for PageSpeed's own bot
// detection (see ngx_webbotauth_handler.h). This is the FREE verifier -- no
// 401/402, no enforcement, no RSL-CAP, no metering beyond an opt-in counter.
//
// Signer keys come from an operator-LOCAL JWKS file (WebBotAuthKeyDirectoryFile,
// source name "file") and from the cache background warmers fill from one or
// more fetched directories (WebBotAuthKeyDirectoryUrl, each named by its host
// or, for a single directory, by WebBotAuthDirectoryHost), all resolved
// SYNCHRONOUSLY on the request path, which never fetches. The local file takes
// precedence for every keyid that names one of its keys (see
// LocalFirstKeyDirectoryProvider), and a verified-bot name is applied only to
// the key or the source its map entry is bound to (see ClassifyVerified).

#include "ngx_webbotauth_handler.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "ngx_daemon_html.h"
#include "ngx_rewrite_options.h"
#include "ngx_server_context.h"
#include "ngx_webbotauth_header_view.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"
#include "pagespeed/kernel/webbotauth/rsl_cap_token.h"
#include "pagespeed/kernel/webbotauth/rsl_cap_validator.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/key_directory_fetch.h"
#include "pagespeed/system/key_directory_warmers.h"
#include "pagespeed/system/webbotauth_service.h"

namespace net_instaweb {

namespace {

// The index of the $x_verified_bot variable, obtained once at postconfiguration
// (ps_init) so the preaccess handler can store the computed verdict directly,
// making the variable get-handler a no-recompute reader on the common path.
ngx_int_t g_xvb_var_index = NGX_ERROR;

// Hardening: cap the Authorization header length BEFORE parsing an
// RSL-CAP token, so an abusive multi-KB header cannot drive parser work. A real
// RSL-CAP token is well under this; operators can also bound it upstream via
// large_client_header_buffers. Oversized -> treated as no valid token (401).
const size_t kMaxRslCapAuthHeaderBytes = size_t{8} * 1024;

// Case-insensitively find request header `name` (length `name_len`); returns
// its value as a StringPiece backed by the request (valid for the synchronous
// duration of the request), or an empty StringPiece if absent.
StringPiece FindRequestHeader(ngx_http_request_t* r, const char* name,
                              size_t name_len) {
  ngx_list_part_t* part = &r->headers_in.headers.part;
  ngx_table_elt_t* h = static_cast<ngx_table_elt_t*>(part->elts);
  for (ngx_uint_t i = 0;; i++) {
    if (i >= part->nelts) {
      if (part->next == nullptr) {
        break;
      }
      part = part->next;
      h = static_cast<ngx_table_elt_t*>(part->elts);
      i = 0;
    }
    if (h[i].key.len == name_len &&
        ngx_strncasecmp(h[i].key.data,
                        reinterpret_cast<u_char*>(const_cast<char*>(name)),
                        name_len) == 0) {
      return StringPiece(reinterpret_cast<char*>(h[i].value.data),
                         h[i].value.len);
    }
  }
  return StringPiece();
}

using NgxHeaderView =
    NgxWebBotAuthHeaderView<ngx_table_elt_t, ngx_list_part_t, ngx_list_t>;

const char* const kVerifiedBotSuffix = WebBotAuthService::kVerifiedBotSuffix;

// The operator-local key file of one feature, read lazily through the
// process-wide key file cache (see webbotauth::LazyFileKeyDirectory). The
// factory's timer exists before child initialization, where the context's
// own timer is still null.
webbotauth::LazyFileKeyDirectory LocalKeyFile(NgxServerContext* server_context,
                                              const GoogleString& path) {
  return webbotauth::LazyFileKeyDirectory(
      WebBotAuthService::key_file_cache(), server_context->file_system(),
      server_context->factory()->timer(), server_context->message_handler(),
      path);
}

std::vector<GoogleString> WebBotAuthKeySources(
    const NgxRewriteOptions* options) {
  return WebBotAuthService::ConfiguredKeySources(
      options->web_bot_auth_key_directory_file(),
      options->web_bot_auth_key_directory_url(),
      options->web_bot_auth_key_directory_allowlist(),
      options->web_bot_auth_directory_host());
}

std::vector<GoogleString> RslCapKeySources(const NgxRewriteOptions* options) {
  return WebBotAuthService::ConfiguredKeySources(
      options->rsl_cap_key_directory_file(),
      options->rsl_cap_key_directory_url(),
      options->rsl_cap_key_directory_allowlist(),
      options->rsl_cap_directory_host());
}

// Parse the operator verified-bot registry:
// "keyid=name,keyid2@source=name2" (see ParseVerifiedBotMap).
void ParseVerifiedBots(const NgxRewriteOptions* options,
                       webbotauth::VerifiedBotRegistry* reg) {
  webbotauth::ParseVerifiedBotMap(options->web_bot_auth_verified_bots(),
                                  WebBotAuthKeySources(options), reg,
                                  /*diagnostics=*/nullptr);
}

// Classify the current request through the server's Web Bot Auth service.
// The nginx side is only the request view: the method, the authority as
// the client sent it, the raw request target and the header list. Unsigned requests return before any allocation.
webbotauth::WbaOutcome ClassifyRequest(ngx_http_request_t* r,
                                       const WebBotAuthService& service) {
  NgxHeaderView headers(&r->headers_in.headers);
  webbotauth::WbaRequest request;
  if (r->internal) {
    // error_page may have turned the method into GET: the client's is the
    // request line's first token, which no pass rewrites.
    const StringPiece line = str_to_string_piece(r->request_line);
    request.method = line.substr(0, line.find(' '));
  } else {
    request.method = str_to_string_piece(r->method_name);
  }
  // The authority as received, port included; the service normalises it.
  // No authority at all (e.g. a bare HTTP/1.0 request line) leaves it
  // empty, which fails a signed request closed. (ps_determine_host would
  // fall back to the local address there.)
  request.authority = NgxWebBotAuthRawAuthority(
      r->host_start, r->host_end, r->request_line.data, r->request_line.len,
      r->headers_in.host);
  // The raw (unparsed) request target, not nginx's decoded and merged
  // r->uri: a signer covering "@path" signs the bytes it sent.
  request.wire_path = str_to_string_piece(r->unparsed_uri);
  request.headers = &headers;
  return service.Classify(request);
}

// Store `out` into an nginx variable value, allocated from the request pool.
void SetNgxVarValue(ngx_http_request_t* r, ngx_http_variable_value_t* v,
                    const GoogleString& out) {
  u_char* data = static_cast<u_char*>(ngx_pnalloc(r->pool, out.size()));
  if (data == nullptr) {
    v->not_found = 1;
    return;
  }
  ngx_memcpy(data, out.data(), out.size());
  v->valid = 1;
  v->no_cacheable = 0;
  v->not_found = 0;
  v->len = static_cast<unsigned>(out.size());
  v->data = data;
}

// The mark that a client request was classified: a cleanup of the request
// pool that does nothing. An internal redirect keeps the pool, where it
// clears the module contexts.
void ClassifiedMark(void* /*data*/) {}

// Marks the main request `r`. False when it was marked before, or cannot be
// (out of memory): the caller must not classify it then.
bool MarkClassified(ngx_http_request_t* r) {
  for (ngx_pool_cleanup_t* c = r->pool->cleanup; c != nullptr; c = c->next) {
    if (c->handler == ClassifiedMark) {
      return false;
    }
  }
  ngx_pool_cleanup_t* mark = ngx_pool_cleanup_add(r->pool, 0);
  if (mark == nullptr) {
    return false;
  }
  mark->handler = ClassifiedMark;
  return true;
}

}  // namespace

void ps_webbotauth_set_var_index(ngx_int_t index) { g_xvb_var_index = index; }

ngx_int_t ps_webbotauth_preaccess_handler(ngx_http_request_t* r) {
  NgxServerContext* server_context = ps_get_server_context(r);
  if (server_context == nullptr) {
    return NGX_DECLINED;
  }
  NgxRewriteOptions* options = server_context->config();
  // Default OFF: zero-cost fast path when the operator has not enabled it.
  // A context that was never child-initialized (a refused single-process
  // reload) lacks the machinery the classifier may touch, so it declines
  // the same way.
  if (options == nullptr || !options->web_bot_auth() ||
      !server_context->initialized()) {
    return NGX_DECLINED;
  }

  // Subrequests (SSI, mirror, auth_request) are not client requests; the
  // variable get-handler resolves them against the main request's slot.
  if (r != r->main) {
    return NGX_DECLINED;
  }

  // Built at child init whenever WebBotAuth is on; never null here.
  const WebBotAuthService* service = server_context->web_bot_auth_service();
  if (service == nullptr) {
    return NGX_DECLINED;
  }

  // Classify the first pass that gets here only. Internal redirects
  // (error_page, try_files, index, named locations) re-enter this phase for
  // the SAME client request. r->internal does not tell the passes apart: a
  // `rewrite` sets it before the first one. The $x_verified_bot slot stored
  // below persists across internal redirects (same request object).
  if (!MarkClassified(r)) {
    return NGX_DECLINED;
  }

  // Compute the verdict EXACTLY ONCE per client transaction here, and count
  // it once (the opt-in counter, and the statistics when
  // WebBotAuthTelemetry is on).
  const webbotauth::WbaOutcome outcome = ClassifyRequest(r, *service);
  service->Record(outcome);

  // Store the verdict into the indexed $x_verified_bot value so the variable
  // get-handler reads it instead of recomputing (counter and variable now
  // reflect the same single computation).
  if (g_xvb_var_index != NGX_ERROR) {
    ngx_http_variable_value_t* vv = &r->variables[g_xvb_var_index];
    SetNgxVarValue(r, vv, WebBotAuthService::Label(outcome));
  }

  // Observe-only: never block, never alter the request.
  return NGX_DECLINED;
}

ngx_int_t ps_rsl_cap_preaccess_handler(ngx_http_request_t* r) {
  NgxServerContext* server_context = ps_get_server_context(r);
  if (server_context == nullptr) {
    return NGX_DECLINED;
  }
  NgxRewriteOptions* options = server_context->config();
  // Default OFF: zero-cost fast path when the operator has not enabled
  // enforcement. This is the PAID, demand-gated sibling of A1; it stays inert
  // until explicitly turned on. A context that was never child-initialized
  // (a refused single-process reload, or pagespeed unplugged, which skips
  // child init entirely) lacks the timer, caches and statistics the
  // validator path touches, so it declines like the Web Bot Auth handler
  // above.
  if (options == nullptr || !options->rsl_cap_enforcement() ||
      !server_context->initialized()) {
    return NGX_DECLINED;
  }

  // Read the capability token from the Authorization header. Absent/oversized
  // are both treated as "no valid token" -> 401 (the size cap runs BEFORE any
  // parse so an abusive header cannot drive parser work).
  StringPiece auth =
      FindRequestHeader(r, "Authorization", sizeof("Authorization") - 1);
  if (auth.size() > kMaxRslCapAuthHeaderBytes) {
    return NGX_HTTP_UNAUTHORIZED;
  }

  // Resolve issuer keys from the operator-local JWKS file (v1: synchronous, no
  // network), mirroring A1. The path comes ONLY from operator config, never the
  // request. The SSRF-guarded NetFetchKeyDirectory
  // implements the same KeyDirectoryProvider interface and drops in here once
  // an async continuation exists -- it is deferred for the SAME reason A1 defers
  // it: an async fetch cannot complete inline in an nginx phase handler.
  // The file is loaded only when the validator actually asks for a key (a
  // request with no or a malformed token never does), and then from the
  // per-change cache rather than read again.
  webbotauth::LazyFileKeyDirectory local_provider =
      LocalKeyFile(server_context, options->rsl_cap_key_directory_file());

  // Warm-fetch (mirrors Web Bot Auth): when a remote RSL-CAP issuer directory
  // is configured, keys are also read cache-only from the warmed cache, with
  // the same precedence: a kid that names a key in the local file, then the
  // fetched directory, then the local file's single key without a kid. The
  // validator passes rsl_cap_directory_host() to GetKey, the same host the
  // warmer writes under, so the cache key matches. Default-off => local file
  // only.
  webbotauth::KeyDirectoryProvider* provider = &local_provider;
  webbotauth::CachedKeyDirectoryProvider cache_only(
      nullptr, server_context->metadata_cache(), /*realm=*/"rsl",
      /*read_through=*/false);
  webbotauth::LocalFirstKeyDirectoryProvider layered(
      options->rsl_cap_key_directory_file().empty() ? nullptr : &local_provider,
      &cache_only);
  if (!options->rsl_cap_key_directory_url().empty() &&
      !options->rsl_cap_key_directory_allowlist().empty() &&
      !options->rsl_cap_directory_host().empty() &&
      server_context->metadata_cache() != nullptr) {
    provider = &layered;
  }

  webbotauth::RslCapValidator validator(provider);
  webbotauth::RslCapToken token;
  // Use the engine's injectable Timer (unix seconds) rather than time(), so the
  // clock is the single mockable time source the rest of the engine uses.
  // The factory's timer is the same object the context's timer() resolves
  // to after child init, and exists before it.
  const int64_t now_unix_sec =
      server_context->factory()->timer()->NowMs() / Timer::kSecondMs;
  GoogleString key_source;
  std::vector<GoogleString> key_other_sources;
  webbotauth::RslCapStatus status = validator.Validate(
      auth, options->rsl_cap_requested_license(),
      options->rsl_cap_requested_scope(), options->rsl_cap_directory_host(),
      now_unix_sec, &token, &key_source, &key_other_sources);

  // Issuer pin (hardening): when an issuer is configured, an otherwise-authorized
  // token whose iss does not match is rejected as an unknown issuer (401). The
  // core parses iss but leaves it unbound; this binds it at the policy layer.
  // With more than one issuer key source the pin is bound to one of them
  // ("issuer@source"): the token's key must have come from that source, and a
  // pin that names none accepts no token (see RslCapIssuerPinAccepts).
  if (status == webbotauth::RslCapStatus::kAuthorized &&
      !options->rsl_cap_issuer().empty()) {
    const std::vector<GoogleString> sources = RslCapKeySources(options);
    const webbotauth::RslCapIssuerPin pin =
        webbotauth::ParseRslCapIssuerPin(options->rsl_cap_issuer(), sources);
    if (!webbotauth::RslCapIssuerPinAccepts(pin, sources.size(), token.iss,
                                            key_source, &key_other_sources)) {
      status = webbotauth::RslCapStatus::kUnknownIssuer;
    }
  }

  // The verdict->status mapping is a kernel free function (unit-tested without
  // nginx). 0 means "allow" (NGX_DECLINED); 402/401 are returned verbatim and
  // match NGX_HTTP_UNAUTHORIZED (401) and the prior kHttpPaymentRequired (402).
  const int http_status = webbotauth::RslCapStatusToHttpStatus(status);
  return http_status == 0 ? NGX_DECLINED : http_status;
}

ngx_int_t ps_x_verified_bot_variable(ngx_http_request_t* r,
                                     ngx_http_variable_value_t* v,
                                     uintptr_t /*data*/) {
  NgxServerContext* server_context = ps_get_server_context(r);
  if (server_context == nullptr || server_context->config() == nullptr ||
      !server_context->initialized() ||
      !server_context->config()->web_bot_auth()) {
    v->not_found = 1;
    return NGX_OK;
  }

  // On the common path the preaccess handler has already stored the indexed
  // value on the MAIN request, so first resolve against that slot: a
  // subrequest (or a post-internal-redirect evaluation) reuses the verdict
  // computed once for the client transaction instead of re-running the full
  // pipeline (file read + ed25519) per subrequest. The value bytes live in
  // the main request's pool, which outlives every subrequest.
  if (g_xvb_var_index != NGX_ERROR) {
    const ngx_http_variable_value_t* mv = &r->main->variables[g_xvb_var_index];
    if (mv->valid && !mv->not_found && mv->data != nullptr) {
      *v = *mv;
      return NGX_OK;
    }
  }

  // Fallback: the preaccess handler never ran for this transaction (e.g. a
  // phase pipeline that skipped it). Recompute once. (No counter here --
  // only the preaccess handler counts, so a recompute can never
  // double-count.)
  const WebBotAuthService* service = server_context->web_bot_auth_service();
  if (service == nullptr) {
    v->not_found = 1;
    return NGX_OK;
  }
  SetNgxVarValue(r, v, WebBotAuthService::Label(ClassifyRequest(r, *service)));
  return NGX_OK;
}

bool ps_webbotauth_signature_verified(ngx_http_request_t* r) {
  if (g_xvb_var_index == NGX_ERROR || r == nullptr) {
    return false;
  }
  // Resolve against the MAIN request, exactly as ps_x_verified_bot_variable
  // does: the verdict is computed once per client transaction and a subrequest
  // must inherit it rather than see an empty slot.
  const ngx_http_variable_value_t* mv = &r->main->variables[g_xvb_var_index];
  if (!mv->valid || mv->not_found || mv->data == nullptr) {
    // The preaccess handler never ran (WebBotAuth off, or a phase pipeline
    // that skipped it). No opinion -- never recompute here, since this is
    // called on the content path where the verifier's cost budget does not
    // apply.
    return false;
  }
  const StringPiece value(reinterpret_cast<const char*>(mv->data), mv->len);
  // Verified signatures only (WebBotAuthService::SignatureVerified), read
  // back from the label the way the agent class reads it: kSignedAgent's
  // token or "<bot name>" + kVerifiedBotSuffix. An accepted unknown signer
  // ("unverified") and every other token are not verified.
  return NgxDaemonHtmlAgentSignature(/*enabled=*/true, &value,
                                     kVerifiedBotSuffix) ==
         DaemonHtmlAgentSignature::kVerified;
}

DaemonHtmlAgentSignature ps_webbotauth_agent_signature(ngx_http_request_t* r) {
  if (r == nullptr) {
    return DaemonHtmlAgentSignature::kNone;
  }
  // The same switch the preaccess handler reads: off, or a context that
  // cannot verify, means there is no verifier for this request.
  NgxServerContext* server_context = ps_get_server_context(r);
  const bool enabled =
      server_context != nullptr && server_context->config() != nullptr &&
      server_context->initialized() && server_context->config()->web_bot_auth();
  StringPiece value;
  const StringPiece* verdict = nullptr;
  if (enabled && g_xvb_var_index != NGX_ERROR) {
    // The verdict computed once for the client transaction, on the main
    // request; never recomputed here.
    const ngx_http_variable_value_t* mv = &r->main->variables[g_xvb_var_index];
    if (mv->valid && !mv->not_found && mv->data != nullptr) {
      value = StringPiece(reinterpret_cast<const char*>(mv->data), mv->len);
      verdict = &value;
    }
  }
  return NgxDaemonHtmlAgentSignature(enabled, verdict, kVerifiedBotSuffix);
}

namespace {

// A fetched directory whose host is literally "file" has the same source
// name as the local key file. With both configured, "@file" cannot say which
// is meant, so nothing written with it applies. Say so at load.
void WarnIfDirectoryHostIsFile(ngx_log_t* log, const char* host_directive,
                               const char* file_directive,
                               const std::vector<GoogleString>& sources) {
  if (!webbotauth::IsSharedKeySourceName(sources, webbotauth::kKeySourceFile)) {
    return;
  }
  ngx_log_error(NGX_LOG_WARN, log, 0,
                "pagespeed: %s is \"file\", which is also the key source "
                "name of %s; text written \"...@file\" then names neither "
                "and is not applied. Use the directory's host name for %s",
                host_directive, file_directive, host_directive);
}

}  // namespace

void ps_webbotauth_check_key_fetch(const NgxRewriteOptions* options,
                                   ngx_log_t* log) {
  if (options == nullptr || log == nullptr) {
    return;
  }
  const bool wba_remote =
      options->web_bot_auth() &&
      !options->web_bot_auth_key_directory_url().empty() &&
      !options->web_bot_auth_key_directory_allowlist().empty();
  const bool rsl_remote = options->rsl_cap_enforcement() &&
                          !options->rsl_cap_directory_host().empty() &&
                          !options->rsl_cap_key_directory_url().empty() &&
                          !options->rsl_cap_key_directory_allowlist().empty();
  if (!wba_remote && !rsl_remote) {
    return;
  }
  std::vector<GoogleString> list_lines;
  if (wba_remote) {
    CheckKeyDirectoryList(
        "WebBotAuthKeyDirectoryUrl", options->web_bot_auth_key_directory_url(),
        options->web_bot_auth_directory_host(),
        options->web_bot_auth_key_directory_allowlist(), &list_lines);
  }
  if (rsl_remote) {
    CheckKeyDirectoryList(
        "RslCapKeyDirectoryUrl", options->rsl_cap_key_directory_url(),
        options->rsl_cap_directory_host(),
        options->rsl_cap_key_directory_allowlist(), &list_lines);
  }
  for (const GoogleString& line : list_lines) {
    ngx_log_error(NGX_LOG_WARN, log, 0, "pagespeed: %s", line.c_str());
  }
  const KeyDirectoryFetchCheck check = CheckKeyDirectoryFetch(
      options->https_options(), options->fetcher_proxy(),
      options->ssl_cert_file(), options->ssl_cert_directory());
  for (const GoogleString& line : check.StartupLines()) {
    ngx_log_error(NGX_LOG_WARN, log, 0, "pagespeed: %s", line.c_str());
  }
  struct RefreshSetting {
    bool remote;
    const char* name;
    const GoogleString& value;
  };
  const RefreshSetting settings[] = {
      {wba_remote, "WebBotAuthKeyDirectoryRefreshSec",
       options->web_bot_auth_key_directory_refresh_sec()},
      {rsl_remote, "RslCapKeyDirectoryRefreshSec",
       options->rsl_cap_key_directory_refresh_sec()},
  };
  for (const RefreshSetting& setting : settings) {
    bool above_max = false;
    const int64_t sec = webbotauth::KeyDirectoryWarmer::ParseRefreshSec(
        setting.value, &above_max);
    if (setting.remote && above_max) {
      ngx_log_error(NGX_LOG_WARN, log, 0,
                    "pagespeed: %s %s is above the longest supported "
                    "interval; using %d seconds",
                    setting.name, setting.value.c_str(), static_cast<int>(sec));
    }
  }
}

void ps_webbotauth_check_key_sources(const NgxRewriteOptions* options,
                                     ngx_log_t* log) {
  if (options == nullptr || log == nullptr) {
    return;
  }
  if (options->web_bot_auth()) {
    const std::vector<GoogleString> sources = WebBotAuthKeySources(options);
    // A fetched directory's source name for the hints below.
    const std::vector<GoogleString> fetched =
        WebBotAuthService::FetchedKeySources(
            options->web_bot_auth_key_directory_url(),
            options->web_bot_auth_key_directory_allowlist(),
            options->web_bot_auth_directory_host());
    const GoogleString directory_hint =
        fetched.empty() ? GoogleString("<directory host>") : fetched.front();
    WarnIfDirectoryHostIsFile(log, "WebBotAuthDirectoryHost",
                              "WebBotAuthKeyDirectoryFile", sources);
    webbotauth::VerifiedBotRegistry registry;
    webbotauth::VerifiedBotMapDiagnostics diag;
    webbotauth::ParseVerifiedBotMap(options->web_bot_auth_verified_bots(),
                                    sources, &registry, &diag);
    for (const GoogleString& entry : diag.malformed) {
      ngx_log_error(NGX_LOG_WARN, log, 0,
                    "pagespeed: WebBotAuthVerifiedBots entry \"%s\" is not "
                    "keyid=name, skipped",
                    entry.c_str());
    }
    for (const GoogleString& entry : diag.needs_source) {
      ngx_log_error(
          NGX_LOG_WARN, log, 0,
          "pagespeed: WebBotAuthVerifiedBots entry \"%s\" is not a key "
          "thumbprint and names no key source; with more than one key "
          "source configured (WebBotAuthKeyDirectoryFile, and each "
          "directory of WebBotAuthKeyDirectoryUrl) its name is not applied "
          "and requests signed with it classify as signed-agent. Use the "
          "key's JWK thumbprint as the key id, or name the source: "
          "\"%s@file=...\" or \"%s@%s=...\"",
          entry.c_str(), entry.c_str(), entry.c_str(), directory_hint.c_str());
    }
    for (const GoogleString& entry : diag.shared_source) {
      ngx_log_error(NGX_LOG_WARN, log, 0,
                    "pagespeed: WebBotAuthVerifiedBots entry \"%s\" names a "
                    "key source name that two configured key sources have; "
                    "skipped",
                    entry.c_str());
    }
    // A notice, not a warning: this is the form the warning above asks for.
    for (const GoogleString& entry : diag.read_as_qualified) {
      ngx_log_error(
          NGX_LOG_NOTICE, log, 0,
          "pagespeed: WebBotAuthVerifiedBots entry \"%s\" is read as a key "
          "id and the key source after the last \"@\". If that whole text "
          "is the key id, name its key source as well: \"%s@file=...\" or "
          "\"%s@%s=...\"",
          entry.c_str(), entry.c_str(), entry.c_str(), directory_hint.c_str());
    }
    for (const GoogleString& entry : diag.file_suffix_without_file) {
      ngx_log_error(
          NGX_LOG_WARN, log, 0,
          "pagespeed: WebBotAuthVerifiedBots entry \"%s\" ends in "
          "\"@file\" but no WebBotAuthKeyDirectoryFile is configured; the "
          "whole text is read as the key id",
          entry.c_str());
    }
  }
  if (options->rsl_cap_enforcement()) {
    const std::vector<GoogleString> sources = RslCapKeySources(options);
    WarnIfDirectoryHostIsFile(log, "RslCapDirectoryHost",
                              "RslCapKeyDirectoryFile", sources);
    const webbotauth::RslCapIssuerPin pin =
        webbotauth::ParseRslCapIssuerPin(options->rsl_cap_issuer(), sources);
    if (webbotauth::RslCapIssuerPinIsUnbound(pin, sources.size())) {
      ngx_log_error(
          NGX_LOG_WARN, log, 0,
          "pagespeed: RslCapIssuer \"%s\" names no key source; with both "
          "RslCapKeyDirectoryFile and RslCapKeyDirectoryUrl configured "
          "every token is answered 401 until the issuer names the source "
          "its keys come from: \"%s@file\" or \"%s@%s\"",
          pin.issuer.c_str(), pin.issuer.c_str(), pin.issuer.c_str(),
          options->rsl_cap_directory_host().c_str());
    }
    if (!pin.source.empty() && sources.size() > 1 && !pin.shared_source) {
      ngx_log_error(
          NGX_LOG_NOTICE, log, 0,
          "pagespeed: RslCapIssuer \"%s\" is read as issuer \"%s\" with "
          "keys from key source \"%s\". If that whole text is the issuer, "
          "name its key source as well: \"%s@file\" or \"%s@%s\"",
          pin.spec.c_str(), pin.issuer.c_str(), pin.source.c_str(),
          pin.spec.c_str(), pin.spec.c_str(),
          options->rsl_cap_directory_host().c_str());
    }
    const GoogleString& issuer = options->rsl_cap_issuer();
    const GoogleString::size_type at = issuer.rfind('@');
    if (pin.source.empty() && at != GoogleString::npos &&
        webbotauth::SameKeySource(StringPiece(issuer).substr(at + 1),
                                  webbotauth::kKeySourceFile)) {
      ngx_log_error(
          NGX_LOG_WARN, log, 0,
          "pagespeed: RslCapIssuer \"%s\" ends in \"@file\" but no "
          "RslCapKeyDirectoryFile is configured; the whole text is read as "
          "the issuer",
          issuer.c_str());
    }
  }
}

bool ps_webbotauth_counter_map(const GoogleString& path) {
  // Mapped in the master, before workers fork; the MAP_SHARED region is
  // inherited by every worker. A config reload re-runs the master init: with
  // the same path the mapping is kept (NOT re-opened / reset); with another
  // path the new file is mapped, so the workers of the new configuration
  // count in the file it names. The old region is left mapped on purpose:
  // without a master process this is the serving process, and a request
  // being counted at that moment may still write through it. That costs one
  // 4 KB mapping per reload that changes the path.
  if (path.empty()) {
    return false;
  }
  if (!WebBotAuthService::MapCounterFile(
          path, WebBotAuthService::ReplacedCounterMapping::kLeaveMapped)) {
    // Mapping ultimately failed -> every Record* is a silent no-op. Surface it
    // so the silent-disable is observable. Path + errno only; NEVER the token or
    // any secret (none is involved here).
    ngx_log_error(NGX_LOG_WARN, ngx_cycle->log, ngx_errno,
                  "pagespeed: web-bot-auth counter file could not be mapped "
                  "(\"%s\"); the opt-in counter will not record",
                  path.c_str());
    return false;
  }
  return true;
}

void ps_webbotauth_counter_read_token() {
  WebBotAuthService::ReadCounterToken();
}

bool ps_webbotauth_counter_build_response(ngx_http_request_t* r,
                                          ResponseHeaders* headers,
                                          GoogleString* body) {
  NgxServerContext* server_context = ps_get_server_context(r);
  if (server_context == nullptr || server_context->config() == nullptr) {
    return false;
  }
  NgxRewriteOptions* options = server_context->config();
  webbotauth::VerifiedBotRegistry registry;
  ParseVerifiedBots(options, &registry);
  return WebBotAuthService::CounterResponse(
      options->web_bot_auth_public_counter(),
      FindRequestHeader(r, "Authorization", sizeof("Authorization") - 1),
      registry, server_context->timer()->NowMs(), headers, body);
}

}  // namespace net_instaweb

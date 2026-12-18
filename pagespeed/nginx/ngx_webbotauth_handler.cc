// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Implementation of the nginx Web-Bot-Auth (RFC 9421) wiring -- observe-only
// unless WebBotAuthBotDetection is on, in which case a verified signature also
// classifies the request as an automated client for PageSpeed's own bot
// detection (see ngx_webbotauth_handler.h). This is the FREE verifier -- no
// 401/402, no enforcement, no RSL-CAP, no metering beyond an opt-in counter.
//
// Signer keys come from up to two key sources, both resolved SYNCHRONOUSLY on
// the request path: an operator-LOCAL JWKS file (WebBotAuthKeyDirectoryFile,
// source name "file") and the cache a background warmer fills from a fetched
// directory (WebBotAuthKeyDirectoryUrl, source name = WebBotAuthDirectoryHost).
// The request path never fetches. With both configured the local file takes
// precedence for every keyid that names one of its keys (see
// LocalFirstKeyDirectoryProvider), and a verified-bot name is applied only to
// the key or the source its map entry is bound to (see ClassifyVerified).

#include "ngx_webbotauth_handler.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <string_view>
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

// =================================================================
// Web Bot Auth opt-in counter (experimental) state + doc builder
// =================================================================

// The SECRET bearer token gating the EXACT counter document. Read ONCE from the
// environment (PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN) at worker init -- NEVER via
// a config directive (pagespeed config is world-readable). Empty = no token
// configured (the exact doc is then unreachable; only the coarse/404 surfaces
// exist). NEVER logged, echoed, or exposed on any surface.
GoogleString g_wba_counter_token;

// JSON-escape operator-controlled free text (signer names, keyids): escape the
// two structural characters (" and \), ALSO escape < and > (as </>)
// so a `</script>` in an operator name can never break out of a <script> block
// if this doc is ever embedded in HTML (stored-XSS defense -- names are operator
// free text), DROP control characters entirely, and cap the input length on a
// UTF-8 codepoint boundary (a mid-multibyte cut would emit invalid JSON a
// malicious operator could weaponize as denial-of-parsing downstream). Non-ASCII
// bytes otherwise pass through unchanged (valid UTF-8 in a JSON string needs no
// escaping).
std::string CounterJsonEscape(std::string_view in, size_t max_len) {
  size_t n = in.size() > max_len ? max_len : in.size();
  if (n < in.size()) {
    while (n > 0 && (static_cast<unsigned char>(in[n]) & 0xC0) == 0x80) {
      --n;
    }
  }
  std::string out;
  out.reserve(n + 8);
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == '"') {
      out += "\\\"";
    } else if (c == '\\') {
      out += "\\\\";
    } else if (c == '<') {
      out += "\\u003c";
    } else if (c == '>') {
      out += "\\u003e";
    } else if (c < 0x20 || c == 0x7f) {
      continue;  // drop control chars (incl. CR/LF/TAB)
    } else {
      out += static_cast<char>(c);
    }
  }
  return out;
}

// Render a 16-byte boot identity as a canonical RFC-4122 UUID string.
std::string CounterFormatUuid(const uint8_t id[16]) {
  static const char* kHex = "0123456789abcdef";
  std::string s;
  s.reserve(36);
  for (int i = 0; i < 16; ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) s += '-';
    s += kHex[(id[i] >> 4) & 0x0F];
    s += kHex[id[i] & 0x0F];
  }
  return s;
}

// 64-bit hash -> 16 lowercase hex chars (reproducible identifier for a verified
// signer whose keyid is not in the operator registry -- the engine stores only
// the unsalted FNV-1a-64 of the keyid, never the raw keyid).
std::string CounterFormatHashHex(uint64_t h) {
  static const char* kHex = "0123456789abcdef";
  std::string s;
  s.reserve(16);
  for (int shift = 60; shift >= 0; shift -= 4) {
    s += kHex[(h >> shift) & 0x0F];
  }
  return s;
}

// Days since the Unix epoch -> "YYYY-MM-DD" (UTC, Hinnant civil-from-days).
std::string CounterFormatSince(uint64_t unix_day) {
  int64_t z = static_cast<int64_t>(unix_day) + 719468;
  int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  uint64_t doe = static_cast<uint64_t>(z - era * 146097);
  uint64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  int64_t y = static_cast<int64_t>(yoe) + era * 400;
  uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  uint64_t mp = (5 * doy + 2) / 153;
  uint64_t d = doy - (153 * mp + 2) / 5 + 1;
  uint64_t m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04lld-%02llu-%02llu",
                static_cast<long long>(y), static_cast<unsigned long long>(m),
                static_cast<unsigned long long>(d));
  return std::string(buf);
}

// Coarse count tier (~2 significant figures) for the public/unauthenticated
// doc. Fixed, monotone buckets -- the exact cumulative value is never exposed to
// an unauthenticated caller.
const char* CounterCoarseTier(uint64_t n) {
  if (n == 0) return "0";
  if (n < 100) return "1-99";
  if (n < 1000) return "100-999";
  if (n < 10000) return "1k-10k";
  if (n < 100000) return "10k-100k";
  if (n < 1000000) return "100k-1M";
  return "1M+";
}

inline uint64_t CounterLoad(uint64_t& f) {
  return std::atomic_ref<uint64_t>(f).load(std::memory_order_relaxed);
}

// Build the counter doc. `exact` selects the token-gated EXACT doc vs the public
// COARSE doc. The two docs differ deliberately, to minimise fingerprinting on
// the unauthenticated surface:
//   EXACT : {since, boot_id, raw totals, by_signer:[{kid,name?,count}] for
//            EVERY verified signer (registered + hash-only), other_verified_bots}
//   COARSE: {tiered totals, by_signer:[{name,count-tier}] for REGISTERED signers
//            ONLY, other_verified_bots tier} -- no `since` (instance-age
//            fingerprint), no boot_id, no hash-only entries, no exact distinct-
//            signer count, no raw cumulative.
// Verify latency is NEVER on either doc (first-party statistics only). The doc
// is byte-compatible with ModPageSpeed 2.0's identical schema.
std::string BuildCounterDoc(bool exact,
                            const webbotauth::VerifiedBotRegistry& registry) {
  webbotauth::WebBotAuthCounterStats* s = WebBotAuthService::counter_store();

  uint64_t verified = 0, invalid = 0, other = 0, other_bots = 0, since_day = 0;
  uint8_t boot[16] = {0};
  struct Sig {
    uint64_t hash;
    uint64_t count;
  };
  std::vector<Sig> sigs;
  if (s != nullptr) {
    verified = CounterLoad(s->verified_total);
    invalid = CounterLoad(s->invalid_total);
    other = CounterLoad(s->other_total);
    other_bots = CounterLoad(s->other_verified_bots);
    since_day = s->counting_since_unix_day;  // instance identity, set at create
    std::memcpy(boot, s->boot_id, sizeof(boot));
    for (auto& slot : s->signers) {
      uint64_t h = CounterLoad(slot.kid_hash);
      if (h != 0) sigs.push_back({h, CounterLoad(slot.count)});
    }
  }

  std::string doc;
  doc.reserve(256);
  doc += "{";
  bool first_field = true;
  auto sep = [&]() {
    if (!first_field) doc += ",";
    first_field = false;
  };
  if (exact) {
    // `since` and `boot_id` are exact-doc only (both instance fingerprints).
    sep();
    doc += "\"since\":\"";
    doc += CounterFormatSince(since_day);
    doc += "\"";
    sep();
    doc += "\"boot_id\":\"";
    doc += CounterFormatUuid(boot);
    doc += "\"";
  }
  auto count_field = [&](const char* key, uint64_t n) {
    sep();
    doc += "\"";
    doc += key;
    doc += "\":";
    if (exact) {
      doc += std::to_string(n);
    } else {
      doc += "\"";
      doc += CounterCoarseTier(n);
      doc += "\"";
    }
  };
  count_field("verified_total", verified);
  count_field("invalid_total", invalid);
  count_field("other_total", other);
  sep();
  doc += "\"by_signer\":[";
  bool first_sig = true;
  for (const auto& sig : sigs) {
    std::string kid, name;
    registry.ForEach([&](StringPiece k, StringPiece nm) {
      if (webbotauth::HashWebBotAuthKeyid(
              std::string_view(k.data(), k.size())) == sig.hash) {
        kid.assign(k.data(), k.size());
        name.assign(nm.data(), nm.size());
      }
    });
    const bool registered = !kid.empty();
    if (!exact && !registered) {
      // COARSE doc lists REGISTERED signers only (drop hash-only entries; do not
      // reveal the exact distinct-signer count).
      continue;
    }
    if (!registered) {
      // EXACT doc: verified signer not in the operator registry -- identify by
      // the reproducible (unsalted FNV-1a-64) keyid hash.
      kid = "hash:" + CounterFormatHashHex(sig.hash);
    }
    if (!first_sig) doc += ",";
    first_sig = false;
    doc += "{";
    if (exact) {
      doc += "\"kid\":\"";
      doc += CounterJsonEscape(kid, 128);
      doc += "\"";
      if (!name.empty()) {
        doc += ",\"name\":\"";
        doc += CounterJsonEscape(name, 64);
        doc += "\"";
      }
      doc += ",\"count\":";
      doc += std::to_string(sig.count);
    } else {
      // COARSE: name -> tier only (no kid/hash, no raw count).
      doc += "\"name\":\"";
      doc += CounterJsonEscape(name, 64);
      doc += "\",\"count\":\"";
      doc += CounterCoarseTier(sig.count);
      doc += "\"";
    }
    doc += "}";
  }
  doc += "]";
  count_field("other_verified_bots", other_bots);
  doc += "}";
  return doc;
}

std::mutex g_counter_render_mutex;
struct CounterRenderCache {
  std::string body;
  time_t rendered_at = 0;
  bool valid = false;
};
CounterRenderCache g_counter_exact_cache;
CounterRenderCache g_counter_coarse_cache;

// Render the requested doc into a short-lived per-kind cache under a lock, then
// copy it out. Bounds render cost under load; the returned copy is what the
// caller emits (send_out_headers_and_body then copies it again into the request
// pool, so the served bytes outlive both this lock and the local).
void RenderCounterDoc(bool exact,
                      const webbotauth::VerifiedBotRegistry& registry,
                      std::string* out) {
  std::lock_guard<std::mutex> lk(g_counter_render_mutex);
  CounterRenderCache& c =
      exact ? g_counter_exact_cache : g_counter_coarse_cache;
  time_t now = ngx_time();
  if (!c.valid || now - c.rendered_at >= 1) {
    c.body = BuildCounterDoc(exact, registry);
    c.rendered_at = now;
    c.valid = true;
  }
  *out = c.body;
}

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
  request.method = str_to_string_piece(r->method_name);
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

  // Classify ONLY the main request's first (external) pass. Internal
  // redirects (index resolution, error_page, try_files fallbacks) and
  // subrequests (SSI, mirror, auth_request) re-enter this phase for the SAME
  // client transaction; without this guard one signed probe would be
  // re-verified and double-counted, and an @path-covering signature would
  // flip the stored verdict to "unknown" after the URI rewrite. The
  // $x_verified_bot slot stored below persists across internal redirects
  // (same request object), and the variable get-handler resolves subrequests
  // against the main request's slot. (Same guard shape as nginx's mirror
  // module: r == r->main, plus !r->internal.)
  if (r != r->main || r->internal) {
    return NGX_DECLINED;
  }

  // Built at child init whenever WebBotAuth is on; never null here.
  const WebBotAuthService* service = server_context->web_bot_auth_service();
  if (service == nullptr) {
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
  // Positive verdicts only. kSignedAgent formats as its own token;
  // kVerifiedBot formats as "<bot name>" + kVerifiedBotSuffix (Label).
  // kHuman and kUnknown format as their own tokens and are not matched here.
  const StringPiece signed_agent_token(
      webbotauth::VerdictToken(webbotauth::Verdict::kSignedAgent));
  return value == signed_agent_token || value.ends_with(kVerifiedBotSuffix);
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
      !options->web_bot_auth_directory_host().empty() &&
      !options->web_bot_auth_key_directory_url().empty() &&
      !options->web_bot_auth_key_directory_allowlist().empty();
  const bool rsl_remote = options->rsl_cap_enforcement() &&
                          !options->rsl_cap_directory_host().empty() &&
                          !options->rsl_cap_key_directory_url().empty() &&
                          !options->rsl_cap_key_directory_allowlist().empty();
  if (!wba_remote && !rsl_remote) {
    return;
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
          "thumbprint and names no key source; with both "
          "WebBotAuthKeyDirectoryFile and WebBotAuthKeyDirectoryUrl "
          "configured its name is not applied and requests signed with it "
          "classify as signed-agent. Use the key's JWK thumbprint as the "
          "key id, or name the source: \"%s@file=...\" or \"%s@%s=...\"",
          entry.c_str(), entry.c_str(), entry.c_str(),
          options->web_bot_auth_directory_host().c_str());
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
          entry.c_str(), entry.c_str(), entry.c_str(),
          options->web_bot_auth_directory_host().c_str());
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

void ps_webbotauth_counter_map(const GoogleString& path) {
  // Mapped once (in the master, before workers fork); the MAP_SHARED region is
  // inherited by every worker. Idempotent: a config reload re-runs the master
  // init but the mapping already exists, so keep it (do NOT re-open / reset).
  if (WebBotAuthService::counter_store() != nullptr || path.empty()) {
    return;
  }
  const std::string p(path.data(), path.size());
  webbotauth::WebBotAuthCounterStats* store =
      webbotauth::OpenOrCreateWebBotAuthCounter(p);
  WebBotAuthService::SetCounterStore(store);
  if (store == nullptr) {
    // Mapping ultimately failed -> every Record* is a silent no-op. Surface it
    // so the silent-disable is observable. Path + errno only; NEVER the token or
    // any secret (none is involved here).
    ngx_log_error(NGX_LOG_WARN, ngx_cycle->log, ngx_errno,
                  "pagespeed: web-bot-auth counter file could not be mapped "
                  "(\"%s\"); the opt-in counter will not record",
                  p.c_str());
  }
}

void ps_webbotauth_counter_read_token() {
  // Read the secret bearer token from the environment once per worker. Log
  // PRESENCE only -- never the value.
  const char* tok = getenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN");
  if (tok != nullptr && tok[0] != '\0') {
    g_wba_counter_token = tok;
  }
}

bool ps_webbotauth_counter_build_response(ngx_http_request_t* r,
                                          ResponseHeaders* headers,
                                          GoogleString* body) {
  NgxServerContext* server_context = ps_get_server_context(r);
  if (server_context == nullptr || server_context->config() == nullptr) {
    return false;
  }
  NgxRewriteOptions* options = server_context->config();
  const GoogleString& mode = options->web_bot_auth_public_counter();
  const bool public_mode = (mode == "public");
  const bool private_mode = (mode == "private");
  if (!public_mode && !private_mode) {
    // off / unknown: hide (the router should not have reached us, but fail safe).
    return false;
  }

  // Inline bearer-token check against the env-configured secret. The "Bearer "
  // prefix and the length are non-secret (early-exit is fine), but the token
  // bytes are compared in constant time to avoid a timing oracle on the secret.
  StringPiece auth =
      FindRequestHeader(r, "Authorization", sizeof("Authorization") - 1);
  bool token_ok = false;
  if (!g_wba_counter_token.empty() && auth.size() > 0) {
    std::string_view av(auth.data(), auth.size());
    static constexpr std::string_view kBearer = "Bearer ";
    const size_t tok_len = g_wba_counter_token.size();
    if (av.size() == kBearer.size() + tok_len &&
        av.substr(0, kBearer.size()) == kBearer) {
      const char* a = av.data() + kBearer.size();
      const char* b = g_wba_counter_token.data();
      unsigned char diff = 0;
      for (size_t i = 0; i < tok_len; ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
      }
      token_ok = (diff == 0);
    }
  }

  bool exact;
  if (token_ok) {
    exact = true;  // valid token (any non-off mode) -> exact doc
  } else if (public_mode) {
    exact = false;  // public + no/invalid token -> coarse doc
  } else {
    // private + no/invalid token -> hide (the caller declines -> normal 404).
    return false;
  }

  webbotauth::VerifiedBotRegistry registry;
  ParseVerifiedBots(options, &registry);
  RenderCounterDoc(exact, registry, body);

  headers->SetStatusAndReason(HttpStatus::kOK);
  headers->set_major_version(1);
  headers->set_minor_version(1);
  headers->Add(HttpAttributes::kContentType, "application/json");
  // Never let a browser sniff this JSON as HTML (stored-XSS defense in depth).
  headers->Add("X-Content-Type-Options", "nosniff");
  if (exact) {
    headers->Add(HttpAttributes::kCacheControl, "no-store");
  } else {
    headers->Add(HttpAttributes::kCacheControl, "public, max-age=300");
  }
  // Vary: Authorization on BOTH docs. The response CONTENT depends on the token
  // (present -> exact, absent -> coarse/404), so a shared cache must key on
  // Authorization either way -- defense-in-depth against a nonconformant CDN
  // that would ignore no-store on the exact response.
  headers->Add(HttpAttributes::kVary, "Authorization");
  headers->SetDate(server_context->timer()->NowMs());
  return true;
}

}  // namespace net_instaweb

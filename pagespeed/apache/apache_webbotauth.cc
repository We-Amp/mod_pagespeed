// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_webbotauth.h"

#include <cstdlib>
#include <new>
#include <string>

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/system_rewrite_options.h"
// httpd after the module's own headers (see apache_httpd_includes.h).
#include "apr_pools.h"   // NOLINT
#include "apr_tables.h"  // NOLINT
#include "httpd.h"       // NOLINT

namespace net_instaweb {

const char kApacheVerifiedBotEnv[] = "X_VERIFIED_BOT";

namespace {

// The pool user-data key of the stored outcome. A pool's user data is not
// reachable from a client.
const char kOutcomeKey[] = "mod_pagespeed_web_bot_auth_outcome";

// The request the client sent: the first of an internal redirect chain, the
// main request of a subrequest.
const request_rec* ClientRequest(const request_rec* r) {
  while (r->main != nullptr || r->prev != nullptr) {
    r = r->main != nullptr ? r->main : r->prev;
  }
  return r;
}

apr_status_t DestroyOutcome(void* data) {
  static_cast<webbotauth::WbaOutcome*>(data)->~WbaOutcome();
  return APR_SUCCESS;
}

// `value` as the service's join of the lines would read on nginx. httpd
// joins repeated lines of a field with ", " even when one is empty; the
// service's join skips empty lines before the first non-empty one and keeps
// every later separator. So only the ", " an empty leading line left is
// dropped; a trailing one stays, as it does on nginx.
StringPiece DropEmptyLeadingLines(StringPiece value) {
  while (value.size() >= 2 && value[0] == ',' && value[1] == ' ') {
    value.remove_prefix(2);
  }
  return value;
}

// Calls `fn` with the value of every line of `name` (ASCII
// case-insensitive), in table order, without the separators of empty
// leading lines, until it returns false.
template <typename Fn>
void ForEachLine(const apr_table_t* table, StringPiece name, Fn fn) {
  if (table == nullptr) return;
  const apr_array_header_t* array = apr_table_elts(table);
  const apr_table_entry_t* entries =
      reinterpret_cast<const apr_table_entry_t*>(array->elts);
  for (int i = 0; i < array->nelts; ++i) {
    if (entries[i].key == nullptr ||
        !StringCaseEqual(StringPiece(entries[i].key), name)) {
      continue;
    }
    if (!fn(entries[i].val == nullptr
                ? StringPiece()
                : DropEmptyLeadingLines(StringPiece(entries[i].val)))) {
      return;
    }
  }
}

}  // namespace

bool ApacheWebBotAuthHeaderView::HasNonEmpty(StringPiece name) const {
  bool found = false;
  ForEachLine(table_, name, [&found](StringPiece value) {
    found = !value.empty();
    return !found;
  });
  return found;
}

void ApacheWebBotAuthHeaderView::Collect(StringPiece name,
                                         std::vector<StringPiece>* out) const {
  ForEachLine(table_, name, [out](StringPiece value) {
    out->push_back(value);
    return true;
  });
}

namespace {

// The scheme and authority of an absolute-form target ("scheme://authority"
// up to the path, query or fragment), as [authority_begin, authority_end)
// offsets. False for any other form.
bool AbsoluteFormAuthority(StringPiece target, size_t* begin, size_t* end) {
  if (target.empty() || target[0] == '/' || target[0] == '*') return false;
  const size_t separator = target.find("://");
  if (separator == StringPiece::npos || separator == 0) return false;
  for (size_t i = 0; i < separator; ++i) {
    const char c = target[i];
    const bool scheme_char = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                             (c >= '0' && c <= '9') || c == '+' || c == '-' ||
                             c == '.';
    if (!scheme_char) return false;
  }
  *begin = separator + 3;
  *end = target.find_first_of("/?#", *begin);
  if (*end == StringPiece::npos) *end = target.size();
  return true;
}

}  // namespace

StringPiece ApacheWebBotAuthRawAuthority(StringPiece unparsed_uri,
                                         const char* host) {
  size_t begin = 0;
  size_t end = 0;
  if (AbsoluteFormAuthority(unparsed_uri, &begin, &end)) {
    StringPiece authority = unparsed_uri.substr(begin, end - begin);
    const size_t at = authority.rfind('@');
    if (at != StringPiece::npos) authority.remove_prefix(at + 1);
    return authority;
  }
  return host == nullptr ? StringPiece() : StringPiece(host);
}

StringPiece ApacheWebBotAuthWirePath(StringPiece unparsed_uri) {
  size_t begin = 0;
  size_t end = 0;
  if (AbsoluteFormAuthority(unparsed_uri, &begin, &end)) {
    return unparsed_uri.substr(end);
  }
  return unparsed_uri;
}

const webbotauth::WbaOutcome* ApacheWebBotAuthOutcome(const request_rec* r) {
  if (r == nullptr) return nullptr;
  const request_rec* client = ClientRequest(r);
  void* data = nullptr;
  if (client->pool == nullptr ||
      apr_pool_userdata_get(&data, kOutcomeKey, client->pool) != APR_SUCCESS) {
    return nullptr;
  }
  return static_cast<const webbotauth::WbaOutcome*>(data);
}

void ApacheWebBotAuthClassify(request_rec* r,
                              const WebBotAuthService* service) {
  if (r == nullptr || service == nullptr || r->main != nullptr) return;
  const webbotauth::WbaOutcome* outcome = ApacheWebBotAuthOutcome(r);
  if (outcome == nullptr) {
    // An internal redirect shares its client request's pool, so an outcome
    // stored there is found above; one without it was never classified, and
    // only the client pass itself is.
    if (r->prev != nullptr) return;
    ApacheWebBotAuthHeaderView headers(r->headers_in);
    webbotauth::WbaRequest request;
    request.method = r->method == nullptr ? StringPiece() : r->method;
    const StringPiece target =
        r->unparsed_uri == nullptr ? StringPiece() : r->unparsed_uri;
    request.authority = ApacheWebBotAuthRawAuthority(
        target, r->headers_in == nullptr
                    ? nullptr
                    : apr_table_get(r->headers_in, "Host"));
    request.wire_path = ApacheWebBotAuthWirePath(target);
    request.headers = &headers;
    void* memory = apr_palloc(r->pool, sizeof(webbotauth::WbaOutcome));
    if (memory == nullptr) return;
    webbotauth::WbaOutcome* stored =
        new (memory) webbotauth::WbaOutcome(service->Classify(request));
    apr_pool_userdata_setn(stored, kOutcomeKey, DestroyOutcome, r->pool);
    service->Record(*stored);
    outcome = stored;
  }
  if (r->subprocess_env != nullptr) {
    apr_table_set(r->subprocess_env, kApacheVerifiedBotEnv,
                  WebBotAuthService::Label(*outcome).c_str());
  }
}

DaemonHtmlAgentSignature ApacheWebBotAuthAgentSignature(const request_rec* r,
                                                        bool enabled) {
  if (!enabled) return WebBotAuthService::AgentSignature(false, nullptr);
  const webbotauth::WbaOutcome* outcome = ApacheWebBotAuthOutcome(r);
  return WebBotAuthService::AgentSignature(
      true, outcome == nullptr ? nullptr : &outcome->verdict);
}

void ApacheApplyWebBotAuthVerdict(const request_rec* r,
                                  const SystemRewriteOptions* options,
                                  RewriteDriver* driver) {
  if (options == nullptr || driver == nullptr || !options->web_bot_auth() ||
      !options->web_bot_auth_bot_detection()) {
    return;
  }
  const webbotauth::WbaOutcome* outcome = ApacheWebBotAuthOutcome(r);
  if (outcome != nullptr &&
      (outcome->verdict == webbotauth::Verdict::kSignedAgent ||
       outcome->verdict == webbotauth::Verdict::kVerifiedBot)) {
    driver->SetWebBotAuthVerdict(true);
  }
}

GoogleString ApacheWebBotAuthCounterPath(
    const std::vector<const SystemRewriteOptions*>& options) {
  bool wanted = false;
  GoogleString cache_dir;
  for (const SystemRewriteOptions* opt : options) {
    if (opt == nullptr) continue;
    const GoogleString& mode = opt->web_bot_auth_public_counter();
    if (opt->web_bot_auth() || mode == "public" || mode == "private") {
      wanted = true;
    }
    if (cache_dir.empty() && !opt->file_cache_path().empty()) {
      cache_dir = opt->file_cache_path();
    }
  }
  if (!wanted) return GoogleString();
  const char* env_file = getenv("PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE");
  if (env_file != nullptr && env_file[0] != '\0') return env_file;
  if (cache_dir.empty()) return GoogleString();
  return webbotauth::WebBotAuthCounterPath(
      std::string(cache_dir.data(), cache_dir.size()));
}

bool ApacheWebBotAuthCounterResponse(const request_rec* r,
                                     const SystemRewriteOptions* options,
                                     const WebBotAuthService* service,
                                     int64_t now_ms, ResponseHeaders* headers,
                                     GoogleString* body) {
  if (r == nullptr || options == nullptr) return false;
  webbotauth::VerifiedBotRegistry parsed;
  const webbotauth::VerifiedBotRegistry* registry = &parsed;
  if (service != nullptr) {
    registry = &service->registry();
  } else {
    webbotauth::ParseVerifiedBotMap(
        options->web_bot_auth_verified_bots(),
        WebBotAuthService::ConfiguredKeySources(
            options->web_bot_auth_key_directory_file(),
            options->web_bot_auth_key_directory_url(),
            options->web_bot_auth_key_directory_allowlist(),
            options->web_bot_auth_directory_host()),
        &parsed, /*diagnostics=*/nullptr);
  }
  const char* authorization =
      r->headers_in == nullptr ? nullptr
                               : apr_table_get(r->headers_in, "Authorization");
  return WebBotAuthService::CounterResponse(
      options->web_bot_auth_public_counter(),
      authorization == nullptr ? StringPiece() : StringPiece(authorization),
      *registry, now_ms, headers, body);
}

void ApacheWebBotAuthWarnUnsupported(
    const std::vector<const SystemRewriteOptions*>& options,
    MessageHandler* handler) {
  for (const SystemRewriteOptions* opt : options) {
    if (opt == nullptr || !opt->web_bot_auth() ||
        opt->web_bot_auth_key_directory_url().empty()) {
      continue;
    }
    handler->Message(kWarning,
                     "WebBotAuthKeyDirectoryUrl %s is not fetched on Apache "
                     "yet; only WebBotAuthKeyDirectoryFile supplies keys",
                     opt->web_bot_auth_key_directory_url().c_str());
  }
}

bool ApacheWebBotAuthMapCounter(const GoogleString& path,
                                MessageHandler* handler) {
  // The path the current mapping is of. A configuration pass with the same
  // path keeps it; one with another path (a graceful restart that changed
  // it) maps the new file and unmaps the old one in this parent process.
  // Children of the earlier generation keep their own copy of the mapping.
  static GoogleString* const mapped_path = new GoogleString;
  webbotauth::WebBotAuthCounterStats* old = WebBotAuthService::counter_store();
  if (path.empty() || (old != nullptr && path == *mapped_path)) {
    return true;
  }
  webbotauth::WebBotAuthCounterStats* store =
      webbotauth::OpenOrCreateWebBotAuthCounter(
          std::string(path.data(), path.size()));
  WebBotAuthService::SetCounterStore(store);
  *mapped_path = store == nullptr ? GoogleString() : path;
  if (old != nullptr) {
    webbotauth::CloseWebBotAuthCounter(old);
  }
  if (store == nullptr) {
    handler->Message(kWarning,
                     "web-bot-auth counter file could not be mapped (\"%s\"); "
                     "the opt-in counter will not record",
                     path.c_str());
    return false;
  }
  return true;
}

}  // namespace net_instaweb

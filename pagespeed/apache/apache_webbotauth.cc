// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_webbotauth.h"

#include <unistd.h>

#include <cstdint>
#include <cstdlib>
#include <new>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "pagespeed/apache/apache_child_exit.h"
#include "pagespeed/apache/apache_config.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/apache/apache_server_context.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/webbotauth/authority.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/key_directory_list.h"
#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"
#include "pagespeed/kernel/webbotauth/webbotauth_counter_store.h"
#include "pagespeed/system/key_directory_fetch.h"
#include "pagespeed/system/key_directory_warmers.h"
#include "pagespeed/system/system_caches.h"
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
  if (ApacheChildEndsInRequest()) return APR_SUCCESS;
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
    // The authority as received, port included: httpd's r->hostname has
    // lost the port.
    const char* host = r->headers_in == nullptr
                           ? nullptr
                           : apr_table_get(r->headers_in, "Host");
    StringPiece target_authority;
    StringPiece wire_path;
    if (webbotauth::SplitRequestTarget(target, &target_authority, &wire_path)) {
      request.authority = target_authority;
    } else if (host != nullptr) {
      request.authority = host;
    }
    request.wire_path = wire_path;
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
      WebBotAuthService::SignatureVerified(outcome->verdict)) {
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

void ApacheWebBotAuthCheckKeyFetch(
    const std::vector<const SystemRewriteOptions*>& options,
    MessageHandler* handler) {
  std::vector<GoogleString> lines;
  for (const SystemRewriteOptions* opt : options) {
    if (opt == nullptr || !opt->web_bot_auth() ||
        opt->web_bot_auth_key_directory_url().empty() ||
        opt->web_bot_auth_key_directory_allowlist().empty()) {
      continue;
    }
    CheckKeyDirectoryList("WebBotAuthKeyDirectoryUrl",
                          opt->web_bot_auth_key_directory_url(),
                          opt->web_bot_auth_directory_host(),
                          opt->web_bot_auth_key_directory_allowlist(), &lines);
    const KeyDirectoryFetchCheck check =
        CheckKeyDirectoryFetch(opt->https_options(), opt->fetcher_proxy(),
                               opt->ssl_cert_file(), opt->ssl_cert_directory());
    for (GoogleString& line : check.StartupLines()) {
      lines.push_back(std::move(line));
    }
    bool above_max = false;
    const int64_t sec = webbotauth::KeyDirectoryWarmer::ParseRefreshSec(
        opt->web_bot_auth_key_directory_refresh_sec(), &above_max);
    if (above_max) {
      lines.push_back(StrCat("WebBotAuthKeyDirectoryRefreshSec ",
                             opt->web_bot_auth_key_directory_refresh_sec(),
                             " is above the longest supported interval; "
                             "using ",
                             Integer64ToString(sec), " seconds"));
    }
  }
  // Servers that share a configuration would repeat the same line.
  std::set<GoogleString> logged;
  for (const GoogleString& line : lines) {
    if (logged.insert(line).second) {
      handler->Message(kWarning, "%s", line.c_str());
    }
  }
}

namespace {

// This child process's warmers; null until the first starts.
KeyDirectoryWarmers* g_key_directory_warmers = nullptr;

apr_status_t StopKeyDirectoryWarmers(void* /*data*/) {
  if (ApacheChildEndsInRequest()) return APR_SUCCESS;
  delete g_key_directory_warmers;
  g_key_directory_warmers = nullptr;
  return APR_SUCCESS;
}

}  // namespace

void ApacheWebBotAuthStartWarmers(
    ApacheRewriteDriverFactory* factory,
    const std::vector<ApacheServerContext*>& contexts, apr_pool_t* child_pool) {
  if (factory == nullptr || child_pool == nullptr) return;
  for (ApacheServerContext* context : contexts) {
    if (context == nullptr) continue;
    ApacheConfig* opt = context->global_config();
    if (opt == nullptr || opt->unplugged() || !opt->web_bot_auth() ||
        opt->web_bot_auth_key_directory_url().empty() ||
        opt->web_bot_auth_key_directory_allowlist().empty()) {
      continue;
    }
    std::vector<webbotauth::KeyDirectoryEntry> directories;
    GoogleString error;
    if (!webbotauth::ParseKeyDirectoryList(
            opt->web_bot_auth_key_directory_url(),
            opt->web_bot_auth_directory_host(), &directories, &error)) {
      continue;  // the parent logged it (ApacheWebBotAuthCheckKeyFetch)
    }
    KeyDirectoryWarmerSite site;
    site.cache = context->metadata_cache();
    // Children on this FileCachePath share one lease per directory.
    site.lock_manager = factory->caches()->GetLockManager(opt);
    site.statistics = context->statistics();
    site.thread_system = context->thread_system();
    site.timer = context->timer();
    site.handler = factory->message_handler();
    site.fetch_https = opt->https_options();
    site.fetcher_proxy = opt->fetcher_proxy();
    site.ssl_cert_file = opt->ssl_cert_file();
    site.ssl_cert_dir = opt->ssl_cert_directory();
    site.cache_path = opt->file_cache_path();
    if (g_key_directory_warmers == nullptr) {
      g_key_directory_warmers = new KeyDirectoryWarmers;
      // Child exit destroys the child pool before the factory goes, so the
      // warmers are joined while the caches they write into still exist.
      apr_pool_cleanup_register(child_pool, nullptr, StopKeyDirectoryWarmers,
                                apr_pool_cleanup_null);
    }
    // Spread the children's fetches over the first half minute.
    g_key_directory_warmers->Start(
        site, "wba", directories, opt->web_bot_auth_key_directory_allowlist(),
        opt->web_bot_auth_key_directory_refresh_sec(),
        static_cast<int64_t>(getpid()) % 30);
  }
}

size_t ApacheWebBotAuthWarmerCount() {
  return g_key_directory_warmers == nullptr ? 0
                                            : g_key_directory_warmers->size();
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

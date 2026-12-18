// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Web Bot Auth (RFC 9421) on Apache: the request view the shared service
// (pagespeed/system/webbotauth_service.h) classifies, and where its verdict
// goes. Off by default (ModPagespeedWebBotAuth). The verdict is observe-only
// unless WebBotAuthBotDetection is also on: it labels the request and never
// blocks or alters it.
//
// The client request is classified once, in the post_read_request hook,
// and the outcome is kept in the client request's pool, which an internal
// redirect shares. Subrequests and internal redirects read that outcome and
// are never classified or counted again. Every pass of the request carries
// the verdict in the X_VERIFIED_BOT environment variable (the verdict token,
// or "<name>, ed25519-verified" for a verified bot), for LogFormat %{...}e,
// mod_headers and the like.

#ifndef PAGESPEED_APACHE_APACHE_WEBBOTAUTH_H_
#define PAGESPEED_APACHE_APACHE_WEBBOTAUTH_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/webbotauth_service.h"

struct apr_pool_t;
struct apr_table_t;
struct request_rec;

namespace net_instaweb {

class ApacheRewriteDriverFactory;
class ApacheServerContext;
class MessageHandler;
class ResponseHeaders;
class RewriteDriver;
class SystemRewriteOptions;

// The environment variable that carries the verdict.
extern const char kApacheVerifiedBotEnv[];

// The request's header table as the service's HeaderView. httpd keeps the
// fields in the order it read them and joins repeated lines of one field
// with ", ", as RFC 9110 reads them; the separators empty leading lines
// leave are dropped, so the service reads what it reads on nginx.
class ApacheWebBotAuthHeaderView : public webbotauth::HeaderView {
 public:
  explicit ApacheWebBotAuthHeaderView(const apr_table_t* table)
      : table_(table) {}

  bool HasNonEmpty(StringPiece name) const override;
  void Collect(StringPiece name, std::vector<StringPiece>* out) const override;

 private:
  const apr_table_t* const table_;
};

// Classifies `r` and counts it, once per client request: only for a request
// that is neither a subrequest nor an internal redirect, and only when no
// outcome is stored yet. Every pass then gets X_VERIFIED_BOT. A null
// `service` (Web Bot Auth off) does nothing.
void ApacheWebBotAuthClassify(request_rec* r, const WebBotAuthService* service);

// The outcome stored for `r`'s client request, or null when none is.
const webbotauth::WbaOutcome* ApacheWebBotAuthOutcome(const request_rec* r);

// What the stored outcome means for the request's agent class: none when
// Web Bot Auth is off (`enabled` false), not ready when no outcome is
// stored.
DaemonHtmlAgentSignature ApacheWebBotAuthAgentSignature(const request_rec* r,
                                                        bool enabled);

// With WebBotAuth and WebBotAuthBotDetection on, tells `driver` that the
// client request carried a signature that verified. Call after the driver's
// SetRequestHeaders, which would discard it.
void ApacheApplyWebBotAuthVerdict(const request_rec* r,
                                  const SystemRewriteOptions* options,
                                  RewriteDriver* driver);

// The opt-in counter file every child process shares: the path from
// PAGESPEED_WEB_BOT_AUTH_COUNTER_FILE, else one under the first
// FileCachePath, when any server has WebBotAuth on or a counter mode other
// than off; empty otherwise.
GoogleString ApacheWebBotAuthCounterPath(
    const std::vector<const SystemRewriteOptions*>& options);

// The opt-in counter endpoint's answer for `r`
// (WebBotAuthService::CounterResponse): false to leave the request to httpd,
// which then answers as for any missing file. Call only for a GET or HEAD
// of WebBotAuthService::kCounterPath on a server whose counter mode is
// public or private. `service` is the server's, null when Web Bot Auth is
// off; the registered names then come from the options.
bool ApacheWebBotAuthCounterResponse(const request_rec* r,
                                     const SystemRewriteOptions* options,
                                     const WebBotAuthService* service,
                                     int64_t now_ms, ResponseHeaders* headers,
                                     GoogleString* body);

// Logs, once per distinct line, what the startup check of fetched key
// directories finds for the servers that have Web Bot Auth on with
// WebBotAuthKeyDirectoryUrl and WebBotAuthKeyDirectoryAllowlist set: a list
// that does not parse, a URL off the allowlist, fetch settings that turn
// key-directory fetches off, a refresh setting above the longest supported
// interval. Called in the parent, where nothing is fetched.
void ApacheWebBotAuthCheckKeyFetch(
    const std::vector<const SystemRewriteOptions*>& options,
    MessageHandler* handler);

// Starts the background key-directory warmers of this child process: one
// per fetched key directory and cache path, for each of `contexts` that has
// Web Bot Auth on with fetched directories configured, after the factory's
// ChildInit (the caches and the lock managers exist then). They are stopped
// and joined when `child_pool`, the child process's pool, is destroyed at
// child exit, before the factory goes. Children on one cache path take
// turns through each directory's lease in that path's lock manager, so a
// directory is fetched once per refresh for the cache path; the root
// process never fetches. Call once per child.
void ApacheWebBotAuthStartWarmers(
    ApacheRewriteDriverFactory* factory,
    const std::vector<ApacheServerContext*>& contexts, apr_pool_t* child_pool);

// The number of warmers running in this process (for tests).
size_t ApacheWebBotAuthWarmerCount();

// Maps the counter file at `path` in the parent before children start.
// A later configuration pass with the same path keeps the mapping; one with
// another path replaces it and unmaps the old one. Returns false, after
// logging a warning, when the file cannot be mapped (nothing is counted
// then).
bool ApacheWebBotAuthMapCounter(const GoogleString& path,
                                MessageHandler* handler);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_WEBBOTAUTH_H_

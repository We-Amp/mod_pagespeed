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

#include <cstdint>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/webbotauth_service.h"

struct apr_table_t;
struct request_rec;

namespace net_instaweb {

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

// The authority the request named, as received: the authority of an
// absolute-form request target (`unparsed_uri`, r->unparsed_uri), without
// any user information, else the Host header (`host`), port included.
// httpd's r->hostname is not used: it has lost the port.
StringPiece ApacheWebBotAuthRawAuthority(StringPiece unparsed_uri,
                                         const char* host);

// The request target's path as sent: `unparsed_uri` without the scheme and
// authority of an absolute-form target. The service drops any query.
StringPiece ApacheWebBotAuthWirePath(StringPiece unparsed_uri);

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

// Logs a warning for each server that has Web Bot Auth on with a fetched key
// directory configured (WebBotAuthKeyDirectoryUrl): Apache does not fetch
// key directories yet, so only WebBotAuthKeyDirectoryFile supplies keys.
void ApacheWebBotAuthWarnUnsupported(
    const std::vector<const SystemRewriteOptions*>& options,
    MessageHandler* handler);

// Maps the counter file at `path` in the parent before children start.
// A later configuration pass with the same path keeps the mapping; one with
// another path replaces it and unmaps the old one. Returns false, after
// logging a warning, when the file cannot be mapped (nothing is counted
// then).
bool ApacheWebBotAuthMapCounter(const GoogleString& path,
                                MessageHandler* handler);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_WEBBOTAUTH_H_

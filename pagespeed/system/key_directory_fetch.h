// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The server side of Web Bot Auth / RSL-CAP key-directory fetches:
//  - CurlKeyDirectoryTransport, the dedicated curl transport they go over
//    (its own CurlUrlAsyncFetcher, independent of the fetcher that serves
//    origin fetches, used only through FetchPinned());
//  - CheckKeyDirectoryFetch(), the startup check of a server's fetch
//    settings.
//
// Key-directory fetches always verify the server certificate and host name,
// whatever the server's other fetch settings say. A configuration that would
// weaken this for key-directory fetches is refused at startup: key-directory
// fetches are then disabled for that server (one log line), and a local key
// file still works. SslCertFile and SslCertDirectory choose the trust
// anchors; without them libcurl's default store is used.

#ifndef PAGESPEED_SYSTEM_KEY_DIRECTORY_FETCH_H_
#define PAGESPEED_SYSTEM_KEY_DIRECTORY_FETCH_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"

namespace net_instaweb {

class AsyncFetch;
class CurlUrlAsyncFetcher;
class MessageHandler;
class Statistics;
class ThreadSystem;
class Timer;

// A dedicated curl fetcher for key-directory fetches. It has no proxy, and
// every fetch goes through CurlUrlAsyncFetcher::FetchPinned().
class CurlKeyDirectoryTransport : public webbotauth::KeyDirectoryTransport {
 public:
  // `ssl_cert_file` and `ssl_cert_dir` (either may be empty) are the trust
  // anchors. Owns none of its pointer arguments.
  CurlKeyDirectoryTransport(ThreadSystem* thread_system, Timer* timer,
                            MessageHandler* handler,
                            const GoogleString& ssl_cert_file,
                            const GoogleString& ssl_cert_dir);
  ~CurlKeyDirectoryTransport() override;

  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override;

  // Stops the fetcher's thread and completes what is in flight.
  void ShutDown();

 private:
  std::unique_ptr<CurlUrlAsyncFetcher> fetcher_;
};

// Returns the first FetchHttps token that relaxes certificate or host-name
// checks (any whole token starting with "allow_", compared without case),
// or an empty string. Tokens are comma-separated; a token that only contains
// such a word ("disallow_self_signed") does not count.
GoogleString RelaxingFetchHttpsToken(StringPiece fetch_https);

// What the startup check found for one server.
struct KeyDirectoryFetchCheck {
  // The FetchHttps token that disables key-directory fetches; empty when
  // they are allowed.
  GoogleString refusing_token;
  // FetcherProxy or a proxy from the environment is set: key-directory
  // fetches go direct anyway.
  bool proxy_set = false;
  // The trust anchors (SslCertFile / SslCertDirectory, else libcurl's
  // default store) can be read.
  bool ca_store_found = true;

  bool allowed() const { return refusing_token.empty(); }
  // The lines to log at startup, one per finding, as warnings.
  std::vector<GoogleString> StartupLines() const;
};

KeyDirectoryFetchCheck CheckKeyDirectoryFetch(StringPiece fetch_https,
                                              StringPiece fetcher_proxy,
                                              StringPiece ssl_cert_file,
                                              StringPiece ssl_cert_dir);

// The statistic that is 1 while key-directory fetches are off for at least
// one server because of the check above, and 0 otherwise. Each
// configuration load starts with new statistics, so after a reload it
// reflects the configuration loaded.
extern const char kKeyDirectoryFetchDisabled[];

// Registers kKeyDirectoryFetchDisabled with `statistics`.
void InitKeyDirectoryFetchStats(Statistics* statistics);

// Sets kKeyDirectoryFetchDisabled to 1 in `statistics` (when not null) if
// `check` turns key-directory fetches off; leaves it alone otherwise, so one
// server with fetches off keeps it at 1.
void RecordKeyDirectoryFetchCheck(const KeyDirectoryFetchCheck& check,
                                  Statistics* statistics);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_KEY_DIRECTORY_FETCH_H_

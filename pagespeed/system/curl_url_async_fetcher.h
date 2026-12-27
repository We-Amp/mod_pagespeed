/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#ifndef PAGESPEED_SYSTEM_CURL_URL_ASYNC_FETCHER_H_
#define PAGESPEED_SYSTEM_CURL_URL_ASYNC_FETCHER_H_

#include <curl/curl.h>

#include <atomic>
#include <memory>
#include <vector>

#include "net/instaweb/http/public/url_async_fetcher.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/pool.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/system/curl_fetch.h"
#include "pagespeed/system/https_fetch_options.h"

namespace net_instaweb {

class AbstractMutex;
class AsyncFetch;
class MessageHandler;
class ResponseHeaders;
class Statistics;
class Timer;
class Variable;
class UpDownCounter;

struct CurlStats {
  static const char kCurlFetchRequestCount[];
  static const char kCurlFetchByteCount[];
  static const char kCurlFetchTimeDurationMs[];
  static const char kCurlFetchCancelCount[];
  static const char kCurlFetchActiveCount[];
  static const char kCurlFetchTimeoutCount[];
  static const char kCurlFetchFailureCount[];
  static const char kCurlFetchCertErrors[];
  static const char kCurlFetchReadCalls[];
  static const char kCurlFetchUltimateSuccess[];
  static const char kCurlFetchUltimateFailure[];
  static const char kCurlFetchLastCheckTimestampMs[];
};

class CurlUrlAsyncFetcher : public UrlAsyncFetcher {
 public:
  CurlUrlAsyncFetcher(const char* proxy, ThreadSystem* thread_system,
                      Statistics* statistics, Timer* timer, int64 timeout_ms,
                      MessageHandler* handler);

  ~CurlUrlAsyncFetcher() override;

  static void InitStats(Statistics* statistics);

  void ShutDown() override;

  bool SupportsHttps() const override { return allow_https(); }

  void Fetch(const GoogleString& url, MessageHandler* message_handler,
             AsyncFetch* callback) override;

  // Fetches `url` over the unix-domain socket at `socket_path` instead of a
  // TCP connection; the URL's host is ignored for routing (use
  // "http://localhost/<path>").  `timeout_ms` (> 0) and
  // `max_response_body_bytes` (> 0) override the fetcher's configured
  // timeout and the compile-time response-body cap for this fetch.
  // Any configured proxy is explicitly suppressed: socket connections never
  // leave the host, on any libcurl version.
  // If `timed_out` is non-null it is set to true, before async_fetch->Done(),
  // when curl ended the transfer with its own timeout result.
  void FetchOverUnixSocket(const GoogleString& url, StringPiece socket_path,
                           int64 timeout_ms, size_t max_response_body_bytes,
                           MessageHandler* message_handler,
                           AsyncFetch* async_fetch, bool* timed_out = nullptr);

  // Fetches the https `url` over a connection to `pinned_address` (an IPv4
  // or IPv6 address, without brackets) instead of an address looked up for
  // the URL's host.  The host name in the URL is still the TLS server name,
  // and the server certificate and host name are always verified against
  // the configured trust anchors (SetSslCertificatesDir/File, else the
  // system's), whatever SetHttpsOptions() says.  The fetch never goes
  // through a proxy, configured or from the environment, uses only https,
  // does not follow redirects and opens a new connection that is not reused.
  // `timeout_ms` and `max_response_body_bytes` (> 0) override the fetcher's
  // defaults as in FetchOverUnixSocket().  Fails without connecting when the
  // URL is not https, `pinned_address` is not an IP address, or the URL
  // names an IP address other than `pinned_address`.  `connect_timeout_ms`
  // (> 0) is a shorter limit for establishing the connection alone; by
  // default that phase may take the whole timeout.
  void FetchPinned(const GoogleString& url, StringPiece pinned_address,
                   int64 timeout_ms, size_t max_response_body_bytes,
                   MessageHandler* message_handler, AsyncFetch* async_fetch,
                   int64 connect_timeout_ms = 0);

  // SSL/TLS Configuration
  void SetSslCertificatesDir(StringPiece dir);
  const GoogleString& ssl_certificates_dir() const {
    return ssl_certificates_dir_;
  }

  void SetSslCertificatesFile(StringPiece file);
  const GoogleString& ssl_certificates_file() const {
    return ssl_certificates_file_;
  }

  // Where to look for the CA certificates when neither of the two is set:
  // SystemCaFiles(), unless a test names other files.
  const StringVector& system_ca_files() const { return system_ca_files_; }
  void set_system_ca_files_for_testing(const StringVector& files) {
    system_ca_files_ = files;
  }
  // Says once per fetcher that there is none, and which setting helps.
  void ReportNoCaFile(MessageHandler* handler);

  bool SetHttpsOptions(StringPiece directive);
  static bool ValidateHttpsOptions(StringPiece directive,
                                   GoogleString* error_message);
  // Parses a FetchHttps directive into HttpsOptions flags; delegates to
  // HttpsFetchOptions::Parse, which every fetcher shares.
  static bool ParseHttpsOptions(StringPiece directive, uint32* options,
                                GoogleString* error_message);

  // The shared FetchHttps flags (https_fetch_options.h), kept under these
  // names for existing callers.
  enum HttpsOptions : uint32 {
    kEnableHttps = HttpsFetchOptions::kEnableHttps,
    kAllowSelfSigned = HttpsFetchOptions::kAllowSelfSigned,
    kAllowUnknownCertificateAuthority =
        HttpsFetchOptions::kAllowUnknownCertificateAuthority,
    kAllowCertificateNotYetValid =
        HttpsFetchOptions::kAllowCertificateNotYetValid,
  };

  bool allow_https() const { return (https_options_ & kEnableHttps) != 0; }
  bool allow_self_signed() const {
    return (https_options_ & kAllowSelfSigned) != 0;
  }
  bool allow_unknown_certificate_authority() const {
    return (https_options_ & kAllowUnknownCertificateAuthority) != 0;
  }
  bool allow_certificate_not_yet_valid() const {
    return (https_options_ & kAllowCertificateNotYetValid) != 0;
  }

  void FetchComplete(CurlFetch* fetch);
  void PrintActiveFetches(MessageHandler* handler) const;

  void ReportCompletedFetchStats(const CurlFetch* fetch);
  void ReportFetchSuccessStats(CurlFetchCompletionResult result,
                               const ResponseHeaders* headers,
                               const CurlFetch* fetch);
  void IncrementCertErrors();

  bool track_original_content_length() {
    return track_original_content_length_;
  }
  void set_track_original_content_length(bool x) {
    track_original_content_length_ = x;
  }

  int64 timeout_ms() override { return fetch_timeout_; }

  // Caps how long a connection may sit idle in the fetcher's connection cache
  // before the fetcher closes it. 0 (the default) keeps libcurl's own policy,
  // which reuses a connection that has been idle for up to about two minutes.
  //
  // With a cap, an idle connection is closed once no fetch has finished and
  // none is in flight or queued for `ms`; while fetches keep running, libcurl
  // drops connections idle for longer than the cap (rounded up to whole
  // seconds) about once a second, when it next sets up a fetch. Closing an
  // idle connection costs only a new connection for the next fetch, and frees
  // the origin's side of it: on an Apache prefork origin that is a whole
  // child process, held until its KeepAliveTimeout runs out otherwise.
  // Set it before the first fetch.
  void set_idle_connection_timeout_ms(int64 ms) {
    idle_connection_timeout_ms_ = ms > 0 ? ms : 0;
  }
  int64 idle_connection_timeout_ms() const {
    return idle_connection_timeout_ms_;
  }

  ThreadSystem* thread_system() { return thread_system_; }

  void set_list_outstanding_urls_on_error(bool x) {
    list_outstanding_urls_on_error_ = x;
  }
  bool list_outstanding_urls_on_error() const {
    return list_outstanding_urls_on_error_;
  }

  virtual bool AnyPendingFetches() {
    return !active_fetches_.empty() || !pending_fetches_.empty();
  }

  int ApproximateNumActiveFetches() {
    return active_fetches_.size() + pending_fetches_.size();
  }

  // Completes every fetch started so far as cancelled, and may also cancel
  // fetches started before the poll thread acts on the request. Returns at
  // once; the callbacks run on the poll thread.
  void CancelActiveFetches();

  // The number of finished fetches still held by the fetcher, for tests that
  // check finished fetches (and their curl handles) are released.
  int NumCompletedFetchesForTesting() const;

  bool shutdown() const { return shutdown_; }

  const GoogleString& proxy() const { return proxy_; }

  // Called by the poll thread. Public for access from the thread class.
  void PollLoop();

 protected:
  using CurlFetchPool = Pool<CurlFetch>;

 private:
  friend class CurlFetch;

  // Shared implementation of Fetch(), FetchOverUnixSocket() and
  // FetchPinned().  An empty `socket_path` means a regular TCP connection; a
  // non-empty `pinned_address` makes it a FetchPinned() fetch; `timeout_ms`
  // and `max_response_body_bytes` <= 0 keep the fetcher's defaults, and
  // `connect_timeout_ms` <= 0 leaves the connection phase the whole timeout.
  void StartFetch(const GoogleString& url, StringPiece socket_path,
                  StringPiece pinned_address, int64 timeout_ms,
                  size_t max_response_body_bytes,
                  MessageHandler* message_handler, AsyncFetch* async_fetch,
                  bool* timed_out, int64 connect_timeout_ms = 0);

  // Completes `async_fetch` as a failed fetch that never started.
  void FailBeforeStart(AsyncFetch* async_fetch);

  // Frees every fetch that has finished. Called by the poll thread, and by
  // ShutDown() once that thread has been joined.
  void ReleaseCompletedFetches();

  // Removes every active fetch from the multi handle and completes it as
  // cancelled. Returns how many there were. Poll thread only.
  int AbortActiveFetches();

  // With an idle cap set, closes every cached connection once the fetcher
  // has been quiet for the cap: nothing in flight or queued, and no fetch
  // finished within it. Poll thread only.
  void MaybeCloseIdleConnections();

  // Written by the poll thread (and, after it is joined, by the destructor);
  // CancelActiveFetches() reads it under mutex_ to wake that thread, so the
  // poll thread replaces it only under mutex_.
  CURLM* multi_handle_;
  CurlFetchPool active_fetches_;
  CurlFetchPool pending_fetches_;
  CurlFetchPool completed_fetches_;
  GoogleString proxy_;

  std::atomic<bool> shutdown_;
  // Set by CancelActiveFetches(), acted on by the poll thread.
  std::atomic<bool> cancel_requested_{false};
  bool track_original_content_length_;
  bool list_outstanding_urls_on_error_;
  ThreadSystem* thread_system_;
  MessageHandler* message_handler_;
  std::unique_ptr<AbstractMutex> mutex_;
  std::unique_ptr<ThreadSystem::Thread> poll_thread_;

  Statistics* statistics_;
  Timer* timer_;
  int64 fetch_timeout_;

  // See set_idle_connection_timeout_ms(). Atomic because it is read on the
  // poll thread and by InitCurl() on the threads that start fetches.
  std::atomic<int64> idle_connection_timeout_ms_{0};
  // Poll thread only: whether a fetch has finished since the cached
  // connections were last closed, and when the last one finished
  // (monotonic).
  bool connections_may_be_idle_ = false;
  int64 last_fetch_done_ms_ = 0;

  // SSL/TLS configuration
  GoogleString ssl_certificates_dir_;
  GoogleString ssl_certificates_file_;
  StringVector system_ca_files_;
  std::atomic<bool> no_ca_file_reported_{false};
  uint32 https_options_;

  // Statistics variables
  Variable* request_count_;
  Variable* byte_count_stat_;
  Variable* time_duration_ms_;
  Variable* cancel_count_;
  UpDownCounter* active_count_;
  Variable* timeout_count_;
  Variable* failure_count_;
  Variable* cert_errors_;
  Variable* read_calls_count_;
  Variable* ultimate_success_;
  Variable* ultimate_failure_;
  UpDownCounter* last_check_timestamp_ms_;

  CurlUrlAsyncFetcher(const CurlUrlAsyncFetcher&) = delete;
  CurlUrlAsyncFetcher& operator=(const CurlUrlAsyncFetcher&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_CURL_URL_ASYNC_FETCHER_H_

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

#include "pagespeed/system/curl_url_async_fetcher.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <array>
#include <cstring>
#include <mutex>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/inflating_fetch.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/pool.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"

namespace net_instaweb {

const char CurlStats::kCurlFetchRequestCount[] = "curl_fetch_request_count";
const char CurlStats::kCurlFetchByteCount[] = "curl_fetch_bytes_count";
const char CurlStats::kCurlFetchTimeDurationMs[] =
    "curl_fetch_time_duration_ms";
const char CurlStats::kCurlFetchCancelCount[] = "curl_fetch_cancel_count";
const char CurlStats::kCurlFetchActiveCount[] = "curl_fetch_active_count";
const char CurlStats::kCurlFetchTimeoutCount[] = "curl_fetch_timeout_count";
const char CurlStats::kCurlFetchFailureCount[] = "curl_fetch_failure_count";
const char CurlStats::kCurlFetchCertErrors[] = "curl_fetch_cert_errors";
const char CurlStats::kCurlFetchReadCalls[] = "curl_fetch_num_calls_to_read";
const char CurlStats::kCurlFetchUltimateSuccess[] =
    "curl_fetch_ultimate_success";
const char CurlStats::kCurlFetchUltimateFailure[] =
    "curl_fetch_ultimate_failure";
const char CurlStats::kCurlFetchLastCheckTimestampMs[] =
    "curl_fetch_last_check_timestamp_ms";

namespace {

class CurlPollThread : public ThreadSystem::Thread {
 public:
  CurlPollThread(CurlUrlAsyncFetcher* fetcher, ThreadSystem* thread_system)
      : Thread(thread_system, "curl_poll", ThreadSystem::kJoinable),
        fetcher_(fetcher) {}

  void Run() override { fetcher_->PollLoop(); }

 private:
  CurlUrlAsyncFetcher* fetcher_;
};

// libcurl's global init/cleanup is not thread-safe on libcurl < 7.84, and
// curl_global_cleanup while another instance is mid-transfer is UB on any
// version.  Multiple CurlUrlAsyncFetcher instances coexist in one process
// (the factory fetcher plus the daemon reader's lazily created one), and the
// reader's can be created on an admin request thread while the factory
// fetcher's poll thread is inside libcurl.  Gate the global calls on a
// process-wide refcount: the first instance initializes, and only the last
// one cleans up.
std::mutex g_curl_global_mutex;
int g_curl_global_refcount = 0;

void CurlGlobalInit() {
  std::lock_guard<std::mutex> lock(g_curl_global_mutex);
  if (g_curl_global_refcount++ == 0) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
  }
}

void CurlGlobalCleanup() {
  std::lock_guard<std::mutex> lock(g_curl_global_mutex);
  if (--g_curl_global_refcount == 0) {
    curl_global_cleanup();
  }
}

// An IPv4 address is stored v4-mapped, so both families compare as bytes.
using IpBytes = std::array<unsigned char, 16>;

// Parses a bare IPv4 or IPv6 address (no brackets) into *out.
bool ParseIpAddress(StringPiece text, IpBytes* out) {
  GoogleString ip(text.data(), text.size());
  struct in_addr addr4;
  struct in6_addr addr6;
  out->fill(0);
  if (inet_pton(AF_INET, ip.c_str(), &addr4) == 1) {
    (*out)[10] = 0xff;
    (*out)[11] = 0xff;
    memcpy(out->data() + 12, &addr4, 4);
    return true;
  }
  if (inet_pton(AF_INET6, ip.c_str(), &addr6) == 1) {
    memcpy(out->data(), &addr6, 16);
    return true;
  }
  return false;
}

}  // namespace

CurlUrlAsyncFetcher::CurlUrlAsyncFetcher(const char* proxy,
                                         ThreadSystem* thread_system,
                                         Statistics* statistics, Timer* timer,
                                         int64 timeout_ms,
                                         MessageHandler* handler)
    : multi_handle_(nullptr),
      shutdown_(false),
      track_original_content_length_(false),
      list_outstanding_urls_on_error_(false),
      thread_system_(thread_system),
      message_handler_(handler),
      mutex_(thread_system->NewMutex()),
      statistics_(statistics),
      timer_(timer),
      fetch_timeout_(timeout_ms),
      https_options_(0),
      request_count_(nullptr),
      byte_count_stat_(nullptr),
      time_duration_ms_(nullptr),
      cancel_count_(nullptr),
      active_count_(nullptr),
      timeout_count_(nullptr),
      failure_count_(nullptr),
      cert_errors_(nullptr),
      read_calls_count_(nullptr),
      ultimate_success_(nullptr),
      ultimate_failure_(nullptr),
      last_check_timestamp_ms_(nullptr) {
  if (proxy != nullptr && proxy[0] != '\0') {
    proxy_ = proxy;
  }

  CurlGlobalInit();
  multi_handle_ = curl_multi_init();

  if (statistics != nullptr) {
    request_count_ = statistics->GetVariable(CurlStats::kCurlFetchRequestCount);
    byte_count_stat_ = statistics->GetVariable(CurlStats::kCurlFetchByteCount);
    time_duration_ms_ =
        statistics->GetVariable(CurlStats::kCurlFetchTimeDurationMs);
    cancel_count_ = statistics->GetVariable(CurlStats::kCurlFetchCancelCount);
    active_count_ =
        statistics->GetUpDownCounter(CurlStats::kCurlFetchActiveCount);
    timeout_count_ = statistics->GetVariable(CurlStats::kCurlFetchTimeoutCount);
    failure_count_ = statistics->GetVariable(CurlStats::kCurlFetchFailureCount);
    cert_errors_ = statistics->GetVariable(CurlStats::kCurlFetchCertErrors);
#ifndef NDEBUG
    read_calls_count_ = statistics->GetVariable(CurlStats::kCurlFetchReadCalls);
#endif
    ultimate_success_ =
        statistics->GetVariable(CurlStats::kCurlFetchUltimateSuccess);
    ultimate_failure_ =
        statistics->GetVariable(CurlStats::kCurlFetchUltimateFailure);
    last_check_timestamp_ms_ =
        statistics->GetUpDownCounter(CurlStats::kCurlFetchLastCheckTimestampMs);
  }

  // Start the poll thread
  poll_thread_ = std::make_unique<CurlPollThread>(this, thread_system);
  poll_thread_->Start();
}

CurlUrlAsyncFetcher::~CurlUrlAsyncFetcher() {
  // Always runs: besides stopping the poll thread, ShutDown() frees fetches
  // completed after it, which must go before the curl cleanup below.
  ShutDown();
  if (multi_handle_ != nullptr) {
    curl_multi_cleanup(multi_handle_);
  }
  CurlGlobalCleanup();
}

void CurlUrlAsyncFetcher::InitStats(Statistics* statistics) {
  statistics->AddVariable(CurlStats::kCurlFetchRequestCount);
  statistics->AddVariable(CurlStats::kCurlFetchByteCount);
  statistics->AddVariable(CurlStats::kCurlFetchTimeDurationMs);
  statistics->AddVariable(CurlStats::kCurlFetchCancelCount);
  statistics->AddUpDownCounter(CurlStats::kCurlFetchActiveCount);
  statistics->AddVariable(CurlStats::kCurlFetchTimeoutCount);
  statistics->AddVariable(CurlStats::kCurlFetchFailureCount);
  statistics->AddVariable(CurlStats::kCurlFetchCertErrors);
#ifndef NDEBUG
  statistics->AddVariable(CurlStats::kCurlFetchReadCalls);
#endif
  statistics->AddVariable(CurlStats::kCurlFetchUltimateSuccess);
  statistics->AddVariable(CurlStats::kCurlFetchUltimateFailure);
  statistics->AddUpDownCounter(CurlStats::kCurlFetchLastCheckTimestampMs);
}

void CurlUrlAsyncFetcher::ShutDown() {
  shutdown_ = true;
  if (poll_thread_ != nullptr) {
    poll_thread_->Join();
    poll_thread_.reset();
  }
  // The poll thread is gone, so release what it left and any fetch that was
  // completed inline after shutdown began.
  ReleaseCompletedFetches();
}

void CurlUrlAsyncFetcher::Fetch(const GoogleString& url,
                                MessageHandler* message_handler,
                                AsyncFetch* async_fetch) {
  StartFetch(url, "" /* socket_path */, "" /* pinned_address */,
             0 /* timeout_ms */, 0 /* max_response_body_bytes */,
             message_handler, async_fetch, nullptr /* timed_out */);
}

void CurlUrlAsyncFetcher::FetchOverUnixSocket(
    const GoogleString& url, StringPiece socket_path, int64 timeout_ms,
    size_t max_response_body_bytes, MessageHandler* message_handler,
    AsyncFetch* async_fetch, bool* timed_out) {
  StartFetch(url, socket_path, "" /* pinned_address */, timeout_ms,
             max_response_body_bytes, message_handler, async_fetch, timed_out);
}

void CurlUrlAsyncFetcher::FetchPinned(const GoogleString& url,
                                      StringPiece pinned_address,
                                      int64 timeout_ms,
                                      size_t max_response_body_bytes,
                                      MessageHandler* message_handler,
                                      AsyncFetch* async_fetch) {
  // The address must be a bare IP address, and an URL that names an address
  // itself must name this one.
  IpBytes pinned;
  GoogleUrl gurl(url);
  bool ok = ParseIpAddress(pinned_address, &pinned) && gurl.IsWebValid() &&
            gurl.SchemeIs("https");
  if (ok) {
    StringPiece host = gurl.Host();
    if (host.size() > 2 && host[0] == '[' && host[host.size() - 1] == ']') {
      host = host.substr(1, host.size() - 2);
    }
    IpBytes named;
    if (ParseIpAddress(host, &named)) {
      ok = (named == pinned);
    }
  }
  if (!ok) {
    message_handler->Message(
        kWarning, "Pinned fetch needs an https URL and an IP address: %s",
        url.c_str());
    FailBeforeStart(async_fetch);
    return;
  }
  StartFetch(url, "" /* socket_path */, pinned_address, timeout_ms,
             max_response_body_bytes, message_handler, async_fetch,
             nullptr /* timed_out */);
}

void CurlUrlAsyncFetcher::FailBeforeStart(AsyncFetch* async_fetch) {
  async_fetch->response_headers()->set_status_code(HttpStatus::kNotFound);
  async_fetch->HeadersComplete();
  async_fetch->Done(false);
  if (failure_count_ != nullptr) {
    failure_count_->Add(1);
  }
  if (ultimate_failure_ != nullptr) {
    ultimate_failure_->Add(1);
  }
}

void CurlUrlAsyncFetcher::StartFetch(const GoogleString& url,
                                     StringPiece socket_path,
                                     StringPiece pinned_address,
                                     int64 timeout_ms,
                                     size_t max_response_body_bytes,
                                     MessageHandler* message_handler,
                                     AsyncFetch* async_fetch, bool* timed_out) {
  if (shutdown_) {
    message_handler->Message(
        kWarning, "CurlUrlAsyncFetcher is shut down, cannot fetch: %s",
        url.c_str());
    async_fetch->Done(false);
    return;
  }

  // Reject HTTPS URLs when HTTPS is not enabled.  A pinned fetch is https
  // with full verification by its own rule, so the setting does not apply.
  if (pinned_address.empty() && !allow_https() &&
      StringCaseStartsWith(url, "https:")) {
    message_handler->Message(
        kWarning, "HTTPS fetching is disabled, cannot fetch: %s", url.c_str());
    FailBeforeStart(async_fetch);
    return;
  }

  async_fetch = EnableInflation(async_fetch);

  CurlFetch* curl_fetch =
      new CurlFetch(url, async_fetch, message_handler, timer_);
  if (!socket_path.empty()) {
    curl_fetch->set_unix_socket_path(socket_path);
  }
  if (!pinned_address.empty()) {
    curl_fetch->set_pinned_address(pinned_address);
  }
  curl_fetch->set_timed_out_flag(timed_out);
  if (timeout_ms > 0) {
    curl_fetch->set_timeout_ms(timeout_ms);
  }
  if (max_response_body_bytes > 0) {
    curl_fetch->set_max_response_body_bytes(max_response_body_bytes);
  }

  if (!curl_fetch->InitCurl(this)) {
    message_handler->Message(kError, "Failed to initialize curl fetch: %s",
                             url.c_str());
    delete curl_fetch;
    async_fetch->Done(false);
    return;
  }

  if (active_count_ != nullptr) {
    active_count_->Add(1);
  }

  // Check shutdown_ again under the lock: the poll thread drains
  // pending_fetches_ under this lock only after shutdown_ is set, so a fetch
  // queued here while shutdown_ is still false is always completed by it.
  bool queued = false;
  {
    ScopedMutex lock(mutex_.get());
    if (!shutdown_) {
      pending_fetches_.Add(curl_fetch);
      queued = true;
    }
  }
  if (!queued) {
    // Done() logs the failure with the URL.
    curl_fetch->Done(CURLE_ABORTED_BY_CALLBACK);
  }
}

void CurlUrlAsyncFetcher::PollLoop() {
  while (!shutdown_) {
    // Move pending fetches to active
    {
      ScopedMutex lock(mutex_.get());
      while (!pending_fetches_.empty()) {
        CurlFetch* fetch = pending_fetches_.RemoveOldest();
        active_fetches_.Add(fetch);
        curl_multi_add_handle(multi_handle_, fetch->curl_handle());
      }
    }
    if (cancel_requested_.exchange(false)) {
      // Each cancelled fetch is counted as it completes
      // (ReportFetchSuccessStats).
      AbortActiveFetches();
    }
    // Drive transfers
    int still_running = 0;
    curl_multi_perform(multi_handle_, &still_running);

    // Process completions
    int msgs_in_queue;
    CURLMsg* msg;
    while ((msg = curl_multi_info_read(multi_handle_, &msgs_in_queue)) !=
           nullptr) {
      if (msg->msg == CURLMSG_DONE) {
        CURL* easy = msg->easy_handle;
        CurlFetch* fetch = nullptr;
        curl_easy_getinfo(easy, CURLINFO_PRIVATE, &fetch);
        curl_multi_remove_handle(multi_handle_, easy);

        {
          ScopedMutex lock(mutex_.get());
          active_fetches_.Remove(fetch);
        }

        fetch->Done(msg->data.result);
        // The transfer may have left its connection in the cache.
        connections_may_be_idle_ = true;
        last_fetch_done_ms_ = timer_->NowMonotonicMs();
      }
    }

    ReleaseCompletedFetches();
    MaybeCloseIdleConnections();

    // Wait for activity or 10ms timeout
    int numfds;
    curl_multi_poll(multi_handle_, nullptr, 0, 10, &numfds);
  }

  // Drain pending fetches (under lock) then cancel them (without lock)
  std::vector<CurlFetch*> to_cancel;
  {
    ScopedMutex lock(mutex_.get());
    while (!pending_fetches_.empty()) {
      to_cancel.push_back(pending_fetches_.RemoveOldest());
    }
  }
  for (CurlFetch* fetch : to_cancel) {
    fetch->Done(CURLE_ABORTED_BY_CALLBACK);
  }

  AbortActiveFetches();
  ReleaseCompletedFetches();
}

int CurlUrlAsyncFetcher::AbortActiveFetches() {
  std::vector<CurlFetch*> to_abort;
  {
    ScopedMutex lock(mutex_.get());
    while (!active_fetches_.empty()) {
      to_abort.push_back(active_fetches_.RemoveOldest());
    }
  }
  // Callbacks run without the lock: Done() hands the fetch back through
  // FetchComplete(), which takes it.
  for (CurlFetch* fetch : to_abort) {
    curl_multi_remove_handle(multi_handle_, fetch->curl_handle());
    fetch->Done(CURLE_ABORTED_BY_CALLBACK);
  }
  return static_cast<int>(to_abort.size());
}

void CurlUrlAsyncFetcher::MaybeCloseIdleConnections() {
  int64 idle_timeout_ms = idle_connection_timeout_ms_;
  if (idle_timeout_ms <= 0 || !connections_may_be_idle_) {
    return;
  }
  if (timer_->NowMonotonicMs() - last_fetch_done_ms_ < idle_timeout_ms) {
    return;
  }
  {
    // A queued fetch is about to want a connection, and an active one is in
    // the multi handle, which curl_multi_cleanup() must not see: wait until
    // the fetcher is quiet.
    ScopedMutex lock(mutex_.get());
    if (!active_fetches_.empty() || !pending_fetches_.empty()) {
      return;
    }
  }
  // libcurl has no call that closes idle connections on demand; they live in
  // the multi handle's connection cache until it is cleaned up. With no easy
  // handle attached, replacing the multi handle closes exactly those.
  CURLM* fresh = curl_multi_init();
  if (fresh == nullptr) {
    return;  // Keep the old handle and its connections; retry next round.
  }
  CURLM* old;
  {
    ScopedMutex lock(mutex_.get());
    old = multi_handle_;
    multi_handle_ = fresh;
  }
  curl_multi_cleanup(old);
  connections_may_be_idle_ = false;
}

void CurlUrlAsyncFetcher::FetchComplete(CurlFetch* fetch) {
  ScopedMutex lock(mutex_.get());
  completed_fetches_.Add(fetch);
}

void CurlUrlAsyncFetcher::ReleaseCompletedFetches() {
  // A finished fetch is out of the multi handle and its callback has run, so
  // nothing refers to it any more. Free it, with its easy handle and buffers,
  // outside the lock.
  std::vector<CurlFetch*> finished;
  {
    ScopedMutex lock(mutex_.get());
    while (!completed_fetches_.empty()) {
      finished.push_back(completed_fetches_.RemoveOldest());
    }
  }
  for (CurlFetch* fetch : finished) {
    delete fetch;
  }
}

void CurlUrlAsyncFetcher::PrintActiveFetches(MessageHandler* handler) const {
  ScopedMutex lock(mutex_.get());
  if (!list_outstanding_urls_on_error_ && active_fetches_.empty()) {
    return;
  }
  handler->Message(
      kInfo, "Active fetches (%d):", static_cast<int>(active_fetches_.size()));
  for (auto fetch : active_fetches_) {
    handler->Message(kInfo, "  %s (started %ldms ago)", fetch->url().c_str(),
                     static_cast<long>(fetch->TimeDuration()));
  }
}

int CurlUrlAsyncFetcher::NumCompletedFetchesForTesting() const {
  ScopedMutex lock(mutex_.get());
  return static_cast<int>(completed_fetches_.size());
}

void CurlUrlAsyncFetcher::CancelActiveFetches() {
  // The multi handle belongs to the poll thread, so only that thread may take
  // easy handles out of it. Ask it to abort everything in flight; it completes
  // each fetch exactly once, on its next iteration.
  cancel_requested_ = true;
  // Under the lock: the poll thread may replace the multi handle (see
  // MaybeCloseIdleConnections()).
  ScopedMutex lock(mutex_.get());
  curl_multi_wakeup(multi_handle_);
}

void CurlUrlAsyncFetcher::SetSslCertificatesDir(StringPiece dir) {
  dir.CopyToString(&ssl_certificates_dir_);
}

void CurlUrlAsyncFetcher::SetSslCertificatesFile(StringPiece file) {
  file.CopyToString(&ssl_certificates_file_);
}

bool CurlUrlAsyncFetcher::ParseHttpsOptions(StringPiece directive,
                                            uint32* options,
                                            GoogleString* error_message) {
  *options = 0;
  StringPieceVector keywords;
  SplitStringPieceToVector(directive, ",", &keywords, true);

  for (const StringPiece& keyword : keywords) {
    StringPiece trimmed = keyword;
    TrimWhitespace(&trimmed);

    if (StringCaseEqual(trimmed, "enable")) {
      *options |= kEnableHttps;
    } else if (StringCaseEqual(trimmed, "disable")) {
      *options &= ~kEnableHttps;
    } else if (StringCaseEqual(trimmed, "allow_self_signed")) {
      *options |= kAllowSelfSigned;
    } else if (StringCaseEqual(trimmed,
                               "allow_unknown_certificate_authority")) {
      *options |= kAllowUnknownCertificateAuthority;
    } else if (StringCaseEqual(trimmed, "allow_certificate_not_yet_valid")) {
      *options |= kAllowCertificateNotYetValid;
    } else {
      *error_message =
          StrCat("Invalid HTTPS option keyword: ", trimmed.as_string());
      return false;
    }
  }
  return true;
}

bool CurlUrlAsyncFetcher::SetHttpsOptions(StringPiece directive) {
  GoogleString error_message;
  uint32 options;
  if (!ParseHttpsOptions(directive, &options, &error_message)) {
    message_handler_->Message(kError, "%s", error_message.c_str());
    return false;
  }
  https_options_ = options;
  return true;
}

bool CurlUrlAsyncFetcher::ValidateHttpsOptions(StringPiece directive,
                                               GoogleString* error_message) {
  uint32 options;
  return ParseHttpsOptions(directive, &options, error_message);
}

void CurlUrlAsyncFetcher::IncrementCertErrors() {
  if (cert_errors_ != nullptr) {
    cert_errors_->Add(1);
  }
}

void CurlUrlAsyncFetcher::ReportCompletedFetchStats(const CurlFetch* fetch) {
  if (request_count_ != nullptr) {
    request_count_->Add(1);
  }
  if (byte_count_stat_ != nullptr) {
    byte_count_stat_->Add(fetch->bytes_received());
  }
  if (time_duration_ms_ != nullptr) {
    time_duration_ms_->Add(fetch->TimeDuration());
  }
  if (active_count_ != nullptr) {
    active_count_->Add(-1);
  }
}

void CurlUrlAsyncFetcher::ReportFetchSuccessStats(
    CurlFetchCompletionResult result, const ResponseHeaders* headers,
    const CurlFetch* fetch) {
  if (result == CurlFetchCompletionResult::kClientCancel) {
    // Cancelled by CancelActiveFetches(), or by ShutDown() while queued or
    // in flight: neither a success nor a failure.
    if (cancel_count_ != nullptr) {
      cancel_count_->Add(1);
    }
    return;
  }
  if (result == CurlFetchCompletionResult::kSuccess) {
    if (headers != nullptr) {
      int status_code = headers->status_code();
      if (status_code >= 200 && status_code < 400) {
        if (ultimate_success_ != nullptr) {
          ultimate_success_->Add(1);
        }
      } else {
        if (ultimate_failure_ != nullptr) {
          ultimate_failure_->Add(1);
        }
      }
    }
  } else {
    if (result == CurlFetchCompletionResult::kTimeout) {
      if (timeout_count_ != nullptr) {
        timeout_count_->Add(1);
      }
    }
    if (failure_count_ != nullptr) {
      failure_count_->Add(1);
    }
    if (ultimate_failure_ != nullptr) {
      ultimate_failure_->Add(1);
    }
  }
}

}  // namespace net_instaweb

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

#include "pagespeed/system/curl_fetch.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <algorithm>
#include <cstddef>
#include <cstdlib>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/public/version.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/fetch_limits.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/system/curl_url_async_fetcher.h"
#include "pagespeed/system/system_ca_file.h"

namespace net_instaweb {

// Maximum sizes to prevent resource exhaustion from malicious origins,
// shared with the other fetchers (pagespeed/kernel/http/fetch_limits.h).
static constexpr size_t kMaxResponseBodyBytes = kMaxFetchResponseBodyBytes;
static constexpr size_t kMaxHeaderBytes = kMaxFetchResponseHeaderBytes;

// True for "192.0.2.1" and "[2001:db8::1]", the forms GoogleUrl::Host() has
// for an IP address.
static bool IsIpLiteral(StringPiece host) {
  struct in6_addr addr;
  if (host.size() > 2 && host[0] == '[' && host[host.size() - 1] == ']') {
    GoogleString ip(host.data() + 1, host.size() - 2);
    return inet_pton(AF_INET6, ip.c_str(), &addr) == 1;
  }
  GoogleString ip(host.data(), host.size());
  return inet_pton(AF_INET, ip.c_str(), &addr) == 1;
}

// Whether libcurl takes a proxy for https URLs from the environment.
static bool HasEnvironmentProxy() {
  static const char* const kVariables[] = {"https_proxy", "HTTPS_PROXY",
                                           "all_proxy", "ALL_PROXY"};
  for (const char* name : kVariables) {
    const char* value = getenv(name);
    if (value != nullptr && *value != '\0') {
      return true;
    }
  }
  return false;
}

CurlFetch::CurlFetch(const GoogleString& url, AsyncFetch* async_fetch,
                     MessageHandler* message_handler, Timer* timer)
    : url_(url),
      fetcher_(nullptr),
      async_fetch_(async_fetch),
      message_handler_(message_handler),
      timer_(timer),
      curl_handle_(nullptr),
      request_headers_list_(nullptr),
      headers_complete_(false),
      bytes_received_(0),
      header_bytes_received_(0),
      fetch_start_ms_(timer->NowMonotonicMs()),
      fetch_end_ms_(0),
      fetch_finished_(false) {}

CurlFetch::~CurlFetch() {
  if (request_headers_list_ != nullptr) {
    curl_slist_free_all(request_headers_list_);
  }
  if (connect_to_list_ != nullptr) {
    curl_slist_free_all(connect_to_list_);
  }
  if (curl_handle_ != nullptr) {
    curl_easy_cleanup(curl_handle_);
  }
}

bool CurlFetch::InitCurl(CurlUrlAsyncFetcher* fetcher) {
  fetcher_ = fetcher;
  curl_handle_ = curl_easy_init();
  if (curl_handle_ == nullptr) {
    message_handler_->Message(kError, "Failed to create CURL easy handle");
    return false;
  }

  curl_easy_setopt(curl_handle_, CURLOPT_URL, url_.c_str());
  // libcurl's own words for a failure, e.g. "CONNECT tunnel failed, response
  // 405"; read in Done() for the log. Must live as long as the handle.
  error_buffer_[0] = '\0';
  curl_easy_setopt(curl_handle_, CURLOPT_ERRORBUFFER, error_buffer_);
  curl_easy_setopt(curl_handle_, CURLOPT_WRITEFUNCTION, WriteCallback);
  curl_easy_setopt(curl_handle_, CURLOPT_WRITEDATA, this);
  curl_easy_setopt(curl_handle_, CURLOPT_HEADERFUNCTION, HeaderCallback);
  curl_easy_setopt(curl_handle_, CURLOPT_HEADERDATA, this);
  curl_easy_setopt(curl_handle_, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl_handle_, CURLOPT_PRIVATE, this);
  curl_easy_setopt(curl_handle_, CURLOPT_FOLLOWLOCATION, 0L);

  // Unix-domain socket transport: connect over the socket instead of TCP
  // (the URL's host is ignored for routing).
  if (!unix_socket_path_.empty()) {
    curl_easy_setopt(curl_handle_, CURLOPT_UNIX_SOCKET_PATH,
                     unix_socket_path_.c_str());
  }

  // Timeouts
  int64 timeout_ms = timeout_ms_ > 0 ? timeout_ms_ : fetcher->timeout_ms();
  if (timeout_ms > 0) {
    curl_easy_setopt(curl_handle_, CURLOPT_TIMEOUT_MS,
                     static_cast<long>(timeout_ms));
    curl_easy_setopt(
        curl_handle_, CURLOPT_CONNECTTIMEOUT_MS,
        static_cast<long>(connect_timeout_ms_ > 0
                              ? std::min(connect_timeout_ms_, timeout_ms)
                              : timeout_ms));
  }

  // Idle connection cap (see set_idle_connection_timeout_ms()): libcurl
  // takes whole seconds; round up, so a sub-second cap does not become 0,
  // which libcurl reads as no limit at all.
  int64 idle_timeout_ms = fetcher->idle_connection_timeout_ms();
  if (idle_timeout_ms > 0) {
    curl_easy_setopt(curl_handle_, CURLOPT_MAXAGE_CONN,
                     static_cast<long>((idle_timeout_ms + 999) / 1000));
  }

  // Proxy.  Unix-domain socket connections never leave the host and never go
  // through a proxy: suppress it explicitly (not just by omission) so the
  // invariant holds regardless of libcurl version.
  if (!pinned_address_.empty()) {
    // A pinned fetch goes straight to its address: no proxy, neither the
    // configured one nor one from the environment.  It uses only https,
    // follows no redirect, and uses a connection of its own.
    curl_easy_setopt(curl_handle_, CURLOPT_PROXY, "");
    curl_easy_setopt(curl_handle_, CURLOPT_NOPROXY, "*");
    curl_easy_setopt(curl_handle_, CURLOPT_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl_handle_, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    curl_easy_setopt(curl_handle_, CURLOPT_FRESH_CONNECT, 1L);
    curl_easy_setopt(curl_handle_, CURLOPT_FORBID_REUSE, 1L);
  } else if (unix_socket_path_.empty()) {
    if (!fetcher->proxy().empty()) {
      curl_easy_setopt(curl_handle_, CURLOPT_PROXY, fetcher->proxy().c_str());
    }
    // Through a proxy, configured or from the environment, an https fetch
    // first gets the proxy's answer to CONNECT. Keep it from HeaderCallback(),
    // which would take its end for the end of the response headers.
    curl_easy_setopt(curl_handle_, CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
  } else {
    curl_easy_setopt(curl_handle_, CURLOPT_PROXY, "");
  }

  // SSL configuration
  if (fetcher->allow_https() || !pinned_address_.empty()) {
    // A pinned fetch always verifies the certificate and host name; the
    // FetchHttps relaxations apply to other fetches only.
    const bool verify_peer = !pinned_address_.empty() ||
                             !(fetcher->allow_self_signed() ||
                               fetcher->allow_unknown_certificate_authority());
    curl_easy_setopt(curl_handle_, CURLOPT_SSL_VERIFYPEER,
                     verify_peer ? 1L : 0L);
    curl_easy_setopt(curl_handle_, CURLOPT_SSL_VERIFYHOST, 2L);

    if (!fetcher->ssl_certificates_dir().empty()) {
      curl_easy_setopt(curl_handle_, CURLOPT_CAPATH,
                       fetcher->ssl_certificates_dir().c_str());
    }
    if (!fetcher->ssl_certificates_file().empty()) {
      curl_easy_setopt(curl_handle_, CURLOPT_CAINFO,
                       fetcher->ssl_certificates_file().c_str());
    } else if (!fetcher->ssl_certificates_dir().empty()) {
      // Directory only: NULL turns off libcurl's built-in CA file. An empty
      // string would be taken as a file name, and every fetch would fail
      // with CURLE_SSL_CACERT_BADFILE.
      curl_easy_setopt(curl_handle_, CURLOPT_CAINFO, nullptr);
    }
#ifdef __linux__  // elsewhere libcurl uses the system's own store
    if (verify_peer && fetcher->ssl_certificates_file().empty() &&
        fetcher->ssl_certificates_dir().empty() &&
        StringCaseStartsWith(url_, "https:")) {
      // Nothing set: libcurl's built-in file is right on some distributions
      // only. Looked up for every fetch, so a file that appears later is
      // used. Without any file the fetch fails; verification stays on.
      const GoogleString ca_file =
          FirstReadableFile(fetcher->system_ca_files());
      if (!ca_file.empty()) {
        curl_easy_setopt(curl_handle_, CURLOPT_CAINFO, ca_file.c_str());
      } else {
        fetcher->ReportNoCaFile(message_handler_);
      }
    }
#endif

    // Like serf, take the TLS server name (SNI and certificate check) from
    // the Host header when the URL names the server by IP address:
    // LoopbackRouteFetcher fetches a site's resources from the server's own
    // IP address, with the site's name in the Host header. libcurl takes the
    // name from the URL, so put the Host header's name into the URL and keep
    // the connection on the URL's address with CURLOPT_CONNECT_TO. URLs with
    // a host name keep it. So do fetches through a proxy, configured or from
    // the environment (libcurl matches no_proxy against the URL host), and
    // over a Unix socket.
    GoogleUrl gurl(url_);
    const char* host_header =
        async_fetch_->request_headers()->Lookup1(HttpAttributes::kHost);
    if (host_header != nullptr && gurl.IsWebValid() && gurl.SchemeIs("https") &&
        IsIpLiteral(gurl.Host()) && fetcher->proxy().empty() &&
        !HasEnvironmentProxy() && unix_socket_path_.empty() &&
        pinned_address_.empty()) {
      GoogleUrl tls_name(StrCat("https://", host_header, "/"));
      if (tls_name.IsWebValid() && tls_name.Host() != gurl.Host()) {
        GoogleString port = IntegerToString(gurl.EffectiveIntPort());
        connect_to_list_ = curl_slist_append(
            nullptr, StrCat("::", gurl.Host(), ":", port).c_str());
        curl_easy_setopt(curl_handle_, CURLOPT_CONNECT_TO, connect_to_list_);
        curl_easy_setopt(
            curl_handle_, CURLOPT_URL,
            StrCat("https://", tls_name.Host(), ":", port, gurl.PathAndLeaf())
                .c_str());
      }
    }

    // A pinned fetch connects to its address while the URL's host stays the
    // TLS server name. CURLOPT_CONNECT_TO applies to this transfer only;
    // libcurl's shared name cache is left alone.
    if (!pinned_address_.empty()) {
      if (!gurl.IsWebValid()) {
        return false;
      }
      GoogleString port = IntegerToString(gurl.EffectiveIntPort());
      bool v6 = pinned_address_.find(':') != GoogleString::npos;
      GoogleString target =
          v6 ? StrCat("[", pinned_address_, "]") : pinned_address_;
      // An empty HOST:PORT matches this transfer's only host and port.
      connect_to_list_ =
          curl_slist_append(nullptr, StrCat("::", target, ":", port).c_str());
      // Without the entry libcurl would look the host up itself: fail the
      // fetch instead.
      if (connect_to_list_ == nullptr ||
          curl_easy_setopt(curl_handle_, CURLOPT_CONNECT_TO,
                           connect_to_list_) != CURLE_OK) {
        return false;
      }
    }
  }

  // Handle request method and body
  FixUserAgent();
  RequestHeaders* req_headers = async_fetch_->request_headers();
  if (req_headers != nullptr) {
    RequestHeaders::Method method = req_headers->method();
    switch (method) {
      case RequestHeaders::kGet:
        // Default
        break;
      case RequestHeaders::kHead:
        curl_easy_setopt(curl_handle_, CURLOPT_NOBODY, 1L);
        break;
      case RequestHeaders::kPost:
        curl_easy_setopt(curl_handle_, CURLOPT_POST, 1L);
        if (!req_headers->message_body().empty()) {
          curl_easy_setopt(
              curl_handle_, CURLOPT_POSTFIELDSIZE,
              static_cast<long>(req_headers->message_body().size()));
          curl_easy_setopt(curl_handle_, CURLOPT_POSTFIELDS,
                           req_headers->message_body().c_str());
        } else {
          curl_easy_setopt(curl_handle_, CURLOPT_POSTFIELDSIZE, 0L);
        }
        break;
      case RequestHeaders::kPut:
        curl_easy_setopt(curl_handle_, CURLOPT_CUSTOMREQUEST, "PUT");
        if (!req_headers->message_body().empty()) {
          curl_easy_setopt(
              curl_handle_, CURLOPT_POSTFIELDSIZE,
              static_cast<long>(req_headers->message_body().size()));
          curl_easy_setopt(curl_handle_, CURLOPT_POSTFIELDS,
                           req_headers->message_body().c_str());
        }
        break;
      case RequestHeaders::kDelete:
        curl_easy_setopt(curl_handle_, CURLOPT_CUSTOMREQUEST, "DELETE");
        break;
      case RequestHeaders::kPatch:
        curl_easy_setopt(curl_handle_, CURLOPT_CUSTOMREQUEST, "PATCH");
        if (!req_headers->message_body().empty()) {
          curl_easy_setopt(
              curl_handle_, CURLOPT_POSTFIELDSIZE,
              static_cast<long>(req_headers->message_body().size()));
          curl_easy_setopt(curl_handle_, CURLOPT_POSTFIELDS,
                           req_headers->message_body().c_str());
        }
        break;
      case RequestHeaders::kPurge:
        curl_easy_setopt(curl_handle_, CURLOPT_CUSTOMREQUEST, "PURGE");
        break;
      default:
        // Use method_string() for any other methods
        curl_easy_setopt(curl_handle_, CURLOPT_CUSTOMREQUEST,
                         req_headers->method_string());
        break;
    }

    // Forward request headers, filtering hop-by-hop headers
    for (int i = 0; i < req_headers->NumAttributes(); ++i) {
      const GoogleString& name = req_headers->Name(i);
      const GoogleString& value = req_headers->Value(i);
      // Skip hop-by-hop and curl-managed headers
      if (StringCaseEqual(name, "Connection") ||
          StringCaseEqual(name, "Keep-Alive") ||
          StringCaseEqual(name, "Proxy-Connection") ||
          StringCaseEqual(name, "Transfer-Encoding") ||
          StringCaseEqual(name, "TE") || StringCaseEqual(name, "Trailer") ||
          StringCaseEqual(name, "Upgrade") ||
          StringCaseEqual(name, "Content-Length")) {
        continue;
      }
      GoogleString header_line = StrCat(name, ": ", value);
      request_headers_list_ =
          curl_slist_append(request_headers_list_, header_line.c_str());
    }
  }

  // Hand the body on exactly as the origin sent it. With the fetcher's gzip
  // handling on, UrlAsyncFetcher::EnableInflation has already added
  // "Accept-Encoding: gzip" to the request headers forwarded above and put an
  // inflater in front of this fetch, which decodes the body once and drops
  // the Content-Encoding header. A caller that asked for gzip itself gets the
  // compressed bytes, still labelled gzip. If libcurl decoded too
  // (CURLOPT_ACCEPT_ENCODING), it would leave the Content-Encoding header in
  // place: the inflater would then try to inflate plain text and fail, and a
  // caller that asked for gzip would receive plain bytes labelled gzip.
  curl_easy_setopt(curl_handle_, CURLOPT_HTTP_CONTENT_DECODING, 0L);

  if (request_headers_list_ != nullptr) {
    curl_easy_setopt(curl_handle_, CURLOPT_HTTPHEADER, request_headers_list_);
  }

  return true;
}

void CurlFetch::Done(CURLcode result) {
  fetch_end_ms_ = timer_->NowMonotonicMs();
  fetch_finished_ = true;

  CurlFetchCompletionResult completion_result;
  if (result == CURLE_OK) {
    completion_result = CurlFetchCompletionResult::kSuccess;
    // Ensure headers are complete even if no body was received
    if (!headers_complete_) {
      headers_complete_ = true;
      async_fetch_->HeadersComplete();
    }
  } else if (result == CURLE_ABORTED_BY_CALLBACK) {
    completion_result = CurlFetchCompletionResult::kClientCancel;
    if (!headers_complete_) {
      async_fetch_->response_headers()->set_status_code(HttpStatus::kNotFound);
      headers_complete_ = true;
      async_fetch_->HeadersComplete();
    }
    if (fetcher_->shutdown()) {
      // The fetcher completes what is still queued or in flight this way
      // when it shuts down: a cancellation, not a failure of the fetch.
      message_handler_->Message(
          kInfo, "Fetch cancelled: fetcher shutting down: %s", url_.c_str());
    } else {
      message_handler_->Message(kWarning, "Fetch failed (%s): %s",
                                curl_easy_strerror(result), url_.c_str());
    }
  } else if (result == CURLE_OPERATION_TIMEDOUT) {
    completion_result = CurlFetchCompletionResult::kTimeout;
    if (timed_out_flag_ != nullptr) {
      *timed_out_flag_ = true;
    }
    if (!headers_complete_) {
      async_fetch_->response_headers()->set_status_code(HttpStatus::kNotFound);
      headers_complete_ = true;
      async_fetch_->HeadersComplete();
    }
    message_handler_->Message(kWarning, "Fetch timed out: %s", url_.c_str());
  } else {
    completion_result = CurlFetchCompletionResult::kFailure;
    if (!headers_complete_) {
      async_fetch_->response_headers()->set_status_code(HttpStatus::kNotFound);
      headers_complete_ = true;
      async_fetch_->HeadersComplete();
    }
    // Track SSL certificate errors
    if (result == CURLE_SSL_CERTPROBLEM || result == CURLE_SSL_CACERT ||
        result == CURLE_PEER_FAILED_VERIFICATION ||
        result == CURLE_SSL_ISSUER_ERROR) {
      fetcher_->IncrementCertErrors();
    }
    message_handler_->Message(kWarning, "Fetch failed (%s)%s: %s",
                              curl_easy_strerror(result),
                              FailureDetail().c_str(), url_.c_str());
  }

  bool success = (result == CURLE_OK);

  // Set X-Original-Content-Length if tracking is enabled
  if (fetcher_->track_original_content_length() &&
      !async_fetch_->response_headers()->Has(
          HttpAttributes::kXOriginalContentLength)) {
    async_fetch_->response_headers()->SetOriginalContentLength(bytes_received_);
  }

  // Report stats before calling Done on the async_fetch
  fetcher_->ReportCompletedFetchStats(this);
  fetcher_->ReportFetchSuccessStats(completion_result,
                                    async_fetch_->response_headers(), this);

  async_fetch_->Done(success);
  fetcher_->FetchComplete(this);
}

// What libcurl knows about a failed transfer beyond curl_easy_strerror(): its
// error buffer text and, when a proxy refused CONNECT, that answer's status
// (a 2xx means the tunnel was fine and the failure is elsewhere).
// Logging only.
GoogleString CurlFetch::FailureDetail() const {
  GoogleString detail;
  if (error_buffer_[0] != '\0') {
    detail = error_buffer_;
  }
  long connect_code = 0;
  if (curl_easy_getinfo(curl_handle_, CURLINFO_HTTP_CONNECTCODE,
                        &connect_code) == CURLE_OK &&
      connect_code >= 300) {
    if (!detail.empty()) {
      detail += "; ";
    }
    StrAppend(&detail, "proxy CONNECT response ",
              IntegerToString(connect_code));
  }
  return detail.empty() ? detail : StrCat(" [", detail, "]");
}

int64 CurlFetch::TimeDuration() const {
  if (fetch_finished_) {
    // Both readings come from the monotonic clock, so this cannot go
    // negative on a wall-clock step. Timer subclasses without a monotonic
    // source fall back to the wall clock, so clamp as well: the value feeds
    // Variable::Add, which asserts on negative deltas in debug builds.
    return std::max<int64>(0, fetch_end_ms_ - fetch_start_ms_);
  }
  return 0;
}

size_t CurlFetch::HeaderCallback(char* buffer, size_t size, size_t nmemb,
                                 void* userdata) {
  size_t total = size * nmemb;
  CurlFetch* fetch = static_cast<CurlFetch*>(userdata);

  if (fetch->headers_complete_) {
    return total;
  }

  // Reject responses with excessive total header size to prevent OOM. This
  // intentionally accumulates across interim (1xx) responses too, so a flood
  // of them is bounded.
  fetch->header_bytes_received_ += total;
  if (fetch->header_bytes_received_ > kMaxHeaderBytes) {
    fetch->message_handler_->Message(
        kWarning,
        "Response headers too large (>%zu bytes), aborting fetch for %s",
        kMaxHeaderBytes, fetch->url_.c_str());
    return 0;  // Returning 0 causes curl to abort with CURLE_WRITE_ERROR.
  }

  StringPiece line(buffer, total);
  // Strip trailing \r\n
  while (line.ends_with("\n") || line.ends_with("\r")) {
    line.remove_suffix(1);
  }

  if (line.empty()) {
    // Blank line signals end of headers. Get status code from curl.
    long response_code = 0;
    curl_easy_getinfo(fetch->curl_handle_, CURLINFO_RESPONSE_CODE,
                      &response_code);
    if (response_code >= 100 && response_code < 200 && response_code != 101) {
      // An interim response (100 Continue, 103 Early Hints, ...) ends with a
      // blank line of its own, but the final response follows: drop the
      // interim headers and keep reading. 101 Switching Protocols is final.
      fetch->async_fetch_->response_headers()->Clear();
      return total;
    }
    ResponseHeaders* headers = fetch->async_fetch_->response_headers();
    headers->set_status_code(static_cast<int>(response_code));
    if (headers->Has(HttpAttributes::kTransferEncoding)) {
      // It overrides a Content-Length (RFC 9112, 6.3), and libcurl passes the
      // decoded body on.
      headers->RemoveAll(HttpAttributes::kContentLength);
    }
    fetch->headers_complete_ = true;
    fetch->async_fetch_->HeadersComplete();
  } else if (line.starts_with("HTTP/")) {
    // Status line - skip, we get the status code via CURLINFO_RESPONSE_CODE
  } else {
    // Regular header line: "Name: Value"
    size_t colon = line.find(':');
    if (colon != StringPiece::npos) {
      StringPiece name = line.substr(0, colon);
      StringPiece value = line.substr(colon + 1);
      // Strip leading whitespace from value
      while (!value.empty() && (value[0] == ' ' || value[0] == '\t')) {
        value.remove_prefix(1);
      }
      fetch->async_fetch_->response_headers()->Add(name, value);
    }
  }

  return total;
}

size_t CurlFetch::WriteCallback(char* buffer, size_t size, size_t nmemb,
                                void* userdata) {
  size_t total = size * nmemb;
  CurlFetch* fetch = static_cast<CurlFetch*>(userdata);

  if (!fetch->headers_complete_) {
    fetch->headers_complete_ = true;
    fetch->async_fetch_->HeadersComplete();
  }

  fetch->bytes_received_ += total;

  // Reject responses that exceed the maximum body size to prevent OOM.
  const size_t max_body_bytes = fetch->max_response_body_bytes_ != 0
                                    ? fetch->max_response_body_bytes_
                                    : kMaxResponseBodyBytes;
  if (fetch->bytes_received_ > max_body_bytes) {
    fetch->message_handler_->Message(
        kWarning, "Response body too large (>%zu bytes), aborting fetch for %s",
        max_body_bytes, fetch->url_.c_str());
    return 0;  // Returning 0 causes curl to abort with CURLE_WRITE_ERROR.
  }

  StringPiece data(buffer, total);
  fetch->async_fetch_->Write(data, fetch->message_handler_);

  return total;
}

void CurlFetch::FixUserAgent() {
  GoogleString user_agent;
  ConstStringStarVector v;
  RequestHeaders* request_headers = async_fetch_->request_headers();
  if (request_headers != nullptr &&
      request_headers->Lookup(HttpAttributes::kUserAgent, &v)) {
    for (int i = 0, n = v.size(); i < n; ++i) {
      if (i != 0) {
        user_agent += " ";
      }
      if (v[i] != nullptr) {
        user_agent += *(v[i]);
      }
    }
    request_headers->RemoveAll(HttpAttributes::kUserAgent);
  }
  if (user_agent.empty()) {
    user_agent += "CurlPagespeed";
  }
  GoogleString version =
      StrCat(" (", kModPagespeedSubrequestUserAgent,
             "/" MOD_PAGESPEED_FULL_VERSION_STRING "-" LASTCHANGE_STRING ")");
  if (!strings::EndsWith(StringPiece(user_agent), version)) {
    user_agent += version;
  }
  if (request_headers != nullptr) {
    request_headers->Add(HttpAttributes::kUserAgent, user_agent);
  }
}

}  // namespace net_instaweb

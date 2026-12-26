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

//
//  - The fetch is started by the main thread.
//  - Resolver event was hooked when a NgxFetch starting. It could
//    lookup the IP of the domain asynchronously from the DNS server.
//  - When NgxFetchResolveDone is called, It will create the request and the
//    connection. Add the write and read event to the epoll structure.
//  - The read handler parses the response. Add the response to the buffer at
//    last.

// TODO(oschaaf): Currently the first applicable connection is picked from the
// pool when re-using connections. Perhaps it would be worth it to pick the one
// that was active the longest time ago to keep a larger pool available.
// TODO(oschaaf): style: reindent namespace according to google C++ style guide
// TODO(oschaaf): Retry mechanism for failures on a re-used k-a connection.
// Currently we don't think it's going to be an issue, see the comments at
// https://github.com/apache/incubator-pagespeed-ngx/pull/781.

extern "C" {
#include <nginx.h>
}

#if (NGX_SSL)
// ABI-stable X509 verification results, supplied defensively: the OpenSSL
// headers this translation unit sees may not be the ones nginx's TLS
// library was built from (see ngx_openssl_shim.h).
#ifndef X509_V_OK
#define X509_V_OK 0
#endif
#ifndef X509_V_ERR_CERT_NOT_YET_VALID
#define X509_V_ERR_CERT_NOT_YET_VALID 9
#endif
#endif

#include <algorithm>
#include <string>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/inflating_fetch.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/public/version.h"
#include "ngx_fetch.h"
#include "ngx_fetch_body.h"
#include "ngx_openssl_shim.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/condvar.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/pool.h"
#include "pagespeed/kernel/base/pool_element.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/http/response_headers_parser.h"

namespace net_instaweb {

NgxConnection::NgxConnectionPool NgxConnection::connection_pool;
PthreadMutex NgxConnection::connection_pool_mutex;
// Default keepalive 60s.
const int64 NgxConnection::keepalive_timeout_ms = 60000;
const GoogleString NgxConnection::ka_header = StrCat(
    "keep-alive ", Integer64ToString(NgxConnection::keepalive_timeout_ms));

NgxConnection::NgxConnection(MessageHandler* handler,
                             int max_keepalive_requests) {
  c_ = nullptr;
  max_keepalive_requests_ = max_keepalive_requests;
  handler_ = handler;
  // max_keepalive_requests specifies the number of http requests that are
  // allowed to be performed over a single connection. So, a
  // max_keepalive_requests of 1 effectively disables keepalive.
  keepalive_ = max_keepalive_requests_ > 1;
}

NgxConnection::~NgxConnection() {
  CHECK(c_ == nullptr) << "NgxConnection: Underlying connection should be NULL";
}

namespace {

// Closes an outbound fetch connection, shutting down TLS first when
// present. The connection's pool (created for the TLS state) is ours.
void CloseFetchConnection(ngx_connection_t* c) {
#if (NGX_SSL)
  if (c->ssl != nullptr) {
    c->ssl->no_wait_shutdown = 1;
    c->ssl->no_send_shutdown = 1;
    (void)ngx_ssl_shutdown(c);
  }
#endif
  ngx_pool_t* pool = c->pool;
  ngx_close_connection(c);
  if (pool != nullptr) {
    ngx_destroy_pool(pool);
  }
}

}  // namespace

void NgxConnection::Terminate() {
  for (auto nc : connection_pool) {
    CloseFetchConnection(nc->c_);
    nc->c_ = nullptr;
    delete nc;
  }
  connection_pool.Clear();
}

NgxConnection* NgxConnection::Connect(ngx_peer_connection_t* pc,
                                      MessageHandler* handler,
                                      int max_keepalive_requests, bool is_ssl,
                                      StringPiece ssl_host) {
  NgxConnection* nc;
  {
    ScopedMutex lock(&NgxConnection::connection_pool_mutex);

    for (NgxConnectionPool::iterator p = connection_pool.begin();
         p != connection_pool.end(); ++p) {
      nc = *p;

      if (nc->is_ssl() == is_ssl && (!is_ssl || ssl_host == nc->ssl_host()) &&
          ngx_memn2cmp(static_cast<u_char*>(nc->sockaddr_),
                       reinterpret_cast<u_char*>(pc->sockaddr), nc->socklen_,
                       pc->socklen) == 0) {
        CHECK(nc->c_->idle) << "Pool should only contain idle connections!";

        nc->c_->idle = 0;
        nc->c_->log = pc->log;
        nc->c_->read->log = pc->log;
        nc->c_->write->log = pc->log;
        if (nc->c_->pool != nullptr) {
          nc->c_->pool->log = pc->log;
        }

        if (nc->c_->read->timer_set) {
          ngx_del_timer(nc->c_->read);
        }
        connection_pool.Remove(nc);

        ngx_log_error(NGX_LOG_DEBUG, pc->log, 0,
                      "NgxFetch: re-using connection %p (pool size: %l)", nc,
                      connection_pool.size());
        return nc;
      }
    }
  }

  int rc = ngx_event_connect_peer(pc);
  if (rc == NGX_ERROR || rc == NGX_DECLINED || rc == NGX_BUSY) {
    return nullptr;
  }

  // NgxConnection deletes itself if NgxConnection::Close()
  nc = new NgxConnection(handler, max_keepalive_requests);
  nc->SetSock(reinterpret_cast<u_char*>(pc->sockaddr), pc->socklen);
  if (is_ssl) {
    nc->SetTlsKey(ssl_host);
  }
  nc->c_ = pc->connection;
  return nc;
}

void NgxConnection::Close() {
  bool removed_from_pool = false;

  {
    ScopedMutex lock(&NgxConnection::connection_pool_mutex);
    for (NgxConnectionPool::iterator p = connection_pool.begin();
         p != connection_pool.end(); ++p) {
      if (*p == this) {
        // When we get here, that means that the connection either has timed
        // out or has been closed remotely.
        connection_pool.Remove(this);
        ngx_log_error(NGX_LOG_DEBUG, c_->log, 0,
                      "NgxFetch: removed connection %p (pool size: %l)", this,
                      connection_pool.size());
        removed_from_pool = true;
        break;
      }
    }
  }

  max_keepalive_requests_--;

  if (c_->read->timer_set) {
    ngx_del_timer(c_->read);
  }

  if (c_->write->timer_set) {
    ngx_del_timer(c_->write);
  }

  if (!keepalive_ || max_keepalive_requests_ <= 0 || removed_from_pool) {
    CloseFetchConnection(c_);
    c_ = nullptr;
    delete this;
    return;
  }

  ngx_add_timer(c_->read,
                static_cast<ngx_msec_t>(NgxConnection::keepalive_timeout_ms));

  c_->data = this;
  c_->read->handler = NgxConnection::IdleReadHandler;
  c_->write->handler = NgxConnection::IdleWriteHandler;
  c_->idle = 1;

  // This connection should not be associated with current fetch.
  c_->log = ngx_cycle->log;
  c_->read->log = ngx_cycle->log;
  c_->write->log = ngx_cycle->log;
  if (c_->pool != nullptr) {
    c_->pool->log = ngx_cycle->log;
  }

  // Allow this connection to be re-used, by adding it to the connection pool.
  {
    ScopedMutex lock(&NgxConnection::connection_pool_mutex);
    connection_pool.Add(this);
    ngx_log_error(NGX_LOG_DEBUG, c_->log, 0,
                  "NgxFetch: Added connection %p (pool size: %l - "
                  " max_keepalive_requests_ %d)",
                  this, connection_pool.size(), max_keepalive_requests_);
  }
}

void NgxConnection::IdleWriteHandler(ngx_event_t* ev) {
  ngx_connection_t* c = static_cast<ngx_connection_t*>(ev->data);
  u_char buf[1];
  int n = c->recv(c, buf, 1);
  if (c->write->timedout) {
    DCHECK(false) << "NgxFetch: write timeout not expected." << n;
  }
  if (n == NGX_AGAIN) {
    return;
  }
}

void NgxConnection::IdleReadHandler(ngx_event_t* ev) {
  ngx_connection_t* c = static_cast<ngx_connection_t*>(ev->data);
  NgxConnection* nc = static_cast<NgxConnection*>(c->data);

  if (c->read->timedout) {
    nc->set_keepalive(false);
    nc->Close();
    return;
  }

  char buf[1];
  int n;

  // not a timeout event, we should check connection
  n = recv(c->fd, buf, 1, MSG_PEEK);
  if (n == -1 && ngx_socket_errno == NGX_EAGAIN) {
    if (ngx_handle_read_event(c->read, 0) != NGX_OK) {
      nc->set_keepalive(false);
      nc->Close();
      return;
    }

    return;
  }

  nc->set_keepalive(false);
  nc->Close();
}

NgxFetch::NgxFetch(const GoogleString& url, AsyncFetch* async_fetch,
                   MessageHandler* message_handler, ngx_log_t* log)
    : str_url_(url),
      fetcher_(nullptr),
      async_fetch_(async_fetch),
      parser_(async_fetch->response_headers()),
      message_handler_(message_handler),
      bytes_received_(0),
      header_bytes_received_(0),
      fetch_start_ms_(0),
      fetch_end_ms_(0),
      done_(false),
      content_length_(-1),
      content_length_known_(false),
      addr_len_(0),
      resolver_ctx_(nullptr) {
  ngx_memzero(&url_, sizeof(url_));
  log_ = log;
  pool_ = nullptr;
  timeout_event_ = nullptr;
  connection_ = nullptr;
}

NgxFetch::~NgxFetch() {
  if (timeout_event_ != nullptr && timeout_event_->timer_set) {
    ngx_del_timer(timeout_event_);
  }
  if (connection_ != nullptr) {
    connection_->Close();
    connection_ = nullptr;
  }
  if (pool_ != nullptr) {
    ngx_destroy_pool(pool_);
    pool_ = nullptr;
  }
}

// This function is called by NgxUrlAsyncFetcher::StartFetch.
bool NgxFetch::Start(NgxUrlAsyncFetcher* fetcher) {
  fetcher_ = fetcher;
  bool ok = Init();
  if (ok) {
    ngx_log_error(NGX_LOG_DEBUG, log_, 0, "NgxFetch %p: initialized", this);
  }  // else Init() will have emitted a reason
  return ok;
}

// Create the pool, parse the url, add the timeout event and
// hook the DNS resolver if needed. Else we connect directly.
// When this returns false, our caller (NgxUrlAsyncFetcher::StartFetch)
// will call fetch->CallbackDone()
bool NgxFetch::Init() {
  pool_ = ngx_create_pool(12288, log_);
  if (pool_ == nullptr) {
    message_handler_->Message(kError, "NgxFetch: ngx_create_pool failed");
    return false;
  }

  if (!ParseUrl()) {
    message_handler_->Message(kError, "NgxFetch: ParseUrl() failed for [%s]:%s",
                              str_url_.c_str(), url_.err);
    return false;
  }

  is_https_ = StringCaseStartsWith(str_url_, "https://");
  if (is_https_) {
#if (NGX_SSL)
    if (fetcher_->proxy_.url.len != 0) {
      // Tunneling TLS through a fetch proxy needs CONNECT support, which
      // this fetcher does not implement.
      message_handler_->Message(kWarning,
                                "NgxFetch: https fetching through a fetch "
                                "proxy is not supported, failing [%s]",
                                str_url_.c_str());
      return false;
    }
    ssl_host_.assign(reinterpret_cast<char*>(url_.host.data), url_.host.len);
    ssl_host_is_ip_ =
        ngx_inet_addr(url_.host.data, url_.host.len) != INADDR_NONE;
#else
    message_handler_->Message(kWarning,
                              "NgxFetch: nginx was built without SSL "
                              "support, failing https fetch [%s]",
                              str_url_.c_str());
    return false;
#endif
  }

  timeout_event_ =
      static_cast<ngx_event_t*>(ngx_pcalloc(pool_, sizeof(ngx_event_t)));
  if (timeout_event_ == nullptr) {
    message_handler_->Message(kError,
                              "NgxFetch: ngx_pcalloc failed for timeout");
    return false;
  }

  timeout_event_->data = this;
  timeout_event_->handler = NgxFetch::TimeoutHandler;
  timeout_event_->log = log_;

  ngx_add_timer(timeout_event_, fetcher_->fetch_timeout_);
  r_ = static_cast<ngx_http_request_t*>(
      ngx_pcalloc(pool_, sizeof(ngx_http_request_t)));

  if (r_ == nullptr) {
    message_handler_->Message(kError, "NgxFetch: ngx_pcalloc failed for timer");
    return false;
  }
  status_ = static_cast<ngx_http_status_t*>(
      ngx_pcalloc(pool_, sizeof(ngx_http_status_t)));

  if (status_ == nullptr) {
    message_handler_->Message(kError,
                              "NgxFetch: ngx_pcalloc failed for status");
    return false;
  }

  // The host is either a domain name or an IP address.  First check
  // if it's a valid IP address and only if that fails fall back to
  // using the DNS resolver.

  // Maybe we have a Proxy.
  ngx_url_t* tmp_url = &url_;
  if (fetcher_->proxy_.url.len != 0) {
    tmp_url = &fetcher_->proxy_;
  }

  GoogleString s_ipaddress(reinterpret_cast<char*>(tmp_url->host.data),
                           tmp_url->host.len);
  ngx_memzero(&addr_, sizeof(addr_));
  addr_len_ = 0;
  bool have_literal_address = false;
  {
    // A literal IPv6 host may arrive with or without its square brackets.
    GoogleString v6_host = s_ipaddress;
    if (v6_host.size() >= 2 && v6_host[0] == '[' &&
        v6_host[v6_host.size() - 1] == ']') {
      v6_host = v6_host.substr(1, v6_host.size() - 2);
    }
    struct sockaddr_in* sin = reinterpret_cast<struct sockaddr_in*>(&addr_);
    sin->sin_family = AF_INET;
    sin->sin_port = htons(tmp_url->port);
    sin->sin_addr.s_addr = inet_addr(s_ipaddress.c_str());
    if (sin->sin_addr.s_addr != INADDR_NONE) {
      addr_len_ = sizeof(struct sockaddr_in);
      have_literal_address = true;
    }
#if (NGX_HAVE_INET6)
    else if (v6_host.find(':') != GoogleString::npos) {
      struct sockaddr_in6* sin6 =
          reinterpret_cast<struct sockaddr_in6*>(&addr_);
      ngx_memzero(&addr_, sizeof(addr_));
      if (ngx_inet6_addr(reinterpret_cast<u_char*>(&v6_host[0]), v6_host.size(),
                         sin6->sin6_addr.s6_addr) == NGX_OK) {
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = htons(tmp_url->port);
        addr_len_ = sizeof(struct sockaddr_in6);
        have_literal_address = true;
      }
    }
#endif
  }

  if (!have_literal_address) {
    // The host isn't a valid IP address.  Check DNS.
    ngx_resolver_ctx_t temp;
    temp.name.data = tmp_url->host.data;
    temp.name.len = tmp_url->host.len;
    resolver_ctx_ = ngx_resolve_start(fetcher_->resolver_, &temp);
    if (resolver_ctx_ == nullptr || resolver_ctx_ == NGX_NO_RESOLVER) {
      // TODO(oschaaf): this spams the log, but is useful in the fetcher's
      // current state
      message_handler_->Message(
          kError,
          "NgxFetch: Couldn't start resolving, "
          "is there a proper resolver configured in nginx.conf?");
      return false;
    } else {
      ngx_log_error(NGX_LOG_DEBUG, log_, 0,
                    "NgxFetch %p: start resolve for: %s", this,
                    s_ipaddress.c_str());
    }

    resolver_ctx_->data = this;
    resolver_ctx_->name.data = tmp_url->host.data;
    resolver_ctx_->name.len = tmp_url->host.len;

#if (nginx_version < 1005008)
    resolver_ctx_->type = NGX_RESOLVE_A;
#endif

    resolver_ctx_->handler = NgxFetch::ResolveDoneHandler;
    resolver_ctx_->timeout = fetcher_->resolver_timeout_;

    if (ngx_resolve_name(resolver_ctx_) != NGX_OK) {
      message_handler_->Message(kWarning, "NgxFetch: ngx_resolve_name failed");
      return false;
    }
  } else {
    if (InitRequest() != NGX_OK) {
      message_handler()->Message(kError, "NgxFetch: InitRequest failed");
      return false;
    }
  }
  return true;
}

const char* NgxFetch::str_url() { return str_url_.c_str(); }

// This function should be called only once. The only argument is sucess or
// not.
void NgxFetch::CallbackDone(bool success) {
  ngx_log_error(NGX_LOG_DEBUG, log_, 0, "NgxFetch %p: CallbackDone: %s", this,
                success ? "OK" : "FAIL");

  if (async_fetch_ == nullptr) {
    LOG(FATAL)
        << "BUG: NgxFetch callback called more than once on same fetch"
        << str_url_.c_str() << "(" << this << ").Please report this at"
        << "https://groups.google.com/forum/#!forum/ngx-pagespeed-discuss";
    return;
  }

  release_resolver();

  if (timeout_event_ && timeout_event_->timer_set) {
    ngx_del_timer(timeout_event_);
    timeout_event_ = nullptr;
  }

  if (connection_ != nullptr) {
    // Connection will be re-used only on responses that specify
    // 'Connection: keep-alive' in their headers.
    bool keepalive = false;

    if (success) {
      ConstStringStarVector v;
      if (async_fetch_->response_headers()->Lookup(
              StringPiece(HttpAttributes::kConnection), &v)) {
        for (auto& i : v) {
          if (*i == "keep-alive") {
            keepalive = true;
            break;
          } else if (*i == "close") {
            break;
          }
        }
      }
      ngx_log_error(NGX_LOG_DEBUG, log_, 0,
                    "NgxFetch %p: connection %p attempt keep-alive: %s", this,
                    connection_, keepalive ? "Yes" : "No");
    }

    connection_->set_keepalive(keepalive);
    connection_->Close();
    connection_ = nullptr;
  }

  if (fetcher_ != nullptr) {
    if (fetcher_->track_original_content_length() &&
        async_fetch_->response_headers()->Has(
            HttpAttributes::kXOriginalContentLength)) {
      async_fetch_->extra_response_headers()->SetOriginalContentLength(
          bytes_received_);
    }
    fetcher_->FetchComplete(this);
  }
  async_fetch_->Done(success);
  async_fetch_ = nullptr;
}

size_t NgxFetch::bytes_received() { return bytes_received_; }
void NgxFetch::bytes_received_add(int64 x) { bytes_received_ += x; }

int64 NgxFetch::fetch_start_ms() { return fetch_start_ms_; }

void NgxFetch::set_fetch_start_ms(int64 start_ms) {
  fetch_start_ms_ = start_ms;
}

int64 NgxFetch::fetch_end_ms() { return fetch_end_ms_; }

void NgxFetch::set_fetch_end_ms(int64 end_ms) { fetch_end_ms_ = end_ms; }

MessageHandler* NgxFetch::message_handler() { return message_handler_; }

bool NgxFetch::ParseUrl() {
  url_.url.len = str_url_.length();
  url_.url.data = static_cast<u_char*>(ngx_palloc(pool_, url_.url.len));
  if (url_.url.data == nullptr) {
    return false;
  }
  str_url_.copy(reinterpret_cast<char*>(url_.url.data), str_url_.length(), 0);

  return NgxUrlAsyncFetcher::ParseUrl(&url_, pool_);
}

// Issue a request after the resolver is done
void NgxFetch::ResolveDoneHandler(ngx_resolver_ctx_t* resolver_ctx) {
  NgxFetch* fetch = static_cast<NgxFetch*>(resolver_ctx->data);
  NgxUrlAsyncFetcher* fetcher = fetch->fetcher_;

  if (resolver_ctx->state != NGX_OK) {
    if (fetch->timeout_event() != nullptr &&
        fetch->timeout_event()->timer_set) {
      ngx_del_timer(fetch->timeout_event());
      fetch->set_timeout_event(nullptr);
    }
    fetch->message_handler()->Message(
        kWarning, "NgxFetch %p: failed to resolve host [%.*s]", fetch,
        static_cast<int>(resolver_ctx->name.len), resolver_ctx->name.data);
    fetch->CallbackDone(false);
    return;
  }

  // Pick an address: prefer the first IPv4 address, and fall back to the first
  // IPv6 address when the host has none. nginx already filters the list by the
  // `resolver ... ipv6=on|off` setting. nginx's resolver cache rotates the list
  // across both families, so taking the first entry would make a dual-stack
  // host go over IPv6 on some lookups only.
  ngx_uint_t i = resolver_ctx->naddrs;
#if (nginx_version < 1005008)
  // Old versions of nginx have a different definition of addrs (in_addr_t*,
  // IPv4 only).
  if (resolver_ctx->naddrs > 0) {
    i = 0;
  }
#else
  for (ngx_uint_t j = 0; j < resolver_ctx->naddrs; j++) {
    if (resolver_ctx->addrs[j].sockaddr->sa_family == AF_INET) {
      i = j;
      break;
    }
  }
#if (NGX_HAVE_INET6)
  if (i == resolver_ctx->naddrs) {
    for (ngx_uint_t j = 0; j < resolver_ctx->naddrs; j++) {
      if (resolver_ctx->addrs[j].sockaddr->sa_family == AF_INET6) {
        i = j;
        break;
      }
    }
  }
#endif
#endif

  // If no suitable address was found, we fail.
  if (i == resolver_ctx->naddrs) {
    if (fetch->timeout_event() != nullptr &&
        fetch->timeout_event()->timer_set) {
      ngx_del_timer(fetch->timeout_event());
      fetch->set_timeout_event(nullptr);
    }
    fetch->message_handler()->Message(
        kWarning, "NgxFetch %p: no suitable address for host [%.*s]", fetch,
        static_cast<int>(resolver_ctx->name.len), resolver_ctx->name.data);
    fetch->CallbackDone(false);
    // CallbackDone() tore the fetch down (released the resolver ctx and ran the
    // completion callback). Must return here, like the resolver-error branch
    // above — otherwise execution falls through and reads
    // resolver_ctx->addrs[i] with i == naddrs (out-of-bounds, on a freed ctx),
    // and may call CallbackDone() a second time (LOG(FATAL)).
    return;
  }

  ngx_memzero(&fetch->addr_, sizeof(fetch->addr_));

  // Maybe we have Proxy
  const in_port_t port = (0 != fetcher->proxy_.url.len)
                             ? htons(fetcher->proxy_.port)
                             : htons(fetch->url_.port);

#if (nginx_version < 1005008)
  struct sockaddr_in* sin =
      reinterpret_cast<struct sockaddr_in*>(&fetch->addr_);
  sin->sin_addr.s_addr = resolver_ctx->addrs[i];
  sin->sin_family = AF_INET;
  sin->sin_port = port;
  fetch->addr_len_ = sizeof(struct sockaddr_in);
#else
  struct sockaddr* resolved = resolver_ctx->addrs[i].sockaddr;
  if (resolved->sa_family == AF_INET) {
    struct sockaddr_in* sin =
        reinterpret_cast<struct sockaddr_in*>(&fetch->addr_);
    *sin = *reinterpret_cast<struct sockaddr_in*>(resolved);
    sin->sin_family = AF_INET;
    sin->sin_port = port;
    fetch->addr_len_ = sizeof(struct sockaddr_in);
  }
#if (NGX_HAVE_INET6)
  else {
    struct sockaddr_in6* sin6 =
        reinterpret_cast<struct sockaddr_in6*>(&fetch->addr_);
    *sin6 = *reinterpret_cast<struct sockaddr_in6*>(resolved);
    sin6->sin6_family = AF_INET6;
    sin6->sin6_port = port;
    fetch->addr_len_ = sizeof(struct sockaddr_in6);
  }
#endif
#endif

  u_char ip_text[NGX_SOCKADDR_STRLEN + 1];
  size_t ip_len =
      ngx_sock_ntop(reinterpret_cast<struct sockaddr*>(&fetch->addr_),
                    fetch->addr_len_, ip_text, NGX_SOCKADDR_STRLEN, 0);
  ip_text[ip_len] = '\0';

  ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                "NgxFetch %p: Resolved host [%V] to [%s]", fetch,
                &resolver_ctx->name, ip_text);

  fetch->release_resolver();

  if (fetch->InitRequest() != NGX_OK) {
    fetch->message_handler()->Message(kError, "NgxFetch: InitRequest failed");
    fetch->CallbackDone(false);
  }
}

// Prepare the request data for this fetch, and hook the write event.
int NgxFetch::InitRequest() {
  in_ = ngx_create_temp_buf(pool_, 4096);
  if (in_ == nullptr) {
    return NGX_ERROR;
  }

  FixUserAgent();

  RequestHeaders* request_headers = async_fetch_->request_headers();
  ConstStringStarVector v;
  size_t size = 0;
  bool have_host = false;
  GoogleString port;

  response_handler = NgxFetch::HandleStatusLine;
  int rc = Connect();
  if (rc == NGX_AGAIN || rc == NGX_OK) {
    if (connection_->keepalive()) {
      request_headers->Add(HttpAttributes::kConnection,
                           NgxConnection::ka_header);
    }
    const char* method = request_headers->method_string();
    size_t method_len = strlen(method);
    // A proxy needs the whole URL (RFC 9112, 3.2.2).
    GoogleString origin;
    if (fetcher_->proxy_.url.len != 0) {
      GoogleUrl(str_url_).Origin().CopyToString(&origin);
    }

    size = (method_len + 1 /* for the space */ + origin.size() + url_.uri.len +
            sizeof(" HTTP/1.0\r\n") - 1);

    for (int i = 0; i < request_headers->NumAttributes(); i++) {
      // if no explicit host header is given in the request headers,
      // we need to derive it from the url.
      if (StringCaseEqual(request_headers->Name(i), "Host")) {
        have_host = true;
      }

      // name: value\r\n
      size += request_headers->Name(i).length() +
              request_headers->Value(i).length() + 4;  // 4 for ": \r\n"
    }

    if (!have_host) {
      port = StrCat(":", IntegerToString(url_.port));
      // for "Host: " + host + ":" + port + "\r\n"
      size += url_.host.len + 8 + port.size();
    }

    size += 2;  // "\r\n";
    out_ = ngx_create_temp_buf(pool_, size);

    if (out_ == nullptr) {
      return NGX_ERROR;
    }

    out_->last = ngx_cpymem(out_->last, method, method_len);
    out_->last = ngx_cpymem(out_->last, " ", 1);
    out_->last = ngx_cpymem(out_->last, origin.data(), origin.size());
    out_->last = ngx_cpymem(out_->last, url_.uri.data, url_.uri.len);
    out_->last = ngx_cpymem(out_->last, " HTTP/1.0\r\n", 11);

    if (!have_host) {
      out_->last = ngx_cpymem(out_->last, "Host: ", 6);
      out_->last = ngx_cpymem(out_->last, url_.host.data, url_.host.len);
      out_->last = ngx_cpymem(out_->last, port.c_str(), port.size());
      out_->last = ngx_cpymem(out_->last, "\r\n", 2);
    }

    for (int i = 0; i < request_headers->NumAttributes(); i++) {
      const GoogleString& name = request_headers->Name(i);
      const GoogleString& value = request_headers->Value(i);
      out_->last = ngx_cpymem(out_->last, name.c_str(), name.length());
      *(out_->last++) = ':';
      *(out_->last++) = ' ';
      out_->last = ngx_cpymem(out_->last, value.c_str(), value.length());
      *(out_->last++) = CR;
      *(out_->last++) = LF;
    }
    *(out_->last++) = CR;
    *(out_->last++) = LF;
#if (NGX_SSL)
    // https on a fresh connection: handshake TLS before any request bytes
    // go out. A pooled TLS connection (c->ssl set) has already handshaked,
    // and its c->send/c->recv are the SSL variants — plain flow applies.
    if (is_https_ && connection_->c_->ssl == nullptr) {
      if (rc == NGX_AGAIN) {
        // TCP connect in flight; handshake once the socket is writable.
        connection_->c_->write->handler = NgxFetch::TlsConnectedHandler;
        return NGX_OK;
      }
      return StartTlsHandshake();
    }
#endif
    if (rc == NGX_AGAIN) {
      return NGX_OK;
    }
  } else if (rc < NGX_OK) {
    return rc;
  }
  CHECK(rc == NGX_OK);
  NgxFetch::ConnectionWriteHandler(connection_->c_->write);
  return NGX_OK;
}

#if (NGX_SSL)
int NgxFetch::StartTlsHandshake() {
  ngx_connection_t* c = connection_->c_;
  // ngx_ssl_create_connection allocates the TLS state from c->pool;
  // connections from ngx_event_connect_peer come without one.
  if (c->pool == nullptr) {
    c->pool = ngx_create_pool(256, c->log);
    if (c->pool == nullptr) {
      return NGX_ERROR;
    }
  }
  if (ngx_ssl_create_connection(fetcher_->ssl(), c,
                                NGX_SSL_BUFFER | NGX_SSL_CLIENT) != NGX_OK) {
    message_handler()->Message(
        kWarning, "NgxFetch: failed to create TLS connection for %s",
        str_url());
    return NGX_ERROR;
  }

  // SNI, except for IP-literal hosts (RFC 6066 forbids those).
  if (!ssl_host_is_ip_) {
    NgxOpenSslShim::Get()->SslSetTlsextHostName(c->ssl->connection,
                                                ssl_host_.c_str());
  }

  ngx_int_t rc = ngx_ssl_handshake(c);
  if (rc == NGX_AGAIN) {
    c->ssl->handler = NgxFetch::TlsHandshakeHandler;
    return NGX_OK;
  }
  if (rc == NGX_OK) {
    // Completed synchronously; verification and the request write follow
    // the same path as the async case. Failures in there run
    // CallbackDone(false) themselves, so report NGX_OK to the caller.
    TlsHandshakeHandler(c);
    return NGX_OK;
  }
  return NGX_ERROR;
}

void NgxFetch::TlsConnectedHandler(ngx_event_t* wev) {
  ngx_connection_t* c = static_cast<ngx_connection_t*>(wev->data);
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  // The TCP connect finished; a failed connect surfaces as a handshake
  // write error below.
  if (fetch->StartTlsHandshake() != NGX_OK) {
    fetch->CallbackDone(false);
  }
}

void NgxFetch::TlsHandshakeHandler(ngx_connection_t* c) {
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  if (!c->ssl->handshaked) {
    fetch->message_handler()->Message(
        kWarning, "NgxFetch: TLS handshake failed for %s", fetch->str_url());
    fetch->CallbackDone(false);
    return;
  }
  if (!fetch->VerifyTlsPeer(c)) {
    // CallbackDone(false) never pools the connection, so a peer that
    // failed verification cannot be reused.
    fetch->CallbackDone(false);
    return;
  }
  // The handshake borrowed the connection's event handlers; restore ours
  // and send the request.
  c->read->handler = NgxFetch::ConnectionReadHandler;
  c->write->handler = NgxFetch::ConnectionWriteHandler;
  NgxFetch::ConnectionWriteHandler(c->write);
}

bool NgxFetch::VerifyTlsPeer(ngx_connection_t* c) {
  // Direct OpenSSL calls go through NgxOpenSslShim; see its header.
  NgxOpenSslShim* shim = NgxOpenSslShim::Get();
  if (!fetcher_->allow_self_signed() &&
      !fetcher_->allow_unknown_certificate_authority()) {
    long verify_result = shim->SslGetVerifyResult(c->ssl->connection);
    if (verify_result != X509_V_OK &&
        !(fetcher_->allow_certificate_not_yet_valid() &&
          verify_result == X509_V_ERR_CERT_NOT_YET_VALID)) {
      message_handler()->Message(
          kWarning, "NgxFetch: certificate verification failed for %s: %s",
          str_url(), shim->X509VerifyCertErrorString(verify_result));
      return false;
    }
  }
  // The peer must present a certificate matching the requested host in all
  // modes, like the curl fetcher (CURLOPT_SSL_VERIFYHOST == 2).
  X509* cert = shim->SslGetPeerCertificate(c->ssl->connection);
  if (cert == nullptr) {
    message_handler()->Message(kWarning, "NgxFetch: no peer certificate for %s",
                               str_url());
    return false;
  }
  bool host_matches;
  if (ssl_host_is_ip_) {
    // pagespeed routinely fetches through its own vhost by IP (loopback
    // routing); ngx_ssl_check_host only matches DNS names, so IP-literal
    // hosts check the certificate's IP SANs instead.
    host_matches = shim->X509CheckIpAsc(cert, ssl_host_.c_str()) == 1;
  } else {
    ngx_str_t name;
    name.len = ssl_host_.size();
    name.data = reinterpret_cast<u_char*>(const_cast<char*>(ssl_host_.c_str()));
    host_matches = ngx_ssl_check_host(c, &name) == NGX_OK;
  }
  shim->X509Free(cert);
  if (!host_matches) {
    message_handler()->Message(
        kWarning, "NgxFetch: certificate does not match host %s for %s",
        ssl_host_.c_str(), str_url());
    return false;
  }
  return true;
}
#endif

int NgxFetch::Connect() {
  ngx_peer_connection_t pc;
  ngx_memzero(&pc, sizeof(pc));
  pc.sockaddr = reinterpret_cast<struct sockaddr*>(&addr_);
  pc.socklen = addr_len_;
  pc.name = &url_.host;

  // get callback is dummy function, it just returns NGX_OK
  pc.get = ngx_event_get_peer;
  pc.log_error = NGX_ERROR_ERR;
  pc.log = fetcher_->log_;
  pc.rcvbuf = -1;

  connection_ = NgxConnection::Connect(&pc, message_handler(),
                                       fetcher_->max_keepalive_requests_,
                                       is_https_, ssl_host_);
  ngx_log_error(NGX_LOG_DEBUG, fetcher_->log_, 0,
                "NgxFetch %p Connect() connection %p for [%s]", this,
                connection_, str_url());

  if (connection_ == nullptr) {
    return NGX_ERROR;
  }

  connection_->c_->write->handler = NgxFetch::ConnectionWriteHandler;
  connection_->c_->read->handler = NgxFetch::ConnectionReadHandler;
  connection_->c_->data = this;

  // Timer set in Init() is still in effect.
  return NGX_OK;
}

// When the fetch sends the request completely, it will hook the read event,
// and prepare to parse the response. Timer set in Init() is still in effect.
void NgxFetch::ConnectionWriteHandler(ngx_event_t* wev) {
  ngx_connection_t* c = static_cast<ngx_connection_t*>(wev->data);
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  ngx_buf_t* out = fetch->out_;
  bool ok = true;
  while (wev->ready && out->pos < out->last) {
    int n = c->send(c, out->pos, out->last - out->pos);
    ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                  "NgxFetch %p: ConnectionWriteHandler "
                  "send result %d",
                  fetch, n);

    if (n >= 0) {
      out->pos += n;
    } else if (n == NGX_AGAIN) {
      break;
    } else {
      ok = false;
      break;
    }
  }

  if (ok) {
    if (out->pos == out->last) {
      ok = ngx_handle_read_event(c->read, 0) == NGX_OK;
    } else {
      ok = ngx_handle_write_event(c->write, 0) == NGX_OK;
    }
  }

  if (!ok) {
    fetch->message_handler()->Message(
        kWarning, "NgxFetch %p: failed to hook next event", fetch);
    c->error = 1;
    fetch->CallbackDone(false);
  }
}

// Timer set in Init() is still in effect.
void NgxFetch::ConnectionReadHandler(ngx_event_t* rev) {
  ngx_connection_t* c = static_cast<ngx_connection_t*>(rev->data);
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  bool ok = true;

  while (rev->ready) {
    int n = c->recv(c, fetch->in_->start, fetch->in_->end - fetch->in_->start);

    ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                  "NgxFetch %p: ConnectionReadHandler "
                  "recv result %d",
                  fetch, n);

    if (n == NGX_AGAIN) {
      break;
    } else if (n == 0) {
      // If the content length was not known, we assume that we have read
      // all if we at least parsed the headers.
      // If we do know the content length, having a mismatch on the bytes read
      // will be interpreted as an error.
      ok = NgxFetchCompleteOnClose(
          fetch->parser_.headers_complete(), fetch->content_length_known_,
          fetch->content_length_, fetch->bytes_received_);
      fetch->done_ = true;
      break;
    } else if (n > 0) {
      fetch->in_->pos = fetch->in_->start;
      fetch->in_->last = fetch->in_->start + n;
      ok = fetch->response_handler(c);
      if (fetch->done_ || !ok) {
        break;
      }
    }
  }

  if (!ok) {  // NOLINT(bugprone-branch-clone)
    fetch->CallbackDone(false);
  } else if (fetch->done_) {
    fetch->CallbackDone(true);
  } else if (ngx_handle_read_event(rev, 0) != NGX_OK) {
    fetch->CallbackDone(false);
  }
}

// Counts parsed status line and header bytes against the same total limit
// as the default fetcher; false when the headers are over it.
bool NgxFetch::AcceptHeaderBytes(size_t consumed) {
  if (NgxFetchAcceptHeaderBytes(consumed, &header_bytes_received_)) {
    return true;
  }
  message_handler()->Message(
      kWarning, "NgxFetch %p: response headers exceed the size limit", this);
  return false;
}

// Parse the status line: "HTTP/1.1 200 OK\r\n"
bool NgxFetch::HandleStatusLine(ngx_connection_t* c) {
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                "NgxFetch %p: Handle status line", fetch);

  // This function only works after Nginx-1.1.4. Before nginx-1.1.4,
  // ngx_http_parse_status_line didn't save http_version.
  u_char* start = fetch->in_->pos;
  ngx_int_t n =
      ngx_http_parse_status_line(fetch->r_, fetch->in_, fetch->status_);
  if (!fetch->AcceptHeaderBytes(fetch->in_->pos - start)) {
    return false;
  }
  if (n == NGX_ERROR) {  // parse status line error
    fetch->message_handler()->Message(kWarning,
                                      "NgxFetch: failed to parse status line");
    return false;
  } else if (n == NGX_AGAIN) {  // not completed
    return true;
  }

  ResponseHeaders* response_headers = fetch->async_fetch_->response_headers();
  response_headers->SetStatusAndReason(
      static_cast<HttpStatus::Code>(fetch->get_status_code()));
  response_headers->set_major_version(fetch->get_major_version());
  response_headers->set_minor_version(fetch->get_minor_version());

  fetch->in_->pos += n;
  fetch->set_response_handler(NgxFetch::HandleHeader);
  if ((fetch->in_->last - fetch->in_->pos) > 0) {
    return fetch->response_handler(c);
  }
  return true;
}

// Parse the HTTP headers
bool NgxFetch::HandleHeader(ngx_connection_t* c) {
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  char* data = reinterpret_cast<char*>(fetch->in_->pos);
  size_t size = fetch->in_->last - fetch->in_->pos;
  size_t n = fetch->parser_.ParseChunk(StringPiece(data, size),
                                       fetch->message_handler_);

  ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0, "NgxFetch %p: Handle headers",
                fetch);

  if (n > size || !fetch->AcceptHeaderBytes(n)) {
    return false;
  } else if (fetch->parser_.headers_complete()) {
    // A HEAD response announces the length of a body it does not send, so
    // it is complete with its headers, like a 204 or 304.
    if (NgxFetchResponseHasNoBody(
            fetch->get_status_code(),
            fetch->async_fetch_->request_headers()->method() ==
                RequestHeaders::kHead)) {
      fetch->done_ = true;
    } else if (fetch->async_fetch_->response_headers()->FindContentLength(
                   &fetch->content_length_)) {
      if (fetch->content_length_ < 0) {
        fetch->message_handler_->Message(
            kError, "Negative content-length in response header");
        return false;
      } else {
        fetch->content_length_known_ = true;
        if (fetch->content_length_ == 0) {
          fetch->done_ = true;
        }
      }
    }

    if (fetch->fetcher_->track_original_content_length() &&
        fetch->content_length_known_) {
      fetch->async_fetch_->response_headers()->SetOriginalContentLength(
          fetch->content_length_);
    }

    fetch->in_->pos += n;
    if (!fetch->done_) {
      fetch->set_response_handler(NgxFetch::HandleBody);
      if ((fetch->in_->last - fetch->in_->pos) > 0) {
        return fetch->response_handler(c);
      }
    }
  } else {
    fetch->in_->pos += n;
  }
  return true;
}

// Read the response body
bool NgxFetch::HandleBody(ngx_connection_t* c) {
  NgxFetch* fetch = static_cast<NgxFetch*>(c->data);
  char* data = reinterpret_cast<char*>(fetch->in_->pos);
  size_t size = fetch->in_->last - fetch->in_->pos;
  NgxFetchBodyStep step =
      NgxFetchAcceptBody(fetch->content_length_known_, fetch->content_length_,
                         fetch->bytes_received_, size);
  if (step.too_large) {
    // Fail the fetch: the response body is over the size limit.
    fetch->message_handler()->Message(
        kWarning, "NgxFetch %p: response body exceeds the size limit", fetch);
    return false;
  }

  fetch->bytes_received_add(step.accept);

  ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                "NgxFetch %p: Handle body (%d bytes)", fetch, size);

  if (fetch->async_fetch_->Write(StringPiece(data, step.accept),
                                 fetch->message_handler())) {
    if (step.complete) {
      fetch->done_ = true;
    }
    fetch->in_->pos += size;
    if (step.overflow) {
      // More bytes than the announced content length: the response is
      // malformed, and the connection must not be reused.
      fetch->message_handler()->Message(
          kWarning, "NgxFetch %p: response body exceeds its content-length",
          fetch);
      return false;
    }
  } else {
    ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                  "NgxFetch %p: async fetch write failure", fetch);
    return false;
  }
  return true;
}

void NgxFetch::TimeoutHandler(ngx_event_t* tev) {
  NgxFetch* fetch = static_cast<NgxFetch*>(tev->data);
  ngx_log_error(NGX_LOG_DEBUG, fetch->log_, 0,
                "NgxFetch %p: TimeoutHandler called", fetch);
  fetch->CallbackDone(false);
}

void NgxFetch::FixUserAgent() {
  GoogleString user_agent;
  ConstStringStarVector v;
  RequestHeaders* request_headers = async_fetch_->request_headers();
  if (request_headers->Lookup(HttpAttributes::kUserAgent, &v)) {
    for (size_t i = 0, n = v.size(); i < n; i++) {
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
    user_agent += "NgxNativeFetcher";
  }
  GoogleString version =
      StrCat(" (", kModPagespeedSubrequestUserAgent,
             "/" MOD_PAGESPEED_FULL_VERSION_STRING "-" LASTCHANGE_STRING ")");
  if (!StringPiece(user_agent).ends_with(version)) {
    user_agent += version;
  }
  request_headers->Add(HttpAttributes::kUserAgent, user_agent);
}

}  // namespace net_instaweb

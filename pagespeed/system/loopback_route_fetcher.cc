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

#include "pagespeed/system/loopback_route_fetcher.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <ifaddrs.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif

#include <cstring>

#include "base/logging.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/http/public/url_async_fetcher.h"
#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"

namespace net_instaweb {

class MessageHandler;

LoopbackRouteFetcher::LoopbackRouteFetcher(const RewriteOptions* options,
                                           const GoogleString& own_ip,
                                           int own_port,
                                           const GoogleString& own_scheme,
                                           UrlAsyncFetcher* backend_fetcher)
    : options_(options),
      own_ip_(own_ip),
      own_port_(own_port),
      own_scheme_(own_scheme),
      backend_fetcher_(backend_fetcher) {
  if (own_ip_.empty()) {
    own_ip_ = "127.0.0.1";
  }
}

LoopbackRouteFetcher::~LoopbackRouteFetcher() {}

void LoopbackRouteFetcher::Fetch(const GoogleString& original_url,
                                 MessageHandler* message_handler,
                                 AsyncFetch* fetch) {
  GoogleString url = original_url;
  GoogleUrl parsed_url(original_url);

  if (!parsed_url.IsWebValid()) {
    // Fail immediately in case we can't parse the URL, rather than risk
    // getting weird handling due to inconsistencies in parsing between us
    // and backend_fetcher_.
    LOG(WARNING) << "Can't parse URL:" << original_url;
    fetch->Done(false);
    return;
  }

  RequestHeaders* request_headers = fetch->request_headers();

  // Check to see if the URL we hand to the backend has an origin we were never
  // explicitly told of, and if so just talk to loopback.
  // Note that in case of an origin mapping the parsed_url will contain the
  // fetch host, not the original host, so the domain_lawyer will know about it
  // and the if body will not run.
  if (!options_->domain_lawyer()->IsOriginKnown(parsed_url) &&
      !fetch->request_context()->IsSessionAuthorizedFetchOrigin(
          parsed_url.Origin().as_string())) {
    // If there is no host header, make sure to add one, since we are about
    // to munge the URL.
    if (request_headers->Lookup1(HttpAttributes::kHost) == nullptr) {
      request_headers->Replace(HttpAttributes::kHost, parsed_url.HostAndPort());
    }

    GoogleString path_and_leaf;
    // Includes leading slash.
    parsed_url.PathAndLeaf().CopyToString(&path_and_leaf);

    // The resource URL's scheme may reflect
    // X-Forwarded-Proto rather than the transport this server speaks on
    // own_port_ (e.g. https page URLs synthesized from an XFP header received
    // on a plain-http listener). The munged URL connects to own_port_, so it
    // must use the connection's transport scheme when the port plumbed it —
    // otherwise we attempt a TLS handshake against a plain port (or vice
    // versa), a structurally unfetchable URL whose guaranteed failure the
    // HTTP cache then remembers. The Host header set above keeps the original
    // authority, so cache keys and vhost routing are unaffected.
    StringPiece scheme =
        own_scheme_.empty() ? parsed_url.Scheme() : StringPiece(own_scheme_);
    GoogleString port_section = "";
    if (!((own_port_ == 80 && scheme == "http") ||
          (own_port_ == 443 && scheme == "https"))) {
      port_section = StrCat(":", IntegerToString(own_port_));
    }

    // Using GoogleUrl::Reset() here would be insecure (CVE-2016-3626) because
    // Reset() is for resolving urls in the context of a web page. For example,
    // Reset(base, "http://example.com") would completely disregard base and
    // just give you http://example.com.
    // See comments on GURL::Resolve().
    url = StrCat(scheme, "://", own_ip_, port_section, path_and_leaf);

    // Note that we end up with host: containing the actual URL's host, but
    // the URL containing just our IP. This is technically wrong, but the
    // The fetcher will interpret it in the way we want it to --- it will
    // connect to our IP, pass only the path portion to the host, and
    // keep the host: header matching what's in the request_headers.
  }

  backend_fetcher_->Fetch(url, message_handler, fetch);
}

bool LoopbackRouteFetcher::IsLoopbackAddr(const struct sockaddr* addr) {
  if (addr->sa_family == AF_INET) {
    const struct sockaddr_in* addr_v4 =
        reinterpret_cast<const struct sockaddr_in*>(addr);
    // 127.0.0.0/8 is the IPv4 loopback.
    // Network byte order, so char-wide indexing works consistently.
    const char* ipbytes =
        reinterpret_cast<const char*>(&addr_v4->sin_addr.s_addr);
    return (ipbytes[0] == 127);
  } else if (addr->sa_family == AF_INET6) {
    const struct sockaddr_in6* addr_v6_sock =
        reinterpret_cast<const struct sockaddr_in6*>(addr);
    const struct in6_addr& addr_v6 = addr_v6_sock->sin6_addr;

    // There are a couple of ways we can see loopbacks in IPv6: as the
    // proper IPv6 loopback, ::1, or as "IPv4-compatible IPv6 address"
    // of the IPv4 loopback, ::FFFF:127.x.y.z.

    // Regardless, the first 10 bytes ought to be 0.
    for (int b = 0; b < 10; ++b) {
      if (addr_v6.s6_addr[b] != 0) {
        return false;
      }
    }

    // If first 10 are OK, check the last 6 bytes for the 2 options.
    return (addr_v6.s6_addr[10] == 0xFF && addr_v6.s6_addr[11] == 0xFF &&
            addr_v6.s6_addr[12] == 127) ||
           (addr_v6.s6_addr[10] == 0 && addr_v6.s6_addr[11] == 0 &&
            addr_v6.s6_addr[12] == 0 && addr_v6.s6_addr[13] == 0 &&
            addr_v6.s6_addr[14] == 0 && addr_v6.s6_addr[15] == 1);
  } else {
    return false;
  }
}

bool LoopbackRouteFetcher::IsAddressOfThisHost(const struct sockaddr* addr) {
#ifdef _WIN32
  return false;
#else
  if (addr == nullptr ||
      (addr->sa_family != AF_INET && addr->sa_family != AF_INET6)) {
    return false;
  }
  // An IPv4-mapped IPv6 address (::ffff:a.b.c.d) is its IPv4 address.  The
  // family and the address are copied into locals of their own types: a
  // sockaddr pointer aimed at a local sockaddr_in would read sin_family back
  // as sa_family, which an optimized build need not see.
  int family = addr->sa_family;
  struct in_addr v4;
  struct in6_addr v6;
  if (family == AF_INET) {
    memcpy(&v4, &reinterpret_cast<const struct sockaddr_in*>(addr)->sin_addr,
           sizeof(v4));
  } else {
    memcpy(&v6, &reinterpret_cast<const struct sockaddr_in6*>(addr)->sin6_addr,
           sizeof(v6));
    if (IN6_IS_ADDR_V4MAPPED(&v6)) {
      family = AF_INET;
      memcpy(&v4, &v6.s6_addr[12], sizeof(v4));
    }
  }
  struct ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return false;
  }
  bool found = false;
  for (const struct ifaddrs* i = interfaces; i != nullptr && !found;
       i = i->ifa_next) {
    const struct sockaddr* own = i->ifa_addr;
    if (own == nullptr || own->sa_family != family) {
      continue;
    }
    if (family == AF_INET) {
      found =
          reinterpret_cast<const struct sockaddr_in*>(own)->sin_addr.s_addr ==
          v4.s_addr;
    } else {
      found =
          memcmp(&reinterpret_cast<const struct sockaddr_in6*>(own)->sin6_addr,
                 &v6, sizeof(v6)) == 0;
    }
  }
  freeifaddrs(interfaces);
  return found;
#endif
}

}  // namespace net_instaweb

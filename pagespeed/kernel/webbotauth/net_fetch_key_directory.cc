// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#include <sys/socket.h>
#endif

#include <algorithm>
#include <optional>
#include <string>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/sync_fetcher_adapter_callback.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/http_options.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/net/ssrf_guard.h"
#include "pagespeed/kernel/webbotauth/jwks.h"
#include "pagespeed/opt/http/request_context.h"

namespace net_instaweb {
namespace webbotauth {

namespace {

bool IsAscii(StringPiece s) {
  for (char c : s) {
    if (static_cast<unsigned char>(c) >= 0x80) return false;
  }
  return true;
}

// The ASCII origin ("https://host[:port]") of `url`, or false.
bool AsciiOrigin(StringPiece url, GoogleString* origin) {
  GoogleString ascii;
  if (!AsciiKeyDirectoryUrl(url, &ascii)) return false;
  GoogleUrl gurl(ascii);
  if (!gurl.IsWebValid()) return false;
  gurl.Origin().CopyToString(origin);
  return true;
}

}  // namespace

KeyDirectoryResolver::~KeyDirectoryResolver() = default;
KeyDirectoryTransport::~KeyDirectoryTransport() = default;

bool SystemKeyDirectoryResolver::Resolve(const GoogleString& host,
                                         std::vector<GoogleString>* addresses) {
  struct addrinfo hints = {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* result = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0) {
    return false;
  }
  bool found = false;
  for (struct addrinfo* ai = result; ai != nullptr; ai = ai->ai_next) {
    char text[NI_MAXHOST];
    if (getnameinfo(ai->ai_addr, static_cast<socklen_t>(ai->ai_addrlen), text,
                    sizeof(text), nullptr, 0, NI_NUMERICHOST) != 0) {
      continue;
    }
    GoogleString address(text);
    if (std::find(addresses->begin(), addresses->end(), address) ==
        addresses->end()) {
      addresses->push_back(address);
    }
    found = true;
  }
  freeaddrinfo(result);
  return found;
}

bool AsciiKeyDirectoryUrl(StringPiece url, GoogleString* ascii) {
  GoogleUrl gurl(url);
  if (!gurl.IsWebValid()) return false;
  // The URL parser gives the host in punycode when it can convert it; a host
  // it leaves non-ASCII is refused here, and the address policy refuses one
  // too.
  if (!IsAscii(gurl.Host())) return false;
  gurl.Spec().CopyToString(ascii);
  return IsAscii(*ascii);
}

bool IsAllowlistedHttpsUrl(StringPiece url,
                           const std::set<GoogleString>& allow) {
  GoogleString origin;
  if (!AsciiOrigin(url, &origin)) return false;
  if (!StringCaseStartsWith(origin, "https://")) return false;
  for (const GoogleString& entry : allow) {
    GoogleString allowed;
    if (AsciiOrigin(entry, &allowed) && StringCaseEqual(allowed, origin)) {
      return true;
    }
  }
  return false;
}

bool PrepareKeyDirectoryFetch(StringPiece url,
                              const std::set<GoogleString>& allowlist,
                              KeyDirectoryResolver* resolver,
                              GoogleString* ascii_url, GoogleString* address) {
  // An empty allowlist turns the feature off.
  if (allowlist.empty() || resolver == nullptr) return false;
  GoogleString ascii;
  if (!AsciiKeyDirectoryUrl(url, &ascii)) return false;
  if (!IsAllowlistedHttpsUrl(ascii, allowlist)) return false;

  std::optional<pagespeed::UrlAuthority> authority =
      pagespeed::ParseHttpUrl(ascii);
  if (!authority.has_value() || authority->had_userinfo) return false;
  // A host-name literal the policy blocks is refused without a lookup.
  if (pagespeed::IsBlockedHostLiteral(authority->host)) return false;

  std::vector<std::string> resolved;
  if (!authority->host_is_ip_literal) {
    std::vector<GoogleString> found;
    if (!resolver->Resolve(authority->host, &found)) return false;
    resolved.assign(found.begin(), found.end());
  }
  std::optional<pagespeed::ResolveSafeResult> safe =
      pagespeed::ResolveSafe(ascii, resolved);
  if (!safe.has_value() || safe->safe_addresses.empty()) return false;

  *ascii_url = ascii;
  *address = safe->safe_addresses.front();
  return true;
}

bool FetchKeyDirectory(StringPiece url, const std::set<GoogleString>& allowlist,
                       int64_t timeout_ms, size_t max_response_bytes,
                       const KeyDirectoryFetchContext& context,
                       GoogleString* body) {
  if (context.transport == nullptr || context.thread_system == nullptr ||
      context.timer == nullptr) {
    return false;
  }
  GoogleString ascii_url, address;
  if (!PrepareKeyDirectoryFetch(url, allowlist, context.resolver, &ascii_url,
                                &address)) {
    return false;
  }

  HttpOptions http_options;
  http_options.respect_vary = false;
  RequestContextPtr request_ctx(new RequestContext(
      http_options, context.thread_system->NewMutex(), context.timer));

  GoogleString out;
  StringWriter writer(&out);
  // Released after the blocking wait; the callback owns the writer until
  // then, so a late Done() (after the wait gave up) cannot write to freed
  // memory.
  SyncFetcherAdapterCallback* cb = new SyncFetcherAdapterCallback(
      context.thread_system, &writer, request_ctx);
  context.transport->FetchPinned(ascii_url, address, timeout_ms,
                                 max_response_bytes, context.handler, cb);

  bool done = false;
  int status_code = 0;
  if (cb->LockIfNotReleased()) {
    int64_t now_ms = context.timer->NowMonotonicMs();
    for (int64_t end_ms = now_ms + timeout_ms;
         !cb->IsDoneLockHeld() && now_ms < end_ms;
         now_ms = context.timer->NowMonotonicMs()) {
      cb->TimedWait(std::max(static_cast<int64_t>(0), end_ms - now_ms));
    }
    done = cb->IsDoneLockHeld();
    if (done) {
      status_code = cb->response_headers()->status_code();
    }
    cb->Unlock();
  }

  // Only a 200 is a key directory: a redirect is never followed, and its
  // target never fetched.
  bool ok = false;
  if (done && cb->success() && status_code == HttpStatus::kOK &&
      out.size() <= max_response_bytes) {
    *body = out;
    ok = true;
  }
  cb->Release();
  return ok;
}

KeyLookupResult NetFetchKeyDirectory::GetKey(StringPiece host,
                                             StringPiece keyid,
                                             int64_t /*now_unix_sec*/) {
  // The directory URL comes from operator config, never a request header.
  auto it = options_.host_to_directory_url.find(
      GoogleString(host.data(), host.size()));
  if (it == options_.host_to_directory_url.end()) {
    return KeyLookupResult::Error();
  }
  GoogleString body;
  if (!FetchKeyDirectory(it->second, options_.host_allowlist,
                         options_.fetch_timeout_ms, options_.max_response_bytes,
                         context_, &body)) {
    return KeyLookupResult::Error();
  }
  GoogleString raw_key;
  if (!ExtractEd25519Key(body, keyid, &raw_key)) {
    return KeyLookupResult::NotFound();
  }
  return KeyLookupResult::Found(raw_key);
}

}  // namespace webbotauth
}  // namespace net_instaweb

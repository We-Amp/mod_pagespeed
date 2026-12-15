// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Key-directory fetches: the one path every remote Web-Bot-Auth / RSL-CAP key
// directory is fetched through (the background warmer and NetFetchKeyDirectory
// both call FetchKeyDirectory()).
//
// The flow, all of it fail-closed (any doubt means no fetch, no keys):
//   1. The configured URL is taken in its ASCII form (the host in punycode);
//      a URL whose host has no ASCII form is refused.
//   2. https only, and the URL's origin must be on the operator's allowlist
//      (default empty, which turns the feature off). The URL comes from
//      operator configuration, never from a request header.
//   3. The host is resolved, and the module's address policy
//      (pagespeed/kernel/net/ssrf_guard) checks the result: the set must be
//      non-empty and every address must be a public one. A host-name literal
//      the policy blocks is refused before resolution.
//   4. One checked address is pinned: the transport connects to it and no
//      other, with the URL's host as the TLS server name, always verifying
//      the server certificate and host name, never through a proxy, and
//      without following redirects.
//   5. Only a 200 whose body is within the size cap counts; the wait is
//      bounded.
// Every failure -> KeyLookupResult::kError -> Verdict::kUnknown.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_NET_FETCH_KEY_DIRECTORY_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_NET_FETCH_KEY_DIRECTORY_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"

namespace net_instaweb {

class AsyncFetch;
class ThreadSystem;
class Timer;

namespace webbotauth {

// Looks up the addresses of a host name.
class KeyDirectoryResolver {
 public:
  virtual ~KeyDirectoryResolver();
  // Appends the textual IPv4 and IPv6 addresses of `host` to *addresses.
  // Returns false when the name does not resolve.
  virtual bool Resolve(const GoogleString& host,
                       std::vector<GoogleString>* addresses) = 0;
};

// The system resolver (getaddrinfo). Blocks; call it off the event loop.
class SystemKeyDirectoryResolver : public KeyDirectoryResolver {
 public:
  bool Resolve(const GoogleString& host,
               std::vector<GoogleString>* addresses) override;
};

// The connection key-directory fetches go over.
class KeyDirectoryTransport {
 public:
  virtual ~KeyDirectoryTransport();
  // Starts fetching the https `url` over a connection to `address` (a bare
  // IP address), with the URL's host as the TLS server name. An
  // implementation must verify the server certificate and host name, must
  // not use a proxy and must not follow redirects. Completes `fetch`, on any
  // thread.
  virtual void FetchPinned(const GoogleString& url, const GoogleString& address,
                           int64_t timeout_ms, size_t max_response_bytes,
                           MessageHandler* handler, AsyncFetch* fetch) = 0;
};

// Sets *ascii to `url` with its host in ASCII (punycode) form. Returns false
// when the URL is not a valid http(s) URL or its host has no ASCII form.
bool AsciiKeyDirectoryUrl(StringPiece url, GoogleString* ascii);

// Returns true iff `url` is an https URL whose origin is in `allow`, both
// taken in their ASCII form (case-insensitive; a default port compares equal
// to no port).
bool IsAllowlistedHttpsUrl(StringPiece url,
                           const std::set<GoogleString>& allow);

// Steps 1-3 above. On success sets *ascii_url to the URL to fetch and
// *address to the address to connect to.
bool PrepareKeyDirectoryFetch(StringPiece url,
                              const std::set<GoogleString>& allowlist,
                              KeyDirectoryResolver* resolver,
                              GoogleString* ascii_url, GoogleString* address);

// What a key-directory fetch runs with. Owns none of its pointers.
struct KeyDirectoryFetchContext {
  KeyDirectoryTransport* transport = nullptr;
  KeyDirectoryResolver* resolver = nullptr;
  ThreadSystem* thread_system = nullptr;
  Timer* timer = nullptr;
  MessageHandler* handler = nullptr;
};

// The whole flow, blocking for at most `timeout_ms` once the fetch started.
// Returns true and sets *body only for a 200 whose body is at most
// `max_response_bytes`.
bool FetchKeyDirectory(StringPiece url, const std::set<GoogleString>& allowlist,
                       int64_t timeout_ms, size_t max_response_bytes,
                       const KeyDirectoryFetchContext& context,
                       GoogleString* body);

class NetFetchKeyDirectory : public KeyDirectoryProvider {
 public:
  struct Options {
    std::set<GoogleString> host_allowlist;  // operator https origins
    std::map<GoogleString, GoogleString>
        host_to_directory_url;                       // host->JWKS url
    size_t max_response_bytes = size_t{256} * 1024;  // 256 KiB
    int64_t fetch_timeout_ms = 2000;
  };

  NetFetchKeyDirectory(const KeyDirectoryFetchContext& context,
                       const Options& options)
      : context_(context), options_(options) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

 private:
  KeyDirectoryFetchContext context_;
  Options options_;
};

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_NET_FETCH_KEY_DIRECTORY_H_

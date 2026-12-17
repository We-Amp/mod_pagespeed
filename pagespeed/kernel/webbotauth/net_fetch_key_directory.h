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
//   3. The host is resolved within the fetch's time budget, and the module's
//      address policy (pagespeed/kernel/net/ssrf_guard) checks the result:
//      the set must be non-empty and every address must be a public one. A
//      host-name literal the policy blocks is refused before resolution.
//   4. The checked addresses are tried in order, each one pinned: the
//      transport connects to it and no other, with the URL's host as the TLS
//      server name, always verifying the server certificate and host name,
//      never through a proxy, and without following redirects. The next
//      address is tried only when no verified response came back (no
//      connection, or a failed certificate or host-name check); any response
//      ends the fetch.
//   5. Only a 200 whose body is within the size cap counts; the whole fetch,
//      name lookup included, is bounded by one time budget.
// Every failure -> KeyLookupResult::kError -> Verdict::kUnknown.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_NET_FETCH_KEY_DIRECTORY_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_NET_FETCH_KEY_DIRECTORY_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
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
  // Like Resolve(), but returns false once `timeout_ms` has passed without
  // an answer. This default waits for Resolve().
  virtual bool ResolveWithin(const GoogleString& host, int64_t timeout_ms,
                             std::vector<GoogleString>* addresses);
};

// The system resolver (getaddrinfo). Blocks for as long as the lookup takes;
// call it through a BoundedKeyDirectoryResolver.
class SystemKeyDirectoryResolver : public KeyDirectoryResolver {
 public:
  bool Resolve(const GoogleString& host,
               std::vector<GoogleString>* addresses) override;
};

// Runs the lookups of a blocking resolver on a helper thread and waits for
// each at most its time limit, so a slow name server holds up the caller
// (a warmer that is stopping, say) for no longer than that.
//
// One lookup runs at a time. A lookup that outlives its caller keeps its
// thread until it ends and its answer is dropped; later lookups wait for it
// within their own time limit and fail if it is still running, and one
// warning is logged until it ends. So a lookup that never ends holds one
// thread and nothing more.
class BoundedKeyDirectoryResolver : public KeyDirectoryResolver {
 public:
  // `blocking` is shared with the helper threads, so it lives as long as
  // the last of them. `thread_system` must outlive this object; `handler`
  // (may be null) is used on the caller's thread only. Resolve() waits at
  // most `timeout_ms`.
  BoundedKeyDirectoryResolver(std::shared_ptr<KeyDirectoryResolver> blocking,
                              ThreadSystem* thread_system,
                              MessageHandler* handler, int64_t timeout_ms);
  ~BoundedKeyDirectoryResolver() override;

  bool Resolve(const GoogleString& host,
               std::vector<GoogleString>* addresses) override;
  bool ResolveWithin(const GoogleString& host, int64_t timeout_ms,
                     std::vector<GoogleString>* addresses) override;

 private:
  struct State;
  struct Lookup;
  class LookupThread;

  // Logs the warning for a lookup that is still running, once per lookup.
  void LogStillRunning(int64_t timeout_ms);

  std::shared_ptr<KeyDirectoryResolver> blocking_;
  ThreadSystem* thread_system_;
  MessageHandler* handler_;
  int64_t timeout_ms_;
  std::shared_ptr<State> state_;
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

// Steps 1-3 above, waiting at most `timeout_ms` for the name lookup. On
// success sets *ascii_url to the URL to fetch and *addresses to the
// addresses to try, in order.
bool PrepareKeyDirectoryFetch(StringPiece url,
                              const std::set<GoogleString>& allowlist,
                              KeyDirectoryResolver* resolver,
                              int64_t timeout_ms, GoogleString* ascii_url,
                              std::vector<GoogleString>* addresses);

// What a key-directory fetch runs with. Owns none of its pointers.
struct KeyDirectoryFetchContext {
  KeyDirectoryTransport* transport = nullptr;
  KeyDirectoryResolver* resolver = nullptr;
  ThreadSystem* thread_system = nullptr;
  Timer* timer = nullptr;
  MessageHandler* handler = nullptr;
};

// The whole flow, blocking for at most `timeout_ms` in all, name lookup and
// every address tried included. Returns true and sets *body only for a 200
// whose body is at most `max_response_bytes`.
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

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
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "net/instaweb/http/public/async_fetch.h"
#include "net/instaweb/http/public/sync_fetcher_adapter_callback.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/base/thread.h"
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

bool KeyDirectoryResolver::ResolveWithin(const GoogleString& host,
                                         int64_t /*timeout_ms*/,
                                         std::vector<GoogleString>* addresses) {
  return Resolve(host, addresses);
}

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

// Shared by the resolver and its helper threads; outlives both.
struct BoundedKeyDirectoryResolver::State {
  std::mutex mutex;
  std::condition_variable changed;
  // A helper thread is running a lookup.
  bool busy = false;
  // The running lookup outlived a caller and that was logged.
  bool still_running_logged = false;
};

// One lookup's answer, shared by its caller and its helper thread; guarded
// by State::mutex.
struct BoundedKeyDirectoryResolver::Lookup {
  bool done = false;
  bool ok = false;
  std::vector<GoogleString> addresses;
};

// Runs one lookup, records its answer, and deletes itself. Touches only what
// it shares with the resolver through shared pointers, so it may outlive
// both its caller and the resolver.
class BoundedKeyDirectoryResolver::LookupThread : public ThreadSystem::Thread {
 public:
  LookupThread(ThreadSystem* thread_system,
               std::shared_ptr<KeyDirectoryResolver> blocking,
               std::shared_ptr<State> state, std::shared_ptr<Lookup> lookup,
               GoogleString host)
      : Thread(thread_system, "wba-lookup", ThreadSystem::kDetached),
        blocking_(std::move(blocking)),
        state_(std::move(state)),
        lookup_(std::move(lookup)),
        host_(std::move(host)) {}

  void Run() override {
    std::vector<GoogleString> found;
    const bool ok = blocking_->Resolve(host_, &found);
    std::shared_ptr<State> state = state_;
    {
      std::lock_guard<std::mutex> lock(state->mutex);
      lookup_->ok = ok;
      lookup_->addresses.swap(found);
      lookup_->done = true;
      state->busy = false;
      state->still_running_logged = false;
    }
    state->changed.notify_all();
    delete this;
  }

 private:
  std::shared_ptr<KeyDirectoryResolver> blocking_;
  std::shared_ptr<State> state_;
  std::shared_ptr<Lookup> lookup_;
  GoogleString host_;
};

BoundedKeyDirectoryResolver::BoundedKeyDirectoryResolver(
    std::shared_ptr<KeyDirectoryResolver> blocking, ThreadSystem* thread_system,
    MessageHandler* handler, int64_t timeout_ms)
    : blocking_(std::move(blocking)),
      thread_system_(thread_system),
      handler_(handler),
      timeout_ms_(timeout_ms),
      state_(std::make_shared<State>()) {}

BoundedKeyDirectoryResolver::~BoundedKeyDirectoryResolver() = default;

bool BoundedKeyDirectoryResolver::Resolve(
    const GoogleString& host, std::vector<GoogleString>* addresses) {
  return ResolveWithin(host, timeout_ms_, addresses);
}

bool BoundedKeyDirectoryResolver::ResolveWithin(
    const GoogleString& host, int64_t timeout_ms,
    std::vector<GoogleString>* addresses) {
  if (blocking_ == nullptr || thread_system_ == nullptr || timeout_ms <= 0) {
    return false;
  }
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  auto lookup = std::make_shared<Lookup>();
  {
    std::unique_lock<std::mutex> lock(state_->mutex);
    // One lookup at a time: wait for a running one to end.
    if (!state_->changed.wait_until(lock, deadline,
                                    [this] { return !state_->busy; })) {
      lock.unlock();
      LogStillRunning(timeout_ms);
      return false;
    }
    state_->busy = true;
  }
  auto* thread =
      new LookupThread(thread_system_, blocking_, state_, lookup, host);
  if (!thread->Start()) {
    delete thread;
    {
      std::lock_guard<std::mutex> lock(state_->mutex);
      state_->busy = false;
    }
    state_->changed.notify_all();
    return false;
  }
  std::unique_lock<std::mutex> lock(state_->mutex);
  if (!state_->changed.wait_until(lock, deadline,
                                  [&lookup] { return lookup->done; })) {
    // The helper thread keeps the lookup; its answer is dropped.
    lock.unlock();
    LogStillRunning(timeout_ms);
    return false;
  }
  if (!lookup->ok) return false;
  addresses->insert(addresses->end(), lookup->addresses.begin(),
                    lookup->addresses.end());
  return true;
}

void BoundedKeyDirectoryResolver::LogStillRunning(int64_t timeout_ms) {
  {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (!state_->busy || state_->still_running_logged) return;
    state_->still_running_logged = true;
  }
  if (handler_ != nullptr) {
    handler_->Message(kWarning,
                      "Web Bot Auth: a key-directory host name lookup is "
                      "still running after %d ms; key-directory fetches fail "
                      "until it ends.",
                      static_cast<int>(timeout_ms));
  }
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
                              int64_t timeout_ms, GoogleString* ascii_url,
                              std::vector<GoogleString>* addresses) {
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
    if (!resolver->ResolveWithin(authority->host, timeout_ms, &found)) {
      return false;
    }
    resolved.assign(found.begin(), found.end());
  }
  std::optional<pagespeed::ResolveSafeResult> safe =
      pagespeed::ResolveSafe(ascii, resolved);
  if (!safe.has_value() || safe->safe_addresses.empty()) return false;

  *ascii_url = ascii;
  addresses->assign(safe->safe_addresses.begin(), safe->safe_addresses.end());
  return true;
}

namespace {

// The outcome of one pinned fetch.
enum class AttemptResult {
  kOk,          // a 200 within the size cap; *body is set
  kResponse,    // the server answered, with anything else
  kNoResponse,  // no verified response: try the next address
};

AttemptResult FetchFrom(const GoogleString& ascii_url,
                        const GoogleString& address, int64_t timeout_ms,
                        size_t max_response_bytes,
                        const KeyDirectoryFetchContext& context,
                        GoogleString* body) {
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

  // A transfer that did not complete (no connection, a failed certificate
  // or host-name check, a timeout) carries no response from the server.
  AttemptResult result = AttemptResult::kNoResponse;
  if (done && cb->success()) {
    // Only a 200 is a key directory: a redirect is never followed, and its
    // target never fetched.
    result = AttemptResult::kResponse;
    if (status_code == HttpStatus::kOK && out.size() <= max_response_bytes) {
      *body = out;
      result = AttemptResult::kOk;
    }
  }
  cb->Release();
  return result;
}

}  // namespace

bool FetchKeyDirectory(StringPiece url, const std::set<GoogleString>& allowlist,
                       int64_t timeout_ms, size_t max_response_bytes,
                       const KeyDirectoryFetchContext& context,
                       GoogleString* body) {
  if (context.transport == nullptr || context.thread_system == nullptr ||
      context.timer == nullptr) {
    return false;
  }
  const int64_t end_ms = context.timer->NowMonotonicMs() + timeout_ms;
  GoogleString ascii_url;
  std::vector<GoogleString> addresses;
  if (!PrepareKeyDirectoryFetch(url, allowlist, context.resolver, timeout_ms,
                                &ascii_url, &addresses)) {
    return false;
  }
  // Every address passed the address policy; each is tried with the same
  // checks, within what is left of the time budget.
  for (const GoogleString& address : addresses) {
    const int64_t left_ms = end_ms - context.timer->NowMonotonicMs();
    if (left_ms <= 0) break;
    switch (FetchFrom(ascii_url, address, left_ms, max_response_bytes, context,
                      body)) {
      case AttemptResult::kOk:
        return true;
      case AttemptResult::kResponse:
        return false;
      case AttemptResult::kNoResponse:
        break;
    }
  }
  return false;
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

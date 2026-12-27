// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// KeyDirectoryWarmer: the off-request background refresher for a remote
// Web-Bot-Auth / RSL-CAP key directory. It exists so the
// request path can stay strictly synchronous and non-blocking: all network I/O
// happens HERE, off the nginx event loop, and only its result (keys in a shared
// blocking cache) is read synchronously at request time.
//
// Mechanism: a DEDICATED per-worker thread (NOT a Scheduler alarm -- alarms must
// be lightweight, and run with the scheduler mutex held; a multi-second blocking
// fetch there would stall all scheduler work). Each cycle the thread does one
// bounded blocking HTTPS fetch of the directory JWKS through FetchKeyDirectory()
// (net_fetch_key_directory.h: allowlist, address checks, pinned connection,
// full certificate and host-name verification) and writes every kid-bearing key
// into the cache as a positive entry via WarmKeyDirectoryCache(). Between
// cycles it waits one (jittered) refresh interval on a condvar, interruptibly.
// After a refresh that fetched nothing it waits less (NextWaitMs): 30 seconds,
// then twice as long after each further failure, up to the refresh interval,
// so a directory that was briefly unreachable is back within a minute rather
// than after a whole interval.
// D4 strict-expiry: a failed refresh writes nothing; stale entries lapse on
// their own TTL (no serve-stale).
//
// Transport: the KeyDirectoryTransport must complete fetches on its own I/O
// thread (the dedicated curl transport does), since the warmer blocks.
//
// Several serving processes that share one cache path each run a warmer for
// the same directory. When given the cache path's NamedLockManager
// (set_lock_manager), only the process that holds the directory's lease
// fetches; the others skip the fetch and read what it wrote to the cache. The
// holder keeps the lease between cycles and renews it every cycle, and
// releases it when a refresh fetched nothing, so another process tries at
// its own next cycle, and the process itself tries again after its shorter
// retry wait; while a directory stays unreachable every process that gets
// the lease does so, each with one bounded fetch per retry step. A lease
// whose holder stopped renewing (a process that died) can be taken over once
// it is older than LeaseMs(). Every attempt is a single non-waiting try at the
// process's own jittered time, so a freed lease is taken by one process, not
// all at once. Without a lock manager every cycle fetches.
//
// Lifetime: construct, then Start(). On shutdown call Stop() (signals quit +
// Join) BEFORE the transport/cache it borrows are torn down. Owns none of its
// pointer arguments.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_WARMER_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_WARMER_H_

#include <cstdint>
#include <memory>
#include <set>

#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/ref_counted_ptr.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_annotations.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"

namespace net_instaweb {

class NamedLock;
class NamedLockManager;
class Timer;

namespace webbotauth {

class KeyDirectoryWarmer : public ThreadSystem::Thread {
 public:
  struct Config {
    GoogleString realm;  // cache namespace ("wba" / "rsl")
    GoogleString host;   // cache-key host identity (directory_host)
    GoogleString url;    // JWKS fetch URL
    std::set<GoogleString> allowlist;  // https-origin allowlist (empty=off)
    int64_t refresh_sec = 3600;        // base refresh interval
    int64_t jitter_sec = 0;            // per-worker spread added to each wait
    int64_t fetch_timeout_ms = 2000;   // bounded blocking-fetch wait
    size_t max_response_bytes = size_t{256} * 1024;
    int64_t positive_ttl_sec = 3600;  // cache entry lifetime (clamped in core)

    // How long one lease attempt may wait for the lock manager's answer. The
    // shared-memory and in-process lock managers answer a non-waiting attempt
    // at once; a lock may answer later, and an attempt with no answer in time
    // counts as not taken.
    int64_t lock_decision_wait_ms = 1000;
  };

  // MaybeRefresh() returns this when another process holds the lease.
  static constexpr int kRefreshSkipped = -1;
  // Added to the refresh interval to get the lease age after which another
  // process may take the lease over: covers the per-process jitter (under
  // 30 s) of the holder's next renewal, plus margin.
  static constexpr int64_t kLeaseSlackSec = 90;

  // Key-entry lifetime for a refresh interval: two intervals plus this
  // slack, so keys outlast a holder that died until another process takes
  // the lease over (at most 2 intervals + kLeaseSlackSec + jitter + fetch).
  static constexpr int64_t kTtlSlackSec = 300;
  static constexpr int64_t PositiveTtlSec(int64_t refresh_sec) {
    return 2 * refresh_sec + kTtlSlackSec;
  }
  // The longest refresh interval whose key lifetime the cache does not cap
  // (kTtlMaxSec): above it, keys could lapse before a takeover.
  static constexpr int64_t kMaxRefreshSec = (kTtlMaxSec - kTtlSlackSec) / 2;
  static_assert(kLeaseSlackSec + 30 + 2 * 2 < kTtlSlackSec,
                "a takeover must fit in the key lifetime's slack");

  // Parses a refresh setting in seconds: empty, invalid or not positive
  // gives 3600; the result is kept within [60, kMaxRefreshSec].
  // *above_max (may be null) tells whether the setting was above
  // kMaxRefreshSec.
  static int64_t ParseRefreshSec(StringPiece spec, bool* above_max);

  // Does NOT take ownership of any pointer argument. `cache` must be a blocking
  // CacheInterface (Cyclone). `transport` must complete fetches on its own
  // I/O thread.
  KeyDirectoryWarmer(const Config& config, KeyDirectoryTransport* transport,
                     KeyDirectoryResolver* resolver, CacheInterface* cache,
                     ThreadSystem* thread_system, Timer* timer,
                     MessageHandler* handler);
  ~KeyDirectoryWarmer() override;

  // Signal the run loop to quit and Join the thread. Idempotent; safe even if
  // Start() was never called.
  void Stop();

  // The lock manager of the cache path the warmer writes into; may be null
  // (every cycle then fetches). Not owned; must outlive the warmer. Call
  // before Start().
  void set_lock_manager(NamedLockManager* lock_manager) {
    lock_manager_ = lock_manager;
  }

  // One cycle of the run loop: take or renew the directory's lease, then
  // RefreshOnce(). Returns kRefreshSkipped, without fetching, when another
  // process holds the lease.
  int MaybeRefresh();

  // How long the run loop waits after a cycle that returned `result` (what
  // MaybeRefresh() gave): the refresh interval after a refresh that wrote
  // keys or a cycle another process covered; kFirstRetrySec after one that
  // fetched nothing, then twice as long after each further one, never longer
  // than the refresh interval. Only a refresh that wrote keys starts the
  // steps over; a skipped cycle leaves them where they were. The
  // per-process spread is added to every wait. Only called on the warmer
  // thread (or directly by unit tests).
  int64_t NextWaitMs(int result);
  // The first wait after a refresh that fetched nothing.
  static constexpr int64_t kFirstRetrySec = 30;

  // The lease's lock name: bounded in length whatever the URL.
  GoogleString LeaseName() const;
  // The lease age after which another process may take it over.
  int64_t LeaseMs() const;

  // One synchronous refresh cycle: blocking-fetch the JWKS (SSRF-guarded, size-
  // capped) and populate the cache. Returns the number of keys written (0 on any
  // fetch/parse failure). Used by the run loop AND directly by unit tests (which
  // inject a fake synchronous fetcher).
  int RefreshOnce();

 protected:
  void Run() override;

 private:
  // Blocking-fetch the configured URL into *body through FetchKeyDirectory().
  // Returns true only on a 200 whose body is within the cap.
  bool FetchJwksBody(GoogleString* body);

  // Wait up to `wait_ms`, or until Stop() is called, whichever comes first.
  // Returns true if the warmer should quit.
  bool WaitMsOrQuit(int64_t wait_ms);

  // Takes the lease if it is free or older than LeaseMs(). Never waits for
  // the lock itself; waits at most lock_decision_wait_ms for the answer.
  bool TakeLease();

  int64_t InitialDelayMs() const;
  int64_t RefreshIntervalMs() const;

  Config config_;
  KeyDirectoryTransport* transport_;  // not owned
  KeyDirectoryResolver* resolver_;    // not owned
  CacheInterface* cache_;             // not owned (blocking)
  ThreadSystem* thread_system_;       // not owned
  Timer* timer_;                      // not owned
  MessageHandler* handler_;           // not owned

  // Kids written in the previous successful refresh, so a refresh that observes a
  // key's removal can promptly evict it (rather than waiting out its TTL). Only
  // touched on the warmer thread.
  std::set<GoogleString> last_kids_;

  // The lease, and an attempt to take it that was not answered in time. Only
  // touched on the warmer thread (or after it was joined). lock_manager_ is
  // not owned and may be null.
  class LeaseAttempt;
  class LeaseCallback;
  NamedLockManager* lock_manager_ = nullptr;
  std::unique_ptr<NamedLock> lease_;
  RefCountedPtr<LeaseAttempt> unanswered_attempt_;

  // The retry step after the last refresh that fetched nothing, without the
  // spread; 0 when no refresh failed since the last one that wrote keys.
  // Only touched on the warmer thread.
  int64_t retry_step_ms_ = 0;

  std::unique_ptr<ThreadSystem::CondvarCapableMutex> mutex_;
  std::unique_ptr<ThreadSystem::Condvar> condvar_;
  bool quit_ GUARDED_BY(mutex_);

  KeyDirectoryWarmer(const KeyDirectoryWarmer&) = delete;
  KeyDirectoryWarmer& operator=(const KeyDirectoryWarmer&) = delete;
};

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_WARMER_H_

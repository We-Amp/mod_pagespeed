// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"

#include <algorithm>
#include <cstdint>

#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/condvar.h"
#include "pagespeed/kernel/base/function.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/named_lock_manager.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"

namespace net_instaweb {
namespace webbotauth {

// The answer to one attempt to take the lease. Shared with the lock
// callback, which may run after the warmer stopped waiting for it.
class KeyDirectoryWarmer::LeaseAttempt
    : public RefCounted<KeyDirectoryWarmer::LeaseAttempt> {
 public:
  explicit LeaseAttempt(ThreadSystem* thread_system)
      : mutex_(thread_system->NewMutex()), condvar_(mutex_->NewCondvar()) {}

  void Answer(bool granted) {
    ScopedMutex lock(mutex_.get());
    answered_ = true;
    granted_ = granted;
    condvar_->Broadcast();
  }

  bool answered() {
    ScopedMutex lock(mutex_.get());
    return answered_;
  }

  // Waits up to `wait_ms` on `timer`'s monotonic clock for the answer.
  // Returns true only when the lease was granted.
  bool WaitForGrant(Timer* timer, int64_t wait_ms) {
    ScopedMutex lock(mutex_.get());
    const int64_t deadline_ms = timer->NowMonotonicMs() + wait_ms;
    while (!answered_) {
      const int64_t remaining_ms = deadline_ms - timer->NowMonotonicMs();
      if (remaining_ms <= 0) {
        break;
      }
      condvar_->TimedWait(remaining_ms);
    }
    return answered_ && granted_;
  }

 private:
  friend class RefCounted<LeaseAttempt>;
  ~LeaseAttempt() = default;

  std::unique_ptr<ThreadSystem::CondvarCapableMutex> mutex_;
  std::unique_ptr<ThreadSystem::Condvar> condvar_;
  bool answered_ = false;
  bool granted_ = false;
};

// Passes the lock manager's answer to a LeaseAttempt.
class KeyDirectoryWarmer::LeaseCallback : public Function {
 public:
  explicit LeaseCallback(const RefCountedPtr<LeaseAttempt>& attempt)
      : attempt_(attempt) {}

 protected:
  void Run() override { attempt_->Answer(true); }
  void Cancel() override { attempt_->Answer(false); }

 private:
  RefCountedPtr<LeaseAttempt> attempt_;
};

KeyDirectoryWarmer::KeyDirectoryWarmer(const Config& config,
                                       KeyDirectoryTransport* transport,
                                       KeyDirectoryResolver* resolver,
                                       CacheInterface* cache,
                                       ThreadSystem* thread_system,
                                       Timer* timer, MessageHandler* handler)
    : Thread(thread_system, "webbotauth_key_warmer", ThreadSystem::kJoinable),
      config_(config),
      transport_(transport),
      resolver_(resolver),
      cache_(cache),
      thread_system_(thread_system),
      timer_(timer),
      handler_(handler),
      mutex_(thread_system->NewMutex()),
      condvar_(mutex_->NewCondvar()),
      quit_(false) {}

// Stop() joins the thread first; then lease_ is destroyed, which releases
// the lease if it is still held.
KeyDirectoryWarmer::~KeyDirectoryWarmer() { Stop(); }

void KeyDirectoryWarmer::Stop() {
  bool was_running;
  {
    ScopedMutex lock(mutex_.get());
    was_running = !quit_;
    quit_ = true;
    condvar_->Signal();
  }
  // Join only on the transition running->quit, and only if the thread started.
  if (was_running && Started()) {
    Join();
  }
}

int64_t KeyDirectoryWarmer::InitialDelayMs() const {
  // A short, jittered initial delay: let the worker finish init and spread the
  // first fetch across workers so they don't stampede the directory at once.
  return (1 + config_.jitter_sec) * Timer::kSecondMs;
}

int64_t KeyDirectoryWarmer::RefreshIntervalMs() const {
  int64_t sec = config_.refresh_sec + config_.jitter_sec;
  if (sec < 1) sec = 1;
  return sec * Timer::kSecondMs;
}

int64_t KeyDirectoryWarmer::NextWaitMs(int result) {
  const int64_t interval_ms = RefreshIntervalMs();
  if (result > 0) {
    // Keys written: the next failure starts at the first step again.
    retry_step_ms_ = 0;
    return interval_ms;
  }
  if (result < 0) {
    // Skipped: another process holds the lease and fetches. Says nothing
    // about the directory, so the step this process had reached stays.
    return interval_ms;
  }
  retry_step_ms_ = retry_step_ms_ == 0
                       ? kFirstRetrySec * Timer::kSecondMs
                       : std::min(2 * retry_step_ms_, interval_ms);
  const int64_t spread_ms =
      std::max<int64_t>(config_.jitter_sec, 0) * Timer::kSecondMs;
  return std::min(retry_step_ms_ + spread_ms, interval_ms);
}

GoogleString KeyDirectoryWarmer::LeaseName() const {
  // The realm is a short fixed word; host and URL are hashed so the name
  // stays short whatever their length. "warm2": processes of a version that
  // writes no directory manifest hold the earlier name, so while both
  // versions run on one cache path (an upgrade), each elects its own
  // refresher and the new processes get a manifest at once.
  MD5Hasher hasher(22);  // all 128 bits, base64-encoded
  return StrCat("webbotauth-warm2/", config_.realm, "/",
                hasher.Hash(StrCat(config_.host, "\n", config_.url)));
}

int64_t KeyDirectoryWarmer::LeaseMs() const {
  const int64_t refresh_sec = std::max<int64_t>(config_.refresh_sec, 1);
  return (refresh_sec + kLeaseSlackSec) * Timer::kSecondMs +
         config_.fetch_timeout_ms;
}

bool KeyDirectoryWarmer::TakeLease() {
  RefCountedPtr<LeaseAttempt> attempt(new LeaseAttempt(thread_system_));
  // A zero wait: one try, taking over a lease older than LeaseMs().
  lease_->LockTimedWaitStealOld(0, LeaseMs(), new LeaseCallback(attempt));
  if (attempt->WaitForGrant(timer_, config_.lock_decision_wait_ms)) {
    return true;
  }
  if (!attempt->answered()) {
    // Remember it: a lock with an attempt in flight must not be asked again
    // until it answers. If it is granted later, the next cycle fetches.
    unanswered_attempt_ = attempt;
  }
  return false;
}

int KeyDirectoryWarmer::MaybeRefresh() {
  if (lock_manager_ == nullptr) {
    return RefreshOnce();
  }
  if (lease_ == nullptr) {
    lease_.reset(lock_manager_->CreateNamedLock(LeaseName()));
  }
  bool granted_late = false;
  if (unanswered_attempt_.get() != nullptr) {
    if (!unanswered_attempt_->answered()) {
      return kRefreshSkipped;
    }
    unanswered_attempt_.clear();
    granted_late = lease_->Held();  // a late grant is a fresh lease
  }
  if (!granted_late) {
    // Renew: the lock API has no way to refresh a held lock's age, so
    // release and take it again at once. Another process may take it in
    // between; that costs at most one extra fetch.
    if (lease_->Held()) {
      lease_->Unlock();
    }
    if (!TakeLease()) {
      return kRefreshSkipped;
    }
  }
  const int written = RefreshOnce();
  if (written <= 0) {
    // Nothing fetched: let another process try at its own next cycle
    // instead of leaving every process without keys for a whole interval.
    lease_->Unlock();
  }
  return written;
}

int64_t KeyDirectoryWarmer::ParseRefreshSec(StringPiece spec, bool* above_max) {
  int64_t sec = 0;
  if (spec.empty() || !StringToInt64(spec, &sec) || sec <= 0) {
    sec = 3600;
  }
  const bool high = sec > kMaxRefreshSec;
  if (above_max != nullptr) {
    *above_max = high;
  }
  return std::min(std::max<int64_t>(sec, 60), kMaxRefreshSec);
}

void KeyDirectoryWarmer::Run() {
  // Warm shortly after startup, then once per (jittered) refresh interval, or
  // sooner after a refresh that fetched nothing (NextWaitMs). Every wait is
  // interruptible by Stop().
  if (WaitMsOrQuit(InitialDelayMs())) {
    return;
  }
  while (true) {
    const int result = MaybeRefresh();
    if (WaitMsOrQuit(NextWaitMs(result))) {
      return;
    }
  }
}

bool KeyDirectoryWarmer::WaitMsOrQuit(int64_t wait_ms) {
  ScopedMutex lock(mutex_.get());
  if (quit_) {
    return true;
  }
  const int64_t deadline_ms = timer_->NowMonotonicMs() + wait_ms;
  while (!quit_) {
    const int64_t remaining_ms = deadline_ms - timer_->NowMonotonicMs();
    if (remaining_ms <= 0) {
      break;
    }
    condvar_->TimedWait(remaining_ms);
  }
  return quit_;
}

int KeyDirectoryWarmer::RefreshOnce() {
  GoogleString body;
  if (!FetchJwksBody(&body)) {
    handler_->Message(
        kWarning,
        "webbotauth A2: key-directory warm-fetch failed for host=%s url=%s "
        "(cached keys retained until their TTL lapses)",
        config_.host.c_str(), config_.url.c_str());
    return 0;  // D4 strict-expiry: write nothing; existing entries lapse on TTL.
  }
  const int64_t now_sec = timer_->NowMs() / Timer::kSecondMs;
  std::set<GoogleString> current_kids;
  const int written =
      WarmKeyDirectoryCache(cache_, config_.realm, config_.host, body, now_sec,
                            config_.positive_ttl_sec, &current_kids);

  // Prune kids that vanished since the last successful refresh so a key removed
  // upstream stops verifying promptly instead of lingering until its TTL lapses.
  // Only when this refresh produced a non-empty directory: a transient empty or
  // garbage 200 then cannot wipe all keys (those still lapse on their own TTL,
  // preserving D4). Runs only on a successful fetch, so a failed refresh touches
  // nothing. (A directory whose key set is explicitly empty does replace the
  // manifest with an empty one, which the key index follows; see
  // WarmKeyDirectoryCache.)
  if (written > 0) {
    for (const auto& last_kid : last_kids_) {
      if (current_kids.find(last_kid) == current_kids.end()) {
        cache_->Delete(CachedKeyDirectoryProvider::CacheKey(
            config_.realm, config_.host, last_kid));
      }
    }
    last_kids_.swap(current_kids);
  }

  handler_->Message(kInfo,
                    "webbotauth A2: warmed %d key(s) for realm=%s host=%s",
                    written, config_.realm.c_str(), config_.host.c_str());
  return written;
}

bool KeyDirectoryWarmer::FetchJwksBody(GoogleString* body) {
  KeyDirectoryFetchContext context;
  context.transport = transport_;
  context.resolver = resolver_;
  context.thread_system = thread_system_;
  context.timer = timer_;
  context.handler = handler_;
  return FetchKeyDirectory(config_.url, config_.allowlist,
                           config_.fetch_timeout_ms, config_.max_response_bytes,
                           context, body);
}

}  // namespace webbotauth
}  // namespace net_instaweb

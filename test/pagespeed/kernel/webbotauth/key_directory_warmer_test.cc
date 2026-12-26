// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Unit tests for KeyDirectoryWarmer::RefreshOnce -- the synchronous fetch+
// populate cycle of the background warmer. Two fakes drive the real
// SyncFetcherAdapterCallback: an inline fake (completes the fetch synchronously
// inside Fetch(), exercising the already-done fast path plus status/success/
// size-cap handling and the D4 no-clobber-on-failure invariant), and a deferred
// fake (completes from a SEPARATE thread after a brief delay, so the warmer
// actually blocks in TimedWait and is woken cross-thread -- the production path).
// In those tests the warmer thread is not started; RefreshOnce is exercised
// directly. The lease tests drive MaybeRefresh, the run loop's cycle, against
// the shared-memory lock manager (one manager per cache path) on a mock clock.
// One test starts the thread and lets the run loop wait on a mock clock.

#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <vector>

#include "gtest/gtest.h"
#include "net/instaweb/http/public/async_fetch.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/condvar.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/posix_timer.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread.h"
#include "pagespeed/kernel/base/thread_annotations.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/response_headers.h"
#include "pagespeed/kernel/sharedmem/inprocess_shared_mem.h"
#include "pagespeed/kernel/sharedmem/shared_mem_lock_manager.h"
#include "pagespeed/kernel/thread/std_thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/threadsafe_lock_manager.h"
#include "pagespeed/kernel/webbotauth/base64.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/kernel/thread/mock_scheduler.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

const char kX[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
const char kX2[] = "BAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

GoogleString TwoKeyDoc() {
  return StrCat("{\"keys\":[",
                "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"",
                kX, "\"},",
                "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k2\",\"x\":\"",
                kX2, "\"}]}");
}

// Answers every lookup with one public address.
class PublicResolver : public KeyDirectoryResolver {
 public:
  bool Resolve(const GoogleString& host,
               std::vector<GoogleString>* addresses) override {
    addresses->push_back("93.184.215.14");
    return true;
  }
};

// Completes the AsyncFetch inline (synchronously, inside Fetch). Parameterizable
// status/success so the post-fetch failure branches of FetchKeyDirectory are
// reachable. Records call count.
class FakeFetcher : public KeyDirectoryTransport {
 public:
  explicit FakeFetcher(GoogleString body) : body_(std::move(body)) {}
  void set_status(int status) { status_ = status; }
  void set_success(bool success) { success_ = success; }
  void set_body(GoogleString body) { body_ = std::move(body); }
  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override {
    ++calls_;
    fetch->response_headers()->SetStatusAndReason(
        static_cast<HttpStatus::Code>(status_));
    fetch->Write(body_, handler);
    fetch->Done(success_);
  }
  int calls() const { return calls_; }

 private:
  GoogleString body_;
  int status_ = HttpStatus::kOK;
  bool success_ = true;
  int calls_ = 0;
};

// Completes the AsyncFetch from a SEPARATE thread after a brief delay, so the
// warmer genuinely blocks in SyncFetcherAdapterCallback::TimedWait and is woken
// by the cross-thread Done(). The generous fetch_timeout_ms in the test keeps
// the result deterministic regardless of scheduling.
class DeferredFetcher : public KeyDirectoryTransport {
 public:
  DeferredFetcher(ThreadSystem* thread_system, GoogleString body)
      : thread_system_(thread_system), body_(std::move(body)) {}
  ~DeferredFetcher() override {
    for (auto& completer : completers_) {
      completer->Join();
      delete completer;
    }
  }
  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override {
    ++calls_;
    Completer* c = new Completer(thread_system_, fetch, handler, body_);
    completers_.push_back(c);
    c->Start();
  }
  int calls() const { return calls_; }

 private:
  class Completer : public ThreadSystem::Thread {
   public:
    Completer(ThreadSystem* thread_system, AsyncFetch* fetch,
              MessageHandler* handler, GoogleString body)
        : Thread(thread_system, "deferred_completer", ThreadSystem::kJoinable),
          thread_system_(thread_system),
          fetch_(fetch),
          handler_(handler),
          body_(std::move(body)) {}
    void Run() override {
      // Brief portable delay (an unsignaled timed wait) so the warmer reaches
      // TimedWait before we complete.
      std::unique_ptr<ThreadSystem::CondvarCapableMutex> m(
          thread_system_->NewMutex());
      std::unique_ptr<ThreadSystem::Condvar> c(m->NewCondvar());
      {
        ScopedMutex lock(m.get());
        c->TimedWait(25);
      }
      fetch_->response_headers()->SetStatusAndReason(HttpStatus::kOK);
      fetch_->Write(body_, handler_);
      fetch_->Done(true);
    }

   private:
    ThreadSystem* thread_system_;
    AsyncFetch* fetch_;
    MessageHandler* handler_;
    GoogleString body_;
  };

  ThreadSystem* thread_system_;
  GoogleString body_;
  int calls_ = 0;
  std::vector<Completer*> completers_;
};

// Accepts the fetch and never completes it until destruction, so the warmer's
// bounded wait has to expire on its own.
class HungFetcher : public KeyDirectoryTransport {
 public:
  ~HungFetcher() override {
    for (AsyncFetch* fetch : pending_) {
      fetch->Done(false);
    }
  }
  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override {
    pending_.push_back(fetch);
  }

 private:
  std::vector<AsyncFetch*> pending_;
};

// A Timer whose wall clock runs backward (each NowUs() reading is one second
// earlier than the last, as when the host clock keeps being stepped back), with
// the real monotonic clock.
class BackwardWallClockTimer : public Timer {
 public:
  int64 NowUs() const override {
    return real_.NowUs() - 1000 * 1000 * (++wall_reads_);
  }
  int64 NowMonotonicUs() const override { return real_.NowMonotonicUs(); }
  void SleepUs(int64 us) override { real_.SleepUs(us); }

 private:
  PosixTimer real_;
  mutable std::atomic<int64> wall_reads_{0};
};

class KeyDirectoryWarmerTest : public ::testing::Test {
 protected:
  KeyDirectoryWarmerTest()
      : thread_system_(Platform::CreateThreadSystem()), cache_(1 << 16) {}

  KeyDirectoryWarmer::Config BaseConfig() {
    KeyDirectoryWarmer::Config cfg;
    cfg.realm = "wba";
    cfg.host = "keys.example.com";
    cfg.url = "https://keys.example.com/.well-known/jwks.json";
    cfg.allowlist.insert("https://keys.example.com");
    cfg.fetch_timeout_ms = 5000;  // generous: deferred Done (25ms) always wins
    cfg.positive_ttl_sec = 3600;
    return cfg;
  }

  KeyLookupResult ReadCacheOnly(const char* kid) {
    CachedKeyDirectoryProvider cache_only(nullptr, &cache_, "wba",
                                          /*read_through=*/false);
    const int64_t now = timer_.NowMs() / Timer::kSecondMs;
    return cache_only.GetKey("keys.example.com", kid, now);
  }

  std::unique_ptr<ThreadSystem> thread_system_;
  PosixTimer timer_;
  NullMessageHandler handler_;
  PublicResolver resolver_;
  LRUCache cache_;
};

TEST_F(KeyDirectoryWarmerTest, FetchPopulatesCacheAndRequestPathResolves) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(2, warmer.RefreshOnce());
  EXPECT_EQ(1, fetcher.calls());
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k2").status);
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("nope").status);
}

// The cross-thread blocking wait: the fetch completes from another thread while
// the warmer is parked in TimedWait. Result must still be the warmed keys.
TEST_F(KeyDirectoryWarmerTest, DeferredCrossThreadCompletionResolves) {
  DeferredFetcher fetcher(thread_system_.get(), TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(2, warmer.RefreshOnce());
  EXPECT_EQ(1, fetcher.calls());
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
}

// D4 no-clobber: a FAILED refresh must write nothing and leave the previously
// warmed keys intact (they lapse only on their own TTL).
TEST_F(KeyDirectoryWarmerTest, FailedRefreshDoesNotClobberWarmedKeys) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  ASSERT_EQ(2, warmer.RefreshOnce());  // warm
  ASSERT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);

  fetcher.set_success(false);  // next refresh fails after the fetch
  EXPECT_EQ(0, warmer.RefreshOnce());
  // Keys from the prior successful warm survive (no clobber, no empty write).
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k2").status);
}

TEST_F(KeyDirectoryWarmerTest, Non200ResponseWritesNothing) {
  FakeFetcher fetcher(TwoKeyDoc());
  fetcher.set_status(HttpStatus::kNotFound);  // 404
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(1, fetcher.calls());  // it did fetch, but the result was rejected
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("k1").status);
}

TEST_F(KeyDirectoryWarmerTest, UnsuccessfulFetchWritesNothing) {
  FakeFetcher fetcher(TwoKeyDoc());
  fetcher.set_success(false);
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("k1").status);
}

TEST_F(KeyDirectoryWarmerTest, OversizedBodyIsRejected) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.max_response_bytes = 16;  // smaller than the JWKS body
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("k1").status);
}

// A successful refresh whose directory has dropped a kid evicts that kid
// promptly (revocation), while keys still present remain.
TEST_F(KeyDirectoryWarmerTest, RefreshPrunesVanishedKid) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  ASSERT_EQ(2, warmer.RefreshOnce());
  ASSERT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
  ASSERT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k2").status);

  // Directory now lists only k1; the next successful refresh evicts k2.
  fetcher.set_body(StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"",
      kX, "\"}]}"));
  EXPECT_EQ(1, warmer.RefreshOnce());
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("k2").status);
}

// The bounded blocking-fetch wait is measured on the monotonic clock: with a
// wall clock that keeps stepping backward it must still give up after
// fetch_timeout_ms instead of waiting for a fetch that never completes.
TEST_F(KeyDirectoryWarmerTest, FetchTimeoutIgnoresBackwardWallClock) {
  HungFetcher fetcher;
  BackwardWallClockTimer stepping_timer;
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.fetch_timeout_ms = 100;
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &stepping_timer, &handler_);
  const int64 start_ms = timer_.NowMonotonicMs();
  EXPECT_EQ(0, warmer.RefreshOnce());
  const int64 elapsed_ms = timer_.NowMonotonicMs() - start_ms;
  EXPECT_LE(100, elapsed_ms);
  EXPECT_GT(5000, elapsed_ms);
  EXPECT_EQ(KeyLookupResult::kNotFound, ReadCacheOnly("k1").status);
}

TEST_F(KeyDirectoryWarmerTest, EmptyAllowlistDoesNotFetch) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.allowlist.clear();  // disabled => fail closed, no network
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(0, fetcher.calls());
}

TEST_F(KeyDirectoryWarmerTest, OffAllowlistUrlDoesNotFetch) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.url = "https://evil.example.com/jwks";  // not in the allowlist
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(0, fetcher.calls());
}

// A directory whose name resolves to a non-public address is not fetched.
TEST_F(KeyDirectoryWarmerTest, NonPublicAnswerDoesNotFetch) {
  class LoopbackResolver : public KeyDirectoryResolver {
   public:
    bool Resolve(const GoogleString& host,
                 std::vector<GoogleString>* addresses) override {
      addresses->push_back("127.0.0.1");
      return true;
    }
  } loopback;
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &loopback, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(0, warmer.RefreshOnce());
  EXPECT_EQ(0, fetcher.calls());
}

TEST_F(KeyDirectoryWarmerTest, WithoutLockManagerEveryCycleFetches) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer warmer(BaseConfig(), &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(2, warmer.MaybeRefresh());
  EXPECT_EQ(2, warmer.MaybeRefresh());
  EXPECT_EQ(2, fetcher.calls());
}

// After a refresh that fetched nothing the run loop does not wait a whole
// refresh interval: it tries again after 30 seconds (plus the per-process
// spread), then waits twice as long each time, never longer than the
// interval. A refresh that wrote keys brings the full interval back and
// starts the steps over; a cycle another process covered waits the full
// interval and leaves the steps where they were.
TEST_F(KeyDirectoryWarmerTest, FailedRefreshRetriesSoonerThanTheInterval) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.refresh_sec = 3600;
  cfg.jitter_sec = 7;
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  const int64_t kIntervalMs = (3600 + 7) * Timer::kSecondMs;
  const int64_t kSpreadMs = 7 * Timer::kSecondMs;

  // With the real cycle: a fetch that fails, then one that works.
  fetcher.set_success(false);
  EXPECT_EQ(30 * Timer::kSecondMs + kSpreadMs,
            warmer.NextWaitMs(warmer.MaybeRefresh()));
  fetcher.set_success(true);
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(warmer.MaybeRefresh()));

  // The whole sequence of an outage, up to the interval.
  for (int64_t sec : {30, 60, 120, 240, 480, 960, 1920}) {
    EXPECT_EQ(sec * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0))
        << "step " << sec;
  }
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(0));
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(0));

  // Keys written: the next failure starts at the first step again.
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(2));
  EXPECT_EQ(30 * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0));
  EXPECT_EQ(60 * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0));

  // Another process holds the lease: the full interval. That says nothing
  // about the directory, so the next failure goes on where the steps were
  // and does not start at 30 seconds again.
  EXPECT_EQ(kIntervalMs,
            warmer.NextWaitMs(KeyDirectoryWarmer::kRefreshSkipped));
  EXPECT_EQ(120 * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0));
  EXPECT_EQ(kIntervalMs,
            warmer.NextWaitMs(KeyDirectoryWarmer::kRefreshSkipped));
  EXPECT_EQ(kIntervalMs,
            warmer.NextWaitMs(KeyDirectoryWarmer::kRefreshSkipped));
  EXPECT_EQ(240 * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0));

  // Only keys written start the steps over.
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(2));
  EXPECT_EQ(kIntervalMs,
            warmer.NextWaitMs(KeyDirectoryWarmer::kRefreshSkipped));
  EXPECT_EQ(30 * Timer::kSecondMs + kSpreadMs, warmer.NextWaitMs(0));
}

// A retry never waits longer than the refresh interval, however short that
// is.
TEST_F(KeyDirectoryWarmerTest, FailedRefreshRetryStaysWithinAShortInterval) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.refresh_sec = 60;
  cfg.jitter_sec = 29;
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_,
                            thread_system_.get(), &timer_, &handler_);
  const int64_t kIntervalMs = (60 + 29) * Timer::kSecondMs;
  EXPECT_EQ(59 * Timer::kSecondMs, warmer.NextWaitMs(0));
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(0));
  EXPECT_EQ(kIntervalMs, warmer.NextWaitMs(0));

  cfg.refresh_sec = 20;
  cfg.jitter_sec = 0;
  KeyDirectoryWarmer brief(cfg, &fetcher, &resolver_, &cache_,
                           thread_system_.get(), &timer_, &handler_);
  EXPECT_EQ(20 * Timer::kSecondMs, brief.NextWaitMs(0));
  EXPECT_EQ(20 * Timer::kSecondMs, brief.NextWaitMs(0));
}

// A thread system whose timed waits take no real time: a TimedWait on one of
// its condition variables moves the mock clock on by the time asked for and
// returns, as a wait that ran out does. After Freeze() a TimedWait waits for
// real, until it is signalled. So a loop that waits on a condition variable
// between its steps runs through hours of mock time at once, and stands
// still where the test wants to look at it.
class JumpingThreadSystem : public StdThreadSystem {
 public:
  explicit JumpingThreadSystem(MockTimer* clock) : clock_(clock) {}

  CondvarCapableMutex* NewMutex() override {
    return new Mutex(this, StdThreadSystem::NewMutex());
  }
  void Freeze() { frozen_.store(true); }

 private:
  class Mutex : public CondvarCapableMutex {
   public:
    Mutex(JumpingThreadSystem* system, CondvarCapableMutex* real)
        : system_(system), real_(real) {}
    bool TryLock() override { return real_->TryLock(); }
    void Lock() override NO_THREAD_SAFETY_ANALYSIS { real_->Lock(); }
    void Unlock() override NO_THREAD_SAFETY_ANALYSIS { real_->Unlock(); }
    Condvar* NewCondvar() override;

   private:
    JumpingThreadSystem* system_;
    std::unique_ptr<CondvarCapableMutex> real_;
  };

  class JumpingCondvar : public Condvar {
   public:
    JumpingCondvar(JumpingThreadSystem* system, Mutex* mutex, Condvar* real)
        : system_(system), mutex_(mutex), real_(real) {}
    CondvarCapableMutex* mutex() const override { return mutex_; }
    void Signal() override { real_->Signal(); }
    void Broadcast() override { real_->Broadcast(); }
    void Wait() override { real_->Wait(); }
    void TimedWait(int64 timeout_ms) override {
      if (system_->frozen_.load()) {
        real_->TimedWait(timeout_ms);
      } else {
        system_->clock_->AdvanceMs(timeout_ms);
      }
    }

   private:
    JumpingThreadSystem* system_;
    Mutex* mutex_;
    std::unique_ptr<Condvar> real_;
  };

  MockTimer* clock_;
  std::atomic<bool> frozen_{false};
};

ThreadSystem::Condvar* JumpingThreadSystem::Mutex::NewCondvar() {
  return new JumpingCondvar(system_, this, real_->NewCondvar());
}

// Completes each fetch inline and notes the mock time it was asked at. The
// first fetch fails as a transfer, the later ones serve the document. At
// the last fetch the test wants to see, it freezes the thread system, so the
// run loop stands still in the wait that follows.
class TimedFetcher : public KeyDirectoryTransport {
 public:
  TimedFetcher(MockTimer* clock, JumpingThreadSystem* thread_system,
               GoogleString body, int fetches)
      : clock_(clock),
        thread_system_(thread_system),
        body_(std::move(body)),
        fetches_(fetches) {}

  void FetchPinned(const GoogleString& url, const GoogleString& address,
                   int64_t connect_timeout_ms, int64_t timeout_ms,
                   size_t max_response_bytes, MessageHandler* handler,
                   AsyncFetch* fetch) override {
    bool first;
    {
      std::lock_guard<std::mutex> lock(mutex_);
      first = times_ms_.empty();
      times_ms_.push_back(clock_->NowMonotonicMs());
      if (static_cast<int>(times_ms_.size()) >= fetches_) {
        thread_system_->Freeze();
      }
    }
    changed_.notify_all();
    fetch->response_headers()->SetStatusAndReason(HttpStatus::kOK);
    fetch->Write(body_, handler);
    fetch->Done(!first);
  }

  // Waits, in real time, until all the fetches were asked for. Returns the
  // mock time of each fetch so far.
  std::vector<int64_t> WaitForFetches() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait_for(lock, std::chrono::seconds(60), [this] {
      return static_cast<int>(times_ms_.size()) >= fetches_;
    });
    return times_ms_;
  }

 private:
  MockTimer* clock_;
  JumpingThreadSystem* thread_system_;
  GoogleString body_;
  const int fetches_;
  std::mutex mutex_;
  std::condition_variable changed_;
  std::vector<int64_t> times_ms_;
};

// The run loop itself, on its own thread: after the fetch that fails the
// next one comes 30 seconds (plus the per-process spread) later, not a whole
// refresh interval later; after the fetch that works the next one comes a
// whole interval later.
TEST_F(KeyDirectoryWarmerTest, RunLoopRetriesAFailedFetchSooner) {
  MockTimer clock(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms);
  JumpingThreadSystem jumping(&clock);
  TimedFetcher fetcher(&clock, &jumping, TwoKeyDoc(), 3);
  KeyDirectoryWarmer::Config cfg = BaseConfig();
  cfg.refresh_sec = 3600;
  cfg.jitter_sec = 7;
  const int64_t start_ms = clock.NowMonotonicMs();
  KeyDirectoryWarmer warmer(cfg, &fetcher, &resolver_, &cache_, &jumping,
                            &clock, &handler_);
  ASSERT_TRUE(warmer.Start());
  const std::vector<int64_t> times_ms = fetcher.WaitForFetches();
  warmer.Stop();

  ASSERT_EQ(3u, times_ms.size());
  // The first fetch, after the start delay: it fails.
  EXPECT_EQ((1 + 7) * Timer::kSecondMs, times_ms[0] - start_ms);
  // The retry.
  EXPECT_EQ((30 + 7) * Timer::kSecondMs, times_ms[1] - times_ms[0]);
  // It wrote keys, so the next fetch is the regular refresh.
  EXPECT_EQ((3600 + 7) * Timer::kSecondMs, times_ms[2] - times_ms[1]);
}

// Warmers of several serving processes on one cache path, modelled as
// warmers sharing one shared-memory lock manager. Lock ages run on a mock
// clock.
class KeyDirectoryWarmerLeaseTest : public KeyDirectoryWarmerTest {
 protected:
  static constexpr int64_t kRefreshSec = 3600;

  KeyDirectoryWarmerLeaseTest()
      : shm_(thread_system_.get()),
        mock_timer_(thread_system_->NewMutex(), MockTimer::kApr_5_2010_ms),
        scheduler_(thread_system_.get(), &mock_timer_) {}

  void TearDown() override {
    for (const GoogleString& path : paths_) {
      SharedMemLockManager::GlobalCleanup(&shm_, path, &handler_);
    }
  }

  // The lock manager of one cache path.
  std::unique_ptr<SharedMemLockManager> NewLockManager(const char* path) {
    std::unique_ptr<SharedMemLockManager> manager(new SharedMemLockManager(
        &shm_, path, &scheduler_, &hasher_, &handler_));
    EXPECT_TRUE(manager->Initialize());
    paths_.push_back(path);
    return manager;
  }

  KeyDirectoryWarmer::Config LeaseConfig() {
    KeyDirectoryWarmer::Config cfg = BaseConfig();
    cfg.refresh_sec = kRefreshSec;
    return cfg;
  }

  std::unique_ptr<KeyDirectoryWarmer> NewWarmer(
      const KeyDirectoryWarmer::Config& cfg, KeyDirectoryTransport* fetcher,
      NamedLockManager* lock_manager) {
    std::unique_ptr<KeyDirectoryWarmer> warmer(
        new KeyDirectoryWarmer(cfg, fetcher, &resolver_, &cache_,
                               thread_system_.get(), &timer_, &handler_));
    warmer->set_lock_manager(lock_manager);
    return warmer;
  }

  InProcessSharedMem shm_;
  MockTimer mock_timer_;
  MockScheduler scheduler_;
  MD5Hasher hasher_;
  std::vector<GoogleString> paths_;
};

TEST_F(KeyDirectoryWarmerLeaseTest, TwoWarmersOnOneCachePathFetchOnce) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks.get());

  EXPECT_EQ(2, warmer_a->MaybeRefresh());
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
  EXPECT_EQ(1, fetcher_a.calls());
  EXPECT_EQ(0, fetcher_b.calls());
  // The process that skipped reads the keys the holder wrote.
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);
}

// The holder renews its lease every cycle (release and retake). Over
// several intervals, with the other process trying right after each renewal
// and again late in each interval, the directory is fetched once per
// interval, by the holder only.
TEST_F(KeyDirectoryWarmerLeaseTest, RenewalCausesNoDoubleFetchPerInterval) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks.get());

  const int kIntervals = 4;
  for (int i = 0; i < kIntervals; ++i) {
    EXPECT_EQ(2, warmer_a->MaybeRefresh()) << "interval " << i;
    EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
    mock_timer_.AdvanceMs((kRefreshSec - 1) * Timer::kSecondMs);
    EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
    mock_timer_.AdvanceMs(Timer::kSecondMs);
  }
  EXPECT_EQ(kIntervals, fetcher_a.calls());
  EXPECT_EQ(0, fetcher_b.calls());
}

// A holder that stops renewing (a process that died) keeps the lease only
// until it is LeaseMs() old; then another process takes it over.
TEST_F(KeyDirectoryWarmerLeaseTest, StaleLeaseIsTakenOver) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks.get());

  ASSERT_EQ(2, warmer_a->MaybeRefresh());
  // The lease outlasts one refresh interval plus the per-process jitter.
  EXPECT_LT((kRefreshSec + 30) * Timer::kSecondMs, warmer_b->LeaseMs());

  mock_timer_.AdvanceMs(warmer_b->LeaseMs() - 1);
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
  mock_timer_.AdvanceMs(1);
  EXPECT_EQ(2, warmer_b->MaybeRefresh());
  EXPECT_EQ(1, fetcher_b.calls());

  // The old holder comes back: it lost the lease and does not fetch.
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_a->MaybeRefresh());
  EXPECT_EQ(1, fetcher_a.calls());
}

// A holder whose refresh fetched nothing releases the lease, so the next
// process to reach its own cycle tries; the failed holder does not retry
// before its next cycle, and then finds the lease taken.
TEST_F(KeyDirectoryWarmerLeaseTest, FailedRefreshReleasesLease) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  fetcher_a.set_success(false);
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks.get());

  EXPECT_EQ(0, warmer_a->MaybeRefresh());
  EXPECT_EQ(1, fetcher_a.calls());
  mock_timer_.AdvanceMs(10 * Timer::kSecondMs);  // B's own jittered cycle
  EXPECT_EQ(2, warmer_b->MaybeRefresh());
  EXPECT_EQ(1, fetcher_b.calls());
  EXPECT_EQ(KeyLookupResult::kFound, ReadCacheOnly("k1").status);

  mock_timer_.AdvanceMs(kRefreshSec * Timer::kSecondMs);  // A's next cycle
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_a->MaybeRefresh());
  EXPECT_EQ(1, fetcher_a.calls());
}

// A warmer that stops (a process that exits cleanly) releases the lease, so
// another process can take it at once.
TEST_F(KeyDirectoryWarmerLeaseTest, StoppedWarmerReleasesLease) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks.get());
  {
    auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
    ASSERT_EQ(2, warmer_a->MaybeRefresh());
    ASSERT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
  }
  EXPECT_EQ(2, warmer_b->MaybeRefresh());
}

TEST_F(KeyDirectoryWarmerLeaseTest, DifferentCachePathsDoNotBlockEachOther) {
  std::unique_ptr<SharedMemLockManager> locks_a = NewLockManager("/cache/a");
  std::unique_ptr<SharedMemLockManager> locks_b = NewLockManager("/cache/b");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks_a.get());
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, locks_b.get());

  EXPECT_EQ(2, warmer_a->MaybeRefresh());
  EXPECT_EQ(2, warmer_b->MaybeRefresh());
}

TEST_F(KeyDirectoryWarmerLeaseTest, DifferentDirectoriesDoNotBlockEachOther) {
  std::unique_ptr<SharedMemLockManager> locks = NewLockManager("/cache/a");
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  KeyDirectoryWarmer::Config other = LeaseConfig();
  other.url = "https://keys.example.com/other/jwks.json";
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, locks.get());
  auto warmer_b = NewWarmer(other, &fetcher_b, locks.get());

  EXPECT_EQ(2, warmer_a->MaybeRefresh());
  EXPECT_EQ(2, warmer_b->MaybeRefresh());
}

TEST_F(KeyDirectoryWarmerLeaseTest, LeaseNameIsBounded) {
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config long_url = LeaseConfig();
  long_url.url = StrCat("https://keys.example.com/", GoogleString(4096, 'p'));
  auto warmer_long = NewWarmer(long_url, &fetcher, nullptr);
  auto warmer = NewWarmer(LeaseConfig(), &fetcher, nullptr);

  EXPECT_GT(64u, warmer_long->LeaseName().size());
  EXPECT_EQ(warmer->LeaseName().size(), warmer_long->LeaseName().size());
  EXPECT_NE(warmer->LeaseName(), warmer_long->LeaseName());
  EXPECT_EQ(warmer->LeaseName(),
            NewWarmer(LeaseConfig(), &fetcher, nullptr)->LeaseName());
}

// The in-process lock manager (used when shared-memory locking is off)
// answers a non-waiting attempt at once too, so warmers of one process share
// the lease the same way.
TEST_F(KeyDirectoryWarmerLeaseTest, InProcessLockManagerSharesLease) {
  ThreadSafeLockManager locks(&scheduler_);
  FakeFetcher fetcher_a(TwoKeyDoc());
  FakeFetcher fetcher_b(TwoKeyDoc());
  auto warmer_a = NewWarmer(LeaseConfig(), &fetcher_a, &locks);
  auto warmer_b = NewWarmer(LeaseConfig(), &fetcher_b, &locks);

  EXPECT_EQ(2, warmer_a->MaybeRefresh());
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer_b->MaybeRefresh());
  EXPECT_EQ(0, fetcher_b.calls());
}

// A lock manager whose locks answer only when the test says so: the
// NamedLock contract lets an answer arrive later, from another thread.
class DeferredLockManager : public NamedLockManager {
 public:
  class Lock : public NamedLock {
   public:
    explicit Lock(DeferredLockManager* manager) : manager_(manager) {}
    void LockTimedWait(int64 wait_ms, Function* callback) override {
      LockTimedWaitStealOld(wait_ms, 0, callback);
    }
    void LockTimedWaitStealOld(int64 wait_ms, int64 steal_ms,
                               Function* callback) override {
      ++manager_->attempts_;
      manager_->pending_ = callback;
      manager_->pending_lock_ = this;
    }
    void Unlock() override { held_ = false; }
    bool Held() override { return held_; }
    GoogleString name() const override { return "deferred"; }

   private:
    friend class DeferredLockManager;
    DeferredLockManager* manager_;
    bool held_ = false;
  };

  NamedLock* CreateNamedLock(const StringPiece& name) override {
    return new Lock(this);
  }

  // Answers the attempt in flight.
  void Answer(bool grant) {
    Function* callback = pending_;
    pending_ = nullptr;
    if (grant) {
      pending_lock_->held_ = true;
      callback->CallRun();
    } else {
      callback->CallCancel();
    }
  }

  int attempts() const { return attempts_; }

 private:
  Function* pending_ = nullptr;
  Lock* pending_lock_ = nullptr;
  int attempts_ = 0;
};

// An attempt with no answer within lock_decision_wait_ms counts as not taken,
// and the lock is not asked again until it answers. A late grant makes the
// warmer the holder: its next cycle fetches without asking again.
TEST_F(KeyDirectoryWarmerLeaseTest, LateAnswerCountsAsNotTaken) {
  DeferredLockManager locks;
  FakeFetcher fetcher(TwoKeyDoc());
  KeyDirectoryWarmer::Config cfg = LeaseConfig();
  cfg.lock_decision_wait_ms = 20;
  auto warmer = NewWarmer(cfg, &fetcher, &locks);

  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer->MaybeRefresh());
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer->MaybeRefresh());
  EXPECT_EQ(1, locks.attempts());  // no second attempt while one is open
  EXPECT_EQ(0, fetcher.calls());

  locks.Answer(true);  // granted late
  EXPECT_EQ(2, warmer->MaybeRefresh());
  EXPECT_EQ(1, locks.attempts());  // the late grant needs no new attempt
  EXPECT_EQ(1, fetcher.calls());

  // The next cycle renews: release, ask again, and skip while it is open.
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer->MaybeRefresh());
  EXPECT_EQ(2, locks.attempts());
  locks.Answer(false);
  EXPECT_EQ(KeyDirectoryWarmer::kRefreshSkipped, warmer->MaybeRefresh());
  EXPECT_EQ(3, locks.attempts());
  EXPECT_EQ(1, fetcher.calls());
  locks.Answer(false);  // leave no callback behind
}

TEST(KeyDirectoryWarmerRefreshSecTest, ParsesAndKeepsWithinBounds) {
  bool above_max = true;
  EXPECT_EQ(3600, KeyDirectoryWarmer::ParseRefreshSec("", &above_max));
  EXPECT_FALSE(above_max);
  EXPECT_EQ(3600, KeyDirectoryWarmer::ParseRefreshSec("soon", &above_max));
  EXPECT_EQ(3600, KeyDirectoryWarmer::ParseRefreshSec("-5", &above_max));
  EXPECT_EQ(60, KeyDirectoryWarmer::ParseRefreshSec("30", &above_max));
  EXPECT_FALSE(above_max);
  EXPECT_EQ(
      KeyDirectoryWarmer::kMaxRefreshSec,
      KeyDirectoryWarmer::ParseRefreshSec(
          Integer64ToString(KeyDirectoryWarmer::kMaxRefreshSec), &above_max));
  EXPECT_FALSE(above_max);
  EXPECT_EQ(KeyDirectoryWarmer::kMaxRefreshSec,
            KeyDirectoryWarmer::ParseRefreshSec("86400", &above_max));
  EXPECT_TRUE(above_max);
  EXPECT_EQ(KeyDirectoryWarmer::kMaxRefreshSec,
            KeyDirectoryWarmer::ParseRefreshSec("86400", nullptr));
}

// At the longest interval the key lifetime is not capped by the cache, and
// it outlasts the slowest takeover after a holder died: the lease age plus
// the next process's interval, jitter and fetch.
TEST(KeyDirectoryWarmerRefreshSecTest, KeysOutlastTakeoverAtLongestInterval) {
  const int64_t r = KeyDirectoryWarmer::kMaxRefreshSec;
  const int64_t ttl = KeyDirectoryWarmer::PositiveTtlSec(r);
  EXPECT_LE(ttl, kTtlMaxSec);
  const int64_t fetch_sec = 2;
  const int64_t takeover_sec =
      (r + KeyDirectoryWarmer::kLeaseSlackSec + fetch_sec) + (r + 30) +
      fetch_sec;
  EXPECT_LT(takeover_sec, ttl);
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

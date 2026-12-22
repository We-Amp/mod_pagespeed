// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The thread that keeps every file purge fence of a server process
// (DaemonFilePurgeFence) up to date with the purge time beside the
// optimizer's volume, on a port whose request threads must not wait for a
// file and that has no runner of its own for the work (Apache, IIS).
//
// One per process, however many servers the process has: a fence posts its
// refresh when a request finds it due, and the request goes on.  The thread
// starts at the first post, never at construction, so a server that forks
// its workers (Apache) starts it in the worker that serves the request.
//
// Work runs one at a time, in the order it was posted.  While work of a key
// is queued or running, another post of that key is dropped (the fence
// posts again when its next refresh is due), so a slow read never piles
// refreshes up, and one fence's read never queues behind more than one
// refresh of each other fence.

#ifndef PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_REFRESHER_H_
#define PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_REFRESHER_H_

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <utility>

#ifndef _WIN32
#include <pthread.h>

#include <csignal>
#endif

#include "pagespeed/kernel/base/basictypes.h"

namespace net_instaweb {

class DaemonFilePurgeRefresher {
 public:
  // This process's refresher.  Never destroyed: a refresh may still run when
  // the process exits.
  static DaemonFilePurgeRefresher* ForProcess();

  DaemonFilePurgeRefresher() = default;
  // ShutDown().
  ~DaemonFilePurgeRefresher();

  DaemonFilePurgeRefresher(const DaemonFilePurgeRefresher&) = delete;
  DaemonFilePurgeRefresher& operator=(const DaemonFilePurgeRefresher&) = delete;

  // Blocks every signal on the calling thread while it lives, then restores
  // the mask.  A prefork child's stop handler runs on the request thread and
  // cancels a fence's refresh.  Post, and a fence's post, run under this
  // block, so the handler never runs while that thread holds the
  // refresher's lock.  A fence's own lock, taken briefly when a request is
  // checked, is not held under it: a stop signal there, while the refresher
  // thread refreshes the same fence, makes CancelFor time out, and the fence
  // is then left to the process exit.  Nothing on Windows.
  class ScopedSignalBlock {
   public:
    ScopedSignalBlock() {
#ifndef _WIN32
      sigset_t all;
      sigfillset(&all);
      pthread_sigmask(SIG_SETMASK, &all, &previous_);
#endif
    }
    ~ScopedSignalBlock() {
#ifndef _WIN32
      pthread_sigmask(SIG_SETMASK, &previous_, nullptr);
#endif
    }
    ScopedSignalBlock(const ScopedSignalBlock&) = delete;
    ScopedSignalBlock& operator=(const ScopedSignalBlock&) = delete;

   private:
#ifndef _WIN32
    sigset_t previous_;
#endif
  };

  // Queues `work` under `key` and returns at once.  False, and `work`
  // dropped unrun, while work of `key` is queued or running, once shut down,
  // or when the thread could not be started (the next post tries again).
  bool Post(const void* key, std::function<void()> work);

  // Drops the queued work of `key`, and waits up to `timeout_ms` for its
  // running work to finish.  True when nothing of `key` is queued or
  // running any more: then what the work reaches may be destroyed.  False
  // when its work still runs, when the lock could not be taken within
  // `timeout_ms` (a server process stopping from a signal handler that
  // interrupted a request inside Post), or when called from the refresher
  // thread while that work runs.  Waits up to `timeout_ms` for the lock and
  // then up to `timeout_ms` for the running work, so up to twice
  // `timeout_ms` in all.
  bool CancelFor(const void* key, int64 timeout_ms);
  // As CancelFor, waiting as long as the running work takes.
  void Cancel(const void* key);

  // Drops every queued work, and waits up to `timeout_ms` in all, for the
  // lock and for the running work of any key.  True when nothing is queued or
  // running any more; false in the cases CancelFor names.  For a process
  // about to end: takes no fence's lock, and later posts still run.
  bool DrainFor(int64 timeout_ms);

  // Drops every queued work, refuses later posts, and waits for the running
  // work to finish and the thread to end (unless called from the thread).
  void ShutDown();

 private:
  struct Item {
    const void* key;
    std::function<void()> work;
  };

  void Run();
  bool CancelLocked(const void* key, std::unique_lock<std::timed_mutex>* lock,
                    int64 timeout_ms);

  // Timed, so a cancel never waits for it longer than its bound.
  std::timed_mutex mutex_;
  std::condition_variable_any wake_;
  std::condition_variable_any idle_;
  std::deque<Item> queue_;
  // The keys whose work is queued or running.
  std::set<const void*> pending_;
  // The key whose work runs now, or null.
  const void* running_ = nullptr;
  bool stopping_ = false;
  std::thread thread_;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_REFRESHER_H_

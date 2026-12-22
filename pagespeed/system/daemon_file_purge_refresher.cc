// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_refresher.h"

#include <chrono>
#include <system_error>

namespace net_instaweb {

DaemonFilePurgeRefresher* DaemonFilePurgeRefresher::ForProcess() {
  // Leaked on purpose: no thread is joined while the process exits.
  static DaemonFilePurgeRefresher* const refresher =
      new DaemonFilePurgeRefresher;  // NOLINT
  return refresher;
}

DaemonFilePurgeRefresher::~DaemonFilePurgeRefresher() { ShutDown(); }

bool DaemonFilePurgeRefresher::Post(const void* key,
                                    std::function<void()> work) {
  // No signal while the lock is held, and the thread starts with none.
  ScopedSignalBlock no_signals;
  std::unique_lock<std::timed_mutex> lock(mutex_);
  if (stopping_ || pending_.count(key) != 0) return false;
  if (!thread_.joinable()) {
    try {
      thread_ = std::thread([this] { Run(); });
    } catch (const std::system_error&) {
      return false;
    }
  }
  pending_.insert(key);
  queue_.push_back(Item{key, std::move(work)});
  wake_.notify_one();
  return true;
}

bool DaemonFilePurgeRefresher::CancelLocked(
    const void* key, std::unique_lock<std::timed_mutex>* lock,
    int64 timeout_ms) {
  for (auto it = queue_.begin(); it != queue_.end();) {
    it = it->key == key ? queue_.erase(it) : it + 1;
  }
  if (running_ == key && std::this_thread::get_id() == thread_.get_id()) {
    return false;
  }
  const auto done = [this, key] { return running_ != key; };
  if (timeout_ms < 0) {
    idle_.wait(*lock, done);
  } else if (!idle_.wait_for(*lock, std::chrono::milliseconds(timeout_ms),
                             done)) {
    return false;
  }
  pending_.erase(key);
  return true;
}

bool DaemonFilePurgeRefresher::CancelFor(const void* key, int64 timeout_ms) {
  std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
  if (!lock.try_lock_for(std::chrono::milliseconds(timeout_ms))) return false;
  return CancelLocked(key, &lock, timeout_ms);
}

void DaemonFilePurgeRefresher::Cancel(const void* key) {
  std::unique_lock<std::timed_mutex> lock(mutex_);
  CancelLocked(key, &lock, -1);
}

bool DaemonFilePurgeRefresher::DrainFor(int64 timeout_ms) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::deque<Item> dropped;
  std::unique_lock<std::timed_mutex> lock(mutex_, std::defer_lock);
  if (!lock.try_lock_until(deadline)) return false;
  for (const Item& item : queue_) pending_.erase(item.key);
  dropped.swap(queue_);
  if (running_ != nullptr && std::this_thread::get_id() == thread_.get_id()) {
    return false;
  }
  return idle_.wait_until(lock, deadline,
                          [this] { return running_ == nullptr; });
}

void DaemonFilePurgeRefresher::ShutDown() {
  std::thread thread;
  {
    std::unique_lock<std::timed_mutex> lock(mutex_);
    stopping_ = true;
    queue_.clear();
    wake_.notify_all();
    if (thread_.joinable() && std::this_thread::get_id() == thread_.get_id()) {
      thread_.detach();
      return;
    }
    thread = std::move(thread_);
  }
  if (thread.joinable()) thread.join();
}

void DaemonFilePurgeRefresher::Run() {
#ifndef _WIN32
  // No signal is delivered here: the server uses them (Apache's SIGTERM
  // runs a prefork child's exit), as on every other thread this module
  // starts (SystemThreadSystem::BeforeThreadRunHook).
  sigset_t all;
  sigfillset(&all);
  pthread_sigmask(SIG_BLOCK, &all, nullptr);
#endif
  std::unique_lock<std::timed_mutex> lock(mutex_);
  while (true) {
    wake_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
    if (stopping_) break;
    Item item = std::move(queue_.front());
    queue_.pop_front();
    running_ = item.key;
    lock.unlock();
    item.work();
    // The work's captures go before the key counts as idle: a cancel that
    // returns lets the caller destroy what they reach.
    item.work = nullptr;
    lock.lock();
    running_ = nullptr;
    pending_.erase(item.key);
    idle_.notify_all();
  }
  running_ = nullptr;
  idle_.notify_all();
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/apache/apache_child_exit.h"

#include <unistd.h>

#include <atomic>
#include <cstdlib>

#include "ap_mpm.h"
#include "apr_errno.h"
#include "apr_pools.h"
#include "pagespeed/apache/apache_mpm_detection.h"

namespace net_instaweb {

namespace {

// Read in a signal handler, so they must not need a lock.
std::atomic<int> requests_in_progress{0};
std::atomic<bool> ends_in_request{false};
static_assert(std::atomic<int>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

apr_status_t RequestDone(void* /*data*/) {
  requests_in_progress.fetch_sub(1, std::memory_order_relaxed);
  return APR_SUCCESS;
}

// A pre-cleanup of the child's pool: it runs before the pools below it are
// destroyed, so before RequestDone of an interrupted request.
apr_status_t NoteChildEnd(void* /*data*/) {
  if (requests_in_progress.load(std::memory_order_relaxed) > 0) {
    ends_in_request.store(true, std::memory_order_relaxed);
  }
  return APR_SUCCESS;
}

// Runs in exit(), before what was registered before the child started, so
// before the static destructors of this module and of the libraries loaded
// with it. Worker threads still run and use those objects.
//
// _exit() skips them, the exit handlers that other modules registered in the
// parent process, and the flush of stdio streams. httpd ends a child from its
// signal handler with status 0 only.
void EndProcessAfterInterruptedRequest() {
  if (ends_in_request.load(std::memory_order_relaxed)) {
    _exit(0);
  }
}

}  // namespace

void ApacheCountRequestInProgress(request_rec* request) {
  requests_in_progress.fetch_add(1, std::memory_order_relaxed);
  apr_pool_cleanup_register(request->pool, nullptr, RequestDone,
                            apr_pool_cleanup_null);
}

void ApacheWatchChildExit(apr_pool_t* child_pool) {
  const MpmThreadInfo mpm = QueryMpmThreadInfo();
  if (!mpm.query_ok || mpm.is_threaded != AP_MPMQ_NOT_SUPPORTED) {
    return;
  }
  // Without the exit handler the static destructors would run next to the
  // worker threads, so then the child ends as it does without this.
  if (atexit(EndProcessAfterInterruptedRequest) == 0) {
    apr_pool_pre_cleanup_register(child_pool, nullptr, NoteChildEnd);
  }
}

bool ApacheChildEndsInRequest() {
  return ends_in_request.load(std::memory_order_relaxed);
}

void ApacheWatchPoolForTesting(apr_pool_t* child_pool) {
  apr_pool_pre_cleanup_register(child_pool, nullptr, NoteChildEnd);
}

void ApacheResetChildExitForTesting() {
  requests_in_progress.store(0, std::memory_order_relaxed);
  ends_in_request.store(false, std::memory_order_relaxed);
}

}  // namespace net_instaweb

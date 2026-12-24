// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#ifndef PAGESPEED_IIS_IIS_MODULE_ENTRY_H_
#define PAGESPEED_IIS_IIS_MODULE_ENTRY_H_

#include <chrono>
#include <mutex>
#include <thread>

namespace net_instaweb {

namespace iis_module_entry_internal {

struct State {
  std::mutex mutex;
  int inside = 0;         // threads between the start and end of a handler
  bool stopping = false;  // the module is stopping: no handler starts
  bool closed = false;    // the stop no longer waits for handlers
};

// Deliberately leaked: nothing may run at DLL unload for it.
inline State& GetState() {
  static State* state = new State;
  return *state;
}

}  // namespace iis_module_entry_internal

// Marks a thread as being inside a request handler of the module, from its
// declaration to the end of the scope, and keeps the site state the handler
// works with (an object with AddRef/ReleaseRef) alive for that long: a
// handler holds its own reference, given with Hold(), until its thread
// leaves the module.
//
// Declared on the handler's stack, before anything that uses the site
// state. Header-only and free of IIS/Windows headers so the rules are
// unit-testable on every platform.
template <typename T>
class ModuleEntry {
 public:
  ModuleEntry() : held_(nullptr) {
    iis_module_entry_internal::State& state =
        iis_module_entry_internal::GetState();
    std::lock_guard<std::mutex> lock(state.mutex);
    entered_ = !state.stopping;
    if (entered_) {
      ++state.inside;
    }
  }

  ~ModuleEntry() {
    if (!entered_) {
      return;
    }
    iis_module_entry_internal::State& state =
        iis_module_entry_internal::GetState();
    std::lock_guard<std::mutex> lock(state.mutex);
    // Once the stop has gone on without this thread, the reference is kept
    // and nothing is shut down. Before that, a last release only hands the
    // site state to its release thread; if that thread cannot be started the
    // site state is shut down here, and other handlers wait for it.
    if (held_ != nullptr && !state.closed) {
      held_->ReleaseRef();
    }
    --state.inside;
  }

  // False when the module is stopping: the handler must do nothing and let
  // the server continue.
  bool entered() const { return entered_; }

  // Adds this thread's own reference to `site_state`, released when the
  // thread leaves the handler. Does nothing for null, or a second time.
  void Hold(T* site_state) {
    if (entered_ && held_ == nullptr && site_state != nullptr) {
      site_state->AddRef();
      held_ = site_state;
    }
  }

 private:
  T* held_;
  bool entered_;

  ModuleEntry(const ModuleEntry&) = delete;
  ModuleEntry& operator=(const ModuleEntry&) = delete;
};

// Called once when the module stops, before any site state is released: no
// handler starts from here on, and the handlers that are running get at most
// `max_wait_ms` to leave. Returns the number of threads still inside when
// the wait ended; their references are kept (see ~ModuleEntry).
inline int StopModuleEntries(int max_wait_ms) {
  iis_module_entry_internal::State& state =
      iis_module_entry_internal::GetState();
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(max_wait_ms);
  for (;;) {
    {
      std::lock_guard<std::mutex> lock(state.mutex);
      state.stopping = true;
      if (state.inside == 0 || std::chrono::steady_clock::now() >= deadline) {
        state.closed = true;
        return state.inside;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// Back to the state before StopModuleEntries.
inline void ResetModuleEntriesForTesting() {
  iis_module_entry_internal::State& state =
      iis_module_entry_internal::GetState();
  std::lock_guard<std::mutex> lock(state.mutex);
  state.stopping = false;
  state.closed = false;
}

}  // namespace net_instaweb

#endif  // PAGESPEED_IIS_IIS_MODULE_ENTRY_H_

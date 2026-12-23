// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#ifndef PAGESPEED_SYSTEM_SHARED_ANNOUNCEMENT_SET_H_
#define PAGESPEED_SYSTEM_SHARED_ANNOUNCEMENT_SET_H_

#include <atomic>
#include <memory>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class AbstractSharedMem;
class AbstractSharedMemSegment;

// Which one-time messages the processes of a server have logged since the
// configuration was loaded, so that a message about something every process
// loads is logged by the first of them only.
//
// The set is an array of hashes in shared memory. It has no lock: a process
// that ends at any point leaves nothing behind that another one waits for.
class SharedAnnouncementSet {
 public:
  // How many messages are remembered. Once the set is full, FirstTime()
  // answers true for every key it does not hold.
  static constexpr int kSlots = 256;

  // Does not take ownership of 'shm_runtime'. 'segment_name' must be the same
  // in every process, and used for nothing else.
  SharedAnnouncementSet(AbstractSharedMem* shm_runtime,
                        const GoogleString& segment_name);
  ~SharedAnnouncementSet();

  // Creates the shared memory in the root process, or attaches to it in a
  // child process. Until this succeeds FirstTime() always answers true.
  bool InitSegment(bool is_root);

  // Whether this is the first call with 'key' in any of the processes. Two
  // keys with the same 64-bit hash count as one.
  bool FirstTime(StringPiece key);

  // Removes the shared memory. Only for the root process, when it shuts down.
  void GlobalCleanup();

 private:
  std::atomic<uint64>* slots();

  AbstractSharedMem* shm_runtime_;
  const GoogleString segment_name_;
  std::unique_ptr<AbstractSharedMemSegment> segment_;

  SharedAnnouncementSet(const SharedAnnouncementSet&) = delete;
  SharedAnnouncementSet& operator=(const SharedAnnouncementSet&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SHARED_ANNOUNCEMENT_SET_H_

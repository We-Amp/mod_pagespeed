// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/shared_announcement_set.h"

#include <atomic>
#include <cstddef>

#include "pagespeed/kernel/base/abstract_shared_mem.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

namespace {

// Shared between processes, so an atomic must not need a lock, which would be
// in the memory of one process. New shared memory is all zeros, which is the
// value 0 in every slot: no slot is taken.
static_assert(std::atomic<uint64>::is_always_lock_free &&
                  sizeof(std::atomic<uint64>) == sizeof(uint64),
              "slots are plain 64-bit words in shared memory");

constexpr size_t kSegmentSize =
    SharedAnnouncementSet::kSlots * sizeof(std::atomic<uint64>);

// FNV-1a. Never 0, which marks a free slot.
uint64 HashKey(StringPiece key) {
  uint64 hash = 14695981039346656037ULL;
  for (char c : key) {
    hash ^= static_cast<unsigned char>(c);
    hash *= 1099511628211ULL;
  }
  return hash == 0 ? 1 : hash;
}

}  // namespace

SharedAnnouncementSet::SharedAnnouncementSet(AbstractSharedMem* shm_runtime,
                                             const GoogleString& segment_name)
    : shm_runtime_(shm_runtime), segment_name_(segment_name) {}

SharedAnnouncementSet::~SharedAnnouncementSet() = default;

bool SharedAnnouncementSet::InitSegment(bool is_root) {
  // Without shared memory a message is logged once per process, which is not
  // worth a message of its own.
  NullMessageHandler handler;
  segment_.reset(is_root ? shm_runtime_->CreateSegment(segment_name_,
                                                       kSegmentSize, &handler)
                         : shm_runtime_->AttachToSegment(
                               segment_name_, kSegmentSize, &handler));
  return segment_ != nullptr;
}

std::atomic<uint64>* SharedAnnouncementSet::slots() {
  return reinterpret_cast<std::atomic<uint64>*>(
      const_cast<char*>(segment_->Base()));
}

bool SharedAnnouncementSet::FirstTime(StringPiece key) {
  if (segment_ == nullptr) {
    return true;
  }
  const uint64 hash = HashKey(key);
  for (int i = 0; i < kSlots; ++i) {
    std::atomic<uint64>& slot = slots()[(hash + i) % kSlots];
    uint64 found = 0;
    if (slot.compare_exchange_strong(found, hash)) {
      return true;
    }
    if (found == hash) {
      return false;
    }
  }
  return true;
}

void SharedAnnouncementSet::GlobalCleanup() {
  if (segment_ != nullptr) {
    segment_.reset(nullptr);
    NullMessageHandler handler;
    shm_runtime_->DestroySegment(segment_name_, &handler);
  }
}

}  // namespace net_instaweb

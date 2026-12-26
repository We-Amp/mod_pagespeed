/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include "pagespeed/kernel/cache/cyclone_cache.h"

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>

#include "pagespeed/kernel/base/mapped_shared_string.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/scoped_signal_block.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/cache/cyclone/cyclone_wrapper.h"

namespace net_instaweb {

namespace {

// Release callback for MappedSharedString that unrefs the Cyclone read handle.
// This is called when the last reference to the mapped value is released.
void ReleaseReadHandle(void* user_data) {
  CycloneReadHandle* handle = static_cast<CycloneReadHandle*>(user_data);
  cyclone_read_handle_unref(handle);
}

// Lease hooks threaded to the zero-copy embedder via
// MappedSharedString (user_data is the same CycloneReadHandle*).
int RenewReadHandleLease(void* user_data) {
  return cyclone_read_handle_renew_lease(
      static_cast<CycloneReadHandle*>(user_data));
}
int RenewReadHandleLeaseStrict(void* user_data) {
  return cyclone_read_handle_renew_lease_strict(
      static_cast<CycloneReadHandle*>(user_data));
}
uint64_t ReadHandleNsUntilForcedWrap(void* user_data) {
  return cyclone_read_handle_ns_until_forced_wrap(
      static_cast<CycloneReadHandle*>(user_data));
}

// Closes the read handle on every exit from a lookup, including an exception.
struct ReadHandleCloser {
  void operator()(CycloneReadHandle* handle) const {
    cyclone_read_handle_close(handle);
  }
};

// The cache library's C API is the first barrier against exceptions: it
// catches std::bad_alloc and everything else and reports a failed operation.
// The wrapper code around it allocates too (copying a cache hit, escaping a
// key for the log, building log text), so the public operations of
// CycloneCache are a second barrier: an exception that reaches it is reported
// here and the operation counts as a miss or a failed write.  This must not
// throw itself, and it is sampled like the other cache warnings.
void LogEscapedException(MessageHandler* handler,
                         std::atomic<uint64_t>* log_count,
                         const char* operation, const char* outcome) noexcept {
  try {
    uint64_t n = log_count->fetch_add(1, std::memory_order_relaxed);
    if ((n & 1023) == 0) {
      handler->Message(
          kWarning,
          "CycloneCache: %s hit an internal error (out of memory?) and was "
          "treated as %s (failure #%llu on this cache; this warning is "
          "logged 1-in-1024)",
          operation, outcome, static_cast<unsigned long long>(n) + 1);
    }
  } catch (...) {  // NOLINT(bugprone-empty-catch): outcome recorded by caller
    // Logging needs memory as well; the caller has already recorded the
    // outcome (a miss, a counted failure, or a best-effort delete).
  }
}

}  // namespace

// Lightweight CacheInterface view over an owning CycloneCache that routes
// every operation to the small-object tier.  Shares the owner's C handle and
// statistics; holds no state of its own.  When the small tier is disabled or
// inactive, Cyclone falls back to default routing, so the view is always
// safe to use.
class CycloneCache::SmallTierView : public CacheInterface {
 public:
  explicit SmallTierView(CycloneCache* owner) : owner_(owner) {}

  void Get(const GoogleString& key, Callback* callback) override {
    owner_->GetWithTier(key, true /* small_tier */, callback);
  }
  void Put(const GoogleString& key, const SharedString& value) override {
    owner_->PutWithTier(key, value, true /* small_tier */);
  }
  void Delete(const GoogleString& key) override {
    owner_->DeleteWithTier(key, true /* small_tier */);
  }

  GoogleString Name() const override {
    return CycloneCache::FormatSmallTierName();
  }
  CacheInterface* Backend() override { return owner_; }
  bool IsBlocking() const override { return true; }
  bool IsHealthy() const override { return owner_->IsHealthy(); }
  void ShutDown() override { owner_->ShutDown(); }

 private:
  CycloneCache* owner_;

  SmallTierView(const SmallTierView&) = delete;
  SmallTierView& operator=(const SmallTierView&) = delete;
};

// Statistics variable names
const char CycloneCache::kHits[] = "cyclone_cache_hits";
const char CycloneCache::kMisses[] = "cyclone_cache_misses";
const char CycloneCache::kRamHits[] = "cyclone_cache_ram_hits";
const char CycloneCache::kDiskHits[] = "cyclone_cache_disk_hits";
const char CycloneCache::kInserts[] = "cyclone_cache_inserts";
const char CycloneCache::kDeletes[] = "cyclone_cache_deletes";
const char CycloneCache::kFailures[] = "cyclone_cache_failures";
const char CycloneCache::kBytesRead[] = "cyclone_cache_bytes_read";
const char CycloneCache::kBytesWritten[] = "cyclone_cache_bytes_written";

void CycloneCache::InitStats(Statistics* statistics) {
  statistics->AddVariable(kHits);
  statistics->AddVariable(kMisses);
  statistics->AddVariable(kRamHits);
  statistics->AddVariable(kDiskHits);
  statistics->AddVariable(kInserts);
  statistics->AddVariable(kDeletes);
  statistics->AddVariable(kFailures);
  statistics->AddVariable(kBytesRead);
  statistics->AddVariable(kBytesWritten);
}

CycloneCache::CycloneCache(const Config& config, Statistics* statistics,
                           MessageHandler* handler)
    : config_(config),
      cache_(nullptr),
      handler_(handler),
      is_shut_down_(false) {
  // Initialize statistics variables
  hits_ = statistics->GetVariable(kHits);
  misses_ = statistics->GetVariable(kMisses);
  ram_hits_ = statistics->GetVariable(kRamHits);
  disk_hits_ = statistics->GetVariable(kDiskHits);
  inserts_ = statistics->GetVariable(kInserts);
  deletes_ = statistics->GetVariable(kDeletes);
  failures_ = statistics->GetVariable(kFailures);
  bytes_read_ = statistics->GetVariable(kBytesRead);
  bytes_written_ = statistics->GetVariable(kBytesWritten);

  // Construct the small-tier view eagerly: small_tier_view() may be called
  // from multiple threads, so there must be no lazy (unsynchronized) init.
  // The view is safe even when cache creation fails below -- its operations
  // check cache_ like the primary interface does.
  small_tier_view_ = std::make_unique<SmallTierView>(this);

  // Remove 0-byte files at the configured names.  Cyclone's own files have the
  // format and layout in their names, so these are leftovers of a failed
  // first start of a version from before that, and nothing uses them.
  for (const GoogleString& stale_candidate :
       {config_.cache_path, StrCat(config_.cache_path, ".small")}) {
    struct stat st;
    if (stat(stale_candidate.c_str(), &st) == 0 && st.st_size == 0) {
      handler_->Message(kInfo,
                        "CycloneCache: Removing stale 0-byte cache file %s",
                        stale_candidate.c_str());
      if (std::remove(stale_candidate.c_str()) != 0) {
        handler_->Message(kWarning,
                          "CycloneCache: Failed to remove stale cache file %s",
                          stale_candidate.c_str());
      }
    }
  }

  // Create the Cyclone cache configuration
  CycloneCacheConfig c_config = {};
  c_config.cache_path = config_.cache_path.c_str();
  c_config.cache_size_bytes = config_.cache_size_bytes;
  c_config.ram_cache_size_bytes = config_.ram_cache_size_bytes;
  c_config.enable_checksum = config_.enable_checksum ? 1 : 0;
  c_config.num_segments = config_.num_segments;
  c_config.persist_directory = config_.persist_directory ? 1 : 0;
  c_config.small_tier_percent =
      config_.small_tier_percent > 0
          ? static_cast<uint32_t>(config_.small_tier_percent)
          : 0;
  if (config_.owner.has_value()) {
    c_config.has_owner = 1;
    c_config.owner_uid = config_.owner->uid;
    c_config.owner_gid = config_.owner->gid;
  }

  // Create the cache
  // Cyclone's threads start in these calls.
  ScopedSignalBlock no_signals;
  cache_ = cyclone_cache_create(&c_config);
  if (cache_ == nullptr) {
    const char* error = cyclone_get_last_error();
    handler_->Message(kError, "CycloneCache: Failed to create cache at %s: %s",
                      config_.cache_path.c_str(),
                      error ? error : "unknown error");
    return;
  }

  // Start the cache
  CycloneError err = cyclone_cache_start(cache_);
  if (err != CYCLONE_OK) {
    const char* error = cyclone_get_last_error();
    handler_->Message(kError, "CycloneCache: Failed to start cache at %s: %s",
                      config_.cache_path.c_str(),
                      error ? error : "unknown error");
    cyclone_cache_destroy(cache_);
    cache_ = nullptr;
    return;
  }

  handler_->Message(kInfo,
                    "CycloneCache: Started cache at %s "
                    "(size=%lld bytes, ram_cache=%lld bytes)",
                    config_.cache_path.c_str(),
                    static_cast<long long>(config_.cache_size_bytes),
                    static_cast<long long>(config_.ram_cache_size_bytes));
}

CycloneCache::~CycloneCache() { ShutDown(); }

void CycloneCache::Get(const GoogleString& key, Callback* callback) {
  GetWithTier(key, false /* small_tier */, callback);
}

void CycloneCache::GetWithTier(const GoogleString& key, bool small_tier,
                               Callback* callback) {
  // The callback runs after the lock is dropped: it may call back into this
  // cache.
  KeyState state = kNotFound;
  try {
    state = LookupWithTier(key, small_tier, callback);
  } catch (...) {
    // An exception from the lookup (an allocation failure, say) is a miss.
    misses_->Add(1);
    LogEscapedException(handler_, &read_failure_log_count_, "A read", "a miss");
    state = kNotFound;
  }
  ValidateAndReportResult(key, state, callback);
}

CacheInterface::KeyState CycloneCache::LookupWithTier(const GoogleString& key,
                                                      bool small_tier,
                                                      Callback* callback) {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return kNotFound;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return kNotFound;
  }

  CycloneReadHandle* read_handle = nullptr;
  CycloneError err = cyclone_cache_read_tier(
      cache_, key.data(), key.size(),
      small_tier ? CYCLONE_TIER_SMALL : CYCLONE_TIER_DEFAULT, &read_handle);

  if (err == CYCLONE_OK && read_handle != nullptr) {
    // Closes our reference on every path out of the hit branch, including an
    // exception.
    std::unique_ptr<CycloneReadHandle, ReadHandleCloser> handle_guard(
        read_handle);
    // Cache hit - get the data
    size_t size = cyclone_read_handle_size(read_handle);
    bool ram_hit = cyclone_read_handle_is_ram_hit(read_handle) != 0;

    // Check if zero-copy mmap'd path is available
    if (cyclone_read_handle_has_mapped_data(read_handle)) {
      // Zero-copy path: create a MappedSharedString that holds a reference
      // to the read handle. The handle will be released when all references
      // to the MappedSharedString are gone.
      const char* mapped_data = cyclone_read_handle_mapped_data(read_handle);

      // Increment refcount since MappedSharedString will take ownership.
      // The value is built straight from the factory (no move, which would
      // allocate inside a noexcept function), and everything that can throw
      // from here on is inside the try.  Once the view exists it owns the
      // reference and releases it from its destructor, also if set_value
      // throws.
      bool view_owns_ref = false;
      cyclone_read_handle_ref(read_handle);
      try {
        MappedSharedString mapped_value = MappedSharedString::FromMappedView(
            mapped_data, size, ReleaseReadHandle, RenewReadHandleLease,
            RenewReadHandleLeaseStrict, ReadHandleNsUntilForcedWrap,
            read_handle);
        view_owns_ref = true;
        callback->set_value(mapped_value);
      } catch (...) {
        if (!view_owns_ref) cyclone_read_handle_unref(read_handle);
        throw;
      }

      // Close our reference to the read handle (decrements refcount).
      // The MappedSharedString still holds a reference.
      handle_guard.reset();
    } else {
      // Fall back to the copied data (e.g., RAM cache hits may not have mmap)
      const char* data = cyclone_read_handle_data(read_handle);
      if (data == nullptr && size > 0) {
        // The copy could not be made (out of memory): nothing to serve.
        handle_guard.reset();
        misses_->Add(1);
        return kNotFound;
      }
      SharedString value;
      value.Assign(StringPiece(data, size));
      callback->set_value(value);

      // Close the read handle
      handle_guard.reset();
    }

    // Update statistics
    hits_->Add(1);
    if (ram_hit) {
      ram_hits_->Add(1);
    } else {
      disk_hits_->Add(1);
    }
    bytes_read_->Add(static_cast<int64>(size));
    return kAvailable;
  }
  // Cache miss.  Every failed read is one: a plain miss, contention
  // (CYCLONE_BUSY), a cache that is not running, and also a damaged entry or
  // a failing disk, which are not served either.  Only the last two say
  // something about the cache file or the device, so only they are logged,
  // sampled like write failures because a damaged or unreadable file can
  // fail reads at request rate.
  misses_->Add(1);
  if (err == CYCLONE_CORRUPTED || err == CYCLONE_IO_ERROR) {
    uint64_t n =
        read_failure_log_count_.fetch_add(1, std::memory_order_relaxed);
    if ((n & 1023) == 0) {
      try {
        const char* error = cyclone_get_last_error();
        handler_->Message(
            kWarning,
            "CycloneCache: Read failed for key %s, served as a miss: %s "
            "(failure #%llu on this cache; this warning is logged 1-in-1024)",
            CEscape(key).c_str(),
            error ? error
                  : (err == CYCLONE_CORRUPTED ? "damaged entry" : "I/O error"),
            static_cast<unsigned long long>(n) + 1);
      } catch (...) {  // NOLINT(bugprone-empty-catch): read stays a miss
        // Building the log line ran out of memory; the read is still a miss.
      }
    }
  }
  return kNotFound;
}

void CycloneCache::Put(const GoogleString& key, const SharedString& value) {
  PutWithTier(key, value, false /* small_tier */);
}

void CycloneCache::PutWithTier(const GoogleString& key,
                               const SharedString& value, bool small_tier) {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    failures_->Add(1);
    return;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    failures_->Add(1);
    return;
  }

  bool failure_counted = false;
  try {
    PutLocked(key, value, small_tier, &failure_counted);
  } catch (...) {
    // An exception from the write path (an allocation failure, say) is a
    // failed write.
    if (!failure_counted) failures_->Add(1);
    LogEscapedException(handler_, &write_failure_log_count_, "A write",
                        "a failed write");
  }
}

void CycloneCache::PutLocked(const GoogleString& key, const SharedString& value,
                             bool small_tier, bool* failure_counted) {
  StringPiece data = value.Value();
  CycloneError err = cyclone_cache_write_tier(
      cache_, key.data(), key.size(), data.data(), data.size(),
      small_tier ? CYCLONE_TIER_SMALL : CYCLONE_TIER_DEFAULT);

  if (err == CYCLONE_OK) {
    inserts_->Add(1);
    bytes_written_->Add(static_cast<int64>(data.size()));
  } else if (err == CYCLONE_BUSY) {
    // Contention (another writer of the same entry, or another process
    // holding the cache's locks past the library's wait) kept the write from
    // completing.  Nothing was stored, as for any write the cache drops, and
    // the next write of the key tries again.  Not a cache fault, so neither
    // counted in cyclone_cache_failures nor logged: under heavy contention
    // that would report a healthy cache as failing.
  } else {
    failures_->Add(1);
    *failure_counted = true;
    // A full or unwritable cache fails every write, so a per-failure warning
    // floods the log at request rate without adding signal.  Log the first
    // failure and every 1024th after that; the cyclone_cache_failures
    // statistic still counts each one.
    uint64_t n =
        write_failure_log_count_.fetch_add(1, std::memory_order_relaxed);
    if ((n & 1023) == 0) {
      try {
        const char* error = cyclone_get_last_error();
        // Keys embed request URLs; escape the key so control characters in it
        // cannot forge log lines or emit terminal escapes.
        handler_->Message(
            kWarning,
            "CycloneCache: Write failed for key %s: %s (failure #%llu on this "
            "cache; every failure is counted in cyclone_cache_failures, this "
            "warning is logged 1-in-1024)",
            CEscape(key).c_str(), error ? error : "unknown error",
            static_cast<unsigned long long>(n) + 1);
      } catch (...) {  // NOLINT(bugprone-empty-catch): failure is counted
        // Building the log line ran out of memory; the failure is counted.
      }
    }
  }
}

void CycloneCache::Delete(const GoogleString& key) {
  DeleteWithTier(key, false /* small_tier */);
}

void CycloneCache::DeleteWithTier(const GoogleString& key, bool small_tier) {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return;
  }

  try {
    CycloneError err = cyclone_cache_delete_tier(
        cache_, key.data(), key.size(),
        small_tier ? CYCLONE_TIER_SMALL : CYCLONE_TIER_DEFAULT);
    if (err == CYCLONE_OK || err == CYCLONE_NOT_FOUND) {
      // Both success and not-found are considered successful deletes
      deletes_->Add(1);
    }
  } catch (...) {
    // A delete that hits an exception is a failed best-effort delete.
    LogEscapedException(handler_, &delete_failure_log_count_, "A delete",
                        "a failed delete");
  }
  // Note: We don't log failures for delete operations as they are
  // typically best-effort.
}

bool CycloneCache::small_tier_active() const {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return false;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return false;
  }
  return cyclone_cache_small_tier_active(cache_) != 0;
}

CacheInterface* CycloneCache::small_tier_view() {
  return small_tier_view_.get();
}

void CycloneCache::PrintStats(GoogleString* out) const {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return;
  }
  // Zero-initialize: the struct is append-only across the vendored C ABI,
  // so fields a wrapper built against an older layout does not fill must
  // read 0, not garbage.
  CycloneCacheStats stats = {};
  cyclone_cache_get_stats(cache_, &stats);
  // Hit, read and eviction counters live in this process; entries, size,
  // buffer wraps and the per-volume rows come from the cache file shared by
  // all processes.
  StrAppend(out, "Scope: ",
            "hit, read and eviction counts are for this server process "
            "since it started; entries, size, write buffer wraps and full "
            "buckets are for the whole cache file since it was created; the "
            "Statistics page shows totals "
            "for all processes",
            "\n");
  StrAppend(out, "Current entries: ",
            Integer64ToString(static_cast<int64>(stats.current_entries)), "\n");
  StrAppend(out, "Current size bytes: ",
            Integer64ToString(static_cast<int64>(stats.current_size_bytes)),
            "\n");
  StrAppend(out, "RAM cache bytes: ",
            Integer64ToString(static_cast<int64>(stats.ram_cache_bytes)), "\n");
  StrAppend(out, "RAM cache hits: ",
            Integer64ToString(static_cast<int64>(stats.ram_cache_hits)), "\n");
  StrAppend(out, "RAM cache misses: ",
            Integer64ToString(static_cast<int64>(stats.ram_cache_misses)),
            "\n");
  // The library's read counter advances for every read it serves, whether
  // the RAM tier or the disk answered, so it is labelled as reads served,
  // not as disk hits.  The library never counts misses at the version we
  // ship (disk_cache_misses stays 0), so no misses row is printed.
  StrAppend(out, "Reads served (RAM + disk): ",
            Integer64ToString(static_cast<int64>(stats.disk_cache_hits)), "\n");
  StrAppend(out, "Evictions: ",
            Integer64ToString(static_cast<int64>(stats.evictions)), "\n");
  StrAppend(out, "Write buffer wraps: ",
            Integer64ToString(static_cast<int64>(stats.write_buffer_wraps)),
            "\n");
  StrAppend(
      out, "Wraps deferred by lease: ",
      Integer64ToString(static_cast<int64>(stats.wraps_deferred_by_lease)),
      "\n");
  StrAppend(
      out, "Writes dropped by lease: ",
      Integer64ToString(static_cast<int64>(stats.writes_dropped_by_lease)),
      "\n");
  StrAppend(
      out, "Wraps forced past lease: ",
      Integer64ToString(static_cast<int64>(stats.wraps_forced_past_lease)),
      "\n");
  StrAppend(
      out, "Tag collision evictions: ",
      Integer64ToString(static_cast<int64>(stats.tag_collision_evictions)),
      "\n");
  StrAppend(out, "Bucket full evictions: ",
            Integer64ToString(static_cast<int64>(stats.bucket_full_evictions)),
            "\n");
  StrAppend(
      out, "Resets under degraded gate: ",
      Integer64ToString(static_cast<int64>(stats.resets_under_degraded_gate)),
      "\n");
  StrAppend(out, "Resets gate verified: ",
            Integer64ToString(static_cast<int64>(stats.resets_gate_verified)),
            "\n");
  // Not called evictions: those rows are for this process (see Scope).
  const auto print = [out](const char* label, uint64_t value) {
    StrAppend(out, label, Integer64ToString(static_cast<int64>(value)), "\n");
  };
  print("Main volume entries: ", stats.default_tier_entries);
  print("Main volume full buckets: ",
        stats.default_tier_bucket_full_evictions +
            stats.default_tier_tag_collision_evictions);
  if (cyclone_cache_small_tier_active(cache_) != 0) {
    print("Small-object volume entries: ", stats.small_tier_entries);
    print("Small-object volume full buckets: ",
          stats.small_tier_bucket_full_evictions +
              stats.small_tier_tag_collision_evictions);
  }
  print("Removed old cache files, bytes: ", stats.reclaimed_bytes);
  print("Opens without a file lock: ", stats.lock_degraded_opens);
}

namespace {

void LogRemovedFile(void* context, const char* path, uint64_t bytes,
                    CycloneOldFileReason reason) {
  const char* why = "it has another cache file format";
  switch (reason) {
    case CYCLONE_OLD_FILE_OTHER_FORMAT:
      break;
    case CYCLONE_OLD_FILE_LEGACY:
      why = "an earlier version created it";
      break;
    case CYCLONE_OLD_FILE_UNUSED:
      why = "no server uses a cache of its size any more";
      break;
  }
  static_cast<MessageHandler*>(context)->Message(
      kInfo, "Removed old cache file %s (%s bytes): %s.", path,
      Integer64ToString(static_cast<int64>(bytes)).c_str(), why);
}

}  // namespace

// static
int CycloneCache::RemoveOldFiles(const std::vector<CycloneCache*>& caches,
                                 UnusedFiles unused, MessageHandler* handler) {
  if (caches.empty()) {
    return 0;
  }
  // The handles stay valid while their locks are held.
  std::vector<std::shared_lock<std::shared_mutex>> locks;
  std::vector<CycloneCacheHandle*> handles;
  for (CycloneCache* cache : caches) {
    locks.emplace_back(cache->handle_mutex_);
    if (cache->cache_ == nullptr) {
      return 0;
    }
    handles.push_back(cache->cache_);
  }
  const GoogleString& path = caches.front()->config_.cache_path;
#ifdef _WIN32
  const size_t slash = path.find_last_of("/\\");
#else
  const size_t slash = path.find_last_of('/');
#endif
  GoogleString directory = ".";
  if (slash != GoogleString::npos) {
    directory = path.substr(0, std::max<size_t>(slash, 1));
  }
  return static_cast<int>(cyclone_remove_old_cache_files(
      directory.c_str(), handles.data(), handles.size(),
      unused != UnusedFiles::kKeep ? 1 : 0,
      unused == UnusedFiles::kRemoveAll ? 1 : 0, LogRemovedFile, handler));
}

bool CycloneCache::GetFileStats(FileStats* out) const {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return false;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return false;
  }
  CycloneCacheStats stats = {};
  cyclone_cache_get_stats(cache_, &stats);
  out->configured_size_bytes = static_cast<int64>(config_.cache_size_bytes);
  out->reported_size_bytes = static_cast<int64>(stats.current_size_bytes);
  out->write_buffer_wraps = static_cast<int64>(stats.write_buffer_wraps);
  out->current_entries = static_cast<int64>(stats.current_entries);
  return true;
}

bool CycloneCache::IsHealthy() const {
  if (is_shut_down_.load(std::memory_order_acquire)) {
    return false;
  }
  std::shared_lock<std::shared_mutex> lock(handle_mutex_);
  if (cache_ == nullptr) {
    return false;
  }
  return cyclone_cache_is_running(cache_) != 0;
}

void CycloneCache::ShutDown() {
  if (is_shut_down_.exchange(true, std::memory_order_acq_rel)) {
    return;
  }

  // Waits for operations already holding the shared lock to finish; later
  // ones see is_shut_down_ or a null cache_.
  CycloneCacheHandle* cache = nullptr;
  {
    std::unique_lock<std::shared_mutex> lock(handle_mutex_);
    cache = cache_;
    cache_ = nullptr;
  }

  if (cache != nullptr) {
    cyclone_cache_stop(cache);
    cyclone_cache_destroy(cache);
    handler_->Message(kInfo, "CycloneCache: Shut down cache at %s",
                      config_.cache_path.c_str());
  }
}

}  // namespace net_instaweb

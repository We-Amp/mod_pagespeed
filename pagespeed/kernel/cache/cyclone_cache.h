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

#ifndef PAGESPEED_KERNEL_CACHE_CYCLONE_CACHE_H_
#define PAGESPEED_KERNEL_CACHE_CYCLONE_CACHE_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <shared_mutex>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/string.h"

// Forward declare the C handle type from the wrapper
struct CycloneCacheHandle;

namespace net_instaweb {

class MessageHandler;
class Statistics;
class Variable;

// CycloneCache implements CacheInterface using the Cyclone disk cache library.
//
// Cyclone is a high-performance disk cache that uses the scan-resistant
// CLFUS (Clock with Low Inter-reference Recency First Unset Second chance)
// algorithm. It provides memory-mapped I/O for zero-copy reads and includes
// an integrated RAM cache for hot data.
//
// This implementation uses a C wrapper to bridge the C++23 Cyclone library
// to the C++20 PageSpeed codebase.
//
// Features:
//   - Scan-resistant eviction algorithm
//   - Memory-mapped I/O for efficient reads
//   - Built-in RAM cache (optional)
//   - CRC32 checksums for data integrity (optional)
//   - Concurrent access support
//
// Usage:
//   CycloneCache::Config config;
//   config.cache_path = "/var/cache/pagespeed/cyclone.dat";
//   config.cache_size_bytes = 100 * 1024 * 1024;  // 100 MB
//   config.ram_cache_size_bytes = 10 * 1024 * 1024;  // 10 MB
//   config.enable_checksum = true;
//
//   CycloneCache cache(config, statistics, message_handler);
//   if (cache.IsHealthy()) {
//     // Cache is ready to use
//   }
class CycloneCache : public CacheInterface {
 public:
  // Configuration for the Cyclone cache.
  struct Config {
    // Path to the cache data file (required).
    // The parent directory must exist and be writable.
    GoogleString cache_path;

    // Maximum size of the disk cache in bytes.
    // The cache will evict entries to stay within this limit.
    int64 cache_size_bytes;

    // Size of the in-memory RAM cache in bytes.
    // Set to 0 to disable the RAM cache layer.
    // The RAM cache provides faster access for frequently accessed data.
    int64 ram_cache_size_bytes;

    // Enable CRC32 checksums for data integrity verification.
    // This adds some overhead but catches data corruption.
    bool enable_checksum;

    // Number of cache segments for concurrency.
    // More segments allow more concurrent operations but use more memory.
    // Set to 0 for the default value.
    int num_segments;

    // Enable persistent directory for cache data to survive process restarts.
    // When true, the directory (index) is mmap'd into the data file so that
    // previously written entries are still reachable after a restart.
    bool persist_directory;

    // Small-object tier carve-out percentage (0 = disabled).
    // When > 0, that percentage of cache_size_bytes is carved out into a
    // physically separate small-object volume at "<cache_path>.small" that
    // only small_tier_view() operations route to, so payload churn on the
    // default volume can never evict small-tier entries.  If the total size
    // cannot host both volumes' sizing floors (~256 MB single-process), the
    // tier silently disables itself and small-tier operations fall back to
    // default routing -- check small_tier_active().
    int small_tier_percent;

    // POSIX: the user (and group) the volume files must belong to; unset
    // means no owner requirement.  When set, the volume must be a plain file
    // owned by this user: a server running as root creates the volume files
    // for it, so workers that run as this user can use the cache, and a
    // volume file owned by another user is not used.  Ignored on Windows.
    struct Owner {
      uint32_t uid = 0;
      uint32_t gid = 0;
    };
    std::optional<Owner> owner;

    Config()
        : cache_size_bytes(int64{100} * 1024 * 1024),  // 100 MB default
          ram_cache_size_bytes(0),  // No RAM cache by default
          enable_checksum(true),
          num_segments(0),
          persist_directory(true),
          small_tier_percent(0) {}
  };

  // Statistics variable names.  kRamHits/kDiskHits split kHits by serving
  // tier.  Like the other CycloneCache variables, they are only incremented
  // on the global statistics object, so they are visible in the global view
  // but stay 0 in per-vhost split statistics.
  static const char kHits[];
  static const char kMisses[];
  static const char kRamHits[];
  static const char kDiskHits[];
  static const char kInserts[];
  static const char kDeletes[];
  static const char kFailures[];
  static const char kBytesRead[];
  static const char kBytesWritten[];

  // Creates a CycloneCache with the given configuration.
  // The cache is started during construction.
  CycloneCache(const Config& config, Statistics* statistics,
               MessageHandler* handler);

  ~CycloneCache() override;

  // Registers statistics variables used by this cache.
  // Must be called once during server initialization.
  static void InitStats(Statistics* statistics);

  // Returns a formatted name for this cache type.
  static GoogleString FormatName() { return "CycloneCache"; }

  // Name used by the small-tier view returned from small_tier_view().
  static GoogleString FormatSmallTierName() {
    return "CycloneCache(small_tier)";
  }

  // CacheInterface implementation.
  void Get(const GoogleString& key, Callback* callback) override;
  void Put(const GoogleString& key, const SharedString& value) override;
  void Delete(const GoogleString& key) override;

  GoogleString Name() const override { return FormatName(); }

  // CycloneCache is a blocking cache - callbacks are invoked before
  // Get/Put/Delete return.
  bool IsBlocking() const override { return true; }

  // Returns true if the cache was successfully initialized and is running.
  bool IsHealthy() const override;

  // Stops the cache. After this call, all operations will fail.
  void ShutDown() override;

  // Appends Cyclone's internal counters (tier hits, sizes, eviction,
  // write-buffer wrap and lease telemetry) to *out as
  // "Label: value" lines.  No-op when the cache is unavailable.
  void PrintStats(GoogleString* out) const;

  // The cache file's sizes and write-buffer wrap count, as values.
  struct FileStats {
    // The size the cache was configured with (Config::cache_size_bytes).
    int64 configured_size_bytes = 0;
    // The size the cache file reports, PrintStats' "Current size bytes":
    // how far each write buffer has advanced since its last wrap, summed
    // over the file.  It falls back when a buffer wraps, so it is not the
    // space held by live entries.
    int64 reported_size_bytes = 0;
    // PrintStats' "Write buffer wraps": the wraps recorded in the cache
    // file by every process that writes it.  The count is kept in the file,
    // so it carries across a server restart that reopens the file.
    int64 write_buffer_wraps = 0;
    // PrintStats' "Current entries": the entries the cache file holds.
    int64 current_entries = 0;
  };

  // Fills *out and returns true; returns false, leaving *out alone, when the
  // cache is unavailable.
  bool GetFileStats(FileStats* out) const;

  // What RemoveOldFiles() does with files of the current format that none of
  // the caches uses, left behind by a change of the cache's size.
  enum class UnusedFiles {
    kKeep,
    // Another server may use the directory with another size: remove files
    // that were not written for 24 hours.
    kRemoveAged,
    // No other server uses the directory: remove them all.
    kRemoveAll,
  };

  // Removes cache files that are no longer used from the directory of
  // `caches`, and logs a line for each.  `caches` are all healthy caches this
  // process has in that directory.  Always removes files of other cache file
  // formats (an upgrade or a rollback leaves them behind); a server that uses
  // one of them and is not running starts with an empty cache next time.
  // Never removes a file that a process has open, one that belongs to another
  // user, or one that is not a cache file with the name of these caches.
  // Returns the number of files removed.
  static int RemoveOldFiles(const std::vector<CycloneCache*>& caches,
                            UnusedFiles unused, MessageHandler* handler);

  // Returns the configuration used to create this cache.
  const Config& config() const { return config_; }

  // True when the dedicated small-object volume exists.  False either
  // because config().small_tier_percent is 0 or because cache_size_bytes was
  // below the sizing floor and the tier was silently disabled (small-tier
  // operations then fall back to default routing).
  bool small_tier_active() const;

  // Returns a lightweight CacheInterface view over this same cache whose
  // Get/Put/Delete route to the small-object tier.  The view is owned by
  // this CycloneCache and shares its handle, statistics, and lifetime;
  // Backend() on the view returns this CycloneCache.  Safe to use even when
  // the small tier is disabled or inactive (operations fall back to default
  // routing inside Cyclone).
  CacheInterface* small_tier_view();

 private:
  class SmallTierView;

  // Shared implementations for both tiers.  |small_tier| selects
  // CYCLONE_TIER_SMALL routing.
  void GetWithTier(const GoogleString& key, bool small_tier,
                   Callback* callback);
  // Looks key up and sets callback's value on a hit, without calling it.
  KeyState LookupWithTier(const GoogleString& key, bool small_tier,
                          Callback* callback);
  void PutWithTier(const GoogleString& key, const SharedString& value,
                   bool small_tier);
  void DeleteWithTier(const GoogleString& key, bool small_tier);

  // The body of PutWithTier, run under the shared lock with the exceptions
  // caught by the caller.  *failure_counted is set once the write has been
  // counted in cyclone_cache_failures.
  void PutLocked(const GoogleString& key, const SharedString& value,
                 bool small_tier, bool* failure_counted);

  Config config_;
  // cache_ is read under a shared lock of handle_mutex_ for every operation
  // and cleared under an exclusive lock by ShutDown(), so the handle is never
  // destroyed while a request thread is still using it.  is_shut_down_ is
  // set before ShutDown() waits for the lock, so new operations stop
  // queueing for it.
  mutable std::shared_mutex handle_mutex_;
  CycloneCacheHandle* cache_;  // C handle from wrapper
  MessageHandler* handler_;
  std::atomic<bool> is_shut_down_;

  // Write failures observed by this instance.  A full or unwritable cache
  // fails EVERY write, so PutWithTier samples its kWarning off this count
  // instead of logging at request rate; the cyclone_cache_failures statistic
  // still counts each failure.
  std::atomic<uint64_t> write_failure_log_count_{0};

  // Reads that failed because a stored entry was damaged or the disk could
  // not be read.  Such a read is a miss like any other (counted in
  // cyclone_cache_misses), but unlike a miss it points at the cache file or
  // the device, so LookupWithTier logs it, sampled off this count the same
  // way.
  std::atomic<uint64_t> read_failure_log_count_{0};

  // Deletes that hit an exception, sampled for their warning on their own
  // count so they do not shift the write-failure sampling above.
  std::atomic<uint64_t> delete_failure_log_count_{0};

  // Statistics variables
  Variable* hits_;
  Variable* misses_;
  Variable* ram_hits_;
  Variable* disk_hits_;
  Variable* inserts_;
  Variable* deletes_;
  Variable* failures_;
  Variable* bytes_read_;
  Variable* bytes_written_;

  std::unique_ptr<CacheInterface> small_tier_view_;

  CycloneCache(const CycloneCache&) = delete;
  CycloneCache& operator=(const CycloneCache&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_CACHE_CYCLONE_CACHE_H_

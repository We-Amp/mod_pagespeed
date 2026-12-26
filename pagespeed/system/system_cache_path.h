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

#ifndef PAGESPEED_SYSTEM_SYSTEM_CACHE_PATH_H_
#define PAGESPEED_SYSTEM_SYSTEM_CACHE_PATH_H_

#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_annotations.h"
#include "pagespeed/kernel/cache/cyclone_cache.h"
#include "pagespeed/kernel/util/copy_on_write.h"
#include "pagespeed/kernel/util/integrity_pin_table.h"
#include "pagespeed/system/operator_policy.h"

namespace net_instaweb {

class AbstractMutex;
class AbstractSharedMem;
class CacheInterface;
class DaemonHtmlPurgeObserver;
class LRUCache;
class MessageHandler;
class NamedLockManager;
class PurgeContext;
class PurgeSet;
class RewriteDriverFactory;
class SharedMemLockManager;
class ThreadSafeLockManager;
class SystemServerContext;
class SystemRewriteOptions;

// The SystemCachePath encapsulates a cache-sharing model where a user specifies
// a file-cache path per virtual-host.  With each file-cache object we keep
// a locking mechanism and an optional per-process LRUCache.
class SystemCachePath {
 public:
  // CacheStats prefixes.
  static const char kFileCache[];
  static const char kFileCacheSmall[];

  // The settings that decide how large the file cache's volumes are.  Every
  // configuration that uses one directory has to open it with the same values
  // (see SystemCaches::RootInit), so they are passed next to the options
  // instead of being read from them.
  struct FileCacheSize {
    // What `config` itself asks for, with the percentage clamped to the
    // supported range.
    static FileCacheSize FromConfig(const SystemRewriteOptions& config);

    // Combines this with the settings of another configuration that uses the
    // same directory.  For each value on its own: one that was set beats a
    // default, and of two that were set the larger one is taken.
    void Merge(const FileCacheSize& other);

    // The largest size_kb whose number of bytes fits in an int64.
    static constexpr int64 kMaxSizeKb =
        std::numeric_limits<int64>::max() / 1024;

    int64 size_kb = 0;
    // Whether a configuration set size_kb explicitly.
    bool size_kb_was_set = false;
    int small_tier_percent = 0;
    // Whether a configuration set small_tier_percent explicitly.
    bool small_tier_percent_was_set = false;
  };

  // `file_cache_size` is used instead of the sizes in `config`.
  // `volume_owner`, when set, is the user the Cyclone volume files must
  // belong to (see CycloneCache::Config::owner).
  SystemCachePath(const StringPiece& path, const SystemRewriteOptions* config,
                  const FileCacheSize& file_cache_size,
                  RewriteDriverFactory* factory, AbstractSharedMem* shm_runtime,
                  const std::optional<CycloneCache::Config::Owner>&
                      volume_owner = std::nullopt);
  ~SystemCachePath();

  // Computes a key suitable for building a map to help share common cache
  // objects between vhosts.  This key is given to the constructor as 'path'.
  static GoogleString CachePath(SystemRewriteOptions* config);

  // Per-process in-memory LRU, with any stats/thread safety wrappers, or NULL.
  CacheInterface* lru_cache() { return lru_cache_; }

  // Per-machine file cache with any stats wrappers.
  CacheInterface* file_cache() { return file_cache_; }

  // Small-object-tier routed view over the same on-disk cache, with its own
  // stats wrapper ("file_cache_small").  Intended for metadata and
  // property-cache entries so payload churn in the default volume cannot
  // evict them.  Three shapes, precisely:
  //   - FileCacheSmallTierPercent 0 (or the LRU fallback when Cyclone is
  //     unavailable): literally aliases file_cache() -- same object, stats
  //     label "file_cache".
  //   - Percent > 0 but the cache is below the tier's sizing floor: a
  //     distinct CacheStats labeled "file_cache_small" whose operations
  //     Cyclone routes back to the default keyspace.  Same keyspace as
  //     file_cache(), different stats label.
  //   - Percent > 0 and the tier is active: "file_cache_small" routing to
  //     the physically separate small volume.
  // Always safe to use.
  CacheInterface* small_tier_file_cache() { return small_tier_file_cache_; }

  // Access to backend for testing.  Do not use this directly in production
  // as it lacks statistics wrappers, etc.
  // Returns the underlying cache (CycloneCache or fallback LRU).
  CacheInterface* cache_backend() { return cache_backend_; }

  // The CycloneCache backend, or NULL when Cyclone failed to start and the
  // LRU fallback is in use.  For telemetry (e.g. the global caches page);
  // production cache traffic should go through file_cache().
  CycloneCache* cyclone_cache() const { return cyclone_cache_; }

  // The FileCachePath of the configuration this was created for.
  const GoogleString& file_cache_path() const { return file_cache_path_; }

  NamedLockManager* lock_manager() { return lock_manager_; }

  // See comments in SystemCaches for calling conventions on these.
  void RootInit();
  void ChildInit();
  void GlobalCleanup(MessageHandler* handler);  // only called in root process

  // Associates a ServerContext with this CachePath, enabling cache purges
  // to propagate into the ServerContext's global options.
  void AddServerContext(SystemServerContext* server_context);

  // Disassociates a server context with this CachePath -- used on shutdown.
  void RemoveServerContext(SystemServerContext* server_context);

  // Whether a server context of this CachePath has `host` as its own name
  // (SystemServerContext::display_host()).  Exact names only, compared
  // without case and without a ":port" on either side; an alias or a
  // wildcard name is not known here.
  bool HasServerContextNamed(StringPiece host) const;

  // Sets *found when a server context other than `self` uses this cache path,
  // and *refuses when the configuration of one of them refuses a whole purge
  // that arrives by `way` (BlocksWholePurge).  Leaves both alone otherwise.
  void FindOtherSites(const SystemServerContext* self, PurgeWay way,
                      bool* found, bool* refuses) const;

  // Entry-point for flushing the cache, either via the legacy method
  // of "touch .../cache.flush" or the newer method of purging via
  // /pagespeed_admin/cache?purge=... or a PURGE method, depending on whether
  // the EnableCachePurge method is set.
  void FlushCacheIfNecessary();

  PurgeContext* purge_context() { return purge_context_.get(); }

  // The files that pages name with an integrity hash. Null before RootInit()
  // and for an unplugged configuration.
  IntegrityPinTable* integrity_pin_table() const {
    return integrity_pin_table_.get();
  }

  // The observers every admin purge of this path is also given (the HTML
  // cache engines of its virtual hosts; see daemon_html_purge_observer.h).
  // Not owned: an observer removes itself before it is destroyed.
  // The purge file this path's purges are kept in.
  const GoogleString& purge_file() const { return cache_flush_filename_; }

  // The file whose modification time flushes this path, whether or not
  // EnableCachePurge is on.  Empty when there is none, because its name holds
  // the purge record of this or another path (see DisableFlushFile).
  const GoogleString& flush_file() const { return flush_file_; }
  bool enable_cache_purge() const { return enable_cache_purge_; }

  // The module writes the file itself, at every purge, so its modification
  // time says nothing.  Called before ChildInit().
  void DisableFlushFile() { flush_file_.clear(); }

  void AddPurgeObserver(DaemonHtmlPurgeObserver* observer);
  void RemovePurgeObserver(DaemonHtmlPurgeObserver* observer);
  std::vector<DaemonHtmlPurgeObserver*> purge_observers() const;

 private:
  using ServerContextSet = std::set<SystemServerContext*>;

  GoogleString LockManagerSegmentName() const;

  // Transmits cache-purge-set updates to all live server contexts.
  void UpdateCachePurgeSet(const CopyOnWrite<PurgeSet>& purge_set);

  GoogleString path_;
  GoogleString file_cache_path_;

  RewriteDriverFactory* factory_;
  AbstractSharedMem* shm_runtime_;
  std::unique_ptr<SharedMemLockManager> shared_mem_lock_manager_;
  std::unique_ptr<ThreadSafeLockManager> fallback_lock_manager_;
  NamedLockManager* lock_manager_;
  CacheInterface* cache_backend_;  // Cyclone or fallback LRU, owned by factory
  CycloneCache* cyclone_cache_;    // cache_backend_ as CycloneCache, or NULL
  CacheInterface* lru_cache_;
  CacheInterface* file_cache_;
  CacheInterface* small_tier_file_cache_;
  std::unique_ptr<LRUCache>
      fallback_lru_cache_;  // Used when CycloneCache fails
  GoogleString cache_flush_filename_;
  GoogleString flush_file_;
  bool unplugged_;
  bool enable_cache_purge_;

  std::unique_ptr<PurgeContext> purge_context_;
  std::unique_ptr<IntegrityPinTable> integrity_pin_table_;

  std::unique_ptr<AbstractMutex> mutex_;
  ServerContextSet server_context_set_ GUARDED_BY(mutex_);
  std::vector<DaemonHtmlPurgeObserver*> purge_observers_ GUARDED_BY(mutex_);
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SYSTEM_CACHE_PATH_H_

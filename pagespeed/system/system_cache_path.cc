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

#include "pagespeed/system/system_cache_path.h"

#include <algorithm>
#include <cstddef>
#include <memory>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/rewrite_driver_factory.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
//#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/callback.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/cache/cache_interface.h"
#include "pagespeed/kernel/cache/cache_stats.h"
#include "pagespeed/kernel/cache/cyclone_cache.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/cache/purge_context.h"
#include "pagespeed/kernel/cache/purge_set.h"
#include "pagespeed/kernel/sharedmem/shared_mem_lock_manager.h"
#include "pagespeed/kernel/util/threadsafe_lock_manager.h"
#include "pagespeed/system/cache_flush_file.h"
#include "pagespeed/system/system_rewrite_options.h"
#include "pagespeed/system/system_server_context.h"

namespace net_instaweb {

const char SystemCachePath::kFileCache[] = "file_cache";
const char SystemCachePath::kFileCacheSmall[] = "file_cache_small";

// static
SystemCachePath::FileCacheSize SystemCachePath::FileCacheSize::FromConfig(
    const SystemRewriteOptions& config) {
  FileCacheSize result;
  result.size_kb = config.file_cache_clean_size_kb();
  result.size_kb_was_set = config.has_file_cache_clean_size_kb();
  // There is no framework-level bounds validation on the directive, so clamp
  // here.
  result.small_tier_percent =
      std::min(50, std::max(0, config.file_cache_small_tier_percent()));
  result.small_tier_percent_was_set =
      config.has_file_cache_small_tier_percent();
  return result;
}

namespace {

// See SystemCachePath::FileCacheSize::Merge.
template <class T>
void MergeSetting(T other, bool other_was_set, T* value, bool* was_set) {
  if (other_was_set && !*was_set) {
    *value = other;
    *was_set = true;
  } else if (other_was_set == *was_set) {
    *value = std::max(*value, other);
  }
}

}  // namespace

void SystemCachePath::FileCacheSize::Merge(const FileCacheSize& other) {
  MergeSetting(other.size_kb, other.size_kb_was_set, &size_kb,
               &size_kb_was_set);
  MergeSetting(other.small_tier_percent, other.small_tier_percent_was_set,
               &small_tier_percent, &small_tier_percent_was_set);
}

// The SystemCachePath encapsulates a cache-sharing model where a user specifies
// a file-cache path per virtual-host.  With each file-cache object we keep
// a locking mechanism and an optional per-process LRUCache.
SystemCachePath::SystemCachePath(
    const StringPiece& path, const SystemRewriteOptions* config,
    const FileCacheSize& file_cache_size, RewriteDriverFactory* factory,
    AbstractSharedMem* shm_runtime,
    const std::optional<CycloneCache::Config::Owner>& volume_owner)
    : path_(path.data(), path.size()),
      file_cache_path_(config->file_cache_path()),
      factory_(factory),
      shm_runtime_(shm_runtime),
      lock_manager_(nullptr),
      cache_backend_(nullptr),
      cyclone_cache_(nullptr),
      lru_cache_(nullptr),
      file_cache_(nullptr),
      small_tier_file_cache_(nullptr),
      cache_flush_filename_(
          config->enable_cache_purge()
              ? PurgeRecordFile(config->cache_flush_settings())
              : FlushFile(config->cache_flush_settings())),
      flush_file_(FlushFile(config->cache_flush_settings())),
      unplugged_(config->unplugged()),
      enable_cache_purge_(config->enable_cache_purge()),
      mutex_(factory->thread_system()->NewMutex()) {
  if (config->use_shared_mem_locking()) {
    shared_mem_lock_manager_ = std::make_unique<SharedMemLockManager>(
        shm_runtime, LockManagerSegmentName(), factory->scheduler(),
        factory->hasher(), factory->message_handler());
    lock_manager_ = shared_mem_lock_manager_.get();
  } else {
    factory->message_handler()->Message(
        kWarning,
        "Shared memory locking disabled; inter-process coordination "
        "will not be available for path: %s",
        path_.c_str());
    // Use ThreadSafeLockManager for single-process locking when shared memory
    // is not available. This provides thread-safety but not inter-process
    // coordination.
    fallback_lock_manager_ =
        std::make_unique<ThreadSafeLockManager>(factory->scheduler());
    lock_manager_ = fallback_lock_manager_.get();
  }

  // Create the CycloneCache disk cache backend.
  // CycloneCache handles its own eviction (the disk tier evicts oldest-first
  // as its log wraps; the scan-resistant CLFUS policy applies only to the
  // optional RAM tier, which is off by default) and does not need external
  // cleaning workers.
  CycloneCache::Config cyclone_config;
  cyclone_config.cache_path = StrCat(config->file_cache_path(), "/cyclone.dat");
  const int64 size_kb =
      std::clamp<int64>(file_cache_size.size_kb, 0, FileCacheSize::kMaxSizeKb);
  if (size_kb != file_cache_size.size_kb) {
    factory->message_handler()->Message(
        kWarning,
        "FileCacheSizeKb %s for FileCachePath %s is out of range (0 to %s); "
        "using %s.",
        Integer64ToString(file_cache_size.size_kb).c_str(),
        config->file_cache_path().c_str(),
        Integer64ToString(FileCacheSize::kMaxSizeKb).c_str(),
        Integer64ToString(size_kb).c_str());
  }
  cyclone_config.cache_size_bytes = size_kb * 1024;
  // Cyclone's internal RAM cache tier size.  Decoupled from the PSOL LRU
  // cache via CycloneRamCacheKb; the default (0) disables the tier -- reads
  // come straight from the memory-mapped volume, so a per-process RAM copy
  // only duplicates what the OS page cache already holds.  The -1 sentinel
  // opts back into the legacy coupling to LRUCacheKbPerProcess.
  const int64 cyclone_ram_cache_kb = config->cyclone_ram_cache_kb();
  cyclone_config.ram_cache_size_bytes =
      (cyclone_ram_cache_kb < 0 ? config->lru_cache_kb_per_process()
                                : cyclone_ram_cache_kb) *
      1024;
  cyclone_config.enable_checksum = true;
  cyclone_config.num_segments = 0;  // Use default
  // Carve out a separate small-object volume for metadata/property entries
  // so payload churn in the main volume cannot evict them.
  const int small_tier_percent = file_cache_size.small_tier_percent;
  cyclone_config.small_tier_percent = small_tier_percent;
  // A server started as root creates the volume files here for workers that
  // run as another user.  (They are not on the factory's created-paths list:
  // Cyclone sets their owner.)
  cyclone_config.owner = volume_owner;

  CycloneCache* cyclone_cache = new CycloneCache(
      cyclone_config, factory->statistics(), factory->message_handler());
  factory->TakeOwnership(cyclone_cache);

  // Check if CycloneCache started successfully
  if (cyclone_cache->IsHealthy()) {
    cache_backend_ = cyclone_cache;
    cyclone_cache_ = cyclone_cache;
    file_cache_ = new CacheStats(kFileCache, cache_backend_, factory->timer(),
                                 factory->statistics());
    factory->TakeOwnership(file_cache_);

    if (small_tier_percent > 0) {
      if (!cyclone_cache->small_tier_active() &&
          file_cache_size.small_tier_percent_was_set) {
        // The carve-out could not give both volumes their sizing floor, so
        // Cyclone silently disabled the tier; small-tier operations fall back
        // to default routing.  Warn only when the directive was set
        // explicitly: stated intent that cannot be honored deserves a
        // warning, while an unset percentage with a FileCacheSizeKb below the
        // floor is normal and logs nothing.
        factory->message_handler()->Message(
            kWarning,
            "FileCacheSmallTierPercent=%d is set, but the file cache "
            "(FileCacheSizeKb) is too small to host the small-object tier "
            "(needs roughly 256 MB of total file cache). Metadata and "
            "property-cache entries will share the main volume at %s.",
            small_tier_percent, cyclone_config.cache_path.c_str());
      }
      small_tier_file_cache_ =
          new CacheStats(kFileCacheSmall, cyclone_cache->small_tier_view(),
                         factory->timer(), factory->statistics());
      factory->TakeOwnership(small_tier_file_cache_);
    } else {
      // Feature off: keep the wiring simple by aliasing the default cache.
      small_tier_file_cache_ = file_cache_;
    }

    if (cyclone_config.ram_cache_size_bytes > 0) {
      factory->message_handler()->Message(
          kInfo, "CycloneCache enabled with %lld byte RAM cache at %s",
          static_cast<long long>(cyclone_config.ram_cache_size_bytes),
          cyclone_config.cache_path.c_str());
    } else {
      factory->message_handler()->Message(kInfo, "CycloneCache enabled at %s",
                                          cyclone_config.cache_path.c_str());
    }
  } else {
    // CycloneCache failed to start - fall back to LRU-only cache.
    // This can happen when the cache directory isn't writable, or when other
    // servers kept the volume locked for longer than Cyclone waits for them.
    factory->message_handler()->Message(
        kWarning,
        "CycloneCache failed to start at %s. "
        "Falling back to LRU-only cache: the file cache is off until the "
        "server is restarted or reloaded.",
        cyclone_config.cache_path.c_str());

    // Create an LRU cache to use as the file_cache fallback.
    // This means we won't have persistent disk caching, but rewriting
    // will still work using the in-memory LRU cache.
    int64 lru_size = config->lru_cache_kb_per_process() * 1024;
    if (lru_size == 0) {
      // Ensure at least some cache space if LRU was configured to 0
      lru_size = static_cast<int64>(50 * 1024 * 1024);  // 50 MB default
    }
    fallback_lru_cache_ = std::make_unique<LRUCache>(lru_size);
    cache_backend_ = fallback_lru_cache_.get();
    file_cache_ = new CacheStats(kFileCache, cache_backend_, factory->timer(),
                                 factory->statistics());
    factory->TakeOwnership(file_cache_);
    // No Cyclone, no tiers: the fallback LRU serves both roles.
    small_tier_file_cache_ = file_cache_;
  }
}

SystemCachePath::~SystemCachePath() {}

// static
GoogleString SystemCachePath::CachePath(SystemRewriteOptions* config) {
  return (config->unplugged()
              ? "<unplugged>"
              : StrCat(config->file_cache_path(),
                       config->enable_cache_purge() ? " purge " : " flush ",
                       config->cache_flush_filename()));
}

void SystemCachePath::RootInit() {
  factory_->message_handler()->Message(
      kInfo, "Initializing shared memory for path: %s.", path_.c_str());
  if ((shared_mem_lock_manager_.get() != nullptr) &&
      !shared_mem_lock_manager_->Initialize()) {
    factory_->message_handler()->Message(
        kError,
        "Failed to initialize shared memory lock manager for path: %s. "
        "Falling back to in-process locking.",
        path_.c_str());
    shared_mem_lock_manager_.reset(nullptr);
    // Fall back to ThreadSafeLockManager
    fallback_lock_manager_ =
        std::make_unique<ThreadSafeLockManager>(factory_->scheduler());
    lock_manager_ = fallback_lock_manager_.get();
  }
  if (!unplugged_) {
    integrity_pin_table_ =
        IntegrityPinTable::Open(file_cache_path_, factory_->timer()->NowMs(),
                                factory_->message_handler());
  }
}

void SystemCachePath::ChildInit() {
  if (unplugged_) {
    return;
  }
  factory_->message_handler()->Message(
      kInfo, "Reusing shared memory for path: %s.", path_.c_str());
  if ((shared_mem_lock_manager_.get() != nullptr) &&
      !shared_mem_lock_manager_->Attach()) {
    factory_->message_handler()->Message(
        kError,
        "Failed to attach to shared memory lock manager for path: %s. "
        "Falling back to in-process locking.",
        path_.c_str());
    shared_mem_lock_manager_.reset(nullptr);
    // Fall back to ThreadSafeLockManager
    fallback_lock_manager_ =
        std::make_unique<ThreadSafeLockManager>(factory_->scheduler());
    lock_manager_ = fallback_lock_manager_.get();
  }
  purge_context_ = std::make_unique<PurgeContext>(
      cache_flush_filename_, factory_->file_system(), factory_->timer(),
      RewriteOptions::kCachePurgeBytes, factory_->thread_system(),
      lock_manager_, factory_->scheduler(), factory_->statistics(),
      factory_->message_handler());
  purge_context_->set_enable_purge(enable_cache_purge_);
  if (enable_cache_purge_) {
    purge_context_->set_flush_file(flush_file_);
  }
  purge_context_->SetUpdateCallback(
      NewPermanentCallback(this, &SystemCachePath::UpdateCachePurgeSet));
}

void SystemCachePath::GlobalCleanup(MessageHandler* handler) {
  if (shared_mem_lock_manager_.get() != nullptr) {
    shared_mem_lock_manager_->GlobalCleanup(shm_runtime_,
                                            LockManagerSegmentName(), handler);
  }
}

GoogleString SystemCachePath::LockManagerSegmentName() const {
  return StrCat(path_, "/named_locks");
}

void SystemCachePath::FlushCacheIfNecessary() {
  if (!unplugged_) {
    purge_context_->PollFileSystem();
  }
}

void SystemCachePath::AddServerContext(SystemServerContext* server_context) {
  ScopedMutex lock(mutex_.get());
  server_context_set_.insert(server_context);
}

void SystemCachePath::RemoveServerContext(SystemServerContext* server_context) {
  ScopedMutex lock(mutex_.get());
  server_context_set_.erase(server_context);
}

void SystemCachePath::AddPurgeObserver(DaemonHtmlPurgeObserver* observer) {
  ScopedMutex lock(mutex_.get());
  purge_observers_.push_back(observer);
}

void SystemCachePath::RemovePurgeObserver(DaemonHtmlPurgeObserver* observer) {
  ScopedMutex lock(mutex_.get());
  purge_observers_.erase(
      std::remove(purge_observers_.begin(), purge_observers_.end(), observer),
      purge_observers_.end());
}

namespace {

// `host` without a trailing ":port" ("[v6]:port" keeps its brackets).
StringPiece HostWithoutPort(StringPiece host) {
  if (!host.empty() && host[0] == '[') {
    const size_t close = host.find(']');
    return close == StringPiece::npos ? host : host.substr(0, close + 1);
  }
  const size_t colon = host.rfind(':');
  if (colon != StringPiece::npos && host.find(':') == colon) {
    return host.substr(0, colon);
  }
  return host;
}

}  // namespace

bool SystemCachePath::HasServerContextNamed(StringPiece host) const {
  const StringPiece wanted = HostWithoutPort(host);
  if (wanted.empty()) {
    return false;
  }
  ScopedMutex lock(mutex_.get());
  for (const SystemServerContext* server_context : server_context_set_) {
    if (StringCaseEqual(HostWithoutPort(server_context->display_host()),
                        wanted)) {
      return true;
    }
  }
  return false;
}

void SystemCachePath::FindOtherSites(const SystemServerContext* self,
                                     PurgeWay way, bool* found,
                                     bool* refuses) const {
  ScopedMutex lock(mutex_.get());
  for (SystemServerContext* server_context : server_context_set_) {
    if (server_context == self) {
      continue;
    }
    *found = true;
    if (BlocksWholePurge(server_context->global_system_rewrite_options()
                             ->block_purges()
                             .mask,
                         way)) {
      *refuses = true;
    }
  }
}

std::vector<DaemonHtmlPurgeObserver*> SystemCachePath::purge_observers() const {
  ScopedMutex lock(mutex_.get());
  return purge_observers_;
}

void SystemCachePath::UpdateCachePurgeSet(
    const CopyOnWrite<PurgeSet>& purge_set) {
  ScopedMutex lock(mutex_.get());
  for (auto server_context : server_context_set_) {
    server_context->UpdateCachePurgeSet(purge_set);
  }
}

}  // namespace net_instaweb

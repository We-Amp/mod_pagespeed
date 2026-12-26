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

#ifndef PAGESPEED_SYSTEM_SYSTEM_CACHES_H_
#define PAGESPEED_SYSTEM_SYSTEM_CACHES_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "net/instaweb/rewriter/public/integrity_pins.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/cache/cyclone_cache.h"
#include "pagespeed/kernel/sharedmem/shared_mem_cache.h"
#include "pagespeed/system/redis_cache.h"
#include "pagespeed/system/system_cache_path.h"
#include "pagespeed/system/system_rewrite_options.h"

// Memcached requires libmemcached which is not available on Windows.
// Define PAGESPEED_ENABLE_MEMCACHED=0 to disable memcached support.
#ifndef PAGESPEED_ENABLE_MEMCACHED
#ifdef _WIN32
#define PAGESPEED_ENABLE_MEMCACHED 0
#else
#define PAGESPEED_ENABLE_MEMCACHED 1
#endif
#endif

namespace net_instaweb {

// One Cyclone cache file's sizes, wraps and entries, for the cache listing.
struct CycloneCacheFileStats {
  GoogleString path;  // CycloneCache::Config::cache_path
  CycloneCache::FileStats stats;
};

class AbstractSharedMem;
#if PAGESPEED_ENABLE_MEMCACHED
class MemcachedCache;
#endif
class NamedLockManager;
class QueuedWorkerPool;
class RewriteDriverFactory;
class ServerContext;
class SplitStatistics;
class Statistics;

// Helps manage setup of cache backends provided by the PSOL library
// (LRU, File, Memcached, and shared memory metadata), as well as named lock
// managers. The expectation is that the RewriteDriverFactory for the server
// will invoke this class's methods in appropriate spots.
//
// It is also expected that the RootInit() method will be called during server
// setup before the server launches any additional processes, and ChildInit()
// will be called on any child process handling requests. If the server
// is single-process, both methods should be called.
//
// Keep in mind, however, that when fork() is involved a process may
// effectively see both calls, in which case the 'ChildInit' call would
// come second and override the previous root status.
class SystemCaches {
 public:
  // CacheStats prefixes.
  static const char kMemcachedAsync[];
  static const char kMemcachedBlocking[];
  static const char kRedisAsync[];
  static const char kRedisBlocking[];
  static const char kShmCache[];

  // Starts every key in memcached and Redis. Those servers outlive an upgrade,
  // so the prefix has the format number of the file cache: what a version with
  // another cache format stored is not read, and servers of both versions can
  // share one memcached or Redis.
  static const char kExternalCacheKeyPrefix[];

  static const char kDefaultSharedMemoryPath[];

  enum StatFlags {
    kDefaultStatFlags = 0,
    kGlobalView = 1,
    kIncludeMemcached = 2,
    kIncludeRedis = 4
  };

  // Registers all statistics the cache backends may use.
  static void InitStats(Statistics* statistics);

  // Tells a per-virtual-host statistics view that the disk-cache counters
  // (Cyclone backend and file_cache*) and the counters of the serving
  // processes (child_*) are for the whole server: they are incremented on the
  // global statistics object only, so the view must read them there.
  // Call before InitStats on the split object.
  static void MarkSharedStats(SplitStatistics* split);

  // Inflated-size cap for the CompressedCache wrappers around the metadata
  // and property caches. Metadata entries are not HTTP responses, so the
  // largest-cacheable-response setting only floors this cap: a small or zero
  // operator value must not mark every larger metadata entry as corrupt. A
  // negative setting means unlimited and is passed through unchanged.
  static int64 MaxMetadataInflatedValueSize(
      int64 max_cacheable_response_content_length);

  // thread_limit is an estimate of number of threads that may access the
  // cache at the same time. Does not take ownership of shm_runtime.
  SystemCaches(RewriteDriverFactory* factory, AbstractSharedMem* shm_runtime,
               int thread_limit);

  // Note that you must call ShutDown() before this is deleted.
  ~SystemCaches();

  bool is_root_process() const { return is_root_process_; }

  // POSIX: the user (and group) the server's workers run as, when the root
  // process creates the file caches for them.  Every Cyclone volume this
  // creates afterwards is created for that user and must be a plain file
  // owned by it (CycloneCache::Config::owner).
  // Call before RegisterConfig/RootInit.  Unset by default: then it is the
  // owner that a new file gets in that directory.
  void set_cache_file_owner(uint32_t uid, uint32_t gid) {
    cache_file_owner_ = CycloneCache::Config::Owner{uid, gid};
  }

  // Lets RootInit() remove cache files that are no longer used from the
  // directories of the file caches: files of another cache file format, and
  // files of another size that were not written for 24 hours (two servers can
  // use one FileCachePath with different sizes).  Never a file that a process
  // still has open, such as a worker that finishes requests after a reload.
  // Call before RootInit.  Off by default.
  void set_remove_old_cache_files(bool on) { remove_old_cache_files_ = on; }

  // The same for one directory that no other server uses, where files of
  // another size are removed whatever their age.
  void AddPrivateCacheDirectory(const GoogleString& path) {
    private_cache_directories_.insert(DirectoryKey(path));
  }

  // Note: RegisterConfig must be called for all relevant configurations
  // before calling RootInit().  It only records the configuration, which has
  // to stay alive until RootInit() returns; RootInit() creates the caches.
  // Call it in an order that does not change between restarts: settings of a
  // shared cache path other than its size come from the first configuration.
  // `server_name` names the configuration's server in log messages; leave it
  // empty when there is no name an administrator would recognize.
  void RegisterConfig(SystemRewriteOptions* config,
                      StringPiece server_name = StringPiece());

  // Creates and initializes the caches of all registered configurations.
  // Configurations that use the same directory get one FileCacheSizeKb and one
  // FileCacheSmallTierPercent, whatever the order of registration: for each of
  // the two, the largest value among the configurations that set it, or the
  // default if none does.  A value inherited from the top level of the
  // configuration counts as set.  Configurations that set a smaller value than
  // the one used are reported in a warning.
  void RootInit();
  void ChildInit();

  // Tries to block all asynchronous cache activity, causing lookups to
  // fail, to help quicker shutdown. Not 100% guaranteed to work, as not
  // all backends implement it.
  void StopCacheActivity();

  // Actually stops some of the work threads, and queues up deferred deletion of
  // various objects on the RewriteDriverFactory.
  void ShutDown(MessageHandler* message_handler);

  // Configures server_context's caches based on its configuration.
  void SetupCaches(ServerContext* server_context, bool enable_property_cache);

  // Creates & registers a shared memory metadata cache segment with given
  // name and size.
  //
  // Returns whether successful or not, and if not, *error_msg will contain
  // an error message.  Meant to be called from config parsing.
  bool CreateShmMetadataCache(StringPiece name, int64 size_kb,
                              GoogleString* error_msg);

  // Returns, perhaps creating it, an appropriate named manager for this config
  // (potentially sharing with others as appropriate).
  NamedLockManager* GetLockManager(SystemRewriteOptions* config);

  // Print out stats appropriate for the given flags combination.
  void PrintCacheStats(StatFlags flags, GoogleString* out);

  // Prints statistics for one cache path's own Cyclone backend. Unlike
  // PrintCacheStats this never enumerates other configured caches, so it is
  // safe to show on a per-vhost view. Appends nothing when cache_path is null
  // or its Cyclone backend is absent or unhealthy.
  void PrintCachePathStats(SystemCachePath* cache_path, GoogleString* out);

  // The sizes and wrap count of every healthy Cyclone cache file, appended
  // to *out.  Like PrintCacheStats with kGlobalView this lists every
  // configured cache, so it is for the whole-server view only.
  void CollectCycloneFileStats(std::vector<CycloneCacheFileStats>* out);

  // The same for cache_path's own Cyclone cache file only, as
  // PrintCachePathStats; appends nothing when cache_path is null or its
  // Cyclone backend is absent or unhealthy.
  void CollectCachePathCycloneFileStats(
      SystemCachePath* cache_path, std::vector<CycloneCacheFileStats>* out);

  // Whether a cache path other than `cache_path` has a server context named
  // `host` (SystemCachePath::HasServerContextNamed).
  bool HasServerContextNamedOnAnotherPath(
      StringPiece host, const SystemCachePath* cache_path) const;

  // For cases where the thread limit isn't known at construction time, call
  // set_thread_limit() before calling any other methods.
  void set_thread_limit(int thread_limit) { thread_limit_ = thread_limit; }

  // Finds the cache for the file_cache_path in the config.  RootInit() has
  // created it for every registered configuration.  If none exists, creates
  // one from the SystemRewriteOptions; its size is the one RootInit() chose
  // for the directory, or the config's own if the directory is new.  Creating
  // a cache after RootInit() logs a warning, because its size could not be
  // taken into account there.
  SystemCachePath* GetCache(SystemRewriteOptions* config);

 private:
  // A configuration passed to RegisterConfig(), waiting for RootInit().
  struct RegisteredConfig {
    SystemRewriteOptions* config;
    GoogleString server_name;
  };

  // The first part of RootInit(): settles the size of every file cache, then
  // creates the caches of the registered configurations.
  void CreateRegisteredCaches();

  // Closes the cache and log folders to other users, before anything in them
  // is used.
  void SecureFolders();

  // The owner of the volumes in `directory`: the workers' user, or else the
  // one that a new file gets there.
  std::optional<CycloneCache::Config::Owner> VolumeOwner(
      const GoogleString& directory) const;

  // Warns about the registered configurations that set a smaller file cache
  // size than they get: one line for each with a server name, and one line per
  // directory for all the others.
  void WarnAboutRaisedFileCacheSizes();

  // The last part of RootInit(), see set_remove_old_cache_files().  Handles
  // every directory once in the life of this object.
  void RemoveOldCacheFiles();

  // Identifies the directory `path` names, so that two spellings of one
  // directory compare equal.  The answer for a path never changes, even if the
  // directory is created later.
  const GoogleString& DirectoryKey(const GoogleString& path);

  // The tables of all cache paths.
  IntegrityPinTables integrity_pin_tables_;

  using MetadataShmCache = SharedMemCache<64>;
  struct MetadataShmCacheInfo {
    MetadataShmCacheInfo()
        : cache_to_use(nullptr), cache_backend(nullptr), initialized(false) {}

    // Note that the fields may be NULL if e.g. initialization failed.
    CacheInterface* cache_to_use;  // may be CacheStats or such.
    GoogleString segment;
    MetadataShmCache* cache_backend;
    bool initialized;  // This is needed since in some scenarios we may
                       // not end up as far as calling ->Initialize() before
                       // we get shutdown.
  };

  struct ExternalCacheInterfaces {
    ExternalCacheInterfaces() : async(nullptr), blocking(nullptr) {}
    CacheInterface* async;
    CacheInterface* blocking;
  };

  // Given a blocking cache, prepares a fully functional ExternalCacheInterfaces
  // with both blocking and async versions. Async version is obtained by
  // wrapping blocking cache in AsyncCache with given worker pool.
  // If pool is NULL, this wrapping is omitted, effictively yielding a blocking
  // cache instead of async (this is used for compatibility with
  // MemcachedThreads 0 config option). Async version is then wrapped in
  // CacheBatcher. The value of batcher_max_parallel_lookups will be used to
  // override the batcher's max_parallel_lookups. If you don't want to override
  // it, pass in -1.
  //
  // Each cache is also wrapped in CacheStatistics with given name. All newly
  // created wrappers are owned by SystemCaches.
  ExternalCacheInterfaces ConstructExternalCacheInterfacesFromBlocking(
      CacheInterface* backend, QueuedWorkerPool* pool,
      int batcher_max_parallel_lookups, const char* async_stats_name,
      const char* blocking_stats_name);

  // Constructs external cache interfaces for a configuration. Both blocking
  // and (potentially) non-blocking interfaces are constructed, and given
  // separate stats. The returned interfaces are owned by SystemCaches, and must
  // not be freed by the caller.
  //
  // The corresponding external cache should be enabled in the config.
#if PAGESPEED_ENABLE_MEMCACHED
  ExternalCacheInterfaces NewMemcached(SystemRewriteOptions* config);
#endif
  ExternalCacheInterfaces NewRedis(SystemRewriteOptions* config);

  // Either constructs a new external cache (memcached/redis) based on
  // configuration or retrieves it from external_caches_map_ if it was already
  // constructed. Note that not all objects are stored in the map, some may be
  // created on each individual run (see impl for details).
  ExternalCacheInterfaces NewExternalCache(SystemRewriteOptions* config);

  // Returns any shared memory metadata cache configured for the given name, or
  // NULL.
  MetadataShmCacheInfo* LookupShmMetadataCache(const GoogleString& name);

  // Returns the shared metadata cache explicitly configured for this config if
  // it exists, otherwise return the default one, creating it if necessary.
  // Returns NULL if shared memory isn't supported or if the default cache is
  // disabled and this server context didn't explicitly configure its own.
  MetadataShmCacheInfo* GetShmMetadataCacheOrDefault(
      SystemRewriteOptions* config);

  // Establishes common cohorts for the property cache.
  void SetupPcacheCohorts(ServerContext* server_context,
                          bool enable_property_cache);

  // Wraps a blocking metadata L2 cache in a put-only async write-behind shim so
  // its writes drain off the rewrite critical path, lazily creating the shared
  // single-thread worker pool.  'l1_size_limit' must match the enclosing
  // WriteThroughCache's cache1 limit so the shim keeps L1-skipping entries
  // synchronous.  The returned cache is owned by the factory.
  CacheInterface* WrapMetadataL2WriteBehind(CacheInterface* l2,
                                            size_t l1_size_limit);

  RewriteDriverFactory* factory_;
  AbstractSharedMem* shared_mem_runtime_;
  int thread_limit_;
  bool is_root_process_;
  bool was_shut_down_;

  // File-Caches are expensive.  Just allocate one per distinct file-cache path
  // (SystemCachePath::CachePath(), which includes the purge settings).  The
  // LRUCache is instantiated inside the SystemCachePath, so we get a new
  // LRUCache for each entry.  The size of the file cache is settled per
  // directory (file_cache_sizes_).  There is no consistency checking for other
  // parameters, such as the lru cache size: they are taken from the first
  // configuration with the same key.
  //
  // TODO(jmarantz): Consider instantiating one LRUCache per process.
  using PathCacheMap = std::map<GoogleString, SystemCachePath*>;
  PathCacheMap path_cache_map_;

  // Emptied by RootInit().
  std::vector<RegisteredConfig> registered_configs_;

  // The size RootInit() chose for each file cache directory.  Keyed by the
  // directory and not by the key of path_cache_map_, because several of those
  // keys can share one directory.
  std::map<GoogleString, SystemCachePath::FileCacheSize> file_cache_sizes_;
  std::map<GoogleString, GoogleString> directory_keys_;  // By path.
  bool caches_created_;

  // The QueuedWorkerPool for async cache-gets is shared among all memcached
  // connections. We have similar pool for Redis.
  // TODO(yeputons): consider reducing to a single pool. Potential problem: if
  // both memcached and Redis are enabled and one of them goes down, it blocks
  // requests to both servers. Actually, we have that problem already if there
  // different vhosts use different external cache servers.
#if PAGESPEED_ENABLE_MEMCACHED
  std::unique_ptr<QueuedWorkerPool> memcached_pool_;
#endif
  std::unique_ptr<QueuedWorkerPool> redis_pool_;

  // Dedicated single-thread pool backing the metadata L2 write-behind shim
  // (AsyncMetadataL2Writes).  Shared across vhosts; strict FIFO ordering
  // depends on it having exactly one thread.  Null unless the option is on.
  std::unique_ptr<QueuedWorkerPool> metadata_write_behind_pool_;

  // Explicit lists of MemcachedCache/RedisCache instances are stored individually,
  // as they require extra treatment during startup and shutdown.
  // TODO(yeputons): consider reducing to a single vector when these classes
  // have common base class. Potential problem: users may want to enable
  // statistics for only memcached or only Redis (see kIncludeMemcached flag).
#if PAGESPEED_ENABLE_MEMCACHED
  std::vector<MemcachedCache*> memcache_servers_;
#endif
  std::vector<RedisCache*> redis_servers_;

  // As each external cache object typically holds a TCP connection, we do not
  // want to allocate one per vhost (there can be tens of thousands of vhosts).
  // So, we create only one object per each external cache configuration and
  // store them in a map. See GetExternalCache() for details.
  //
  // All ExternalCacheInterfaces pairs stored already include (depending on
  // options) instances of CacheBatcher, AsyncCache and CacheStats.
  using ExternalCachesMap = std::map<GoogleString, ExternalCacheInterfaces>;
  ExternalCachesMap external_caches_map_;

  // Map of any shared memory metadata caches we have + their CacheStats
  // wrappers. These are named explicitly to make configuration comprehensible.
  using MetadataShmCacheMap = std::map<GoogleString, MetadataShmCacheInfo*>;

  // Note that entries here may be NULL in cases of config errors.
  MetadataShmCacheMap metadata_shm_caches_;

  MD5Hasher cache_hasher_;

  bool default_shm_metadata_cache_creation_failed_;

  std::optional<CycloneCache::Config::Owner> cache_file_owner_;

  bool remove_old_cache_files_ = false;
  // DirectoryKey()s.
  std::set<GoogleString> private_cache_directories_;
  std::set<GoogleString> cleaned_cache_directories_;

  SystemCaches(const SystemCaches&) = delete;
  SystemCaches& operator=(const SystemCaches&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SYSTEM_CACHES_H_

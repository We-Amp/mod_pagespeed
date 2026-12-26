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

// C-style wrapper for Cyclone Cache library.
//
// This header provides a C ABI interface to the Cyclone cache library,
// which is implemented in C++23. By using a C interface, we can link
// C++20 code (like mod_pagespeed) against the C++23 Cyclone library
// without requiring the entire codebase to use C++23.
//
// Usage:
//   1. Create a cache with cyclone_cache_create()
//   2. Start the cache with cyclone_cache_start()
//   3. Perform read/write/delete operations
//   4. Stop with cyclone_cache_stop() and destroy with cyclone_cache_destroy()

#ifndef PAGESPEED_KERNEL_CACHE_CYCLONE_CYCLONE_WRAPPER_H_
#define PAGESPEED_KERNEL_CACHE_CYCLONE_CYCLONE_WRAPPER_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opaque handle types - actual structures are defined in the C++23 implementation
typedef struct CycloneCacheHandle CycloneCacheHandle;
typedef struct CycloneReadHandle CycloneReadHandle;

// Storage tier for key-routed operations (see the *_tier function variants
// and CycloneCacheConfig::small_tier_percent).  Mirrors Cyclone's own C API
// (include/cyclone/cyclone_c.h), including the uint8_t underlying type --
// this header is only compiled as C++ in this tree, so the fixed enum base
// is available.  Note the vendored wrapper never links against upstream's
// C ABI (upstream's src/c_api is not built here), so enum-width parity is
// documentation, not an ABI requirement; the same applies to CycloneError
// below, whose width is implementation-defined.  The two tiers are
// physically separate keyspaces: the same key written to both tiers refers
// to two independent entries.
typedef enum CycloneTier : uint8_t {
  CYCLONE_TIER_DEFAULT = 0,  // Hash-routed default (payload) volume - the
                             // behavior of the tier-less functions.
  CYCLONE_TIER_SMALL = 1     // Dedicated small-object volume, isolated from
                             // default-tier eviction churn.  Falls back to
                             // the default tier when the small tier is
                             // disabled or inactive.
} CycloneTier;

// Error codes returned by Cyclone operations.
// Module-local values; not numerically compatible with upstream cyclone_c.h.
typedef enum CycloneError {
  CYCLONE_OK = 0,                  // Operation succeeded
  CYCLONE_NOT_FOUND = 1,           // Key not found in cache
  CYCLONE_ALREADY_EXISTS = 2,      // Key already exists (for create operations)
  CYCLONE_INVALID_ARGUMENT = 3,    // Invalid argument provided
  CYCLONE_PERMISSION_DENIED = 4,   // Permission denied
  CYCLONE_RESOURCE_EXHAUSTED = 5,  // Cache is full, cannot allocate
  CYCLONE_IO_ERROR = 6,            // I/O error during operation
  CYCLONE_INTERNAL_ERROR = 7,      // Internal error
  CYCLONE_UNAVAILABLE = 8,         // Service unavailable
  CYCLONE_NOT_INITIALIZED = 9,     // Cache not initialized or not running
  // Appended values; existing values never change.
  CYCLONE_BUSY = 10,      // Transient contention (a lock held by another
                          // thread or process past the library's wait cap).
                          // Nothing was read, written or deleted; the call
                          // may simply be skipped or retried later.  From a
                          // read, whether the key is present is unknown.
  CYCLONE_CORRUPTED = 11  // The stored entry failed validation and was not
                          // returned.  A read reporting this is a miss for
                          // the caller.
} CycloneError;

// Configuration for creating a Cyclone cache instance.
typedef struct CycloneCacheConfig {
  // Path to the cache data file (required).
  // This is where the cache will store its data on disk.
  const char* cache_path;

  // Maximum size of the disk cache in bytes.
  // The cache will evict entries to stay within this limit.
  uint64_t cache_size_bytes;

  // Size of the in-memory RAM cache in bytes.
  // Set to 0 to disable the RAM cache layer.
  // The RAM cache provides faster access for hot data.
  uint64_t ram_cache_size_bytes;

  // Enable CRC32 checksums for data integrity verification.
  // Set to non-zero to enable checksums.
  int enable_checksum;

  // Number of cache segments (affects concurrency).
  // Set to 0 for the default value.
  // More segments allow more concurrent operations but use more memory.
  int num_segments;

  // Enable persistent directory for cache data to survive process restarts.
  // Set to non-zero to enable.
  // When enabled, the cache directory is stored in the data file via mmap.
  int persist_directory;

  // Small-object tier carve-out percentage (0 = disabled).
  // When > 0 (clamped to [1, 50] by Cyclone), that percentage of
  // cache_size_bytes is carved out into a physically separate small-object
  // volume at "<cache_path>.small" that only CYCLONE_TIER_SMALL operations
  // route to.  If the total size cannot host both volumes' sizing floors
  // (~256 MB single-process), the tier is silently disabled and
  // CYCLONE_TIER_SMALL falls back to default routing - check
  // cyclone_cache_small_tier_active() after cyclone_cache_create().
  uint32_t small_tier_percent;

  // POSIX: the user and group the volume files must belong to (ignored on
  // Windows).  Non-zero has_owner sets it: the volume must then be a plain
  // file owned by owner_uid, and a process running as root creates it for
  // owner_uid:owner_gid.  Zero: no owner requirement.
  int has_owner;
  uint32_t owner_uid;
  uint32_t owner_gid;
} CycloneCacheConfig;

// Statistics from the cache.
//
// This struct crosses the vendored C ABI between the C++20 codebase and the
// C++23 wrapper implementation.  Every field is a uint64_t, so there is no
// internal padding and all offsets are fixed; extend by APPENDING fields
// only -- never reorder, retype, or remove existing ones.
typedef struct CycloneCacheStats {
  uint64_t ram_cache_hits;      // Hits served from RAM cache
  uint64_t ram_cache_misses;    // Misses in RAM cache
  uint64_t disk_cache_hits;     // Hits served from disk cache
  uint64_t disk_cache_misses;   // Misses in disk cache (key not found)
  uint64_t bytes_read;          // Total bytes read from cache
  uint64_t bytes_written;       // Total bytes written to cache
  uint64_t evictions;           // Number of entries evicted
  uint64_t current_size_bytes;  // Current size of cache on disk
  uint64_t current_entries;     // Current number of entries in cache
  uint64_t ram_cache_bytes;     // Bytes currently held in the RAM cache
  uint64_t write_buffer_wraps;  // Circular write-buffer wraps (all volumes)
  // Lease-based region pinning.  Process-local counters: the
  // writer that defers/drops/forces is the one that counts.
  uint64_t wraps_deferred_by_lease;  // Wraps deferred by a live read lease
  uint64_t writes_dropped_by_lease;  // Fills dropped by deferred wraps
  uint64_t wraps_forced_past_lease;  // Wraps forced past the lease ceiling
  uint64_t tag_collision_evictions;  // Dir entries evicted by full-bucket
                                     // (bucket,tag) collision on insert
  uint64_t bucket_full_evictions;    // Entries evicted because a directory
                                     // bucket was full of current-phase
                                     // entries (upgrade-day amplifier signal)
  uint64_t resets_under_degraded_gate;  // Resets performed while the
                                        // cross-process reset gate was
                                        // unavailable (the alarm)
  uint64_t resets_gate_verified;        // Resets performed with the gate
                                        // confirming no live peer
  // Per tier: the entries, and the entries evicted because their directory
  // bucket was full (without and with a colliding tag).  With
  // persist_directory all of these are kept in the cache file: they cover all
  // processes since the file was created.  The small_tier_* fields are 0 when
  // the small tier is not active.
  uint64_t default_tier_entries;
  uint64_t default_tier_bucket_full_evictions;
  uint64_t default_tier_tag_collision_evictions;
  uint64_t small_tier_entries;
  uint64_t small_tier_bucket_full_evictions;
  uint64_t small_tier_tag_collision_evictions;
  uint64_t reclaimed_bytes;      // Size of the old files removed by
                                 // cyclone_remove_old_cache_files() calls
                                 // that named this cache first
  uint64_t lock_degraded_opens;  // Volumes opened without the lock that shows
                                 // other processes that the file is in use
} CycloneCacheStats;

// ============================================================================
// Cache Lifecycle Management
// ============================================================================

// Create a new Cyclone cache instance with the given configuration.
//
// Returns a cache handle on success, or NULL on failure.
// Call cyclone_get_last_error() to get the error message on failure.
// The returned handle must be destroyed with cyclone_cache_destroy().
//
// The cache is not started after creation - call cyclone_cache_start()
// before performing any operations.
CycloneCacheHandle* cyclone_cache_create(const CycloneCacheConfig* config);

// Destroy a Cyclone cache instance and release all resources.
//
// This will stop the cache if it is running. After this call, the
// handle is invalid and must not be used.
//
// It is safe to call this with a NULL handle.
void cyclone_cache_destroy(CycloneCacheHandle* cache);

// Start the cache.
//
// Must be called before any read/write operations.
// Returns CYCLONE_OK on success.
CycloneError cyclone_cache_start(CycloneCacheHandle* cache);

// Stop the cache.
//
// Flushes pending writes and releases resources.
// The cache can be restarted with cyclone_cache_start().
void cyclone_cache_stop(CycloneCacheHandle* cache);

// Check if the cache is currently running.
//
// Returns 1 if running, 0 if stopped or invalid handle.
int cyclone_cache_is_running(const CycloneCacheHandle* cache);

// Why cyclone_remove_old_cache_files() removed a file.
typedef enum CycloneOldFileReason {
  // Another cache file format, older or newer.
  CYCLONE_OLD_FILE_OTHER_FORMAT = 0,
  // A file from before the format and layout were part of the file name.
  CYCLONE_OLD_FILE_LEGACY = 1,
  // The current format, but no cache uses it: it has another size.
  CYCLONE_OLD_FILE_UNUSED = 2
} CycloneOldFileReason;

// Called for each removed file, with the size it had.
typedef void (*CycloneRemovedFileCallback)(void* context, const char* path,
                                           uint64_t bytes,
                                           CycloneOldFileReason reason);

// Removes cache files that are no longer used from directory, which must be
// spelled as in the cache_path of the caches.  `caches` are all caches this
// process has in that directory; if one is not running, nothing is removed.
//
// Files of another format and legacy files are removed whatever their age.
// Files of the current format that none of `caches` uses are only removed when
// remove_unused is non-zero, and then only when they were not written for 24
// hours, unless exclusive is non-zero: no other server uses the directory.
//
// A file any process has open is never removed, nor one of another user, nor
// any file that is not a cache file with the base name of one of the caches;
// see cyclone/reclaim.hpp.  Returns the number of files removed.
size_t cyclone_remove_old_cache_files(const char* directory,
                                      CycloneCacheHandle* const* caches,
                                      size_t num_caches, int remove_unused,
                                      int exclusive,
                                      CycloneRemovedFileCallback callback,
                                      void* context);

// ============================================================================
// Cache Read Operations
// ============================================================================

// Read a value from the cache.
//
// On success (CYCLONE_OK), *out_handle will be set to a read handle that
// provides access to the cached data. The handle is created with a reference
// count of 1. Use cyclone_read_handle_ref() to increment and
// cyclone_read_handle_unref() to decrement. The handle is automatically
// closed when the reference count reaches zero.
//
// Returns CYCLONE_NOT_FOUND if the key does not exist.
// Returns CYCLONE_BUSY if the lookup could not complete because of
// contention; whether the key is present is unknown.
// Returns CYCLONE_CORRUPTED if the stored entry failed validation.
// Returns CYCLONE_IO_ERROR if the entry could not be read from disk.
// Returns CYCLONE_NOT_INITIALIZED if the cache is not running.
// Returns CYCLONE_INTERNAL_ERROR on any other failure, including running out
// of memory.  Every result other than CYCLONE_OK leaves *out_handle unset
// and means a miss for the caller.
//
// No function in this header lets a C++ exception escape: an allocation
// failure or other exception inside the library is reported as
// CYCLONE_INTERNAL_ERROR (or NULL / 0 for functions that return a pointer
// or a flag), and functions without a result ignore it.
CycloneError cyclone_cache_read(CycloneCacheHandle* cache, const char* key,
                                size_t key_len, CycloneReadHandle** out_handle);

// Get a pointer to the data in a read handle.
//
// The pointer is valid until the handle's reference count reaches zero.
// This returns a pointer to a copy of the data (for backward compatibility).
// For zero-copy access, use cyclone_read_handle_mapped_data().
//
// Returns NULL if the handle is NULL.
const char* cyclone_read_handle_data(const CycloneReadHandle* handle);

// Get a pointer to the memory-mapped data in a read handle (zero-copy).
//
// This returns a direct pointer to the mmap'd data, avoiding a copy.
// The pointer is valid as long as the handle's reference count is > 0.
// May return NULL if the data is not available via mmap (e.g., RAM cache hit).
// In that case, fall back to cyclone_read_handle_data().
//
// Returns NULL if the handle is NULL or mmap is not available.
const char* cyclone_read_handle_mapped_data(const CycloneReadHandle* handle);

// Check if the read handle has memory-mapped data available.
//
// Returns 1 if cyclone_read_handle_mapped_data() will return non-NULL.
// Returns 0 otherwise.
int cyclone_read_handle_has_mapped_data(const CycloneReadHandle* handle);

// Get the size of the data in a read handle.
//
// Returns 0 if the handle is NULL.
size_t cyclone_read_handle_size(const CycloneReadHandle* handle);

// Check whether this handle's data was served from the RAM cache tier.
//
// Returns 1 for a RAM-tier hit, 0 for a disk hit or a NULL handle.
int cyclone_read_handle_is_ram_hit(const CycloneReadHandle* handle);

// Increment the reference count on a read handle.
//
// This allows multiple holders to share a read handle. The handle remains
// valid until all references are released via cyclone_read_handle_unref().
void cyclone_read_handle_ref(CycloneReadHandle* handle);

// Decrement the reference count on a read handle.
//
// When the reference count reaches zero, the handle is automatically closed
// and its resources are released. After this call, if the refcount reached
// zero, the handle is invalid and must not be used.
//
// It is safe to call this with a NULL handle.
void cyclone_read_handle_unref(CycloneReadHandle* handle);

// Get the current reference count of a read handle (for debugging).
//
// Returns 0 if the handle is NULL.
int cyclone_read_handle_refcount(const CycloneReadHandle* handle);

// Close a read handle and release its resources (legacy API).
//
// This is equivalent to cyclone_read_handle_unref() and is provided for
// backward compatibility. New code should use the ref/unref API.
//
// After this call, the handle is invalid and must not be used.
// It is safe to call this with a NULL handle.
void cyclone_read_handle_close(CycloneReadHandle* handle);

// Re-stamp the read lease pinning this handle's borrow.  Returns
// 1 if still valid (lease extended, epoch unchanged), 0 if the borrowed
// region may have been overwritten (embedder must copy) or not applicable.
int cyclone_read_handle_renew_lease(CycloneReadHandle* handle);

// Intent-checked renewal for the ALIASED zero-copy
// path (per aliased send).  Returns a cyclone::LeaseRenewal value as int:
// 0 = kOk (keep aliasing), 1 = kCopyNow (de-alias by copying, region
// intact), 2 = kTorn (abort — region may be overwritten), 3 = kLeasesOff
// (no lease protection; copy, do not abort).  NULL/RAM handle => 3.
int cyclone_read_handle_renew_lease_strict(CycloneReadHandle* handle);

// Ns until a ceiling-forced wrap could overwrite this borrow;
// UINT64_MAX when none is deferred / not applicable.
uint64_t cyclone_read_handle_ns_until_forced_wrap(
    const CycloneReadHandle* handle);

// ============================================================================
// Cache Write Operations
// ============================================================================

// Write a value to the cache.
//
// If the key already exists, the value is replaced.
//
// Returns CYCLONE_OK on success.
// Returns CYCLONE_RESOURCE_EXHAUSTED if the cache is full and cannot
// evict enough space, or the value exceeds the per-object size limit.
// Returns CYCLONE_BUSY if contention kept the write from completing;
// nothing was stored and the previous entry, if any, may be gone.  The
// write can be skipped: it is not a cache fault.
// Returns CYCLONE_IO_ERROR if the value could not be written.
// Returns CYCLONE_NOT_INITIALIZED if the cache is not running.
// Returns CYCLONE_INVALID_ARGUMENT if key is NULL, or data is NULL with a
// nonzero data_len.
// Returns CYCLONE_INTERNAL_ERROR on any other failure, including running out
// of memory.
CycloneError cyclone_cache_write(CycloneCacheHandle* cache, const char* key,
                                 size_t key_len, const char* data,
                                 size_t data_len);

// Delete a key from the cache.
//
// Returns CYCLONE_OK on success.
// Returns CYCLONE_NOT_FOUND if the key does not exist.
// Returns CYCLONE_BUSY if another process held the cache's cross-process
// locks past the library's wait cap; nothing was removed.
// Returns CYCLONE_NOT_INITIALIZED if the cache is not running.
CycloneError cyclone_cache_delete(CycloneCacheHandle* cache, const char* key,
                                  size_t key_len);

// Check if a key exists in the cache.
//
// On success (CYCLONE_OK), *exists will be set to 1 if the key exists,
// or 0 if it does not.
//
// Returns CYCLONE_NOT_INITIALIZED if the cache is not running.
CycloneError cyclone_cache_exists(CycloneCacheHandle* cache, const char* key,
                                  size_t key_len, int* exists);

// ============================================================================
// Tier-aware Operations
// ============================================================================
//
// Additive variants of the core operations that take an explicit storage
// tier.  Passing CYCLONE_TIER_DEFAULT behaves exactly like the tier-less
// function of the same name; the tier-less functions are unchanged.

CycloneError cyclone_cache_read_tier(CycloneCacheHandle* cache, const char* key,
                                     size_t key_len, CycloneTier tier,
                                     CycloneReadHandle** out_handle);
CycloneError cyclone_cache_write_tier(CycloneCacheHandle* cache,
                                      const char* key, size_t key_len,
                                      const char* data, size_t data_len,
                                      CycloneTier tier);
CycloneError cyclone_cache_delete_tier(CycloneCacheHandle* cache,
                                       const char* key, size_t key_len,
                                       CycloneTier tier);
// Same return convention as cyclone_cache_exists().
CycloneError cyclone_cache_exists_tier(CycloneCacheHandle* cache,
                                       const char* key, size_t key_len,
                                       CycloneTier tier, int* exists);

// Returns non-zero when the small-object tier is enabled (a dedicated small
// volume exists), 0 otherwise - including when small_tier_percent was set
// but cache_size_bytes was below the sizing floor and the tier was silently
// disabled.  Returns 0 for a NULL cache.
int cyclone_cache_small_tier_active(const CycloneCacheHandle* cache);

// ============================================================================
// Statistics and Diagnostics
// ============================================================================

// Get statistics from the cache.
//
// Fills in the provided stats structure with current cache statistics.
// Does nothing if cache or stats is NULL.
void cyclone_cache_get_stats(const CycloneCacheHandle* cache,
                             CycloneCacheStats* stats);

// Get the last error message (thread-local).
//
// Returns NULL if no error has occurred in the current thread.
// The returned string is valid until the next Cyclone call in this thread.
const char* cyclone_get_last_error(void);

#ifdef __cplusplus
}  // extern "C"
#endif

#endif  // PAGESPEED_KERNEL_CACHE_CYCLONE_CYCLONE_WRAPPER_H_

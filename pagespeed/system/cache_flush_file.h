// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The two files in a cache directory that empty the cache: the purge record,
// which the module writes while EnableCachePurge is on, and the flush file,
// whose modification time a person sets with `touch`.

#ifndef PAGESPEED_SYSTEM_CACHE_FLUSH_FILE_H_
#define PAGESPEED_SYSTEM_CACHE_FLUSH_FILE_H_

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// `name`, relative to `file_cache_path` unless it is absolute.  Empty when
// there is no directory to put a relative name in.
GoogleString FileInCacheDirectory(StringPiece name,
                                  StringPiece file_cache_path);

// The settings of one configuration that name the two files.
struct CacheFlushSettings {
  bool enable_cache_purge = false;
  StringPiece cache_flush_filename;  // CacheFlushFilename
  StringPiece file_cache_path;       // FileCachePath
};

// The file purges are recorded in: CacheFlushFilename, or cache.purge.  Empty
// while EnableCachePurge is off.
GoogleString PurgeRecordFile(const CacheFlushSettings& settings);

// The file whose modification time flushes the cache: CacheFlushFilename
// while EnableCachePurge is off, else always cache.flush.
GoogleString FlushFile(const CacheFlushSettings& settings);

// One spelling per file, to compare names.
GoogleString CacheFileKey(StringPiece path);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_CACHE_FLUSH_FILE_H_

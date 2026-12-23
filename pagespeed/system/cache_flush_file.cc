// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/cache_flush_file.h"

#include <filesystem>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

namespace {

const char kFlushFileName[] = "cache.flush";
const char kPurgeRecordName[] = "cache.purge";

bool IsAbsolutePath(StringPiece path) {
  if (!path.empty() && path[0] == '/') return true;
#ifdef _WIN32
  return path.size() >= 3 && path[1] == ':' &&
         (path[2] == '\\' || path[2] == '/');
#else
  return false;
#endif
}

bool EndsWithSeparator(StringPiece path) {
#ifdef _WIN32
  if (path.ends_with("\\")) return true;
#endif
  return path.ends_with("/");
}

}  // namespace

GoogleString FileInCacheDirectory(StringPiece name,
                                  StringPiece file_cache_path) {
  if (IsAbsolutePath(name)) return GoogleString(name);
  if (file_cache_path.empty()) return GoogleString();
  return StrCat(file_cache_path, EndsWithSeparator(file_cache_path) ? "" : "/",
                name);
}

GoogleString PurgeRecordFile(const CacheFlushSettings& settings) {
  if (!settings.enable_cache_purge) return GoogleString();
  return FileInCacheDirectory(settings.cache_flush_filename.empty()
                                  ? StringPiece(kPurgeRecordName)
                                  : settings.cache_flush_filename,
                              settings.file_cache_path);
}

GoogleString FlushFile(const CacheFlushSettings& settings) {
  return FileInCacheDirectory(
      settings.enable_cache_purge || settings.cache_flush_filename.empty()
          ? StringPiece(kFlushFileName)
          : settings.cache_flush_filename,
      settings.file_cache_path);
}

GoogleString CacheFileKey(StringPiece path) {
  GoogleString key = std::filesystem::path(GoogleString(path))
                         .lexically_normal()
                         .generic_string();
#ifdef _WIN32
  LowerString(&key);
#endif
  return key;
}

}  // namespace net_instaweb

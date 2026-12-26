// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/cache_flush_file.h"

#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

CacheFlushSettings Settings(bool purge, const char* name, const char* path) {
  CacheFlushSettings settings;
  settings.enable_cache_purge = purge;
  settings.cache_flush_filename = name;
  settings.file_cache_path = path;
  return settings;
}

TEST(CacheFlushFileTest, WithoutPurgingTheSettingNamesTheFlushFile) {
  EXPECT_EQ("/c/cache.flush", FlushFile(Settings(false, "", "/c")));
  EXPECT_EQ("/c/f", FlushFile(Settings(false, "f", "/c/")));
  EXPECT_EQ("/abs/f", FlushFile(Settings(false, "/abs/f", "/c")));
  EXPECT_EQ("", FlushFile(Settings(false, "f", "")));
  EXPECT_EQ("", PurgeRecordFile(Settings(false, "f", "/c")));
}

TEST(CacheFlushFileTest, WithPurgingTheSettingNamesThePurgeRecord) {
  EXPECT_EQ("/c/cache.flush", FlushFile(Settings(true, "", "/c")));
  EXPECT_EQ("/c/cache.flush", FlushFile(Settings(true, "/abs/f", "/c")));
  EXPECT_EQ("/c/cache.purge", PurgeRecordFile(Settings(true, "", "/c")));
  EXPECT_EQ("/abs/f", PurgeRecordFile(Settings(true, "/abs/f", "/c")));
}

TEST(CacheFlushFileTest, OneKeyPerFile) {
  const CacheFlushSettings settings = Settings(true, "", "/c");
  for (const char* name :
       {"cache.flush", "./cache.flush", "/c//cache.flush", "/c/x/../cache.flush"}) {
    EXPECT_EQ(CacheFileKey(FlushFile(settings)),
              CacheFileKey(PurgeRecordFile(Settings(true, name, "/c/"))))
        << name;
  }
  EXPECT_NE(CacheFileKey("/c/cache.flush"), CacheFileKey("/c/cache.purge"));
}

}  // namespace

}  // namespace net_instaweb

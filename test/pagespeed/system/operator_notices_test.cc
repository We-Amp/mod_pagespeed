// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/operator_notices.h"

#include <vector>

#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::StartsWith;

OperatorSettings Site() {
  OperatorSettings site;
  site.enable_cache_purge = true;
  return site;
}

OperatorSettings Blocked(int mask) {
  OperatorSettings site = Site();
  site.block_purges.mask = mask;
  site.block_purges.was_set = true;
  return site;
}

TEST(OperatorNoticesTest, DefaultsSayNothing) {
  EXPECT_TRUE(OperatorNotices({}).empty());
  EXPECT_TRUE(OperatorNotices({Site(), OperatorSettings()}).empty());
}

TEST(OperatorNoticesTest, OneLinePerValueWithTheNumberOfSites) {
  const std::vector<OperatorNotice> notices =
      OperatorNotices({Blocked(kBlockPurgeWhole), Site(), Blocked(0),
                       Blocked(kBlockPurgeWhole)});
  ASSERT_EQ(2, notices.size());
  EXPECT_EQ("BlockPurges whole: 2 sites (default: not set)", notices[0].text);
  EXPECT_FALSE(notices[0].warning);
  EXPECT_EQ("BlockPurges none: 1 site (default: not set)", notices[1].text);
}

// The whole list in force, also where one word was meant.
TEST(OperatorNoticesTest, TheWholeListOfIgnoredDirectives) {
  OperatorSettings site = Site();
  site.ignored_client_directives = kIgnoreReloadHtml | kIgnoreReloadFiles;
  const std::vector<OperatorNotice> notices = OperatorNotices({site});
  ASSERT_EQ(1, notices.size());
  EXPECT_EQ(
      "IgnoreClientDirectives reload-html,reload-files: 1 site (default: "
      "reload-files)",
      notices[0].text);
}

TEST(OperatorNoticesTest, NoEffectWithoutPurging) {
  OperatorSettings site = Blocked(kBlockPurgeMethod);
  site.enable_cache_purge = false;
  const std::vector<OperatorNotice> notices = OperatorNotices({site});
  ASSERT_EQ(1, notices.size());
  EXPECT_TRUE(notices[0].warning);
  EXPECT_THAT(notices[0].text, AllOf(HasSubstr("no effect"),
                                     HasSubstr("EnableCachePurge is off")));
}

TEST(OperatorNoticesTest, TheApiIsTheOptimizers) {
  const std::vector<OperatorNotice> notices =
      OperatorNotices({Blocked(kBlockPurgeApi)});
  ASSERT_EQ(2, notices.size());
  EXPECT_TRUE(notices[1].warning);
  EXPECT_THAT(notices[1].text, HasSubstr("--block-purges"));
  // Not said to somebody who blocks everything.
  EXPECT_EQ(1, OperatorNotices({Blocked(BlockPurgesKeywords().all())}).size());
}

TEST(OperatorNoticesTest, NothingLeftButTheFlushFile) {
  OperatorSettings site = Blocked(BlockPurgesKeywords().all());
  site.ignored_client_directives = kIgnoreReloadHtml;
  const std::vector<OperatorNotice> notices = OperatorNotices({site});
  ASSERT_EQ(3, notices.size());
  EXPECT_TRUE(notices[2].warning);
  EXPECT_THAT(notices[2].text, HasSubstr("Touch cache.flush"));

  // Where that file is off, the line that turns it off comes first.
  site.flush_file_off = true;
  const std::vector<OperatorNotice> off = OperatorNotices({site});
  ASSERT_EQ(3, off.size());
  EXPECT_THAT(off[2].text,
              HasSubstr("remove the CacheFlushFilename line, reload"));
}

TEST(OperatorNoticesTest, PublicConsole) {
  OperatorSettings site = Site();
  site.public_admin_access = true;
  std::vector<OperatorNotice> notices = OperatorNotices({site});
  ASSERT_EQ(1, notices.size());
  EXPECT_FALSE(notices[0].warning);
  EXPECT_THAT(notices[0].text, HasSubstr("set BlockPurges console"));

  OperatorSettings open = Blocked(0);
  open.public_admin_access = true;
  notices = OperatorNotices({open});
  ASSERT_EQ(2, notices.size());
  EXPECT_TRUE(notices[1].warning);
  EXPECT_THAT(notices[1].text, HasSubstr("everyone"));

  OperatorSettings closed = Blocked(kBlockPurgeConsole);
  closed.public_admin_access = true;
  EXPECT_EQ(1, OperatorNotices({closed}).size());
}

TEST(OperatorNoticesTest, HonorCspOffIsAWarning) {
  OperatorSettings site = Site();
  site.honor_csp = false;
  const std::vector<OperatorNotice> notices = OperatorNotices({site});
  ASSERT_EQ(1, notices.size());
  EXPECT_TRUE(notices[0].warning);
  EXPECT_THAT(notices[0].text, StartsWith("HonorCsp off"));
}

}  // namespace

}  // namespace net_instaweb

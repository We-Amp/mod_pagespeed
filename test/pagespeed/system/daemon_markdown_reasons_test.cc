// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The unconditional Markdown request counters' reason table
// (daemon_markdown_reasons.h): every serve reason the module registers a
// statistic for has a row, the bucket statistics are the ones registered,
// and the two reasons that depend on what was read pick their bucket.

#include "pagespeed/system/daemon_markdown_reasons.h"

#include <memory>
#include <set>

#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

void ExpectEveryNameHasARow(const char* const* names, const char* list) {
  for (const char* const* name = names; *name != nullptr; ++name) {
    EXPECT_NE(nullptr, DaemonMarkdownReasonFor(*name))
        << *name << " (from " << list << ") has no row";
  }
}

TEST(DaemonMarkdownReasonsTest, EveryRegisteredReasonHasARow) {
  // The library's names through the newest set this module reads, and the
  // engine's own Markdown fall-through names.
  ExpectEveryNameHasARow(RewriteStats::kDaemonHtmlWouldFallthroughReasons,
                         "kDaemonHtmlWouldFallthroughReasons");
  ExpectEveryNameHasARow(RewriteStats::kDaemonMarkdownFallthroughReasons,
                         "kDaemonMarkdownFallthroughReasons");
}

TEST(DaemonMarkdownReasonsTest, NamesAreUniqueAndEveryRowHasABucket) {
  std::set<GoogleString> seen;
  for (const DaemonMarkdownReasonRow& row : kDaemonMarkdownReasons) {
    EXPECT_TRUE(seen.insert(row.name).second) << row.name;
    EXPECT_NE(DaemonMarkdownBucket::kUnmapped,
              DaemonMarkdownBucketFor(row.name, DaemonMarkdownBucketFacts()))
        << row.name;
  }
}

TEST(DaemonMarkdownReasonsTest, TheBucketStatisticsAreRegistered) {
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  SimpleStats stats(threads.get());
  RewriteStats::InitStats(&stats);
  ASSERT_EQ(6u, kDaemonMarkdownBucketCount);
  for (const char* name : kDaemonMarkdownUnconditionalCounters) {
    EXPECT_NE(nullptr, stats.FindVariable(name)) << name;
  }
  // And no other statistic carries the prefix.
  int registered = 0;
  for (const char* const* counter = RewriteStats::kDaemonHtmlEngineCounters;
       *counter != nullptr; ++counter) {
    if (HasPrefixString(*counter, "daemon_markdown_unconditional_")) {
      ++registered;
    }
  }
  EXPECT_EQ(static_cast<int>(kDaemonMarkdownBucketCount), registered);
}

TEST(DaemonMarkdownReasonsTest, TheFixedBuckets) {
  const DaemonMarkdownBucketFacts none;
  EXPECT_EQ(DaemonMarkdownBucket::kHit, DaemonMarkdownBucketFor("fresh", none));
  EXPECT_EQ(DaemonMarkdownBucket::kHit,
            DaemonMarkdownBucketFor("stale_grace", none));
  EXPECT_EQ(DaemonMarkdownBucket::kMissNoCopy,
            DaemonMarkdownBucketFor("binding_stale", none));
  for (const char* name : {"purged", "sidecar_missing", "sidecar_unpaired",
                           "credentialed", "legacy_entry", "policy_mismatch"}) {
    EXPECT_EQ(DaemonMarkdownBucket::kMissNoPage,
              DaemonMarkdownBucketFor(name, none))
        << name;
  }
  EXPECT_EQ(DaemonMarkdownBucket::kMissStalePage,
            DaemonMarkdownBucketFor("stale", none));
  for (const char* name :
       {"needs_validation", "mode", "cookie_request", "client_no_cache",
        "capped", "url_disagree", "other", "grace_refresh", "stale_if_error",
        "no_acceptable_encoding", "serve_queue_full"}) {
    EXPECT_EQ(DaemonMarkdownBucket::kExcluded,
              DaemonMarkdownBucketFor(name, none))
        << name;
  }
  EXPECT_EQ(DaemonMarkdownBucket::kUnmapped,
            DaemonMarkdownBucketFor("not_a_reason", none));
  EXPECT_EQ(DaemonMarkdownBucket::kUnmapped,
            DaemonMarkdownBucketFor(nullptr, none));
}

TEST(DaemonMarkdownReasonsTest, AbsentDependsOnThePage) {
  DaemonMarkdownBucketFacts facts;
  EXPECT_EQ(DaemonMarkdownBucket::kMissNoPage,
            DaemonMarkdownBucketFor("absent", facts));
  facts.page_present = true;
  EXPECT_EQ(DaemonMarkdownBucket::kMissNoCopy,
            DaemonMarkdownBucketFor("absent", facts));
}

TEST(DaemonMarkdownReasonsTest, ParentStaleIsSplitByItsCause) {
  DaemonMarkdownBucketFacts facts;
  facts.page_present = true;
  EXPECT_EQ(DaemonMarkdownBucket::kMissStalePage,
            DaemonMarkdownBucketFor("parent_stale", facts));
  facts.page_always_validates = true;
  EXPECT_EQ(DaemonMarkdownBucket::kExcluded,
            DaemonMarkdownBucketFor("parent_stale", facts));
  facts.page_always_validates = false;
  facts.request_cache_control = true;
  EXPECT_EQ(DaemonMarkdownBucket::kExcluded,
            DaemonMarkdownBucketFor("parent_stale", facts));
}

}  // namespace
}  // namespace net_instaweb

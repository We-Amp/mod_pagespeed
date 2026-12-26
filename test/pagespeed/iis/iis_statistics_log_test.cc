// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The statistics history of one site on a Windows file system.  The name of a
// site's log holds "host:port", and a colon in a Windows file name starts the
// name of an alternate data stream: the log then looks empty, and the shorter
// copy a trim makes cannot replace it.

#include <cstdlib>
#include <memory>

#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/kernel/util/statistics_logger.h"
#include "pagespeed/system/system_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_timer.h"

namespace net_instaweb {
namespace {

TEST(IisStatisticsLogTest, ASitesLogKeepsItsRecentHistory) {
  const int64 kIntervalMs = 1000;
  const int64 kMaxSizeKb = 16;
  const char* tmp = getenv("TEST_TMPDIR");
  ASSERT_TRUE(tmp != nullptr);
  const GoogleString log = SystemRewriteDriverFactory::StatisticsLogFileName(
      tmp, "site.2.ROOT:8080");
  std::unique_ptr<ThreadSystem> threads(Platform::CreateThreadSystem());
  MockTimer timer(threads->NewMutex(), MockTimer::kApr_5_2010_ms);
  GoogleMessageHandler handler;
  StdioFileSystem file_system;
  SimpleStats stats(threads.get());
  StatisticsLogger logger(kIntervalMs, kMaxSizeKb, log,
                          stats.AddVariable("timestamp_")->impl(), &handler,
                          &stats, &file_system, &timer);

  // Each sample is one record. A trim keeps about half the limit.
  GoogleString contents;
  for (int trims = 0; trims < 3;) {
    const size_t before = contents.size();
    timer.AdvanceMs(2 * kIntervalMs);
    logger.UpdateAndDumpIfRequired();
    contents.clear();
    ASSERT_TRUE(file_system.ReadFile(log.c_str(), &contents, &handler));
    ASSERT_GE(kMaxSizeKb * 1024, static_cast<int64>(contents.size()));
    if (contents.size() < before) {
      ++trims;
      ASSERT_LT(kMaxSizeKb * 1024 / 4, static_cast<int64>(contents.size()));
    }
  }

  // The log is the file itself, not a stream of another one.
  EXPECT_EQ(GoogleString::npos,
            log.find(':', log.find("stats_log_")))
      << log;
}

}  // namespace
}  // namespace net_instaweb

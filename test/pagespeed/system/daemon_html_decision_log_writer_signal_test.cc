// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The decision log writer thread is one per process and starts with the first
// line, so this runs in a binary of its own: no earlier test may start it.

#include <dirent.h>
#include <pthread.h>

#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <string>

#include "gtest/gtest.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/null_mutex.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/util/platform.h"
#include "pagespeed/kernel/util/simple_stats.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_html_decision_log.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "test/pagespeed/kernel/base/mock_timer.h"
#include "test/pagespeed/system/daemon_stub_test_util.h"

namespace net_instaweb {
namespace {

// The ids of this process's threads.
std::set<std::string> ThreadIds() {
  std::set<std::string> ids;
  DIR* dir = opendir("/proc/self/task");
  if (dir == nullptr) return ids;
  while (const dirent* entry = readdir(dir)) {
    const std::string name = entry->d_name;
    if (name != "." && name != "..") ids.insert(name);
  }
  closedir(dir);
  return ids;
}

// The blocked-signal mask of thread `tid`, from its SigBlk line.
bool BlockedSignals(const std::string& tid, uint64_t* mask) {
  std::ifstream in("/proc/self/task/" + tid + "/status");
  for (std::string line; std::getline(in, line);) {
    if (line.rfind("SigBlk:", 0) == 0) {
      *mask = std::strtoull(line.c_str() + 7, nullptr, 16);
      return true;
    }
  }
  return false;
}

bool Blocks(uint64_t mask, int sig) { return (mask >> (sig - 1)) & 1; }

// The writer starts from a request thread. Under Apache prefork that thread
// takes signals, so the writer must block them itself, as every other thread
// the module starts does: else SIGTERM can run the child's exit there while
// a request is still running.
TEST(DaemonHtmlDecisionLogWriterSignalTest, TheWriterThreadTakesNoSignal) {
  // As a prefork request thread: nothing blocked.
  sigset_t none;
  sigemptyset(&none);
  ASSERT_EQ(0, pthread_sigmask(SIG_SETMASK, &none, nullptr));

  std::unique_ptr<ThreadSystem> thread_system(Platform::CreateThreadSystem());
  SimpleStats stats(thread_system.get());
  RewriteStats::InitStats(&stats);
  MockTimer timer(new NullMutex, 1777777777000LL);
  GoogleMessageHandler handler;
  const std::filesystem::path dir =
      std::filesystem::path(testing::TempDir()) / "daemon_html_writer_signal";
  std::filesystem::remove_all(dir);
  GoogleString error;
  std::unique_ptr<DaemonAbi> abi(
      LoadDaemonAbi(StubLibraryPath("libdaemon_stub_html_policy.so"), &error));
  ASSERT_TRUE(abi != nullptr) << error;
  unsetenv("PS_STUB_HTML_ACTION");
  unsetenv("PS_STUB_HTML_REASON");

  DaemonHtmlEngine::Config config;
  config.mode = DaemonHtmlMode::kReportOnly;
  DaemonHtmlEngine::Deps deps;
  deps.substrate.abi = abi.get();
  deps.statistics = &stats;
  deps.timer = &timer;
  deps.handler = &handler;
  deps.log_dir = dir.string();
  DaemonHtmlEngine engine(config, deps);

  const std::set<std::string> before = ThreadIds();
  ASSERT_FALSE(before.empty());

  // The first line starts the writer.
  DaemonHtmlRequestFacts facts;
  facts.method = "GET";
  facts.path = "/first.html";
  facts.host = "www.example.com";
  std::unique_ptr<DaemonHtmlRecording> rec =
      engine.StartRecording(facts, nullptr);
  ASSERT_NE(nullptr, rec);
  rec->set_status(200);
  rec->SetOriginHeaders({{"Content-Type", "text/html"}});
  rec->AddBody("<html></html>", 13);
  rec->set_body_ended();
  rec->Finish(false);
  // Once the line is written, the writer is past the top of its loop.
  DaemonHtmlDecisionLog::WaitForWritesForTesting();
  ASSERT_EQ(0, stats.GetVariable("daemon_html_log_dropped")->Get());

  int started = 0;
  for (const std::string& tid : ThreadIds()) {
    if (before.count(tid) != 0) continue;
    ++started;
    uint64_t mask = 0;
    ASSERT_TRUE(BlockedSignals(tid, &mask)) << tid;
    for (int sig : {SIGTERM, SIGHUP, SIGINT, SIGUSR1, SIGALRM, SIGCHLD}) {
      EXPECT_TRUE(Blocks(mask, sig)) << "thread " << tid << " signal " << sig;
    }
  }
  EXPECT_LE(1, started);
  std::filesystem::remove_all(dir);
}

}  // namespace
}  // namespace net_instaweb

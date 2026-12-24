// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// A request handler keeps the site state until its thread leaves the
// module; the module's stop waits for running handlers for a limited time;
// after that a last release does nothing. Also pins how the port uses these
// (reads its source as data).

#include "pagespeed/iis/iis_module_entry.h"

#include <atomic>
#include <chrono>
#include <thread>

#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// A site state: its statistics live until the last reference goes.
class Site {
 public:
  Site() : refs_(1), statistics_(new int(0)) {}
  ~Site() { delete statistics_.load(); }
  void AddRef() { refs_.fetch_add(1); }
  void ReleaseRef() {
    if (refs_.fetch_sub(1) == 1) {
      delete statistics_.exchange(nullptr);
    }
  }
  int refs() const { return refs_.load(); }
  // A use of the site state. False when the statistics are gone.
  bool WriteStatistics() {
    int* statistics = statistics_.load();
    if (statistics == nullptr) {
      return false;
    }
    ++*statistics;
    return true;
  }

 private:
  std::atomic<int> refs_;
  std::atomic<int*> statistics_;
};

class ModuleEntryTest : public testing::Test {
 protected:
  void TearDown() override { ResetModuleEntriesForTesting(); }
};

TEST_F(ModuleEntryTest, AHandlerKeepsTheSiteStateUntilItLeaves) {
  Site site;  // the table's reference
  site.AddRef();  // the request's reference
  {
    ModuleEntry<Site> entry;
    ASSERT_TRUE(entry.entered());
    entry.Hold(&site);
    entry.Hold(&site);  // once only
    EXPECT_EQ(3, site.refs());
    // Every other reference goes, on another thread.
    std::thread other([&site] {
      site.ReleaseRef();
      site.ReleaseRef();
    });
    other.join();
    // The handler can still use the site state.
    EXPECT_TRUE(site.WriteStatistics());
    EXPECT_EQ(1, site.refs());
  }
  EXPECT_EQ(0, site.refs());
  EXPECT_FALSE(site.WriteStatistics());
}

TEST_F(ModuleEntryTest, WithoutASiteStateNothingIsHeld) {
  ModuleEntry<Site> entry;
  EXPECT_TRUE(entry.entered());
  entry.Hold(nullptr);
}

TEST_F(ModuleEntryTest, TheStopWaitsForARunningHandler) {
  Site site;
  std::atomic<bool> inside(false);
  std::atomic<bool> wrote(false);
  std::thread handler([&] {
    ModuleEntry<Site> entry;
    entry.Hold(&site);
    inside.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    wrote.store(site.WriteStatistics());
  });
  while (!inside.load()) {
    std::this_thread::yield();
  }
  EXPECT_EQ(0, StopModuleEntries(30 * 1000));
  // The handler had left, and released its reference, when the wait ended.
  EXPECT_TRUE(wrote.load());
  EXPECT_EQ(1, site.refs());
  handler.join();
}

TEST_F(ModuleEntryTest, AHandlerThatStartsAfterTheStopDoesNothing) {
  Site site;
  EXPECT_EQ(0, StopModuleEntries(0));
  ModuleEntry<Site> entry;
  EXPECT_FALSE(entry.entered());
  entry.Hold(&site);
  EXPECT_EQ(1, site.refs());
}

TEST_F(ModuleEntryTest, AHandlerTheStopDidNotWaitForKeepsItsReference) {
  Site site;
  {
    ModuleEntry<Site> entry;
    entry.Hold(&site);
    site.ReleaseRef();  // the table's
    // The wait gives up with this thread still inside.
    EXPECT_EQ(1, StopModuleEntries(20));
    EXPECT_TRUE(site.WriteStatistics());
  }
  // Leaving did not let go of the last reference: nothing was shut down.
  EXPECT_EQ(1, site.refs());
  EXPECT_TRUE(site.WriteStatistics());
}

class ModuleEntrySourceTest : public testing::Test {
 protected:
  GoogleString Read(const char* name) {
    GoogleString contents;
    const GoogleString path = StrCat(GTestSrcDir(), "/pagespeed/iis/", name);
    EXPECT_TRUE(file_system_.ReadFile(path.c_str(), &contents, &handler_))
        << path;
    return contents;
  }

  // The text from |start| up to the next |end| after it.
  static GoogleString Between(const GoogleString& s, const char* start,
                              const char* end) {
    size_t from = s.find(start);
    EXPECT_NE(GoogleString::npos, from) << start;
    if (from == GoogleString::npos) return GoogleString();
    size_t to = s.find(end, from);
    EXPECT_NE(GoogleString::npos, to) << end;
    if (to == GoogleString::npos) return GoogleString();
    return s.substr(from, to - from);
  }

  StdioFileSystem file_system_;
  NullMessageHandler handler_;
};

// The handlers hold the site state themselves, and do nothing once the
// module is stopping.
TEST_F(ModuleEntrySourceTest, TheHandlersHoldTheSiteState) {
  const GoogleString source = Read("iis_http_module.cpp");
  struct Handler {
    const char* start;
    const char* end;
  };
  const Handler handlers[] = {
      {"IisHttpModule::OnBeginRequestPageSpeed(IN",
       "IisHttpModule::OnSendResponse(IN"},
      {"IisHttpModule::OnSendResponse(IN", "IisHttpModule::OnAsyncCompletion("},
      {"IisHttpModule::OnAsyncCompletion(", "void IisHttpModule::log("},
  };
  for (const Handler& handler : handlers) {
    const GoogleString body = Between(source, handler.start, handler.end);
    const size_t entry = body.find("ModuleEntry<IisProcessContext> entry;");
    const size_t refuse = body.find("if (!entry.entered())");
    const size_t hold = body.find("entry.Hold(");
    ASSERT_NE(GoogleString::npos, entry) << handler.start;
    ASSERT_NE(GoogleString::npos, refuse) << handler.start;
    ASSERT_NE(GoogleString::npos, hold) << handler.start;
    EXPECT_LT(entry, refuse) << handler.start;
    EXPECT_LT(refuse, hold) << handler.start;
    // Before the handler starts work for the request.
    for (const char* start :
         {"FetchInPlaceResource(", "ResourceFetch::Start(",
          "FinishProxyFetchAndLeave<", "OnZeroCopyCompletion("}) {
      const size_t at = body.find(start);
      if (at != GoogleString::npos) {
        EXPECT_LT(hold, at) << handler.start << " " << start;
      }
    }
  }
}

// Once the module is stopping, a response stays out of the server's caches,
// and one the module already sent part of ends as a failed answer.
TEST_F(ModuleEntrySourceTest, AStoppingModuleNeverLeavesAShortAnswer) {
  const GoogleString source = Read("iis_http_module.cpp");
  const GoogleString begin =
      Between(source, "IisHttpModule::OnResolveRequestCache(IN",
              "IisHttpModule::OnSendResponse(IN");
  EXPECT_NE(GoogleString::npos,
            begin.find("if (!whole_handler.entered()) {"));
  EXPECT_EQ(GoogleString::npos,
            Between(begin, "if (!whole_handler.entered()) {", "}")
                .find("RQ_NOTIFICATION_CONTINUE"));
  EXPECT_EQ(GoogleString::npos,
            Between(begin, "if (!entry.entered()) {", "}")
                .find("RQ_NOTIFICATION_CONTINUE"));

  const GoogleString send =
      Between(source, "IisHttpModule::OnSendResponse(IN",
              "IisHttpModule::OnAsyncCompletion(");
  const GoogleString send_stop = Between(
      send, "if (!entry.entered()) {", "return RQ_NOTIFICATION_CONTINUE;");
  const size_t uncached = send_stop.find("DisarmResponseCaches(");
  const size_t rewriting =
      send_stop.find("if (innerContext->proxy_fetch() != nullptr");
  const size_t reset = send_stop.find("ResetConnection()");
  ASSERT_NE(GoogleString::npos, uncached);
  ASSERT_NE(GoogleString::npos, rewriting);
  ASSERT_NE(GoogleString::npos, reset);
  EXPECT_LT(uncached, rewriting);
  EXPECT_LT(rewriting, reset);

  const GoogleString async =
      Between(source, "IisHttpModule::OnAsyncCompletion(",
              "void IisHttpModule::log(");
  const GoogleString async_stop = Between(
      async, "if (!entry.entered()) {", "return RQ_NOTIFICATION_CONTINUE;");
  const size_t serving = async_stop.find("HasActiveZeroCopyServe()");
  const size_t async_reset = async_stop.find("ResetConnection()");
  ASSERT_NE(GoogleString::npos, serving);
  ASSERT_NE(GoogleString::npos, async_reset);
  EXPECT_LT(serving, async_reset);
}

// The stop waits for the handlers before it releases any site state, and a
// site state let go of after the stop is not shut down any more.
TEST_F(ModuleEntrySourceTest, TheStopWaitsFirstAndNothingShutsDownAfterIt) {
  const GoogleString factory = Read("iis_module_factory.cpp");
  const GoogleString terminate =
      Between(factory, "IisModuleFactory::Terminate()", "delete this;");
  const size_t wait = terminate.find("StopModuleEntries(");
  const size_t release = terminate.find("current.second->ReleaseRef()");
  ASSERT_NE(GoogleString::npos, wait);
  ASSERT_NE(GoogleString::npos, release);
  EXPECT_LT(wait, release);
  EXPECT_EQ(GoogleString::npos,
            terminate.substr(0, wait).find("EnterCriticalSection"));

  const GoogleString context = Read("iis_process_context.cpp");
  const GoogleString last =
      Between(context, "void IisProcessContext::ReleaseLast(",
              "void IisProcessContext::DrainDeferredReleases()");
  const size_t stopped = last.find("if (module_stopped.load())");
  const size_t post = last.find("->Post(");
  ASSERT_NE(GoogleString::npos, stopped);
  ASSERT_NE(GoogleString::npos, post);
  EXPECT_LT(stopped, post);
  const GoogleString drain =
      Between(context, "void IisProcessContext::DrainDeferredReleases()",
              "void IisProcessContext::Shutdown()");
  const size_t mark = drain.find("module_stopped.store(true)");
  const size_t join = drain.find("StopAndDrain()");
  ASSERT_NE(GoogleString::npos, mark);
  ASSERT_NE(GoogleString::npos, join);
  EXPECT_LT(mark, join);
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// A replaced site state is shut down on the release thread, never on the
// thread that dropped its last reference (it can be one of that state's own
// worker threads) and never under the factory lock. The module sits behind
// the IIS runtime headers, so this reads its source as data.

#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

class IisProcessContextReleasePinTest : public testing::Test {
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

TEST_F(IisProcessContextReleasePinTest, ReleaseRefDoesNotShutDownInline) {
  GoogleString header = Read("iis_process_context.h");
  GoogleString body = Between(header, "void ReleaseRef()", "}");
  EXPECT_NE(GoogleString::npos, body.find("ReleaseLast(this)")) << body;
  EXPECT_EQ(GoogleString::npos, body.find("Shutdown")) << body;
  EXPECT_EQ(GoogleString::npos, body.find("delete")) << body;
}

TEST_F(IisProcessContextReleasePinTest, TheReleaseThreadDoesTheShutdown) {
  GoogleString source = Read("iis_process_context.cpp");
  GoogleString body = Between(source, "IisProcessContext::ReleaseLast(",
                              "IisProcessContext::DrainDeferredReleases()");
  EXPECT_NE(GoogleString::npos, body.find("->Post(")) << body;
  EXPECT_NE(GoogleString::npos, body.find("context->Shutdown();")) << body;
}

TEST_F(IisProcessContextReleasePinTest, TheReplacedContextIsReleasedAfterTheLock) {
  GoogleString source = Read("iis_module_factory.cpp");
  GoogleString body = Between(source, "IisModuleFactory::GetProcessContext(",
                              "IisModuleFactory::GetHttpModule(");
  size_t leave = body.rfind("LeaveCriticalSection(&mycs)");
  size_t release = body.find("old_context->ReleaseRef()");
  ASSERT_NE(GoogleString::npos, leave);
  ASSERT_NE(GoogleString::npos, release);
  EXPECT_LT(leave, release)
      << "the replaced context is released while the factory lock is held";
  EXPECT_EQ(release, body.rfind("old_context->ReleaseRef()"));
}

TEST_F(IisProcessContextReleasePinTest, TerminateSkipsNullSlotsAndDrains) {
  GoogleString source = Read("iis_module_factory.cpp");
  GoogleString body = Between(source, "IisModuleFactory::Terminate()",
                              "delete this;");
  size_t null_check = body.find("current.second != nullptr");
  size_t release = body.find("current.second->ReleaseRef()");
  size_t drain = body.find("IisProcessContext::DrainDeferredReleases()");
  size_t del_cs = body.find("DeleteCriticalSection(&mycs)");
  ASSERT_NE(GoogleString::npos, null_check);
  ASSERT_NE(GoogleString::npos, release);
  ASSERT_NE(GoogleString::npos, drain);
  ASSERT_NE(GoogleString::npos, del_cs);
  EXPECT_LT(null_check, release);
  EXPECT_LT(release, drain);
  EXPECT_LT(drain, del_cs);
}

TEST_F(IisProcessContextReleasePinTest, BackgroundThreadsStopBeforeTheFactoryGoes) {
  GoogleString source = Read("iis_process_context.cpp");
  GoogleString body = Between(source, "void IisProcessContext::Shutdown()",
                              "IisProcessContext::~IisProcessContext()");
  size_t stop = body.find("if (StopBackgroundWork(driver_factory_))");
  size_t del = body.find("delete driver_factory_;");
  size_t otherwise = body.find("else", del);
  size_t shut_down = body.find("driver_factory_->ShutDown();");
  ASSERT_NE(GoogleString::npos, stop) << body;
  ASSERT_NE(GoogleString::npos, del) << body;
  ASSERT_NE(GoogleString::npos, otherwise) << body;
  ASSERT_NE(GoogleString::npos, shut_down) << body;
  EXPECT_LT(stop, del);
  EXPECT_LT(otherwise, shut_down);
  EXPECT_EQ(del, body.rfind("delete driver_factory_;"))
      << "the factory is deleted while a thread may still use it";
}

TEST_F(IisProcessContextReleasePinTest, ASiteStopsItsTicksBeforeItsRefresh) {
  GoogleString source = Read("iis_server_context.cpp");
  GoogleString body =
      Between(source, "bool IisServerContext::StopBackgroundWork(",
              "IisServerContext::~IisServerContext()");
  size_t ticks = body.find("daemon_html_tick_runner_.ShutDownFor(");
  size_t close = body.find("file_purge_fence_->Close();");
  size_t cancel = body.find("->CancelFor(");
  ASSERT_NE(GoogleString::npos, ticks) << body;
  ASSERT_NE(GoogleString::npos, close) << body;
  ASSERT_NE(GoogleString::npos, cancel) << body;
  EXPECT_LT(ticks, close);
  EXPECT_LT(close, cancel);
}

}  // namespace
}  // namespace net_instaweb

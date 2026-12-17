// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The order in which the IIS port hands the response headers to IIS and the
// HTML rewriter to its worker (#430).
//
// The rewriter shares the response headers with the module, and its filters
// edit them from the first parse on. In the send that creates the rewriter,
// IIS sends the headers, so OnSendResponse copies them into IIS
// (CollectHeaders) while the rewriter may already have work queued. The
// module therefore holds the rewriter's worker from right after the rewriter
// is created until the copy is done, and releases it before Done(), after
// which the rewriter may be gone. OnSendResponse sits behind the IIS runtime
// headers, so the order is pinned by reading the port source as data, the
// same idiom as iis_request_stage_pin_test.cc. The behaviour of the hold
// itself is tested in test/pagespeed/automatic/proxy_fetch_test.cc.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Reads a port source file and removes every whitespace byte.
GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  CHECK(!source.empty()) << path;
  GoogleString out;
  for (const char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

// Returns the body of the function whose definition starts with `signature`,
// braces included, or an empty string.
GoogleString FunctionBody(const GoogleString& text,
                          const GoogleString& signature) {
  const size_t at = text.find(signature);
  if (at == GoogleString::npos) {
    return "";
  }
  const size_t open = text.find('{', at);
  int depth = 0;
  for (size_t i = open; i < text.size(); ++i) {
    if (text[i] == '{') {
      ++depth;
    } else if (text[i] == '}' && --depth == 0) {
      return text.substr(open, i + 1 - open);
    }
  }
  return "";
}

int CountOf(const GoogleString& text, const GoogleString& token) {
  int count = 0;
  for (size_t at = text.find(token); at != GoogleString::npos;
       at = text.find(token, at + 1)) {
    ++count;
  }
  return count;
}

const char kCreate[] = "CreateNewProxyFetch(";
const char kArm[] = "html_worker_hold.Arm(f);";
const char kFirstWrite[] = "proxy_fetch()->Write(";
const char kForcedCollect[] =
    "request_context->base_fetch()->CollectHeaders();";
const char kRelease[] = "html_worker_hold.Release();";
const char kHandOff[] = "HandOffToCompletion();";
const char kDone[] =
    "FinishProxyFetchAndLeave<IisInnerRequestContext,ProxyFetch>";
const char kUnheldNote[] = "NoteHtmlHeadersCollectedUnheld();";

class IisHtmlWorkerHoldPinTest : public testing::Test {
 protected:
  void SetUp() override {
    body_ = FunctionBody(ReadStrippedSource("iis_http_module.cpp"),
                         "IisHttpModule::OnSendResponse(");
    ASSERT_FALSE(body_.empty())
        << "OnSendResponse was not found; this pin needs updating";
  }

  size_t Find(const char* token, size_t from = 0) const {
    return body_.find(token, from);
  }

  GoogleString body_;
};

TEST_F(IisHtmlWorkerHoldPinTest, HoldIsArmedBeforeTheFirstWrite) {
  EXPECT_EQ(1, CountOf(body_, kArm));
  const size_t create = Find(kCreate);
  const size_t arm = Find(kArm);
  const size_t first_write = Find(kFirstWrite);
  ASSERT_NE(GoogleString::npos, create);
  ASSERT_NE(GoogleString::npos, arm);
  ASSERT_NE(GoogleString::npos, first_write);
  EXPECT_LT(create, arm) << "the hold is armed before the rewriter exists";
  EXPECT_LT(arm, first_write)
      << "the rewriter gets body bytes before its worker is held";
}

TEST_F(IisHtmlWorkerHoldPinTest, HoldIsReleasedAfterTheCopyBeforeDone) {
  EXPECT_EQ(1, CountOf(body_, kForcedCollect));
  const size_t collect = Find(kForcedCollect);
  ASSERT_NE(GoogleString::npos, collect);
  // The release that follows the copy; the abort path above has its own.
  const size_t release = Find(kRelease, collect);
  ASSERT_NE(GoogleString::npos, release);

  // The final send hands the response over and finishes the rewriter after
  // the release: Done() may free the ProxyFetch the hold points at.
  const size_t hand_off = Find(kHandOff, collect);
  const size_t done = Find(kDone, collect);
  ASSERT_NE(GoogleString::npos, hand_off);
  ASSERT_NE(GoogleString::npos, done);
  EXPECT_LT(release, hand_off);
  EXPECT_LT(release, done);
}

TEST_F(IisHtmlWorkerHoldPinTest, HoldIsClearedBeforeEveryDone) {
  // Done() may free the ProxyFetch, so the hold is cleared, right before the
  // owner release, on every path that calls it: the guard's destructor then
  // never reaches a freed fetch.
  const GoogleString cleared = GoogleString(kRelease) + "iis_owner.Release();";
  EXPECT_LE(2, CountOf(body_, kDone));
  size_t previous_done = 0;
  for (size_t done = Find(kDone); done != GoogleString::npos;
       done = Find(kDone, done + 1)) {
    const size_t clear = body_.rfind(cleared, done);
    ASSERT_NE(GoogleString::npos, clear);
    EXPECT_LE(previous_done, clear);
    previous_done = done;
  }
}

TEST_F(IisHtmlWorkerHoldPinTest, UnheldCopyIsCounted) {
  // In the forced-collect branch, a copy made without the hold (a later send
  // than the one that created the rewriter) is warned about and counted.
  const size_t note = Find(kUnheldNote);
  const size_t collect = Find(kForcedCollect);
  ASSERT_NE(GoogleString::npos, note);
  EXPECT_LT(Find("html_worker_hold.armed()"), note);
  EXPECT_LT(note, collect);
}

}  // namespace
}  // namespace net_instaweb

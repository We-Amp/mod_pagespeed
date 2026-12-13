// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Every serve reason name the HTML cache engine assigns or counts as a
// literal has a row in daemon_markdown_reasons.h, so a new name cannot reach
// the unconditional Markdown counters unmapped.  Reads the engine's source:
// a reason assigned on a path no unit test drives would otherwise go unseen.
// Operator messages (text with spaces) are not reason names and are skipped.

#include <regex>
#include <set>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_markdown_reasons.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

TEST(DaemonMarkdownReasonsSourceTest, EveryEngineReasonLiteralHasARow) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/system/daemon_html_engine.cc");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;

  // `reason = "name"`, `CountFallThrough("name")` and the like.
  const std::regex literal(
      R"((?:reason\s*=\s*|FallThrough\(\s*(?:[a-z_.>-]+,\s*)?)\"([a-z0-9_]+)\")");
  std::set<GoogleString> names;
  for (std::sregex_iterator it(source.begin(), source.end(), literal), end;
       it != end; ++it) {
    names.insert((*it)[1].str());
  }
  // The scan finds the names it must (a pattern that matches nothing would
  // pass vacuously).
  EXPECT_EQ(1u, names.count("url_disagree"));
  EXPECT_EQ(1u, names.count("sidecar_unpaired"));
  EXPECT_EQ(1u, names.count("other"));
  for (const GoogleString& name : names) {
    EXPECT_NE(nullptr, DaemonMarkdownReasonFor(name.c_str()))
        << "the engine assigns the reason \"" << name
        << "\", which has no row in daemon_markdown_reasons.h";
  }
}

}  // namespace
}  // namespace net_instaweb

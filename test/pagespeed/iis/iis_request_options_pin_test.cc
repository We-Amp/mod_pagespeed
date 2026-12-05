// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The IIS port merges a request's own options (query parameters, request
// headers, cookies) over the site's configuration through the merge that
// keeps a configured off or unplugged state.  The call site sits behind the
// IIS runtime headers, so it is pinned by reading the port source as data,
// the same idiom as iis_request_stage_pin_test.cc.  The merge itself is
// tested in rewrite_options_test.cc.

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

TEST(IisRequestOptionsPinTest, RequestOptionsKeepTheConfiguredOffState) {
  const GoogleString body = FunctionBody(ReadStrippedSource("iis_misc.cpp"),
                                         "booldetermine_options(");
  ASSERT_FALSE(body.empty());
  // The site's configuration is resolved first, and the request's options
  // are merged over it after.
  const size_t config = body.find("cf->GetConfig(");
  ASSERT_NE(GoogleString::npos, config);
  const size_t merge =
      body.find("(*options)->MergeRequestOptions(*request_options);");
  ASSERT_NE(GoogleString::npos, merge);
  EXPECT_LT(config, merge);
  EXPECT_EQ(GoogleString::npos, body.find("Merge(*request_options)"));
}

}  // namespace
}  // namespace net_instaweb

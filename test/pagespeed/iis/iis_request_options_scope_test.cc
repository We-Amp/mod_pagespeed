// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// What a request may change on IIS follows the options of the request's own
// site and match blocks (hostname:, path:), as on the other ports: a match
// block can turn AllowAllRequestOptions, RequestOptionOverride and
// AllowOptionsToBeSetByCookies on or off for its part of the site.
//
// determine_options sits behind the IIS runtime headers, so the order of its
// steps is pinned by reading the port source as data, the idiom of
// iis_request_stage_pin_test.cc: the request's options are resolved from the
// configuration first, and the request options are read with them.  The
// effect on a real IIS is checked by system/test_request_options_default.py,
// whose rig turns the setting off in a path block under a site-wide on.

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

// Reads a port source file, drops // comments and removes every whitespace
// byte.
GoogleString ReadStrippedSource(const GoogleString& file_name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = RunfilePath(StrCat("pagespeed/iis/", file_name));
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  CHECK(!source.empty()) << path;
  GoogleString out;
  bool in_comment = false;
  for (size_t i = 0; i < source.size(); ++i) {
    const char c = source[i];
    if (in_comment) {
      in_comment = (c != '\n');
      continue;
    }
    if (c == '/' && i + 1 < source.size() && source[i + 1] == '/') {
      in_comment = true;
      continue;
    }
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

class IisRequestOptionsScopeTest : public testing::Test {
 protected:
  void SetUp() override {
    body_ = FunctionBody(ReadStrippedSource("iis_misc.cpp"),
                         "booldetermine_options(");
    ASSERT_FALSE(body_.empty())
        << "determine_options was not found; this pin needs updating";
  }

  GoogleString body_;
};

TEST_F(IisRequestOptionsScopeTest, RequestOptionsAreReadOnce) {
  EXPECT_EQ(1, CountOf(body_, "ps_determine_request_options("));
}

TEST_F(IisRequestOptionsScopeTest, RequestOptionsAreReadWithTheMatchBlocks) {
  // The request options are read with the request's resolved options, not
  // with the site's top-level options (nullptr).
  EXPECT_EQ(1, CountOf(body_, "ps_determine_request_options(ctx,*options,"));
  EXPECT_EQ(0, CountOf(body_, "ps_determine_request_options(ctx,nullptr,"));
}

TEST_F(IisRequestOptionsScopeTest, MatchBlocksAreResolvedFirst) {
  const size_t scan = body_.find("ps_determine_request_options(");
  ASSERT_NE(GoogleString::npos, scan);
  const size_t resolve = body_.find("cf->GetConfig(");
  ASSERT_NE(GoogleString::npos, resolve);
  EXPECT_LT(resolve, scan);
  // Both branches give the request its options before the scan.
  const size_t last_clone = body_.rfind("*options=global_options->Clone();");
  ASSERT_NE(GoogleString::npos, last_clone);
  EXPECT_LT(last_clone, scan);
}

TEST_F(IisRequestOptionsScopeTest, RequestOptionsAreMergedAfterTheScan) {
  const size_t scan = body_.find("ps_determine_request_options(");
  const size_t merge =
      body_.find("(*options)->MergeRequestOptions(*request_options);");
  ASSERT_NE(GoogleString::npos, scan);
  ASSERT_NE(GoogleString::npos, merge);
  EXPECT_LT(scan, merge);
}

}  // namespace
}  // namespace net_instaweb

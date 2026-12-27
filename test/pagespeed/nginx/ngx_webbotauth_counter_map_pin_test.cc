// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Source pin: on nginx the Web Bot Auth counter follows the configured file
// path over a reload.
//
// The mapping itself is the shared WebBotAuthService::MapCounterFile, tested
// in webbotauth_service_test (CounterMappingFollowsThePath). nginx cannot be
// linked into a unit test (see the comment at the top of BUILD), so this
// reads the source of the glue: it goes through the shared function, it never
// unmaps a mapping it replaces, and the worker user is given the file only
// when the file was mapped. Comments and whitespace are stripped first, so
// a comment that names a pinned token does not count.

#include <cctype>

#include "base/logging.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// The source without comments and without whitespace. String and character
// literals are kept as they are, so a "//" inside one is not taken for a
// comment.
GoogleString ReadStrippedSource(const GoogleString& relative_path) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString source;
  const GoogleString path = StrCat(GTestSrcDir(), "/", relative_path);
  CHECK(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  CHECK(!source.empty()) << path;
  GoogleString out;
  const size_t n = source.size();
  for (size_t i = 0; i < n; ++i) {
    const char c = source[i];
    if (c == '"' || c == '\'') {
      // A literal: copy up to its closing quote, escapes included.
      out.push_back(c);
      for (++i; i < n && source[i] != c; ++i) {
        out.push_back(source[i]);
        if (source[i] == '\\' && i + 1 < n) {
          out.push_back(source[++i]);
        }
      }
      if (i < n) out.push_back(c);
    } else if (c == '/' && i + 1 < n && source[i + 1] == '/') {
      while (i < n && source[i] != '\n') ++i;
    } else if (c == '/' && i + 1 < n && source[i + 1] == '*') {
      const size_t end = source.find("*/", i + 2);
      i = end == GoogleString::npos ? n : end + 1;
    } else if (!isspace(static_cast<unsigned char>(c))) {
      out.push_back(c);
    }
  }
  return out;
}

// Returns the body of the function whose definition starts with `def`, or ""
// if it was renamed. Counts braces only.
GoogleString FunctionBody(const GoogleString& cc, const char* def) {
  const size_t fn = cc.find(def);
  if (fn == GoogleString::npos) {
    return "";
  }
  const size_t open = cc.find('{', fn);
  int depth = 0;
  for (size_t i = open; i < cc.size(); ++i) {
    if (cc[i] == '{') {
      ++depth;
    } else if (cc[i] == '}' && --depth == 0) {
      return cc.substr(open, i - open);
    }
  }
  return "";
}

TEST(NgxWebBotAuthCounterMapPinTest, MappingGoesThroughTheSharedFunction) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_webbotauth_handler.cc");
  const GoogleString body =
      FunctionBody(cc, "boolps_webbotauth_counter_map(constGoogleString&path)");
  ASSERT_FALSE(body.empty())
      << "ps_webbotauth_counter_map was renamed or no longer returns bool";
  // The shared function compares the path with the one that is mapped, so a
  // reload that changed the path maps the new file. The replaced mapping
  // stays: this may be the serving process.
  EXPECT_NE(GoogleString::npos,
            body.find("WebBotAuthService::MapCounterFile(path,"
                      "WebBotAuthService::ReplacedCounterMapping::"
                      "kLeaveMapped)"))
      << "the counter file is no longer mapped through the shared function, "
         "or a replaced mapping is no longer left mapped";
  // No shortcut that keeps whatever is mapped, and no mapping or unmapping
  // of its own.
  EXPECT_EQ(GoogleString::npos, body.find("counter_store()"));
  EXPECT_EQ(GoogleString::npos, body.find("SetCounterStore"));
  EXPECT_EQ(GoogleString::npos, body.find("OpenOrCreateWebBotAuthCounter"));
  EXPECT_EQ(GoogleString::npos, cc.find("CloseWebBotAuthCounter"));
  EXPECT_EQ(GoogleString::npos, cc.find("kUnmap"));
}

TEST(NgxWebBotAuthCounterMapPinTest, OwnerIsSetOnlyOnAMappedFile) {
  const GoogleString cc =
      ReadStrippedSource("pagespeed/nginx/ngx_pagespeed.cc");
  const GoogleString body =
      FunctionBody(cc, "ngx_int_tps_init_module(ngx_cycle_t*cycle)");
  ASSERT_FALSE(body.empty()) << "ps_init_module was renamed";
  // One call, and its result gates giving the file to the worker user.
  const char kCall[] = "ps_webbotauth_counter_map(counter_path)";
  const size_t call = body.find(kCall);
  ASSERT_NE(GoogleString::npos, call);
  EXPECT_EQ(GoogleString::npos, body.find(kCall, call + 1));
  const size_t gated = body.find(
      "if(ps_webbotauth_counter_map(counter_path)&&geteuid()==0&&");
  ASSERT_NE(GoogleString::npos, gated)
      << "the result of mapping the counter file no longer gates the owner "
         "change";
  const size_t owner = body.find("SetOwnerThroughDescriptor(counter_path,");
  ASSERT_NE(GoogleString::npos, owner);
  EXPECT_LT(gated, owner);
}

}  // namespace
}  // namespace net_instaweb

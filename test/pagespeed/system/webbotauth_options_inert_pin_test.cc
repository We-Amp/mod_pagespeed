// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The WebBotAuth* options are shared system options, parsed on every port,
// but only nginx acts on them so far. On Apache and IIS they must stay
// inert: no source in those ports reads them, and their factories keep the
// default SupportsWebBotAuth() of false, so SystemRewriteDriverFactory logs
// the "not active on this server type" notice instead. nginx, the one port
// that verifies signatures, must report true.
//
// Neither httpd nor the IIS runtime can be linked into a unit test, so this
// reads the port sources as text, the same idiom as the other source pins
// (test/pagespeed/apache/daemon_seam_test.cc). Envoy sources cannot be
// loaded by this Linux-only build; its parse test lives in
// test/pagespeed/envoy/envoy_vhost_config_test.cc.

#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Text that reading or enabling the options in a port would need: an
// accessor or member (web_bot_auth...), the factory override, or the
// helper the shared code uses.
const char* const kWebBotAuthReaders[] = {
    "web_bot_auth",
    "SupportsWebBotAuth",
    "AnyWebBotAuthOptionSet",
};

bool IsSource(const GoogleString& path) {
  return StringCaseEndsWith(path, ".cc") || StringCaseEndsWith(path, ".cpp") ||
         StringCaseEndsWith(path, ".h");
}

// Scans every source of a port directory; returns how many it read.
int ExpectNoReaderIn(const char* port_dir) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString dir = StrCat(GTestSrcDir(), "/", port_dir);
  StringVector files;
  EXPECT_TRUE(file_system.ListContents(dir, &files, &handler)) << dir;
  int scanned = 0;
  for (const GoogleString& path : files) {
    if (!IsSource(path)) {
      continue;
    }
    GoogleString source;
    EXPECT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
    ++scanned;
    for (const char* reader : kWebBotAuthReaders) {
      EXPECT_EQ(GoogleString::npos, source.find(reader))
          << path << " mentions " << reader
          << ": this port does not act on the WebBotAuth* options yet. "
             "Wiring it up is its own change; update this pin with it.";
    }
  }
  return scanned;
}

TEST(WebBotAuthOptionsInertPinTest, ApacheDoesNotReadTheOptions) {
  EXPECT_GT(ExpectNoReaderIn("pagespeed/apache"), 20)
      << "too few Apache sources scanned; is the data dependency missing?";
}

TEST(WebBotAuthOptionsInertPinTest, IisDoesNotReadTheOptions) {
  EXPECT_GT(ExpectNoReaderIn("pagespeed/iis"), 20)
      << "too few IIS sources scanned; is the data dependency missing?";
}

TEST(WebBotAuthOptionsInertPinTest, NginxReportsSupport) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString path =
      StrCat(GTestSrcDir(), "/pagespeed/nginx/ngx_rewrite_driver_factory.h");
  GoogleString source;
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  EXPECT_NE(GoogleString::npos,
            source.find("bool SupportsWebBotAuth() const override { return "
                        "true; }"))
      << "nginx verifies Web Bot Auth signatures and must not log the "
         "inert-options notice";
}

}  // namespace
}  // namespace net_instaweb

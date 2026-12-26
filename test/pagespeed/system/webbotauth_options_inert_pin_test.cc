// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// The WebBotAuth* options are shared system options, parsed on every port,
// but only nginx and Apache act on them so far. On IIS and Envoy they must
// stay inert: no source in those ports reads them or uses the Web Bot Auth
// service, and their factories keep the default SupportsWebBotAuth() of
// false, so SystemRewriteDriverFactory logs the "not active on this server
// type" notice instead. The shared code in pagespeed/system reads them only
// where it defines them, logs that notice, or builds the service, and builds
// the service only for a factory that SupportsWebBotAuth(). nginx and
// Apache, the ports that verify signatures, must report true; Apache reads
// the options only in its adapter and where it hands the adapter the
// service.
//
// Neither httpd nor the IIS runtime can be linked into a unit test, so this
// reads the sources as text, the same idiom as the other source pins
// (test/pagespeed/apache/daemon_seam_test.cc). Only the Envoy filter build
// can load the Envoy sources, so test/pagespeed/envoy builds this file again
// with WEBBOTAUTH_INERT_PIN_ENVOY defined, for the Envoy check alone.

#include <cctype>
#include <regex>

#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Text that reading or enabling the options in a port would need: an
// accessor or member (web_bot_auth...), the factory override, the helper
// the shared code uses, or the service.
const char* const kWebBotAuthReaders[] = {
    "web_bot_auth",
    "SupportsWebBotAuth",
    "AnyWebBotAuthOptionSet",
    "WebBotAuthService",
};

bool IsSource(const GoogleString& path) {
  return StringCaseEndsWith(path, ".cc") || StringCaseEndsWith(path, ".cpp") ||
         StringCaseEndsWith(path, ".h");
}

[[maybe_unused]] GoogleString BaseName(const GoogleString& path) {
  const GoogleString::size_type slash = path.rfind('/');
  return slash == GoogleString::npos ? path : path.substr(slash + 1);
}

// Calls `fn(path, source)` for every source of a directory; returns how many
// it read.
template <typename Fn>
int ForEachSource(const char* dir_name, Fn fn) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString dir = StrCat(GTestSrcDir(), "/", dir_name);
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
    fn(path, source);
  }
  return scanned;
}

// Scans every source of a port directory; returns how many it read.
int ExpectNoReaderIn(const char* port_dir) {
  return ForEachSource(
      port_dir, [](const GoogleString& path, const GoogleString& source) {
        for (const char* reader : kWebBotAuthReaders) {
          EXPECT_EQ(GoogleString::npos, source.find(reader))
              << path << " mentions " << reader
              << ": this port does not act on the WebBotAuth* options yet. "
                 "Wiring it up is its own change; update this pin with it.";
        }
      });
}

#ifdef WEBBOTAUTH_INERT_PIN_ENVOY

TEST(WebBotAuthOptionsInertPinTest, EnvoyDoesNotReadTheOptions) {
  EXPECT_GT(ExpectNoReaderIn("pagespeed/envoy"), 20)
      << "too few Envoy sources scanned; is the data dependency missing?";
}

#else  // WEBBOTAUTH_INERT_PIN_ENVOY

GoogleString ReadSource(const char* relative_path) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  const GoogleString path = StrCat(GTestSrcDir(), "/", relative_path);
  GoogleString source;
  EXPECT_TRUE(file_system.ReadFile(path.c_str(), &source, &handler)) << path;
  return source;
}

// `source` without any whitespace, so a pin survives reformatting.
GoogleString Stripped(const GoogleString& source) {
  GoogleString out;
  for (char c : source) {
    if (!isspace(static_cast<unsigned char>(c))) out += c;
  }
  return out;
}

// `source` with every run of whitespace made one space.
GoogleString SingleSpaced(const GoogleString& source) {
  GoogleString out;
  bool space = false;
  for (char c : source) {
    if (isspace(static_cast<unsigned char>(c))) {
      space = true;
      continue;
    }
    if (space && !out.empty()) out += ' ';
    space = false;
    out += c;
  }
  return out;
}

// Any way of building a WebBotAuthService: a factory function, new
// (placement new too), a temporary, or a named object.
const std::regex& ServiceConstruction() {
  static const std::regex* const pattern = new std::regex(
      "(make_unique|make_shared|allocate_shared) ?< ?(const )?"
      "WebBotAuthService ?>"
      "|\\bnew ?(\\([^)]*\\) ?)?(const )?WebBotAuthService\\b"
      "|(^|[^A-Za-z0-9_:>*&]) ?WebBotAuthService ?[({]"
      "|\\bWebBotAuthService [A-Za-z_][A-Za-z0-9_]* ?[({]");
  return *pattern;
}

// Apache reads the options and uses the service only in its adapter and in
// the places that hand the adapter the service or the verdict.
TEST(WebBotAuthOptionsInertPinTest, ApacheReadsThemInItsAdapterOnly) {
  const char* const kAllowed[] = {
      "apache_webbotauth.h",
      "apache_webbotauth.cc",
      "apache_rewrite_driver_factory.h",
      "apache_rewrite_driver_factory.cc",
      "apache_daemon_html.cc",
      "mod_instaweb.cc",
      "instaweb_handler.cc",
  };
  const int scanned = ForEachSource(
      "pagespeed/apache",
      [&kAllowed](const GoogleString& path, const GoogleString& source) {
        const GoogleString base = BaseName(path);
        for (const char* allowed : kAllowed) {
          if (base == allowed) return;
        }
        for (const char* reader : kWebBotAuthReaders) {
          EXPECT_EQ(GoogleString::npos, source.find(reader))
              << path << " mentions " << reader
              << ": Apache acts on the WebBotAuth* options only through "
                 "apache_webbotauth.h. Update this pin with the change.";
        }
      });
  EXPECT_GT(scanned, 20)
      << "too few Apache sources scanned; is the data dependency missing?";
}

TEST(WebBotAuthOptionsInertPinTest, ApacheReportsSupport) {
  const GoogleString source =
      ReadSource("pagespeed/apache/apache_rewrite_driver_factory.h");
  EXPECT_NE(GoogleString::npos,
            Stripped(source).find(
                "boolSupportsWebBotAuth()constoverride{returntrue;}"))
      << "Apache verifies Web Bot Auth signatures and must not log the "
         "inert-options notice";
}

TEST(WebBotAuthOptionsInertPinTest, IisDoesNotReadTheOptions) {
  EXPECT_GT(ExpectNoReaderIn("pagespeed/iis"), 20)
      << "too few IIS sources scanned; is the data dependency missing?";
}

// The shared code mentions the options only where they are defined, where
// the notice for a server type without support is logged, and where the
// service is built or lives. key_directory_fetch.cc only names the statistic
// of key-directory fetches turned off; it reads no option. admin_site.cc only
// reports the service's signer counts, through the service the server context
// holds (null where the server type has no support); it reads no option.
TEST(WebBotAuthOptionsInertPinTest, SharedCodeReadsThemInKnownPlacesOnly) {
  const char* const kAllowed[] = {
      "system_rewrite_options.h",
      "system_rewrite_options.cc",
      "system_rewrite_driver_factory.h",
      "system_rewrite_driver_factory.cc",
      "system_server_context.h",
      "system_server_context.cc",
      "webbotauth_service.h",
      "webbotauth_service.cc",
      "key_directory_fetch.cc",
      "admin_site.cc",
  };
  const int scanned = ForEachSource(
      "pagespeed/system",
      [&kAllowed](const GoogleString& path, const GoogleString& source) {
        const GoogleString base = BaseName(path);
        for (const char* allowed : kAllowed) {
          if (base == allowed) return;
        }
        for (const char* reader : kWebBotAuthReaders) {
          EXPECT_EQ(GoogleString::npos, source.find(reader))
              << path << " mentions " << reader
              << ": shared code may act on the WebBotAuth* options only "
                 "through the Web Bot Auth service, which is built for a "
                 "server type that SupportsWebBotAuth(). Update this pin "
                 "with the change.";
        }
      });
  EXPECT_GT(scanned, 50)
      << "too few shared sources scanned; is the data dependency missing?";
}

// The service is built in one place, and only for a factory that supports
// Web Bot Auth; every other option read in the server context sits under
// that same test.
TEST(WebBotAuthOptionsInertPinTest, SharedCodeBuildsTheServiceWhenSupported) {
  const GoogleString src =
      Stripped(ReadSource("pagespeed/system/system_server_context.cc"));
  const char kGate[] =
      "if(factory->SupportsWebBotAuth()&&system_options->web_bot_auth()){";
  const GoogleString::size_type gate = src.find(kGate);
  ASSERT_NE(GoogleString::npos, gate);
  EXPECT_EQ(GoogleString::npos, src.find(kGate, gate + 1));
  const char kBuild[] = "std::make_unique<constWebBotAuthService>(";
  const GoogleString::size_type build = src.find(kBuild);
  ASSERT_NE(GoogleString::npos, build);
  EXPECT_EQ(GoogleString::npos, src.find(kBuild, build + 1));
  // The build, and every web_bot_auth read, sit inside the gate's block.
  const GoogleString::size_type block_end = src.find('}', build);
  ASSERT_NE(GoogleString::npos, block_end);
  EXPECT_LT(gate, build);
  for (GoogleString::size_type at = src.find("web_bot_auth");
       at != GoogleString::npos; at = src.find("web_bot_auth", at + 1)) {
    if (src.compare(at, sizeof("web_bot_auth_service") - 1,
                    "web_bot_auth_service") == 0) {
      continue;  // the member that holds the service
    }
    EXPECT_GT(at, gate) << "a WebBotAuth* option read outside the gate";
    EXPECT_LT(at, block_end) << "a WebBotAuth* option read outside the gate";
  }
  // Nothing else in the shared code builds one, in any form: a factory
  // function, new, a temporary or an object of its own. The service's own
  // files declare and define it and are not scanned.
  const std::regex& construction = ServiceConstruction();
  int constructions = 0;
  ForEachSource("pagespeed/system", [&](const GoogleString& path,
                                        const GoogleString& source) {
    const GoogleString base = BaseName(path);
    if (base == "webbotauth_service.h" || base == "webbotauth_service.cc") {
      return;
    }
    const GoogleString spaced = SingleSpaced(source);
    for (auto it =
             std::sregex_iterator(spaced.begin(), spaced.end(), construction);
         it != std::sregex_iterator(); ++it) {
      ++constructions;
      EXPECT_EQ("system_server_context.cc", base)
          << path << " builds a WebBotAuthService: " << it->str();
    }
  });
  EXPECT_EQ(1, constructions);
}

// The construction pattern above catches the forms it is meant to.
TEST(WebBotAuthOptionsInertPinTest, ConstructionPatternCatchesEveryForm) {
  const std::regex& construction = ServiceConstruction();
  for (const char* built : {
           "std::make_unique<WebBotAuthService>(config, fs)",
           "std::make_shared<const WebBotAuthService>(config)",
           "std::allocate_shared<WebBotAuthService>(alloc, config)",
           "p = new WebBotAuthService(config);",
           "p = new (buffer) WebBotAuthService(config);",
           "return WebBotAuthService(config);",
           "auto s = WebBotAuthService{config};",
           "WebBotAuthService service(config, fs);",
           "static const WebBotAuthService kService{config};",
       }) {
    EXPECT_TRUE(std::regex_search(SingleSpaced(built), construction)) << built;
  }
  for (const char* used : {
           "const WebBotAuthService* service = sc->web_bot_auth_service();",
           "std::unique_ptr<const WebBotAuthService> web_bot_auth_service_;",
           "WebBotAuthService::InitStats(statistics);",
           "WebBotAuthServiceConfig config;",
           "const WebBotAuthService& service",
       }) {
    EXPECT_FALSE(std::regex_search(SingleSpaced(used), construction)) << used;
  }
}

TEST(WebBotAuthOptionsInertPinTest, NginxReportsSupport) {
  const GoogleString source =
      ReadSource("pagespeed/nginx/ngx_rewrite_driver_factory.h");
  EXPECT_NE(GoogleString::npos,
            source.find("bool SupportsWebBotAuth() const override { return "
                        "true; }"))
      << "nginx verifies Web Bot Auth signatures and must not log the "
         "inert-options notice";
}

#endif  // WEBBOTAUTH_INERT_PIN_ENVOY

}  // namespace
}  // namespace net_instaweb

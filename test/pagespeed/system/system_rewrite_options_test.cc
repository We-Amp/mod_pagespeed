/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 * 
 *   http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include "pagespeed/system/system_rewrite_options.h"

#include <functional>
#include <memory>

#include "pagespeed/kernel/base/google_message_handler.h"
#include "pagespeed/kernel/base/keyword_mask.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/system/operator_policy.h"
#include "test/net/instaweb/rewriter/rewrite_options_test_base.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {

class SystemRewriteOptionsTest
    : public RewriteOptionsTestBase<SystemRewriteOptions> {
 protected:
  SystemRewriteOptionsTest() : options_("test", &thread_system_) {}

  // Helper for testing options consisting of single integer. Validates that
  // setting an option with option_name changes return value of getter and that
  // errors are reported on incorrect values.
  void TestIntOption(const char* option_name,
                     const std::function<int(SystemRewriteOptions*)>& getter) {
    GoogleString msg;
    RewriteOptions::OptionSettingResult result =
        options_.ParseAndSetOptionFromName1(option_name, "1234", &msg,
                                            &handler_);
    EXPECT_EQ(result, RewriteOptions::kOptionOk);
    EXPECT_EQ(1234, getter(&options_));
    EXPECT_EQ("", msg);

    result =
        options_.ParseAndSetOptionFromName1(option_name, "1a", &msg, &handler_);
    EXPECT_EQ(result, RewriteOptions::kOptionValueInvalid);
    EXPECT_EQ(1234, getter(&options_));
    EXPECT_NE("", msg);
  }

  void TestExternalCacheSingleOption(
      const char* option_name,
      const std::function<ExternalServerSpec(SystemRewriteOptions*)>& getter,
      int default_port) {
    EXPECT_TRUE(getter(&options_).empty());

    GoogleString msg;
    {
      auto result = options_.ParseAndSetOptionFromName1(
          option_name, "host1:1234", &msg, &handler_);
      EXPECT_EQ(result, RewriteOptions::kOptionOk);
      EXPECT_EQ(msg, "");
      const ExternalServerSpec& spec = getter(&options_);
      EXPECT_EQ("host1", spec.host);
      EXPECT_EQ(1234, spec.port);
    }

    {
      auto result = options_.ParseAndSetOptionFromName1(
          option_name, "host5:port", &msg, &handler_);
      EXPECT_EQ(result, RewriteOptions::kOptionValueInvalid);
      EXPECT_NE(msg, "");
      const ExternalServerSpec& spec = getter(&options_);
      // No data was overwritten
      EXPECT_EQ("host1", spec.host);
      EXPECT_EQ(1234, spec.port);
    }
  }

  void TestExternalCacheMultipleOption(
      const char* option_name,
      const std::function<ExternalClusterSpec(SystemRewriteOptions*)>& getter,
      int default_port) {
    EXPECT_TRUE(getter(&options_).empty());
    EXPECT_EQ(0, getter(&options_).servers.size());

    GoogleString msg;
    {
      auto result = options_.ParseAndSetOptionFromName1(
          option_name, "host1:1234,host2,host3:4567", &msg, &handler_);
      EXPECT_EQ(result, RewriteOptions::kOptionOk);
      EXPECT_EQ(msg, "");
      const ExternalClusterSpec& spec = getter(&options_);
      ASSERT_EQ(3, spec.servers.size());
      EXPECT_EQ("host1", spec.servers[0].host);
      EXPECT_EQ(1234, spec.servers[0].port);
      EXPECT_EQ("host2", spec.servers[1].host);
      EXPECT_EQ(default_port, spec.servers[1].port);
      EXPECT_EQ("host3", spec.servers[2].host);
      EXPECT_EQ(4567, spec.servers[2].port);
    }

    {
      auto result = options_.ParseAndSetOptionFromName1(
          option_name, "host4,host5:port", &msg, &handler_);
      EXPECT_EQ(result, RewriteOptions::kOptionValueInvalid);
      EXPECT_NE(msg, "");
      const ExternalClusterSpec& spec = getter(&options_);
      // No data was overwritten
      ASSERT_EQ(3, spec.servers.size());
      EXPECT_EQ("host1", spec.servers[0].host);
      EXPECT_EQ(1234, spec.servers[0].port);
      EXPECT_EQ("host2", spec.servers[1].host);
      EXPECT_EQ(default_port, spec.servers[1].port);
      EXPECT_EQ("host3", spec.servers[2].host);
      EXPECT_EQ(4567, spec.servers[2].port);
    }
  }

  NullThreadSystem thread_system_;
  GoogleMessageHandler handler_;
  SystemRewriteOptions options_;
};

// The default size limit of the statistics log. A full log keeps at least half
// of it, which at one sample of about 5 KB every 10 minutes has to cover a day.
TEST_F(SystemRewriteOptionsTest, StatisticsLoggingDefaults) {
  EXPECT_EQ(2048, options_.statistics_logging_max_file_size_kb());
  EXPECT_EQ(10 * 60 * 1000, options_.statistics_logging_interval_ms());
}

TEST_F(SystemRewriteOptionsTest, StaticAssetCdn) {
  // Check parsing.
  EXPECT_FALSE(options_.has_static_assets_to_cdn());

  GoogleString msg;
  RewriteOptions::OptionSettingResult result =
      options_.ParseAndSetOptionFromName1(SystemRewriteOptions::kStaticAssetCDN,
                                          "foo.com", &msg, &handler_);
  EXPECT_EQ(result, RewriteOptions::kOptionValueInvalid);
  EXPECT_EQ(
      "Cannot set option StaticAssetCDN to foo.com. "
      "Not enough arguments.",
      msg);
  EXPECT_FALSE(options_.has_static_assets_to_cdn());

  // ParseAndSetOptionFromName1 *appends* to msg, so reset it between calls to
  // assert on just this call's message.
  msg.clear();
  result = options_.ParseAndSetOptionFromName1(
      SystemRewriteOptions::kStaticAssetCDN, "foo.com, Weird", &msg, &handler_);
  EXPECT_EQ(result, RewriteOptions::kOptionValueInvalid);
  EXPECT_EQ(
      "Cannot set option StaticAssetCDN to foo.com, Weird. "
      "Invalid static asset label: Weird",
      msg);
  EXPECT_FALSE(options_.has_static_assets_to_cdn());

  msg.clear();
  result = options_.ParseAndSetOptionFromName1(
      SystemRewriteOptions::kStaticAssetCDN,
      "//foo.com, ADD_INSTRUMENTATION_JS, BLANK_GIF", &msg, &handler_);
  EXPECT_EQ(result, RewriteOptions::kOptionOk) << msg;
  EXPECT_TRUE(options_.has_static_assets_to_cdn());
  EXPECT_EQ("//foo.com", options_.static_assets_cdn_base());
  const SystemRewriteOptions::StaticAssetSet& assets =
      options_.static_assets_to_cdn();
  EXPECT_EQ(2, assets.size());
  EXPECT_TRUE(assets.find(StaticAssetEnum::ADD_INSTRUMENTATION_JS) !=
              assets.end());
  EXPECT_TRUE(assets.find(StaticAssetEnum::BLANK_GIF) != assets.end());

  // Check conversion into proto.
  StaticAssetConfig proto_conf;
  options_.FillInStaticAssetCDNConf(&proto_conf);
  ASSERT_EQ(2, proto_conf.asset_size());
  const StaticAssetConfig::Asset& a1 = proto_conf.asset(0);
  EXPECT_EQ(StaticAssetEnum::ADD_INSTRUMENTATION_JS, a1.role());
  EXPECT_EQ("add_instrumentation.js", a1.name());
  EXPECT_EQ("opt", a1.opt_hash());
  EXPECT_EQ("dbg", a1.debug_hash());

  const StaticAssetConfig::Asset& a2 = proto_conf.asset(1);
  EXPECT_EQ(StaticAssetEnum::BLANK_GIF, a2.role());
  EXPECT_EQ("blank.gif", a2.name());
  EXPECT_EQ("opt", a2.opt_hash());
  EXPECT_EQ("dbg", a2.debug_hash());

  // Test merging.

  // Merge of something w/o these options.
  std::unique_ptr<SystemRewriteOptions> options2(
      new SystemRewriteOptions(&thread_system_));
  options_.Merge(*options2);

  EXPECT_TRUE(options_.has_static_assets_to_cdn());
  EXPECT_EQ("//foo.com", options_.static_assets_cdn_base());

  const SystemRewriteOptions::StaticAssetSet& assets2 =
      options_.static_assets_to_cdn();
  EXPECT_EQ(2, assets2.size());
  EXPECT_TRUE(assets2.find(StaticAssetEnum::ADD_INSTRUMENTATION_JS) !=
              assets2.end());
  EXPECT_TRUE(assets2.find(StaticAssetEnum::BLANK_GIF) != assets2.end());

  // Merge of something with the same path --- overwrites both.
  std::unique_ptr<SystemRewriteOptions> options3(
      new SystemRewriteOptions(&thread_system_));
  result = options3->ParseAndSetOptionFromName1(
      SystemRewriteOptions::kStaticAssetCDN,
      "//foo.com, BLANK_GIF, MOBILIZE_JS", &msg, &handler_);
  ASSERT_EQ(result, RewriteOptions::kOptionOk) << msg;

  options_.Merge(*options3);
  EXPECT_TRUE(options_.has_static_assets_to_cdn());
  EXPECT_EQ("//foo.com", options_.static_assets_cdn_base());
  const SystemRewriteOptions::StaticAssetSet& assets3 =
      options_.static_assets_to_cdn();
  EXPECT_EQ(2, assets3.size());
  EXPECT_TRUE(assets3.find(StaticAssetEnum::BLANK_GIF) != assets3.end());
  EXPECT_TRUE(assets3.find(StaticAssetEnum::MOBILIZE_JS) != assets3.end());

  // Merge of something with different path --- overwrites as well.
  std::unique_ptr<SystemRewriteOptions> options4(
      new SystemRewriteOptions(&thread_system_));
  result = options4->ParseAndSetOptionFromName1(
      SystemRewriteOptions::kStaticAssetCDN, "//bar.com, MOBILIZE_JS", &msg,
      &handler_);
  ASSERT_EQ(result, RewriteOptions::kOptionOk) << msg;

  options_.Merge(*options4);
  EXPECT_TRUE(options_.has_static_assets_to_cdn());
  EXPECT_EQ("//bar.com", options_.static_assets_cdn_base());
  const SystemRewriteOptions::StaticAssetSet& assets4 =
      options_.static_assets_to_cdn();
  EXPECT_EQ(1, assets4.size());
  EXPECT_TRUE(assets4.find(StaticAssetEnum::MOBILIZE_JS) != assets4.end());
}

// The experimental gRPC central controller was removed. Its three options are
// deprecated no-ops: they still parse (old configs must not error), accept any
// value without validation, and log a deprecation warning when set.
TEST_F(SystemRewriteOptionsTest, CentralControllerPortDeprecatedNoOp) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  EXPECT_EQ(
      options_.ParseAndSetOptionFromName1(
          SystemRewriteOptions::kCentralControllerPort, "1234", &msg, &handler),
      RewriteOptions::kOptionOk);
  EXPECT_EQ(1, handler.MessagesOfType(kWarning));

  // Values the removed validation machinery used to reject now parse fine;
  // the option is inert either way.
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kCentralControllerPort, "not-a-port",
                &msg, &handler),
            RewriteOptions::kOptionOk);
  EXPECT_EQ(2, handler.MessagesOfType(kWarning));

  // The last value is stored verbatim (and ignored).
  const char* id = nullptr;
  bool was_set = false;
  GoogleString value;
  ASSERT_TRUE(options_.OptionValue(SystemRewriteOptions::kCentralControllerPort,
                                   &id, &was_set, &value));
  EXPECT_TRUE(was_set);
  EXPECT_EQ("not-a-port", value);
}

TEST_F(SystemRewriteOptionsTest, PopularityContestOptionsDeprecatedNoOp) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kPopularityContestMaxInFlight, "5", &msg,
                &handler),
            RewriteOptions::kOptionOk);
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kPopularityContestMaxQueueSize, "6", &msg,
                &handler),
            RewriteOptions::kOptionOk);
  EXPECT_EQ(2, handler.MessagesOfType(kWarning));
}

TEST_F(SystemRewriteOptionsTest, UnrelatedOptionLogsNoControllerWarning) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  EXPECT_EQ(
      options_.ParseAndSetOptionFromName1(SystemRewriteOptions::kRedisServer,
                                          "host1:1234", &msg, &handler),
      RewriteOptions::kOptionOk);
  EXPECT_EQ(0, handler.MessagesOfType(kWarning));
}

TEST_F(SystemRewriteOptionsTest, RedisServer) {
  TestExternalCacheSingleOption(SystemRewriteOptions::kRedisServer,
                                &SystemRewriteOptions::redis_server,
                                SystemRewriteOptions::kRedisDefaultPort);
}

TEST_F(SystemRewriteOptionsTest, MemcachedServer) {
  TestExternalCacheMultipleOption(SystemRewriteOptions::kMemcachedServers,
                                  &SystemRewriteOptions::memcached_servers,
                                  SystemRewriteOptions::kMemcachedDefaultPort);
}

TEST_F(SystemRewriteOptionsTest, RedisReconnectionDelayInitValue) {
  EXPECT_GT(options_.redis_reconnection_delay_ms(), 0);
}

TEST_F(SystemRewriteOptionsTest, RedisReconnectionDelay) {
  TestIntOption(SystemRewriteOptions::kRedisReconnectionDelayMs,
                &SystemRewriteOptions::redis_reconnection_delay_ms);
}

TEST_F(SystemRewriteOptionsTest, RedisTimeoutInitValue) {
  EXPECT_GT(options_.redis_timeout_us(), 0);
}

TEST_F(SystemRewriteOptionsTest, RedisTimeout) {
  TestIntOption(SystemRewriteOptions::kRedisTimeoutUs,
                &SystemRewriteOptions::redis_timeout_us);
}

// ---------------------------------------------------------------------------
// StrictAdminAccess (opt-in, default off) gating predicate.
// ---------------------------------------------------------------------------

// The directive defaults to off and round-trips through the option parser.
TEST_F(SystemRewriteOptionsTest, StrictAdminAccessDefaultsOff) {
  EXPECT_FALSE(options_.strict_admin_access());

  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("StrictAdminAccess", "on", &msg,
                                                &handler_));
  EXPECT_TRUE(options_.strict_admin_access());
  EXPECT_EQ("", msg);

  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("StrictAdminAccess", "off",
                                                &msg, &handler_));
  EXPECT_FALSE(options_.strict_admin_access());
}

// Process scope (like StrictAdminAccess) is what makes the option agree with
// the process-wide warning latch, and gives the server one value for the
// re-arm rule; pin it so it cannot drift to server scope.
TEST_F(SystemRewriteOptionsTest, PublicAdminAccessIsProcessScope) {
  const RewriteOptions::PropertyBase* property =
      RewriteOptions::LookupOptionByName("PublicAdminAccess");
  ASSERT_NE(nullptr, property);
  EXPECT_EQ(RewriteOptions::kProcessScopeStrict, property->scope());
  const RewriteOptions::PropertyBase* strict =
      RewriteOptions::LookupOptionByName("StrictAdminAccess");
  ASSERT_NE(nullptr, strict);
  EXPECT_EQ(strict->scope(), property->scope());
}

// PublicAdminAccess (opt-in, default off) parses and round-trips, and leaves
// the admin pages' access checks as they were.
TEST_F(SystemRewriteOptionsTest, PublicAdminAccessDefaultsOff) {
  EXPECT_FALSE(options_.public_admin_access());

  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("PublicAdminAccess", "on",
                                                &msg, &handler_));
  EXPECT_TRUE(options_.public_admin_access());
  EXPECT_EQ("", msg);

  GoogleUrl gurl("http://evil.example.com/pagespeed_admin/");
  ASSERT_TRUE(gurl.IsWebValid());
  EXPECT_TRUE(options_.AdminAccessAllowed(gurl));
  EXPECT_FALSE(options_.strict_admin_access());

  EXPECT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("PublicAdminAccess", "off",
                                                &msg, &handler_));
  EXPECT_FALSE(options_.public_admin_access());
}

// With strict mode OFF (the default) the three-argument AllowDomain() and the
// two-argument AdminAccessAllowed() must behave exactly like the legacy forms:
// default-OPEN when no allowlist is configured, regardless of client IP.
TEST_F(SystemRewriteOptionsTest, StrictAdminAccessOffIsUnchanged) {
  ASSERT_FALSE(options_.strict_admin_access());
  GoogleUrl gurl("http://evil.example.com/pagespeed_admin/");
  ASSERT_TRUE(gurl.IsWebValid());

  // Legacy two-arg form: default-open.
  EXPECT_TRUE(options_.AdminAccessAllowed(gurl));

  // New strict-aware forms collapse to the legacy behavior when off, even for
  // a non-loopback client.
  EXPECT_TRUE(options_.AdminAccessAllowed(gurl, /*client_is_loopback=*/false));
  EXPECT_TRUE(options_.AdminAccessAllowed(gurl, /*client_is_loopback=*/true));
}

// With strict mode ON and no allowlist configured, only loopback clients are
// allowed; non-loopback clients are denied. The host in the URL (which is
// derived from the client-controlled Host header) does not grant access.
TEST_F(SystemRewriteOptionsTest, StrictAdminAccessOnEmptyAllowlist) {
  GoogleString msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("StrictAdminAccess", "on", &msg,
                                                &handler_));
  ASSERT_TRUE(options_.strict_admin_access());

  GoogleUrl gurl("http://localhost/pagespeed_admin/");
  ASSERT_TRUE(gurl.IsWebValid());

  EXPECT_TRUE(options_.AdminAccessAllowed(gurl, /*client_is_loopback=*/true));
  EXPECT_FALSE(options_.AdminAccessAllowed(gurl, /*client_is_loopback=*/false));

  // All handler families share the same gate; spot-check the others.
  EXPECT_FALSE(
      options_.StatisticsAccessAllowed(gurl, /*client_is_loopback=*/false));
  EXPECT_FALSE(
      options_.ConsoleAccessAllowed(gurl, /*client_is_loopback=*/false));
  EXPECT_FALSE(
      options_.MessagesAccessAllowed(gurl, /*client_is_loopback=*/false));
  EXPECT_FALSE(
      options_.GlobalAdminAccessAllowed(gurl, /*client_is_loopback=*/false));
  EXPECT_FALSE(options_.GlobalStatisticsAccessAllowed(
      gurl, /*client_is_loopback=*/false));
}

// With strict mode ON and an explicit allowlist configured, the allowlist is
// honored unchanged (default-deny Host match) regardless of the loopback flag,
// so operators who deliberately widened access keep it.
TEST_F(SystemRewriteOptionsTest, StrictAdminAccessOnExplicitAllowlist) {
  GoogleString msg;
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("StrictAdminAccess", "on", &msg,
                                                &handler_));
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName2(
                "AdminDomains", "allow", "admin.example.com", &msg, &handler_));

  GoogleUrl allowed("http://admin.example.com/pagespeed_admin/");
  GoogleUrl denied("http://other.example.com/pagespeed_admin/");
  ASSERT_TRUE(allowed.IsWebValid());
  ASSERT_TRUE(denied.IsWebValid());

  // Allowlisted host is permitted even from a non-loopback client.
  EXPECT_TRUE(
      options_.AdminAccessAllowed(allowed, /*client_is_loopback=*/false));
  // Non-allowlisted host is denied even though the allowlist is non-empty;
  // loopback does not auto-grant once an explicit allowlist exists, matching
  // the legacy default-deny semantics for a configured allowlist.
  EXPECT_FALSE(
      options_.AdminAccessAllowed(denied, /*client_is_loopback=*/false));
  EXPECT_FALSE(
      options_.AdminAccessAllowed(denied, /*client_is_loopback=*/true));
}

TEST_F(SystemRewriteOptionsTest, RedisPasswordIsRedactedInOptionsOutput) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kRedisPassword, "hunter2-s3cret", &msg,
                &handler),
            RewriteOptions::kOptionOk);
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kRedisUser, "cache-user", &msg, &handler),
            RewriteOptions::kOptionOk);
  EXPECT_EQ("hunter2-s3cret", options_.redis_password());
  EXPECT_EQ("cache-user", options_.redis_user());
  GoogleString output = options_.OptionsToString();
  EXPECT_THAT(output, ::testing::Not(::testing::HasSubstr("hunter2-s3cret")));
  EXPECT_THAT(output, ::testing::ContainsRegex(
                          "RedisPassword \\(rdp\\) +\\*\\*\\*"));
  EXPECT_THAT(output, ::testing::HasSubstr("cache-user"));
}

// CustomFetchHeader is a two-argument option kept outside the property
// registry, so it cannot be marked secret. Its value often is one (an
// authorization header for the origin), and the admin Configuration page and
// the console's diagnostics bundle show OptionsToString(): it must never print
// a custom fetch header, also after the options are merged or cloned.
TEST_F(SystemRewriteOptionsTest, CustomFetchHeaderValueNeverInOptionsOutput) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  const char kValue[] = "Bearer cfh-s3cret-value-9b1e";
  ASSERT_EQ(options_.ParseAndSetOptionFromName2(
                RewriteOptions::kCustomFetchHeader, "Authorization", kValue,
                &msg, &handler),
            RewriteOptions::kOptionOk);
  ASSERT_EQ(1, options_.num_custom_fetch_headers());
  EXPECT_EQ(kValue, options_.custom_fetch_header(0)->value);
  options_.set_file_cache_path("/var/cache/cfh-marker");

  GoogleString output = options_.OptionsToString();
  EXPECT_THAT(output, ::testing::HasSubstr("/var/cache/cfh-marker"));
  EXPECT_THAT(output, ::testing::Not(::testing::HasSubstr("cfh-s3cret")));

  SystemRewriteOptions merged("merged", &thread_system_);
  merged.Merge(options_);
  ASSERT_EQ(1, merged.num_custom_fetch_headers());
  EXPECT_THAT(merged.OptionsToString(),
              ::testing::Not(::testing::HasSubstr("cfh-s3cret")));

  std::unique_ptr<SystemRewriteOptions> clone(options_.Clone());
  ASSERT_EQ(1, clone->num_custom_fetch_headers());
  EXPECT_THAT(clone->OptionsToString(),
              ::testing::Not(::testing::HasSubstr("cfh-s3cret")));
}

TEST_F(SystemRewriteOptionsTest, RedisServerUnixSocket) {
  GoogleString msg;
  MockMessageHandler handler(thread_system_.NewMutex());
  EXPECT_EQ(options_.ParseAndSetOptionFromName1(
                SystemRewriteOptions::kRedisServer, "unix:/tmp/redis.sock",
                &msg, &handler),
            RewriteOptions::kOptionOk);
  EXPECT_TRUE(options_.redis_server().is_unix_socket());
  EXPECT_EQ("unix:/tmp/redis.sock", options_.redis_server().ToString());
}

// The WebBotAuth* options are shared system options: every port parses
// them, at server scope, with the defaults nginx has always had.
TEST_F(SystemRewriteOptionsTest, WebBotAuthOptionsDefaultsParseAndScope) {
  // name, value: every WebBotAuth* option, set to a value other than its
  // default.
  const char* const kWebBotAuthOptions[][2] = {
      {"WebBotAuth", "on"},
      {"WebBotAuthTelemetry", "on"},
      {"WebBotAuthBotDetection", "on"},
      {"WebBotAuthAcceptUnknownSigners", "on"},
      {"WebBotAuthPublicCounter", "public"},
      {"WebBotAuthDirectoryHost", "keys.example.com"},
      {"WebBotAuthVerifiedBots", "k1=ExampleBot"},
      {"WebBotAuthKeyDirectoryFile", "/etc/pagespeed/keys.json"},
      {"WebBotAuthKeyDirectoryUrl", "https://keys.example.com/jwks"},
      {"WebBotAuthKeyDirectoryAllowlist", "https://keys.example.com"},
      {"WebBotAuthKeyDirectoryRefreshSec", "600"},
  };

  EXPECT_FALSE(options_.web_bot_auth());
  EXPECT_FALSE(options_.web_bot_auth_telemetry());
  EXPECT_FALSE(options_.web_bot_auth_bot_detection());
  EXPECT_FALSE(options_.web_bot_auth_accept_unknown_signers());
  EXPECT_EQ("", options_.web_bot_auth_public_counter());
  EXPECT_EQ("", options_.web_bot_auth_directory_host());
  EXPECT_EQ("", options_.web_bot_auth_verified_bots());
  EXPECT_EQ("", options_.web_bot_auth_key_directory_file());
  EXPECT_EQ("", options_.web_bot_auth_key_directory_url());
  EXPECT_EQ("", options_.web_bot_auth_key_directory_allowlist());
  EXPECT_EQ("", options_.web_bot_auth_key_directory_refresh_sec());
  EXPECT_FALSE(options_.AnyWebBotAuthOptionSet());

  for (const auto& option : kWebBotAuthOptions) {
    const RewriteOptions::PropertyBase* property =
        RewriteOptions::LookupOptionByName(option[0]);
    ASSERT_TRUE(property != nullptr) << option[0];
    EXPECT_EQ(RewriteOptions::kServerScope, property->scope()) << option[0];
    SystemRewriteOptions one("one", &thread_system_);
    GoogleString msg;
    EXPECT_EQ(
        RewriteOptions::kOptionOk,
        one.ParseAndSetOptionFromName1(option[0], option[1], &msg, &handler_))
        << option[0] << ": " << msg;
    EXPECT_TRUE(one.AnyWebBotAuthOptionSet()) << option[0];
  }

  for (const auto& option : kWebBotAuthOptions) {
    GoogleString msg;
    ASSERT_EQ(RewriteOptions::kOptionOk,
              options_.ParseAndSetOptionFromName1(option[0], option[1], &msg,
                                                  &handler_))
        << option[0] << ": " << msg;
  }
  EXPECT_TRUE(options_.web_bot_auth());
  EXPECT_TRUE(options_.web_bot_auth_telemetry());
  EXPECT_TRUE(options_.web_bot_auth_bot_detection());
  EXPECT_TRUE(options_.web_bot_auth_accept_unknown_signers());
  EXPECT_EQ("public", options_.web_bot_auth_public_counter());
  EXPECT_EQ("keys.example.com", options_.web_bot_auth_directory_host());
  EXPECT_EQ("k1=ExampleBot", options_.web_bot_auth_verified_bots());
  EXPECT_EQ("/etc/pagespeed/keys.json",
            options_.web_bot_auth_key_directory_file());
  EXPECT_EQ("https://keys.example.com/jwks",
            options_.web_bot_auth_key_directory_url());
  EXPECT_EQ("https://keys.example.com",
            options_.web_bot_auth_key_directory_allowlist());
  EXPECT_EQ("600", options_.web_bot_auth_key_directory_refresh_sec());
}

// WebBotAuthKeyDirectoryUrl takes a list: comma-separated, and repeating
// the directive adds to the list. A bad list is refused where it is written.
TEST_F(SystemRewriteOptionsTest, WebBotAuthKeyDirectoryUrlIsAList) {
  GoogleString msg;
  ASSERT_EQ(
      RewriteOptions::kOptionOk,
      options_.ParseAndSetOptionFromName1(
          "WebBotAuthKeyDirectoryUrl",
          " https://a.example/jwks , https://b.example/d", &msg, &handler_))
      << msg;
  EXPECT_EQ("https://a.example/jwks , https://b.example/d",
            options_.web_bot_auth_key_directory_url());
  ASSERT_EQ(RewriteOptions::kOptionOk,
            options_.ParseAndSetOptionFromName1("WebBotAuthKeyDirectoryUrl",
                                                "https://c.example:8443/k",
                                                &msg, &handler_))
      << msg;
  EXPECT_EQ(
      "https://a.example/jwks , https://b.example/d,"
      "https://c.example:8443/k",
      options_.web_bot_auth_key_directory_url());

  // A copy keeps the list; a block that sets it replaces what it inherits.
  SystemRewriteOptions child("child", &thread_system_);
  ASSERT_EQ(
      RewriteOptions::kOptionOk,
      child.ParseAndSetOptionFromName1("WebBotAuthKeyDirectoryUrl",
                                       "https://d.example/k", &msg, &handler_));
  SystemRewriteOptions merged("merged", &thread_system_);
  merged.Merge(options_);
  merged.Merge(child);
  EXPECT_EQ("https://d.example/k", merged.web_bot_auth_key_directory_url());

  const char* const kRefused[][2] = {
      {"http://a.example/jwks", "is not an https URL"},
      {"https://a.example/k,,https://b.example/k", "has an empty entry"},
      {"https://u@a.example/k", "names user information"},
      {"https://a.example/k https://b.example/k", "contains a space"},
      {"https://a.example/k,https://A.example:444/j", "two directories"},
      {"https:///k", "has no host"},
  };
  for (const auto& refused : kRefused) {
    SystemRewriteOptions one("one", &thread_system_);
    msg.clear();
    EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
              one.ParseAndSetOptionFromName1("WebBotAuthKeyDirectoryUrl",
                                             refused[0], &msg, &handler_))
        << refused[0];
    EXPECT_NE(GoogleString::npos, msg.find(refused[1])) << msg;
    EXPECT_EQ("", one.web_bot_auth_key_directory_url());
  }

  // The cap counts the whole list, also across repeated directives.
  SystemRewriteOptions capped("capped", &thread_system_);
  for (int i = 0; i < 16; ++i) {
    ASSERT_EQ(RewriteOptions::kOptionOk,
              capped.ParseAndSetOptionFromName1(
                  "WebBotAuthKeyDirectoryUrl",
                  StrCat("https://k", IntegerToString(i), ".example/j"), &msg,
                  &handler_))
        << i << ": " << msg;
  }
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            capped.ParseAndSetOptionFromName1("WebBotAuthKeyDirectoryUrl",
                                              "https://k16.example/j", &msg,
                                              &handler_));
  EXPECT_NE(GoogleString::npos, msg.find("more than 16")) << msg;
}

// BlockPurges and IgnoreClientDirectives, and the older name of the latter's
// word reload-files.
class OperatorSettingsTest : public SystemRewriteOptionsTest {
 protected:
  RewriteOptions::OptionSettingResult Set(SystemRewriteOptions* options,
                                          const char* name, const char* value) {
    GoogleString msg;
    return options->ParseAndSetOptionFromName1(name, value, &msg, &handler_);
  }

  // The words ignored after `site` is merged into `global`; "" for either
  // name leaves that name unset at that level.
  GoogleString Ignored(const char* global_new, const char* global_old,
                       const char* site_new, const char* site_old) {
    SystemRewriteOptions global("global", &thread_system_);
    SystemRewriteOptions site("site", &thread_system_);
    SetBoth(&global, global_new, global_old);
    SetBoth(&site, site_new, site_old);
    std::unique_ptr<SystemRewriteOptions> merged(global.Clone());
    merged->Merge(site);
    EXPECT_EQ(
        (merged->ignored_client_directives() & kIgnoreReloadFiles) == 0,
        merged->daemon_serve_honor_request_freshness());
    return KeywordMaskToString(merged->ignored_client_directives(),
                               ClientDirectiveKeywords());
  }

  void SetBoth(SystemRewriteOptions* options, const char* new_value,
               const char* old_value) {
    if (*new_value != '\0') {
      EXPECT_EQ(RewriteOptions::kOptionOk,
                Set(options, "IgnoreClientDirectives", new_value));
    }
    if (*old_value != '\0') {
      EXPECT_EQ(RewriteOptions::kOptionOk,
                Set(options, "DaemonServeHonorRequestFreshness", old_value));
    }
  }
};

TEST_F(OperatorSettingsTest, Defaults) {
  EXPECT_EQ(0, options_.block_purges().mask);
  EXPECT_FALSE(options_.block_purges().was_set);
  EXPECT_EQ("reload-files", Ignored("", "", "", ""));
}

TEST_F(OperatorSettingsTest, ParseAndPrint) {
  EXPECT_EQ(RewriteOptions::kOptionOk,
            Set(&options_, "BlockPurges", "Whole, method"));
  EXPECT_EQ(kBlockPurgeMethod | kBlockPurgeWhole, options_.block_purges().mask);
  EXPECT_TRUE(options_.block_purges().was_set);
  EXPECT_THAT(options_.OptionsToString(), ::testing::HasSubstr("method,whole"));

  GoogleString msg;
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            options_.ParseAndSetOptionFromName1("BlockPurges", "purge", &msg,
                                                &handler_));
  EXPECT_THAT(msg, ::testing::HasSubstr("method,console,api,whole"));
  EXPECT_EQ(kBlockPurgeMethod | kBlockPurgeWhole, options_.block_purges().mask);
  EXPECT_EQ(RewriteOptions::kOptionValueInvalid,
            Set(&options_, "IgnoreClientDirectives", "none,no-transform"));
}

TEST_F(OperatorSettingsTest, TheNearerLevelReplacesTheList) {
  SystemRewriteOptions site("site", &thread_system_);
  Set(&options_, "BlockPurges", "all");
  std::unique_ptr<SystemRewriteOptions> merged(options_.Clone());
  merged->Merge(site);
  EXPECT_EQ(BlockPurgesKeywords().all(), merged->block_purges().mask);
  EXPECT_TRUE(merged->block_purges().was_set);
  Set(&site, "BlockPurges", "none");
  merged->Merge(site);
  EXPECT_EQ(0, merged->block_purges().mask);
  EXPECT_TRUE(merged->block_purges().was_set);
  EXPECT_EQ("no-transform", Ignored("all", "", "no-transform", ""));
}

TEST_F(OperatorSettingsTest, OnlyFromAConfigurationFile) {
  for (const char* name : {"BlockPurges", "IgnoreClientDirectives"}) {
    SCOPED_TRACE(name);
    EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
              options_.SetOptionFromQuery(name, "none"));
    EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
              options_.SetOptionFromUrlSegment(name, "none"));
    EXPECT_EQ(RewriteOptions::kOptionNameUnknown,
              options_.SetOptionFromRemoteConfig(name, "none"));
    RewriteOptions::OptionSet experiment;
    experiment.insert(RewriteOptions::OptionStringPair(name, "none"));
    EXPECT_FALSE(options_.SetOptionsFromName(experiment, &handler_));
    GoogleString msg;
    EXPECT_EQ(RewriteOptions::kOptionOk,
              options_.ParseAndSetOptionFromNameWithScope(
                  name, "none", RewriteOptions::kConfigFileScope, &msg,
                  &handler_));
  }
}

TEST_F(OperatorSettingsTest, OlderNameChangesItsOneWord) {
  EXPECT_EQ("none", Ignored("", "on", "", ""));
  EXPECT_EQ("reload-files", Ignored("", "on", "", "off"));
  EXPECT_EQ("reload-html,no-transform", Ignored("all", "", "", "on"));
  EXPECT_EQ("reload-files", Ignored("none", "", "", "off"));
  EXPECT_EQ("all", Ignored("", "on", "all", ""));
}

TEST_F(OperatorSettingsTest, NewNameWinsAtOneLevelWithAWarning) {
  MockMessageHandler handler(thread_system_.NewMutex());
  GoogleString msg;
  SystemRewriteOptions site("site", &thread_system_);
  site.ParseAndSetOptionFromName1("IgnoreClientDirectives", "all", &msg,
                                  &handler);
  EXPECT_EQ(0, handler.MessagesOfType(kWarning));
  site.ParseAndSetOptionFromName1("DaemonServeHonorRequestFreshness", "on",
                                  &msg, &handler);
  EXPECT_EQ(1, handler.MessagesOfType(kWarning));
  EXPECT_EQ(ClientDirectiveKeywords().all(), site.ignored_client_directives());
  EXPECT_EQ("all", Ignored("", "", "all", "on"));
  EXPECT_EQ("all", Ignored("none", "on", "all", "on"));
  EXPECT_EQ("none", Ignored("all", "off", "none", "off"));
}

// The order in which three levels are merged must not matter.
TEST_F(OperatorSettingsTest, OlderNameMergesAssociatively) {
  SystemRewriteOptions a("a", &thread_system_);
  SystemRewriteOptions b("b", &thread_system_);
  SystemRewriteOptions c("c", &thread_system_);
  Set(&a, "IgnoreClientDirectives", "all");
  Set(&b, "DaemonServeHonorRequestFreshness", "on");
  std::unique_ptr<SystemRewriteOptions> left(a.Clone());
  left->Merge(b);
  left->Merge(c);
  std::unique_ptr<SystemRewriteOptions> bc(b.Clone());
  bc->Merge(c);
  std::unique_ptr<SystemRewriteOptions> right(a.Clone());
  right->Merge(*bc);
  EXPECT_EQ(kIgnoreReloadHtml | kIgnoreNoTransform,
            left->ignored_client_directives());
  EXPECT_EQ(left->ignored_client_directives(),
            right->ignored_client_directives());
}

TEST_F(OperatorSettingsTest, NotInTheSignature) {
  options_.ComputeSignature();
  SystemRewriteOptions other("other", &thread_system_);
  Set(&other, "BlockPurges", "all");
  Set(&other, "IgnoreClientDirectives", "all");
  Set(&other, "DaemonServeHonorRequestFreshness", "on");
  other.ComputeSignature();
  EXPECT_EQ(options_.signature(), other.signature());
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Runs testdata/operator_policy_cases.json against the purge decision, the
// client directive decision and the parser of their two settings.

#include "pagespeed/system/operator_policy.h"

#include <fstream>
#include <sstream>

#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/keyword_mask.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

const char kCasesPath[] =
    "/test/pagespeed/system/testdata/operator_policy_cases.json";

class OperatorPolicyTest : public testing::Test {
 protected:
  void SetUp() override {
    std::ifstream in(StrCat(GTestSrcDir(), kCasesPath));
    std::stringstream text;
    text << in.rdbuf();
    Json::Reader reader;
    ASSERT_TRUE(reader.parse(text.str(), cases_));
  }

  static int Mask(const Json::Value& value, const KeywordList& list) {
    int mask = 0;
    GoogleString error;
    EXPECT_TRUE(ParseKeywordMask(value.asString(), list, &mask, &error))
        << error;
    return mask;
  }

  static PurgeFacts::Setting Setting(const Json::Value& row, const char* name) {
    PurgeFacts::Setting setting;
    if (row.isMember(name)) {
      setting.mask = Mask(row[name], BlockPurgesKeywords());
      setting.was_set = true;
    }
    return setting;
  }

  Json::Value cases_;
};

TEST_F(OperatorPolicyTest, Values) {
  ASSERT_LT(10u, cases_["values"].size());
  for (const Json::Value& row : cases_["values"]) {
    SCOPED_TRACE(row.toStyledString());
    const KeywordList& list = row["setting"].asString() == "BlockPurges"
                                  ? BlockPurgesKeywords()
                                  : ClientDirectiveKeywords();
    int mask = -1;
    GoogleString error;
    const bool read =
        ParseKeywordMask(row["value"].asString(), list, &mask, &error);
    EXPECT_EQ(!row["reads_as"].isNull(), read);
    EXPECT_EQ(read, error.empty()) << error;
    if (read) {
      EXPECT_EQ(row["reads_as"].asString(), KeywordMaskToString(mask, list));
    } else {
      EXPECT_EQ(-1, mask);
    }
  }
}

TEST_F(OperatorPolicyTest, DefaultOfThisProduct) {
  EXPECT_EQ(cases_["defaults"]["module"].asString(),
            KeywordMaskToString(kDefaultIgnoredClientDirectives,
                                ClientDirectiveKeywords()));
}

TEST_F(OperatorPolicyTest, ClientDirectives) {
  ASSERT_LT(10u, cases_["client_directives"].size());
  for (const Json::Value& row : cases_["client_directives"]) {
    SCOPED_TRACE(row["id"].asString());
    const GoogleString cache_control = row["cache_control"].asString();
    const GoogleString pragma = row["pragma"].asString();
    ClientDirectiveFacts facts;
    facts.cache_control = cache_control;
    facts.pragma = pragma;
    facts.is_html = row["html"].asBool();
    const ClientDirectiveVerdict verdict = DecideClientDirectives(
        facts, Mask(row["ignore"], ClientDirectiveKeywords()));
    StringVector got;
    if (verdict.reload) got.push_back("reload");
    if (verdict.reload_ignored) got.push_back("reload-ignored");
    if (verdict.no_transform) got.push_back("no-transform");
    if (verdict.no_transform_ignored) got.push_back("no-transform-ignored");
    if (verdict.no_store) got.push_back("no-store");
    StringVector expected;
    for (const Json::Value& name : row["expect"]) {
      expected.push_back(name.asString());
    }
    EXPECT_EQ(expected, got);
  }
}

TEST_F(OperatorPolicyTest, Purges) {
  ASSERT_LT(30u, cases_["purges"].size());
  for (const Json::Value& row : cases_["purges"]) {
    SCOPED_TRACE(row["id"].asString());
    const GoogleString way = row["way"].asString();
    ASSERT_TRUE(way == "method" || way == "console" || way == "api");
    PurgeFacts facts;
    facts.way = way == "method"    ? PurgeWay::kMethod
                : way == "console" ? PurgeWay::kConsole
                                   : PurgeWay::kApi;
    facts.whole = row["whole"].asBool();
    facts.server_wide_console = row["server_wide"].asBool();
    facts.global = Setting(row, "global");
    facts.site = Setting(row, row.isMember("site") ? "site" : "global");
    facts.directory = Setting(row, "directory");
    facts.reaches_other_sites = row["reaches_other_sites"].asBool();
    facts.other_site_refuses = row["other_site_refuses"].asBool();
    facts.console_is_public = row["public"].asBool();
    facts.request_is_local = row["local"].asBool();
    EXPECT_EQ(row["expect"].asString(), PurgeVerdictName(DecidePurge(facts)));
  }
}

TEST_F(OperatorPolicyTest, OneUrlFromTheServerWideConsoleAsksItsSitesToo) {
  const PurgeFacts::Setting unset;
  const PurgeFacts::Setting none{0, true};
  const PurgeFacts::Setting console{kBlockPurgeConsole, true};
  const PurgeFacts::Setting whole{kBlockPurgeWhole, true};
  PurgeFacts facts;
  facts.way = PurgeWay::kConsole;
  facts.server_wide_console = true;
  facts.url_sites = {none, console};
  EXPECT_EQ(PurgeVerdict::kBlockedConsole, DecidePurge(facts));
  facts.request_is_local = true;
  EXPECT_EQ(PurgeVerdict::kBlockedConsole, DecidePurge(facts));
  facts.url_sites = {console, none};
  EXPECT_EQ(PurgeVerdict::kBlockedConsole, DecidePurge(facts));
  facts.url_sites = {none, whole};
  EXPECT_EQ(PurgeVerdict::kAllowed, DecidePurge(facts));
  // No site opens what the server-wide value blocks.
  facts.global = console;
  facts.url_sites = {none, none};
  EXPECT_EQ(PurgeVerdict::kBlockedConsole, DecidePurge(facts));

  // A public console: the site of the URL has to open it too.
  facts.global = none;
  facts.console_is_public = true;
  facts.request_is_local = false;
  EXPECT_EQ(PurgeVerdict::kAllowed, DecidePurge(facts));
  facts.url_sites = {none, unset};
  EXPECT_EQ(PurgeVerdict::kPublicConsole, DecidePurge(facts));
  facts.request_is_local = true;
  EXPECT_EQ(PurgeVerdict::kAllowed, DecidePurge(facts));

  // Purging everything asks the server-wide value alone.
  facts.whole = true;
  facts.url_sites = {console, whole};
  EXPECT_EQ(PurgeVerdict::kAllowed, DecidePurge(facts));
}

TEST_F(OperatorPolicyTest, BlocksWholePurge) {
  EXPECT_FALSE(BlocksWholePurge(0, PurgeWay::kMethod));
  EXPECT_FALSE(BlocksWholePurge(kBlockPurgeConsole, PurgeWay::kMethod));
  EXPECT_TRUE(BlocksWholePurge(kBlockPurgeMethod, PurgeWay::kMethod));
  EXPECT_TRUE(BlocksWholePurge(kBlockPurgeWhole, PurgeWay::kMethod));
}

TEST_F(OperatorPolicyTest, PurgeRequests) {
  ASSERT_LT(5u, cases_["purge_requests"].size());
  for (const Json::Value& row : cases_["purge_requests"]) {
    SCOPED_TRACE(row.toStyledString());
    EXPECT_EQ(row["is_purge"].asBool(),
              IsPurgeRequest(row["method"].asString(),
                             row["enable_cache_purge"].asBool(),
                             row["purge_method"].asString()));
  }
}

}  // namespace
}  // namespace net_instaweb

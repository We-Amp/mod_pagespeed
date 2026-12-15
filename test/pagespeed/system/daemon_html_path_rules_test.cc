// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// DaemonHtmlCachePolicy: the line grammar (every refusal with its reason),
// the one-line stored form, the rule limit, matching, the canonical-path
// check, the startup note of a replaced list, the shared vectors and the
// matcher's cost.

#include "pagespeed/system/daemon_html_path_rules.h"

#include <chrono>
#include <fstream>
#include <sstream>
#include <vector>

#include "pagespeed/kernel/base/json.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

const char kVectorsPath[] = "/test/system/daemon_html/policy_rule_vectors.json";

struct LineCase {
  const char* pattern;
  const char* keys;
  // nullptr: accepted; otherwise a substring of the refusal.
  const char* refusal;
};

const LineCase kLines[] = {
    {"/cart*", "off", nullptr},
    {"/cart*", "OFF", nullptr},
    {"/CART*", "off", nullptr},
    {"*", "off", nullptr},
    {"/", "off", nullptr},
    {"/a*b*c*d*e*f*g*h*", "off", nullptr},
    {"/a*b*c*d*e*f*g*h*i*", "off", "more than 8 *"},
    {"cart*", "off", "must start with / or be *"},
    {"**", "off", "must start with / or be *"},
    {"", "off", "the pattern is empty"},
    {"/cart?x", "off", "holds ?"},
    {"/cart%2f", "off", "holds %"},
    {"/cart#x", "off", "holds #"},
    {"/caf\xC3\xA9", "off", "not ASCII"},
    {"/a\x7f", "off", "control character"},
    {"/a\tb", "off", "control character"},
    {"/cart*", "", "the key list is empty"},
    {"/cart*", "off,", "an empty key"},
    {"/cart*", ",off", "an empty key"},
    {"/cart*", "off,off", "given twice"},
    {"/cart*", "off,OFF", "given twice"},
    {"/cart*", "off=1", "takes no value"},
    {"/cart*", "of", "unknown key of"},
    {"/cart*", "max-age=600",
     "use default-max-age=N (a lifetime used only when the origin sends no "
     "caching header)"},
    {"/cart*", "default-max-age",
     "default-max-age takes a whole number of seconds"},
    {"/cart*", "default-max-age=",
     "default-max-age takes a whole number of seconds"},
    {"/cart*", "default-max-age=-1",
     "default-max-age takes a whole number of seconds"},
    {"/cart*", "default-max-age=1e3",
     "default-max-age takes a whole number of seconds"},
    {"/cart*", "default-max-age=86401", "from 0 to 86400"},
    {"/cart*", "default-max-age=60,default-max-age=60", "given twice"},
    {"/cart*", "default-max-age=60,DEFAULT-MAX-AGE=60", "given twice"},
    {"/cart*", "off,default-max-age=60", "off takes no other key"},
    {"/cart*", "grace", "grace takes a whole number of seconds"},
    {"/cart*", "grace=", "grace takes a whole number of seconds"},
    {"/cart*", "grace=-1", "grace takes a whole number of seconds"},
    {"/cart*", "grace=1.5", "grace takes a whole number of seconds"},
    {"/cart*", "grace=86401", "from 0 to 86400"},
    {"/cart*", "grace=9999999", "from 0 to 86400"},
    {"/cart*", "grace=60,grace=60", "given twice"},
    {"/cart*", "scope", "scope takes agents or all"},
    {"/cart*", "scope=", "scope takes agents or all"},
    {"/cart*", "scope=everyone", "scope takes agents or all"},
    {"/cart*", "scope=all,scope=agents", "given twice"},
    {"/cart*", "off,grace=60", "off takes no other key"},
    {"/cart*", "scope=all,off", "off takes no other key"},
    {"/cart*", "stale-if-error=60", "not available in this release"},
    {"/cart*", "override-origin", "not available in this release"},
    {"/cart*", "off, grace=1", "separate keys with commas and no spaces"},
    {"/cart*", "default-max-age=600 grace=86400",
     "for example default-max-age=600,grace=86400"},
    {"/cart*", "off\tgrace=1", "separate keys with commas and no spaces"},
};

TEST(DaemonHtmlPathRulesTest, LineTable) {
  for (const LineCase& c : kLines) {
    DaemonHtmlPathRule rule;
    GoogleString error;
    const bool ok = ParseDaemonHtmlPathRule(c.pattern, c.keys, &rule, &error);
    if (c.refusal == nullptr) {
      EXPECT_TRUE(ok) << c.pattern << " " << c.keys << ": " << error;
      EXPECT_TRUE(rule.off);
      EXPECT_EQ("off", rule.keys);
      EXPECT_NE(nullptr, rule.matcher);
    } else {
      EXPECT_FALSE(ok) << c.pattern << " " << c.keys;
      EXPECT_NE(GoogleString::npos, error.find(c.refusal))
          << c.pattern << " " << c.keys << ": " << error;
    }
  }
}

// default-max-age=, grace= and scope=: accepted, stored in the canonical
// form (lowercased, default-max-age then grace then scope, a number without
// leading zeros).
TEST(DaemonHtmlPathRulesTest, GraceAndScope) {
  struct Case {
    const char* keys;
    const char* canonical;
    int64 grace_s;
    DaemonHtmlPathRule::Scope scope;
    int64 fill_s = -1;
  };
  const Case kCases[] = {
      {"grace=0", "grace=0", 0, DaemonHtmlPathRule::kScopeAbsent},
      {"grace=86400", "grace=86400", 86400, DaemonHtmlPathRule::kScopeAbsent},
      {"GRACE=0600", "grace=600", 600, DaemonHtmlPathRule::kScopeAbsent},
      {"scope=all", "scope=all", -1, DaemonHtmlPathRule::kScopeAll},
      {"Scope=Agents", "scope=agents", -1, DaemonHtmlPathRule::kScopeAgents},
      {"scope=all,grace=60", "grace=60,scope=all", 60,
       DaemonHtmlPathRule::kScopeAll},
      {"default-max-age=600", "default-max-age=600", -1,
       DaemonHtmlPathRule::kScopeAbsent, 600},
      {"default-max-age=0", "default-max-age=0", -1,
       DaemonHtmlPathRule::kScopeAbsent, 0},
      {"default-max-age=86400", "default-max-age=86400", -1,
       DaemonHtmlPathRule::kScopeAbsent, 86400},
      {"Default-Max-Age=0060", "default-max-age=60", -1,
       DaemonHtmlPathRule::kScopeAbsent, 60},
      {"scope=all,grace=86400,default-max-age=600",
       "default-max-age=600,grace=86400,scope=all", 86400,
       DaemonHtmlPathRule::kScopeAll, 600},
  };
  for (const Case& c : kCases) {
    DaemonHtmlPathRule rule;
    GoogleString error;
    ASSERT_TRUE(ParseDaemonHtmlPathRule("/blog/*", c.keys, &rule, &error))
        << c.keys << ": " << error;
    EXPECT_FALSE(rule.off) << c.keys;
    EXPECT_EQ(c.canonical, rule.keys) << c.keys;
    EXPECT_EQ(c.grace_s, rule.grace_s) << c.keys;
    EXPECT_EQ(c.scope, rule.scope) << c.keys;
    EXPECT_EQ(c.fill_s, rule.fill_s) << c.keys;
    // The canonical form reads back as itself, with the same id.
    DaemonHtmlPathRule again;
    ASSERT_TRUE(
        ParseDaemonHtmlPathRule(rule.pattern, rule.keys, &again, &error));
    EXPECT_EQ(rule.keys, again.keys);
    EXPECT_EQ(rule.id, again.id);
    // A copy keeps the keys.
    const DaemonHtmlPathRule copy(rule);
    EXPECT_EQ(rule.grace_s, copy.grace_s);
    EXPECT_EQ(rule.scope, copy.scope);
    EXPECT_EQ(rule.fill_s, copy.fill_s);
  }
  // The stored form keeps them.
  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  ASSERT_TRUE(ParseDaemonHtmlPathRules("/cart* off /blog/* grace=60,scope=all",
                                       &rules, &error))
      << error;
  ASSERT_EQ(2u, rules.size());
  EXPECT_EQ(60, rules[1].grace_s);
  EXPECT_EQ(DaemonHtmlPathRule::kScopeAll, rules[1].scope);
  EXPECT_EQ(-1, rules[0].grace_s);
  EXPECT_EQ(DaemonHtmlPathRule::kScopeAbsent, rules[0].scope);
}

// A path holding ";" or a backslash gets no rule's grace= or scope=.
TEST(DaemonHtmlPathRulesTest, PositiveApplies) {
  EXPECT_TRUE(DaemonHtmlPathRulePositiveApplies("/blog/a"));
  EXPECT_TRUE(DaemonHtmlPathRulePositiveApplies("/"));
  EXPECT_FALSE(DaemonHtmlPathRulePositiveApplies("/blog/..;/cart"));
  EXPECT_FALSE(DaemonHtmlPathRulePositiveApplies("/blog/a;jsessionid=1"));
  EXPECT_FALSE(DaemonHtmlPathRulePositiveApplies("/blog\\..\\cart"));
}

TEST(DaemonHtmlPathRulesTest, PatternLengthLimit) {
  DaemonHtmlPathRule rule;
  GoogleString error;
  const GoogleString at_limit =
      StrCat("/", GoogleString(DaemonHtmlPathRule::kMaxPatternBytes - 1, 'a'));
  EXPECT_TRUE(ParseDaemonHtmlPathRule(at_limit, "off", &rule, &error));
  EXPECT_FALSE(
      ParseDaemonHtmlPathRule(StrCat(at_limit, "a"), "off", &rule, &error));
  EXPECT_NE(GoogleString::npos, error.find("longer than 512 bytes")) << error;
}

TEST(DaemonHtmlPathRulesTest, CanonicalFormAndId) {
  DaemonHtmlPathRule a;
  DaemonHtmlPathRule b;
  GoogleString error;
  ASSERT_TRUE(ParseDaemonHtmlPathRule("/Cart*", "OFF", &a, &error));
  ASSERT_TRUE(ParseDaemonHtmlPathRule("/cart*", "off", &b, &error));
  EXPECT_EQ("/cart*", a.pattern);
  EXPECT_EQ("off", a.keys);
  // The id is a function of the canonical form only.
  EXPECT_EQ(a.id, b.id);
  DaemonHtmlPathRule c;
  ASSERT_TRUE(ParseDaemonHtmlPathRule("/carts*", "off", &c, &error));
  EXPECT_NE(a.id, c.id);
  // A copy keeps its own matcher.
  DaemonHtmlPathRule copy(a);
  EXPECT_NE(a.matcher.get(), copy.matcher.get());
  EXPECT_TRUE(copy.matcher->Match("/cart/x"));
}

TEST(DaemonHtmlPathRulesTest, StoredFormRoundTrip) {
  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  ASSERT_TRUE(
      ParseDaemonHtmlPathRules("/cart* off /account/* off", &rules, &error))
      << error;
  ASSERT_EQ(2u, rules.size());
  EXPECT_EQ("/cart*", rules[0].pattern);
  EXPECT_EQ("/account/*", rules[1].pattern);
  EXPECT_EQ(2u, DaemonHtmlPathRuleCount("/cart* off /account/* off"));
  EXPECT_TRUE(ParseDaemonHtmlPathRules("", &rules, &error));
  EXPECT_TRUE(rules.empty());
  // An odd token count is refused, and leaves no partial list.
  rules.resize(1);
  EXPECT_FALSE(ParseDaemonHtmlPathRules("/cart* off /x", &rules, &error));
  EXPECT_TRUE(rules.empty());
  EXPECT_NE(GoogleString::npos, error.find("odd number")) << error;
  // A refused rule refuses the whole value.
  EXPECT_FALSE(
      ParseDaemonHtmlPathRules("/cart* off /x grace=x", &rules, &error));
  EXPECT_TRUE(rules.empty());
}

TEST(DaemonHtmlPathRulesTest, RuleLimit) {
  GoogleString stored;
  for (size_t i = 0; i < DaemonHtmlPathRule::kMaxRules; ++i) {
    StrAppend(&stored, i == 0 ? "" : " ", "/p", IntegerToString(i), "* off");
  }
  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  EXPECT_TRUE(ParseDaemonHtmlPathRules(stored, &rules, &error)) << error;
  EXPECT_EQ(DaemonHtmlPathRule::kMaxRules, rules.size());
  StrAppend(&stored, " /extra* off");
  EXPECT_FALSE(ParseDaemonHtmlPathRules(stored, &rules, &error));
  EXPECT_NE(GoogleString::npos, error.find("more than 64 rules")) << error;
}

std::vector<DaemonHtmlPathRule> Rules(StringPiece stored) {
  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  CHECK(ParseDaemonHtmlPathRules(stored, &rules, &error)) << error;
  return rules;
}

TEST(DaemonHtmlPathRulesTest, Matching) {
  const std::vector<DaemonHtmlPathRule> rules =
      Rules("/cart* off /a/*/b off /x off");
  EXPECT_EQ(0, MatchDaemonHtmlPathRule(rules, "/cart"));
  EXPECT_EQ(0, MatchDaemonHtmlPathRule(rules, "/cart/1/2"));
  // `*` crosses `/`.
  EXPECT_EQ(1, MatchDaemonHtmlPathRule(rules, "/a/1/2/b"));
  EXPECT_EQ(-1, MatchDaemonHtmlPathRule(rules, "/a/b"));
  // No star: the whole path.
  EXPECT_EQ(2, MatchDaemonHtmlPathRule(rules, "/x"));
  EXPECT_EQ(-1, MatchDaemonHtmlPathRule(rules, "/x/"));
  EXPECT_EQ(-1, MatchDaemonHtmlPathRule(rules, "/xy"));
  // `?` is not a metacharacter of a rule (a pattern cannot hold one).
  EXPECT_EQ(-1, MatchDaemonHtmlPathRule(rules, "/y"));
  // First match decides.
  const std::vector<DaemonHtmlPathRule> overlap = Rules("/a* off * off");
  EXPECT_EQ(0, MatchDaemonHtmlPathRule(overlap, "/a"));
  EXPECT_EQ(1, MatchDaemonHtmlPathRule(overlap, "/b"));
  EXPECT_EQ(-1, MatchDaemonHtmlPathRule({}, "/a"));
}

TEST(DaemonHtmlPathRulesTest, CanonicalPath) {
  EXPECT_TRUE(DaemonHtmlPathRulesCanonicalPath("/"));
  EXPECT_TRUE(DaemonHtmlPathRulesCanonicalPath("/a/b/"));
  EXPECT_TRUE(DaemonHtmlPathRulesCanonicalPath("/a.b/..c/c../.d"));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath(""));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("a"));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("//"));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("/a//b"));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("/."));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("/a/./b"));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("/a/.."));
  EXPECT_FALSE(DaemonHtmlPathRulesCanonicalPath("/a%2fb"));
}

TEST(DaemonHtmlPathRulesTest, MergeNote) {
  GoogleString line;
  bool warning = true;
  // Nothing inherited, nothing set here, or the same list: nothing to say.
  EXPECT_FALSE(DaemonHtmlPolicyMergeNote("", "/a* off", true, "vhost a",
                                         "the server", &line, &warning));
  EXPECT_FALSE(DaemonHtmlPolicyMergeNote("/a* off", "/a* off", false, "vhost a",
                                         "the server", &line, &warning));
  EXPECT_FALSE(DaemonHtmlPolicyMergeNote("/a* off", "/a* off", true, "vhost a",
                                         "the server", &line, &warning));
  // Every inherited off rule is kept: info.
  ASSERT_TRUE(DaemonHtmlPolicyMergeNote("/a* off", "/b* off /a* off", true,
                                        "vhost a", "the server", &line,
                                        &warning));
  EXPECT_FALSE(warning);
  EXPECT_EQ(
      "DaemonHtmlCachePolicy: vhost a replaces the 1 rules inherited from "
      "the server",
      line);
  // Dropped off rules: a warning naming them.
  ASSERT_TRUE(DaemonHtmlPolicyMergeNote("/cart* off /account* off /x off",
                                        "/x off", true, "vhost b", "the server",
                                        &line, &warning));
  EXPECT_TRUE(warning);
  EXPECT_EQ(
      "DaemonHtmlCachePolicy: vhost b replaces the 3 rules inherited from "
      "the server; these inherited off rules no longer apply: /cart*, "
      "/account*",
      line);
}

// The vectors pagespeed-doctor's resolver reads too.
TEST(DaemonHtmlPathRulesTest, SharedVectors) {
  std::ifstream in(StrCat(GTestSrcDir(), kVectorsPath).c_str(),
                   std::ios::binary);
  ASSERT_TRUE(in.good()) << kVectorsPath;
  Json::Value root;
  Json::CharReaderBuilder builder;
  std::string errors;
  ASSERT_TRUE(Json::parseFromStream(builder, in, &root, &errors)) << errors;
  int cases = 0;
  for (const Json::Value& set : root["sets"]) {
    GoogleString stored;
    for (const Json::Value& rule : set["rules"]) {
      StrAppend(&stored, stored.empty() ? "" : " ", rule[0].asString(), " ",
                rule[1].asString());
    }
    const std::vector<DaemonHtmlPathRule> rules = Rules(stored);
    for (const Json::Value& c : set["cases"]) {
      ++cases;
      // As DaemonHtmlEngine::ResolvePagePolicy reads a path.
      GoogleString path = c["path"].asString();
      path = path.substr(0, path.find('?'));
      int index = -1;
      GoogleString off;
      if (!rules.empty()) {
        if (!DaemonHtmlPathRulesCanonicalPath(path)) {
          off = "rule_noncanonical";
        } else {
          GoogleString lowered = path;
          LowerString(&lowered);
          index = MatchDaemonHtmlPathRule(rules, lowered);
          if (index >= 0 && rules[index].off) off = "rule_off";
        }
      }
      EXPECT_EQ(c["rule"].asInt(), index) << stored << " " << c["path"];
      EXPECT_EQ(c["off"].isNull() ? GoogleString() : c["off"].asString(), off)
          << stored << " " << c["path"];
    }
  }
  EXPECT_GT(cases, 20);
}

// The matcher's worst case: 64 rules of 512 bytes with 8 stars each, none
// of which matches an 8 KB path.  Each rule is O(pattern * path); the bound
// asserted is generous (the cost on a slow, shared CI host), and the point
// is that it is bounded at all.
TEST(DaemonHtmlPathRulesTest, MatcherCost) {
  GoogleString stored;
  for (size_t i = 0; i < DaemonHtmlPathRule::kMaxRules; ++i) {
    // 1 + 8 * 63 + 7 = 512 bytes; the path is all `a`, so the `z` at the
    // end never matches and every block is tried.
    GoogleString pattern = "/";
    for (int s = 0; s < DaemonHtmlPathRule::kMaxStars; ++s) {
      StrAppend(&pattern, GoogleString(62, 'a'), "*");
    }
    StrAppend(&pattern, GoogleString(5, 'a'),
              IntegerToString(static_cast<int>(i % 10)), "z");
    ASSERT_EQ(DaemonHtmlPathRule::kMaxPatternBytes, pattern.size());
    StrAppend(&stored, stored.empty() ? "" : " ", pattern, " off");
  }
  const std::vector<DaemonHtmlPathRule> rules = Rules(stored);
  ASSERT_EQ(DaemonHtmlPathRule::kMaxRules, rules.size());
  const GoogleString path = StrCat("/", GoogleString(8 * 1024, 'a'));
  const auto start = std::chrono::steady_clock::now();
  constexpr int kRounds = 10;
  for (int i = 0; i < kRounds; ++i) {
    EXPECT_EQ(-1, MatchDaemonHtmlPathRule(rules, path));
  }
  const auto per_match_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - start)
          .count() /
      kRounds;
  EXPECT_LT(per_match_ms, 250)
      << "one worst-case match took " << per_match_ms << " ms";
}

}  // namespace
}  // namespace net_instaweb

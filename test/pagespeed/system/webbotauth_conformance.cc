// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "test/pagespeed/system/webbotauth_conformance.h"

#include <fstream>
#include <sstream>

#include "json/json.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/null_thread_system.h"

namespace net_instaweb {

namespace {

const char kSuitePath[] =
    "test/pagespeed/kernel/webbotauth/testdata/wba_conformance.json";
const char kKeyFile[] = "/wba-conformance/jwks.json";

bool StringMember(const Json::Value& object, const char* name,
                  GoogleString* out) {
  const Json::Value& value = object[name];
  if (!value.isString()) return false;
  *out = value.asString();
  return true;
}

}  // namespace

bool LoadWbaConformanceSuite(WbaConformanceSuite* suite, GoogleString* error) {
  const GoogleString path = RunfilePath(kSuitePath);
  std::ifstream in(path.c_str(), std::ios::binary);
  if (!in.good()) {
    *error = StrCat("cannot open ", path);
    return false;
  }
  std::stringstream text;
  text << in.rdbuf();
  Json::Value root;
  Json::CharReaderBuilder builder;
  std::unique_ptr<Json::CharReader> reader(builder.newCharReader());
  const std::string doc = text.str();
  std::string parse_error;
  if (!reader->parse(doc.data(), doc.data() + doc.size(), &root,
                     &parse_error)) {
    *error = StrCat(path, ": ", parse_error);
    return false;
  }
  if (!root["now_unix_sec"].isInt64() ||
      !StringMember(root, "jwks", &suite->jwks) ||
      !StringMember(root, "verified_bots", &suite->verified_bots) ||
      !root["vectors"].isArray()) {
    *error = StrCat(path,
                    ": missing now_unix_sec, jwks, verified_bots or "
                    "vectors");
    return false;
  }
  suite->now_unix_sec = root["now_unix_sec"].asInt64();
  for (const Json::Value& v : root["vectors"]) {
    WbaConformanceVector vector;
    if (!StringMember(v, "name", &vector.name) ||
        !StringMember(v, "method", &vector.method) ||
        !StringMember(v, "authority", &vector.authority) ||
        !StringMember(v, "wire_path", &vector.wire_path) ||
        !StringMember(v, "verdict", &vector.verdict) ||
        !StringMember(v, "label", &vector.label) ||
        !StringMember(v, "reason", &vector.reason) ||
        !v["other_signature"].isBool() || !v["headers"].isArray()) {
      *error = StrCat(path, ": malformed vector ", vector.name);
      return false;
    }
    if (v.isMember("authority_source") &&
        !StringMember(v, "authority_source", &vector.authority_source)) {
      *error = StrCat(path, ": malformed authority_source in ", vector.name);
      return false;
    }
    if (vector.authority_source != "host" &&
        vector.authority_source != "h2-authority" &&
        vector.authority_source != "h3-authority" &&
        vector.authority_source != "absolute-form") {
      *error = StrCat(path, ": unknown authority_source in ", vector.name);
      return false;
    }
    vector.other_signature = v["other_signature"].asBool();
    for (const Json::Value& line : v["headers"]) {
      if (!line.isArray() || line.size() != 2 || !line[0].isString() ||
          !line[1].isString()) {
        *error = StrCat(path, ": malformed header line in ", vector.name);
        return false;
      }
      vector.headers.emplace_back(line[0].asString(), line[1].asString());
    }
    suite->vectors.push_back(std::move(vector));
  }
  if (suite->vectors.empty()) {
    *error = StrCat(path, ": no vectors");
    return false;
  }
  return true;
}

WbaConformanceHarness::WbaConformanceHarness(const WbaConformanceSuite& suite)
    : thread_system_(new NullThreadSystem),
      timer_(thread_system_->NewMutex(), suite.now_unix_sec * Timer::kSecondMs),
      file_system_(thread_system_.get(), &timer_) {
  EXPECT_TRUE(file_system_.WriteFile(kKeyFile, suite.jwks, &handler_));
  WebBotAuthServiceConfig config;
  config.verified_bots = suite.verified_bots;
  config.key_directory_file = kKeyFile;
  service_ = std::make_unique<WebBotAuthService>(
      config, &file_system_, &timer_, &handler_, /*metadata_cache=*/nullptr,
      /*statistics=*/nullptr);
}

WbaConformanceHarness::~WbaConformanceHarness() = default;

void ExpectWbaConformance(const WbaConformanceVector& vector,
                          const webbotauth::WbaOutcome& outcome) {
  EXPECT_EQ(vector.verdict, webbotauth::VerdictToken(outcome.verdict))
      << vector.name;
  EXPECT_EQ(vector.label, WebBotAuthService::Label(outcome)) << vector.name;
  EXPECT_EQ(vector.other_signature, outcome.other_signature) << vector.name;
  EXPECT_EQ(vector.reason, outcome.reason) << vector.name;
}

}  // namespace net_instaweb

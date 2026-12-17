// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// FetchHttps keywords are whole comma-separated tokens: a keyword that only
// contains another one, or a value that merely mentions one, must not turn
// it on.

#include "pagespeed/system/https_fetch_options.h"

#include "pagespeed/kernel/base/string.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

using Opt = HttpsFetchOptions;

uint32 ParseOk(StringPiece directive) {
  uint32 options = 0xffffffff;
  GoogleString error;
  EXPECT_TRUE(Opt::Parse(directive, &options, &error)) << directive;
  EXPECT_EQ("", error) << directive;
  return options;
}

bool ParseFails(StringPiece directive) {
  uint32 options = 0;
  GoogleString error;
  bool ok = Opt::Parse(directive, &options, &error);
  if (!ok) {
    EXPECT_NE("", error) << directive;
  }
  return !ok;
}

TEST(HttpsFetchOptionsTest, EmptyMeansNothingEnabled) {
  EXPECT_EQ(0u, ParseOk(""));
}

TEST(HttpsFetchOptionsTest, EnableAndDisable) {
  EXPECT_EQ(Opt::kEnableHttps, ParseOk("enable"));
  EXPECT_EQ(0u, ParseOk("disable"));
  EXPECT_EQ(0u, ParseOk("enable,disable"));
  EXPECT_EQ(Opt::kEnableHttps, ParseOk("disable,enable"));
}

TEST(HttpsFetchOptionsTest, CertificateKeywordsDoNotEnableHttps) {
  // As on the curl fetcher: certificate keywords alone leave https off.
  EXPECT_EQ(Opt::kAllowSelfSigned, ParseOk("allow_self_signed"));
  EXPECT_EQ(Opt::kAllowSelfSigned, ParseOk("disable,allow_self_signed"));
  EXPECT_EQ(Opt::kAllowUnknownCertificateAuthority,
            ParseOk("allow_unknown_certificate_authority"));
  EXPECT_EQ(Opt::kAllowCertificateNotYetValid,
            ParseOk("allow_certificate_not_yet_valid"));
}

TEST(HttpsFetchOptionsTest, Combinations) {
  EXPECT_EQ(Opt::kEnableHttps | Opt::kAllowSelfSigned,
            ParseOk("enable,allow_self_signed"));
  EXPECT_EQ(Opt::kEnableHttps | Opt::kAllowSelfSigned |
                Opt::kAllowUnknownCertificateAuthority |
                Opt::kAllowCertificateNotYetValid,
            ParseOk("enable,allow_self_signed,"
                    "allow_unknown_certificate_authority,"
                    "allow_certificate_not_yet_valid"));
}

TEST(HttpsFetchOptionsTest, CaseAndWhitespaceAreIgnored) {
  EXPECT_EQ(Opt::kEnableHttps | Opt::kAllowSelfSigned,
            ParseOk(" Enable , ALLOW_SELF_SIGNED "));
  // Empty items between commas are skipped.
  EXPECT_EQ(Opt::kEnableHttps, ParseOk("enable,,"));
}

TEST(HttpsFetchOptionsTest, KeywordsMatchAsWholeTokensOnly) {
  // A value that contains a keyword as a substring is not that keyword.
  EXPECT_TRUE(ParseFails("enable,allow_self_signed_no"));
  EXPECT_TRUE(ParseFails("enable,no_allow_self_signed"));
  EXPECT_TRUE(ParseFails("enable allow_self_signed"));
  EXPECT_TRUE(ParseFails("enable;allow_self_signed"));
  EXPECT_TRUE(ParseFails("enabled"));
  EXPECT_TRUE(ParseFails("bogus"));
}

}  // namespace
}  // namespace net_instaweb

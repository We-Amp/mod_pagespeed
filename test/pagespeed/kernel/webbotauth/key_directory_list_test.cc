// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/webbotauth/key_directory_list.h"

#include <set>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

std::vector<GoogleString> Sources(StringPiece urls, StringPiece host = "") {
  std::vector<KeyDirectoryEntry> entries;
  GoogleString error;
  EXPECT_TRUE(ParseKeyDirectoryList(urls, host, &entries, &error))
      << urls << ": " << error;
  std::vector<GoogleString> sources;
  sources.reserve(entries.size());
  for (const KeyDirectoryEntry& entry : entries) {
    sources.push_back(entry.source);
  }
  return sources;
}

GoogleString Refusal(StringPiece urls, StringPiece host = "") {
  std::vector<KeyDirectoryEntry> entries;
  GoogleString error;
  EXPECT_FALSE(ParseKeyDirectoryList(urls, host, &entries, &error)) << urls;
  return error;
}

TEST(KeyDirectoryListTest, EmptyIsNoDirectory) {
  EXPECT_TRUE(Sources("").empty());
  EXPECT_TRUE(Sources("  \t ").empty());
}

TEST(KeyDirectoryListTest, EachEntryIsNamedByItsHost) {
  std::vector<KeyDirectoryEntry> entries;
  GoogleString error;
  ASSERT_TRUE(ParseKeyDirectoryList(
      " https://Keys.A.test/.well-known/http-message-signatures-directory ,"
      "HTTPS://b.test:8443?x,https://[2001:db8::1]:443/j,https://c.test",
      "", &entries, &error))
      << error;
  ASSERT_EQ(4u, entries.size());
  EXPECT_EQ("https://Keys.A.test/.well-known/http-message-signatures-directory",
            entries[0].url);
  EXPECT_EQ("keys.a.test", entries[0].source);
  EXPECT_EQ("HTTPS://b.test:8443?x", entries[1].url);
  EXPECT_EQ("b.test", entries[1].source);
  EXPECT_EQ("[2001:db8::1]", entries[2].source);
  EXPECT_EQ("c.test", entries[3].source);
}

TEST(KeyDirectoryListTest, AHostOverrideNamesASingleDirectory) {
  EXPECT_EQ(std::vector<GoogleString>({"signer.test"}),
            Sources("https://203.0.113.7:9443/jwks.json", "signer.test"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test/k,https://b.test/k", "signer.test")
                .find("more than one key directory"));
}

TEST(KeyDirectoryListTest, RefusesWhatCannotBeFetched) {
  EXPECT_NE(GoogleString::npos,
            Refusal("http://a.test/k").find("is not an https URL"));
  EXPECT_NE(GoogleString::npos, Refusal("a.test/k").find("is not an https"));
  EXPECT_NE(GoogleString::npos, Refusal("https:///k").find("has no host"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://u:p@a.test/k").find("names user information"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test:x/k").find("has no valid port"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test:1234567/k").find("has no valid port"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a b.test/k").find("contains a space"));
  EXPECT_NE(GoogleString::npos, Refusal("https://a.test/k https://b.test/k")
                                    .find("separate URLs with commas"));
  EXPECT_NE(GoogleString::npos, Refusal("https://a!.test/k").find("host"));
  EXPECT_NE(GoogleString::npos, Refusal("https://[]/k").find("host"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test/k,").find("has an empty entry"));
  EXPECT_NE(GoogleString::npos,
            Refusal(",https://a.test/k").find("has an empty entry"));
}

// Each directory's keys are cached under its source name, so two
// directories cannot share one.
TEST(KeyDirectoryListTest, RefusesTwoDirectoriesOnOneHost) {
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test/one,https://A.TEST:8443/two")
                .find("two directories on host \"a.test\""));
}

TEST(KeyDirectoryListTest, AFinalDotNamesTheSameHost) {
  EXPECT_EQ(std::vector<GoogleString>({"a.test", "b.test"}),
            Sources("https://a.test./k,https://B.test.:8443/k"));
  EXPECT_NE(GoogleString::npos,
            Refusal("https://a.test/k,https://a.test./j")
                .find("two directories on host \"a.test\""));
  EXPECT_NE(GoogleString::npos, Refusal("https://./k").find("has no host"));
}

// The allowlist is matched against the URL as written: a final dot in the
// host has to be on the allowlist too.
TEST(KeyDirectoryListTest, TheAllowlistMatchesTheHostAsWritten) {
  const std::set<GoogleString> plain = {"https://a.test"};
  const std::set<GoogleString> dotted = {"https://a.test."};
  EXPECT_TRUE(IsAllowlistedHttpsUrl("https://A.test/k", plain));
  EXPECT_TRUE(IsAllowlistedHttpsUrl("https://a.test:443/k", plain));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("https://a.test:8443/k", plain));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("http://a.test/k", {"http://a.test"}));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("https://a.test./k", plain));
  EXPECT_TRUE(IsAllowlistedHttpsUrl("https://a.test./k", dotted));
  EXPECT_FALSE(IsAllowlistedHttpsUrl("https://a.test/k", dotted));
}

TEST(KeyDirectoryListTest, APortIsOneTo65535) {
  EXPECT_EQ(std::vector<GoogleString>({"a.test", "b.test"}),
            Sources("https://a.test:1/k,https://b.test:65535/k"));
  for (const char* url :
       {"https://a.test:/k", "https://a.test:0/k", "https://a.test:65536/k",
        "https://a.test:99999/k", "https://[::1]:/k", "https://a.test:+1/k"}) {
    EXPECT_NE(GoogleString::npos, Refusal(url).find("has no valid port"))
        << url;
  }
}

TEST(KeyDirectoryListTest, ParsesTheAllowlist) {
  EXPECT_EQ(std::set<GoogleString>({"https://a.test", "https://b.test:8443"}),
            ParseKeyDirectoryAllowlist(
                " https://a.test ,, https://b.test:8443,https://a.test"));
  EXPECT_TRUE(ParseKeyDirectoryAllowlist(" , ").empty());
}

TEST(KeyDirectoryListTest, CapsTheNumberOfDirectories) {
  GoogleString urls;
  for (size_t i = 0; i < kMaxKeyDirectories; ++i) {
    if (!urls.empty()) urls += ",";
    StrAppend(&urls, "https://k", IntegerToString(static_cast<int>(i)),
              ".test/j");
  }
  EXPECT_EQ(kMaxKeyDirectories, Sources(urls).size());
  StrAppend(&urls, ",https://one-more.test/j");
  EXPECT_NE(GoogleString::npos,
            Refusal(urls).find("more than 16 key directories"));
}

TEST(KeyDirectoryListTest, AnInternationalizedHostIsAHost) {
  const GoogleString host =
      "b\xc3\xbc"
      "cher.test";
  EXPECT_EQ(std::vector<GoogleString>({host}),
            Sources(StrCat("https://", host, "/jwks")));
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

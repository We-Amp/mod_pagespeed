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

// The masking of query values on a public admin console.  The cases of
// MaskQueryValues are the optimizer's own: the two rules must stay alike.

#include "pagespeed/system/query_mask.h"

#include <cstddef>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/admin_path_shortener.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

TEST(QueryMaskTest, KeepsAUrlWithoutAQuery) {
  EXPECT_EQ(MaskQueryValues(""), "");
  EXPECT_EQ(MaskQueryValues("/a/b.css"), "/a/b.css");
}

TEST(QueryMaskTest, MasksEveryValueAndKeepsTheNames) {
  EXPECT_EQ(MaskQueryValues("/p?id=42&name=x"), "/p?id=***&name=***");
  EXPECT_EQ(MaskQueryValues("https://h/p?id=42"), "https://h/p?id=***");
  EXPECT_EQ(MaskQueryValues("/p?a[0].b-c_d~e=1&_x=2"),
            "/p?a[0].b-c_d~e=***&_x=***");
  EXPECT_EQ(MaskQueryValues("/p?a=1=2;b=3"), "/p?a=***;b=***");
}

TEST(QueryMaskTest, MasksAPartWithoutAName) {
  EXPECT_EQ(MaskQueryValues("/p?abc123"), "/p?***");
  EXPECT_EQ(MaskQueryValues("/p?=abc&x"), "/p?***&***");
  EXPECT_EQ(MaskQueryValues("/p?a1;b=2"), "/p?***;b=***");
  EXPECT_EQ(MaskQueryValues("/p?b=2;a1&c=3"), "/p?b=***;***&c=***");
}

// Text that ends in '=' may be a value with padding, not a name.
TEST(QueryMaskTest, MasksAPartThatEndsInEqualsSigns) {
  EXPECT_EQ(MaskQueryValues("/p?a="), "/p?***");
  EXPECT_EQ(MaskQueryValues("/p?dG9rZW4="), "/p?***");
  EXPECT_EQ(MaskQueryValues("/p?c2VjcmV0MQ=="), "/p?***");
  EXPECT_EQ(MaskQueryValues("/p?c2VjcmV0MQ==&a=1"), "/p?***&a=***");
  EXPECT_EQ(MaskQueryValues("/p?c2VjcmV0MQ==;a=1"), "/p?***;a=***");
  EXPECT_EQ(MaskQueryValues("/p?a==1"), "/p?***");
}

TEST(QueryMaskTest, MasksANameThatMayBeAValue) {
  for (const char* url :
       {"/p?id%3Dsecret=1", "/p?a%26b=1", "/p?a%3Bb=1", "/p?ab+cd=1",
        "/p?ab/cd=1", "/p?12345=1", "/p?me@example.com=1", "/p?a b=1",
        "/p?a\xC3\xA9=1"}) {
    EXPECT_EQ(MaskQueryValues(url), "/p?***") << url;
  }
}

TEST(QueryMaskTest, MasksALongName) {
  EXPECT_EQ(MaskQueryValues("/p?" + GoogleString(32, 'a') + "=1"),
            "/p?" + GoogleString(32, 'a') + "=***");
  EXPECT_EQ(MaskQueryValues("/p?" + GoogleString(33, 'a') + "=1"), "/p?***");
}

TEST(QueryMaskTest, KeepsTheSeparators) {
  EXPECT_EQ(MaskQueryValues("/p?"), "/p?");
  EXPECT_EQ(MaskQueryValues("/p?&a=1&&b=2&"), "/p?&a=***&&b=***&");
  EXPECT_EQ(MaskQueryValues("/p?;a=1;&b=2;"), "/p?;a=***;&b=***;");
}

TEST(QueryMaskTest, MasksAfterTheFirstQuestionMark) {
  EXPECT_EQ(MaskQueryValues("/p?next=/q?id=1"), "/p?next=***");
}

// A console that shows a masked URL may mask it again.
TEST(QueryMaskTest, KeepsAMaskedUrl) {
  for (const char* url : {"/p?id=42&x", "/p?dG9rZW4=;b=1"}) {
    const GoogleString masked = MaskQueryValues(url);
    EXPECT_EQ(MaskQueryValues(masked), masked);
  }
}

TEST(QueryMaskTest, MasksEveryQueryInAText) {
  EXPECT_EQ(MaskQueryValuesInText("no query here"), "no query here");
  EXPECT_EQ(MaskQueryValuesInText("Is it so? Yes."), "Is it so? Yes.");
  EXPECT_EQ(MaskQueryValuesInText(
                "Fetch of http://h/a?id=1&x failed, see \"/b?k=2\" and "
                "<i>/c?z</i>\n/d?q=it's`3\tend?"),
            "Fetch of http://h/a?id=***&*** failed, see \"/b?k=***\" and "
            "<i>/c?***</i>\n/d?q=***\tend?");
}

TEST(QueryMaskTest, MasksTheUserInfoOfUrlsInAText) {
  EXPECT_EQ(MaskQueryValuesInText("Got https://u:p@h/c?k=1 and redis://u@h:1, "
                                  "not http://h/@a or me@h"),
            "Got https://***@h/c?k=*** and redis://***@h:1, "
            "not http://h/@a or me@h");
  EXPECT_EQ(MaskQueryValuesInText("http://a,http://u:p@b"),
            "http://a,http://***@b");
  EXPECT_EQ(MaskQueryValuesInText("http://"), "http://");
}

// The same rule, written with a search from the current place in every round.
GoogleString MaskInTextSlowly(StringPiece text) {
  auto ends = [](char c) {
    return static_cast<unsigned char>(c) <= ' ' || c == '\x7f' || c == '"' ||
           c == '<' || c == '>';
  };
  GoogleString out;
  while (true) {
    const size_t query = text.find('?');
    const size_t scheme = text.find("://");
    if (scheme < query) {
      StrAppend(&out, text.substr(0, scheme + 3));
      text.remove_prefix(scheme + 3);
      size_t end = 0;
      while (end < text.size() && !ends(text[end]) && text[end] != '/' &&
             text[end] != '?' && text[end] != '#') {
        ++end;
      }
      const size_t at = text.substr(0, end).rfind('@');
      if (at != StringPiece::npos && at > 0) {
        StrAppend(&out, "***");
        text.remove_prefix(at);
      }
      continue;
    }
    if (query == StringPiece::npos) break;
    StrAppend(&out, text.substr(0, query));
    text.remove_prefix(query);
    size_t end = 0;
    while (end < text.size() && !ends(text[end])) ++end;
    StrAppend(&out, MaskQueryValues(text.substr(0, end)));
    text.remove_prefix(end);
  }
  StrAppend(&out, text);
  return out;
}

TEST(QueryMaskTest, MasksEveryTextAsTheSlowWayDoes) {
  // Every text of up to seven of these.
  const StringPiece kPieces[] = {"?", "://", "/", "@", "a", "b=1", "&", " "};
  int counts[8] = {0};
  for (int number = 1; number < (1 << 21); ++number) {
    GoogleString text;
    for (int rest = number; rest > 0; rest >>= 3) {
      StrAppend(&text, kPieces[rest & 7]);
      ++counts[rest & 7];
    }
    ASSERT_EQ(MaskQueryValuesInText(text), MaskInTextSlowly(text)) << text;
  }
  for (int count : counts) EXPECT_GT(count, 0);
}

TEST(QueryMaskTest, ReadsATextOnlyOnceForEachSearch) {
  for (StringPiece piece :
       {"://", "?", "? ", "://a ", "://u@h ", "http://h/a?b=1 ", "a"}) {
    GoogleString text;
    while (text.size() < 50000) StrAppend(&text, piece);
    size_t searched = 0;
    EXPECT_EQ(MaskQueryValuesInText(text, &searched), MaskInTextSlowly(text));
    EXPECT_GE(searched, text.size() / 2) << piece;
    EXPECT_LE(searched, 2 * text.size()) << piece;
  }
}

TEST(QueryMaskTest, MasksTheSecretsOfUrlsInAConfiguration) {
  const struct {
    const char* in;
    const char* out;
  } kCases[] = {
      {"  RemoteConfigurationUrl (rcu)  https://h/c?token=s1&s2\n  A (a)  1\n",
       "  RemoteConfigurationUrl (rcu)  https://h/c?token=***&***\n"
       "  A (a)  1\n"},
      {"HTTP://u:p@h:80/a", "HTTP://***@h:80/a"},
      {"redis://u:p@h/0?x=1", "redis://***@h/0?x=1"},
      {"http://a/,http://u@b/?k=1 c", "http://a/,http://***@b/?k=*** c"},
      {"http://a/@b?next=http://u:p@c/", "http://a/@b?next=***"},
      // Wildcards are no queries.
      {"Disallow */a?.js*", "Disallow */a?.js*"},
      {"/a?v=* *?", "/a?v=* *?"},
      {"http://*.h/a?v=1", "http://*.h/a?v=1"},
      {"http://u:p@*.h/a?b", "http://***@*.h/a?b"},
      {"http://*.a/,http://b/?k=1", "http://*.a/,http://b/?k=***"},
      {"http://", "http://"},
      {"http://h?", "http://h?"},
  };
  for (const auto& c : kCases) {
    EXPECT_EQ(MaskUrlSecretsInConfig(c.in), c.out);
  }
}

TEST(QueryMaskTest, MasksEveryStringOfAJsonObject) {
  GoogleString out;
  ASSERT_TRUE(MaskQueryValuesInJson(
      "{\"path\":\"/p?a=x\\\"y z\",\"n\":1,"
      "\"list\":[\"see http:\\/\\/h\\/\\u003fb=1 now\"]}",
      &out));
  EXPECT_EQ(out,
            "{\"list\":[\"see http://h/?b=*** now\"],\"n\":1,"
            "\"path\":\"/p?a=***\"}");
  EXPECT_FALSE(MaskQueryValuesInJson("{\"path\":\"/p?a=1", &out));
  EXPECT_FALSE(MaskQueryValuesInJson("", &out));
}

}  // namespace
}  // namespace net_instaweb

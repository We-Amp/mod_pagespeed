// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// Smoke test for the ada WHATWG URL parser as this tree builds it
// (//third_party:ada.BUILD): parsing, resolution against a base, IDN hosts
// and the IPv4 number forms, with the answers the URL Standard gives.
//
// The same rows can be run through GoogleUrl instead, to see where the two
// parsers answer differently:
//
//   bazel test //test/pagespeed/kernel/http:ada_smoke_test \
//       --copt=-DADA_SMOKE_TEST_ON_GOOGLEURL
//
// GoogleUrl is built without ICU, so the IDN rows fail there.

#include <string>
#include <string_view>

#include "test/pagespeed/kernel/base/gtest.h"

#ifdef ADA_SMOKE_TEST_ON_GOOGLEURL
#include "pagespeed/kernel/http/google_url.h"
#else
#include "ada.h"
#endif

namespace net_instaweb {
namespace {

struct Parsed {
  bool valid = false;
  std::string href;
};

#ifdef ADA_SMOKE_TEST_ON_GOOGLEURL

Parsed Parse(std::string_view input, const char* base) {
  Parsed out;
  GoogleUrl url;
  if (base == nullptr) {
    url.Reset(StringPiece(input.data(), input.size()));
  } else {
    GoogleUrl base_url(base);
    if (!base_url.IsWebValid()) {
      return out;
    }
    url.Reset(base_url, StringPiece(input.data(), input.size()));
  }
  out.valid = url.IsWebValid();
  if (out.valid) {
    StringPiece spec = url.Spec();
    out.href.assign(spec.data(), spec.size());
  }
  return out;
}

#else

Parsed Parse(std::string_view input, const char* base) {
  Parsed out;
  ada::result<ada::url_aggregator> url;
  if (base == nullptr) {
    url = ada::parse<ada::url_aggregator>(input);
  } else {
    ada::result<ada::url_aggregator> base_url =
        ada::parse<ada::url_aggregator>(base);
    if (!base_url) {
      return out;
    }
    url = ada::parse<ada::url_aggregator>(input, &*base_url);
  }
  out.valid = url.has_value();
  if (out.valid) {
    out.href = std::string(url->get_href());
  }
  return out;
}

#endif

struct Row {
  const char* base;  // nullptr: parse `input` as an absolute URL.
  const char* input;
  const char* href;  // nullptr: the input does not parse.
};

void ExpectRows(const Row* rows, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    const Row& row = rows[i];
    SCOPED_TRACE(
        std::string("input: ") + row.input +
        (row.base == nullptr ? "" : std::string(" base: ") + row.base));
    Parsed parsed = Parse(row.input, row.base);
    if (row.href == nullptr) {
      EXPECT_FALSE(parsed.valid) << parsed.href;
    } else {
      EXPECT_TRUE(parsed.valid);
      EXPECT_EQ(row.href, parsed.href);
    }
  }
}

TEST(AdaSmokeTest, Parse) {
  static const Row kRows[] = {
      {nullptr, "http://example.com", "http://example.com/"},
      {nullptr, "HTTPS://User:Pass@Example.COM:443/a/../b/./c?q=1#f",
       "https://User:Pass@example.com/b/c?q=1#f"},
      {nullptr, "http://example.com:8080/x%20y",
       "http://example.com:8080/x%20y"},
      {nullptr, "http://example.com/a b", "http://example.com/a%20b"},
      {nullptr, "http://exa mple.com/", nullptr},
      {nullptr, "http://", nullptr},
      {nullptr, "not a url", nullptr},
  };
  ExpectRows(kRows, sizeof(kRows) / sizeof(kRows[0]));
}

TEST(AdaSmokeTest, Resolve) {
  static const char kBase[] = "http://example.com/a/b/c.html?x=1#y";
  static const Row kRows[] = {
      {kBase, "d.css", "http://example.com/a/b/d.css"},
      {kBase, "../d/e.css", "http://example.com/a/d/e.css"},
      {kBase, "../../../../d", "http://example.com/d"},
      {kBase, "/root.js", "http://example.com/root.js"},
      {kBase, "//cdn.example.org/x.js", "http://cdn.example.org/x.js"},
      {kBase, "?z=2", "http://example.com/a/b/c.html?z=2"},
      {kBase, "#frag", "http://example.com/a/b/c.html?x=1#frag"},
      {kBase, "", "http://example.com/a/b/c.html?x=1"},
      {kBase, "https://other.example/p", "https://other.example/p"},
      {kBase, "http://[::1", nullptr},
  };
  ExpectRows(kRows, sizeof(kRows) / sizeof(kRows[0]));
}

TEST(AdaSmokeTest, Idn) {
  static const Row kRows[] = {
      {nullptr,
       "http://b\xC3\xBC"
       "cher.example/",
       "http://xn--bcher-kva.example/"},
      {nullptr,
       "http://B\xC3\x9C"
       "CHER.example/",
       "http://xn--bcher-kva.example/"},
      {nullptr,
       "http://\xE4\xBE\x8B\xE3\x81\x88.\xE3\x83\x86\xE3\x82\xB9\xE3\x83\x88/",
       "http://xn--r8jz45g.xn--zckzah/"},
      {"http://example.com/",
       "//b\xC3\xBC"
       "cher.example/p",
       "http://xn--bcher-kva.example/p"},
      {nullptr, "http://xn--bcher-kva.example/",
       "http://xn--bcher-kva.example/"},
  };
  ExpectRows(kRows, sizeof(kRows) / sizeof(kRows[0]));
}

TEST(AdaSmokeTest, Ipv4Forms) {
  static const Row kRows[] = {
      {nullptr, "http://127.0.0.1/", "http://127.0.0.1/"},
      {nullptr, "http://0x7f.1/", "http://127.0.0.1/"},
      {nullptr, "http://2130706433/", "http://127.0.0.1/"},
      {nullptr, "http://0177.0.0.1/", "http://127.0.0.1/"},
      {nullptr, "http://127.1/", "http://127.0.0.1/"},
      {nullptr, "http://192.168.0.257/", nullptr},
      {nullptr, "http://1.2.3.4.5/", nullptr},
  };
  ExpectRows(kRows, sizeof(kRows) / sizeof(kRows[0]));
}

}  // namespace
}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Every row of the shared URL corpus (testdata/url-corpus-v1.tsv) through
// GoogleUrl, once per URL parser: on ada the answer must be the corpus's
// `valid`/`href`, on googleurl the reference file's `gurl_valid`/`gurl_href`.
// A row's input is parsed on its own, or resolved against its base when it
// has one; an invalid base makes the row invalid.
//
// A row may be given an override (kOverrides below) when GoogleUrl is meant
// to answer differently from the bare parser, with the reason. There are
// none today, and an http(s) row may never have one on ada.
//
// Two properties hold for every row on both parsers:
//   * IsWebValid() is true exactly for a valid http or https URL;
//   * a valid http(s) URL's Spec(), parsed again, is valid and gives the
//     same Spec(): callers that store a Spec() and parse it later (cache
//     keys, rewritten resource names) must get the same URL back.
//
// The C++ port of the corpus generator's class rule (url_difference_class.h,
// used by the differential fuzz mode) must give each row its `class`.

#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#include "pagespeed/kernel/http/url_difference_class.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_corpus_test_util.h"

namespace net_instaweb {
namespace {

using url_corpus::Row;

// Rows where GoogleUrl's answer on one parser is meant to differ from the
// corpus column for that parser: {parser name, row id} -> reason.
const std::map<std::pair<GoogleString, GoogleString>, GoogleString>&
Overrides() {
  static const auto* const kOverrides =
      new std::map<std::pair<GoogleString, GoogleString>, GoogleString>{};
  return *kOverrides;
}

// Failures printed per test before the rest are only counted.
constexpr int kMaxReported = 25;

// A row is an http(s) row unless the corpus puts it in the non-web-scheme
// class (its input, or its base, has another scheme).
bool IsHttpRow(const Row& row) { return row.cls != "non-web-scheme"; }

GoogleString Show(StringPiece s) {
  static constexpr char kHex[] = "0123456789abcdef";
  GoogleString out;
  for (const char c : s) {
    const auto u = static_cast<unsigned char>(c);
    if (u >= 0x20 && u < 0x7f && c != '\\') {
      out.push_back(c);
    } else {
      out.append("\\x");
      out.push_back(kHex[u >> 4]);
      out.push_back(kHex[u & 0x0f]);
    }
  }
  return out;
}

class UrlCorpusTest : public testing::TestWithParam<const UrlBackendOps*> {
 protected:
  UrlCorpusTest() : backend_(GetParam()) {}

  bool IsAda() const { return GetParam() == &kAdaUrlBackend; }

  static void SetUpTestSuite() {
    rows_ = new std::vector<Row>(url_corpus::ReadCorpus());
  }
  static void TearDownTestSuite() {
    delete rows_;
    rows_ = nullptr;
  }

  // The row's input, parsed on its own or resolved against its base.
  static std::unique_ptr<GoogleUrl> Parse(const Row& row) {
    if (!row.has_base) {
      return std::make_unique<GoogleUrl>(row.input);
    }
    GoogleUrl base(row.base);
    return std::make_unique<GoogleUrl>(base, row.input);
  }

  bool ExpectedValid(const Row& row) const {
    return IsAda() ? row.valid : row.gurl_valid;
  }
  const GoogleString& ExpectedHref(const Row& row) const {
    return IsAda() ? row.href : row.gurl_href;
  }

  static const std::vector<Row>& rows() { return *rows_; }

 private:
  ScopedUrlBackendForTesting backend_;
  static std::vector<Row>* rows_;
};

std::vector<Row>* UrlCorpusTest::rows_ = nullptr;

INSTANTIATE_TEST_SUITE_P(
    UrlBackends, UrlCorpusTest,
    testing::Values(&kGurlUrlBackend, &kAdaUrlBackend),
    [](const testing::TestParamInfo<const UrlBackendOps*>& info) {
      return GoogleString(info.param == &kAdaUrlBackend ? "Ada" : "Gurl");
    });

// The runner reads only the files the checksums pin.
TEST_P(UrlCorpusTest, ChecksumsMatch) {
  url_corpus::ExpectChecksum(url_corpus::kCorpusName);
  url_corpus::ExpectChecksum(url_corpus::kGurlName);
}

TEST_P(UrlCorpusTest, EveryRowGivesTheParsersAnswer) {
  ASSERT_FALSE(rows().empty());
  const GoogleString parser = GetParam()->name;
  int mismatches = 0;
  int overridden = 0;
  int overridden_http = 0;
  std::map<GoogleString, int> mismatches_per_class;
  for (const Row& row : rows()) {
    const auto it = Overrides().find(std::make_pair(parser, row.id));
    if (it != Overrides().end()) {
      ++overridden;
      if (IsHttpRow(row)) {
        ++overridden_http;
      }
      continue;
    }
    std::unique_ptr<GoogleUrl> url = Parse(row);
    const bool valid = url->IsAnyValid();
    const GoogleString href = valid ? url->Spec().as_string() : GoogleString();
    if (valid == ExpectedValid(row) && href == ExpectedHref(row)) {
      continue;
    }
    ++mismatches;
    ++mismatches_per_class[row.cls];
    if (mismatches <= kMaxReported) {
      ADD_FAILURE() << "row " << row.id << " (" << row.cls << ", " << row.source
                    << ") base=\"" << Show(row.base) << "\" input=\""
                    << Show(row.input) << "\": expected "
                    << (ExpectedValid(row) ? "valid \"" : "invalid \"")
                    << Show(ExpectedHref(row)) << "\", got "
                    << (valid ? "valid \"" : "invalid \"") << Show(href)
                    << "\"";
    }
  }
  printf("%s: %zu rows, %d mismatches, %d overrides (%d on http(s) rows)\n",
         parser.c_str(), rows().size(), mismatches, overridden,
         overridden_http);
  for (const auto& entry : mismatches_per_class) {
    printf("  mismatches in class %s: %d\n", entry.first.c_str(), entry.second);
  }
  EXPECT_EQ(0, mismatches);
  if (IsAda()) {
    EXPECT_EQ(0, overridden_http) << "an http(s) row has an override on ada";
  }
}

TEST_P(UrlCorpusTest, IsWebValidMeansValidHttp) {
  int failures = 0;
  for (const Row& row : rows()) {
    std::unique_ptr<GoogleUrl> url = Parse(row);
    const bool http =
        url->IsAnyValid() && url_corpus::IsHttpScheme(url->UncheckedSpec());
    if (url->IsWebValid() != http && ++failures <= kMaxReported) {
      ADD_FAILURE() << "row " << row.id << ": IsWebValid() is "
                    << url->IsWebValid() << " for \""
                    << Show(url->UncheckedSpec()) << "\"";
    }
  }
  EXPECT_EQ(0, failures);
}

// A valid http(s) URL's Spec() is stored and parsed again in many places
// (cache keys, rewritten resource names, the input resource cache key).
// Parsed again it must be valid http(s), with the same Spec().
TEST_P(UrlCorpusTest, ValidHttpSpecReparsesToItself) {
  int checked = 0;
  int failures = 0;
  for (const Row& row : rows()) {
    std::unique_ptr<GoogleUrl> url = Parse(row);
    if (!url->IsWebValid()) {
      continue;
    }
    ++checked;
    const GoogleString spec = url->Spec().as_string();
    GoogleUrl again(spec);
    if (again.IsWebValid() && again.Spec() == spec) {
      continue;
    }
    if (++failures <= kMaxReported) {
      ADD_FAILURE() << "row " << row.id << ": \"" << Show(spec)
                    << "\" parses again as "
                    << (again.IsWebValid() ? "\"" : "invalid \"")
                    << Show(again.UncheckedSpec()) << "\"";
    }
  }
  printf("%s: %d valid http(s) specs parsed again, %d failures\n",
         GetParam()->name, checked, failures);
  EXPECT_LT(0, checked);
  EXPECT_EQ(0, failures);
}

// The differential fuzz mode tells an expected difference from a new one
// with UrlDifferenceClass(); it must name the class the generator gave each
// row.
TEST(UrlCorpusClassTest, ClassifierAgreesWithTheCorpus) {
  const std::vector<Row> rows = url_corpus::ReadCorpus();
  ASSERT_FALSE(rows.empty());
  int failures = 0;
  for (const Row& row : rows) {
    const StringPiece base(row.base);
    const GoogleString cls =
        UrlDifferenceClass(row.has_base ? &base : nullptr, row.input);
    if (cls != row.cls && ++failures <= kMaxReported) {
      ADD_FAILURE() << "row " << row.id << " base=\"" << Show(row.base)
                    << "\" input=\"" << Show(row.input) << "\": class " << cls
                    << ", corpus says " << row.cls;
    }
  }
  EXPECT_EQ(0, failures);
}

}  // namespace
}  // namespace net_instaweb

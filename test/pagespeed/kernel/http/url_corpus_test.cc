// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Every row of the shared URL corpus (testdata/url-corpus-v2.tsv) through
// GoogleUrl, once per URL parser: on ada the answer must be the corpus's
// `valid`/`href`, on googleurl the reference file's `gurl_valid`/`gurl_href`.
// A row's input is parsed on its own, or resolved against its base when it
// has one; an invalid base makes the row invalid.
//
// A row of the long-host class is held to a rule instead
// (tools/url-corpus/README.md):
//   * on ada, GoogleUrl refuses a URL when either of two host spans is
//     longer than kMaxHostSpan (pagespeed/kernel/http/google_url_ada.cc):
//     the written span, the input's host span as HostSpanTooLong measures
//     it before parsing (AdaHostSpanTooLongForTest), and the href span, the
//     host span of what ada wrote (SerializedHostSpanTooLong).  So its
//     answer must be a refusal when the input's written span or the host
//     span of ada's href is over the bound, and ada's answer otherwise
//     (LongHostRuleHolds());
//   * on googleurl the answer must still be the reference file's, and that
//     is ada's answer or, when the input's host holds a non-ASCII byte, a
//     refusal: the googleurl the module builds (system_icu=0) has no IDNA,
//     and it puts no bound on the host span (GurlLongHostRuleHolds()).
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

#include <cstddef>
#include <cstdio>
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

// The rows that may not have an override on ada: every row outside the
// non-web-scheme class.  These are the http(s) rows and the long-host rows,
// which include rows of the other special schemes (ws, wss, ftp, file): a
// long host is long-host whatever its special scheme.
bool IsHttpRow(const Row& row) { return row.cls != "non-web-scheme"; }

constexpr char kLongHost[] = "long-host";

// The longest host span GoogleUrl accepts on ada: kMaxHostSpan in
// pagespeed/kernel/http/google_url_ada.cc, whose HostSpanTooLong refuses a
// URL whose host span, as written or as serialized, is longer.
constexpr size_t kMaxHostSpan = 1024;

// The long-host rows of url-corpus-v2.tsv GoogleUrl on ada must refuse,
// counted from the rows with the runner's own host span (HostSpanText()),
// and of those, the rows refused for their written span alone (over the
// bound as written, within it as ada serializes it).
constexpr int kLongHostRefusals = 17;
constexpr int kLongHostWrittenOnlyRefusals = 4;

bool IsSpecialScheme(StringPiece scheme) {
  return StringCaseEqual(scheme, "http") || StringCaseEqual(scheme, "https") ||
         StringCaseEqual(scheme, "ws") || StringCaseEqual(scheme, "wss") ||
         StringCaseEqual(scheme, "ftp") || StringCaseEqual(scheme, "file");
}

// The host span of a URL or reference (tools/url-corpus/README.md): what
// follows a special scheme's ':', or a leading "//", and the slashes after
// it, up to the next '/', '\\', '?' or '#', userinfo and port included.
// Empty for a URL of another scheme and for a reference without an
// authority.  The text is read as HostSpanTooLong reads an input: tabs and
// newlines removed, leading C0 controls and spaces skipped.
GoogleString HostSpanText(StringPiece text) {
  GoogleString t;
  for (const char c : text) {
    if (c != '\t' && c != '\n' && c != '\r') {
      t.push_back(c);
    }
  }
  size_t begin = 0;
  while (begin < t.size() && static_cast<unsigned char>(t[begin]) <= 0x20) {
    ++begin;
  }
  const auto is_slash = [](char c) { return c == '/' || c == '\\'; };
  if (begin + 1 < t.size() && is_slash(t[begin]) && is_slash(t[begin + 1])) {
    begin += 2;
  } else {
    const size_t colon = t.find(':', begin);
    if (colon == GoogleString::npos ||
        !IsSpecialScheme(StringPiece(t).substr(begin, colon - begin))) {
      return GoogleString();
    }
    begin = colon + 1;
  }
  while (begin < t.size() && is_slash(t[begin])) {
    ++begin;
  }
  size_t end = t.find_first_of("/\\?#", begin);
  if (end == GoogleString::npos) {
    end = t.size();
  }
  return t.substr(begin, end - begin);
}

// The length of HostSpanText() of a serialized URL.
size_t HostSpan(StringPiece href) { return HostSpanText(href).size(); }

// Whether GoogleUrl on ada must refuse a long-host row: when the written
// span of its input (the backend's own measure, AdaHostSpanTooLongForTest)
// or the href span of ada's answer is longer than kMaxHostSpan.
bool LongHostMustRefuse(const Row& row) {
  return AdaHostSpanTooLongForTest(row.input) ||
         (row.valid && HostSpan(row.href) > kMaxHostSpan);
}

// The long-host rule on ada: for a row of the long-host class, GoogleUrl's
// answer (valid, href) is a refusal when LongHostMustRefuse(), and ada's
// answer otherwise.  Nothing else passes: not a refusal of a row within both
// bounds, nor a URL for a row over either.
bool LongHostRuleHolds(const Row& row, bool valid, const GoogleString& href) {
  if (LongHostMustRefuse(row)) {
    return !valid;
  }
  return valid == row.valid && href == row.href;
}

// Whether the host of the input as written (its host span, HostSpanText(),
// after any userinfo) holds a byte outside ASCII.
bool InputHostIsNonAscii(StringPiece input) {
  const GoogleString span = HostSpanText(input);
  const StringPiece authority(span);
  const size_t at = authority.rfind('@');
  const StringPiece host =
      at == StringPiece::npos ? authority : authority.substr(at + 1);
  for (const char c : host) {
    if (static_cast<unsigned char>(c) >= 0x80) {
      return true;
    }
  }
  return false;
}

// The long-host rule on googleurl: the answer is ada's, or a refusal when
// the input's host holds a non-ASCII byte (the googleurl the module builds,
// with system_icu=0, has no IDNA).  googleurl puts no bound on the host
// span, so a URL over kMaxHostSpan is ada's answer here.
bool GurlLongHostRuleHolds(const Row& row, bool valid,
                           const GoogleString& href) {
  if (valid == row.valid && href == row.href) {
    return true;
  }
  return !valid && InputHostIsNonAscii(row.input);
}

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
  int long_host_rows = 0;
  int long_host_refusals = 0;
  GoogleString refused_ids;
  int required_refusals = 0;
  int written_only_refusals = 0;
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
    if (row.cls == kLongHost) {
      ++long_host_rows;
      long_host_refusals += !valid;
      if (IsAda()) {
        // The written span as the runner measures it, and as the backend
        // does.
        const bool written_over = HostSpan(row.input) > kMaxHostSpan;
        EXPECT_EQ(written_over, AdaHostSpanTooLongForTest(row.input))
            << "row " << row.id << ": the runner and the ada backend measure "
            << "the written span differently";
        const bool href_over = row.valid && HostSpan(row.href) > kMaxHostSpan;
        required_refusals += written_over || href_over;
        written_only_refusals += written_over && !href_over;
        if (LongHostMustRefuse(row)) {
          StrAppend(&refused_ids, " ", row.id);
        }
      }
      const bool holds =
          IsAda() ? LongHostRuleHolds(row, valid, href)
                  : (valid == ExpectedValid(row) && href == ExpectedHref(row) &&
                     GurlLongHostRuleHolds(row, valid, href));
      if (holds) {
        continue;
      }
    } else if (valid == ExpectedValid(row) && href == ExpectedHref(row)) {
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
  printf(
      "%s: %zu rows, %d mismatches, %d overrides (%d on http(s) rows); %d "
      "long-host rows, %d of them refused\n",
      parser.c_str(), rows().size(), mismatches, overridden, overridden_http,
      long_host_rows, long_host_refusals);
  if (IsAda()) {
    printf("long-host rows refused:%s\n", refused_ids.c_str());
  }
  for (const auto& entry : mismatches_per_class) {
    printf("  mismatches in class %s: %d\n", entry.first.c_str(), entry.second);
  }
  EXPECT_EQ(0, mismatches);
  EXPECT_LT(0, long_host_refusals);
  EXPECT_LT(long_host_refusals, long_host_rows);
  if (IsAda()) {
    EXPECT_EQ(kLongHostRefusals, required_refusals);
    EXPECT_EQ(kLongHostWrittenOnlyRefusals, written_only_refusals);
    EXPECT_EQ(0, overridden_http)
        << "a row outside non-web-scheme has an override on ada";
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

// The long-host rule bites in each direction, for both spans: on ada, a
// URL for a row whose written span is over the bound (and its href span
// not) fails, so does a URL for a row whose href span is over it, and so
// does a refusal of a row within both; on googleurl, a refusal of an ASCII
// host fails.
TEST(UrlCorpusLongHostTest, RuleFailsWrongAnswers) {
  const std::vector<Row> rows = url_corpus::ReadCorpus();
  ASSERT_FALSE(rows.empty());
  int within = 0;
  int written_over = 0;
  int href_over = 0;
  int ascii = 0;
  for (const Row& row : rows) {
    if (row.cls != kLongHost || !row.valid) {
      continue;
    }
    if (!LongHostMustRefuse(row)) {
      ++within;
      EXPECT_TRUE(LongHostRuleHolds(row, true, row.href)) << row.id;
      EXPECT_FALSE(LongHostRuleHolds(row, false, GoogleString()))
          << "row " << row.id << ": a refusal within both bounds passed";
    } else {
      ++(HostSpan(row.href) > kMaxHostSpan ? href_over : written_over);
      EXPECT_TRUE(LongHostRuleHolds(row, false, GoogleString())) << row.id;
      EXPECT_FALSE(LongHostRuleHolds(row, true, row.href))
          << "row " << row.id << ": a URL over a bound passed";
    }
    if (!InputHostIsNonAscii(row.input)) {
      ++ascii;
      EXPECT_FALSE(GurlLongHostRuleHolds(row, false, GoogleString()))
          << "row " << row.id << ": a googleurl refusal of an ASCII host "
          << "passed";
    }
  }
  EXPECT_LT(0, within);
  EXPECT_EQ(kLongHostWrittenOnlyRefusals, written_over);
  EXPECT_EQ(kLongHostRefusals - kLongHostWrittenOnlyRefusals, href_over);
  EXPECT_LT(0, ascii);
}

}  // namespace
}  // namespace net_instaweb

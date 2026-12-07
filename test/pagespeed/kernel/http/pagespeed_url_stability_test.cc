// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Rewritten resource URLs (.pagespeed. URLs) written by earlier releases
// live on in served HTML, cached HTML, CDNs and search indexes.  They must
// keep decoding to the same resource whichever URL parser GoogleUrl uses.
//
// testdata/pagespeed-url-stability-v1.tsv holds such URLs with what they
// decoded to when the file was written (on the googleurl parser):
//   * part 1: the .pagespeed. URLs written in the rewriter tests
//     (tools/url-corpus/pagespeed_url_candidates.py lists them; a relative
//     one is resolved against http://test.com/), where they decode;
//   * part 2: a sample of the corpus inputs that are valid http(s) URLs (the
//     first kPart2PerClass of each corpus class) with the .pagespeed. URL a
//     cache-extended copy of each gets, once without and once with a URL
//     signing key.
// Columns: id, part, signed (1: decode with the signing key), source (the
// test text, or the corpus row id), url, filter, hash, and decoded (the
// original URLs, space-separated, or "-" when the URL names no resource
// this server can rebuild).  Fields use the corpus escaping, and a space
// inside a URL is written \x20.
//
// EveryCorpusUrlStillDecodes covers all of the corpus without a frozen
// file: for every corpus input that is a valid http(s) URL it writes the
// .pagespeed. URLs on googleurl, in the same binary, and decodes them on the
// parser under test.
//
// On each parser every URL must parse as a valid http(s) URL and decode to
// the same filter, hash and original URLs; a signed URL's signature must
// still verify.  Known difference classes are the exception on ada,
// each with its own expectation: a host with a space (the URL is invalid,
// so it is refused) and a host with %2A (ada reads it as '*', so the URL
// decodes to that host and a signature over the old spelling is refused).
// A long-host URL whose host span is over 1 KB is refused on ada too.
//
// To write the file again (only ever on purpose: it pins what released
// builds wrote), on the googleurl parser:
//   python3 tools/url-corpus/pagespeed_url_candidates.py > /tmp/cands.txt
//   bazel test //test/pagespeed/kernel/http:pagespeed_url_stability_test \
//     --test_filter='*WriteData*' --test_output=all \
//     --test_env=PAGESPEED_URL_STABILITY_CANDIDATES=/tmp/cands.txt \
//     --test_env=PAGESPEED_URL_STABILITY_OUT=/tmp/out.tsv \
//     --sandbox_writable_path=/tmp
// and copy /tmp/out.tsv over the file and its sha256sum into the .sha256.

#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <vector>

#include "net/instaweb/rewriter/public/domain_lawyer.h"
#include "net/instaweb/rewriter/public/output_resource.h"
#include "net/instaweb/rewriter/public/resource.h"
#include "net/instaweb/rewriter/public/resource_namer.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_filter.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/content_type.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/google_url_backend.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/http/url_corpus_test_util.h"

namespace net_instaweb {
namespace {

constexpr char kDataName[] = "pagespeed-url-stability-v1.tsv";
constexpr char kHeader[] =
    "id\tpart\tsigned\tsource\turl\tfilter\thash\tdecoded";
// The key the rewriter tests sign with, so their signed URLs verify.
constexpr char kSigningKey[] = "helloworld";
// The base a relative URL in a test is resolved against.
constexpr char kCandidateBase[] = "http://test.com/";
// The filter whose output names part 2 uses.
constexpr char kFilterId[] = "ce";
constexpr int kMaxReported = 25;
// Part 2 of the data file keeps this many corpus inputs of each class.
constexpr int kPart2PerClass = 6;

struct StabilityRow {
  GoogleString id;
  GoogleString part;
  bool is_signed = false;
  GoogleString source;
  GoogleString url;
  GoogleString filter;
  GoogleString hash;
  GoogleString decoded;
};

// What a .pagespeed. URL decodes to on one driver.
struct Decoded {
  bool named = false;  // a resource name with a hash
  GoogleString filter;
  GoogleString hash;
  GoogleString decoded = "-";
  bool resource = false;  // DecodeOutputResource accepted it
};

// Makes the parser under test the one GoogleUrl uses before RewriteTestBase
// creates any URL.
class UrlBackendSelector {
 protected:
  explicit UrlBackendSelector(const UrlBackendOps* ops) : backend_(ops) {}

 private:
  ScopedUrlBackendForTesting backend_;
};

class PagespeedUrlStabilityTest
    : public UrlBackendSelector,
      public RewriteTestBase,
      public testing::WithParamInterface<const UrlBackendOps*> {
 protected:
  PagespeedUrlStabilityTest() : UrlBackendSelector(GetParam()) {}

  void SetUp() override {
    RewriteTestBase::SetUp();
    // Sites served over https are rewritten too.
    factory()->mock_url_async_fetcher()->set_fetcher_supports_https(true);
    options()->WriteableDomainLawyer()->AddDomain("*", message_handler());
    RewriteOptions* signed_options = options()->Clone();
    signed_options->set_url_signing_key(kSigningKey);
    rewrite_driver()->AddFilters();
    signed_driver_ = server_context()->NewCustomRewriteDriver(
        signed_options, CreateRequestContext());
  }

  void TearDown() override {
    signed_driver_->Cleanup();
    RewriteTestBase::TearDown();
  }

  RewriteDriver* driver(bool is_signed) {
    return is_signed ? signed_driver_ : rewrite_driver();
  }

  static Decoded Decode(RewriteDriver* driver, const GoogleUrl& url) {
    Decoded result;
    if (!url.IsWebValid()) {
      return result;
    }
    ResourceNamer namer;
    result.named =
        driver->Decode(url.LeafSansQuery(), &namer) && !namer.hash().empty();
    result.filter = namer.id().as_string();
    result.hash = namer.hash().as_string();
    StringVector urls;
    if (driver->DecodeUrl(url, &urls)) {
      result.decoded.clear();
      for (const GoogleString& u : urls) {
        if (!result.decoded.empty()) result.decoded.push_back(' ');
        result.decoded.append(url_corpus::Escape(u, true));
      }
    }
    RewriteFilter* filter = nullptr;
    bool invalid_signature = false;
    OutputResourcePtr resource(
        driver->DecodeOutputResource(url, &filter, &invalid_signature));
    result.resource = resource.get() != nullptr && !invalid_signature;
    return result;
  }

  // The .pagespeed. URL a cache-extended copy of url gets, or "" when the
  // rewriter would not name one (for example, the name would be too long).
  // As RewriteDriver::CreateOutputResourceFromResource does it, without a
  // page: the domain lawyer maps the URL, the filter's encoder names its
  // leaf, and writing the output sets the hash and, with a signing key, the
  // signature.
  GoogleString Emit(RewriteDriver* driver, const GoogleUrl& url) {
    ResourcePtr input(
        driver->CreateInputResourceAbsoluteUncheckedForTestsOnly(url.Spec()));
    RewriteFilter* filter = driver->FindFilter(kFilterId);
    GoogleString mapped_domain;
    GoogleUrl mapped;
    if (input.get() == nullptr || filter == nullptr ||
        !driver->options()->domain_lawyer()->MapRequestToDomain(
            url, url.Spec(), &mapped_domain, &mapped, message_handler())) {
      return GoogleString();
    }
    StringVector leaf;
    leaf.push_back(mapped.LeafWithQuery().as_string());
    GoogleString name;
    filter->encoder()->Encode(leaf, nullptr, &name);
    GoogleString reason;
    OutputResourcePtr output(driver->CreateOutputResourceWithPath(
        mapped.AllExceptLeaf(), url.AllExceptLeaf(), url.AllExceptLeaf(),
        kFilterId, name, kRewrittenResource, &reason));
    if (output.get() == nullptr) {
      return GoogleString();
    }
    ResourceVector inputs;
    inputs.push_back(input);
    if (!driver->Write(inputs, "a{}", &kContentTypeCss, StringPiece(),
                       output.get())) {
      return GoogleString();
    }
    return output->url();
  }

  static std::vector<StabilityRow> ReadData() {
    std::vector<StabilityRow> rows;
    const GoogleString text = url_corpus::ReadTestData(kDataName);
    if (text.empty() || text.back() != '\n') {
      ADD_FAILURE() << kDataName << " is missing or does not end in a newline";
      return rows;
    }
    StringPieceVector lines;
    SplitStringPieceToVector(StringPiece(text).substr(0, text.size() - 1), "\n",
                             &lines, false);
    size_t at = 0;
    while (at < lines.size() && !lines[at].empty() && lines[at][0] == '#') {
      ++at;
    }
    if (at >= lines.size() || lines[at] != kHeader) {
      ADD_FAILURE() << kDataName << ": column header is not " << kHeader;
      return rows;
    }
    for (size_t i = at + 1; i < lines.size(); ++i) {
      StringPieceVector f;
      SplitStringPieceToVector(lines[i], "\t", &f, false);
      if (f.size() != 8) {
        ADD_FAILURE() << kDataName << ": malformed line " << i + 1;
        rows.clear();
        return rows;
      }
      StabilityRow row;
      row.id = f[0].as_string();
      row.part = f[1].as_string();
      row.is_signed = f[2] == "1";
      row.source = url_corpus::Unescape(f[3]);
      row.url = url_corpus::Unescape(f[4]);
      row.filter = f[5].as_string();
      row.hash = f[6].as_string();
      row.decoded = f[7].as_string();
      rows.push_back(row);
    }
    return rows;
  }

  RewriteDriver* signed_driver_ = nullptr;
};

INSTANTIATE_TEST_SUITE_P(
    UrlBackends, PagespeedUrlStabilityTest,
    testing::Values(&kGurlUrlBackend, &kAdaUrlBackend),
    [](const testing::TestParamInfo<const UrlBackendOps*>& info) {
      return GoogleString(info.param == &kAdaUrlBackend ? "Ada" : "Gurl");
    });

TEST_P(PagespeedUrlStabilityTest, DataChecksumMatches) {
  url_corpus::ExpectChecksum(kDataName);
}

// What a .pagespeed. URL decoded to on googleurl.
struct Expected {
  GoogleString filter;
  GoogleString hash;
  GoogleString decoded;
};

// Whether the host span of a URL (what follows "scheme://" up to the next
// '/', '\\', '?' or '#', userinfo and port included) is longer than the
// 1 KB ada accepts.
bool HostSpanOverLimit(StringPiece spec) {
  const size_t start = spec.find("://");
  if (start == StringPiece::npos) {
    return false;
  }
  const StringPiece rest = spec.substr(start + 3);
  const size_t end = rest.find_first_of("/\\?#");
  return (end == StringPiece::npos ? rest.size() : end) > 1024;
}

// Whether got, the decoding of url on the parser under test, is the one
// expected for a URL of corpus class cls ("-" for none).  *classed is set
// when the answer is the class's own expectation rather than the same one.
bool Matches(const Expected& want, const GoogleString& cls, bool ada,
             bool is_signed, const GoogleUrl& url, const Decoded& got,
             bool* classed) {
  *classed = false;
  if (got.named && got.filter == want.filter && got.hash == want.hash &&
      got.decoded == want.decoded && (!is_signed || got.resource)) {
    return true;
  }
  if (ada && cls == "space-in-host") {
    // The URL is invalid on ada: such URLs are no longer rewritten or
    // served (they fail closed).
    *classed = true;
    return !url.IsWebValid() && !got.named && !got.resource;
  }
  if (ada && cls == "long-host" && HostSpanOverLimit(url.UncheckedSpec())) {
    // ada refuses a URL whose host span is over 1 KB (HostSpanTooLong in
    // google_url_ada.cc), so a URL googleurl wrote with such a host is
    // refused: it fails closed.
    *classed = true;
    return !url.IsWebValid() && !got.named && !got.resource;
  }
  if (ada && cls == "star-host") {
    // ada reads %2A in a host as '*': the URL names the same resource under
    // the host googleurl wrote as %2A, and a signature over the googleurl
    // spelling is refused (fails closed).
    *classed = true;
    GoogleString decoded = want.decoded;
    GlobalReplaceSubstring("%2A", "*", &decoded);
    return got.named && got.filter == want.filter && got.hash == want.hash &&
           got.decoded == decoded && (!is_signed || !got.resource);
  }
  return false;
}

GoogleString Describe(const Expected& want, const Decoded& got,
                      bool is_signed) {
  return StrCat("expected ", want.filter, "/", want.hash, " -> ", want.decoded,
                ", got ", got.named ? "" : "(no name) ", got.filter, "/",
                got.hash, " -> ", got.decoded,
                is_signed && !got.resource ? " (signature refused)" : "");
}

TEST_P(PagespeedUrlStabilityTest, EarlierUrlsStillDecode) {
  const std::vector<StabilityRow> rows = ReadData();
  ASSERT_FALSE(rows.empty());
  // The corpus class of each part 2 row, by corpus row id.
  std::map<GoogleString, GoogleString> corpus_class;
  for (const url_corpus::Row& row : url_corpus::ReadCorpus()) {
    corpus_class[row.id] = row.cls;
  }
  const bool ada = GetParam() == &kAdaUrlBackend;
  int failures = 0;
  int part1 = 0;
  int part2 = 0;
  int signed_rows = 0;
  std::map<GoogleString, int> classed_count;
  for (const StabilityRow& row : rows) {
    (row.part == "1" ? part1 : part2)++;
    signed_rows += row.is_signed;
    GoogleUrl url(row.url);
    const Decoded got = Decode(driver(row.is_signed), url);
    const Expected want{row.filter, row.hash, row.decoded};
    const GoogleString cls = row.part == "2" ? corpus_class[row.source] : "-";
    bool classed = false;
    if (!Matches(want, cls, ada, row.is_signed, url, got, &classed)) {
      if (++failures <= kMaxReported) {
        ADD_FAILURE() << "row " << row.id << " (part " << row.part
                      << (row.is_signed ? ", signed" : "") << ", "
                      << url_corpus::Escape(row.source) << ") "
                      << url_corpus::Escape(row.url) << ": "
                      << Describe(want, got, row.is_signed);
      }
    } else if (classed) {
      ++classed_count[cls];
    }
  }
  printf(
      "%s: %zu .pagespeed. URLs (part 1: %d, part 2: %d, signed: %d), "
      "%d failures\n",
      GetParam()->name, rows.size(), part1, part2, signed_rows, failures);
  for (const auto& entry : classed_count) {
    printf("  decoded as class %s expects: %d\n", entry.first.c_str(),
           entry.second);
  }
  EXPECT_EQ(0, failures);
}

TEST_P(PagespeedUrlStabilityTest, EveryCorpusUrlStillDecodes) {
  const bool ada = GetParam() == &kAdaUrlBackend;
  int checked = 0;
  int signed_rows = 0;
  int failures = 0;
  std::map<GoogleString, int> classed_count;
  for (const url_corpus::Row& row : url_corpus::ReadCorpus()) {
    for (bool is_signed : {false, true}) {
      GoogleString emitted;
      Expected want;
      {
        // Written and decoded on googleurl, as by the released builds.
        ScopedUrlBackendForTesting on_googleurl(&kGurlUrlBackend);
        std::unique_ptr<GoogleUrl> url;
        if (row.has_base) {
          GoogleUrl row_base(row.base);
          url = std::make_unique<GoogleUrl>(row_base, row.input);
        } else {
          url = std::make_unique<GoogleUrl>(row.input);
        }
        if (!url->IsWebValid()) {
          break;
        }
        emitted = Emit(driver(is_signed), *url);
        if (emitted.empty()) {
          continue;
        }
        const GoogleUrl emitted_url(emitted);
        const Decoded d = Decode(driver(is_signed), emitted_url);
        if (!d.named || !d.resource || emitted_url.Spec() != emitted) {
          continue;  // googleurl does not decode its own name either.
        }
        want = Expected{d.filter, d.hash, d.decoded};
      }
      ++checked;
      signed_rows += is_signed;
      const GoogleUrl url(emitted);
      const Decoded got = Decode(driver(is_signed), url);
      bool classed = false;
      if (!Matches(want, row.cls, ada, is_signed, url, got, &classed)) {
        if (++failures <= kMaxReported) {
          ADD_FAILURE() << "corpus row " << row.id
                        << (is_signed ? " (signed) " : " ")
                        << url_corpus::Escape(emitted) << ": "
                        << Describe(want, got, is_signed);
        }
      } else if (classed) {
        ++classed_count[row.cls];
      }
    }
  }
  printf(
      "%s: %d .pagespeed. URLs written on googleurl (signed: %d), "
      "%d failures\n",
      GetParam()->name, checked, signed_rows, failures);
  for (const auto& entry : classed_count) {
    printf("  decoded as class %s expects: %d\n", entry.first.c_str(),
           entry.second);
  }
  EXPECT_LT(8000, checked);
  EXPECT_EQ(0, failures);
}

// Writes the data file (see the header).  Does nothing unless
// PAGESPEED_URL_STABILITY_OUT is set, and only on googleurl, the parser the
// released builds use.
TEST_P(PagespeedUrlStabilityTest, WriteData) {
  const char* out_path = getenv("PAGESPEED_URL_STABILITY_OUT");
  const char* candidates_path = getenv("PAGESPEED_URL_STABILITY_CANDIDATES");
  if (out_path == nullptr || GetParam() != &kGurlUrlBackend) {
    return;
  }
  ASSERT_TRUE(candidates_path != nullptr);
  GoogleString candidates;
  {
    FILE* f = fopen(candidates_path, "rb");
    ASSERT_TRUE(f != nullptr) << candidates_path;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) candidates.append(buf, n);
    fclose(f);
  }
  GoogleString out;
  int id = 0;
  auto add = [&](const char* part, bool is_signed, StringPiece source,
                 StringPiece url, const Decoded& d) {
    char prefix[32];
    snprintf(prefix, sizeof(prefix), "%05d\t%s\t%d\t", ++id, part,
             is_signed ? 1 : 0);
    out.append(prefix);
    StrAppend(&out, url_corpus::Escape(source), "\t",
              url_corpus::Escape(url, true), "\t", d.filter, "\t", d.hash, "\t",
              d.decoded, "\n");
  };

  // Part 1.
  const GoogleUrl base(kCandidateBase);
  StringPieceVector tokens;
  SplitStringPieceToVector(candidates, "\n", &tokens, true);
  for (StringPiece token : tokens) {
    const bool absolute = StringCaseStartsWith(token, "http:") ||
                          StringCaseStartsWith(token, "https:");
    GoogleUrl url;
    if (absolute) {
      url.Reset(token);
    } else {
      url.Reset(base, token);
    }
    for (bool is_signed : {false, true}) {
      const Decoded d = Decode(driver(is_signed), url);
      if (d.named && d.resource) {
        add("1", is_signed, token, url.Spec(), d);
      }
    }
  }

  // Part 2: the first kPart2PerClass inputs of each class that give a URL.
  int skipped = 0;
  int not_emitted = 0;
  std::map<GoogleString, int> per_class;
  for (const url_corpus::Row& row : url_corpus::ReadCorpus()) {
    if (per_class[row.cls] >= kPart2PerClass) {
      continue;
    }
    std::unique_ptr<GoogleUrl> url;
    if (row.has_base) {
      GoogleUrl row_base(row.base);
      url = std::make_unique<GoogleUrl>(row_base, row.input);
    } else {
      url = std::make_unique<GoogleUrl>(row.input);
    }
    if (!url->IsWebValid()) {
      continue;
    }
    for (bool is_signed : {false, true}) {
      const GoogleString emitted = Emit(driver(is_signed), *url);
      if (emitted.empty()) {
        ++skipped;
        ++not_emitted;
        continue;
      }
      const GoogleUrl emitted_url(emitted);
      const Decoded d = Decode(driver(is_signed), emitted_url);
      if (!d.named || !d.resource || !emitted_url.IsWebValid() ||
          emitted_url.Spec() != emitted) {
        if (++skipped - not_emitted <= 10) {
          printf("skipped: %s named=%d resource=%d\n",
                 url_corpus::Escape(emitted).c_str(), d.named, d.resource);
        }
        continue;
      }
      add("2", is_signed, row.id, emitted, d);
      if (is_signed) {
        ++per_class[row.cls];
      }
    }
  }

  GoogleString text = StrCat(
      "# .pagespeed. URL stability data, version 1.  Written by\n"
      "# pagespeed_url_stability_test.cc (its header says how) on the\n"
      "# googleurl parser; do not edit by hand.  ",
      url_corpus::kCorpusName, " sha256: ",
      url_corpus::Sha256Hex(url_corpus::ReadTestData(url_corpus::kCorpusName)),
      "\n#\n# SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause\n"
      "# Part 2 is derived from ",
      url_corpus::kCorpusName,
      ": same sources and licenses\n"
      "# (see its header).\n",
      kHeader, "\n", out);
  FILE* f = fopen(out_path, "wb");
  ASSERT_TRUE(f != nullptr) << out_path;
  ASSERT_EQ(text.size(), fwrite(text.data(), 1, text.size(), f));
  fclose(f);
  printf("wrote %d rows to %s; %d emissions skipped (%d not named)\n", id,
         out_path, skipped, not_emitted);
}

}  // namespace
}  // namespace net_instaweb

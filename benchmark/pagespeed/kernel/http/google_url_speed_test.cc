// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// GoogleUrl's cost per operation over a URL corpus, on whichever parser the
// build selected: parsing an absolute URL, resolving a reference against a
// base, Spec(), Relativize() and AllExceptLeaf().  Each group is timed
// several times and the median nanoseconds per operation is printed, one
// "group<TAB>ns/op" line per group, so two builds can be compared line by
// line.  It uses only GoogleUrl's public API.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

// Used when GOOGLE_URL_SPEED_CORPUS is not set.
const char* const kBuiltInCorpus[] = {
    "http://a.com/",
    "http://www.example.com/foo/../bar/baz/./../index.html",
    "https://secure.example.org/foo/bar.html?blah=t#frag",
    "http://a.com:8080/b/c/d.ext?f=g/h",
    "http://example.com/a?b=<value requiring escapes>",
    "http://u:p@a.com/x;y?z#w",
    "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAUA",
    "http://a.com/d/p.html\tx.css",
    "http://a.com/d/p.html\t../x.css",
    "http://a.com/d/p.html\t/img/a.png?v=1",
    "http://a.com/d/p.html\t//cdn.example.com/a.js",
    "https://example.com/foo/bar/file.ext?k=v#f\t../bar/file.html",
    "http://test.com/dir/page.html\t./test/ng/rootScopeSpec.js",
    "http://a.com/d/p.html\tx.pagespeed.ce.HASH.css",
};

constexpr int kRepetitions = 11;
// Each timed run repeats its group until it has done at least this many
// operations, so short corpora are still measured over a useful interval.
constexpr size_t kMinOpsPerRun = 200000;

struct Corpus {
  std::vector<GoogleString> absolute;
  std::vector<std::pair<GoogleString, GoogleString>> relative;
};

void AddLine(const GoogleString& line, Corpus* corpus) {
  if (line.empty()) {
    return;
  }
  size_t tab = line.find('\t');
  if (tab == GoogleString::npos) {
    corpus->absolute.push_back(line);
  } else {
    corpus->relative.emplace_back(line.substr(0, tab), line.substr(tab + 1));
  }
}

Corpus LoadCorpus() {
  Corpus corpus;
  const char* files = getenv("GOOGLE_URL_SPEED_CORPUS");
  if (files == nullptr || *files == '\0') {
    for (const char* line : kBuiltInCorpus) {
      AddLine(line, &corpus);
    }
    printf("corpus: built-in sample\n");
    return corpus;
  }
  StringPieceVector names;
  SplitStringPieceToVector(files, ":", &names, true);
  for (StringPiece name : names) {
    std::ifstream in{GoogleString(name)};
    CHECK(in.good()) << "cannot read " << name;
    GoogleString line;
    while (std::getline(in, line)) {
      AddLine(line, &corpus);
    }
  }
  printf("corpus: %s\n", files);
  return corpus;
}

// Runs op over n items enough times for one timed run; returns ns per op.
template <typename Op>
double TimeRun(size_t n, Op op) {
  size_t rounds = std::max<size_t>(1, (kMinOpsPerRun + n - 1) / n);
  auto start = std::chrono::steady_clock::now();
  for (size_t r = 0; r < rounds; ++r) {
    for (size_t i = 0; i < n; ++i) {
      op(i);
    }
  }
  auto end = std::chrono::steady_clock::now();
  return std::chrono::duration<double, std::nano>(end - start).count() /
         static_cast<double>(rounds * n);
}

template <typename Op>
void Measure(const char* group, size_t n, Op op) {
  ASSERT_LT(0u, n) << group;
  TimeRun(n, op);  // Warm up.
  std::vector<double> runs;
  for (int i = 0; i < kRepetitions; ++i) {
    runs.push_back(TimeRun(n, op));
  }
  std::sort(runs.begin(), runs.end());
  printf("%s\t%.1f\tns/op (median of %d; min %.1f, max %.1f; %zu items)\n",
         group, runs[runs.size() / 2], kRepetitions, runs.front(), runs.back(),
         n);
}

TEST(GoogleUrlSpeedTest, Operations) {
  Corpus corpus = LoadCorpus();

  // Parsed once for the groups that time accessors.
  std::vector<std::unique_ptr<GoogleUrl>> bases;
  std::vector<std::unique_ptr<GoogleUrl>> resolved;
  for (const auto& pair : corpus.relative) {
    bases.emplace_back(new GoogleUrl(pair.first));
    resolved.emplace_back(new GoogleUrl(*bases.back(), pair.second));
  }
  std::vector<const GoogleUrl*> web_valid;
  std::vector<std::pair<const GoogleUrl*, const GoogleUrl*>> relativizable;
  std::vector<std::unique_ptr<GoogleUrl>> absolute;
  for (const GoogleString& spec : corpus.absolute) {
    absolute.emplace_back(new GoogleUrl(spec));
    if (absolute.back()->IsWebValid()) {
      web_valid.push_back(absolute.back().get());
    }
  }
  for (size_t i = 0; i < resolved.size(); ++i) {
    if (resolved[i]->IsWebValid() && bases[i]->IsWebValid()) {
      web_valid.push_back(resolved[i].get());
      relativizable.emplace_back(resolved[i].get(), bases[i].get());
    }
  }
  printf("items: %zu absolute, %zu relative, %zu web-valid\n",
         corpus.absolute.size(), corpus.relative.size(), web_valid.size());

  size_t sink = 0;
  Measure("construct", corpus.absolute.size(), [&](size_t i) {
    GoogleUrl url(corpus.absolute[i]);
    sink += url.IsWebValid();
  });
  Measure("resolve", corpus.relative.size(), [&](size_t i) {
    GoogleUrl url(*bases[i], corpus.relative[i].second);
    sink += url.IsWebValid();
  });
  Measure("spec", web_valid.size(),
          [&](size_t i) { sink += web_valid[i]->Spec().size(); });
  Measure("relativize", relativizable.size(), [&](size_t i) {
    const auto& pair = relativizable[i];
    sink += pair.first->Relativize(kRelativePath, *pair.second).size();
    sink += pair.first->Relativize(kAbsolutePath, *pair.second).size();
  });
  Measure("all_except_leaf", web_valid.size(),
          [&](size_t i) { sink += web_valid[i]->AllExceptLeaf().size(); });
  printf("sink %zu\n", sink);
}

}  // namespace
}  // namespace net_instaweb

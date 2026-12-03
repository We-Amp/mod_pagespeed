// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// GoogleUrl's cost per operation over a URL corpus: parsing an absolute URL,
// resolving a reference against a base, Spec(), Relativize() and
// AllExceptLeaf().  Each group is timed several times and the median
// nanoseconds per operation is printed, one "group<TAB>ns/op" line per group,
// so two builds can be compared line by line.
//
// Operations goes through GoogleUrl's public API only, on the parser the build
// selected.  BothParsers times the same groups on googleurl and on ada in
// one binary, alternating between the two run by run (and which goes first),
// and prints each parser's median with its interquartile range and the
// ratio of the medians (ada / googleurl) per group.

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
#include "pagespeed/kernel/http/google_url_backend.h"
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

// The corpus parsed once, on the parser active when it is built, for the
// groups that time accessors and resolution.  A URL keeps the parser it was
// created with.
struct Parsed {
  explicit Parsed(const Corpus& corpus) {
    for (const auto& pair : corpus.relative) {
      bases.emplace_back(new GoogleUrl(pair.first));
      resolved.emplace_back(new GoogleUrl(*bases.back(), pair.second));
    }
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
  }

  std::vector<std::unique_ptr<GoogleUrl>> bases;
  std::vector<std::unique_ptr<GoogleUrl>> resolved;
  std::vector<std::unique_ptr<GoogleUrl>> absolute;
  std::vector<const GoogleUrl*> web_valid;
  std::vector<std::pair<const GoogleUrl*, const GoogleUrl*>> relativizable;
};

constexpr int kGroups = 5;
const char* const kGroupNames[kGroups] = {"construct", "resolve", "spec",
                                          "relativize", "all_except_leaf"};

// Items in group g, and one operation on item i of group g.  Constructing
// and resolving happen on the parser active at the time of the call.
size_t GroupSize(int g, const Corpus& corpus, const Parsed& parsed) {
  switch (g) {
    case 0:
      return corpus.absolute.size();
    case 1:
      return corpus.relative.size();
    case 3:
      return parsed.relativizable.size();
    default:
      return parsed.web_valid.size();
  }
}

size_t GroupOp(int g, size_t i, const Corpus& corpus, const Parsed& parsed) {
  switch (g) {
    case 0: {
      GoogleUrl url(corpus.absolute[i]);
      return url.IsWebValid();
    }
    case 1: {
      GoogleUrl url(*parsed.bases[i], corpus.relative[i].second);
      return url.IsWebValid();
    }
    case 2:
      return parsed.web_valid[i]->Spec().size();
    case 3: {
      const auto& pair = parsed.relativizable[i];
      return pair.first->Relativize(kRelativePath, *pair.second).size() +
             pair.first->Relativize(kAbsolutePath, *pair.second).size();
    }
    default:
      return parsed.web_valid[i]->AllExceptLeaf().size();
  }
}

TEST(GoogleUrlSpeedTest, Operations) {
  Corpus corpus = LoadCorpus();
  Parsed parsed(corpus);
  printf("parser: %s\n", ActiveUrlBackend().name);
  printf("items: %zu absolute, %zu relative, %zu web-valid\n",
         corpus.absolute.size(), corpus.relative.size(),
         parsed.web_valid.size());

  size_t sink = 0;
  for (int g = 0; g < kGroups; ++g) {
    Measure(kGroupNames[g], GroupSize(g, corpus, parsed),
            [&](size_t i) { sink += GroupOp(g, i, corpus, parsed); });
  }
  printf("sink %zu\n", sink);
}

TEST(GoogleUrlSpeedTest, BothParsers) {
  Corpus corpus = LoadCorpus();
  const UrlBackendOps* const parsers[2] = {&kGurlUrlBackend, &kAdaUrlBackend};
  std::unique_ptr<Parsed> parsed[2];
  for (int p = 0; p < 2; ++p) {
    ScopedUrlBackendForTesting on(parsers[p]);
    parsed[p] = std::make_unique<Parsed>(corpus);
  }
  printf(
      "items: %zu absolute, %zu relative, %zu/%zu web-valid "
      "(googleurl/ada)\n",
      corpus.absolute.size(), corpus.relative.size(),
      parsed[0]->web_valid.size(), parsed[1]->web_valid.size());

  // GOOGLE_URL_SPEED_RUNS: timed runs per parser and group (default 11).
  // GOOGLE_URL_SPEED_GROUPS: comma-separated group names (default all).
  int repetitions = kRepetitions;
  if (const char* runs_env = getenv("GOOGLE_URL_SPEED_RUNS")) {
    repetitions = std::max(1, atoi(runs_env));
  }
  StringPieceVector only;
  if (const char* groups_env = getenv("GOOGLE_URL_SPEED_GROUPS")) {
    SplitStringPieceToVector(groups_env, ",", &only, true);
  }

  size_t sink = 0;
  printf(
      "group\tgoogleurl ns/op [IQR]\tada ns/op [IQR]\tada/googleurl "
      "(per-run ratio median [IQR])\n");
  for (int g = 0; g < kGroups; ++g) {
    if (!only.empty() && std::find(only.begin(), only.end(),
                                   StringPiece(kGroupNames[g])) == only.end()) {
      continue;
    }
    std::vector<double> runs[2];
    std::vector<double> ratios;
    for (int rep = -1; rep < repetitions; ++rep) {  // -1: warm-up
      // Each run alternates which parser goes first.
      double ns[2];
      for (int k = 0; k < 2; ++k) {
        const int p = (rep & 1) ? 1 - k : k;
        ScopedUrlBackendForTesting on(parsers[p]);
        const Parsed& data = *parsed[p];
        const size_t n = GroupSize(g, corpus, data);
        ASSERT_LT(0u, n) << kGroupNames[g];
        ns[p] =
            TimeRun(n, [&](size_t i) { sink += GroupOp(g, i, corpus, data); });
      }
      if (rep >= 0) {
        runs[0].push_back(ns[0]);
        runs[1].push_back(ns[1]);
        ratios.push_back(ns[1] / ns[0]);
      }
    }
    // Median and quartiles (nearest rank) of a sample.
    auto quartiles = [](std::vector<double> v, double out[3]) {
      std::sort(v.begin(), v.end());
      out[0] = v[v.size() / 4];
      out[1] = v[v.size() / 2];
      out[2] = v[(v.size() * 3) / 4];
    };
    double q[2][3];
    double r[3];
    quartiles(runs[0], q[0]);
    quartiles(runs[1], q[1]);
    quartiles(ratios, r);
    printf("%s\t%.2f [%.2f-%.2f]\t%.2f [%.2f-%.2f]\t%.3f (%.3f [%.3f-%.3f])\n",
           kGroupNames[g], q[0][1], q[0][0], q[0][2], q[1][1], q[1][0], q[1][2],
           q[1][1] / q[0][1], r[1], r[0], r[2]);
  }
  printf("sink %zu\n", sink);
}

}  // namespace
}  // namespace net_instaweb

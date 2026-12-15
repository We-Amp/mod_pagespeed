// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Memory-safety harness for the DaemonHtmlCachePolicy rule parser and
// matcher. Operator input, never trusted to be well formed. Build with
//
//     bazel build --config=clang-asan -c opt \
//         //pagespeed/system:daemon_html_path_rules_fuzz
//
// so AddressSanitizer is the oracle.
//
// One source, two build modes (the same split as the pack loader harness):
//   * default                       -> deterministic main() that replays
//                                      every file named on the command line.
//   * -DDAEMON_HTML_PATH_RULES_LIBFUZZER -> exposes LLVMFuzzerTestOneInput.
//
// An input is the stored rule line, a newline, then a request path. Beyond
// not crashing, the entry point checks that rules that parse re-parse from
// their canonical text to the same rules, and that every pattern is
// stored lowercased, so the match does not depend on the ASCII case of the
// path.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_path_rules.h"

namespace {

using net_instaweb::DaemonHtmlPathRule;

void Fail(const char* what) {
  std::fprintf(stderr, "path rules: %s\n", what);
  std::abort();
}

// Returns whether the rules parsed.
bool RunOne(const char* data, size_t size) {
  const GoogleString input(data, size);
  const size_t newline = input.find('\n');
  const GoogleString stored = input.substr(0, newline);
  const GoogleString path = newline == GoogleString::npos
                                ? GoogleString()
                                : input.substr(newline + 1);

  std::vector<DaemonHtmlPathRule> rules;
  GoogleString error;
  if (!net_instaweb::ParseDaemonHtmlPathRules(stored, &rules, &error)) {
    if (!rules.empty()) Fail("a refused line left rules behind");
    if (error.empty()) Fail("a refused line has no reason");
    return false;
  }
  if (rules.size() > DaemonHtmlPathRule::kMaxRules) Fail("too many rules");

  // The canonical text re-parses to the same rules.
  GoogleString canonical;
  for (const DaemonHtmlPathRule& rule : rules) {
    StrAppend(&canonical, canonical.empty() ? "" : " ", rule.pattern, " ",
              rule.keys);
  }
  std::vector<DaemonHtmlPathRule> again;
  if (!net_instaweb::ParseDaemonHtmlPathRules(canonical, &again, &error)) {
    Fail("the canonical text does not parse");
  }
  if (again.size() != rules.size()) Fail("the canonical text lost rules");
  for (size_t i = 0; i < rules.size(); ++i) {
    if (again[i].pattern != rules[i].pattern ||
        again[i].keys != rules[i].keys || again[i].id != rules[i].id ||
        again[i].off != rules[i].off) {
      Fail("the canonical text parses to different rules");
    }
  }

  // The match does not depend on the ASCII case of the path: every pattern
  // is stored lowercased and is matched against the lowercased path.
  for (const DaemonHtmlPathRule& rule : rules) {
    GoogleString lowered = rule.pattern;
    net_instaweb::LowerString(&lowered);
    if (lowered != rule.pattern) Fail("a pattern kept an uppercase letter");
  }
  GoogleString lower = path;
  net_instaweb::LowerString(&lower);
  const int match = net_instaweb::MatchDaemonHtmlPathRule(rules, lower);
  if (match < -1 || match >= static_cast<int>(rules.size())) {
    Fail("the match is out of range");
  }
  net_instaweb::DaemonHtmlPathRulesCanonicalPath(path);
  return true;
}

// A seed named "error-*" must be refused, one named "valid-*" must parse.
void CheckExpectedOutcome(const char* path, bool parsed) {
  std::string name(path);
  const size_t slash = name.find_last_of("/\\");
  if (slash != std::string::npos) name.erase(0, slash + 1);
  const bool want_error = name.rfind("error-", 0) == 0;
  const bool want_valid = name.rfind("valid-", 0) == 0;
  if ((want_error && parsed) || (want_valid && !parsed)) {
    std::fprintf(stderr, "seed %s: expected %s\n", path,
                 want_error ? "a refusal" : "rules that parse");
    std::abort();
  }
}

}  // namespace

#ifdef DAEMON_HTML_PATH_RULES_LIBFUZZER
extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  RunOne(reinterpret_cast<const char*>(data), size);
  return 0;
}
#else
int main(int argc, char** argv) {
  size_t n = 0;
  for (int i = 1; i < argc; ++i) {
    FILE* f = std::fopen(argv[i], "rb");
    if (f == nullptr) {
      std::fprintf(stderr, "skip: cannot open %s\n", argv[i]);
      continue;
    }
    std::string buf;
    char chunk[65536];
    size_t got;
    while ((got = std::fread(chunk, 1, sizeof(chunk), f)) > 0) {
      buf.append(chunk, got);
    }
    std::fclose(f);
    CheckExpectedOutcome(argv[i], RunOne(buf.data(), buf.size()));
    ++n;
  }
  std::fprintf(stderr, "path rules fuzz harness: %zu inputs processed clean\n",
               n);
  return n == 0 ? 1 : 0;
}
#endif

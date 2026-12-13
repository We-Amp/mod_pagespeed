// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

// DaemonHtmlCachePolicy: the HTML cache's per-path rules of one virtual host.
//
//   DaemonHtmlCachePolicy <pattern> <key>[,<key>]*
//
// A pattern starts with "/" or is exactly "*"; "*" matches any run of bytes,
// "/" included, and is its only metacharacter (at most kMaxStars of them).
// It is matched ASCII case-insensitively against the request path without
// its query string; the first rule that matches decides, and keys never
// combine across rules.  The key list is comma-separated with no spaces.
// This release has one key, `off`: the path is neither looked up in nor
// stored into the HTML cache, and a page stored for it earlier is removed at
// the next plain request.  The keys a later release adds (default-max-age,
// grace, scope) and the reserved ones (stale-if-error, override-origin) are
// refused with a message saying so.
//
// STORAGE.  The option holds the rules of the scope that set them on ONE
// line, pattern and canonical key list alternating, separated by single
// spaces ("/cart* off /account* off"): neither a pattern nor a key list can
// hold whitespace, so the split is unambiguous.  One line keeps the module's
// option listing (`Name (id)  value`) intact, and lets anything that redacts
// an option's value line by line redact every rule.
//
// COST.  Matching one path against the rules is at most
// kMaxRules * O(pattern bytes * path bytes): each pattern has at most
// kMaxStars stars and is matched by Wildcard, leftmost first, which tries
// each middle block at most once per candidate position.
//
// Pure: no server, engine or option type.  RewriteOptions parses with it
// when it reads a line, and the HTML cache engine when it is built.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_PATH_RULES_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_PATH_RULES_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/wildcard.h"

namespace net_instaweb {

// The directive's name, as every message starts with it.
inline constexpr char kDaemonHtmlPathRulesName[] = "DaemonHtmlCachePolicy";

struct DaemonHtmlPathRule {
  static constexpr size_t kMaxPatternBytes = 512;
  static constexpr int kMaxStars = 8;
  // At most this many rules in one scope; the next line is refused.
  static constexpr size_t kMaxRules = 64;

  DaemonHtmlPathRule() = default;
  DaemonHtmlPathRule(const DaemonHtmlPathRule& other);
  DaemonHtmlPathRule& operator=(const DaemonHtmlPathRule& other);
  DaemonHtmlPathRule(DaemonHtmlPathRule&&) = default;
  DaemonHtmlPathRule& operator=(DaemonHtmlPathRule&&) = default;

  // Lowercased.
  GoogleString pattern;
  // Compiled from `pattern` once, when the rule is parsed.
  std::unique_ptr<Wildcard> matcher;
  bool off = false;
  // The canonical key list: lowercased keys in a fixed order.
  GoogleString keys;
  // The first 4 bytes, big-endian, of SHA-256 of "<pattern> <keys>": names
  // the rule in the decision log without its pattern.
  uint32_t id = 0;
};

// Parses one line's two arguments.  False, with *error (the reason, without
// the directive's name or the line), when the line is refused.
bool ParseDaemonHtmlPathRule(StringPiece pattern, StringPiece keys,
                             DaemonHtmlPathRule* out, GoogleString* error);

// Parses the option's stored value (the one-line form above).  False, with
// *error, when any rule is refused, the token count is odd, or there are more
// than kMaxRules rules; `out` is then empty, never a partial list.
bool ParseDaemonHtmlPathRules(StringPiece stored,
                              std::vector<DaemonHtmlPathRule>* out,
                              GoogleString* error);

// The number of rules a stored value holds (its token count over two).
size_t DaemonHtmlPathRuleCount(StringPiece stored);

// The index of the first rule `lowered_path` matches, or -1.  The path is the
// request path without its query string, ASCII-lowercased by the caller.
int MatchDaemonHtmlPathRule(const std::vector<DaemonHtmlPathRule>& rules,
                            StringPiece lowered_path);

// Whether a request path (without its query) is one the rules may be matched
// against: it starts with "/", and holds no "%", no "." or ".." segment and
// no empty segment before its last one ("//").  A path that is not is never
// matched; with rules configured it is kept out of the HTML cache.
bool DaemonHtmlPathRulesCanonicalPath(StringPiece path);

// The startup line a virtual host's rules owe the operator when they replace
// a non-empty inherited list (a scope that sets any rule replaces the list
// it would inherit, whole).  `parent` and `child` are the two stored values,
// `child_set` whether the child's scope set the option, and the names say
// which virtual host replaces what.  False, with nothing written, when there
// is nothing to say.  Otherwise *line names the count, and *warning is set
// (with the patterns of the dropped `off` rules in the line) when any of the
// inherited rules that no longer apply is an `off` rule.
bool DaemonHtmlPolicyMergeNote(StringPiece parent, StringPiece child,
                               bool child_set, StringPiece vhost,
                               StringPiece parent_name, GoogleString* line,
                               bool* warning);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_PATH_RULES_H_

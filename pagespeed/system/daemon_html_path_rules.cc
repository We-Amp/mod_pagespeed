// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/daemon_html_path_rules.h"

#include <iterator>
#include <utility>

#include "openssl/sha.h"

namespace net_instaweb {

namespace {

// The reserved keys.
const char* const kReservedKeys[] = {"stale-if-error", "override-origin"};

bool IsAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' ||
         c == '\v';
}

GoogleString Lowered(StringPiece text) {
  GoogleString out;
  out.reserve(text.size());
  for (const char c : text) out.push_back(LowerChar(c));
  return out;
}

bool ValueIn(StringPiece value, const char* const* begin,
             const char* const* end) {
  for (const char* const* it = begin; it != end; ++it) {
    if (value == *it) return true;
  }
  return false;
}

// The pattern's refusal, or empty.
GoogleString PatternError(StringPiece pattern) {
  if (pattern.empty()) return "the pattern is empty";
  if (pattern.size() > DaemonHtmlPathRule::kMaxPatternBytes) {
    return StrCat(
        "the pattern is longer than ",
        IntegerToString(static_cast<int>(DaemonHtmlPathRule::kMaxPatternBytes)),
        " bytes");
  }
  if (pattern != "*" && pattern[0] != '/') {
    return "the pattern must start with / or be *";
  }
  int stars = 0;
  for (const char c : pattern) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u <= 0x20 || u == 0x7f) {
      return "the pattern holds a space or a control character";
    }
    if (u >= 0x80) {
      return "the pattern holds a byte that is not ASCII; no such path is "
             "ever looked up in the HTML cache";
    }
    switch (c) {
      case '?':
        return "the pattern holds ?: rules match the path without its query "
               "string";
      case '%':
        return "the pattern holds %: write the path decoded";
      case '#':
        return "the pattern holds #";
      case '*':
        ++stars;
        break;
      default:
        break;
    }
  }
  if (stars > DaemonHtmlPathRule::kMaxStars) {
    return StrCat("the pattern has more than ",
                  IntegerToString(DaemonHtmlPathRule::kMaxStars), " *");
  }
  return GoogleString();
}

// A whole number of seconds from 0 to `max`, digits only, as
// DaemonHtmlCacheGrace takes it.
bool ParseSeconds(StringPiece text, int64 max, int64* out) {
  if (text.empty() || text.size() > 6) return false;
  int64 value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + (c - '0');
  }
  if (value > max) return false;
  *out = value;
  return true;
}

uint32_t RuleId(StringPiece pattern, StringPiece keys) {
  const GoogleString canonical = StrCat(pattern, " ", keys);
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const uint8_t*>(canonical.data()), canonical.size(),
         digest);
  return (static_cast<uint32_t>(digest[0]) << 24) |
         (static_cast<uint32_t>(digest[1]) << 16) |
         (static_cast<uint32_t>(digest[2]) << 8) |
         static_cast<uint32_t>(digest[3]);
}

}  // namespace

DaemonHtmlPathRule::DaemonHtmlPathRule(const DaemonHtmlPathRule& other)
    : pattern(other.pattern),
      matcher(other.matcher == nullptr ? nullptr : other.matcher->Duplicate()),
      off(other.off),
      fill_s(other.fill_s),
      grace_s(other.grace_s),
      scope(other.scope),
      keys(other.keys),
      id(other.id) {}

DaemonHtmlPathRule& DaemonHtmlPathRule::operator=(
    const DaemonHtmlPathRule& other) {
  if (this != &other) {
    DaemonHtmlPathRule copy(other);
    *this = std::move(copy);
  }
  return *this;
}

bool ParseDaemonHtmlPathRule(StringPiece pattern, StringPiece keys,
                             DaemonHtmlPathRule* out, GoogleString* error) {
  *out = DaemonHtmlPathRule();
  const GoogleString pattern_error = PatternError(pattern);
  if (!pattern_error.empty()) {
    *error = pattern_error;
    return false;
  }
  for (const char c : keys) {
    if (IsAsciiSpace(c)) {
      *error =
          "separate keys with commas and no spaces, for example "
          "default-max-age=600,grace=86400";
      return false;
    }
  }
  if (keys.empty()) {
    *error = "the key list is empty";
    return false;
  }
  StringPieceVector parts;
  SplitStringPieceToVector(keys, ",", &parts, false);
  std::vector<GoogleString> seen;
  bool off = false;
  int64 fill_s = -1;
  int64 grace_s = -1;
  DaemonHtmlPathRule::Scope scope = DaemonHtmlPathRule::kScopeAbsent;
  for (StringPiece part : parts) {
    const GoogleString key = Lowered(part);
    if (key.empty()) {
      *error = "the key list has an empty key";
      return false;
    }
    const size_t equals = key.find('=');
    const GoogleString name =
        equals == GoogleString::npos ? key : key.substr(0, equals);
    for (const GoogleString& before : seen) {
      if (before == name) {
        *error = StrCat("the key ", name, " is given twice");
        return false;
      }
    }
    seen.push_back(name);
    if (name == "off") {
      if (equals != GoogleString::npos) {
        *error = "the key off takes no value";
        return false;
      }
      off = true;
    } else if (name == "default-max-age") {
      if (equals == GoogleString::npos ||
          !ParseSeconds(StringPiece(key).substr(equals + 1),
                        DaemonHtmlPathRule::kMaxFillS, &fill_s)) {
        *error = StrCat(
            "the key default-max-age takes a whole number of seconds from "
            "0 to ",
            Integer64ToString(DaemonHtmlPathRule::kMaxFillS),
            ", for example default-max-age=600");
        return false;
      }
    } else if (name == "grace") {
      if (equals == GoogleString::npos ||
          !ParseSeconds(StringPiece(key).substr(equals + 1),
                        DaemonHtmlPathRule::kMaxGraceS, &grace_s)) {
        *error = StrCat(
            "the key grace takes a whole number of seconds from "
            "0 to ",
            Integer64ToString(DaemonHtmlPathRule::kMaxGraceS),
            ", for example grace=600");
        return false;
      }
    } else if (name == "scope") {
      const StringPiece value = equals == GoogleString::npos
                                    ? StringPiece()
                                    : StringPiece(key).substr(equals + 1);
      if (value == "agents") {
        scope = DaemonHtmlPathRule::kScopeAgents;
      } else if (value == "all") {
        scope = DaemonHtmlPathRule::kScopeAll;
      } else {
        *error = "the key scope takes agents or all, for example scope=all";
        return false;
      }
    } else if (ValueIn(name, std::begin(kReservedKeys),
                       std::end(kReservedKeys))) {
      *error = StrCat("the key ", name, " is not available in this release");
      return false;
    } else if (name == "max-age") {
      *error =
          "unknown key max-age; use default-max-age=N (a lifetime used only "
          "when the origin sends no caching header)";
      return false;
    } else {
      *error = StrCat("unknown key ", name);
      return false;
    }
  }
  if (off && seen.size() > 1) {
    *error = "the key off takes no other key";
    return false;
  }
  out->pattern = Lowered(pattern);
  out->off = off;
  out->fill_s = fill_s;
  out->grace_s = grace_s;
  out->scope = scope;
  // The canonical order: off, default-max-age, grace, scope.
  if (off) {
    out->keys = "off";
  } else {
    StringVector canonical;
    if (fill_s >= 0) {
      canonical.push_back(
          StrCat("default-max-age=", Integer64ToString(fill_s)));
    }
    if (grace_s >= 0) {
      canonical.push_back(StrCat("grace=", Integer64ToString(grace_s)));
    }
    if (scope != DaemonHtmlPathRule::kScopeAbsent) {
      canonical.push_back(scope == DaemonHtmlPathRule::kScopeAll
                              ? "scope=all"
                              : "scope=agents");
    }
    out->keys = JoinCollection(canonical, ",");
  }
  out->matcher = std::make_unique<Wildcard>(out->pattern);
  out->id = RuleId(out->pattern, out->keys);
  return true;
}

size_t DaemonHtmlPathRuleCount(StringPiece stored) {
  StringPieceVector tokens;
  SplitStringPieceToVector(stored, " ", &tokens, true);
  return tokens.size() / 2;
}

bool ParseDaemonHtmlPathRules(StringPiece stored,
                              std::vector<DaemonHtmlPathRule>* out,
                              GoogleString* error) {
  out->clear();
  StringPieceVector tokens;
  SplitStringPieceToVector(stored, " ", &tokens, true);
  if (tokens.size() % 2 != 0) {
    *error = "the stored rules have an odd number of words";
    return false;
  }
  if (tokens.size() / 2 > DaemonHtmlPathRule::kMaxRules) {
    *error =
        StrCat("more than ",
               IntegerToString(static_cast<int>(DaemonHtmlPathRule::kMaxRules)),
               " rules");
    return false;
  }
  std::vector<DaemonHtmlPathRule> rules;
  rules.reserve(tokens.size() / 2);
  for (size_t i = 0; i < tokens.size(); i += 2) {
    DaemonHtmlPathRule rule;
    if (!ParseDaemonHtmlPathRule(tokens[i], tokens[i + 1], &rule, error)) {
      return false;
    }
    rules.push_back(std::move(rule));
  }
  *out = std::move(rules);
  return true;
}

int MatchDaemonHtmlPathRule(const std::vector<DaemonHtmlPathRule>& rules,
                            StringPiece lowered_path) {
  for (size_t i = 0; i < rules.size(); ++i) {
    const DaemonHtmlPathRule& rule = rules[i];
    if (rule.matcher != nullptr && rule.matcher->Match(lowered_path)) {
      return static_cast<int>(i);
    }
  }
  return -1;
}

bool DaemonHtmlPathRulePositiveApplies(StringPiece path) {
  return path.find(';') == StringPiece::npos &&
         path.find('\\') == StringPiece::npos;
}

bool DaemonHtmlPathRulesCanonicalPath(StringPiece path) {
  if (path.empty() || path[0] != '/') return false;
  if (path.find('%') != StringPiece::npos) return false;
  // Every segment between two slashes, and the last one.
  size_t start = 1;
  while (start <= path.size()) {
    size_t end = path.find('/', start);
    const bool last = end == StringPiece::npos;
    if (last) end = path.size();
    const StringPiece segment = path.substr(start, end - start);
    if (segment == "." || segment == "..") return false;
    if (segment.empty() && !last) return false;
    if (last) break;
    start = end + 1;
  }
  return true;
}

bool DaemonHtmlPolicyMergeNote(StringPiece parent, StringPiece child,
                               bool child_set, StringPiece vhost,
                               StringPiece parent_name, GoogleString* line,
                               bool* warning) {
  *warning = false;
  if (!child_set) return false;
  StringPieceVector inherited;
  SplitStringPieceToVector(parent, " ", &inherited, true);
  StringPieceVector own;
  SplitStringPieceToVector(child, " ", &own, true);
  if (inherited.size() < 2 || inherited == own) return false;
  std::vector<GoogleString> dropped_off;
  for (size_t i = 0; i + 1 < inherited.size(); i += 2) {
    if (inherited[i + 1] != "off") continue;
    bool kept = false;
    for (size_t j = 0; j + 1 < own.size(); j += 2) {
      if (own[j] == inherited[i] && own[j + 1] == inherited[i + 1]) {
        kept = true;
        break;
      }
    }
    if (!kept) dropped_off.push_back(inherited[i].as_string());
  }
  *line = StrCat(kDaemonHtmlPathRulesName, ": ", vhost, " replaces the ",
                 IntegerToString(static_cast<int>(inherited.size() / 2)),
                 " rules inherited from ", parent_name);
  if (!dropped_off.empty()) {
    *warning = true;
    StrAppend(line, "; these inherited off rules no longer apply: ",
              JoinCollection(dropped_off, ", "));
  }
  return true;
}

}  // namespace net_instaweb

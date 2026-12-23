// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/kernel/http/client_directives.h"

namespace net_instaweb {

namespace {

const char* const kWords[] = {"reload-html", "reload-files", "no-transform"};

// Splits on the commas outside a quoted string (RFC 9110 5.6.4).  An
// unterminated quote swallows the rest of the field into one member.
void SplitOutsideQuotes(StringPiece field, StringPieceVector* members) {
  size_t start = 0;
  bool in_quotes = false;
  for (size_t i = 0; i < field.size(); ++i) {
    const char c = field[i];
    if (c == '"') {
      in_quotes = !in_quotes;
    } else if (c == ',' && !in_quotes) {
      members->push_back(field.substr(start, i - start));
      start = i + 1;
    }
  }
  members->push_back(field.substr(start));
}

// A directive's argument with one pair of surrounding quotes removed (RFC
// 9111 5.2 asks recipients to accept the token and the quoted-string form).
StringPiece DirectiveArgument(StringPiece argument) {
  TrimWhitespace(&argument);
  if (argument.size() >= 2 && argument[0] == '"' &&
      argument[argument.size() - 1] == '"') {
    argument.remove_prefix(1);
    argument.remove_suffix(1);
  }
  return argument;
}

struct Parsed {
  bool reload = false;
  bool age_limit = false;
  bool no_transform = false;
  bool no_store = false;
};

Parsed Parse(StringPiece cache_control, StringPiece pragma) {
  Parsed parsed;
  TrimWhitespace(&cache_control);
  StringPieceVector members;
  if (cache_control.empty()) {
    SplitOutsideQuotes(pragma, &members);
    for (StringPiece member : members) {
      TrimWhitespace(&member);
      if (StringCaseEqual(member, "no-cache")) {
        parsed.reload = true;
      }
    }
    return parsed;
  }
  // A Cache-Control field is present, so Pragma is ignored (RFC 9111 5.4).
  SplitOutsideQuotes(cache_control, &members);
  for (StringPiece member : members) {
    const size_t equals = member.find('=');
    StringPiece name = member.substr(0, equals);
    TrimWhitespace(&name);
    if (StringCaseEqual(name, "no-cache")) {
      parsed.reload = true;
    } else if (StringCaseEqual(name, "no-transform")) {
      parsed.no_transform = true;
    } else if (StringCaseEqual(name, "no-store")) {
      parsed.no_store = true;
    } else if (StringCaseEqual(name, "min-fresh")) {
      parsed.age_limit = true;
    } else if (StringCaseEqual(name, "max-age")) {
      parsed.age_limit = true;
      if (equals != StringPiece::npos) {
        const StringPiece argument =
            DirectiveArgument(member.substr(equals + 1));
        if (!argument.empty() &&
            argument.find_first_not_of('0') == StringPiece::npos) {
          parsed.reload = true;
        }
      }
    }
  }
  return parsed;
}

}  // namespace

const KeywordList& ClientDirectiveKeywords() {
  static const KeywordList kList = {kWords, 3};
  return kList;
}

bool ClientAsksForReload(StringPiece cache_control, StringPiece pragma) {
  return Parse(cache_control, pragma).reload;
}

ClientDirectiveVerdict DecideClientDirectives(const ClientDirectiveFacts& facts,
                                              int ignored) {
  const Parsed parsed = Parse(facts.cache_control, facts.pragma);
  const bool ignore_reload =
      (ignored & (facts.is_html ? kIgnoreReloadHtml : kIgnoreReloadFiles)) != 0;
  const bool ignore_no_transform = (ignored & kIgnoreNoTransform) != 0;
  // An age limit is honoured for pages only, so only there can it be ignored.
  const bool asks = parsed.reload || (facts.is_html && parsed.age_limit);
  ClientDirectiveVerdict verdict;
  verdict.reload = parsed.reload && !ignore_reload;
  verdict.reload_ignored = asks && ignore_reload;
  verdict.no_transform = parsed.no_transform && !ignore_no_transform;
  verdict.no_transform_ignored = parsed.no_transform && ignore_no_transform;
  verdict.no_store = parsed.no_store;
  return verdict;
}

}  // namespace net_instaweb

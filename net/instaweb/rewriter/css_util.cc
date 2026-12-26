/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 * 
 *   http://www.apache.org/licenses/LICENSE-2.0
 * 
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#include "net/instaweb/rewriter/public/css_util.h"

#include <memory>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "third_party/css_parser/src/util/utf8/public/unicodetext.h"
#include "third_party/css_parser/src/webutil/css/media.h"
#include "third_party/css_parser/src/webutil/css/parser.h"
#include "third_party/css_parser/src/webutil/css/property.h"
#include "third_party/css_parser/src/webutil/css/selector.h"
#include "third_party/css_parser/src/webutil/css/value.h"

namespace net_instaweb {

namespace css_util {

// Extract the numerical value from a values vector.
// TODO(nforman): Allow specification what what style of numbers we can handle.
int GetValueDimension(const Css::Values* values) {
  for (auto value : *values) {
    if ((value->GetLexicalUnitType() == Css::Value::NUMBER) &&
        (value->GetDimension() == Css::Value::PX)) {
      return value->GetIntegerValue();
    }
  }
  return kNoValue;
}

DimensionState GetDimensions(Css::Declarations* decls, int* width,
                             int* height) {
  bool has_width = false;
  bool has_height = false;
  *width = kNoValue;
  *height = kNoValue;
  for (Css::Declarations::iterator decl_iter = decls->begin();
       decl_iter != decls->end() && (!has_width || !has_height); ++decl_iter) {
    Css::Declaration* decl = *decl_iter;
    switch (decl->prop()) {
      case Css::Property::WIDTH: {
        *width = GetValueDimension(decl->values());
        has_width = true;
        break;
      }
      case Css::Property::HEIGHT: {
        *height = GetValueDimension(decl->values());
        has_height = true;
        break;
      }
      default:
        break;
    }
  }
  if (has_width && has_height && *width != kNoValue && *height != kNoValue) {
    return kHasBothDimensions;
  } else if ((has_width && *width == kNoValue) ||
             (has_height && *height == kNoValue)) {
    return kNotParsable;
  } else if (has_width) {
    return kHasWidthOnly;
  } else if (has_height) {
    return kHasHeightOnly;
  }
  return kNoDimensions;
}

StyleExtractor::StyleExtractor(HtmlElement* element, int64 max_style_bytes)
    : width_px_(kNoValue), height_px_(kNoValue) {
  bool over_bound = false;
  decls_.reset(GetDeclsFromElement(element, max_style_bytes, &over_bound));
  if (over_bound) {
    // A style value that is not read still counts as one we cannot process.
    state_ = kNotParsable;
  } else if (decls_.get() != nullptr) {
    state_ = GetDimensions(decls_.get(), &width_px_, &height_px_);
  } else {
    state_ = kNoDimensions;
  }
}

StyleExtractor::~StyleExtractor() {}

// Return a Declarations* from the style attribute of an element.  If
// there is no style, return NULL.
Css::Declarations* StyleExtractor::GetDeclsFromElement(HtmlElement* element,
                                                       int64 max_style_bytes,
                                                       bool* over_bound) {
  HtmlElement::Attribute* style = element->FindAttribute(HtmlName::kStyle);
  if ((style != nullptr) && (style->DecodedValueOrNull() != nullptr)) {
    if (max_style_bytes > 0 &&
        static_cast<int64>(strlen(style->DecodedValueOrNull())) >
            max_style_bytes) {
      *over_bound = true;
      return nullptr;
    }
    Css::Parser parser(style->DecodedValueOrNull());
    return parser.ParseDeclarations();
  }
  return nullptr;
}

void VectorizeMediaAttribute(const StringPiece& input_media,
                             StringVector* output_vector) {
  // Split on commas, trim whitespace from each element found, delete empties.
  // Note that we hand trim because SplitStringPieceToVector() trims elements
  // of zero length but not those comprising one or more whitespace chars.
  StringPieceVector media_vector;
  SplitStringPieceToVector(input_media, ",", &media_vector, false);
  std::vector<StringPiece>::iterator it;
  for (it = media_vector.begin(); it != media_vector.end(); ++it) {
    TrimWhitespace(&(*it));
    if (StringCaseEqual(*it, kAllMedia)) {
      // Special case: an element of value 'all'.
      output_vector->clear();
      break;
    } else if (!it->empty()) {
      it->CopyToString(StringVectorAdd(output_vector));
    }
  }

  return;
}

GoogleString StringifyMediaVector(const StringVector& input_media) {
  GoogleString result;
  // Special case: inverse of the special rule in the vectorize function.
  if (input_media.empty()) {
    result = kAllMedia;
  } else {
    AppendJoinCollection(&result, input_media, ",");
  }
  return result;
}

bool IsComplexMediaQuery(const Css::MediaQuery& query) {
  return (query.qualifier() != Css::MediaQuery::NO_QUALIFIER ||
          !query.expressions().empty());
}

bool ConvertMediaQueriesToStringVector(const Css::MediaQueries& in_vector,
                                       StringVector* out_vector) {
  out_vector->clear();
  Css::MediaQueries::const_iterator iter;
  for (iter = in_vector.begin(); iter != in_vector.end(); ++iter) {
    // Reject complex media queries immediately.
    if (IsComplexMediaQuery(**iter)) {
      out_vector->clear();
      return false;
    } else {
      const UnicodeText& media_type = (*iter)->media_type();
      StringPiece element(media_type.utf8_data(), media_type.utf8_length());
      TrimWhitespace(&element);
      if (!element.empty()) {
        element.CopyToString(StringVectorAdd(out_vector));
      }
    }
  }
  return true;
}

void ConvertStringVectorToMediaQueries(const StringVector& in_vector,
                                       Css::MediaQueries* out_vector) {
  out_vector->Clear();
  std::vector<GoogleString>::const_iterator iter;
  for (iter = in_vector.begin(); iter != in_vector.end(); ++iter) {
    StringPiece element(*iter);
    TrimWhitespace(&element);
    if (!element.empty()) {
      Css::MediaQuery* query = new Css::MediaQuery;
      query->set_media_type(UTF8ToUnicodeText(element.data(), element.size()));
      out_vector->push_back(query);
    }
  }
}

void ClearVectorIfContainsMediaAll(StringVector* media) {
  StringVector::const_iterator iter;
  for (iter = media->begin(); iter != media->end(); ++iter) {
    if (StringCaseEqual(*iter, kAllMedia)) {
      media->clear();
      break;
    }
  }
}

namespace {

// Does the given data start with the given word followed by whitespace, '(', or
// end of string?  If so, strip the token and spaces and return true.  Otherwise
// return false and leave data alone.
bool StartsWithWord(const StringPiece& word, StringPiece* data) {
  // Make a local copy, so we only shorten on success.
  StringPiece local(*data);
  if (!local.starts_with(word)) {
    return false;
  }
  local.remove_prefix(word.size());
  if (TrimLeadingWhitespace(&local) || local.empty() || local[0] == '(') {
    *data = local;
    return true;
  }
  return false;
}

}  // namespace

bool IsReferenceToDocument(StringPiece url) {
  // URL parsing drops spaces and control characters at the start.
  while (!url.empty() && static_cast<unsigned char>(url[0]) <= ' ') {
    url.remove_prefix(1);
  }
  return url.empty() || url[0] == '#';
}

namespace {

// The CSS parser skips comments after a parenthesis. Returns true if css has a
// '(' that is followed by one or more comments and then a '?' or an escape,
// with or without spaces. The '(' and what follows could also be part of a
// string, so each '(' counts, those in comments too. Comments that are open at
// a "*/" all end there, which is why one pass is enough.
bool HasQueryAfterComments(StringPiece css, size_t* steps) {
  bool at_start = false;       // Only spaces since a '('.
  bool after_comment = false;  // Only spaces since the end of a comment.
  bool in_comment = false;
  size_t body = StringPiece::npos;   // Where the text of a new comment starts.
  size_t after = StringPiece::npos;  // The first character after a comment.
  for (size_t i = 0; i < css.size(); ++i) {
    ++*steps;
    const char c = css[i];
    const char next = i + 1 < css.size() ? css[i + 1] : '\0';
    if (i == body) {
      in_comment = true;
    }
    if (i == after) {
      after_comment = true;
    }
    if (after_comment && (c == '?' || c == '\\')) {
      return true;
    }
    if (c == '/' && next == '*' && (at_start || after_comment)) {
      body = i + 2;
    } else if (c == '*' && next == '/' && in_comment) {
      in_comment = false;
      after = i + 2;
    }
    if (static_cast<unsigned char>(c) > ' ') {
      at_start = c == '(';
      after_comment = false;
    }
  }
  return false;
}

}  // namespace

bool MayHaveQueryOnlyReference(StringPiece css, size_t* steps) {
  size_t unused_steps = 0;
  if (steps == nullptr) {
    steps = &unused_steps;
  }
  if (HasQueryAfterComments(css, steps)) {
    return true;
  }
  // Looks at what precedes each '?': the start of a string or of a url(, with
  // or without spaces.
  bool at_start = false;
  for (size_t i = 0; i < css.size(); ++i) {
    ++*steps;
    uint32 c = static_cast<unsigned char>(css[i]);
    if (c == '(' || c == '"' || c == '\'') {
      at_start = true;
      continue;
    }
    if (c == '\\' && at_start && i + 1 < css.size()) {
      // An escape: up to six hex digits, or the next character itself (which
      // for a newline in a string means nothing at all).
      size_t end = i + 1;
      uint32 value = 0;
      while (end < css.size() && end < i + 7 && IsHexDigit(css[end])) {
        const char digit = LowerChar(css[end]);
        value = value * 16 + (digit <= '9' ? digit - '0' : digit - 'a' + 10);
        ++end;
        ++*steps;
      }
      c = end > i + 1 ? value : static_cast<unsigned char>(css[end++]);
      i = end - 1;
    }
    if (c == '?' && at_start) {
      return true;
    }
    if (c > ' ') {
      at_start = false;
    }
  }
  return false;
}

bool CanMediaAffectScreen(const StringPiece& media) {
  // TODO(jmaessen): re-implement via CSS parser once it has an entry point for
  // media parsing.
  if (media.empty()) {
    // Media type "" appears to be either screen or all depending on spec
    // version, and affects the screen either way.
    return true;
  }
  StringPieceVector media_vector;
  SplitStringPieceToVector(media, ",", &media_vector, true);
  for (auto current : media_vector) {
    TrimLeadingWhitespace(&current);
    // Recognize a CSS3 media query.  We are generous in our recognition here:
    // we'll take anything that contains "screen" or "all" as a token.  Compare
    // with http://www.w3.org/TR/css3-mediaqueries/ which is relatively strict.
    // Note that we rely on the fact that the media itself must come first, so
    // we stop once we've seen that or a left paren.  Also, we don't require
    // whitespace before (.
    // First, we strip a leading "only" if it exists.  This is a no-op in CSS3
    // (but causes CSS2 to not use this rule).
    StartsWithWord("only", &current);
    bool initial_not = StartsWithWord("not", &current);
    bool screen_medium =
        StartsWithWord("screen", &current) || StartsWithWord("all", &current);
    if (screen_medium || current.empty() || current[0] == '(') {
      // Affects screen, unless there was an initial not.
      if (!initial_not) {
        return true;
      }
      // "not" negates the entire media query, not just the media type, so a
      // negated query with a condition ("not screen and (color)") is still
      // true on screens where the condition fails. Only a bare "not screen"
      // or "not all" can never affect a screen.
      if (screen_medium && !current.empty()) {
        return true;
      }
    } else if (initial_not) {
      // Something like "not print" that affects screen.
      return true;
    }
  }
  return false;
}

GoogleString JsDetectableSelector(const Css::Selector& selector) {
  // Create a temporary selector representing the desired result that shares
  // structure with the given selector.  We do this because a SimpleSelector
  // isn't copyable without about another page of code.  We're only creating
  // this AST fragment locally and throwing it away.
  Css::Selector trimmed;
  for (auto simple_selectors : selector) {
    std::unique_ptr<Css::SimpleSelectors> trimmed_selectors(
        new Css::SimpleSelectors(simple_selectors->combinator()));
    for (auto simple_selector : *simple_selectors) {
      // For now we simply discard all pseudoclass attributes.
      // TODO(jmaessen): Only discard pseudoclass attributes that
      // refer to UI elements or dynamic pseudo-classes; see
      // http://www.w3.org/TR/selectors/#pseudo-classes
      if (simple_selector->type() != Css::SimpleSelector::PSEUDOCLASS) {
        trimmed_selectors->push_back(simple_selector);
      }
    }
    if (trimmed_selectors->empty()) {
      // If there's no simple selector at this point, our combinators may have
      // gotten messed up.  Conservatively truncate the Css selector.  This
      // should be difficult in practice, as it requires rules like "p > :hover
      // > a" whose exact interpretation are ambiguous.  We'll truncate such a
      // rule to "p".  Note that rules like "p :hover a" should end up sensibly
      // as "p a".
      break;
    }
    trimmed.push_back(trimmed_selectors.release());
  }
  GoogleString result(trimmed.ToString());
  for (auto& trimmed_selectors : trimmed) {
    // Remove the SimpleSelector objects without cleaning them up, since we
    // don't own them.
    trimmed_selectors->clear();
  }
  return result;
}

bool IsLicenseComment(const StringPiece& comment) {
  return comment.starts_with("/*!") ||
         comment.find("@license") != StringPiece::npos ||
         comment.find("@preserve") != StringPiece::npos;
}

namespace {

// Whether `c` can be part of a CSS name, such as that of a function.
bool IsCssNameChar(char c) {
  return IsAsciiAlphaNumeric(c) || c == '-' || c == '_' ||
         static_cast<unsigned char>(c) >= 0x80;
}

}  // namespace

void ExtractLicenseComments(const StringPiece& css, StringVector* comments) {
  const size_t n = css.size();
  size_t i = 0;
  // Set when the text ends inside an unquoted url(): no later one is closed
  // either, so none is looked at again.
  bool unclosed_url = false;
  while (i < n) {
    const char c = css[i];
    if (c == '/' && i + 1 < n && css[i + 1] == '*') {
      size_t end = css.find("*/", i + 2);
      if (end == StringPiece::npos) {
        return;  // Unterminated comment: not kept.
      }
      end += 2;
      StringPiece comment = css.substr(i, end - i);
      if (IsLicenseComment(comment)) {
        comments->push_back(GoogleString(comment));
      }
      i = end;
    } else if (c == '"' || c == '\'') {
      // String literal: skip to the closing quote (an unescaped line end also
      // ends it, as in the CSS tokenizer).
      ++i;
      while (i < n && css[i] != c && css[i] != '\n' && css[i] != '\r' &&
             css[i] != '\f') {
        if (css[i] == '\\') {
          // An escaped CR LF is one line end.
          i += css.substr(i + 1).starts_with("\r\n") ? 3 : 2;
        } else {
          ++i;
        }
      }
      ++i;
    } else if ((c == 'u' || c == 'U') && i + 3 < n &&
               StringCaseEqual(css.substr(i, 4), "url(") &&
               (i == 0 || !IsCssNameChar(css[i - 1]))) {
      i += 4;
      while (i < n && (css[i] == ' ' || css[i] == '\t' || css[i] == '\n' ||
                       css[i] == '\r' || css[i] == '\f')) {
        ++i;
      }
      if (i < n && css[i] != '"' && css[i] != '\'' && !unclosed_url) {
        // Unquoted url(): no comments inside; skip to the closing paren. If
        // there is none, read on as if this were no URL.
        size_t end = i;
        while (end < n && css[end] != ')') {
          end += (css[end] == '\\') ? 2 : 1;
        }
        if (end < n) {
          i = end + 1;
        } else {
          unclosed_url = true;
        }
      }
    } else {
      ++i;
    }
  }
}

void InsertLicenseComments(const StringVector& comments, GoogleString* css,
                           size_t* bytes_searched) {
  if (comments.empty()) {
    return;
  }
  size_t pos = 0;
  if (StringPiece(*css).starts_with("\xEF\xBB\xBF")) {
    pos = 3;
  }
  if (StringPiece(*css).substr(pos).starts_with("@charset ")) {
    // Skip the rule: up to the first ';' that is outside the quoted name.
    size_t i = pos + 9;
    char quote = 0;
    while (i < css->size()) {
      const char c = (*css)[i];
      if (quote != 0) {
        if (c == '\\') {
          ++i;
        } else if (c == quote) {
          quote = 0;
        }
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == ';') {
        break;
      }
      ++i;
    }
    pos = (i < css->size()) ? i + 1 : pos;
  }
  // Skip the comments the output already holds and those added before. The
  // set keeps this near linear in the number of comments.
  StringVector present;
  ExtractLicenseComments(*css, &present);
  StringSet seen(present.begin(), present.end());
  if (bytes_searched != nullptr) {
    *bytes_searched += css->size();
  }
  GoogleString insertion;
  for (const GoogleString& comment : comments) {
    if (bytes_searched != nullptr) {
      *bytes_searched += comment.size();
    }
    if (!seen.insert(comment).second) {
      continue;
    }
    StrAppend(&insertion, comment, "\n");
  }
  css->insert(pos, insertion);
}

}  // namespace css_util

}  // namespace net_instaweb

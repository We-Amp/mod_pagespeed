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

#include "pagespeed/kernel/html/html_lexer.h"

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstddef>  // for size_t
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>

#include "base/logging.h"
////#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_event.h"
#include "pagespeed/kernel/html/html_keywords.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/html_page_limit.h"
#include "pagespeed/kernel/html/html_parse.h"

namespace net_instaweb {

namespace {

// TODO(jmarantz): consider making these sorted-lists be an enum field
// in the table in html_name.gperf.  I'm not sure if that would make things
// noticably faster or not.

// These tags can be specified in documents without a brief "/>",
// or an explicit </tag>, according to the Chrome Developer Tools console.  See:
//
// http://www.whatwg.org/specs/web-apps/current-work/multipage/
// syntax.html#void-elements
const HtmlName::Keyword kImplicitlyClosedHtmlTags[] = {
    HtmlName::kXml,   HtmlName::kArea,   HtmlName::kBase,  HtmlName::kBr,
    HtmlName::kCol,   HtmlName::kEmbed,  HtmlName::kHr,    HtmlName::kImg,
    HtmlName::kInput, HtmlName::kKeygen, HtmlName::kLink,  HtmlName::kMeta,
    HtmlName::kParam, HtmlName::kSource, HtmlName::kTrack, HtmlName::kWbr,
};

// Void HTML elements that have no HtmlName keyword.  Like the elements above,
// they never have content: what follows the start tag is their sibling.
const char* const kKeywordlessVoidHtmlTags[] = {"basefont", "bgsound"};

// These tags cannot be closed using the brief syntax; they must
// be closed by using an explicit </TAG>.
const HtmlName::Keyword kNonBriefTerminatedTags[] = {
    HtmlName::kA,      HtmlName::kDiv,
    HtmlName::kHeader,  // TODO(jmaessen): All div-like tags?
    HtmlName::kIframe, HtmlName::kNav,      HtmlName::kScript, HtmlName::kSpan,
    HtmlName::kStyle,  HtmlName::kTextarea, HtmlName::kXmp,
};

// These tags cause the text inside them to be retained literally and not
// interpreted. See
// http://www.whatwg.org/specs/web-apps/current-work/multipage/the-end.html#parsing-html-fragments
// for more information.
//
// Note that we do not include noscript, noembed, or noframes tags
// here. For noembed and noframes, HTML5 compatible user agents will
// not parse their contents, but older user agents that don't support
// embed/frames tags will still parse their contents. noscript content
// is parsed conditionally depending on whether the client has
// scripting enabled. Thus we need to parse the content within these
// tags as HTML, since some user agents will parse their contents as
// HTML. These tags are included in kSometimesLiteralTags below.
//
// In addition, we do not include the 'plaintext' tag in kLiteralTags,
// since it works slightly differently from the other literal
// tags. plaintext indicates that *all* text that follows, up to end
// of document, should be interpreted as plain text. There is no
// closing plaintext tag. Thus, if we want to support plaintext, we
// need to handle it differently from the kLiteralTags.
const HtmlName::Keyword kLiteralTags[] = {
    HtmlName::kIframe,   HtmlName::kScript, HtmlName::kStyle,
    HtmlName::kTextarea, HtmlName::kTitle,  HtmlName::kXmp,
};

// These tags cause the text inside them to be retained literally and
// not interpreted in some user agents. Since some user agents will
// interpret the contents of these tags, our lexer never treats them
// as literal tags. However, a filter that wants to insert new tags
// that should be processed by all user agents should not insert those
// elements into one of these tags.
const HtmlName::Keyword kSometimesLiteralTags[] = {
    HtmlName::kNoembed,
    HtmlName::kNoframes,
    HtmlName::kNoscript,
};

// We start our stack-iterations from 1, because we put a NULL into
// position 0 to reduce special-cases.
const int kStartStack = 1;

// Maximum size for token_ or attr_value_ accumulation buffers.
// Prevents DoS via crafted HTML with unclosed comments, giant tag names,
// or enormous attribute values that grow token_ without bound.
const size_t kMaxTokenSize = 10UL * 1024 * 1024;  // 10MB

#ifndef NDEBUG
#define CHECK_KEYWORD_SET_ORDERING(keywords) \
  CheckKeywordSetOrdering(keywords, std::size(keywords))
void CheckKeywordSetOrdering(const HtmlName::Keyword* keywords, int num) {
  for (int i = 1; i < num; ++i) {
    DCHECK_GT(keywords[i], keywords[i - 1]);
  }
}
#endif

bool IsInSet(const HtmlName::Keyword* keywords, int num,
             HtmlName::Keyword keyword) {
  const HtmlName::Keyword* end = keywords + num;
  return std::binary_search(keywords, end, keyword);
}

#define IS_IN_SET(keywords, keyword) \
  IsInSet(keywords, std::size(keywords), keyword)

// Inline SVG and MathML ("foreign content") follow the HTML Standard,
// section 13.2.6 (tree construction dispatcher) and section 13.2.6.5 (the
// rules for parsing tokens in foreign content).  Tag names compare
// ASCII case-insensitively, as the tokenizer lowercases them.

// Whether name, compared ASCII case-insensitively, is in names, which holds
// lowercase strings in strcmp order.
// A name with a NUL byte in it is in none of the sets.
bool NameIsOneOf(StringPiece name, const char* const* names, size_t num) {
  char lower[32];
  if (name.size() >= sizeof(lower) || name.find('\0') != StringPiece::npos) {
    return false;
  }
  for (size_t i = 0; i < name.size(); ++i) {
    lower[i] = LowerChar(name[i]);
  }
  lower[name.size()] = '\0';
  return std::binary_search(
      names, names + num, static_cast<const char*>(lower),
      [](const char* a, const char* b) { return strcmp(a, b) < 0; });
}

#define NAME_IS_ONE_OF(name, names) NameIsOneOf(name, names, std::size(names))

#ifndef NDEBUG
#define CHECK_NAME_SET_ORDERING(names) \
  CheckNameSetOrdering(names, std::size(names))
void CheckNameSetOrdering(const char* const* names, size_t num) {
  for (size_t i = 0; i < num; ++i) {
    for (const char* c = names[i]; *c != '\0'; ++c) {
      DCHECK_EQ(*c, LowerChar(*c)) << names[i];
    }
    if (i > 0) {
      DCHECK_LT(strcmp(names[i - 1], names[i]), 0) << names[i];
    }
  }
}
#endif

// Start tags that end foreign content: the current node is popped until it
// is an HTML element or an integration point, and the tag is then handled
// as HTML.  HTML Standard section 13.2.6.5.  "font" is handled separately:
// it ends foreign content only with a color, face or size attribute.
const char* const kForeignBreakoutStartTags[] = {
    "b",      "big",    "blockquote", "body",    "br",    "center", "code",
    "dd",     "div",    "dl",         "dt",      "em",    "embed",  "h1",
    "h2",     "h3",     "h4",         "h5",      "h6",    "head",   "hr",
    "i",      "img",    "li",         "listing", "menu",  "meta",   "nobr",
    "ol",     "p",      "pre",        "ruby",    "s",     "small",  "span",
    "strike", "strong", "sub",        "sup",     "table", "tt",     "u",
    "ul",     "var",
};

const char* const kForeignBreakoutFontAttributes[] = {"color", "face", "size"};

// End tags that end foreign content in the same way.
const char* const kForeignBreakoutEndTags[] = {"br", "p"};

// SVG elements that are HTML integration points.
const char* const kSvgHtmlIntegrationPoints[] = {"desc", "foreignobject",
                                                 "title"};

// MathML elements that are MathML text integration points.
const char* const kMathMlTextIntegrationPoints[] = {"mi", "mn", "mo", "ms",
                                                    "mtext"};

// Start tags that stay MathML inside a MathML text integration point.
const char* const kMathMlTextIntegrationPointExceptions[] = {"malignmark",
                                                             "mglyph"};

// Values of the encoding attribute that make a MathML annotation-xml element
// an HTML integration point.
const char* const kAnnotationXmlHtmlEncodings[] = {"application/xhtml+xml",
                                                   "text/html"};

// The following sets apply when an end tag handled by the HTML rules has to
// walk past an SVG or MathML element (HTML Standard section 13.2.6.4.7, "in
// body" end tags).

// End tags that never pop elements in that case: </body> and </html> only
// switch the insertion mode, </head> is ignored, and </form> takes the form
// out of the stack without closing what is above it.
const char* const kEndTagsThatDoNotPop[] = {"body", "form", "head", "html"};

// Formatting elements.  Their end tag closes the elements above them only
// when no special element lies in between (the adoption agency algorithm
// leaves the current node in place otherwise).
const char* const kFormattingElements[] = {
    "a",    "b", "big",   "code",   "em",     "font", "i",
    "nobr", "s", "small", "strike", "strong", "tt",   "u",
};

// End tags that close the matching element when it is in scope, whatever
// lies above it.  The search for one stops at a scope boundary.
const char* const kEndTagsClosingInScope[] = {
    "address", "applet",  "article",  "aside",      "blockquote", "button",
    "center",  "dd",      "details",  "dialog",     "dir",        "div",
    "dl",      "dt",      "fieldset", "figcaption", "figure",     "footer",
    "h1",      "h2",      "h3",       "h4",         "h5",         "h6",
    "header",  "hgroup",  "li",       "listing",    "main",       "marquee",
    "menu",    "nav",     "object",   "ol",         "pre",        "search",
    "section", "summary", "ul",
};

// HTML elements that bound the default scope; the MathML and SVG
// integration points and annotation-xml bound it too.
const char* const kScopeBoundaries[] = {
    "applet", "caption", "html",     "marquee", "object",
    "table",  "td",      "template", "th",
};

// Further boundaries of the list item scope, used for </li>.
const char* const kListItemScopeBoundaries[] = {"ol", "ul"};

// End tags of the table and select family, whose handling depends on
// insertion modes the parser does not track; they keep the parser's
// long-standing matching.
const char* const kTableFamilyEndTags[] = {
    "caption", "col", "colgroup", "optgroup", "option", "select", "table",
    "tbody",   "td",  "template", "tfoot",    "th",     "thead",  "tr",
};

// The table elements whose end tags close them in table scope (HTML Standard
// sections 13.2.6.4.9 to 13.2.6.4.15): the scope is bounded only by table
// and template, so these end tags reach past an SVG or MathML integration
// point.
const char* const kTableStructureElements[] = {
    "caption", "table", "tbody", "td", "tfoot", "th", "thead", "tr",
};

// Table start tags, and the open table elements browsers close when they
// see one: a cell start tag closes the current cell (and an open caption), a
// row start tag also the current row, and a section, caption or column
// start tag also the current section.
const char* const kCellStartTags[] = {"td", "th"};
const char* const kClosedByCellStartTag[] = {"caption", "td", "th"};
const char* const kClosedByRowStartTag[] = {"caption", "td", "th", "tr"};
const char* const kSectionStartTags[] = {"caption", "col",   "colgroup",
                                         "tbody",   "tfoot", "thead"};
const char* const kClosedBySectionStartTag[] = {
    "caption", "tbody", "td", "tfoot", "th", "thead", "tr",
};

// The open table elements in whose insertion mode a <table> start tag
// closes the current table ("in table", "in table body" and "in row"); in a
// cell or caption it opens a nested table instead.
const char* const kTableClosedByTableStartTag[] = {"table", "tbody", "tfoot",
                                                   "thead", "tr"};

// Sections and rows, closed by their own end tags and, from a cell, by the
// end tag of the row or section around it.
const char* const kTableSections[] = {"tbody", "tfoot", "thead"};
const char* const kTableRowAndSections[] = {"tbody", "tfoot", "thead", "tr"};

// Elements whose content browsers parse as text (for noscript, when scripts
// run; for plaintext, to the end of the input), although this parser parses
// it as HTML (see kSometimesLiteralTags) and treats <plaintext> as an
// ordinary element.  A start or end tag inside one of these is text in
// browsers, so it does not open, close or end anything around it.
const char* const kTextInBrowsersElements[] = {"noembed", "noframes",
                                               "noscript", "plaintext"};

// Start tags with their own handling in the HTML Standard's "in body"
// insertion mode that are ignored, converted, or close other elements
// regardless of their position (see StartTagHandledOtherwiseInBrowsers()).
const char* const kStartTagsHandledOtherwise[] = {
    "body", "command", "frame", "frameset", "head", "html", "image", "isindex",
};
// Table start tags that browsers drop outside a table.
const char* const kTablePartStartTags[] = {
    "caption", "col", "colgroup", "tbody", "td", "tfoot", "th", "thead", "tr",
};
const char* const kHeadingTags[] = {"h1", "h2", "h3", "h4", "h5", "h6"};
// Special elements that do not stop the search for an open li, dd or dt.
const char* const kListItemSearchPassThrough[] = {"address", "div", "p"};

// Start tags that close an open <p> in button scope (HTML Standard, "in
// body": "If the stack of open elements has a p element in button scope,
// then close a p element").  <form> and <table> are handled apart; see
// CloseParagraphForStartTag().  For <li>, <dd> and <dt>, the loop that first
// closes an open list item or definition is not modelled here (the
// auto-close rules close one only when it is the parent), so in
// <li><span><li> the second item still nests.
const char* const kParagraphClosingStartTags[] = {
    "address",  "article",    "aside",     "blockquote", "center", "dd",
    "details",  "dialog",     "dir",       "div",        "dl",     "dt",
    "fieldset", "figcaption", "figure",    "footer",     "h1",     "h2",
    "h3",       "h4",         "h5",        "h6",         "header", "hgroup",
    "hr",       "li",         "listing",   "main",       "menu",   "nav",
    "ol",       "p",          "plaintext", "pre",        "search", "section",
    "summary",  "ul",         "xmp",
};

// HTML elements that bound the button scope; the MathML and SVG integration
// points and annotation-xml bound it too.
const char* const kButtonScopeBoundaries[] = {
    "applet", "button", "caption", "html",     "marquee", "object",
    "select", "table",  "td",      "template", "th",
};

// HTML elements in the parser's 'special' category.
const char* const kSpecialHtmlElements[] = {
    "address",    "applet",   "area",       "article",  "aside",   "base",
    "basefont",   "bgsound",  "blockquote", "body",     "br",      "button",
    "caption",    "center",   "col",        "colgroup", "dd",      "details",
    "dir",        "div",      "dl",         "dt",       "embed",   "fieldset",
    "figcaption", "figure",   "footer",     "form",     "frame",   "frameset",
    "h1",         "h2",       "h3",         "h4",       "h5",      "h6",
    "head",       "header",   "hgroup",     "hr",       "html",    "iframe",
    "img",        "input",    "keygen",     "li",       "link",    "listing",
    "main",       "marquee",  "menu",       "meta",     "nav",     "noembed",
    "noframes",   "noscript", "object",     "ol",       "p",       "param",
    "plaintext",  "pre",      "script",     "search",   "section", "select",
    "source",     "style",    "summary",    "table",    "tbody",   "td",
    "template",   "textarea", "tfoot",      "th",       "thead",   "title",
    "tr",         "track",    "ul",         "wbr",      "xmp",
};

bool IsForeignBreakoutStartTag(const HtmlElement& element) {
  StringPiece name = element.name_str();
  if (NAME_IS_ONE_OF(name, kForeignBreakoutStartTags)) {
    return true;
  }
  if (StringCaseEqual(name, "font")) {
    for (const auto& attr : element.attributes()) {
      if (NAME_IS_ONE_OF(attr.name_str(), kForeignBreakoutFontAttributes)) {
        return true;
      }
    }
  }
  return false;
}

}  // namespace

// TODO(jmarantz): support multi-byte encodings
// TODO(jmarantz): emit close-tags immediately for selected html tags,
//   rather than waiting for the next explicit close-tag to force a rebalance.
//   See http://www.whatwg.org/specs/web-apps/current-work/multipage/
//   syntax.html#optional-tags

HtmlLexer::HtmlLexer(HtmlParse* html_parse)
    : html_parse_(html_parse),
      state_(START),
      attr_quote_(HtmlElement::NO_QUOTE),
      has_attr_value_(false),
      element_(nullptr),
      line_(1),
      tag_start_line_(-1),
      script_escape_state_(HtmlCommentEscapeState::kNone),
      discard_until_start_state_for_error_recovery_(false),
      end_tag_with_attributes_(false),
      content_type_(kContentTypeXml),  // Not HTML until StartParse().
      size_limit_exceeded_(false),
      skip_parsing_(false),
      size_limit_(-1),
      passing_through_(false),
      pass_through_after_(kHtmlPageLimitBytes) {
#ifndef NDEBUG
  CHECK_KEYWORD_SET_ORDERING(kImplicitlyClosedHtmlTags);
  CHECK_KEYWORD_SET_ORDERING(kNonBriefTerminatedTags);
  CHECK_KEYWORD_SET_ORDERING(kLiteralTags);
  CHECK_KEYWORD_SET_ORDERING(kSometimesLiteralTags);
  CHECK_NAME_SET_ORDERING(kKeywordlessVoidHtmlTags);
  CHECK_NAME_SET_ORDERING(kForeignBreakoutStartTags);
  CHECK_NAME_SET_ORDERING(kForeignBreakoutFontAttributes);
  CHECK_NAME_SET_ORDERING(kForeignBreakoutEndTags);
  CHECK_NAME_SET_ORDERING(kSvgHtmlIntegrationPoints);
  CHECK_NAME_SET_ORDERING(kMathMlTextIntegrationPoints);
  CHECK_NAME_SET_ORDERING(kMathMlTextIntegrationPointExceptions);
  CHECK_NAME_SET_ORDERING(kAnnotationXmlHtmlEncodings);
  CHECK_NAME_SET_ORDERING(kEndTagsThatDoNotPop);
  CHECK_NAME_SET_ORDERING(kFormattingElements);
  CHECK_NAME_SET_ORDERING(kEndTagsClosingInScope);
  CHECK_NAME_SET_ORDERING(kScopeBoundaries);
  CHECK_NAME_SET_ORDERING(kListItemScopeBoundaries);
  CHECK_NAME_SET_ORDERING(kTableFamilyEndTags);
  CHECK_NAME_SET_ORDERING(kSpecialHtmlElements);
  CHECK_NAME_SET_ORDERING(kStartTagsHandledOtherwise);
  CHECK_NAME_SET_ORDERING(kTablePartStartTags);
  CHECK_NAME_SET_ORDERING(kHeadingTags);
  CHECK_NAME_SET_ORDERING(kListItemSearchPassThrough);
  CHECK_NAME_SET_ORDERING(kTableStructureElements);
  CHECK_NAME_SET_ORDERING(kCellStartTags);
  CHECK_NAME_SET_ORDERING(kClosedByCellStartTag);
  CHECK_NAME_SET_ORDERING(kClosedByRowStartTag);
  CHECK_NAME_SET_ORDERING(kSectionStartTags);
  CHECK_NAME_SET_ORDERING(kClosedBySectionStartTag);
  CHECK_NAME_SET_ORDERING(kTableClosedByTableStartTag);
  CHECK_NAME_SET_ORDERING(kTableSections);
  CHECK_NAME_SET_ORDERING(kTableRowAndSections);
  CHECK_NAME_SET_ORDERING(kTextInBrowsersElements);
  CHECK_NAME_SET_ORDERING(kParagraphClosingStartTags);
  CHECK_NAME_SET_ORDERING(kButtonScopeBoundaries);
#endif
}

HtmlLexer::~HtmlLexer() {}

void HtmlLexer::EvalStart(char c) {
  if (c == '<') {
    literal_.resize(literal_.size() - 1);
    EmitLiteral();
    document_start_ = false;
    literal_ += c;
    state_ = TAG;
    discard_until_start_state_for_error_recovery_ = false;
    tag_start_line_ = line_;
    tag_start_byte_offset_ = current_byte_offset_;
  } else {
    state_ = START;
  }
}

// Browsers only allow letters for first char in tag name --- see
// HTML5 "Tag open state"
bool HtmlLexer::IsLegalTagFirstChar(char c) {
  // An ASCII letter, whatever the C library's locale: under a locale such as
  // ISO-8859-1 isalpha() would also take bytes above 0x7f.
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

// ... and letters, digits, unicode and some symbols for subsequent chars.
// Based on a test of Firefox and Chrome.
//
// TODO(jmarantz): revisit these predicates based on
// http://www.w3.org/TR/REC-xml/#NT-NameChar .  This
// XML spec may or may not inform of us of what we need to do
// to parse all HTML on the web.
// TODO(morlovich): It's completely bogus for HTML.
bool HtmlLexer::IsLegalTagChar(char c) {
  return (IsI18nChar(c) || IsLegalTagFirstChar(c) || (c >= '0' && c <= '9') ||
          (c == '<') || (c == '-') || (c == '#') || (c == '_') || (c == ':'));
}

// After its first letter, a tag name runs to whitespace, '/' or '>' (HTML
// Standard, "Tag name state"); any other character, '&', '.', '"' or a NUL
// included, is part of the name.  (Browsers read a NUL there as U+FFFD; the
// name keeps the byte, so the output bytes match the input.)
bool HtmlLexer::IsTagNameChar(char c) {
  return (c != '/') && (c != '>') && !IsHtmlSpace(c);
}

// TODO(morlovich): This is even more bogus, since it's true for
// anything that's not =, >, / or whitespace.
bool HtmlLexer::IsLegalAttrNameChar(char c) {
  return (IsI18nChar(c) ||
          ((c != '=') && (c != '>') && (c != '/') && !IsHtmlSpace(c)));
}

// Handle the case where "<" was recently parsed.
// HTML5 spec state name: Tag open state
void HtmlLexer::EvalTag(char c) {
  if (c == '/') {
    state_ = TAG_CLOSE_NO_NAME;
  } else if (IsLegalTagFirstChar(c)) {  // "<x"
    state_ = TAG_OPEN;
    discard_until_start_state_for_error_recovery_ = false;
    token_ += c;
  } else if (c == '!') {
    state_ = COMMENT_START1;
  } else if (c == '?') {
    state_ = BOGUS_COMMENT;
  } else {
    //  Illegal tag syntax; just pass it through as raw characters
    SyntaxError("Invalid tag syntax: unexpected sequence `<%c'", c);
    EvalStart(c);
  }
}

// Handle the case where "<x" was recently parsed.  We will stay in this
// state as long as we keep seeing legal tag characters, appending to
// token_ for each character.
void HtmlLexer::EvalTagOpen(char c) {
  if (IsTagNameChar(c)) {
    token_ += c;
  } else if (c == '>') {
    MakeElement();
    EmitTagOpen(true);
  } else if (c == '/') {
    state_ = TAG_BRIEF_CLOSE;
  } else if (IsHtmlSpace(c)) {
    state_ = TAG_ATTRIBUTE;
  } else {
    // Some other punctuation.  Not sure what to do.  Let's run this
    // on the web and see what breaks & decide what to do.  E.g. "<x&"
    SyntaxError("Invalid character `%c` while parsing tag `%s'", c,
                token_.c_str());
    token_.clear();
    state_ = START;
  }
}

// Handle several cases of seeing "/" in the middle of a tag.
// Examples: "<x/", "<x /", "<x foo/", "<x foo /"
// Important thing to note about this is
// that this state isn't entered when parsing an attribute value, e.g.
// after =, only before it.
// HTML5 spec state name:  Self-closing start tag state.
void HtmlLexer::EvalTagBriefClose(char c) {
  DCHECK(!has_attr_value_);
  if (c == '>') {
    // FinishAttribute is robust with attr_name_ being empty,
    // which happens if we just have <foo/>; we might need to actually
    // create the element itself, though.
    if (!discard_until_start_state_for_error_recovery_) {
      MakeElement();
    }
    FinishAttribute(c, has_attr_value_, true /* self-closing*/);
  } else {
    if (!attr_name_.empty()) {
      MakeAttribute(has_attr_value_);
    }
    state_ = TAG_ATTRIBUTE;
    EvalAttribute(c);
  }
}

// Called after </
// HTML5 spec state name: End tag open state
void HtmlLexer::EvalTagCloseNoName(char c) {
  // An end tag name starts with an ASCII letter (HTML Standard, "End tag open
  // state"). Anything else but '>' starts a bogus comment that ends at the
  // first '>', whatever quotes are in it: "</1 a='>" is all of it.
  if (IsLegalTagFirstChar(c)) {
    token_ += c;
    state_ = TAG_CLOSE;
  } else if (c == '>') {
    SyntaxError("Invalid tag syntax: </>");
    token_.clear();
    if (!document_mode_known_) {
      // Browsers drop "</>".  It stays in the output as text, but it does
      // not fix the document mode before a doctype.
      EmitLiteral(false /* is_text */);
    }
    EvalStart(c);
  } else {
    // Anything else after </ is handled as bogus comment.
    state_ = BOGUS_COMMENT;
  }
}

// Handle the case where "</a" was recently parsed.  This function
// is also called for "</a ", in which case state will be TAG_CLOSE_TERMINATE.
// We distinguish that case to report an error on "</a b>".
void HtmlLexer::EvalTagClose(char c) {
  if ((state_ != TAG_CLOSE_TERMINATE) && IsTagNameChar(c)) {  // "</x"
    token_ += c;
  } else if (!token_.empty() && c != '>' && !IsHtmlSpace(c) &&
             (state_ == TAG_CLOSE_TERMINATE || c == '/')) {
    // "</a b" or "</a/": browsers read attributes after an end tag's name and
    // ignore them; the end tag ends at the '>' that ends them.  They are read
    // here as for a start tag and dropped; EmitEndTagWithAttributes() then
    // ends the element and keeps the end tag's bytes as they were.
    end_tag_name_ = token_;
    token_.clear();
    end_tag_with_attributes_ = true;
    discard_until_start_state_for_error_recovery_ = true;
    state_ = TAG_ATTRIBUTE;
    EvalAttribute(c);
  } else if (IsHtmlSpace(c)) {
    if (token_.empty()) {  // e.g. "</ a>"
      // just ignore the whitespace.  Wait for
      // the tag-name to begin.
    } else {
      // "</a ".  Now we are in a state where we can only
      // accept more whitespace or a close.
      state_ = TAG_CLOSE_TERMINATE;
    }
  } else if (c == '>') {
    EmitTagClose(HtmlElement::EXPLICIT_CLOSE);
  } else {
    SyntaxError("Invalid tag syntax: expected `>' after `</%s' got `%c'",
                token_.c_str(), c);
    token_.clear();
    EvalStart(c);
  }
}

// Handle the case where "<!x" was recently parsed, where x
// is any illegal tag identifier.  We stay in this state until
// we see the ">", accumulating the directive in token_.
void HtmlLexer::EvalDirective(char c) {
  if (c == '>') {
    EmitDirective();
  } else {
    token_ += c;
  }
}

// HTML5 handles things like <?foo> and </?foo> as a special kind of messed up
// comments, terminated by >. We do likewise, but also pass the bytes along
// HTML5 state name: Bogus comment state
// After "<!", anything but "--", DOCTYPE or another directive (and "[CDATA["
// for a CDATA section) starts a bogus comment that ends at the first '>'
// (HTML Standard, "Markup declaration open state").  c is the character that
// did not match; it may be that '>'.
void HtmlLexer::StartBogusComment(char c) {
  state_ = BOGUS_COMMENT;
  EvalBogusComment(c);
}

void HtmlLexer::EvalBogusComment(char c) {
  if (c == '>') {
    // In XML, "<?" starts a processing instruction, which ends at "?>".
    const StringPiece text(literal_);
    if (content_type_.IsXmlLike() && text.starts_with("<?") &&
        !strings::EndsWith(text.substr(2), "?>")) {
      return;
    }
    EmitLiteral(false /* is_text */);
    state_ = START;
  }
}

// After a partial match of a multi-character lexical sequence, a mismatched
// character needs to temporarily removed from the retained literal_ before
// being emitted.  Then re-inserted for so that EvalStart can attempt to
// re-evaluate this character as potentialy starting a new lexical token.
void HtmlLexer::Restart(char c) {
  if (literal_.empty()) {
    SyntaxError("Restart called with empty literal for '%c'", c);
    literal_ += c;
    EvalStart(c);
    return;
  }
  // Parse() always appends c to literal_ before dispatching to Eval handlers,
  // so the last character must be c. DCHECK because this is a code invariant,
  // not an input-dependent condition.
  DCHECK_EQ(c, literal_[literal_.size() - 1]);
  literal_.resize(literal_.size() - 1);
  EmitLiteral();
  literal_ += c;
  EvalStart(c);
}

// Handle the case where "<!" was recently parsed.
void HtmlLexer::EvalCommentStart1(char c) {
  if (c == '-') {
    state_ = COMMENT_START2;
  } else if (c == '[') {
    state_ = CDATA_START1;
  } else if (IsLegalTagChar(c) && (c != '<')) {  // "<!DOCTYPE ... >"
    state_ = DIRECTIVE;
    EvalDirective(c);
  } else {
    SyntaxError("Invalid comment syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<!-" was recently parsed.
void HtmlLexer::EvalCommentStart2(char c) {
  if (c == '-') {
    state_ = COMMENT_BODY;
  } else {
    SyntaxError("Invalid comment syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<!--" was recently parsed.  We will stay in
// this state until we see "-".  And even after that we may go back to
// this state if the "-" is not followed by "->".
void HtmlLexer::EvalCommentBody(char c) {
  if (c == '-') {
    state_ = COMMENT_END1;
  } else if ((c == '>') && token_.empty() && !content_type_.IsXmlLike()) {
    // "<!-->" is a complete, empty comment to browsers in HTML. token_ is
    // empty only directly after "<!--": every way back into this state appends
    // to it.
    // HTML5 spec state name: Comment start state
    EmitComment();
    state_ = START;
  } else {
    token_ += c;
  }
}

// Handle the case where "-" has been parsed from a comment.  If we
// see another "-" then we go to CommentEnd2, otherwise we go back
// to the comment state.
void HtmlLexer::EvalCommentEnd1(char c) {
  if (c == '-') {
    state_ = COMMENT_END2;
  } else if ((c == '>') && token_.empty() && !content_type_.IsXmlLike()) {
    // "<!--->" is a complete, empty comment to browsers in HTML.
    // HTML5 spec state name: Comment start dash state
    EmitComment();
    state_ = START;
  } else {
    // thought we were ending a comment cause we saw '-', but
    // now we changed our minds.   No worries mate.  That
    // fake-out dash was just part of the comment.
    token_ += '-';
    token_ += c;
    state_ = COMMENT_BODY;
  }
}

// Handle the case where "--" has been parsed from a comment.
void HtmlLexer::EvalCommentEnd2(char c) {
  if (c == '>') {
    EmitComment();
    state_ = START;
  } else if (c == '-') {
    // There could be an arbitrarily long stream of dashes before
    // we see the >.  Keep looking.
    token_ += "-";
  } else if (c == '!' && !content_type_.IsXmlLike()) {
    state_ = COMMENT_END_BANG;
  } else {
    // thought we were ending a comment cause we saw '--', but
    // now we changed our minds.   No worries mate.  Those
    // fake-out dashes were just part of the comment.
    token_ += "--";
    token_ += c;
    state_ = COMMENT_BODY;
  }
}

// Handle the case where "--!" has been parsed from a comment. Browsers end
// the comment on "--!>" as they do on "-->".
// HTML5 spec state name: Comment end bang state
void HtmlLexer::EvalCommentEndBang(char c) {
  if (c == '>') {
    EmitComment();
    state_ = START;
  } else {
    // Not the end of the comment after all: "--!" was part of it.
    token_ += "--!";
    state_ = COMMENT_BODY;
    EvalCommentBody(c);
  }
}

// Handle the case where "<![" was recently parsed.
void HtmlLexer::EvalCdataStart1(char c) {
  // IE downlevel-revealed conditional comments, <![if foo]> and <![endif]>,
  // are bogus comments to browsers: they end at the first '>' and are emitted
  // verbatim, as text, and what follows them is markup.  Ideally we'd identify
  // them as HtmlIEDirectiveEvents.
  //   See http://msdn.microsoft.com/en-us/library/ms537512(VS.85).aspx
  if (c == 'C') {
    state_ = CDATA_START2;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![C" was recently parsed.
void HtmlLexer::EvalCdataStart2(char c) {
  if (c == 'D') {
    state_ = CDATA_START3;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![CD" was recently parsed.
void HtmlLexer::EvalCdataStart3(char c) {
  if (c == 'A') {
    state_ = CDATA_START4;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![CDA" was recently parsed.
void HtmlLexer::EvalCdataStart4(char c) {
  if (c == 'T') {
    state_ = CDATA_START5;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![CDAT" was recently parsed.
void HtmlLexer::EvalCdataStart5(char c) {
  if (c == 'A') {
    state_ = CDATA_START6;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![CDATA" was recently parsed.
void HtmlLexer::EvalCdataStart6(char c) {
  if (c == '[') {
    // Browsers honor a CDATA section only in SVG or MathML content (when the
    // current node is not an HTML element) and in XML documents. In HTML
    // content "<![CDATA[" starts a bogus comment that ends at the first '>'
    // (HTML Standard, "Markup declaration open state"); its bytes pass through
    // as text, so the output is unchanged.
    if (!InForeignContent() && !content_type_.IsXmlLike()) {
      StartBogusComment(c);
      return;
    }
    state_ = CDATA_BODY;
  } else {
    SyntaxError("Invalid CDATA syntax");
    StartBogusComment(c);
  }
}

// Handle the case where "<![CDATA[" was recently parsed.  We will stay in
// this state until we see "]".  And even after that we may go back to
// this state if the "]" is not followed by "]>".
void HtmlLexer::EvalCdataBody(char c) {
  if (c == ']') {
    state_ = CDATA_END1;
  } else {
    token_ += c;
  }
}

// Handle the case where "]" has been parsed from a cdata.  If we
// see another "]" then we go to CdataEnd2, otherwise we go back
// to the cdata state.
void HtmlLexer::EvalCdataEnd1(char c) {
  if (c == ']') {
    state_ = CDATA_END2;
  } else {
    // thought we were ending a cdata cause we saw ']', but
    // now we changed our minds.   No worries mate.  That
    // fake-out bracket was just part of the cdata.
    token_ += ']';
    token_ += c;
    state_ = CDATA_BODY;
  }
}

// Handle the case where "]]" has been parsed from a cdata.
void HtmlLexer::EvalCdataEnd2(char c) {
  if (c == '>') {
    EmitCdata();
    state_ = START;
  } else if (c == ']') {
    // "]]]>" ends the section too: the first ']' is part of it (HTML Standard,
    // "CDATA section end state"). There may be any number of them.
    token_ += ']';
  } else {
    // thought we were ending a cdata cause we saw ']]', but
    // now we changed our minds.   No worries mate.  Those
    // fake-out brackets were just part of the cdata.
    token_ += "]]";
    token_ += c;
    state_ = CDATA_BODY;
  }
}

// This returns true if 'c' following a </script, </style, etc. ends the tag
// name: for script it gets us out of either script parsing or an escaping
// level, for the other literal tags out of the literal.
static bool CanEndTag(char c) {
  return (c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == ' ' ||
          c == '/' || c == '>');
}

bool HtmlLexer::InLiteralSection(char c) {
  if (!content_type_.IsXmlLike()) {
    return false;
  }
  const StringPiece text(literal_);
  if (!literal_section_end_.empty()) {
    if (c == '>' && strings::EndsWith(text.substr(literal_section_body_),
                                      literal_section_end_)) {
      literal_section_end_ = StringPiece();
    }
    return true;
  }
  if (c == '-' && strings::EndsWith(text, "<!--")) {
    literal_section_end_ = "-->";
  } else if (c == '[' && strings::EndsWith(text, "<![CDATA[")) {
    literal_section_end_ = "]]>";
  } else if (c == '?' && strings::EndsWith(text, "<?")) {
    literal_section_end_ = "?>";
  } else {
    return false;
  }
  literal_section_body_ = text.size();
  return true;
}

// Handle the case where a literal tag (style, iframe) was started.
// This is of lexical significance because we ignore all the special
// characters until we see "</style" or "</iframe", or similar for
// other tags, followed by a character that ends the tag name.
void HtmlLexer::EvalLiteralTag(char c) {
  if (InLiteralSection(c)) {
    return;
  }
  // Look explicitly for </style, etc. in the literal buffer.  As in the HTML5
  // RAWTEXT and RCDATA end tag name states, white space or '/' after the name
  // ends the tag just like '>' does, so "</style >" and "</style/>" close the
  // element too.
  if (CanEndTag(c) && !literal_.empty()) {
    // expecting "</x" for tag x, followed by c.
    // Chromium source lacks CHECK_GT
    html_parse_->message_handler()->Check(
        literal_close_.size() > 3,
        "literal_close_.size() <= 3");  // NOLINT
    // 'c' stands in for the '>' of literal_close_, so match just the "</x".
    StringPiece prev_fragment(literal_);
    prev_fragment.remove_suffix(1);
    StringPiece close_tag_name(literal_close_);
    close_tag_name.remove_suffix(1);
    if (StringCaseEndsWith(prev_fragment, close_tag_name)) {
      const GoogleString end_tag_bytes =
          literal_.substr(prev_fragment.size() - close_tag_name.size());
      // The literal actually starts after the "<style>", and we will
      // also let it finish before, so chop it off.
      literal_.resize(prev_fragment.size() - close_tag_name.size());
      token_.clear();
      // Transform "</style>" into "style" to form close tag.
      token_.append(literal_close_.c_str() + 2, literal_close_.size() - 3);
      if (c == '>') {
        EmitLiteral();
        EmitTagClose(HtmlElement::EXPLICIT_CLOSE);
      } else {
        // As for </script, anything between the tag name and the '>' is
        // parsed like attributes and thrown away.  The element's text and
        // its close go out together at that '>' (see
        // EmitPendingLiteralClose()).
        pending_literal_text_.swap(literal_);
        literal_.clear();
        pending_literal_close_.swap(token_);
        pending_literal_close_bytes_ = end_tag_bytes;
        discard_until_start_state_for_error_recovery_ = true;
        state_ = (c == '/') ? TAG_BRIEF_CLOSE : TAG_ATTRIBUTE;
      }
    }
  }
}

bool HtmlLexer::IsScriptHtmlCommentClosing(char c) const {
  return c == '>' && strings::EndsWith(StringPiece(literal_), "-->");
}

void HtmlLexer::EvalScriptTag(char c) {
  if (InLiteralSection(c)) {
    return;
  }
  // We generally just buffer stuff into literal_ until we see </script ,
  // but there is a special case we need to worry about unlike for other
  // literal tags: a </script> wouldn't close us if we're both inside
  // what looks like an HTML comment and saw a <script opening before.
  // See http://wiki.whatwg.org/wiki/CDATA_Escapes and
  // http://lists.w3.org/Archives/Public/public-html/2009Aug/0452.html
  // for a bit of backstory.
  if (c == '-' && script_escape_state_ == HtmlCommentEscapeState::kNone) {
    if (strings::EndsWith(StringPiece(literal_), "<!--")) {
      script_escape_state_ = HtmlCommentEscapeState::kInComment;
    }
  }

  if (CanEndTag(c) && !literal_.empty()) {
    StringPiece prev_fragment(literal_);
    prev_fragment.remove_suffix(1);
    if (StringCaseEndsWith(prev_fragment, "</script")) {
      if (script_escape_state_ == HtmlCommentEscapeState::kDoubleEscaped) {
        // Just close one escaping level, not <script>.
        script_escape_state_ = HtmlCommentEscapeState::kInComment;
      } else {
        // Script actually closed, emit it.
        script_escape_state_ = HtmlCommentEscapeState::kNone;

        // Drop the '</script' + c from literal, and also save the form
        // of the '</script' for the close tag.
        token_ =
            literal_.substr(literal_.size() - STATIC_STRLEN("</script") + 1,
                            STATIC_STRLEN("script"));
        const GoogleString end_tag_bytes =
            literal_.substr(literal_.size() - STATIC_STRLEN("</script") - 1);
        literal_.resize(literal_.size() - STATIC_STRLEN("</script") - 1);

        // Now depending on the 'c' we may need to do some further
        // parsing to recover from errors.
        if (c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == ' ' ||
            c == '/') {
          // Weirdly, we're supposed to parse attributes here (on a closing
          // tag!) and just throw them away.  The script's text and its close
          // go out together at the '>' that ends them (see
          // EmitPendingLiteralClose()).
          pending_literal_text_.swap(literal_);
          literal_.clear();
          pending_literal_close_.swap(token_);
          token_.clear();
          pending_literal_close_bytes_ = end_tag_bytes;
          discard_until_start_state_for_error_recovery_ = true;
          state_ = (c == '/') ? TAG_BRIEF_CLOSE : TAG_ATTRIBUTE;
        } else {
          EmitLiteral();
          EmitTagClose(HtmlElement::EXPLICIT_CLOSE);
        }
      }
    } else if (script_escape_state_ != HtmlCommentEscapeState::kNone &&
               StringCaseEndsWith(prev_fragment, "<script")) {
      // Inside a comment, what looks like a 'terminated' <script>
      // gets us into another level of escaping.
      script_escape_state_ = HtmlCommentEscapeState::kDoubleEscaped;
    } else if (IsScriptHtmlCommentClosing(c)) {
      // --> exits both levels of escaping.
      script_escape_state_ = HtmlCommentEscapeState::kNone;
    }
  }
}

void HtmlLexer::EmitPendingLiteralClose() {
  if (pending_literal_close_.empty()) {
    return;
  }
  // literal_ holds nothing of the end tag (its attributes are dropped).  The
  // element's text and its close go out in the same flush window, which
  // HtmlParse needs for a literal element whose start it holds back.
  GoogleString rest;
  rest.swap(literal_);
  literal_.swap(pending_literal_text_);
  pending_literal_text_.clear();
  EmitLiteral();
  token_.swap(pending_literal_close_);
  pending_literal_close_.clear();
  pending_literal_close_bytes_.clear();
  EmitTagClose(HtmlElement::EXPLICIT_CLOSE);
  literal_.swap(rest);
}

void HtmlLexer::PassThrough(const char* text, int size) {
  literal_.append(text, size);
  EmitLiteral();
}

// Emits raw uninterpreted characters.
void HtmlLexer::EmitLiteral(bool is_text) {
  // Text other than whitespace fixes the document mode (as quirks, before a
  // doctype).  A leading byte order mark is not text, and neither is a bogus
  // comment ("<?xml ...?>", "<!x>", "</1>"), which browsers read as a
  // comment.
  if (is_text && !document_mode_known_) {
    StringPiece text(literal_);
    static const char kByteOrderMark[] = "\xEF\xBB\xBF";
    if (document_start_ && text.starts_with(kByteOrderMark)) {
      // Only at the very start of the input.
      text.remove_prefix(sizeof(kByteOrderMark) - 1);
    }
    for (char c : text) {
      if (!IsHtmlSpace(c)) {
        DecideDocumentMode();
        break;
      }
    }
  }
  if (!literal_.empty()) {
    document_start_ = false;
    html_parse_->AddEvent(new HtmlCharactersEvent(
        html_parse_->NewCharactersNode(Parent(), literal_), tag_start_line_));
    literal_.clear();
  }
  state_ = START;
}

void HtmlLexer::EmitComment() {
  literal_.clear();
  // The precise syntax of IE conditional comments (for example, exactly where
  // is whitespace tolerated?) doesn't seem to be specified anywhere, but my
  // brief experiments suggest that this heuristic is okay.  (mdsteele)
  // See http://en.wikipedia.org/wiki/Conditional_comment
  if ((token_.find("[if") != GoogleString::npos) ||
      (token_.find("[endif]") != GoogleString::npos)) {
    HtmlIEDirectiveNode* node =
        html_parse_->NewIEDirectiveNode(Parent(), token_);
    html_parse_->AddEvent(new HtmlIEDirectiveEvent(node, tag_start_line_));
  } else {
    HtmlCommentNode* node = html_parse_->NewCommentNode(Parent(), token_);
    html_parse_->AddEvent(new HtmlCommentEvent(node, tag_start_line_));
  }
  token_.clear();
  state_ = START;
}

void HtmlLexer::EmitCdata() {
  literal_.clear();
  html_parse_->AddEvent(new HtmlCdataEvent(
      html_parse_->NewCdataNode(Parent(), token_), tag_start_line_));
  token_.clear();
  state_ = START;
}

// If allow_implicit_close is true, and the element type is one which
// does not require an explicit termination in HTML, then we will
// automatically emit a matching 'element close' event.
void HtmlLexer::EmitTagOpen(bool allow_implicit_close) {
  DecideDocumentMode();
  if (discard_until_start_state_for_error_recovery_) {
    if (end_tag_with_attributes_) {
      EmitEndTagWithAttributes();
      return;
    }
    state_ = START;
    literal_.clear();
    EmitPendingLiteralClose();
    return;
  }

  DCHECK(element_ != nullptr);
  DCHECK(token_.empty());

  // Inside inline SVG or MathML, a start tag either creates another element
  // in the same namespace, or, for the tags listed in
  // kForeignBreakoutStartTags, ends the foreign content and is handled as
  // HTML.  Inside integration points HTML rules apply again.
  bool html_rules = StartTagUsesHtmlRules(*element_);
  if (!html_rules && IsForeignBreakoutStartTag(*element_)) {
    PopForeignElementsForBreakout();
    element_->set_parent(Parent());
    html_rules = true;
  }
  ElementNamespace ns = ElementNamespace::kHtml;
  if (!html_rules) {
    ns = CurrentInfo().ns;
  } else if (StringCaseEqual(element_->name_str(), "svg")) {
    ns = ElementNamespace::kSvg;
  } else if (StringCaseEqual(element_->name_str(), "math")) {
    ns = ElementNamespace::kMathMl;
  }
  if (ns != ElementNamespace::kHtml) {
    // An SVG or MathML element is never the HTML element of the same name:
    // its content is markup, it is not void, and filters must not handle it
    // as HTML.
    element_->set_name(html_parse_->MakeKeywordlessName(element_->name_str()));
  }

  // With SVG or MathML content open, an HTML start tag that browsers ignore,
  // convert or close other elements for (in ways this parser does not
  // follow) stops the parse after it, and so does an element whose content
  // browsers may read as text (noscript, noembed, noframes, plaintext) open
  // together with SVG or MathML content, in either order: what follows may
  // then be SVG or MathML in a browser and HTML here, or the reverse.
  if (!content_type_.IsXmlLike()) {
    if (ns == ElementNamespace::kHtml) {
      if (foreign_open_count_ > 0 &&
          (StartTagHandledOtherwiseInBrowsers(element_->name_str()) ||
           NAME_IS_ONE_OF(element_->name_str(), kTextInBrowsersElements))) {
        PassThroughAfterToken();
      }
    } else if (html_rules && TextInBrowsersOpen()) {
      PassThroughAfterToken();
    }
  }

  HtmlName next_tag = element_->name();

  // Look for elements that are implicitly closed by an open for this type.
  HtmlName::Keyword next_keyword = next_tag.keyword();

  // Continue popping off auto-close elements as needed to handle cases like
  // IClosedByOpenTr in html_parse_test.cc: "<tr><i>a<tr>b".  The first the <i>
  // needs to be auto-closed, then the <tr>.  Foreign content has no such
  // implied end tags.
  for (HtmlElement* open_element = html_rules ? Parent() : nullptr;
       open_element != nullptr;) {
    // TODO(jmarantz): this is a hack -- we should make a more elegant
    // structure of open/new tag combinations that we should auto-close.
    HtmlName::Keyword open_keyword = open_element->keyword();
    // In quirks mode, and when the mode is not known, a <table> does not
    // close the paragraph; CloseParagraphForStartTag() handles it.
    bool table_in_paragraph = open_keyword == HtmlName::kP &&
                              next_keyword == HtmlName::kTable &&
                              document_mode_ != DocumentMode::kNoQuirks;
    // Nor does a nested <form> start tag that browsers ignore.
    bool ignored_form_in_paragraph = open_keyword == HtmlName::kP &&
                                     next_keyword == HtmlName::kForm &&
                                     FormStartTagIgnored();
    // Nor does any start tag close a paragraph that browsers have closed
    // (closed_in_browsers; see CloseParagraphForStartTag()).  A paragraph
    // that browsers only may have closed (possibly_closed_in_browsers) is
    // still closed here when it is the direct parent, as before: for a page
    // in quirks mode that is what browsers do, and otherwise this closes
    // only the paragraph itself, never an element above it.
    bool marked_paragraph =
        open_keyword == HtmlName::kP && CurrentInfo().closed_in_browsers;
    if (!table_in_paragraph && !ignored_form_in_paragraph &&
        !marked_paragraph &&
        HtmlKeywords::IsAutoClose(open_keyword, next_keyword)) {
      // Inside SVG or MathML content, an element closed here that browsers
      // keep open, or close in a different way, stops the parse after this
      // start tag (see AutoCloseIsBrowserStep()).
      if (foreign_open_count_ > 0 &&
          !AutoCloseIsBrowserStep(open_element->name_str(),
                                  element_->name_str()) &&
          ForeignElementBelow(element_stack_.size() - 1,
                              /*stop_at_template=*/false)) {
        PassThroughAfterToken();
      }
      NoteClosedWithoutEndTag(element_stack_.size() - 1);
      TruncateStack(element_stack_.size() - 1);
      CloseElement(open_element, HtmlElement::AUTO_CLOSE);

      // Having automatically closed the element that was open on the stack,
      // we must recompute the open element from whatever is now on top of
      // the stack.  We must also correct the current element's parent to
      // maintain DOM consistency with the event stream.
      DCHECK_EQ(element_->parent(), open_element);
      open_element = Parent();
      element_->set_parent(open_element);
    } else {
      break;
    }
  }
  if (ns == ElementNamespace::kHtml && !content_type_.IsXmlLike()) {
    CloseParagraphForStartTag();
  }
  // Browsers close an open <a> at an <a> start tag, and an open <nobr> at a
  // <nobr> one, and may reopen elements that were inside it later on; this
  // parser nests the new element instead.  Inside SVG or MathML content,
  // where an end tag browsers then ignore can decide whether what follows
  // is SVG or HTML, the parse stops after this start tag.
  StringPiece next_name = element_->name_str();
  if (ns == ElementNamespace::kHtml && foreign_open_count_ > 0 &&
      (StringCaseEqual(next_name, "a") || StringCaseEqual(next_name, "nobr"))) {
    for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
      if (open_element_info_[i].ns == ElementNamespace::kHtml &&
          StringCaseEqual(element_stack_[i]->name_str(), next_name)) {
        PassThroughAfterToken();
        break;
      }
    }
  }

  // Guard against pathologically deep nesting (e.g. <div> x 50,000), which
  // would otherwise grow element_stack_ without bound.  The element that
  // would go past the cap is not created: its start tag, still in literal_,
  // and the rest of the document are passed through as text (see Parse()),
  // so the page is served whole.  The elements still open stay open, and are
  // closed at the end without writing anything.
  if (static_cast<int>(element_stack_.size()) - kStartStack >=
      kMaxNestingDepth) {
    passing_through_ = true;
    html_parse_->Warning(id_.c_str(), line_,
                         "HTML nested deeper than %d elements is served "
                         "unoptimized from here",
                         kMaxNestingDepth);
    element_ = nullptr;  // Never added to the event stream.
    state_ = START;
    return;
  }

  if (IsLiteralTag(element_->keyword())) {
    literal_start_tag_.swap(literal_);
  }
  literal_.clear();
  html_parse_->AddElement(element_, tag_start_line_);
  if (size_limit_exceeded_) {
    skip_parsing_ = true;
  }

  if (ns == ElementNamespace::kHtml) {
    MarkTableElementsClosedByStartTag(element_->name_str());
  }
  // Checked before the push: the new element may itself be a template.  A
  // <form> that the nesting cap refused above never gets here, so it does
  // not set the pointer: the input from there on passes through as text.
  bool form_outside_template = ns == ElementNamespace::kHtml &&
                               element_->keyword() == HtmlName::kForm &&
                               !TemplateOpen();
  PushElement(element_, MakeOpenElementInfo(*element_, ns));
  if (ns == ElementNamespace::kHtml) {
    StartEndTagWatch(*element_);
  }
  if (form_outside_template) {
    // Inside a noscript, noembed, noframes or plaintext element, browsers
    // that read the content as text do not see the <form>, and others (a
    // noscript with scripting off) do: the pointer is then not known.
    form_element_pointer_ =
        TextInBrowsersOpen() ? FormPointer::kUnknown : FormPointer::kSet;
  }
  if (IsLiteralTag(element_->keyword())) {
    state_ =
        (element_->keyword() == HtmlName::kScript) ? SCRIPT_TAG : LITERAL_TAG;
    script_escape_state_ = HtmlCommentEscapeState::kNone;
    literal_section_end_ = StringPiece();
    literal_close_ = StrCat("</", element_->name_str(), ">");
  } else {
    state_ = START;
  }

  if (allow_implicit_close &&
      (IsImplicitlyClosedTag(element_->keyword()) ||
       (ns == ElementNamespace::kHtml &&
        NAME_IS_ONE_OF(element_->name_str(), kKeywordlessVoidHtmlTags)))) {
    token_.assign(element_->name_str().data(), element_->name_str().size());
    EmitTagClose(HtmlElement::IMPLICIT_CLOSE);
  }

  element_ = nullptr;
}

// Ends the element an end tag with attributes ("</p class=x>") names, as
// browsers do, and writes the end tag as it was in the input: the element is
// closed without an end tag of its own, and the end tag's bytes follow it as
// text, so the output bytes match the input.
void HtmlLexer::EmitEndTagWithAttributes() {
  end_tag_with_attributes_ = false;
  GoogleString end_tag;
  end_tag.swap(literal_);
  NoteEndTag(end_tag_name_);
  NoteTextElementsBeforeEndTag();
  HtmlElement* element = PopElementMatchingTag(end_tag_name_);
  NoteTextElementsAfterEndTag(end_tag_name_);
  if (element != nullptr) {
    element->set_end_line_number(line_);
    CloseElement(element, HtmlElement::UNCLOSED);
  }
  end_tag_name_.clear();
  literal_.swap(end_tag);
  EmitLiteral();
  token_.clear();
  state_ = START;
}

void HtmlLexer::EmitTagBriefClose() {
  if (!discard_until_start_state_for_error_recovery_) {
    // An XML parser honors the slash.
    int top = static_cast<int>(element_stack_.size()) - 1;
    if (top >= kStartStack && !content_type_.IsXmlLike()) {
      NoteClosedWithoutEndTag(top);
    }
    HtmlElement* element = PopElement();
    // PopElement() returns nullptr when only the sentinel remains on the
    // stack; HtmlParse::CloseElement would dereference it.
    if (element != nullptr) {
      CloseElement(element, HtmlElement::BRIEF_CLOSE);
    }
  }
  state_ = START;
}

HtmlElement* HtmlLexer::Parent() const {
  if (element_stack_.empty()) {
    return nullptr;
  }
  return element_stack_.back();
}

void HtmlLexer::MakeElement() {
  DCHECK(!discard_until_start_state_for_error_recovery_);
  if (element_ == nullptr) {
    if (token_.empty()) {
      SyntaxError("Making element with empty tag name");
    }
    element_ = html_parse_->NewElement(Parent(), token_);
    element_->set_begin_line_number(tag_start_line_);
    element_->set_begins_in_first_1024_bytes(tag_start_byte_offset_ >= 0 &&
                                             tag_start_byte_offset_ < 1024);
    token_.clear();
  }
}

void HtmlLexer::StartParse(const StringPiece& id,
                           const ContentType& content_type) {
  line_ = 1;
  tag_start_line_ = -1;
  id_.assign(id.data(), id.size());
  content_type_ = content_type;
  has_attr_value_ = false;
  attr_quote_ = HtmlElement::NO_QUOTE;
  state_ = START;
  element_stack_.clear();
  open_element_info_.clear();
  foreign_open_count_ = 0;
  PushElement(nullptr, OpenElementInfo());
  element_ = nullptr;
  token_.clear();
  attr_name_.clear();
  attr_value_.clear();
  literal_.clear();
  literal_start_tag_.clear();
  size_limit_exceeded_ = false;
  skip_parsing_ = false;
  num_bytes_parsed_ = 0;
  current_byte_offset_ = -1;
  tag_start_byte_offset_ = -1;
  passing_through_ = false;
  pass_through_after_token_ = false;
  script_escape_state_ = HtmlCommentEscapeState::kNone;
  literal_section_end_ = StringPiece();
  discard_until_start_state_for_error_recovery_ = false;
  end_tag_with_attributes_ = false;
  end_tag_name_.clear();
  document_mode_known_ = false;
  document_mode_ = DocumentMode::kQuirks;
  form_element_pointer_ = FormPointer::kUnset;
  document_start_ = true;
  watched_index_ = -1;
  end_tag_matched_[0] = end_tag_matched_[1] = end_tag_matched_[2] = 0;
  text_elements_before_end_tag_.clear();
  hidden_end_tag_seen_ = false;
  token_limit_reached_ = false;
  ended_inside_markup_ = false;
  pending_literal_text_.clear();
  pending_literal_close_.clear();
  pending_literal_close_bytes_.clear();
  // clear buffers
}

void HtmlLexer::FinishParse() {
  // Text, and the text of a script, style or other literal element (which is
  // given an end tag when something is written after it), are not markup.
  ended_inside_markup_ =
      state_ != START && state_ != LITERAL_TAG && state_ != SCRIPT_TAG;
  if (!token_.empty()) {
    SyntaxError("End-of-file in mid-token: %s", token_.c_str());
    token_.clear();
  }
  if (!attr_name_.empty()) {
    SyntaxError("End-of-file in mid-attribute-name: %s", attr_name_.c_str());
    attr_name_.clear();
  }
  if (!attr_value_.empty()) {
    SyntaxError("End-of-file in mid-attribute-value: %s", attr_value_.c_str());
    attr_value_.clear();
  }

  // A literal element's end tag cut off in its attributes closes it.
  EmitPendingLiteralClose();
  if (!literal_.empty()) {
    EmitLiteral();
  }

  // Any unclosed tags?  These should be noted.
  html_parse_->message_handler()->Check(!element_stack_.empty(),
                                        "element_stack_.empty()");
  html_parse_->message_handler()->Check(element_stack_[0] == nullptr,
                                        "element_stack_[0] != NULL");

  // No end tag in the source.  The writer adds one only if a filter puts
  // content after the element.  Each element is closed in turn from the top
  // of the stack, not through end tag matching, which can close more than
  // one element at a time.
  //
  // When the rest of the document was passed through as text, these elements
  // were open where that text began, not at the end of the input: their end
  // tags, if any, are in that text, and what is open at its end is not known.
  // They close with UNCLOSED, so no end tag is written for them, whatever a
  // filter adds after the text. That holds when the size limit was exceeded
  // too: closing the element that the passed-through text began in set
  // skip_parsing_, but the text still holds the rest of the input. A switch
  // that was only asked for (pass_through_after_token_) when the size limit
  // stopped the parse passed nothing through: the rest of the input was
  // dropped, as on any size-limit stop, so the elements get end tags.
  while (static_cast<int>(element_stack_.size()) > kStartStack) {
    // Chosen for each element: once the size limit is exceeded,
    // CloseElement() sets skip_parsing_, and the elements after that close
    // with EXPLICIT_CLOSE.
    HtmlElement::Style style = HtmlElement::UNCLOSED_AT_EOF;
    if (passing_through_ || (!skip_parsing_ && pass_through_after_token_)) {
      style = HtmlElement::UNCLOSED;
    } else if (skip_parsing_) {
      style = HtmlElement::EXPLICIT_CLOSE;
    }
    HtmlElement* element = PopElement();
    element->set_end_line_number(line_);
    CloseElement(element, style);
    if (!HtmlKeywords::IsOptionallyClosedTag(element->keyword())) {
      html_parse_->Info(id_.c_str(), element->begin_line_number(),
                        "End-of-file with open tag: %s",
                        CEscape(element->name_str()).c_str());
    }
  }
  DCHECK_EQ(1U, element_stack_.size());
  DCHECK_EQ(static_cast<HtmlElement*>(nullptr), element_stack_[0]);
  token_.clear();
  literal_.clear();
  state_ = START;
  element_ = nullptr;
}

void HtmlLexer::MakeAttribute(bool has_value) {
  if (!discard_until_start_state_for_error_recovery_) {
    html_parse_->message_handler()->Check(element_ != nullptr,
                                          "element_ == NULL");
  }
  HtmlName name = html_parse_->MakeName(attr_name_);
  attr_name_.clear();
  html_parse_->message_handler()->Check(has_value == has_attr_value_,
                                        "has_value != has_attr_value_");
  // Build the value piece explicitly so it is never constructed from a
  // possibly-null const char*: for valueless (boolean) attributes we need
  // data() == nullptr to distinguish <tag attr> from <tag attr=> (see
  // HtmlElement::Attribute::CopyValue), and constructing a StringPiece
  // from a null const char* is undefined behavior when StringPiece is
  // backed by std::string_view.  A default-constructed StringPiece is
  // (nullptr, 0) under both StringPiece dialects.
  StringPiece value;
  if (has_value) {
    value = StringPiece(attr_value_.data(), attr_value_.size());
    has_attr_value_ = false;
  } else {
    html_parse_->message_handler()->Check(attr_value_.empty(),
                                          "!attr_value_.empty()");
  }

  if (!discard_until_start_state_for_error_recovery_) {
    element_->AddEscapedAttribute(name, value, attr_quote_);
  }
  attr_value_.clear();
  attr_quote_ = HtmlElement::NO_QUOTE;
  state_ = TAG_ATTRIBUTE;
}

// HTML5 spec state name: before attribute name state
void HtmlLexer::EvalAttribute(char c) {
  if (!discard_until_start_state_for_error_recovery_) {
    MakeElement();
  }
  attr_name_.clear();
  attr_value_.clear();
  if (c == '>') {
    EmitTagOpen(true);
  } else if (c == '/') {
    state_ = TAG_BRIEF_CLOSE;
  } else if (IsLegalAttrNameChar(c)) {
    attr_name_ += c;
    state_ = TAG_ATTR_NAME;
  } else if (!IsHtmlSpace(c)) {
    SyntaxError("Unexpected char `%c' in attribute list", c);
    // Per HTML5, we still switch to the attribute name state here,
    // even for weird things like ", =, etc.
    attr_name_ += c;
    state_ = TAG_ATTR_NAME;
  }
}

// Shared logic for EvalAttrName and EvalAttrNameSpace: handles '=', space,
// '>', and '/' which behave identically in both states. Returns true if the
// character was consumed.
bool HtmlLexer::HandleAttributeEnd(char c) {
  if (c == '=') {
    state_ = TAG_ATTR_EQ;
    has_attr_value_ = true;
  } else if (IsHtmlSpace(c)) {
    state_ = TAG_ATTR_NAME_SPACE;
  } else if (c == '>') {
    MakeAttribute(false);
    EmitTagOpen(true);
  } else if (c == '/') {
    state_ = TAG_BRIEF_CLOSE;
  } else {
    return false;
  }
  return true;
}

// "<x y".
// HTML5 spec state name: Attribute name
void HtmlLexer::EvalAttrName(char c) {
  if (!HandleAttributeEnd(c)) {
    // This includes both legal characters, and anything else, even stuff
    // like <, etc.
    attr_name_ += c;
  }
}

// "<x y ".
// HTML5 spec state name: After attribute name
void HtmlLexer::EvalAttrNameSpace(char c) {
  if (!HandleAttributeEnd(c)) {
    // "<x y z".  Now that we see the 'z', we need
    // to finish 'y' as an attribute, then queue up
    // 'z' (c) as the start of a new attribute.
    MakeAttribute(false);
    state_ = TAG_ATTR_NAME;
    attr_name_ += c;
  }
}

void HtmlLexer::FinishAttribute(char c, bool has_value, bool brief_close) {
  if (IsHtmlSpace(c)) {
    MakeAttribute(has_value);
    state_ = TAG_ATTRIBUTE;
  } else if (c == '>') {
    if (!attr_name_.empty()) {
      MakeAttribute(has_value);
    }
    HtmlElement* element =
        discard_until_start_state_for_error_recovery_ ? nullptr : element_;
    EmitTagOpen(!brief_close);
    // When the nesting cap refused the element there is nothing to close.
    if (brief_close && !passing_through_) {
      if (element != nullptr && StartTagSlashIsIgnored(*element)) {
        // The element stays open, as in a browser; the writer writes the
        // slash back so the output matches the input.
        element->set_start_tag_has_ignored_slash(true);
      } else {
        if (element != nullptr && element == Parent()) {
          MarkParagraphForBriefScopeBoundary();
        }
        EmitTagBriefClose();
      }
    }

    has_attr_value_ = false;
  } else {
    // We are only supposed to be involved on space and >
    LOG(DFATAL) << "FinishAttribute called with a weird c:" << c;
  }
}

// HTML5 state name: before attribute value
void HtmlLexer::EvalAttrEq(char c) {
  if (c == '"') {
    attr_quote_ = HtmlElement::DOUBLE_QUOTE;
    state_ = TAG_ATTR_VALDQ;
  } else if (c == '\'') {
    attr_quote_ = HtmlElement::SINGLE_QUOTE;
    state_ = TAG_ATTR_VALSQ;
  } else if (IsHtmlSpace(c)) {
    // ignore -- spaces are allowed between "=" and the value
  } else if (c == '>') {
    FinishAttribute(c, true, false);
  } else {
    state_ = TAG_ATTR_VAL;
    attr_quote_ = HtmlElement::NO_QUOTE;
    EvalAttrVal(c);
  }
}

// HTML5 state name: Attribute value (unquoted) state
void HtmlLexer::EvalAttrVal(char c) {
  if (IsHtmlSpace(c) || (c == '>')) {
    FinishAttribute(c, true, false);
  } else {
    attr_value_ += c;
  }
}

// HTML5 state name: Attribute value (double-quoted) state
void HtmlLexer::EvalAttrValDq(char c) {
  if (c == '"') {
    MakeAttribute(true);
  } else {
    attr_value_ += c;
  }
}

// HTML5 state name: Attribute value (single-quoted) state
void HtmlLexer::EvalAttrValSq(char c) {
  if (c == '\'') {
    MakeAttribute(true);
  } else {
    attr_value_ += c;
  }
}

void HtmlLexer::NoteEndTag(StringPiece name) {
  DecideDocumentMode();
  // HTML Standard, "in body": </form> outside template contents clears the
  // form element pointer, whether or not it closes anything.  Inside an
  // element whose content browsers may parse as text, the pointer is then
  // not known.
  if (StringCaseEqual(name, "form") && !TemplateOpen()) {
    form_element_pointer_ =
        TextInBrowsersOpen() ? FormPointer::kUnknown : FormPointer::kUnset;
  }
}

void HtmlLexer::EmitTagClose(HtmlElement::Style style) {
  NoteEndTag(token_);
  NoteTextElementsBeforeEndTag();
  HtmlElement* element = PopElementMatchingTag(token_);
  NoteTextElementsAfterEndTag(token_);
  if (element != nullptr) {
    DCHECK(StringCaseEqual(token_, element->name_str()));
    element->set_end_line_number(line_);
    CloseElement(element, style);
  } else {
    SyntaxError("Unexpected close-tag `%s', no tags are open", token_.c_str());

    // Structurally the close-tag we just parsed is not open.  This
    // might happen because the HTML structure constraint forced this
    // tag to be closed already, but now we finally see a literal
    // close.  Note that the earlier close will be structural in the
    // API, but invisible because it will be an AUTO_CLOSE.  Now that
    // we see the *real* close, we don't want to eat it because we
    // want to be byte-accurate to the input.  So we emit the "</tag>"
    // as a Characters literal.
    EmitLiteral();
  }

  literal_.clear();
  token_.clear();
  state_ = START;
}

void HtmlLexer::EmitDirective() {
  literal_.clear();
  html_parse_->AddEvent(new HtmlDirectiveEvent(
      html_parse_->NewDirectiveNode(Parent(), token_), line_));
  // Update the doctype; note that if this is not a doctype directive, Parse()
  // will return false and not alter doctype_.  Browsers take the document
  // mode only from a doctype that comes before any element or text; without
  // one the page is in quirks mode.  Each doctype that DocType recognizes
  // (HTML5, and HTML 4.01 and XHTML 1.x with a system identifier) puts the
  // page in no-quirks or limited-quirks mode, where a <table> closes a
  // paragraph.  For another doctype the mode is not worked out here.
  if (doctype_.Parse(token_, content_type_) && !document_mode_known_) {
    document_mode_ =
        (doctype_ == DocType::kUnknown || DoctypeMayForceQuirks(token_))
            ? DocumentMode::kUnknown
            : DocumentMode::kNoQuirks;
    DecideDocumentMode();
  }
  token_.clear();
  state_ = START;
}

void HtmlLexer::Parse(const char* text, int size) {
  if (passing_through_) {
    if (size > 0) {
      PassThrough(text, size);
    }
    return;
  }
  const int64 parsed_before = num_bytes_parsed_;
  num_bytes_parsed_ += size;
  if (size_limit_ > 0 && num_bytes_parsed_ > size_limit_) {
    size_limit_exceeded_ = true;
  }

  for (int i = 0; i < size; ++i) {
    if (skip_parsing_) {
      // Return without doing anything if skip_parsing_ is true.
      return;
    }

    // Past pass_through_after_ the rest of the document is not parsed. It
    // switches over between tokens, outside any literal element, where all
    // that is pending is text, so every byte from here on is written exactly
    // as it came in. The elements still open stay open, and are closed at the
    // end without writing anything.
    if (pass_through_after_ >= 0 && parsed_before + i >= pass_through_after_ &&
        state_ == START) {
      passing_through_ = true;
      html_parse_->Warning(id_.c_str(), line_,
                           "HTML past %lld bytes is served unoptimized",
                           static_cast<long long>(pass_through_after_));
      PassThrough(text + i, size - i);
      return;
    }
    char c = text[i];
    current_byte_offset_ = parsed_before + i;
    if (c == '\n') {
      ++line_;
    }

    // Guard against unbounded token/attribute accumulation within a
    // single element (e.g. unclosed comment, mega-attribute, giant
    // tag name, multi-GB <textarea>).  This ceiling is unconditional --
    // it applies even when no size_limit_ is configured.  10MB is
    // generous; legitimate HTML tokens are rarely larger than a few KB.
    // Past it, the token read so far and the rest of the document are
    // passed through as text, so the page is served whole, unoptimized
    // from that token on.
    if (token_.size() > kMaxTokenSize || attr_value_.size() > kMaxTokenSize ||
        literal_.size() > kMaxTokenSize || attr_name_.size() > kMaxTokenSize) {
      html_parse_->Warning(id_.c_str(), line_,
                           "HTML from a token over %zu bytes is served "
                           "unoptimized",
                           kMaxTokenSize);
      token_limit_reached_ = true;
      PassThroughFromMidToken(/*literal_element_as_text=*/true);
      PassThrough(text + i, size - i);
      return;
    }

    // By default we keep track of every byte as it comes in.
    // If we can't accurately parse it, we transmit it as
    // raw characters to be re-serialized without interpretation,
    // and good luck to the browser.  When we do successfully
    // parse something, we remove it from the literal.
    literal_ += c;
    WatchForHiddenEndTag(c);
    if (hidden_end_tag_seen_) {
      // Browsers have ended a noscript, noembed or noframes element at an
      // end tag that this parser reads as something else, so what follows is
      // not parsed as they parse it.  It goes out as it came, c included.
      PassThroughFromHiddenEndTag();
      PassThrough(text + i + 1, size - i - 1);
      return;
    }

    switch (state_) {
      case START:
        EvalStart(c);
        break;
      case TAG:
        EvalTag(c);
        break;
      case TAG_OPEN:
        EvalTagOpen(c);
        break;
      case TAG_CLOSE_NO_NAME:
        EvalTagCloseNoName(c);
        break;
      case TAG_CLOSE:  // NOLINT(bugprone-branch-clone)
        EvalTagClose(c);
        break;
      case TAG_CLOSE_TERMINATE:
        EvalTagClose(c);
        break;
      case TAG_BRIEF_CLOSE:
        EvalTagBriefClose(c);
        break;
      case COMMENT_START1:
        EvalCommentStart1(c);
        break;
      case COMMENT_START2:
        EvalCommentStart2(c);
        break;
      case COMMENT_BODY:
        EvalCommentBody(c);
        break;
      case COMMENT_END1:
        EvalCommentEnd1(c);
        break;
      case COMMENT_END2:
        EvalCommentEnd2(c);
        break;
      case COMMENT_END_BANG:
        EvalCommentEndBang(c);
        break;
      case CDATA_START1:
        EvalCdataStart1(c);
        break;
      case CDATA_START2:
        EvalCdataStart2(c);
        break;
      case CDATA_START3:
        EvalCdataStart3(c);
        break;
      case CDATA_START4:
        EvalCdataStart4(c);
        break;
      case CDATA_START5:
        EvalCdataStart5(c);
        break;
      case CDATA_START6:
        EvalCdataStart6(c);
        break;
      case CDATA_BODY:
        EvalCdataBody(c);
        break;
      case CDATA_END1:
        EvalCdataEnd1(c);
        break;
      case CDATA_END2:
        EvalCdataEnd2(c);
        break;
      case TAG_ATTRIBUTE:
        EvalAttribute(c);
        break;
      case TAG_ATTR_NAME:
        EvalAttrName(c);
        break;
      case TAG_ATTR_NAME_SPACE:
        EvalAttrNameSpace(c);
        break;
      case TAG_ATTR_EQ:
        EvalAttrEq(c);
        break;
      case TAG_ATTR_VAL:
        EvalAttrVal(c);
        break;
      case TAG_ATTR_VALDQ:
        EvalAttrValDq(c);
        break;
      case TAG_ATTR_VALSQ:
        EvalAttrValSq(c);
        break;
      case LITERAL_TAG:
        EvalLiteralTag(c);
        break;
      case SCRIPT_TAG:
        EvalScriptTag(c);
        break;
      case DIRECTIVE:
        EvalDirective(c);
        break;
      case BOGUS_COMMENT:
        EvalBogusComment(c);
        break;
    }
    if (pass_through_after_token_ && state_ == START) {
      // See PassThroughAfterToken(): the token that asked for it is done, and
      // literal_ holds nothing of it.
      pass_through_after_token_ = false;
      passing_through_ = true;
    }
    if (passing_through_) {
      // The nesting cap refused an element (see EmitTagOpen()): its start tag
      // is still in literal_, and goes out as text with everything after it.
      // When only PassThroughAfterToken() asked for it, the token is done,
      // and so is an end tag that left browsers' text element where this
      // parser does not (NoteTextElementsAfterEndTag()),
      // and literal_ is empty.
      PassThrough(text + i + 1, size - i - 1);
      return;
    }
  }
}

// The HTML-input sloppiness in these three methods is applied independent
// of whether we think the document is XHTML, either via doctype or
// mime-type.  The internet is full of lies.  See Issue 252:
//   http://github.com/apache/incubator-pagespeed-mod/issues/252

// An HTML parser ignores the "/" of "/>" on a start tag unless the element is
// void or foreign (SVG, MathML). For most elements the lexer still closes the
// element at once, as it always has; for these, closing it would put what
// follows outside an element that a browser keeps open: the content of a
// <template> is not part of the page, and the text after <title/>, <script/>,
// <style/>, <textarea/>, <xmp/> or <iframe/> is that element's text, as is the
// content of <noscript/> (when scripts run), <noembed/> and <noframes/>, and
// everything after <plaintext/>. Inside SVG or MathML content (in an
// integration point such as foreignObject), every non-void HTML element stays
// open: there an end tag that matches it, or that browsers ignore because it
// is open, decides whether what follows is SVG or HTML. An XML parser (an
// XHTML document served as XML) does honor the slash. EmitTagOpen() has
// already given a foreign element a keywordless name, so only HTML elements
// match here. The element is the current node.
bool HtmlLexer::StartTagSlashIsIgnored(const HtmlElement& element) const {
  if (content_type_.IsXmlLike()) {
    return false;
  }
  switch (element.keyword()) {
    case HtmlName::kIframe:
    case HtmlName::kNoembed:
    case HtmlName::kNoframes:
    case HtmlName::kNoscript:
    case HtmlName::kPlaintext:
    case HtmlName::kScript:
    case HtmlName::kStyle:
    case HtmlName::kTemplate:
    case HtmlName::kTextarea:
    case HtmlName::kTitle:
    case HtmlName::kXmp:
      return true;
    default:
      break;
  }
  int top = static_cast<int>(element_stack_.size()) - 1;
  return top >= kStartStack && element_stack_[top] == &element &&
         open_element_info_[top].ns == ElementNamespace::kHtml &&
         !IsImplicitlyClosedTag(element.keyword()) &&
         !NAME_IS_ONE_OF(element.name_str(), kKeywordlessVoidHtmlTags) &&
         ForeignElementBelow(top, /*stop_at_template=*/true);
}

bool HtmlLexer::IsImplicitlyClosedTag(HtmlName::Keyword keyword) const {
  return IS_IN_SET(kImplicitlyClosedHtmlTags, keyword);
}

bool HtmlLexer::IsLiteralTag(HtmlName::Keyword keyword) {
  return IS_IN_SET(kLiteralTags, keyword);
}

bool HtmlLexer::IsSometimesLiteralTag(HtmlName::Keyword keyword) {
  return IS_IN_SET(kSometimesLiteralTags, keyword);
}

bool HtmlLexer::TagAllowsBriefTermination(HtmlName::Keyword keyword) const {
  return (!IS_IN_SET(kNonBriefTerminatedTags, keyword) &&
          !IsImplicitlyClosedTag(keyword));
}

bool HtmlLexer::IsOptionallyClosedTag(HtmlName::Keyword keyword) const {
  return HtmlKeywords::IsOptionallyClosedTag(keyword);
}

void HtmlLexer::DebugPrintStack() {
  for (size_t i = kStartStack; i < element_stack_.size(); ++i) {
    puts(element_stack_[i]->ToString().c_str());
  }
  fflush(stdout);
}

HtmlElement* HtmlLexer::PopElement() {
  HtmlElement* element = nullptr;
  if (!element_stack_.empty()) {
    element = element_stack_.back();
    TruncateStack(element_stack_.size() - 1);
  }
  return element;
}

void HtmlLexer::CloseElement(HtmlElement* element, HtmlElement::Style style) {
  html_parse_->CloseElement(element, style, line_);
  if (size_limit_exceeded_) {
    skip_parsing_ = true;
  }
}

void HtmlLexer::PushElement(HtmlElement* element, const OpenElementInfo& info) {
  element_stack_.push_back(element);
  open_element_info_.push_back(info);
  if (info.ns != ElementNamespace::kHtml) {
    ++foreign_open_count_;
  }
}

void HtmlLexer::TruncateStack(size_t size) {
  if (watched_index_ >= static_cast<int>(size)) {
    watched_index_ = -1;  // No text element is open now.
  }
  DCHECK_EQ(element_stack_.size(), open_element_info_.size());
  for (size_t i = size; i < open_element_info_.size(); ++i) {
    if (open_element_info_[i].ns != ElementNamespace::kHtml) {
      --foreign_open_count_;
    }
  }
  element_stack_.resize(size);
  open_element_info_.resize(size);
}

const HtmlLexer::OpenElementInfo& HtmlLexer::CurrentInfo() const {
  DCHECK_EQ(element_stack_.size(), open_element_info_.size());
  static const OpenElementInfo kHtmlInfo;
  return open_element_info_.empty() ? kHtmlInfo : open_element_info_.back();
}

bool HtmlLexer::InForeignContent() const {
  return CurrentInfo().ns != ElementNamespace::kHtml;
}

// HTML Standard section 13.2.6, the tree construction dispatcher, for a
// start tag.
bool HtmlLexer::StartTagUsesHtmlRules(const HtmlElement& element) const {
  const OpenElementInfo& current = CurrentInfo();
  if (current.ns == ElementNamespace::kHtml || current.html_integration_point) {
    return true;
  }
  StringPiece name = element.name_str();
  if (current.mathml_text_integration_point &&
      !NAME_IS_ONE_OF(name, kMathMlTextIntegrationPointExceptions)) {
    return true;
  }
  // <svg> directly inside a MathML annotation-xml element.
  return current.annotation_xml && StringCaseEqual(name, "svg");
}

void HtmlLexer::PopForeignElementsForBreakout() {
  while (static_cast<int>(element_stack_.size()) > kStartStack) {
    const OpenElementInfo& current = CurrentInfo();
    if (current.ns == ElementNamespace::kHtml ||
        current.html_integration_point ||
        current.mathml_text_integration_point) {
      break;
    }
    HtmlElement* element = element_stack_.back();
    TruncateStack(element_stack_.size() - 1);
    // There is no end tag in the source, so none is written out.
    CloseElement(element, HtmlElement::UNCLOSED);
  }
}

HtmlLexer::OpenElementInfo HtmlLexer::MakeOpenElementInfo(
    const HtmlElement& element, ElementNamespace ns) {
  OpenElementInfo info;
  info.ns = ns;
  StringPiece name = element.name_str();
  if (ns == ElementNamespace::kSvg) {
    info.html_integration_point =
        NAME_IS_ONE_OF(name, kSvgHtmlIntegrationPoints);
    info.special = info.html_integration_point;
  } else if (ns == ElementNamespace::kMathMl) {
    info.mathml_text_integration_point =
        NAME_IS_ONE_OF(name, kMathMlTextIntegrationPoints);
    info.annotation_xml = StringCaseEqual(name, "annotation-xml");
    if (info.annotation_xml) {
      for (const auto& attr : element.attributes()) {
        if (StringCaseEqual(attr.name_str(), "encoding")) {
          const char* value = attr.DecodedValueOrNull();
          info.html_integration_point =
              (value != nullptr &&
               NAME_IS_ONE_OF(value, kAnnotationXmlHtmlEncodings));
          // Only the first attribute of a name counts.
          break;
        }
      }
    }
    info.special = info.annotation_xml || info.mathml_text_integration_point;
  }
  return info;
}

void HtmlLexer::DecideDocumentMode() { document_mode_known_ = true; }

bool HtmlLexer::DoctypeMayForceQuirks(StringPiece directive) {
  // The directive ends at the first '>', also inside a quoted identifier,
  // where browsers set the doctype's force-quirks flag ("abrupt doctype
  // public/system identifier").
  char quote = '\0';
  for (char c : directive) {
    if (quote != '\0') {
      if (c == quote) {
        quote = '\0';
      }
    } else if (c == '"' || c == '\'') {
      quote = c;
    }
  }
  if (quote != '\0') {
    return true;
  }
  // A system identifier that browsers treat as quirks whatever the public
  // identifier is (HTML Standard, "the initial insertion mode").
  static const char kIbmSystemId[] =
      "http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd";
  GoogleString lower(directive.data(), directive.size());
  LowerString(&lower);
  return lower.find(kIbmSystemId) != GoogleString::npos;
}

bool HtmlLexer::TemplateOpen() const {
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    if (open_element_info_[i].ns == ElementNamespace::kHtml &&
        element_stack_[i]->keyword() == HtmlName::kTemplate) {
      return true;
    }
  }
  return false;
}

bool HtmlLexer::TextInBrowsersOpen() const {
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    if (open_element_info_[i].ns == ElementNamespace::kHtml &&
        NAME_IS_ONE_OF(element_stack_[i]->name_str(),
                       kTextInBrowsersElements)) {
      return true;
    }
  }
  return false;
}

namespace {

// The elements whose content browsers read as text up to their own end tag
// (noscript only when they run scripts), and the start of that end tag.
const char* const kTextElementEndTags[] = {"</noembed", "</noframes",
                                           "</noscript"};

int TextElementIndex(StringPiece name) {
  for (int f = 0; f < 3; ++f) {
    if (StringCaseEqual(name, kTextElementEndTags[f] + 2)) {
      return f;
    }
  }
  return -1;
}

}  // namespace

int HtmlLexer::TextElementAt(int i) const {
  if (open_element_info_[i].ns != ElementNamespace::kHtml) {
    return -1;
  }
  switch (element_stack_[i]->keyword()) {
    case HtmlName::kNoembed:
      return 0;
    case HtmlName::kNoframes:
      return 1;
    case HtmlName::kNoscript:
      return 2;
    default:
      return -1;
  }
}

void HtmlLexer::StartEndTagWatch(const HtmlElement& element) {
  // An XML parser reads the content of these elements as markup.
  if (watched_index_ >= 0 || content_type_.IsXmlLike()) {
    return;
  }
  const int top = static_cast<int>(element_stack_.size()) - 1;
  if (TextElementAt(top) >= 0) {
    watched_index_ = top;
  }
}

bool HtmlLexer::TextElementOpen(int f) const {
  for (int i = watched_index_;
       i >= 0 && i < static_cast<int>(element_stack_.size()); ++i) {
    if (TextElementAt(i) == f) {
      return true;
    }
  }
  return false;
}

// The end tag of each of the three names is watched while an element of that
// name is open, the outermost one or one inside it: what browsers read as
// text depends on which of them they are in, and they may have left one that
// this parser keeps open (see NoteTextElementsAfterEndTag()).  End tags that
// this parser reads as end tags of that name are left to that function.
void HtmlLexer::WatchForHiddenEndTag(char c) {
  if (hidden_end_tag_seen_) {
    return;
  }
  if (watched_index_ < 0) {
    end_tag_matched_[0] = end_tag_matched_[1] = end_tag_matched_[2] = 0;
    return;
  }
  for (int f = 0; f < 3; ++f) {
    const StringPiece end_tag(kTextElementEndTags[f]);
    size_t& matched = end_tag_matched_[f];
    if (matched == end_tag.size()) {
      matched = 0;
      if ((IsHtmlSpace(c) || c == '/' || c == '>') && TextElementOpen(f) &&
          // This parser reads that end tag as an end tag only when it is
          // now in its name: token_ then holds everything since the "</".
          (state_ != TAG_CLOSE ||
           !StringCaseEqual(token_, end_tag.substr(2)))) {
        hidden_end_tag_seen_ = true;
        return;
      }
    }
    if (LowerChar(c) == end_tag[matched]) {
      ++matched;
    } else {
      matched = (c == '<') ? 1 : 0;
    }
  }
}

void HtmlLexer::NoteTextElementsBeforeEndTag() {
  text_elements_before_end_tag_.clear();
  for (int i = watched_index_;
       i >= 0 && i < static_cast<int>(element_stack_.size()); ++i) {
    const int f = TextElementAt(i);
    if (f >= 0) {
      text_elements_before_end_tag_.push_back(std::make_pair(i, f));
    }
  }
}

// Browsers read an end tag inside one of these elements as its text unless
// it is the end tag of the outermost one, which ends it.  So the rest is
// passed through when this parser, at an end tag, keeps the outermost
// element open although the end tag has its name (it closed a nested one,
// as in <noembed><noembed></noembed>, or matched nothing), or closes one of
// these elements of another name than the end tag's (as the </p> in
// <p><noembed></p>, or the </noembed> in <noembed><noscript></noembed>).
void HtmlLexer::NoteTextElementsAfterEndTag(StringPiece name) {
  if (text_elements_before_end_tag_.empty() || hidden_end_tag_seen_) {
    text_elements_before_end_tag_.clear();
    return;
  }
  const int size = static_cast<int>(element_stack_.size());
  const int f = TextElementIndex(name);
  bool seen = f == text_elements_before_end_tag_[0].second &&
              text_elements_before_end_tag_[0].first < size;
  for (const auto& open : text_elements_before_end_tag_) {
    if (open.first >= size && open.second != f) {
      seen = true;
    }
  }
  text_elements_before_end_tag_.clear();
  if (seen) {
    hidden_end_tag_seen_ = true;
    // Nothing of the end tag is pending; Parse() passes the rest through
    // from the next byte.
    passing_through_ = true;
    html_parse_->Info(id_.c_str(), line_,
                      "HTML after an end tag that browsers read as the text "
                      "of a noscript, noembed or noframes element is served "
                      "unoptimized");
  }
}

void HtmlLexer::PassThroughFromHiddenEndTag() {
  PassThroughFromMidToken();
  html_parse_->Info(id_.c_str(), line_,
                    "HTML is served unoptimized from a noscript, noembed or "
                    "noframes end tag inside other markup");
}

void HtmlLexer::PassThroughFromMidToken(bool literal_element_as_text) {
  passing_through_ = true;
  HtmlElement* literal_element = nullptr;
  if (!pending_literal_close_.empty()) {
    // In the attributes of a literal element's end tag: that end tag goes
    // out as text too, and the element is closed without one.
    literal_.insert(
        0, StrCat(pending_literal_text_, pending_literal_close_bytes_));
    pending_literal_text_.clear();
    pending_literal_close_.clear();
    pending_literal_close_bytes_.clear();
    literal_element = PopElement();
  } else if (state_ == LITERAL_TAG || state_ == SCRIPT_TAG) {
    // The element's text so far is in literal_, and goes out after it.
    literal_element = PopElement();
  }
  if (literal_element != nullptr) {
    CloseElement(literal_element, HtmlElement::UNCLOSED);
    // A script stays an element: browsers read its start tag, its text and
    // its end tag as one script, so a filter that changes only the start
    // tag, as defer_javascript does, keeps it in page order with the scripts
    // before it.
    if (literal_element_as_text &&
        literal_element->keyword() != HtmlName::kScript) {
      TakeBackLiteralElement(literal_element);
    }
  }
  literal_start_tag_.clear();
  // A start tag being read is never added to the event stream.
  element_ = nullptr;
  token_.clear();
  attr_name_.clear();
  attr_value_.clear();
  has_attr_value_ = false;
  end_tag_with_attributes_ = false;
  end_tag_name_.clear();
  discard_until_start_state_for_error_recovery_ = false;
  script_escape_state_ = HtmlCommentEscapeState::kNone;
  state_ = START;
}

void HtmlLexer::TakeBackLiteralElement(HtmlElement* element) {
  // Its text is not in the event stream yet, and the start event of a
  // literal element is held back from a flush until the element is closed,
  // so the element is still whole in the event window.
  if (html_parse_->RemoveLiteralElement(element)) {
    literal_.insert(0, literal_start_tag_);
  }
}

bool HtmlLexer::FormStartTagIgnored() const {
  // HTML Standard, "in body": a <form> start tag while the form element
  // pointer is set, outside template contents, is ignored.
  return form_element_pointer_ == FormPointer::kSet && !TemplateOpen();
}

bool HtmlLexer::IsButtonScopeBoundary(int i) const {
  // An element browsers have already closed (a table closed at a later
  // <table>) bounds nothing, and neither does an <html> other than the
  // outermost element: browsers ignore a nested <html> start tag (they only
  // copy its attributes), so it is not on their stack.
  const OpenElementInfo& info = open_element_info_[i];
  if (info.ns != ElementNamespace::kHtml || info.closed_in_browsers) {
    return false;
  }
  StringPiece name = element_stack_[i]->name_str();
  if (StringCaseEqual(name, "html") && i > kStartStack) {
    return false;
  }
  return NAME_IS_ONE_OF(name, kButtonScopeBoundaries);
}

void HtmlLexer::MarkParagraphForBriefScopeBoundary() {
  // A button scope boundary (<button/>, <object/>, <select/>, ...) that this
  // parser closes at its "/>": browsers ignore the slash on these HTML
  // elements and keep them open, so the paragraph around them is out of
  // their scope for what follows.  The paragraph may thus still be open in
  // browsers, out of reach: a later block start tag closes nothing past it,
  // and its end tag matches as before.  Every paragraph down to a template
  // or the root is marked, past other boundaries and integration points: an
  // end tag here can close an enclosing element that browsers keep open (it
  // is out of their scope while this element is open).
  if (content_type_.IsXmlLike() ||
      static_cast<int>(element_stack_.size()) <= kStartStack ||
      CurrentInfo().ns != ElementNamespace::kHtml ||
      !NAME_IS_ONE_OF(element_stack_.back()->name_str(),
                      kButtonScopeBoundaries)) {
    return;
  }
  for (int i = element_stack_.size() - 2; i >= kStartStack; --i) {
    OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml) {
      continue;
    }
    StringPiece open_name = element_stack_[i]->name_str();
    if (StringCaseEqual(open_name, "p")) {
      info.possibly_closed_in_browsers = true;
    } else if (StringCaseEqual(open_name, "template")) {
      return;
    }
  }
}

void HtmlLexer::CloseParagraphForStartTag() {
  StringPiece name = element_->name_str();
  bool table = StringCaseEqual(name, "table");
  bool form = StringCaseEqual(name, "form");
  if (!table && !form && !NAME_IS_ONE_OF(name, kParagraphClosingStartTags)) {
    return;
  }
  if (form && form_element_pointer_ != FormPointer::kUnset && !TemplateOpen()) {
    // With the pointer set, browsers ignore this start tag, so the paragraph
    // stays open.  When the pointer is not known, the <form> closes no
    // paragraph past other elements, as before; one that is its direct
    // parent is still closed by the auto-close rules.
    return;
  }
  // Search for a <p> in button scope.  Inside an element whose content
  // browsers parse as text, the start tag is text there and closes nothing.
  bool crossed_formatting = false;
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml) {
      if (info.special) {
        return;
      }
      continue;
    }
    StringPiece open_name = element_stack_[i]->name_str();
    if (StringCaseEqual(open_name, "p")) {
      if (info.closed_in_browsers || info.possibly_closed_in_browsers) {
        // Browsers closed (or may have closed) this paragraph at an earlier
        // start tag; what lies above it here they opened after it, so
        // nothing is closed.
        return;
      }
      if (table && document_mode_ == DocumentMode::kQuirks) {
        // In quirks mode browsers keep the paragraph open around a table.
        return;
      }
      if (crossed_formatting) {
        // Browsers close the paragraph here and reopen the formatting
        // element inside the new block, which this parser does not model, so
        // it leaves the paragraph open.  Its end tag then matches nothing,
        // and a later block start tag closes nothing past it.
        info.closed_in_browsers = true;
        return;
      }
      if (table && document_mode_ == DocumentMode::kUnknown) {
        // Under a doctype whose mode this parser does not work out, browsers
        // close the paragraph unless the page is in quirks mode.  A later
        // block start tag closes nothing past it; its end tag still matches,
        // as browsers in quirks mode would have it.
        info.possibly_closed_in_browsers = true;
        return;
      }
      // The elements above it close without an end tag; their end tags,
      // later in the input, match nothing and stay text, so the output
      // bytes do not change.
      HtmlElement* paragraph = PopElementsDownTo(i);
      CloseElement(paragraph, HtmlElement::UNCLOSED);
      element_->set_parent(Parent());
      return;
    }
    if (IsButtonScopeBoundary(i) ||
        NAME_IS_ONE_OF(open_name, kTextInBrowsersElements)) {
      return;
    }
    crossed_formatting =
        crossed_formatting || NAME_IS_ONE_OF(open_name, kFormattingElements);
  }
}

int HtmlLexer::TopmostOpenTableElement() const {
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    const OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml || info.closed_in_browsers) {
      continue;
    }
    StringPiece name = element_stack_[i]->name_str();
    if (NAME_IS_ONE_OF(name, kTextInBrowsersElements)) {
      // Browsers parse what follows as text, not in a table.
      break;
    }
    if (NAME_IS_ONE_OF(name, kTableStructureElements)) {
      return i;
    }
    if (StringCaseEqual(name, "template")) {
      break;
    }
  }
  return -1;
}

void HtmlLexer::MarkTableElementsClosedByStartTag(StringPiece name) {
  // This parser nests a table start tag inside foreign content where
  // browsers close the open cell, row, section, caption or table first (the
  // "in cell", "in row", "in table body", "in caption" and "in table"
  // insertion modes).  Remember which open elements that closes, so that an
  // end tag later cannot close one of them here when browsers do not.
  const char* const* closed = nullptr;
  size_t num_closed = 0;
  if (NAME_IS_ONE_OF(name, kCellStartTags)) {
    closed = kClosedByCellStartTag;
    num_closed = std::size(kClosedByCellStartTag);
  } else if (StringCaseEqual(name, "tr")) {
    closed = kClosedByRowStartTag;
    num_closed = std::size(kClosedByRowStartTag);
  } else if (NAME_IS_ONE_OF(name, kSectionStartTags)) {
    closed = kClosedBySectionStartTag;
    num_closed = std::size(kClosedBySectionStartTag);
  } else if (StringCaseEqual(name, "table")) {
    int open_table_element = TopmostOpenTableElement();
    if (open_table_element < 0 ||
        !NAME_IS_ONE_OF(element_stack_[open_table_element]->name_str(),
                        kTableClosedByTableStartTag)) {
      return;
    }
    closed = kTableStructureElements;
    num_closed = std::size(kTableStructureElements);
  } else {
    return;
  }

  // Browsers close these elements up to the current table; a template
  // starts a separate fragment.  Inside an element whose content browsers
  // parse as text, the start tag is text there and closes nothing.
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    const OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml || info.closed_in_browsers) {
      continue;
    }
    StringPiece open_name = element_stack_[i]->name_str();
    if (NAME_IS_ONE_OF(open_name, kTextInBrowsersElements)) {
      return;
    }
    if (StringCaseEqual(open_name, "template") ||
        StringCaseEqual(open_name, "table")) {
      break;
    }
  }
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml || info.closed_in_browsers) {
      continue;
    }
    StringPiece open_name = element_stack_[i]->name_str();
    if (StringCaseEqual(open_name, "template")) {
      break;
    }
    if (NameIsOneOf(open_name, closed, num_closed)) {
      info.closed_in_browsers = true;
    }
    if (StringCaseEqual(open_name, "table")) {
      break;
    }
  }
}

int HtmlLexer::FindTableEndTagTarget(StringPiece tag) const {
  // HTML Standard "has an element in table scope": search for an HTML
  // element of the tag's name, stopping at a table or template.  Unlike the
  // default scope, an integration point does not stop the search.  Elements
  // that browsers have already closed are left out.
  int open_table_element = -1;
  int match = -1;
  bool crossed_integration_point = false;
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    const OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml) {
      crossed_integration_point = crossed_integration_point || info.special;
      continue;
    }
    if (info.closed_in_browsers) {
      continue;
    }
    StringPiece name = element_stack_[i]->name_str();
    if (NAME_IS_ONE_OF(name, kTextInBrowsersElements)) {
      // Browsers parse the end tag as text there.
      return -1;
    }
    if (open_table_element < 0 &&
        NAME_IS_ONE_OF(name, kTableStructureElements)) {
      open_table_element = i;
    }
    if (StringCaseEqual(name, tag)) {
      match = i;
      break;
    }
    if (StringCaseEqual(name, "table") || StringCaseEqual(name, "template")) {
      return -1;
    }
  }
  // Browsers also insert a tbody and a tr that the page leaves out, which
  // this parser does not; an end tag for one of those finds no match here
  // and stays text.
  //
  // Without an integration point in between, the usual matching applies.
  if (match < 0 || !crossed_integration_point) {
    return -1;
  }

  // Browsers drop a cell, row, section or caption start tag outside a
  // table, so the element counts only with a table open around it.  In
  // template contents browsers do create one (the "in template" insertion
  // mode) when only table elements lie between it and the template, and an
  // end tag for it there closes it, as in a table.  Under any other element
  // in a template (<template><div><td>) browsers drop it, so the end tag
  // stays text, as before, and what follows stays SVG or MathML content.
  bool in_table = false;
  bool only_table_elements = true;
  for (int i = match; i >= kStartStack; --i) {
    const OpenElementInfo& info = open_element_info_[i];
    if (info.ns != ElementNamespace::kHtml) {
      // Inside SVG or MathML HTML content is parsed "in body", where browsers
      // drop a cell start tag, also in a template.
      only_table_elements = false;
      continue;
    }
    if (info.closed_in_browsers) {
      continue;
    }
    StringPiece name = element_stack_[i]->name_str();
    if (StringCaseEqual(name, "table")) {
      in_table = true;
      break;
    }
    if (StringCaseEqual(name, "template")) {
      in_table = only_table_elements;
      break;
    }
    if (!NAME_IS_ONE_OF(name, kTableStructureElements)) {
      only_table_elements = false;
    }
  }
  if (!in_table) {
    return -1;
  }

  // The insertion mode follows from the innermost table element browsers
  // still have open.  A cell closes on its own end tag or that of its row,
  // section or table; a row on its own, its section's or its table's; a
  // section, caption or table only on its own or the table's.  The others
  // are ignored in that mode.
  StringPiece open_name = element_stack_[open_table_element]->name_str();
  bool closes =
      open_table_element == match || StringCaseEqual(tag, "table") ||
      (NAME_IS_ONE_OF(open_name, kCellStartTags) &&
       NAME_IS_ONE_OF(tag, kTableRowAndSections)) ||
      (StringCaseEqual(open_name, "tr") && NAME_IS_ONE_OF(tag, kTableSections));
  return closes ? match : -1;
}

HtmlElement* HtmlLexer::PopElementMatchingTag(const StringPiece& tag) {
  bool foreign_open = foreign_open_count_ > 0;
  HtmlElement* element = FindAndPopElementMatchingTag(tag);
  if (element == nullptr && foreign_open) {
    // With SVG or MathML content open, an end tag that closes nothing here
    // may close elements in browsers (one this parser closed early, or one
    // browsers reopened), or browsers may react to it otherwise (</p>
    // inserts a paragraph).  Whether what follows is SVG, MathML or HTML can
    // then differ, so the parse stops after it.
    PassThroughAfterToken();
  }
  return element;
}

HtmlElement* HtmlLexer::FindAndPopElementMatchingTag(const StringPiece& tag) {
  if (InForeignContent()) {
    if (NAME_IS_ONE_OF(tag, kForeignBreakoutEndTags)) {
      // </br> and </p> end foreign content, then are handled as HTML below.
      PopForeignElementsForBreakout();
    } else {
      // HTML Standard section 13.2.6.5, "any other end tag": close the
      // nearest open element of that name, walking down through foreign
      // elements; on reaching an HTML element, continue with the HTML rules
      // below.
      for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
        if (StringCaseEqual(element_stack_[i]->name_str(), tag)) {
          return PopElementsDownTo(i);
        }
        if (i - 1 >= kStartStack &&
            open_element_info_[i - 1].ns == ElementNamespace::kHtml) {
          break;
        }
      }
    }
  }

  if (NAME_IS_ONE_OF(tag, kTableStructureElements)) {
    // Table end tags close in table scope, which reaches past an SVG or
    // MathML integration point; browsers close the element there.
    int target = FindTableEndTagTarget(tag);
    if (target >= 0) {
      PassThroughIfForeignElementAbove(target);
      return PopElementsDownTo(target);
    }
  }

  HtmlName::Keyword keyword = HtmlName::Lookup(tag);

  // Set when an SVG or MathML element is open: the search walks past one, or
  // starts inside an integration point.  The end tag then follows the HTML
  // Standard's "in body" rules for it more closely (see the name sets
  // above); a page without open foreign content keeps the parser's
  // long-standing behaviour.  (A noscript, noembed, noframes or plaintext
  // element is never open together with SVG or MathML content here: the
  // parse stops where both would be, see EmitTagOpen().)
  const bool strict = foreign_open_count_ > 0;
  bool crossed_special_html = false;
  bool do_not_pop = NAME_IS_ONE_OF(tag, kEndTagsThatDoNotPop);
  bool formatting = NAME_IS_ONE_OF(tag, kFormattingElements);
  bool closes_in_scope = NAME_IS_ONE_OF(tag, kEndTagsClosingInScope);
  bool table_family = NAME_IS_ONE_OF(tag, kTableFamilyEndTags);
  bool list_item = StringCaseEqual(tag, "li");
  // </template> follows the "in head" rules, which close the nearest open
  // template wherever it is on the stack: no scope or special element,
  // including an integration point, stops the search for it.
  bool template_end = StringCaseEqual(tag, "template");
  // </p> closes a paragraph in button scope only ("in body"); past a scope
  // boundary browsers insert an empty paragraph instead.
  bool paragraph_end = StringCaseEqual(tag, "p");

  // Search the stack from top to bottom.
  for (int i = element_stack_.size() - 1; i >= kStartStack; --i) {
    HtmlElement* element = element_stack_[i];

    if (open_element_info_[i].ns != ElementNamespace::kHtml) {
      // An HTML end tag never closes an SVG or MathML element, and other
      // than </template> does not reach past an integration point.
      if (open_element_info_[i].special && !template_end) {
        return nullptr;
      }
    } else if (StringCaseEqual(element->name_str(), tag)) {
      // In tag-matching we will do case-insensitive comparisons, despite
      // the fact that we have a keywords enum.  Note that the symbol
      // table is case sensitive.
      //
      // An element that browsers have already closed (closed_in_browsers:
      // a <p> or a table element) is no match: browsers do not close the
      // elements above it here.  For </p> they insert an empty paragraph,
      // so the end tag stays text here.
      // A formatting end tag past a special element: browsers close the
      // formatting element and keep the special element open, moved out of
      // it (the adoption agency algorithm), which this parser does not
      // model; the end tag stays text here.
      // A </form> for the current node closes it, as in browsers; past
      // other elements they remove the form element alone, which this
      // parser does not model.
      bool form_is_current_node =
          i == static_cast<int>(element_stack_.size()) - 1 &&
          StringCaseEqual(tag, "form");
      if (open_element_info_[i].closed_in_browsers ||
          (strict && ((do_not_pop && !form_is_current_node) ||
                      (formatting && crossed_special_html)))) {
        return nullptr;
      }
      PassThroughIfForeignElementAbove(i);
      return PopElementsDownTo(i);
    } else if (element->keyword() == HtmlName::kTemplate ||
               HtmlKeywords::IsContained(keyword, element->keyword()) ||
               (template_end &&
                NAME_IS_ONE_OF(element->name_str(), kTextInBrowsersElements)) ||
               (paragraph_end && IsButtonScopeBoundary(i))) {
      // Browsers parse </template> as text inside <noscript>, <noembed>,
      // <noframes> and <plaintext>.  (None of them is named template, so
      // testing this after the name match above changes nothing.)  A </p>
      // past a button scope boundary (a <table> the paragraph stays open
      // around in quirks mode, a <button>, ...) matches nothing in browsers.
      //
      // Not modelled: an end tag for the element that this parser does not
      // see as one, as in <template><noscript><!--</noscript>--></template>.
      // Browsers close the noscript at the end tag in the comment and then
      // the template; this parser keeps both open, and what follows stays
      // template and noscript content.
      //
      // No end tag but </template> reaches past an open template: browsers
      // parse the template contents as a separate fragment and ignore an end
      // tag there that matches nothing inside it.  The caller keeps the
      // stray end tag as literal text, so the output bytes do not change.
      //
      // Also stop when we get to an 'owner' of this element.  Consider
      // <tr><table></tr></table>.  When hitting the </tr> we start
      // looking for a matching <tr> to close.  We need to stop when
      // we get an IsContained match (e.g. tr,table).  But at at this
      // point the appropriate response is to give up -- there is no
      // matching open-tag for the </tr> inside the <table>.  See
      // HtmlAnnotationTest.StrayCloseTrInTable in html_parse_test.cc.
      return nullptr;
    } else if (strict &&
               NAME_IS_ONE_OF(element->name_str(), kSpecialHtmlElements)) {
      // With foreign content open, a special element ends the search for an
      // ordinary end tag, and is remembered for a formatting one.  An end
      // tag with in-scope rules stops at a scope boundary.
      crossed_special_html = true;
      if (closes_in_scope) {
        StringPiece name = element->name_str();
        if (NAME_IS_ONE_OF(name, kScopeBoundaries) ||
            (list_item && NAME_IS_ONE_OF(name, kListItemScopeBoundaries))) {
          return nullptr;
        }
      } else if (!formatting && !table_family && !do_not_pop) {
        return nullptr;
      }
    }
  }
  return nullptr;
}

bool HtmlLexer::ForeignElementBelow(int i, bool stop_at_template) const {
  if (foreign_open_count_ == 0) {
    return false;
  }
  for (int j = i - 1; j >= kStartStack; --j) {
    if (open_element_info_[j].ns != ElementNamespace::kHtml) {
      return true;
    }
    if (stop_at_template &&
        element_stack_[j]->keyword() == HtmlName::kTemplate) {
      return false;
    }
  }
  return false;
}

void HtmlLexer::NoteClosedWithoutEndTag(int i) {
  // Inside SVG or MathML content, browsers reopen a formatting element
  // closed this way at the next text or element (they "reconstruct the
  // active formatting elements"), also in another integration point of the
  // same SVG or MathML element, and then ignore the integration point's end
  // tag.  This parser does not, so the parse stops after the current token.
  if (foreign_open_count_ > 0 &&
      open_element_info_[i].ns == ElementNamespace::kHtml &&
      NAME_IS_ONE_OF(element_stack_[i]->name_str(), kFormattingElements) &&
      ForeignElementBelow(i, /*stop_at_template=*/false)) {
    PassThroughAfterToken();
  }
}

bool HtmlLexer::StartTagHandledOtherwiseInBrowsers(StringPiece name) const {
  if (NAME_IS_ONE_OF(name, kStartTagsHandledOtherwise)) {
    return true;
  }
  // The HTML elements open inside the innermost SVG or MathML element.
  int bottom = static_cast<int>(element_stack_.size());
  while (bottom - 1 >= kStartStack &&
         open_element_info_[bottom - 1].ns == ElementNamespace::kHtml) {
    --bottom;
  }
  const int top = static_cast<int>(element_stack_.size()) - 1;
  if (NAME_IS_ONE_OF(name, kTablePartStartTags) ||
      StringCaseEqual(name, "table")) {
    // Accepted when the current node, past the cells and rows that the
    // auto-close rules close for this tag, is a table element where the tag
    // fits; a <table> also inside a cell or caption, or with no table open.
    if (StringCaseEqual(name, "table")) {
      for (int j = top; j >= bottom; --j) {
        StringPiece open_name = element_stack_[j]->name_str();
        if (NAME_IS_ONE_OF(open_name, kCellStartTags) ||
            StringCaseEqual(open_name, "caption")) {
          return false;
        }
        if (NAME_IS_ONE_OF(open_name, kTableStructureElements)) {
          return true;
        }
      }
      return false;
    }
    HtmlName::Keyword keyword = HtmlName::Lookup(name);
    int i = top;
    while (i >= bottom &&
           HtmlKeywords::IsAutoClose(element_stack_[i]->keyword(), keyword)) {
      --i;
    }
    StringPiece parent = i >= bottom ? element_stack_[i]->name_str() : "";
    if (StringCaseEqual(name, "td") || StringCaseEqual(name, "th")) {
      return !StringCaseEqual(parent, "tr");
    }
    if (StringCaseEqual(name, "tr")) {
      return !(StringCaseEqual(parent, "table") ||
               NAME_IS_ONE_OF(parent, kTableSections));
    }
    if (StringCaseEqual(name, "col")) {
      return !(StringCaseEqual(parent, "table") ||
               StringCaseEqual(parent, "colgroup"));
    }
    return !StringCaseEqual(parent, "table");
  }
  if (NAME_IS_ONE_OF(name, kHeadingTags)) {
    // Browsers close a heading that is the current node.
    return top >= bottom &&
           NAME_IS_ONE_OF(element_stack_[top]->name_str(), kHeadingTags);
  }
  bool list_item = StringCaseEqual(name, "li");
  bool definition = StringCaseEqual(name, "dd") || StringCaseEqual(name, "dt");
  if (list_item || definition) {
    // Browsers close an open item past other elements; the auto-close rules
    // here close it only as the current node.
    for (int j = top; j >= bottom; --j) {
      StringPiece open_name = element_stack_[j]->name_str();
      if (list_item ? StringCaseEqual(open_name, "li")
                    : (StringCaseEqual(open_name, "dd") ||
                       StringCaseEqual(open_name, "dt"))) {
        return j != top;
      }
      if (NAME_IS_ONE_OF(open_name, kSpecialHtmlElements) &&
          !NAME_IS_ONE_OF(open_name, kListItemSearchPassThrough)) {
        return false;
      }
    }
    return false;
  }
  if (StringCaseEqual(name, "form")) {
    // Ignored while the form element pointer is set (or may be).  Stricter
    // than FormStartTagIgnored(): inside a template, where browsers do not
    // ignore it, the parse stops too.
    return form_element_pointer_ != FormPointer::kUnset;
  }
  bool button = StringCaseEqual(name, "button");
  bool in_select =
      StringCaseEqual(name, "select") || StringCaseEqual(name, "input") ||
      StringCaseEqual(name, "keygen") || StringCaseEqual(name, "textarea");
  if (button || in_select) {
    // A nested button closes the open one; these close an open select.
    for (int j = top; j >= bottom; --j) {
      StringPiece open_name = element_stack_[j]->name_str();
      if (StringCaseEqual(open_name, button ? "button" : "select")) {
        return true;
      }
      if (button && NAME_IS_ONE_OF(open_name, kScopeBoundaries)) {
        return false;
      }
    }
  }
  return false;
}

bool HtmlLexer::AutoCloseIsBrowserStep(StringPiece open_name,
                                       StringPiece next_name) const {
  // The auto-close rules (html_keywords.cc) that browsers also apply to the
  // current node: "close a p element", the list item and definition loops,
  // <option>, and the cell, row and section steps of the table modes.  A
  // <rp> or <rt> closes another only with a <ruby> open.
  if (StringCaseEqual(open_name, "p")) {
    return true;
  }
  if (StringCaseEqual(open_name, "li")) {
    return StringCaseEqual(next_name, "li");
  }
  if (StringCaseEqual(open_name, "dd") || StringCaseEqual(open_name, "dt")) {
    return StringCaseEqual(next_name, "dd") || StringCaseEqual(next_name, "dt");
  }
  if (StringCaseEqual(open_name, "option")) {
    return StringCaseEqual(next_name, "option") ||
           StringCaseEqual(next_name, "optgroup");
  }
  if (NAME_IS_ONE_OF(open_name, kTableRowAndSections) ||
      NAME_IS_ONE_OF(open_name, kCellStartTags)) {
    return NAME_IS_ONE_OF(next_name, kTableRowAndSections) ||
           NAME_IS_ONE_OF(next_name, kCellStartTags);
  }
  if (StringCaseEqual(open_name, "rp") || StringCaseEqual(open_name, "rt")) {
    for (int j = static_cast<int>(element_stack_.size()) - 1; j >= kStartStack;
         --j) {
      if (open_element_info_[j].ns != ElementNamespace::kHtml) {
        return false;
      }
      if (StringCaseEqual(element_stack_[j]->name_str(), "ruby")) {
        return true;
      }
    }
  }
  return false;
}

void HtmlLexer::PassThroughIfForeignElementAbove(int i) {
  // An end tag matched by the HTML rules that closes SVG or MathML elements
  // on the way: browsers may match it elsewhere, or not at all.
  if (foreign_open_count_ == 0) {
    return;
  }
  for (int j = static_cast<int>(element_stack_.size()) - 1; j > i; --j) {
    if (open_element_info_[j].ns != ElementNamespace::kHtml) {
      PassThroughAfterToken();
      return;
    }
  }
}

void HtmlLexer::PassThroughAfterToken() {
  if (passing_through_ || pass_through_after_token_) {
    return;
  }
  pass_through_after_token_ = true;
  html_parse_->Warning(id_.c_str(), line_,
                       "HTML that browsers may parse differently from here "
                       "is served unoptimized");
}

HtmlElement* HtmlLexer::PopElementsDownTo(int close_index) {
  HtmlElement* element = element_stack_[close_index];

  // Emit warnings for the tags we are skipping.  We have to do
  // this in reverse order so that we maintain stack discipline.
  //
  // Note that the element at close_index does not get closed here,
  // but gets returned and closed at the call-site.
  for (int j = element_stack_.size() - 1; j > close_index; --j) {
    HtmlElement* skipped = element_stack_[j];
    // In fact, should we actually perform this optimization ourselves
    // in a filter to omit closing tags that can be inferred?
    if (!HtmlKeywords::IsOptionallyClosedTag(skipped->keyword())) {
      html_parse_->Info(id_.c_str(), skipped->begin_line_number(),
                        "Unclosed element `%s'",
                        CEscape(skipped->name_str()).c_str());
    }
    NoteClosedWithoutEndTag(j);
    // Before closing the skipped element, pop it off the stack.  Otherwise,
    // the parent redundancy check in HtmlParse::AddEvent will fail.
    TruncateStack(j);
    CloseElement(skipped, HtmlElement::UNCLOSED);
  }
  TruncateStack(close_index);
  return element;
}

void HtmlLexer::SyntaxError(const char* msg, ...) {
  va_list args;
  va_start(args, msg);
  html_parse_->InfoV(id_.c_str(), line_, msg, args);
  va_end(args);
}

}  // namespace net_instaweb

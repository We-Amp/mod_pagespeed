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

#ifndef PAGESPEED_KERNEL_HTML_HTML_LEXER_H_
#define PAGESPEED_KERNEL_HTML_HTML_LEXER_H_

#include <cstdint>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/printf_format.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/doctype.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/http/content_type.h"

namespace net_instaweb {

class HtmlParse;

// Constructs a re-entrant HTML lexer.  This lexer minimally parses tags,
// attributes, and comments.  It is intended to parse the Wild West of the
// Web.  It's designed to be tolerant of syntactic transgressions, merely
// passing through unparseable chunks as Characters.
//
// TODO(jmarantz): refactor this with html_parse, so that this class owns
// the symbol table and the event queue, and no longer needs to mutually
// depend on HtmlParse.  That will make it easier to unit-test.
class HtmlLexer {
 public:
  explicit HtmlLexer(HtmlParse* html_parse);
  ~HtmlLexer();

  // Initialize a new parse session, id is only used for error messages.
  void StartParse(const StringPiece& id, const ContentType& content_type);
  const ContentType& content_type() const { return content_type_; }

  // Parse a chunk of text, adding events to the parser by calling
  // html_parse_->AddEvent(...).
  void Parse(const char* text, int size);

  // Completes parse, reporting any leftover text as a final HtmlCharacterEvent.
  void FinishParse();

  // Determines whether a tag should be terminated in HTML.
  bool IsImplicitlyClosedTag(HtmlName::Keyword keyword) const;

  // Whether a "/>" ending the start tag of element leaves it open.
  bool StartTagSlashIsIgnored(const HtmlElement& element) const;

  // Determines whether a tag should be interpreted as a 'literal'
  // tag. That is, a tag whose contents are not parsed until a
  // corresponding matching end tag is encountered.
  static bool IsLiteralTag(HtmlName::Keyword keyword);

  // Determines whether a tag is interpreted as a 'literal' tag in
  // some user agents. Since some user agents will interpret the
  // contents of these tags, our lexer never treats them as literal
  // tags.
  static bool IsSometimesLiteralTag(HtmlName::Keyword keyword);

  // Determines whether a tag can be terminated briefly (e.g. <tag/>)
  bool TagAllowsBriefTermination(HtmlName::Keyword keyword) const;

  // Determines whether it's OK to leave a tag unclosed.
  bool IsOptionallyClosedTag(HtmlName::Keyword keyword) const;

  // Print element stack to stdout (for debugging).
  void DebugPrintStack();

  // Returns the current lowest-level parent element in the element stack, or
  // NULL if the stack is empty.
  HtmlElement* Parent() const;

  // Return the current assumed doctype of the document (based on the content
  // type and any HTML directives encountered so far).
  const DocType& doctype() const { return doctype_; }

  // Sets the limit on the maximum number of bytes that should be parsed.
  void set_size_limit(int64 x) { size_limit_ = x; }

  // Indicates whether we have exceeded the limit on the maximum number of bytes
  // that we should parse.
  bool size_limit_exceeded() const { return size_limit_exceeded_; }

  // Sets after how many bytes the rest of a document is passed through
  // unparsed (kHtmlPageLimitBytes unless set; negative means never).
  void set_pass_through_after(int64 x) { pass_through_after_ = x; }

  // Whether the parse has reached that point. From then on every byte goes
  // out as it came in, as characters, so the rest of the page is served
  // unchanged and costs no more parser memory than its own bytes.
  bool passing_through() const { return passing_through_; }

  // Whether browsers end a noscript, noembed or noframes element at an end
  // tag that this parser reads as something else (see
  // WatchForHiddenEndTag()).  Set as soon as that end tag is read; the rest
  // of the document is then passed through.  What browsers read after that
  // end tag (and, in a noscript, a browser that runs no scripts) may hold
  // markup that this parser did not see.
  bool hidden_end_tag_seen() const { return hidden_end_tag_seen_; }

  // Whether the input ended inside a tag, a comment or the like: what it had
  // of it went out as text, and browsers read whatever is written after it as
  // the rest of it.  Set once the parse is finished.
  bool ended_inside_markup() const { return ended_inside_markup_; }

  // Whether a single token (a comment, a literal element's text, an attribute
  // or a tag) grew past the token ceiling (kMaxTokenSize in html_lexer.cc),
  // so that the token and the rest of the document are passed through from
  // there.  Lets a caller tell this pass-through from the others (the
  // pass_through_after limit, a hidden end tag, the nesting cap): what it
  // reads of the page ends inside that token.
  bool token_limit_reached() const { return token_limit_reached_; }

  // Maximum allowed HTML element nesting depth.  Pathologically deep nesting
  // (e.g. tens of thousands of nested <div> tags) would otherwise grow
  // element_stack_ without bound.  Once this depth is reached we stop parsing
  // the remainder of the document, the same way we do when size_limit_ is
  // exceeded.  This is a sane cap far above what any real document needs.
  static const int kMaxNestingDepth = 512;

 private:
  // Grants the test-side peer (test/pagespeed/kernel/html/html_testing_peer.h)
  // access to literal_ and Restart() so tests can force the empty-literal
  // invariant violation that Restart()'s release-mode guard protects against.
  friend class HtmlTestingPeer;

  // Most of these routines expect c to be the last character of literal_
  inline void EvalStart(char c);
  inline void EvalTag(char c);
  inline void EvalTagOpen(char c);
  inline void EvalTagCloseNoName(char c);
  inline void EvalTagClose(char c);
  inline void EvalTagBriefClose(char c);
  inline void EvalCommentStart1(char c);
  inline void EvalCommentStart2(char c);
  inline void EvalCommentBody(char c);
  inline void EvalCommentEnd1(char c);
  inline void EvalCommentEnd2(char c);
  inline void EvalCommentEndBang(char c);
  inline void EvalCdataStart1(char c);
  inline void EvalCdataStart2(char c);
  inline void EvalCdataStart3(char c);
  inline void EvalCdataStart4(char c);
  inline void EvalCdataStart5(char c);
  inline void EvalCdataStart6(char c);
  inline void EvalCdataBody(char c);
  inline void EvalCdataEnd1(char c);
  inline void EvalCdataEnd2(char c);
  inline void EvalAttribute(char c);
  inline bool HandleAttributeEnd(char c);
  inline void EvalAttrName(char c);
  inline void EvalAttrNameSpace(char c);
  inline void EvalAttrEq(char c);
  inline void EvalAttrVal(char c);
  inline void EvalAttrValSq(char c);
  inline void EvalAttrValDq(char c);
  inline void EvalLiteralTag(char c);
  inline void EvalScriptTag(char c);
  inline void EvalDirective(char c);
  inline void EvalBogusComment(char c);

  // Makes an element based on token_, which will be parsed as the tag
  // name.
  void MakeElement();

  void MakeAttribute(bool has_value);
  void FinishAttribute(char c, bool has_value, bool brief_close);

  void EmitCdata();
  void EmitComment();
  // Emits text, and any text not yet emitted, as characters, unparsed.
  void PassThrough(const char* text, int size);
  // Emits literal_ as characters.  is_text is false for a bogus comment,
  // which does not fix the document mode.
  void EmitLiteral(bool is_text = true);
  void EmitTagOpen(bool allow_implicit_close);  // expects element_ != NULL.
  void EmitTagClose(HtmlElement::Style style);
  void EmitTagBriefClose();
  void EmitEndTagWithAttributes();
  void StartBogusComment(char c);
  void EmitDirective();
  void Restart(char c);

  // Emits a syntax error message.
  void SyntaxError(const char* format, ...) INSTAWEB_PRINTF_FORMAT(2, 3);

  // Tries to find a HTML element on the stack matching a tag.  If it
  // finds it, it pops all the intervening elements off the stack,
  // issuing warnings for each discarded tag, the matching element is
  // also popped off the stack, and returned.
  //
  // If the tag is not matched, then no mutations are done to the stack,
  // and NULL is returned.
  //
  // The tag name should be interned.
  // TODO(jmarantz): use type system
  //
  // With SVG or MathML content open, an end tag that matches nothing, or
  // that closes SVG or MathML elements by the HTML rules, stops the parse
  // after it (see PassThroughAfterToken()).
  HtmlElement* PopElementMatchingTag(const StringPiece& tag);
  // The search itself, for PopElementMatchingTag().
  HtmlElement* FindAndPopElementMatchingTag(const StringPiece& tag);

  HtmlElement* PopElement();
  void CloseElement(HtmlElement* element, HtmlElement::Style style);

  // Pops the elements above close_index off the stack, closing each as
  // UNCLOSED, then pops and returns the element at close_index (which the
  // caller closes).
  HtmlElement* PopElementsDownTo(int close_index);

  // Namespace bookkeeping for inline SVG and MathML ("foreign content" in
  // the HTML Standard, section 13.2.6).  Every entry of element_stack_ has a
  // matching entry in open_element_info_.
  enum class ElementNamespace : std::uint8_t { kHtml, kSvg, kMathMl };
  struct OpenElementInfo {
    ElementNamespace ns = ElementNamespace::kHtml;
    // SVG foreignObject, desc and title; MathML annotation-xml whose encoding
    // is text/html or application/xhtml+xml.
    bool html_integration_point = false;
    // MathML mi, mo, mn, ms and mtext.
    bool mathml_text_integration_point = false;
    // MathML annotation-xml.
    bool annotation_xml = false;
    // A foreign element in the parser's 'special' category: the integration
    // points above plus every MathML annotation-xml.  HTML end tags other
    // than </template> and the table end tags never close past one of these.
    bool special = false;
    // An HTML table element (caption, table, tbody, td, tfoot, th, thead or
    // tr) that browsers have closed although it is still open here: a later
    // table start tag inside foreign content nests in this parser, where
    // browsers close the cell, row, section, caption or table around it.
    // Set by MarkTableElementsClosedByStartTag(); it changes no event, and
    // only keeps FindTableEndTagTarget() from closing such an element.
    // Also set on a <p> that browsers closed at a block start tag this
    // parser left it open for (see CloseParagraphForStartTag()).  An end tag
    // does not match an element with this bit set.
    bool closed_in_browsers = false;
    // A <p> that browsers may have closed (a <table> start tag under a
    // doctype whose mode is not worked out), or that may be out of their
    // scope (a button scope boundary closed at its "/>" here): a later block
    // start tag closes nothing past it, but its end tag still matches.
    bool possibly_closed_in_browsers = false;
  };

  // Pushes element onto the stack, with its namespace information.
  void PushElement(HtmlElement* element, const OpenElementInfo& info);
  // Shrinks the stack to size entries.
  void TruncateStack(size_t size);
  // Information for the current node (the top of the stack).
  const OpenElementInfo& CurrentInfo() const;
  // Whether the current node is an SVG or MathML element.
  bool InForeignContent() const;
  // Whether a start tag for element is handled by the HTML rules (rather than
  // the foreign content rules), given the current node.
  bool StartTagUsesHtmlRules(const HtmlElement& element) const;
  // Pops foreign elements until the current node is an HTML element or an
  // integration point, closing each as UNCLOSED.
  void PopForeignElementsForBreakout();
  // Computes the namespace information for a new element in namespace ns.
  static OpenElementInfo MakeOpenElementInfo(const HtmlElement& element,
                                             ElementNamespace ns);
  // Index of the topmost open HTML table element (see closed_in_browsers)
  // that browsers still have open, searching down to the nearest template;
  // -1 when there is none.
  int TopmostOpenTableElement() const;
  // For an HTML start tag named name, sets closed_in_browsers on the open
  // table elements that browsers close when they see it.
  void MarkTableElementsClosedByStartTag(StringPiece name);
  // For an HTML start tag that closes an open paragraph (a block such as
  // <div>, <ul> or <h1>, or <table> in no-quirks mode), closes the
  // <p> in button scope and the elements above it, without end tags.  Where
  // browsers close it but this parser cannot follow (a formatting element in
  // between, <table> when the mode is not known), marks the
  // <p> closed_in_browsers instead, and a later start tag closes nothing
  // past it.
  void CloseParagraphForStartTag();
  // For a button scope boundary element closed at its "/>" (the top of the
  // stack), marks the <p> in button scope possibly_closed_in_browsers.
  void MarkParagraphForBriefScopeBoundary();
  // Whether the open element at stack index i bounds the button scope, as
  // browsers have it (see the implementation for what is left out).
  bool IsButtonScopeBoundary(int i) const;
  // Records that the document mode can no longer change: an element, an end
  // tag or text has been seen.
  void DecideDocumentMode();
  // Whether a doctype directive may set the force-quirks flag, or names a
  // system identifier that browsers treat as quirks.
  static bool DoctypeMayForceQuirks(StringPiece directive);
  // Whether an HTML <template> is open.
  bool TemplateOpen() const;
  // Whether browsers ignore a <form> start tag here (the form element
  // pointer is known to be set, outside template contents).
  bool FormStartTagIgnored() const;
  // Whether an HTML noscript, noembed, noframes or plaintext element is
  // open, whose content browsers parse as text.
  bool TextInBrowsersOpen() const;
  // Which of noembed (0), noframes (1) and noscript (2) the open element at
  // stack index i is, as an HTML element; -1 for any other element.
  int TextElementAt(int i) const;
  // Whether such an element of kind f is open (at or above watched_index_).
  bool TextElementOpen(int f) const;
  // Sets watched_index_ when the element on top of the stack is the first of
  // these elements to be open, in an HTML document.
  void StartEndTagWatch(const HtmlElement& element);
  // Reads c, the next input byte, before the state machine does.  Browsers
  // read the content of the outermost noscript (when they run scripts),
  // noembed or noframes element as text, which ends at the first "</" and
  // the element's name (in any letter case) followed by white space, '/' or
  // '>'.  When such an end tag, of an element of that name that is open, is
  // not one this parser is reading as an end tag of that name (it is in a
  // comment, an attribute value, or the text of a textarea, script or style,
  // say), the rest of the document is passed through from there (see
  // PassThroughFromHiddenEndTag()).
  void WatchForHiddenEndTag(char c);
  // Around each end tag: records the open noembed, noframes and noscript
  // elements, and then sets hidden_end_tag_seen_ when browsers and this
  // parser part at that end tag (see the implementation).  The rest of the
  // document is then passed through from the next byte.
  void NoteTextElementsBeforeEndTag();
  void NoteTextElementsAfterEndTag(StringPiece name);
  // Starts passing the input through once hidden_end_tag_seen_ is set.  The
  // token that holds the end tag is not finished: its bytes, in literal_, go
  // out as text with the rest, so no filter sees it as a comment, an element
  // or the text of a literal element, which is closed without an end tag.
  void PassThroughFromHiddenEndTag();
  // Starts passing the input through from the middle of the token being
  // read, as PassThroughFromHiddenEndTag() does: the bytes of that token,
  // in literal_, go out as text with the rest of the input, and a literal
  // element being read is closed without an end tag.  With
  // literal_element_as_text, such an element other than a script is taken
  // back out of the event stream instead, and its start tag goes out as text
  // before its text, so no filter can remove or move the element apart from
  // that text.
  void PassThroughFromMidToken(bool literal_element_as_text = false);
  // Takes element, the literal element just popped, back out of the event
  // stream, and puts its start tag before literal_.
  void TakeBackLiteralElement(HtmlElement* element);
  // Closes the literal element whose end tag had attributes, at the '>' that
  // ends them (or at the end of the input).
  void EmitPendingLiteralClose();
  // Bookkeeping for an end tag named name, from either end tag path: fixes
  // the document mode and clears the form element pointer for </form>.
  void NoteEndTag(StringPiece name);
  // For a table end tag (</caption>, </table>, </tbody>, </td>, </tfoot>,
  // </th>, </thead> or </tr>) handled by the HTML rules, the stack index of
  // the element it closes past an SVG or MathML integration point, where
  // browsers close it too; -1 to leave the end tag to the usual matching.
  int FindTableEndTagTarget(StringPiece tag) const;
  // Whether an SVG or MathML element is open below stack index i.  With
  // stop_at_template, the search ends at an HTML <template>.
  bool ForeignElementBelow(int i, bool stop_at_template) const;
  // Called for the open element at stack index i when it is closed here
  // without an end tag of its own.  For an HTML formatting element inside
  // SVG or MathML content, the parse stops after the current token.
  void NoteClosedWithoutEndTag(int i);
  // Whether browsers close an open element named open_name, the current
  // node, at a start tag named next_name, as the auto-close rules here do.
  bool AutoCloseIsBrowserStep(StringPiece open_name,
                              StringPiece next_name) const;
  // Stops the parse after the current token when an SVG or MathML element
  // is open above stack index i.
  void PassThroughIfForeignElementAbove(int i);
  // For an HTML start tag named name, while SVG or MathML content is open:
  // whether browsers ignore it, convert it, or close other elements for it
  // in a way this parser does not follow.
  bool StartTagHandledOtherwiseInBrowsers(StringPiece name) const;
  // Stops the parse once the current token is done: from there on the input
  // is passed through as text, as at the nesting cap.  For where this parser
  // and browsers may no longer agree on the tree.
  void PassThroughAfterToken();

  // Minimal i18n analysis.  With utf-8 and gb2312 we can do this
  // context-free, and thus the method can be static.  If we add
  // more encodings we may need to turn this into a non-static method.
  static inline bool IsI18nChar(char c) { return (((c) & 0x80) != 0); }

  // Determines whether a character can be used in a tag name as first char ...
  static inline bool IsLegalTagFirstChar(char c);
  // ... or subsequent char.
  static inline bool IsLegalTagChar(char c);
  // Whether c can be part of a tag name after its first letter.
  static bool IsTagNameChar(char c);

  // Determines whether a character can be used in an attribute name.
  static inline bool IsLegalAttrNameChar(char c);

  // The lexer is implemented as a pure state machine.  There is
  // no lookahead.  The state is understood primarily in this
  // enum, although there are a few state flavors that are managed
  // by the other member variables, notably: has_attr_value_ and
  // attr_name_.empty().  Those could be eliminated by adding
  // a few more explicit states.
  enum State {
    START,
    TAG,                  // "<"
    TAG_CLOSE_NO_NAME,    // "</"
    TAG_CLOSE,            // "</x"
    TAG_CLOSE_TERMINATE,  // "</x "
    TAG_OPEN,             // "<x"
    TAG_BRIEF_CLOSE,      // "<x/" or "<x /" or "<x y/" etc
    COMMENT_START1,       // "<!"
    COMMENT_START2,       // "<!-"
    COMMENT_BODY,         // "<!--"
    COMMENT_END1,         // "-"
    COMMENT_END2,         // "--"
    COMMENT_END_BANG,     // "--!"
    CDATA_START1,         // "<!["
    CDATA_START2,         // "<![C"
    CDATA_START3,         // "<![CD"
    CDATA_START4,         // "<![CDA"
    CDATA_START5,         // "<![CDAT"
    CDATA_START6,         // "<![CDATA"
    CDATA_BODY,           // "<![CDATA["
    CDATA_END1,           // "]"
    CDATA_END2,           // "]]"
    TAG_ATTRIBUTE,        // "<x "
    TAG_ATTR_NAME,        // "<x y"
    TAG_ATTR_NAME_SPACE,  // "<x y "
    TAG_ATTR_EQ,          // "<x y="
    TAG_ATTR_VAL,         // "<x y=x" value terminated by whitespace or >
    TAG_ATTR_VALDQ,       // '<x y="' value terminated by double-quote
    TAG_ATTR_VALSQ,       // "<x y='" value terminated by single-quote
    LITERAL_TAG,          // "<style " or "<iframe ", etc.
    SCRIPT_TAG,           // "<script "
    DIRECTIVE,            // "<!x"
    BOGUS_COMMENT,        // "<?foo>" or "</?foo>"
  };

  HtmlParse* html_parse_;
  State state_;
  GoogleString token_;                  // accumulates tag names and comments
  GoogleString literal_;                // accumulates raw text to pass through
  GoogleString attr_name_;              // accumulates attribute name
  GoogleString attr_value_;             // accumulates attribute value
  HtmlElement::QuoteStyle attr_quote_;  // quote used to delimit attribute
  bool has_attr_value_;                 // distinguishes <a n=> from <a n>
  HtmlElement* element_;  // current element; used to collect attributes
  int line_;
  int tag_start_line_;  // line at which we last transitioned to TAG state
  GoogleString id_;
  GoogleString literal_close_;  // specific tag go close, e.g </script>
  // The start tag of the literal element being read, as it came in.
  GoogleString literal_start_tag_;

  // Tracks HTML comment escape state within <script> elements.
  // See http://wiki.whatwg.org/wiki/CDATA_Escapes
  enum class HtmlCommentEscapeState : std::uint8_t {
    kNone,           // normal script parsing
    kInComment,      // inside <script> <!--
    kDoubleEscaped,  // inside <script> <!-- <script>
  };
  HtmlCommentEscapeState script_escape_state_;

  // Returns true if current char and buffer indicate --> is closing
  // an HTML comment escape within a script element.
  bool IsScriptHtmlCommentClosing(char c) const;

  // XML has no literal elements: in a <script>, <style> etc. of an XHTML
  // document, a comment, CDATA section or processing instruction hides what
  // looks like the end tag. This holds what ends the one we are in, or is
  // empty; literal_section_body_ is where its text starts in literal_.
  StringPiece literal_section_end_;
  size_t literal_section_body_ = 0;

  // Returns true if c, the last character of literal_, is part of such a
  // section.
  bool InLiteralSection(char c);
  // in some cases we have to drop what looks like attributes on a closing
  // tag as part of error recovery.
  bool discard_until_start_state_for_error_recovery_;
  // Set while the attributes of an end tag are read (see EvalTagClose).
  bool end_tag_with_attributes_;
  GoogleString end_tag_name_;

  ContentType content_type_;
  DocType doctype_;
  // Whether the document mode is fixed (an element, end tag or text has been
  // seen), and the mode: quirks without a leading doctype, no-quirks (or
  // limited-quirks) for a doctype DocType recognizes, unknown otherwise.
  enum class DocumentMode : std::uint8_t { kQuirks, kNoQuirks, kUnknown };
  bool document_mode_known_ = false;
  DocumentMode document_mode_ = DocumentMode::kQuirks;
  // The HTML Standard's form element pointer, as a state: set at a <form>
  // start tag outside template contents, cleared at </form>; not known after
  // a <form> or </form> inside an element whose content browsers may parse
  // as text (noscript, noembed, noframes, plaintext).
  enum class FormPointer : std::uint8_t { kUnset, kSet, kUnknown };
  FormPointer form_element_pointer_ = FormPointer::kUnset;
  // True until the first byte of the input has been handled, for a leading
  // byte order mark.
  bool document_start_ = true;

  // The end-tag watch (see WatchForHiddenEndTag()): the stack index of the
  // outermost open HTML noscript, noembed or noframes element (-1 when there
  // is none), and for each of "</noembed", "</noframes" and "</noscript" how
  // many bytes of it the input has just matched.  Kept across calls to
  // Parse(), so an end tag split between them is found.
  int watched_index_ = -1;
  size_t end_tag_matched_[3] = {0, 0, 0};
  // (stack index, kind) of the open noembed, noframes and noscript elements
  // before an end tag, outermost first.
  std::vector<std::pair<int, int>> text_elements_before_end_tag_;
  // Set when the watch finds an end tag this parser does not read as one,
  // or when this parser and browsers part at an end tag; the rest of the
  // document is then passed through.
  bool hidden_end_tag_seen_ = false;
  // Set when a token passed kMaxTokenSize; see token_limit_reached().
  bool token_limit_reached_ = false;
  // See ended_inside_markup().
  bool ended_inside_markup_ = false;
  // The name of a literal element (style, script, textarea, ...) whose end
  // tag is followed by attributes, which are being read, and that end tag
  // as it came, up to and including the byte after the name.  The element
  // closes at the '>' that ends the attributes.
  GoogleString pending_literal_close_;
  GoogleString pending_literal_close_bytes_;
  // The element's text, which goes out with its close.
  GoogleString pending_literal_text_;

  std::vector<HtmlElement*> element_stack_;
  std::vector<OpenElementInfo> open_element_info_;  // parallel to the above

  // Indicates that we have exceeded the enforced size limit on the maximum
  // number of input HTML that we can parse.
  bool size_limit_exceeded_;
  // Whether we should skip parsing of all subsequent bytes. HtmlParse calls
  // this once it has started or ended an HtmlElement.
  bool skip_parsing_;
  int64 num_bytes_parsed_;
  // Offsets in the document of the byte being lexed and of the '<' that
  // started the current tag (-1 when there is none).
  int64 current_byte_offset_ = -1;
  int64 tag_start_byte_offset_ = -1;
  int64 size_limit_;
  bool passing_through_;
  // Set by PassThroughAfterToken(); Parse() starts passing through when the
  // current token is done.
  bool pass_through_after_token_ = false;
  int64 pass_through_after_;
  // The number of SVG and MathML elements on the stack.
  int foreign_open_count_ = 0;

  HtmlLexer(const HtmlLexer&) = delete;
  HtmlLexer& operator=(const HtmlLexer&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_HTML_HTML_LEXER_H_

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

// Unit-test the html reader/writer to ensure that a few tricky
// constructs come through without corruption.

#include "pagespeed/kernel/html/html_parse.h"

#include <clocale>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "pagespeed/kernel/html/empty_html_filter.h"
#include "pagespeed/kernel/html/explicit_close_tag.h"
#include "pagespeed/kernel/html/html_element.h"
#include "pagespeed/kernel/html/html_event.h"
#include "pagespeed/kernel/html/html_filter.h"
#include "pagespeed/kernel/html/html_lexer.h"
#include "pagespeed/kernel/html/html_name.h"
#include "pagespeed/kernel/html/html_node.h"
#include "pagespeed/kernel/html/html_page_limit.h"
#include "pagespeed/kernel/html/html_writer_filter.h"
#include "test/pagespeed/kernel/base/gmock.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/base/mock_message_handler.h"
#include "test/pagespeed/kernel/html/disable_test_filter.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"
#include "test/pagespeed/kernel/html/html_testing_peer.h"

using testing::UnorderedElementsAre;

namespace net_instaweb {

class HtmlParseTest : public HtmlParseTestBase {
 protected:
  // Returns the contents wrapped in a Div.
  GoogleString Div(const StringPiece& text) {
    return StrCat("<div>", text, "</div>");
  }

  // For tag-pairs that auto-close, we expect the appearance
  // of tag2 to automatically close tag1.
  void ExpectAutoClose(const char* tag1, const char* tag2) {
    GoogleString test_case = StrCat("auto_close_", tag1, "_", tag2);
    ValidateExpected(test_case, Div(StrCat("<", tag1, ">x<", tag2, ">y")),
                     Div(StrCat("<", tag1, ">x</", tag1, "><",
                                StrCat(tag2, ">y</", tag2, ">"))));
  }

  // For 2 tags that do not have a specified auto-close relationship,
  // we expect the appearance of tag2 to nest inside tag1.
  void ExpectNoAutoClose(const char* tag1, const char* tag2) {
    GoogleString test_case = StrCat("no_auto_close_", tag1, "_", tag2);
    ValidateExpected(test_case, Div(StrCat("<", tag1, ">x<", tag2, ">y")),
                     Div(StrCat("<", tag1, ">x<", tag2, ">y</",
                                StrCat(tag2, "></", tag1, ">"))));
  }

  bool AddBody() const override { return true; }

  // Sends the input through the HtmlParse filter chain, flushing
  // at flush_index.  Leaves resulting output in output_buffer_.
  void ParseWithFlush(StringPiece input, int flush_index) {
    GoogleString this_id = absl::StrFormat("http://test.com/%d", flush_index);
    output_buffer_.clear();
    html_parse_.StartParse(this_id);
    html_parse_.ParseText(input.substr(0, flush_index));
    html_parse_.Flush();
    html_parse_.ParseText(input.substr(flush_index));
    html_parse_.FinishParse();
  }
};

class HtmlParseTestNoBody : public HtmlParseTestBase {
  bool AddBody() const override { return false; }
};

TEST_F(HtmlParseTest, AvoidFalseXmlComment) {
  ValidateNoChanges("avoid_false_xml_comment",
                    "<script type=\"text/javascript\">\n"
                    "// <!-- this looks like a comment but is not\n"
                    "</script>");
}

// Browsers end a comment on "<!-->", "<!--->" and "--!>" as well as on "-->",
// and so does the parser. The writer writes each of these as a comment that
// ends in "-->", which every parser reads the same way.
TEST_F(HtmlParseTest, CommentEndsWhereBrowsersEndIt) {
  ValidateExpected("empty_comment", "<!-->a<b>c</b>-->", "<!---->a<b>c</b>-->");
  ValidateExpected("empty_comment_dash", "<!--->a<b>c</b>-->",
                   "<!---->a<b>c</b>-->");
  ValidateExpected("comment_end_bang", "<!--x--!>a<b>c</b>-->",
                   "<!--x-->a<b>c</b>-->");
  // "--!" not followed by ">" is part of the comment, as is a ">" that does
  // not directly follow "<!--" or "<!---".
  ValidateNoChanges("bang_inside", "<!--x--!y-->");
  ValidateNoChanges("bang_then_end", "<!--x--!-->");
  ValidateNoChanges("gt_inside", "<!-- > -->");
  ValidateNoChanges("dash_gt_inside", "<!--x->-->");
}

TEST_F(HtmlParseTest, RetainBogusEndTag) {
  ValidateNoChanges(
      "bogus_end_tag",
      "<script language=\"JavaScript\" type=\"text/javascript\">\n"
      "<!--\n"
      "var s = \"</retain_bogus_end_tag>\";\n"
      "// -->\n"
      "</script>");
}

// Cross-ported from pagespeed-optimizer (We-Amp/pagespeed-optimizer)
// html_parse_test.cc; these exercise the HTML-comment escape states inside
// <script> that HtmlLexer tracks with HtmlCommentEscapeState.
TEST_F(HtmlParseTest, ScriptWithCommentEscaping) {
  // Script with <!-- ... //--> pattern and nested < > characters.
  ValidateNoChanges("script_with_comment_escaping",
                    "<script type=\"text/javascript\">\n"
                    "<!--\n"
                    "if (a < b && c > d) { alert('test'); }\n"
                    "// -->\n"
                    "</script>");
}

TEST_F(HtmlParseTest, ScriptCommentEscapedWrite) {
  // A script wrapped in <!-- ... -->; --> must exit the comment escape so
  // that the following </script> closes the element.
  ValidateNoChanges("script_comment_escaped_write",
                    "<script><!--\n"
                    "document.write('<div>');\n"
                    "--></script>");
}

TEST_F(HtmlParseTest, ScriptWithNestedHtmlComment) {
  // Script containing <!-- and --> comment delimiters with a split
  // '</' + 'script>' that must not close the element.
  ValidateNoChanges("script_with_nested_html_comment",
                    "<script><!--\n"
                    "var x = '</' + 'script>';\n"
                    "//--></script>");
}

// Cross-ported from pagespeed-optimizer's EofInScript: EOF while inside a
// script tag emits the remaining content and implicitly closes the element
// without inserting a </script> into the output.
TEST_F(HtmlParseTest, EofInScript) {
  ValidateNoChanges("eof_in_script", "<script>var x = 1;");
}

TEST_F(HtmlParseTest, AmpersandInHref) {
  // Note that we will escape the "&" in the href.
  ValidateNoChanges(
      "ampersand_in_href",
      "<a href=\"http://myhost.com/path?arg1=val1&arg2=val2\">Hello</a>");
}

TEST_F(HtmlParseTest, BooleanSpaceCloseInTag) {
  ValidateExpected("bool_space_close", "<a b >foo</a>", "<a b>foo</a>");
  ValidateNoChanges("bool_close", "<a b>foo</a>");
  ValidateExpected("space_close_sq", "<a b='c' >foo</a>", "<a b='c'>foo</a>");
  ValidateExpected("space_close_dq", "<a b=\"c\" >foo</a>",
                   "<a b=\"c\">foo</a>");
  ValidateExpected("space_close_nq", "<a b=c >foo</a>", "<a b=c>foo</a>");
  // Distilled from http://www.gougou.com/
  // Unclear exactly what we should do here, maybe leave it as it was without
  // the space?
  ValidateExpected("allow_semicolon", "<a onclick='return m(this)'; >foo</a>",
                   "<a onclick='return m(this)' ;>foo</a>");
}

TEST_F(HtmlParseTest, EmbeddedNuls) {
  const char kHtml[] = "<script att\0r></script>";
  // Note: STATIC_STRLEN won't stop at embedded null.
  ValidateNoChanges("inner_mess", GoogleString(kHtml, STATIC_STRLEN(kHtml)));

  const char kHtml2[] = "<script\0y></script>";
  // Note: STATIC_STRLEN won't stop at embedded null.
  ValidateNoChanges("inner_mess2", GoogleString(kHtml2, STATIC_STRLEN(kHtml2)));
}

class AttrValuesSaverFilter : public EmptyHtmlFilter {
 public:
  AttrValuesSaverFilter() {}

  void StartElement(HtmlElement* element) override {
    const HtmlElement::AttributeList& attrs = element->attributes();
    for (const auto& attr : attrs) {
      const char* value = attr.DecodedValueOrNull();
      if (attr.decoding_error()) {
        value_ += "<ERROR>";
      } else if (value == nullptr) {
        value_ += "(null)";
      } else {
        value_ += value;
      }
    }
  }

  const GoogleString& value() { return value_; }
  const char* Name() const override { return "attr_saver"; }

 private:
  GoogleString value_;

  AttrValuesSaverFilter(const AttrValuesSaverFilter&) = delete;
  AttrValuesSaverFilter& operator=(const AttrValuesSaverFilter&) = delete;
};

TEST_F(HtmlParseTest, EscapedSingleQuote) {
  AttrValuesSaverFilter attr_saver;
  html_parse_.AddFilter(&attr_saver);
  Parse("escaped_single_quote", "<img src='my&#39;single_quoted_image.jpg'/>");
  EXPECT_EQ("my'single_quoted_image.jpg", attr_saver.value());
}

TEST_F(HtmlParseTest, AttrDecodeError) {
  AttrValuesSaverFilter attr_saver;
  html_parse_.AddFilter(&attr_saver);
  Parse("attr_not_decodable", "<img src='muñecos'/>");
  EXPECT_EQ("<ERROR>", attr_saver.value());
}

// Removes link elements, and the tags (not the content) of span elements.
class RemoveLinksAndSpanTagsFilter : public EmptyHtmlFilter {
 public:
  explicit RemoveLinksAndSpanTagsFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kLink) {
      html_parse_->DeleteNode(element);
    }
  }
  void EndElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kSpan) {
      html_parse_->DeleteSavingChildren(element);
    }
  }
  const char* Name() const override { return "RemoveLinksAndSpanTags"; }

 private:
  HtmlParse* html_parse_;
};

// Removes the tags of em elements when it sees their start.
class RemoveEmTagsAtStartFilter : public EmptyHtmlFilter {
 public:
  explicit RemoveEmTagsAtStartFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kEm) {
      html_parse_->DeleteSavingChildren(element);
    }
  }
  const char* Name() const override { return "RemoveEmTagsAtStart"; }

 private:
  HtmlParse* html_parse_;
};

// Moves img elements into the first div.
class MoveImagesIntoDivFilter : public EmptyHtmlFilter {
 public:
  explicit MoveImagesIntoDivFilter(HtmlParse* html_parse)
      : html_parse_(html_parse), div_(nullptr) {}

  void StartDocument() override { div_ = nullptr; }
  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kDiv && div_ == nullptr) {
      div_ = element;
    }
  }
  void EndElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kImg && div_ != nullptr) {
      html_parse_->MoveCurrentInto(div_);
    }
  }
  const char* Name() const override { return "MoveImagesIntoDiv"; }

 private:
  HtmlParse* html_parse_;
  HtmlElement* div_;
};

TEST_F(HtmlParseTest, TextStaysTextAfterTagsRemovedAtStart) {
  RemoveEmTagsAtStartFilter filter(&html_parse_);
  html_parse_.AddFilter(&filter);
  ValidateExpected("removed_em_tags", "<em>a<</em>b>c", "a<<!---->b>c");
  ValidateExpected("removed_em_tags_unclosed_child", "<em><i>a<</em>b>c",
                   "<i>a<<!---->b>c");
}

TEST_F(HtmlParseTest, TextStaysTextAfterMovedNode) {
  // Text that a moved element separated in the input stays text.
  MoveImagesIntoDivFilter filter(&html_parse_);
  html_parse_.AddFilter(&filter);
  ValidateExpected("moved_img", "<div></div>a<<img>b>c",
                   "<div><img></div>a<<!---->b>c");
}

TEST_F(HtmlParseTest, TextStaysTextAfterRemovedNode) {
  // Text that a removed element, or removed tags, separated in the input
  // stays text in the output: an empty comment keeps a '<' before the
  // removed part apart from the text after it.
  RemoveLinksAndSpanTagsFilter filter(&html_parse_);
  html_parse_.AddFilter(&filter);
  ValidateExpected("removed_link", "a<<link>b>c</b>", "a<<!---->b>c</b>");
  ValidateExpected("removed_link_end_tag", "a<<link>/p>c", "a<<!---->/p>c");
  ValidateExpected("removed_span_tags", "a<<span>b</span>>c", "a<<!---->b>c");
  ValidateExpected("removed_span_tags_last_child", "<span>a<</span>b>c",
                   "a<<!---->b>c");
  // An element closed without an end tag writes nothing after the text.
  ValidateExpected("removed_span_tags_unclosed_child", "<span><i>a<</span>b>c",
                   "<i>a<<!---->b>c");
  // Without a '<' before it, a removed element leaves nothing behind.
  ValidateExpected("removed_link_plain", "a<link>b", "ab");

  // Likewise when the '<' was written in an earlier flush window.
  const char kInput[] = "<div>a<<link>b>c</b></div>";
  for (int i = 1; i < static_cast<int>(STATIC_STRLEN(kInput)); ++i) {
    ParseWithFlush(kInput, i);
    EXPECT_EQ(GoogleString::npos, output_buffer_.find("a<b"))
        << "flush at " << i << ": " << output_buffer_;
  }
}

TEST_F(HtmlParseTest, NulInAttrValue) {
  // An attribute value with a NUL in it is written whole, with U+FFFD in
  // place of the NUL, which is how an HTML tokenizer reads it.
  const char kHtml[] = "<div title=\"a\0b\" lang='c\0d' id=e\0f\0></div>";
  // Note: STATIC_STRLEN won't stop at embedded null.
  ValidateExpected("nul_in_attr_value",
                   GoogleString(kHtml, STATIC_STRLEN(kHtml)),
                   "<div title=\"a&#65533;b\" lang='c&#65533;d'"
                   " id=e&#65533;f&#65533;></div>");
  // An unquoted value that is only a NUL is not written as empty.
  const char kUnquoted[] = "<b title=\0 lang=\"en\">b</b>";
  ValidateExpected("nul_unquoted_attr_value",
                   GoogleString(kUnquoted, STATIC_STRLEN(kUnquoted)),
                   "<b title=&#65533; lang=\"en\">b</b>");
  // A numeric reference to 0 is written as it is.
  ValidateNoChanges("numeric_nul_in_attr_value",
                    "<div title=\"a&#0;b\"></div>");

  // Neither has a decoded value.
  AttrValuesSaverFilter attr_saver;
  html_parse_.AddFilter(&attr_saver);
  const char kImg[] = "<img src='a.png\0.gif' alt='a&#0;b' title='ok'/>";
  Parse("nul_attr_not_decodable", GoogleString(kImg, STATIC_STRLEN(kImg)));
  EXPECT_EQ("<ERROR><ERROR>ok", attr_saver.value());
}

TEST_F(HtmlParseTest, BooleanAttribute) {
  // A valueless (boolean) attribute must reach AddEscapedAttribute as a
  // piece whose data() is nullptr: constructing a StringPiece from a null
  // const char* is undefined behavior when StringPiece is backed by
  // std::string_view, and Attribute::CopyValue uses data() == nullptr to
  // distinguish <tag attr> from <tag attr=>.  Round-tripping unchanged
  // pins that CopyValue branch: the writer only omits "=" when
  // escaped_value() is nullptr.
  ValidateNoChanges("bool_attr", "<input disabled>");
  ValidateNoChanges("bool_attr_multi", "<input disabled required readonly>");
  ValidateNoChanges("bool_attr_mixed",
                    "<input type=\"text\" disabled name=\"q\" required>");
  // The writer normalizes brief-close to " />"; the valueless attribute
  // still round-trips without an added "=".
  ValidateExpected("bool_attr_brief_close", "<input disabled/>",
                   "<input disabled />");

  // An empty unquoted value at the end of a tag round-trips unchanged.
  ValidateNoChanges("empty_unquoted_value_last", "<input name=q disabled=>");

  // DecodedValueOrNull() must be null for the valueless attribute (the
  // CopyValue data()==nullptr branch), and empty-but-non-null for
  // <tag attr=>, so only the former contributes "(null)" here.
  AttrValuesSaverFilter attr_saver;
  html_parse_.AddFilter(&attr_saver);
  Parse("bool_attr_value", "<input disabled><input disabled=>");
  EXPECT_EQ("(null)", attr_saver.value());
}

TEST_F(HtmlParseTest, UnclosedQuote) {
  // In this test, the system automatically closes the 'a' tag, which
  // didn't really get closed in the input text.  The exact syntax
  // of the expected results not critical, as long as the parser recovers
  // and does not crash.
  //
  // TODO(jmarantz): test error reporting.
  ValidateNoChanges(
      "unclosed_quote",
      "<div>\n"
      "  <a href=\"http://myhost.com/path?arg1=val1&arg2=val2>Hello</a>\n"
      "</div>\n"
      "<p>next token</p>"
      "</body></html>\n"
      "\"></a></div>");
}

TEST_F(HtmlParseTest, NestedDivInBr) {
  ValidateNoChanges("nested_div_in_br", "<br><div>hello</div></br>");
}

TEST_F(HtmlParseTest, HighBitBytesInTagSyntax) {
  // Bytes with the high bit set used to reach isalpha()/isalnum() as
  // negative char values, which is undefined behavior (the lexer processes
  // arbitrary bytes).  A high-bit byte is not a legal tag-first char, so
  // "<\xe9" is passed through as literal text; inside a tag name it is
  // accepted as an i18n character.
  ValidateNoChanges("high_bit_tag_first_char", "<\xe9lement>x</\xe9lement>");
  ValidateNoChanges("high_bit_tag_char", "<a\xe9>x</a\xe9>");
}

TEST_F(HtmlParseTest, ShortLiteralTagContent) {
  // Regression test: when the accumulated literal content is shorter than
  // the literal close string (e.g. "</style>"), EvalLiteralTag must not
  // underflow its size computation when a '>' arrives.
  ValidateNoChanges("short_literal_style", "<style>>x</style>");
  ValidateNoChanges("short_literal_iframe", "<iframe>></iframe>");
}

// Regression filter for a null-deref in HtmlParse::InsertNodeAfterCurrent:
// when the current event carries no node (e.g. StartDocument), GetNode()
// returns nullptr and must not be dereferenced while finding a parent.
class InsertAfterStartDocumentFilter : public EmptyHtmlFilter {
 public:
  explicit InsertAfterStartDocumentFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void StartDocument() override {
    HtmlCharactersNode* node = html_parse_->NewCharactersNode(nullptr, "x");
    html_parse_->InsertNodeAfterCurrent(node);
  }

  const char* Name() const override { return "insert_after_start_document"; }

 private:
  HtmlParse* html_parse_;

  InsertAfterStartDocumentFilter(const InsertAfterStartDocumentFilter&) =
      delete;
  InsertAfterStartDocumentFilter& operator=(
      const InsertAfterStartDocumentFilter&) = delete;
};

TEST_F(HtmlParseTest, InsertNodeAfterCurrentAtStartDocument) {
  InsertAfterStartDocumentFilter inserter(&html_parse_);
  html_parse_.AddFilter(&inserter);
  Parse("insert_after_start_document", "y");
  // The node inserted after the (node-less) StartDocument event gets a null
  // parent and is emitted before the parsed content.
  EXPECT_EQ("x<html><body>\ny</body></html>\n", output_buffer_);
}

TEST_F(HtmlParseTest, LogRewriteTimingWithoutTimer) {
  // Enabling rewrite-timing logging without installing a Timer used to
  // dereference the null timer_ in StartParse and ShowProgress.
  html_parse_.set_log_rewrite_timing(true);
  ValidateNoChanges("log_rewrite_timing_no_timer", "<p>x</p>");
}

// bug 2465145 - Sequential defaulted attribute tags lost
TEST_F(HtmlParseTest, SequentialDefaultedTagsLost) {
  // This test cannot work with libxml, but since we use our own
  // parser we can make it work.  See
  // https://bugzilla.gnome.org/show_bug.cgi?id=611655
  ValidateNoChanges(
      "sequential_defaulted_attribute_tags_lost",
      "<select>\n"
      "  <option value=\"&amp;cat=244\">Other option</option>\n"
      "  <option value selected style=\"color: #ccc;\">Default option"
      "</option>\n"
      "</select>");

  // Illegal attribute "http://www.yahoo.com", per HTML5, is two attributes:
  // http: and "yahoo.com", with the slashes going into the ether.
  // (This is also how Chrome and Firefox parse it.)
  ValidateExpected("yahoo",
                   "<a href=\"#\" http://www.yahoo.com class=\"a b\">yahoo</a>",
                   "<a href=\"#\" http: www.yahoo.com class=\"a b\">yahoo</a>");

  // Here's another interesting thing from the bug testcase.
  // Specifying a literal "&" without a recognized sequence
  // following it gets parsed correctly by libxml2, and then
  // re-encoded by our writer as &amp;.  That's fine; let's
  // make sure that doesn't change.
  ValidateNoChanges("amp_cat", "<option value=\"&cat=244\">other</option>");
}

// bug 2465201 : some html constructs do not need ';' termination.
// Fixed by providing own lexer.
TEST_F(HtmlParseTest, UnterminatedTokens) {
  // the termination semicolons should be added in the output.
  ValidateNoChanges("unterminated_tokens",
                    "<p>Look at the non breaking space: \"&nbsp\"</p>");
}

// bug 2467040 : keep ampersands and quotes encoded
TEST_F(HtmlParseTest, EncodeAmpersandsAndQuotes) {
  ValidateNoChanges(
      "ampersands_in_text",
      "<p>This should be a string '&amp;amp;' not a single ampersand.</p>");
  ValidateNoChanges("ampersands_in_values",
                    "<img alt=\"This should be a string '&amp;amp;' "
                    "not a single ampersand.\"/>");
  ValidateNoChanges(
      "quotes",
      "<p>Clicking <a href=\"javascript: alert(&quot;Alert works!&quot;);\">"
      "here</a> should pop up an alert box.</p>");
}

// bug 2508334 : encoding unicode in general
TEST_F(HtmlParseTest, EncodeUnicode) {
  ValidateNoChanges("unicode_in_text",
                    "<p>Non-breaking space: '&nbsp;'</p>\n"
                    "<p>Alpha: '&alpha;'</p>\n"
                    "<p>Unicode #54321: '&#54321;'</p>\n");
}

TEST_F(HtmlParseTest, ImplicitExplicitClose) {
  // The lexer/printer preserves the input syntax, making it easier
  // to diff inputs & outputs.
  //
  // TODO(jmarantz): But we can have a rewrite pass that eliminates
  // the superfluous "/>".
  ValidateNoChanges("one_brief_one_implicit_input",
                    "<input type=\"text\" name=\"username\">"
                    "<input type=\"password\" name=\"password\"/>");
}

TEST_F(HtmlParseTest, OpenBracketAfterQuote) {
  // Note: even though it looks like two input elements, in practice
  // it's parsed as one.
  const char input[] =
      "<input type=\"text\" name=\"username\""
      "<input type=\"password\" name=\"password\"/>";
  const char expected[] =
      "<input type=\"text\" name=\"username\""
      " <input type=\"password\" name=\"password\"/>";
  // Extra space 'between' attributes'
  ValidateExpected("open_bracket_after_quote", input, expected);
}

TEST_F(HtmlParseTest, OpenBracketUnquoted) {
  // '<' after unquoted attr value.
  // This is just a malformed attribute name, not a start of a new tag.
  const char input[] =
      "<input type=\"text\" name=username"
      "<input type=\"password\" name=\"password\"/>";
  ValidateNoChanges("open_bracket_unquoted", input);
}

TEST_F(HtmlParseTest, OpenBracketAfterEquals) {
  // '<' after equals sign. This is actually an attribute value,
  // not a start of a new tag.
  const char input[] =
      "<input type=\"text\" name="
      "<input type=\"password\" name=\"password\"/>";
  ValidateNoChanges("open_brack_after_equals", input);
}

TEST_F(HtmlParseTest, OpenBracketAfterName) {
  // '<' after after attr name.
  const char input[] =
      "<input type=\"text\" name"
      "<input type=\"password\" name=\"password\"/>";
  ValidateNoChanges("open_brack_after_name", input);
}

class HtmlParseTestNoBodyNoHtml : public HtmlParseTestNoBody {
 protected:
  bool AddHtmlTags() const override { return false; }

  void CheckOutput(int start_index, int end_index, const GoogleString& input,
                   const GoogleString& expected_output) {
    for (int i = start_index; i < end_index; ++i) {
      SetupWriter();
      html_parse()->set_size_limit(i);
      html_parse()->StartParse("http://test.com/in.html");
      // Flush after every character.
      for (char j : input) {
        GoogleString x;
        x.push_back(j);
        html_parse()->ParseText(StringPiece(x));
        html_parse()->Flush();
      }
      html_parse()->FinishParse();
      EXPECT_EQ(expected_output, output_buffer_);
    }
  }
};

TEST_F(HtmlParseTestNoBodyNoHtml, SizeLimit) {
  static const char input[] =
      "<html>"                                                   // 6 chars
      "<input type=\"text\"/>"                                   // 20 chars
      "<script type=\"text/javascript\">alert('123');</script>"  // 53 chars
      "<!--[if IE]>...<![endif]-->"                              // 27 chars
      "<table><tr><td>blah</td></tr></table>"                    // 37 chars
      "</html>";                                                 // 7 chars
  ValidateNoChanges("no_limit", input);

  static const char output_when_break_in_html[] = "<html></html>";

  for (int i = 1; i < 150; ++i) {
    // With no flushes, the output is just <html></html>
    html_parse_.set_size_limit(i);
    ValidateExpected("break_in_input", input, output_when_break_in_html);
  }

  // Now test with flushes injected.

  CheckOutput(1, 6, input, output_when_break_in_html);

  static const char output_when_break_in_input[] =
      "<html><input type=\"text\"/></html>";
  CheckOutput(6, 26, input, output_when_break_in_input);

  static const char output_with_break_in_script_tag[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\"></script>"
      "</html>";
  CheckOutput(26, 57, input, output_with_break_in_script_tag);

  static const char output_with_break_in_script_text_or_later[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "</html>";
  CheckOutput(57, 79, input, output_with_break_in_script_text_or_later);

  static const char output_with_break_in_comment[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "<!--[if IE]>...<![endif]-->"
      "<table></table>"
      "</html>";
  CheckOutput(79, 113, input, output_with_break_in_comment);

  static const char output_with_break_in_tr[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "<!--[if IE]>...<![endif]-->"
      "<table><tr></tr></table>"
      "</html>";
  CheckOutput(113, 117, input, output_with_break_in_tr);

  static const char output_with_break_in_td[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "<!--[if IE]>...<![endif]-->"
      "<table><tr><td></td></tr></table>"
      "</html>";
  CheckOutput(117, 121, input, output_with_break_in_td);

  static const char output_with_break_in_td_text[] =
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "<!--[if IE]>...<![endif]-->"
      "<table><tr><td>blah</td></tr></table>"
      "</html>";
  CheckOutput(121, 160, input, output_with_break_in_td_text);
}

// Pathologically deep element nesting (e.g. <div> x 50,000) must not be able
// to grow the lexer's element_stack_ without bound.  Past kMaxNestingDepth the
// rest of the document is passed through as text (see HtmlPassThroughTest),
// so the output is the input.
TEST_F(HtmlParseTestNoBodyNoHtml, MaxNestingDepthGuard) {
  const int kDepth = HtmlLexer::kMaxNestingDepth;
  const int kInputDivs = kDepth + 1000;

  GoogleString input;
  for (int i = 0; i < kInputDivs; ++i) {
    input += "<div>";
  }
  for (int i = 0; i < kInputDivs; ++i) {
    input += "</div>";
  }

  Parse("deep_nesting", input);

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_EQ(input, output_buffer_);
  EXPECT_EQ(kInputDivs, CountSubstring(output_buffer_, "<div>"));
}

// A single oversized token (e.g. an unclosed comment) must not be able to
// grow the lexer's accumulation buffers without bound, even when no
// parse-size limit has been configured (size_limit_ defaults to -1).  Once
// any accumulator crosses the unconditional kMaxTokenSize ceiling (10MB in
// html_lexer.cc) the token read so far and the rest of the document are
// passed through as text, so the output is the input.
//
// kMaxTokenSize in html_lexer.cc is 10 * 1024 * 1024 (10MB).  The tests use
// kMaxTokenSize + 2 characters because the guard checks the buffer sizes
// before appending each character.
const size_t kTestMaxTokenSize = 10UL * 1024 * 1024;

TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitPassesThroughUnclosedComment) {
  GoogleString huge_comment = "<!--";
  huge_comment.append(kTestMaxTokenSize + 2, 'A');
  // Do not close the comment -- this forces token_ to grow unboundedly.

  Parse("huge_unclosed_comment", huge_comment);

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_TRUE(html_parse_.token_limit_reached());
  EXPECT_FALSE(html_parse_.size_limit_exceeded());
  EXPECT_EQ(huge_comment, output_buffer_);
}

TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitKeepsRemainingInput) {
  GoogleString input = "<div><!--";
  input.append(kTestMaxTokenSize + 1, 'A');
  // Close the comment, then add markup that must still be served.
  input += "--><div id=\"marker\">visible</div></div><p>tail";

  Parse("huge_closed_comment", input);

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_TRUE(html_parse_.token_limit_reached());
  // Nothing is dropped, and no end tag is added for the open elements.
  EXPECT_EQ(input, output_buffer_);
}

TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitPassesThroughHugeScript) {
  GoogleString input = "<html><body><script>var a = \"";
  input.append(kTestMaxTokenSize + 2, 'A');
  input += "\";</script><div id=\"marker\">visible</div></body></html>";

  Parse("huge_inline_script", input);

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_TRUE(html_parse_.token_limit_reached());
  EXPECT_EQ(input, output_buffer_);
}

// token_limit_reached() belongs to one document: the next document starts
// without it, and a document with no token past the ceiling never sets it.
TEST_F(HtmlParseTestNoBodyNoHtml, TokenLimitReachedIsResetForTheNextDocument) {
  GoogleString huge = "<p><!--";
  huge.append(kTestMaxTokenSize + 2, 'A');
  Parse("huge_comment_first", huge);
  EXPECT_TRUE(html_parse_.token_limit_reached());

  output_buffer_.clear();
  Parse("small_page_next", "<p>small</p>");
  EXPECT_FALSE(html_parse_.passing_through());
  EXPECT_FALSE(html_parse_.token_limit_reached());
  EXPECT_EQ("<p>small</p>", output_buffer_);
}

// Removes script and style elements when they end, as a strip filter does.
class RemoveScriptsAndStylesFilter : public EmptyHtmlFilter {
 public:
  explicit RemoveScriptsAndStylesFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void EndElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kScript ||
        element->keyword() == HtmlName::kStyle) {
      html_parse_->DeleteNode(element);
    }
  }
  const char* Name() const override { return "RemoveScriptsAndStyles"; }

 private:
  HtmlParse* html_parse_;
};

// Changes the type of each script it sees, as defer_javascript does.
class RetypeScriptsFilter : public EmptyHtmlFilter {
 public:
  explicit RetypeScriptsFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kScript) {
      html_parse_->AddAttribute(element, HtmlName::kType, "text/psajs");
    }
  }
  const char* Name() const override { return "RetypeScripts"; }

 private:
  HtmlParse* html_parse_;
};

// A script whose text passes the token ceiling stays an element, closed
// before its text, so a filter can still change its start tag as it does for
// the scripts before it; its text and end tag go out as they came in.
TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitHugeScriptStaysAnElement) {
  RetypeScriptsFilter filter(&html_parse_);
  html_parse_.AddFilter(&filter);
  GoogleString rest = "var a = \"";
  rest.append(kTestMaxTokenSize + 2, 'A');
  rest += "\";</script><script>b()</script></body></html>";

  Parse("huge_inline_script_filtered",
        StrCat("<html><body><script>a()</script><script>", rest));

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_EQ(StrCat("<html><body><script type=\"text/psajs\">a()</script>"
                   "<script type=\"text/psajs\">",
                   rest),
            output_buffer_);
}

// A style whose text passes the token ceiling goes out as text, start tag
// included, so a filter cannot remove or move the element apart from its
// text.
TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitHugeStyleIsNotAnElement) {
  RemoveScriptsAndStylesFilter filter(&html_parse_);
  html_parse_.AddFilter(&filter);
  const GoogleString head = "<html><head><style>p{}</style></head><body>";
  GoogleString rest = "<style media=\"all\">a{b:\"";
  rest.append(kTestMaxTokenSize + 2, 'A');
  rest += "\"}</style><p>x</p></body></html>";

  Parse("huge_inline_style_filtered", StrCat(head, rest));

  EXPECT_TRUE(html_parse_.passing_through());
  // The first style, complete, is removed; the huge one is kept whole.
  EXPECT_EQ(StrCat("<html><head></head><body>", rest), output_buffer_);
}

// A parse-size limit that the input has passed when the rest is passed
// through changes nothing: the passed-through text holds the end tags of the
// elements that were open where it began, so none are added after it.
TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitPassesThroughPastTheSizeLimit) {
  const GoogleString head = "<html><body><script>var a = \"";
  GoogleString rest(kTestMaxTokenSize + 2, 'A');
  rest += "\";</script><div id=\"marker\">visible</div></body></html>";
  // Exceeded with the second piece, inside the script.
  html_parse_.set_size_limit(head.size() + 1);
  SetupWriter();
  html_parse_.StartParse("http://test.com/huge_script_size_limit.html");
  html_parse_.ParseText(head);
  html_parse_.ParseText(rest);
  html_parse_.FinishParse();

  EXPECT_TRUE(html_parse_.size_limit_exceeded());
  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_EQ(StrCat(head, rest), output_buffer_);
}

// The same for an end tag that browsers read as the end of a noscript
// element, met in a literal element after the size limit was exceeded.
TEST_F(HtmlParseTestNoBodyNoHtml, HiddenEndTagPassesThroughPastTheSizeLimit) {
  const GoogleString head = "<html><body><noscript><style>";
  const GoogleString rest =
      "a</noscript><img id=M></style></noscript></body></html>";
  html_parse_.set_size_limit(head.size() + 1);
  SetupWriter();
  html_parse_.StartParse("http://test.com/hidden_end_tag_size_limit.html");
  html_parse_.ParseText(head);
  html_parse_.ParseText(rest);
  html_parse_.FinishParse();

  EXPECT_TRUE(html_parse_.size_limit_exceeded());
  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_EQ(StrCat(head, rest), output_buffer_);
}

// A switch to pass-through that was asked for after a start tag, when that
// start tag is the one at which the size limit stops the parse, passes
// nothing through: the rest is dropped as on any size-limit stop, and the open
// elements get their end tags.
TEST_F(HtmlParseTestNoBodyNoHtml, PassThroughAskedForAtTheSizeLimitStop) {
  // A <textarea> with a <select> open in SVG content asks for pass-through
  // after its start tag; as a literal element it does not return to the
  // start state, where the switch would happen.
  const GoogleString head = "<html><body><svg><foreignObject><select>";
  const GoogleString rest =
      "<textarea>x</textarea></select></foreignObject></svg></body></html>";
  html_parse_.set_size_limit(head.size() + 1);
  SetupWriter();
  html_parse_.StartParse("http://test.com/pass_through_asked_at_limit.html");
  html_parse_.ParseText(head);
  html_parse_.ParseText(rest);
  html_parse_.FinishParse();

  EXPECT_TRUE(html_parse_.size_limit_exceeded());
  EXPECT_FALSE(html_parse_.passing_through());
  // The page up to the <textarea> start tag, then the end tags of the six
  // elements open there (a <textarea> does not close a <select> in this
  // parser); the textarea's text and the rest are dropped.
  EXPECT_EQ(StrCat(head,
                   "<textarea></textarea></select></foreignObject>"
                   "</svg></body></html>"),
            output_buffer_);
}

TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitPassesThroughHugeAttribute) {
  GoogleString input =
      "<html><body><p>before</p><img src=\"data:image/png;base64,";
  input.append(kTestMaxTokenSize + 2, 'A');
  input += "\" alt=\"x\"><div id=\"marker\">visible</div></body></html>";

  Parse("huge_data_uri", input);

  EXPECT_TRUE(html_parse_.passing_through());
  EXPECT_TRUE(html_parse_.token_limit_reached());
  EXPECT_EQ(input, output_buffer_);
}

TEST_F(HtmlParseTestNoBodyNoHtml, TokenSizeLimitNotTriggeredUnderLimit) {
  // A comment just under the limit should parse normally.
  Parse("short_comment", "<!-- short comment --><div id=\"marker\"></div>");

  EXPECT_FALSE(html_parse_.size_limit_exceeded());
  EXPECT_NE(GoogleString::npos, output_buffer_.find("marker"));
}

TEST_F(HtmlParseTest, StrayBriefCloseAtTopLevel) {
  // "/>" outside any tag is plain character data; it must never reach the
  // brief-close path, let alone crash on an empty element stack.
  ValidateNoChanges("stray_brief_close", "a/>b");
}

TEST_F(HtmlParseTestNoBodyNoHtml, BriefCloseWithNoOpenElement) {
  // "</script/>" walks the script error-recovery path into the self-closing
  // (brief close) state *after* the script element has already been popped by
  // "</script": EmitTagBriefClose runs with nothing above the nullptr stack
  // sentinel.  PopElement() then yields nullptr, which must not be handed to
  // HtmlParse::CloseElement (null dereference).
  Parse("script_brief_close", "<script>a</script/>x");

  EXPECT_NE(GoogleString::npos, output_buffer_.find("</script>"));
  EXPECT_NE(GoogleString::npos, output_buffer_.find("x"));
}

TEST_F(HtmlParseTest, OpenBracketAfterSpace) {
  // '<' after after unquoted attr value. Here name<input is an attribute
  // name.
  const char input[] =
      "<input type=\"text\" "
      "<input type=\"password\" name=\"password\"/>";
  ValidateNoChanges("open_brack_after_name", input);
}

TEST_F(HtmlParseTest, AutoClose) {
  ExplicitCloseTag close_tags;
  html_parse_.AddFilter(&close_tags);

  // Cover the simple cases.  E.g. dd is closed by tr, but not dd.
  ExpectNoAutoClose("dd", "tr");
  ExpectAutoClose("dd", "dd");

  ExpectAutoClose("dt", "dd");
  ExpectAutoClose("dt", "dt");
  ExpectNoAutoClose("dt", "rp");

  ExpectAutoClose("li", "li");
  ExpectNoAutoClose("li", "dt");

  ExpectAutoClose("optgroup", "optgroup");
  ExpectNoAutoClose("optgroup", "rp");

  ExpectAutoClose("option", "optgroup");
  ExpectAutoClose("option", "option");
  ExpectNoAutoClose("option", "rp");

  // <p> has an outrageous number of tags that auto-close it.
  ExpectNoAutoClose("p", "tr");  // tr is not listed in the auto-closers for p.
  ExpectAutoClose("p", "address");  // first closer of 28.
  ExpectAutoClose("p", "h2");       // middle closer of 28.
  ExpectAutoClose("p", "ul");       // last closer of 28.

  // Cover the remainder of the cases.
  ExpectAutoClose("rp", "rt");
  ExpectAutoClose("rp", "rp");
  ExpectNoAutoClose("rp", "dd");

  ExpectAutoClose("rt", "rt");
  ExpectAutoClose("rt", "rp");
  ExpectNoAutoClose("rt", "dd");

  ExpectAutoClose("tbody", "tbody");
  ExpectAutoClose("tbody", "tfoot");
  ExpectNoAutoClose("tbody", "dd");

  ExpectAutoClose("td", "td");
  ExpectAutoClose("td", "th");
  ExpectNoAutoClose("td", "rt");

  ExpectAutoClose("tfoot", "tbody");
  ExpectNoAutoClose("tfoot", "dd");

  ExpectAutoClose("th", "td");
  ExpectAutoClose("th", "th");
  ExpectNoAutoClose("th", "rt");

  ExpectAutoClose("thead", "tbody");
  ExpectAutoClose("thead", "tfoot");
  ExpectNoAutoClose("thead", "dd");

  ExpectAutoClose("tr", "tr");
  ExpectNoAutoClose("tr", "td");

  // http://www.w3.org/TR/html5/the-end.html#misnested-tags:-b-i-b-i

  // TODO(jmarantz): add more tests related to formatting keywords.
}

TEST_F(HtmlParseTest, BogusComment) {
  ValidateNoChanges("what_php",
                    "<?php include('includes/_pagebottom.tpl.php'); ?>");

  ValidateNoChanges("bad break", "</\na>");
}

namespace {

class AnnotatingHtmlFilter : public EmptyHtmlFilter {
 public:
  AnnotatingHtmlFilter() : annotate_flush_(false) {}
  ~AnnotatingHtmlFilter() override {}

  void StartElement(HtmlElement* element) override {
    StrAppend(&buffer_, (buffer_.empty() ? "+" : " +"), element->name_str());

    bool first = true;
    const HtmlElement::AttributeList& attrs = element->attributes();
    for (const auto& attr : attrs) {
      StrAppend(&buffer_, (first ? ":" : ","), attr.name_str());
      const char* value = attr.DecodedValueOrNull();
      if (attr.decoding_error()) {
        StrAppend(&buffer_, "=<ERROR>");
      } else if (value != nullptr) {
        StrAppend(&buffer_, "=", attr.quote_str(), value, attr.quote_str());
      }
      first = false;
    }
  }
  void EndElement(HtmlElement* element) override {
    StrAppend(&buffer_, " -", element->name_str());
    switch (element->style()) {
      case HtmlElement::AUTO_CLOSE:
        buffer_ += "(a)";
        break;
      case HtmlElement::IMPLICIT_CLOSE:
        buffer_ += "(i)";
        break;
      case HtmlElement::EXPLICIT_CLOSE:
        buffer_ += "(e)";
        break;
      case HtmlElement::BRIEF_CLOSE:
        buffer_ += "(b)";
        break;
      case HtmlElement::UNCLOSED:
      case HtmlElement::UNCLOSED_AT_EOF:
        buffer_ += "(u)";
        break;
      case HtmlElement::INVISIBLE:
        buffer_ += "(I)";
        break;
    }
  }
  void Characters(HtmlCharactersNode* characters) override {
    StrAppend(&buffer_, (buffer_.empty() ? "'" : " '"), characters->contents(),
              "'");
  }

  const char* Name() const override { return "AnnotatingHtmlFilter"; }

  const GoogleString& buffer() const { return buffer_; }
  void Clear() { buffer_.clear(); }

  void Flush() override {
    if (annotate_flush_) {
      buffer_ += "[F]";
    }
  }

  void set_annotate_flush(bool x) { annotate_flush_ = x; }

 private:
  bool annotate_flush_;
  GoogleString buffer_;
};

}  // namespace

class HtmlAnnotationTest : public HtmlParseTestNoBody {
 protected:
  void SetUp() override {
    HtmlParseTestNoBody::SetUp();
    html_parse_.AddFilter(&annotation_);
  }

  const GoogleString& annotation() { return annotation_.buffer(); }
  void ResetAnnotation() { annotation_.Clear(); }
  bool AddHtmlTags() const override { return false; }

 protected:
  AnnotatingHtmlFilter annotation_;
};

TEST_F(HtmlAnnotationTest, CorrectTaggify) {
  // Under HTML5 rules (and recent Chrome and FF practice), something like
  // <foo</bar> makes an element named foo<, with attribute named bar.
  // (See 12.2.4.10 Tag name state).
  //
  // However, we have to be careful not to turn just anything following <
  // into an element name, since sometimes there are <'s which are
  // meant to just be less than signs.
  //
  ValidateNoChanges("no_taggify_digit", "<p>1<2</p>");
  EXPECT_EQ("+p '1<2' -p(e)", annotation());
  ResetAnnotation();

  ValidateNoChanges("no_taggify_unicode", "<p>☃<☕</p>");
  EXPECT_EQ("+p '☃<☕' -p(e)", annotation());
  ResetAnnotation();

  ValidateExpected("letter", "<p>x<y</p>",
                   "<p>x<y< p>");  // lost the / since 'p' is attr.
  EXPECT_EQ("+p 'x' +y<:p -y<(u) -p(u)", annotation());
  ResetAnnotation();

  ValidateExpected("taggify_letter+digit", "<p>x1<y2</p>", "<p>x1<y2< p>");
  EXPECT_EQ("+p 'x1' +y2<:p -y2<(u) -p(u)", annotation());
  ResetAnnotation();

  ValidateExpected("taggify_letter+unicode", "<p>x☃<y☕</p>",
                   "<p>x☃<y☕< p>");  // no / since p is attr on a y☕< element.
  EXPECT_EQ("+p 'x☃' +y☕<:p -y☕<(u) -p(u)", annotation());
  ResetAnnotation();

  ValidateNoChanges("no_taggify_digit+letter", "<p>1x<2y</p>");
  EXPECT_EQ("+p '1x<2y' -p(e)", annotation());
  ResetAnnotation();

  ValidateNoChanges("no_taggify_unicode+letter", "<p>☃x<☕y</p>");
  EXPECT_EQ("+p '☃x<☕y' -p(e)", annotation());
  ResetAnnotation();

  // Found on http://www.taobao.com/
  // Don't turn <1... -> <1...>
  ValidateNoChanges("taobao", "<a>1+1<1母婴全场加1元超值购</a>");
  EXPECT_EQ("+a '1+1<1母婴全场加1元超值购' -a(e)", annotation());
  ResetAnnotation();
}

TEST_F(HtmlAnnotationTest, WeirdAttributes) {
  // Just about everything can be an attribute
  ValidateNoChanges("weird_attr", "<a ,=\"foo\">");
  EXPECT_EQ("+a:,=\"foo\" -a(u)", annotation());
  ResetAnnotation();

  // ... even an equal sign
  ValidateNoChanges("weird_attr_equal", "<a ==\"foo\">");
  EXPECT_EQ("+a:==\"foo\" -a(u)", annotation());
  ResetAnnotation();
}

TEST_F(HtmlAnnotationTest, WeirdCloseCase) {
  // </> is nothing useful, but we preserve it as a literal.
  ValidateNoChanges("close_nothing", "</><foo>");
  EXPECT_EQ("'</>' +foo -foo(u)", annotation());
  ResetAnnotation();

  // <foo / > isn't an attempt at self-close, it just has a stray /
  // we can't represent.
  ValidateExpected("not_self_close", "<foo / >", "<foo>");
  EXPECT_EQ("+foo -foo(u)", annotation());
  ResetAnnotation();

  // <foo /> is a self-close.
  ValidateExpected("self_close", "<foo />", "<foo/>");
  EXPECT_EQ("+foo -foo(b)", annotation());
  ResetAnnotation();
}

TEST_F(HtmlAnnotationTest, UnbalancedMarkup) {
  // The second 'tr' closes the first one, and our HtmlWriter will not
  // implicitly close 'tr' because IsImplicitlyClosedTag is false, so
  // the markup is changed to add the missing tr.
  ValidateNoChanges("unbalanced_markup",
                    "<font><tr><i><font></i></font><tr></font>");

  // We use this (hopefully) self-explanatory annotation format to indicate
  // what's going on in the parse.
  EXPECT_EQ(
      "+font -font(a) +tr +i +font -font(u) -i(e) '</font>' -tr(a) +tr "
      "'</font>' -tr(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseTr) {
  ValidateNoChanges("stray_tr", "<table><tr><table></tr></table></tr></table>");

  // We use this (hopefully) self-explanatory annotation format to indicate
  // what's going on in the parse.
  // Browsers close the outer table at the inner <table> start tag (it is in
  // a row, not a cell), so the last </tr> and </table> match nothing and
  // stay text.
  EXPECT_EQ(
      "+table +tr +table '</tr>' -table(e) '</tr></table>' -tr(u) -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, IClosedByOpenTr) {
  ValidateNoChanges("unclosed_i_tag", "<tr><i>a<tr>b");
  EXPECT_EQ("+tr +i 'a' -i(a) -tr(a) +tr 'b' -tr(u)", annotation());

  // TODO(jmarantz): morlovich points out that this is nowhere near
  // how a browser will handle this stuff... For a nighmarish testcase, try:
  //     data:text/html,<table><tr><td><i>a<tr>b
  //
  // The 'a' gets rendered in italics *after* the b.
  //
  // See also:
  // http://www.whatwg.org/specs/web-apps/current-work/multipage/
  // the-end.html#unexpected-markup-in-tables
  //
  // But note that these 2 are the same and do what I expect:
  //
  // data:text/html,<table><tr><td><i>a</td></tr></table>b
  // data:text/html,<table><tr><td><i>a</table>b
  //
  // the 'a' is italicized but the 'b' is not.  If I omit the 'td'
  // then the 'b' gets italicized.  This implies I suppose that 'i' is
  // closed by td but is not closed by tr or table.  And it is indeed
  // closed by the *implicit* closing of td.

  // http://www.w3.org/TR/html5/the-end.html#misnested-tags:-b-i-b-i
}

TEST_F(HtmlAnnotationTest, INotClosedByOpenTableExplicit) {
  ValidateNoChanges("explicit_close_tr", "<i>a<table><tr></tr></table>b");
  EXPECT_EQ("+i 'a' +table +tr -tr(e) -table(e) 'b' -i(u)", annotation());
}

TEST_F(HtmlAnnotationTest, INotClosedByOpenTableImplicit) {
  ValidateNoChanges("implicit_close_tr", "<i>a<table><tr></table>b");
  EXPECT_EQ("+i 'a' +table +tr -tr(u) -table(e) 'b' -i(u)", annotation());
}

TEST_F(HtmlAnnotationTest, AClosedByBInLi) {
  ValidateNoChanges("a_closed_by_b", "<li><a href='x'></b>");
  EXPECT_EQ("+li +a:href='x' '</b>' -a(u) -li(u)", annotation());
}

TEST_F(HtmlAnnotationTest, BClosedByTd) {
  ValidateNoChanges("b_closed_by_td", "<table><tr><td><b>1</table></b>");

  // The <b> gets closed by the </td>, which is automatically closed by
  // the td, which is automatically closed by the tr, which is automatically
  // closed by the tbody, which is automatically closed by the "</table>".
  // The actual "</b>" that appears here doesn't close any open tags, so
  // its rendered as literal characters.
  //
  // TODO(jmarantz): consider adding a new event-type to represent bogus
  // tags rather than using Characters.
  EXPECT_EQ("+table +tr +td +b '1' -b(u) -td(u) -tr(u) -table(e) '</b>'",
            annotation());
}

TEST_F(HtmlAnnotationTest, BNotClosedByTable) {
  ValidateNoChanges(
      "a_closed_by_b",
      "<table><tbody><tr><b><td>hello</tr></tbody></table>World</b>");

  // We do not create the same annotation Chrome does in this case.  Opening up
  // the inspector on
  // data:text/html,<table><tbody><tr><b><td>hello</tr></tbody></table>World</b>
  // shows us (ignoring html, head, and body tags for brevity):
  //      <b></b>
  //      <table>
  //        <tbody>
  //          <tr>
  //            <td>hello</td>
  //          </td>
  //        </tbody>
  //      </table>
  //      <b>World</b>
  // For us to replicate this structure, we'd have to move the 'b' tag ahead of
  // the <table> opening tag.  To do this we would need to buffer tables until
  // they reached the end-table tag.  This does not appear to be a good
  // tradeoff as tables might be large and buffering them would impact
  // the UX for all sites, as a defense against bad markup and filters that
  // care deeply about the structure of formatting elements in illegal DOM
  // positions.
  //
  // But note that this malformed markup will in fact pass through
  // parsing & serialization with byte accuracy.
}

TEST_F(HtmlAnnotationTest, StrayCloseTrInTable) {
  ValidateNoChanges("stray_close_tr",
                    "<div><table><tbody><td>1</td></tr></tbody></table></div>");
  EXPECT_EQ(
      "+div +table +tbody +td '1' -td(e) '</tr>' -tbody(e) -table(e) "
      "-div(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseTrInTableWithUnclosedTd) {
  ValidateNoChanges("stray_close_tr_unclosed_td",
                    "<tr><table><td>1</tr></table>");
  EXPECT_EQ("+tr +table +td '1</tr>' -td(u) -table(e) -tr(u)", annotation());
  // TODO(jmarantz): the above is not quite DOM-accurate.  A 'tr' will
  // actually be synthesized around the <td>.  To solve this and
  // maintain byte accuracy we must synthesize an HtmlElement whose
  // opening-tag is invisible, and create a map that requires <td>
  // elements to be enclosed in <tr> etc.  See, in Chrome,
  // data:text/html,<tr><table><td>1</tr></table>
}

// An end tag inside a <template> never closes an element outside it: the
// browser parses the template contents as a separate fragment, so a stray
// end tag there is ignored.  The parser keeps it as literal text, so the
// bytes are unchanged and the template stays open.
TEST_F(HtmlAnnotationTest, StrayCloseDivInTemplate) {
  ValidateNoChanges("stray_close_div_in_template",
                    "<div><template><p>x</div>y</p></template></div>");
  EXPECT_EQ("+div +template +p 'x</div>y' -p(e) -template(e) -div(e)",
            annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseLiInTemplate) {
  ValidateNoChanges("stray_close_li_in_template",
                    "<ul><li><template><span>a</li>b</span></template></li>"
                    "</ul>");
  EXPECT_EQ(
      "+ul +li +template +span 'a</li>b' -span(e) -template(e) -li(e) "
      "-ul(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseSpanInTemplate) {
  ValidateNoChanges("stray_close_span_in_template",
                    "<span><template>a</span>b</template>c</span>");
  EXPECT_EQ("+span +template 'a</span>b' -template(e) 'c' -span(e)",
            annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseBInTemplate) {
  ValidateNoChanges("stray_close_b_in_template",
                    "<b><template><i>a</b>b</i></template>c</b>");
  EXPECT_EQ("+b +template +i 'a</b>b' -i(e) -template(e) 'c' -b(e)",
            annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseBodyInTemplate) {
  ValidateNoChanges("stray_close_body_in_template",
                    "<html><body><template>a</body></html>b</template>c"
                    "</body></html>");
  EXPECT_EQ(
      "+html +body +template 'a</body></html>b' -template(e) 'c' -body(e) "
      "-html(e)",
      annotation());
}

// An unclosed template runs to the end of the document, as in a browser.
TEST_F(HtmlAnnotationTest, UnclosedTemplateToEof) {
  ValidateNoChanges("unclosed_template_to_eof",
                    "<div><template><p>a</div><p>b</body>");
  EXPECT_EQ(
      "+div +template +p 'a</div>' -p(a) +p 'b</body>' -p(u) -template(u) "
      "-div(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, TemplateClosesOpenChildren) {
  ValidateNoChanges("template_closes_open_children",
                    "<template><div></template>a");
  EXPECT_EQ("+template +div -div(u) -template(e) 'a'", annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseInUpperCaseTemplate) {
  ValidateNoChanges("stray_close_in_upper_case_template",
                    "<DIV><TEMPLATE>a</DIV>b</TEMPLATE>c</DIV>");
  EXPECT_EQ("+DIV +TEMPLATE 'a</DIV>b' -TEMPLATE(e) 'c' -DIV(e)", annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseTdInTemplateInTable) {
  ValidateNoChanges("stray_close_td_in_template_in_table",
                    "<table><tr><td><template>x</td>y</template>");
  EXPECT_EQ(
      "+table +tr +td +template 'x</td>y' -template(e) -td(u) -tr(u) "
      "-table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, NestedTemplates) {
  ValidateNoChanges("nested_templates",
                    "<div><template>a<template>b</div>c</template>"
                    "d</div>e</template>f</div>");
  EXPECT_EQ(
      "+div +template 'a' +template 'b</div>c' -template(e) 'd</div>e' "
      "-template(e) 'f' -div(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, StrayCloseInDeclarativeShadowRoot) {
  ValidateNoChanges(
      "stray_close_in_shadow_root",
      "<div id=host><template shadowrootmode=\"open\"><style>p{}</style>"
      "<p>x</div></template>y</div>");
  EXPECT_EQ(
      "+div:id=host +template:shadowrootmode=\"open\" +style 'p{}' -style(e) "
      "+p 'x</div>' -p(u) -template(e) 'y' -div(e)",
      annotation());
}

// In a template's content, a cell end tag closes the open cell past SVG
// content, as in a browser, so a later </template> ends only the inner
// template and what follows stays in the outer one.
TEST_F(HtmlAnnotationTest, CellEndInTemplatePastForeignObject) {
  ValidateNoChanges("cell_end_in_template_past_foreign_object",
                    "<template><td><svg><foreignObject><div><svg></td>"
                    "<template><div></template><base href=\"x\">");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+template +td +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(e) '<template><div></template><base "
      "href=\"x\">' -template(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CellEndInTemplateRowPastForeignObject) {
  ValidateNoChanges("cell_end_in_template_row_past_foreign_object",
                    "<template><tr><td><svg><foreignObject><div></td>"
                    "<td>y</td></tr></template>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+template +tr +td +svg +foreignObject +div -div(u) -foreignObject(u) "
      "-svg(u) -td(e) '<td>y</td></tr></template>' -tr(u) -template(u)",
      annotation());
}

// Under another element in a template's content browsers drop a cell's start
// tag, so its end tag is text, as before.
TEST_F(HtmlAnnotationTest, CellEndUnderDivInTemplatePastForeignObject) {
  ValidateNoChanges("cell_end_under_div_in_template_past_foreign_object",
                    "<template><div><td><svg><foreignObject><div></td>x");
  EXPECT_EQ(
      "+template +div +td +svg +foreignObject +div '</td>x' -div(u) "
      "-foreignObject(u) -svg(u) -td(u) -div(u) -template(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CellEndInTablePastForeignObject) {
  ValidateNoChanges("cell_end_in_table_past_foreign_object",
                    "<table><tr><td><svg><foreignObject><div></td><td>y</td>"
                    "</tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +div -div(u) -foreignObject(u) "
      "-svg(u) -td(e) '<td>y</td></tr></table>' -tr(u) -table(u)",
      annotation());
}

// A row end tag with the row's start tag omitted finds no row, and SVG
// content stays open.
TEST_F(HtmlAnnotationTest, RowEndWithOmittedRowInTablePastForeignObject) {
  ValidateNoChanges("row_end_omitted_row_past_foreign_object",
                    "<table><td><svg><foreignObject><div><svg></tr>"
                    "<template><base href=\"x\">");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +td +svg +foreignObject +div +svg '</tr><template><base "
      "href=\"x\">' -svg(u) -div(u) -foreignObject(u) -svg(u) -td(u) "
      "-table(u)",
      annotation());
}

// Outside a table or template a browser drops a cell's start tag, so its end
// tag is handled as before.
TEST_F(HtmlAnnotationTest, CellEndOutsideTablePastForeignObject) {
  ValidateNoChanges("cell_end_outside_table_past_foreign_object",
                    "<td><svg><foreignObject><div></td>x");
  EXPECT_EQ(
      "+td +svg +foreignObject +div '</td>x' -div(u) -foreignObject(u) "
      "-svg(u) -td(u)",
      annotation());
}

// Inside SVG or MathML HTML content is parsed "in body", where browsers drop
// a cell start tag, also in a template: the cell end tag is text, and what
// follows stays SVG content.
TEST_F(HtmlAnnotationTest, CellUnderForeignObjectInTemplateIsNotACell) {
  ValidateNoChanges("cell_under_foreign_object_in_template",
                    "<template><svg><foreignObject><td><svg><foreignObject>"
                    "<svg><g></td><style><img src=x></style>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+template +svg +foreignObject +td "
      "'<svg><foreignObject><svg><g></td><style><img src=x></style>' -td(u) "
      "-foreignObject(u) -svg(u) -template(u)",
      annotation());
}

// Browsers read attributes after an end tag's name and ignore them: the end
// tag ends the element, and its bytes are kept as they were.
TEST_F(HtmlAnnotationTest, EndTagWithAttributes) {
  ValidateNoChanges("end_tag_with_attributes",
                    "<p>a</p <base href=\"x\">b<p>c</p title=\">\">d"
                    "<p>e</p/>f");
  EXPECT_EQ(
      "+p 'a' -p(u) '</p <base href=\"x\">b' +p 'c' -p(u) "
      "'</p title=\">\">d' +p 'e' -p(u) '</p/>f'",
      annotation());
}

// An end tag with attributes that matches no open element is text, as before.
TEST_F(HtmlAnnotationTest, UnmatchedEndTagWithAttributes) {
  ValidateNoChanges("unmatched_end_tag_with_attributes", "<div>a</q x>b</div>");
  EXPECT_EQ("+div 'a</q x>b' -div(e)", annotation());
}

// After its first letter a tag name runs to whitespace, '/' or '>'.
TEST_F(HtmlAnnotationTest, TagNameCharacters) {
  ValidateNoChanges("tag_name_characters",
                    "<a& <base href=\"x\">t</a&><b.c>u</b.c><d\"e>v");
  EXPECT_EQ(
      "+a&:<base,href=\"x\" 't' -a&(e) +b.c 'u' -b.c(e) +d\"e 'v' "
      "-d\"e(u)",
      annotation());
}

// After "</", anything but an ASCII letter or '>' starts a bogus comment,
// which ends at the first '>' whatever quotes are in it.
TEST_F(HtmlAnnotationTest, EndTagOpenWithoutALetterIsABogusComment) {
  ValidateNoChanges("bogus_comment_end_tags",
                    "</1 a='><!--'><base href=\"x\">-->"
                    "</1 a='><template>'><base href=\"x\"></template>"
                    "<p>a</1/>b</-x>c</\xe9x>d</p>");
  EXPECT_EQ(
      "'</1 a='>' '</1 a='>' +template ''>' +base:href=\"x\" -base(i) "
      "-template(e) +p 'a</1/>b</-x>c</\xE9x>d' -p(e)",
      annotation());
}

// After "<!", anything but a comment, a directive or a CDATA section starts a
// bogus comment that ends at the first '>', as in browsers. An IE
// downlevel-revealed conditional is one too, and what follows it is markup.
TEST_F(HtmlAnnotationTest, MarkupDeclarationMismatchIsABogusComment) {
  ValidateNoChanges("markup_declaration_bogus_comments",
                    "<!<base href=\"x\">a<! <base href=\"x\">b"
                    "<!-<base href=\"x\">c<![<base href=\"x\">d"
                    "<!-x<base href=\"x\">e<![C<base href=\"x\">f"
                    "<![CDATA<base href=\"x\">g<!>h"
                    "<![if !IE]><p>i</p><![endif]>");
  EXPECT_EQ(
      "'<!<base href=\"x\">a<! <base href=\"x\">b<!-<base href=\"x\">c"
      "<![<base href=\"x\">d<!-x<base href=\"x\">e<![C<base href=\"x\">f"
      "<![CDATA<base href=\"x\">g<!>h<![if !IE]>' +p 'i' -p(e) '<![endif]>'",
      annotation());
}

// "]]>" ends a CDATA section also after more ']' characters, which are part
// of it, as in browsers.
TEST_F(HtmlAnnotationTest, CdataSectionEndAfterMoreBrackets) {
  ValidateNoChanges(
      "cdata_end_brackets",
      "<svg><![CDATA[x]]]></svg><base href=\"x\">"
      "<svg><![CDATA[]]]></svg>]]><title><base href=\"y\"></title>"
      "<svg><![CDATA[a]]]]>b</svg>");
  EXPECT_EQ(
      "+svg -svg(e) +base:href=\"x\" -base(i) +svg -svg(e) ']]>' +title "
      "'<base href=\"y\">' -title(e) +svg 'b' -svg(e)",
      annotation());
}

// Past SVG inside a template, an end tag still stops at the template.
TEST_F(HtmlAnnotationTest, StrayCloseTableInTemplatePastSvg) {
  ValidateNoChanges("stray_close_table_in_template_past_svg",
                    "<table><template><svg></table></svg></template></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +template +svg '</table></svg></template></table>' "
      "-svg(u) -template(u) -table(u)",
      annotation());
}

// </template> closes the nearest open template even from an HTML element
// inside an SVG or MathML integration point, as browsers do.
TEST_F(HtmlAnnotationTest, CloseTemplateFromForeignObject) {
  ValidateNoChanges("close_template_from_foreign_object",
                    "<template><svg><foreignObject><div></template>after");
  EXPECT_EQ(
      "+template +svg +foreignObject +div -div(u) -foreignObject(u) -svg(u) "
      "-template(e) 'after'",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTemplateFromForeignObjectPastSpecial) {
  ValidateNoChanges("close_template_from_foreign_object_past_special",
                    "<template><div><svg><foreignObject><p></template>after");
  EXPECT_EQ(
      "+template +div +svg +foreignObject +p -p(u) -foreignObject(u) -svg(u) "
      "-div(u) -template(e) 'after'",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTemplateFromMathTextIntegrationPoint) {
  ValidateNoChanges("close_template_from_math_text_integration_point",
                    "<template><math><mi><p></template>after");
  EXPECT_EQ("+template +math +mi +p -p(u) -mi(u) -math(u) -template(e) 'after'",
            annotation());
}

TEST_F(HtmlAnnotationTest, CloseTemplateFromHtmlAnnotationXml) {
  ValidateNoChanges("close_template_from_html_annotation_xml",
                    "<template><math><annotation-xml encoding=\"text/html\">"
                    "<div></template>after");
  EXPECT_EQ(
      "+template +math +annotation-xml:encoding=\"text/html\" +div -div(u) "
      "-annotation-xml(u) -math(u) -template(e) 'after'",
      annotation());
}

// A template inside foreignObject closes first; the next </template> then
// closes the outer one.
TEST_F(HtmlAnnotationTest, NestedTemplateInForeignObject) {
  ValidateNoChanges("nested_template_in_foreign_object",
                    "<template><svg><foreignObject><template><div></template>a"
                    "</template>b");
  EXPECT_EQ(
      "+template +svg +foreignObject +template +div -div(u) -template(e) 'a' "
      "-foreignObject(u) -svg(u) -template(e) 'b'",
      annotation());
}

// Other end tags still stop at the integration point, as the in-scope and
// special-element rules say: they stay literal text and nothing closes.
TEST_F(HtmlAnnotationTest, CloseSvgFromForeignObjectIgnored) {
  ValidateNoChanges("close_svg_from_foreign_object_ignored",
                    "<svg><foreignObject><div></svg>after");
  EXPECT_EQ(
      "+svg +foreignObject +div '</svg>after' -div(u) -foreignObject(u) "
      "-svg(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseMathFromMiIgnored) {
  ValidateNoChanges("close_math_from_mi_ignored", "<math><mi><p></math>after");
  EXPECT_EQ("+math +mi +p '</math>after' -p(u) -mi(u) -math(u)", annotation());
}

TEST_F(HtmlAnnotationTest, CloseDivFromForeignObjectIgnored) {
  ValidateNoChanges("close_div_from_foreign_object_ignored",
                    "<div><svg><foreignObject><span></div>after");
  EXPECT_EQ(
      "+div +svg +foreignObject +span '</div>after' -span(u) "
      "-foreignObject(u) -svg(u) -div(u)",
      annotation());
}

// With no template open, </template> inside foreignObject stays text.
TEST_F(HtmlAnnotationTest, StrayCloseTemplateInForeignObject) {
  ValidateNoChanges("stray_close_template_in_foreign_object",
                    "<div><svg><foreignObject><p></template>a");
  EXPECT_EQ(
      "+div +svg +foreignObject +p '</template>a' -p(u) -foreignObject(u) "
      "-svg(u) -div(u)",
      annotation());
}

// Well-formed foreignObject content closes as before.
TEST_F(HtmlAnnotationTest, ClosedForeignObjectInTemplate) {
  ValidateNoChanges(
      "closed_foreign_object_in_template",
      "<template><svg><foreignObject><div>x</div></foreignObject></svg>"
      "</template>after");
  EXPECT_EQ(
      "+template +svg +foreignObject +div 'x' -div(e) -foreignObject(e) "
      "-svg(e) -template(e) 'after'",
      annotation());
}

// A table end tag closes in table scope, which an SVG or MathML integration
// point does not bound: browsers close the cell, row, section, caption or
// table there, and the parser now does too.  The skipped elements close
// without an end tag, so the output bytes do not change.
TEST_F(HtmlAnnotationTest, CloseTdFromForeignObject) {
  ValidateNoChanges("close_td_from_foreign_object",
                    "<table><tr><td><svg><foreignObject><div><svg></td>"
                    "<template>x</template></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(e) "
      "'<template>x</template></tr></table>' -tr(u) -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseThFromForeignObject) {
  ValidateNoChanges("close_th_from_foreign_object",
                    "<table><tr><th><svg><foreignObject><div><svg></th>"
                    "<template>x</template></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +th +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -th(e) "
      "'<template>x</template></tr></table>' -tr(u) -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTrFromForeignObject) {
  ValidateNoChanges("close_tr_from_foreign_object",
                    "<table><tr><td><svg><foreignObject><div><svg></tr>"
                    "<template>x</template></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(u) -tr(e) "
      "'<template>x</template></table>' -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTableSectionsFromForeignObject) {
  for (const char* section : {"tbody", "thead", "tfoot"}) {
    SCOPED_TRACE(section);
    ResetAnnotation();
    ValidateNoChanges(
        "close_table_section_from_foreign_object",
        StrCat("<table><", section, "><tr><td><svg><foreignObject><div><svg>",
               "</", section, "><template>x</template></table>"));
    EXPECT_EQ(StrCat("+table +", section,
                     " +tr +td +svg +foreignObject +div +svg -svg(u) -div(u) "
                     "-foreignObject(u) -svg(u) -td(u) -tr(u) -",
                     section, "(e) '<template>x</template></table>' -table(u)"),
              annotation());
  }
}

TEST_F(HtmlAnnotationTest, CloseRowAndSectionFromThInForeignObject) {
  ValidateNoChanges("close_tr_from_th_in_foreign_object",
                    "<table><tr><th><svg><foreignObject><div><svg></tr>"
                    "<template>x</template></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +th +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -th(u) -tr(e) "
      "'<template>x</template></table>' -table(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("close_tbody_from_th_in_foreign_object",
                    "<table><tbody><tr><th><svg><foreignObject><div><svg>"
                    "</tbody><template>x</template></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tbody +tr +th +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -th(u) -tr(u) -tbody(e) "
      "'<template>x</template></table>' -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTableFromForeignObject) {
  ValidateNoChanges("close_table_from_foreign_object",
                    "<table><tr><td><svg><foreignObject><div><svg></table>"
                    "<template>x</template>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(u) -tr(u) -table(e) "
      "'<template>x</template>'",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseCaptionFromForeignObject) {
  ValidateNoChanges("close_caption_from_foreign_object",
                    "<table><caption><svg><foreignObject><div><svg></caption>"
                    "<template>x</template></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +caption +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -caption(e) "
      "'<template>x</template></table>' -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTdFromMathTextIntegrationPoint) {
  ValidateNoChanges("close_td_from_math_text_integration_point",
                    "<table><tr><td><math><mi><p></td>x</tr></table>");
  EXPECT_EQ(
      "+table +tr +td +math +mi +p -p(u) -mi(u) -math(u) -td(e) "
      "'x</tr></table>' -tr(u) -table(u)",
      annotation());
}

// A table inside the integration point bounds the table scope: browsers
// ignore the </td> in that inner table, and the parser keeps it as text.
TEST_F(HtmlAnnotationTest, CloseTdFromForeignObjectStopsAtInnerTable) {
  ValidateNoChanges("close_td_from_foreign_object_stops_at_inner_table",
                    "<table><tr><td><svg><foreignObject><table><svg></td>x"
                    "</svg></table></foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +table +svg "
      "'</td>x</svg></table></foreignObject></svg></td></tr></table>' "
      "-svg(u) -table(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// So does a template.
TEST_F(HtmlAnnotationTest, CloseTdFromForeignObjectStopsAtTemplate) {
  ValidateNoChanges(
      "close_td_from_foreign_object_stops_at_template",
      "<table><tr><td><template><svg><foreignObject><div><svg></td>x</svg>"
      "</div></foreignObject></svg></template></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +template +svg +foreignObject +div +svg "
      "'</td>x</svg></div></foreignObject></svg></template></td></tr></table>' "
      "-svg(u) -div(u) -foreignObject(u) -svg(u) -template(u) -td(u) -tr(u) "
      "-table(u)",
      annotation());
}

// Browsers drop a <td> outside a table, so with no table open the </td>
// stays text, as before.
TEST_F(HtmlAnnotationTest, CloseTdFromForeignObjectOutsideTable) {
  ValidateNoChanges("close_td_from_foreign_object_outside_table",
                    "<div><td><svg><foreignObject><div><svg></td>x</svg>"
                    "</div></foreignObject></svg></td></div>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+div +td +svg +foreignObject +div +svg "
      "'</td>x</svg></div></foreignObject></svg></td></div>' -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(u) -div(u)",
      annotation());
}

// A table start tag inside the integration point nests here, where browsers
// close the cell (or row, section, caption or table) around it.  An end tag
// for an element browsers have already closed stays text, as before.
//
// Browsers close the cell and the row at the inner <tr>; the </td> is then
// ignored in the new row.
TEST_F(HtmlAnnotationTest, CloseTdAfterRowStartInForeignObject) {
  ValidateNoChanges(
      "close_td_after_row_start_in_foreign_object",
      "<table><tr><td><svg><foreignObject><tr><svg></td><template>x</template>"
      "</svg></tr></foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +tr "
      "'<svg></td><template>x</template></svg></tr></foreignObject></svg></"
      "td></tr></table>' "
      "-tr(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// Browsers close the caption at the <td>; the </caption> is then ignored in
// the cell.
TEST_F(HtmlAnnotationTest, CloseCaptionAfterCellStart) {
  ValidateNoChanges(
      "close_caption_after_cell_start",
      "<table><caption><td><svg><foreignObject><div><svg></caption>"
      "<template>x</template></svg></div></foreignObject></svg></td>"
      "</caption></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +caption +td +svg +foreignObject +div +svg "
      "'</caption><template>x</template></svg></div></foreignObject></svg></"
      "td></caption></table>' "
      "-svg(u) -div(u) -foreignObject(u) -svg(u) -td(u) -caption(u) -table(u)",
      annotation());
}

// Browsers close the cell at the <th>; the </td> is then ignored in the
// header cell.
TEST_F(HtmlAnnotationTest, CloseTdAfterThStartInForeignObject) {
  ValidateNoChanges(
      "close_td_after_th_start_in_foreign_object",
      "<table><tr><td><svg><foreignObject><th><svg></td>x</svg></th>"
      "</foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +th "
      "'<svg></td>x</svg></th></foreignObject></svg></td></tr></table>' "
      "-th(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// Browsers close the cell and the row at the <caption>; the </td> is then
// ignored in the caption.
TEST_F(HtmlAnnotationTest, CloseTdAfterCaptionStartInForeignObject) {
  ValidateNoChanges(
      "close_td_after_caption_start_in_foreign_object",
      "<table><tr><td><svg><foreignObject><caption><svg></td>x</svg>"
      "</caption></foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +caption "
      "'<svg></td>x</svg></caption></foreignObject></svg></td></tr></table>' "
      "-caption(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// The same, parsed and flushed one byte at a time: the elements close as when
// the input is parsed at once.  Text may be split at the flushes, so only
// the element events are compared (the input has no spaces in its text).
TEST_F(HtmlAnnotationTest, CloseTdFromForeignObjectByteByByte) {
  static const char kInput[] =
      "<table><tr><td><svg><foreignObject><div><svg></td>"
      "<template>x</template><td><svg><foreignObject><tr><svg></td>y</svg>"
      "</tr></foreignObject></svg></td></tr></table>";
  auto element_events = [](const GoogleString& annotation) {
    StringPieceVector tokens;
    SplitStringPieceToVector(annotation, " ", &tokens, true);
    GoogleString out;
    for (StringPiece token : tokens) {
      if (!token.empty() && token[0] != '\'') {
        StrAppend(&out, out.empty() ? "" : " ", token);
      }
    }
    return out;
  };
  ValidateNoChanges("byte_by_byte_reference", kInput);
  const GoogleString expected = element_events(annotation());
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +div +svg -svg(u) -div(u) "
      "-foreignObject(u) -svg(u) -td(e) -tr(u) -table(u)",
      expected);

  ResetAnnotation();
  SetupWriter();
  output_buffer_.clear();
  html_parse_.StartParse("http://test.com/byte_by_byte.html");
  for (const char* c = kInput; *c != '\0'; ++c) {
    html_parse_.ParseText(StringPiece(c, 1));
    html_parse_.Flush();
  }
  html_parse_.FinishParse();
  EXPECT_EQ(kInput, output_buffer_);
  EXPECT_EQ(expected, element_events(annotation()));
}

// The inner row is closed; the cell it closed in browsers stays open here.
TEST_F(HtmlAnnotationTest, CloseTdAfterClosedRowInForeignObject) {
  ValidateNoChanges("close_td_after_closed_row_in_foreign_object",
                    "<table><tr><td><svg><foreignObject><tr></tr><svg></td>x"
                    "</svg></foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +tr "
      "'</tr><svg></td>x</svg></foreignObject></svg></td></tr></table>' "
      "-tr(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// Browsers close the cell, row and tbody at the <thead>; the </tbody> is
// then ignored in the new cell.
TEST_F(HtmlAnnotationTest, CloseTbodyAfterTheadStartInForeignObject) {
  ValidateNoChanges(
      "close_tbody_after_thead_start_in_foreign_object",
      "<table><tbody><tr><td><svg><foreignObject><thead><td><svg></tbody>x"
      "</svg></td></thead></foreignObject></svg></td></tr></tbody></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tbody +tr +td +svg +foreignObject +thead "
      "'<td><svg></tbody>x</svg></td></thead></foreignObject></svg></td></tr></"
      "tbody></table>' "
      "-thead(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -tbody(u) -table(u)",
      annotation());
}

// Browsers close the outer table at the inner <table>.  The first </table>
// closes the inner one; the second is then ignored.
TEST_F(HtmlAnnotationTest, CloseTableAfterTableStartInForeignObject) {
  ValidateNoChanges("close_table_after_table_start_in_foreign_object",
                    "<table><svg><foreignObject><table><svg></table><svg>"
                    "</table>x</svg></foreignObject></svg></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +svg +foreignObject +table +svg -svg(u) -table(e) "
      "'<svg></table>x</svg></foreignObject></svg></table>' "
      "-foreignObject(u) -svg(u) -table(u)",
      annotation());
}

// A table that browsers closed at a later <table> does not bound the scope:
// the second table nests in the cell, and once it is closed the </td>
// closes the cell, in browsers and here.
TEST_F(HtmlAnnotationTest, CloseTdPastClosedTableInForeignObject) {
  ValidateNoChanges("close_td_past_closed_table_in_foreign_object",
                    "<table><tr><td><table><svg><foreignObject><table></table>"
                    "<svg></td><template>x</template></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +table +svg +foreignObject +table -table(e) +svg "
      "-svg(u) -foreignObject(u) -svg(u) -table(u) -td(e) "
      "'<template>x</template></tr></table>' -tr(u) -table(u)",
      annotation());
}

// </noscript> keeps its usual matching: it does not close a noscript past a
// template.  Browsers end the noscript there, so the rest of the document is
// passed through as text from that end tag on (see HtmlHiddenEndTagTest).
TEST_F(HtmlAnnotationTest, CloseNoscriptStopsAtTemplate) {
  ValidateNoChanges("close_noscript_stops_at_template",
                    "<noscript><template></noscript><style>a</style>"
                    "</template>");
  EXPECT_EQ(
      "+noscript +template '</noscript><style>a</style></template>' "
      "-template(u) -noscript(u)",
      annotation());
}

// Inside an element whose content browsers parse as text, a table end tag
// or </template> is text in browsers, and stays text here.
TEST_F(HtmlAnnotationTest, CloseTdStopsAtNoscript) {
  ValidateNoChanges("close_td_stops_at_noscript",
                    "<table><tr><td><svg><foreignObject><noscript></td>"
                    "</noscript></foreignObject></svg></td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +noscript "
      "'</td></noscript></foreignObject></svg></td></tr></table>' "
      "-noscript(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// A table start tag inside a noscript is text in browsers, so it does not
// close the table around it there.  The </td> is ignored in the row, as
// before.
TEST_F(HtmlAnnotationTest, TableStartInNoscriptClosesNothing) {
  ValidateNoChanges(
      "table_start_in_noscript_closes_nothing",
      "<table><tr><td><table><tr><svg><foreignObject><noscript><table>"
      "</noscript></td>x</foreignObject></svg></tr></table></td></tr>"
      "</table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +table +tr +svg +foreignObject +noscript "
      "'<table></noscript></td>x</foreignObject></svg></tr></table></td></tr></"
      "table>' "
      "-noscript(u) -foreignObject(u) -svg(u) -tr(u) -table(u) -td(u) -tr(u) "
      "-table(u)",
      annotation());
}

// The </table> closes the inner table, which browsers still have open, and
// not the outer one.
TEST_F(HtmlAnnotationTest, CloseTableAfterTableStartInNoscript) {
  ValidateNoChanges(
      "close_table_after_table_start_in_noscript",
      "<table><tr><td><table><tr><svg><foreignObject><noscript><table>"
      "</noscript></table>x</td></tr></table>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+table +tr +td +table +tr +svg +foreignObject +noscript "
      "'<table></noscript></table>x</td></tr></table>' -noscript(u) "
      "-foreignObject(u) -svg(u) -tr(u) -table(u) -td(u) -tr(u) -table(u)",
      annotation());
}

// This parser treats <plaintext> as an ordinary element; browsers parse
// everything after it as text.
TEST_F(HtmlAnnotationTest, CloseTableStopsAtPlaintext) {
  ValidateNoChanges("close_table_stops_at_plaintext",
                    "<table><tr><td><svg><foreignObject><plaintext></table>x");
  EXPECT_EQ(
      "+table +tr +td +svg +foreignObject +plaintext '</table>x' "
      "-plaintext(u) -foreignObject(u) -svg(u) -td(u) -tr(u) -table(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTemplateStopsAtNoembed) {
  ValidateNoChanges("close_template_stops_at_noembed",
                    "<template><svg><foreignObject><noembed></template>x");
  EXPECT_EQ(
      "+template +svg +foreignObject +noembed '</template>x' -noembed(u) "
      "-foreignObject(u) -svg(u) -template(u)",
      annotation());
}

// A noscript end tag hidden in a comment: browsers close the noscript there
// and then the template.  This parser keeps both open, and passes the
// comment and what follows it through as text.
TEST_F(HtmlAnnotationTest, CloseTemplateAfterHiddenNoscriptEndTag) {
  ValidateNoChanges("close_template_after_hidden_noscript_end_tag",
                    "<template><noscript><!--</noscript>--></template>");
  EXPECT_EQ(
      "+template +noscript '<!--</noscript>--></template>' -noscript(u) "
      "-template(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, CloseTemplateStopsAtNoscript) {
  ValidateNoChanges("close_template_stops_at_noscript",
                    "<template><noscript></template>x</noscript></template>");
  EXPECT_EQ("+template +noscript '</template>x' -noscript(e) -template(e)",
            annotation());
}

// Browsers read the content of the outermost noscript (when they run
// scripts), noembed or noframes element as text, which ends at the first
// "</noscript", "</noembed" or "</noframes" followed by white space, '/' or
// '>', even inside what looks like a comment, an attribute value or the text
// of a textarea.  Where this parser reads such an end tag as something else,
// it passes the rest of the document through as text from there, the token
// that holds the end tag included, so that nothing after it is parsed
// differently from browsers, and no filter sees that token as a comment, an
// element or an element's text.
class HtmlHiddenEndTagTest : public HtmlAnnotationTest {
 protected:
  // Parses input whole and then with a flush at every position, and checks
  // that the output is the input, whether the rest was passed through, and
  // that no <img> element was seen.
  // by_hidden_end_tag is false where the parser passes the rest through for
  // another reason first (SVG or MathML content in a noscript).
  void CheckEveryFlush(StringPiece input, bool passed_through,
                       bool by_hidden_end_tag = true) {
    // The writer spells an end tag as the start tag does, so the output is
    // compared with that of the parse in one piece.
    SetupWriter();
    output_buffer_.clear();
    html_parse_.StartParse("http://test.com/whole.html");
    html_parse_.ParseText(input);
    html_parse_.FinishParse();
    const GoogleString expected = output_buffer_;
    if (passed_through) {
      EXPECT_EQ(input, expected);
    }
    for (int i = 0; i < static_cast<int>(input.size()); ++i) {
      ResetAnnotation();
      SetupWriter();
      output_buffer_.clear();
      html_parse_.StartParse(absl::StrFormat("http://test.com/h%d.html", i));
      if (i > 0) {
        html_parse_.ParseText(input.substr(0, i));
        html_parse_.Flush();
      }
      html_parse_.ParseText(input.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(expected, output_buffer_) << input << " flush at " << i;
      EXPECT_EQ(passed_through && by_hidden_end_tag,
                html_parse_.hidden_end_tag_seen())
          << input << " flush at " << i;
      EXPECT_EQ(passed_through, html_parse_.passing_through())
          << input << " flush at " << i;
      if (passed_through) {
        EXPECT_EQ(GoogleString::npos, annotation().find("+img"))
            << input << " flush at " << i << ": " << annotation();
      } else if (input.find("<img") != StringPiece::npos) {
        EXPECT_NE(GoogleString::npos, annotation().find("+img"))
            << input << " flush at " << i << ": " << annotation();
      }
    }
    // And with a flush after every byte.
    ResetAnnotation();
    SetupWriter();
    output_buffer_.clear();
    html_parse_.StartParse("http://test.com/bytes.html");
    for (char c : input) {
      html_parse_.ParseText(StringPiece(&c, 1));
      html_parse_.Flush();
    }
    html_parse_.FinishParse();
    EXPECT_EQ(expected, output_buffer_) << input << " flush after every byte";
    EXPECT_EQ(passed_through, html_parse_.passing_through())
        << input << " flush after every byte";
  }
};

// Each construct that hides the end tag from this parser, followed by one
// that browsers read as text.  The <img> is text in browsers (that
// run scripts, for noscript), and is passed through here.
TEST_F(HtmlHiddenEndTagTest, HiddenEndTagPassesTheRestThrough) {
  static const char* const kHiding[][2] = {
      {"<!--", "-->"},
      {"<textarea>", "</textarea>"},
      {"<title>", "</title>"},
      {"<style>", "</style>"},
      {"<script>", "</script>"},
      {"<xmp>", "</xmp>"},
      {"<iframe>", "</iframe>"},
      {"<a title='", "'>"},
      {"<a title=\"", "\">"},
      {"<svg><![CDATA[", "]]></svg>"},
      // In the attributes of a style's end tag.
      {"<style></style x=\"", "\">"},
      {"<script></script x='", "'>"},
  };
  static const char* const kNeutralizing[][2] = {
      {"<textarea>", "</textarea>"}, {"<plaintext>", ""},
      {"<script>", "</script>"},     {"<iframe>", "</iframe>"},
      {"<template>", "</template>"}, {"<a title='", "'>"},
  };
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    for (const auto& hiding : kHiding) {
      for (const auto& neutralizing : kNeutralizing) {
        if (StringPiece(hiding[0]) == neutralizing[0]) {
          continue;  // The first close ends both.
        }
        const GoogleString input =
            StrCat("<", tag, ">", hiding[0], "</", tag, ">", neutralizing[0],
                   hiding[1], StrCat("</", tag, "><img id=M>", neutralizing[1]));
        // The parser passes the rest through at SVG content inside these
        // elements, before this end tag.
        CheckEveryFlush(input, true,
                        !StringPiece(hiding[0]).starts_with("<svg"));
      }
    }
  }
}

// What comes before the token that holds the end tag is parsed as before;
// that token and the rest are one piece of text.  A literal element whose
// text holds the end tag is closed without an end tag first, so the text is
// not its content.
TEST_F(HtmlHiddenEndTagTest, TheSwitchIsAtTheTokenThatHoldsTheEndTag) {
  ValidateNoChanges(
      "hidden_end_tag_in_comment",
      "<noscript><!--</noscript><textarea>--></noscript><img id=M></textarea>");
  EXPECT_EQ(
      "+noscript '<!--</noscript><textarea>--></noscript><img id=M>"
      "</textarea>' -noscript(u)",
      annotation());
  EXPECT_TRUE(html_parse_.hidden_end_tag_seen());
  EXPECT_FALSE(html_parse_.token_limit_reached());
  ResetAnnotation();
  ValidateNoChanges(
      "hidden_end_tag_in_attribute",
      "<noembed><a title='</noembed><textarea>'></noembed><img id=M>"
      "</textarea>");
  EXPECT_EQ(
      "+noembed '<a title='</noembed><textarea>'></noembed><img id=M>"
      "</textarea>' -noembed(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges(
      "hidden_end_tag_in_style",
      "<noframes><style>/*</noframes><textarea>*/</style></noframes>"
      "<img id=M></textarea>");
  EXPECT_EQ(
      "+noframes +style -style(u) '/*</noframes><textarea>*/</style>"
      "</noframes><img id=M></textarea>' -noframes(u)",
      annotation());
  ResetAnnotation();
  // The end tag is found in any letter case, and with a '/' or white space after
  // the name.
  for (const char* end :
       {"</NoScRiPt>", "</noscript/>", "</noscript >", "</noscript\f>"}) {
    CheckEveryFlush(StrCat("<noscript><!--", end, "--><img id=M>"), true);
  }
  // A new parse starts over.
  ValidateNoChanges("after_hidden", "<noscript></noscript><img id=M>");
  EXPECT_FALSE(html_parse_.hidden_end_tag_seen());
  EXPECT_FALSE(html_parse_.passing_through());
}

// Whether browsers would read what is written after the input as more of its
// last tag or comment.
TEST_F(HtmlHiddenEndTagTest, EndedInsideMarkup) {
  // Parses input in one piece, and in two with a flush between them.
  auto check = [this](StringPiece input, bool expected) {
    for (size_t i = 0; i <= input.size(); ++i) {
      SetupWriter();
      html_parse_.StartParse("http://test.com/end.html");
      EXPECT_FALSE(html_parse_.ended_inside_markup());
      html_parse_.ParseText(input.substr(0, i));
      html_parse_.Flush();
      html_parse_.ParseText(input.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(expected, html_parse_.ended_inside_markup())
          << input << " flush at " << i;
    }
  };
  for (const char* input :
       {"<p>text<script src=x", "<p>text<script src=x ", "<p>text<script src=\"x",
        "<p>text<script src='x y", "<p>text<b", "<p>text<br /", "<p>text</p ",
        "<p>text</", "<p>text<", "<p>text<!-", "<p>text<!-- c", "<p>text<!-- c -",
        "<p>text<!DOCTYPE", "<p>text<?x", "<style>a</style ",
        "<body>text</body><img alt='"}) {
    check(input, true);
  }
  for (const char* input :
       {"", "text", "<p>text", "<p>text</p>", "<p>a < b", "<!-- c -->",
        "<script>if (a < b)", "<style>a", "<textarea><b", "<title>a</title>"}) {
    check(input, false);
  }
}

// The common shapes are not affected: noscript fallbacks, end tags of
// elements inside them, and end tags in other spellings.
TEST_F(HtmlHiddenEndTagTest, EndTagsReadAsEndTagsChangeNothing) {
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    const GoogleString input =
        StrCat("<", tag, "><img src=a.png></", tag, "><img src=b.png>");
    ResetAnnotation();
    ValidateNoChanges("fallback", input);
    EXPECT_EQ(StrCat("+", tag, " +img:src=a.png -img(i) -", tag,
                     "(e) +img:src=b.png -img(i)"),
              annotation());
    CheckEveryFlush(input, false);
  }
  for (const char* input : {
           "<noscript></NoScRiPt><img id=M>",
           "<noscript></noscript ><img id=M>",
           "<noscript></noscript/><img id=M>",
           "<noscript></noscript\f><img id=M>",
           "<noscript></noscript\n x='>'><img id=M>",
           // Not an end tag of that name, to browsers either.
           "<noscript><!--</noscriptx>--><img id=M></noscript>",
           // An SVG noscript is an ordinary element.
           "<svg><noscript><!--</noscript>--></noscript></svg><img id=M>",
           // A noscript fallback as tag managers write it.
           "<noscript><iframe src=\"https://example.com/ns.html?id=X\" "
           "height=\"0\" width=\"0\" style=\"display:none\"></iframe>"
           "</noscript><img id=M>",
       }) {
    CheckEveryFlush(input, false);
  }
}

// An end tag that is not the element's own and that would close an open
// noscript, noembed or noframes element is text in browsers (in a noscript,
// when they run scripts): the element stays open there.  The rest of the
// document is passed through from that end tag on.  <noscript/> stays open
// as <noscript> does.
TEST_F(HtmlHiddenEndTagTest, OtherEndTagClosingTheElementPassesTheRestThrough) {
  for (const char* input : {
           "<p><noembed><b><hr></p><img id=M>",
           "<p><noframes></p><img id=M>",
           "<p><noscript></p><img id=M>",
           "<div><noscript></div><img id=M>",
           "<li><pre><noscript/>x</pre><img id=M>",
       }) {
    CheckEveryFlush(input, true);
  }
  ResetAnnotation();
  ValidateNoChanges("p_closes_noscript", "<p><noscript></p><img id=M>");
  EXPECT_EQ("+p +noscript -noscript(u) -p(e) '<img id=M>'", annotation());
  ResetAnnotation();
  // Its own end tag, and end tags of elements inside it, change nothing.
  for (const char* input : {
           "<p><noscript><img src=a></noscript></p><img id=M>",
           "<p><noscript/><img src=a></noscript></p><img id=M>",
           "<noscript><p></noscript><img id=M>",
           "<noscript><p><b>x</b></p></noscript><img id=M>",
       }) {
    CheckEveryFlush(input, false);
  }
}

// The end tag is reported as soon as it is read: also when the input ends
// inside the token that holds it, and when the pass-through limit falls
// anywhere after the token began (the limit is taken only between tokens).
TEST_F(HtmlHiddenEndTagTest, TheEndTagIsReportedWhenItIsRead) {
  for (const char* input : {
           "<noscript><textarea></noscript><base href=//x/>",
           "<noscript><!--</noscript><base href=//x/>",
           "<noscript><style></noscript>",
           "<p><noscript></p>",
       }) {
    ValidateNoChanges("hidden_end_tag_at_eof", input);
    EXPECT_TRUE(html_parse_.hidden_end_tag_seen()) << input;
    EXPECT_TRUE(html_parse_.passing_through()) << input;
    EXPECT_EQ(GoogleString::npos, annotation().find("+base")) << input;
    ResetAnnotation();
  }
  static const char kInput[] =
      "<noscript><!--</noscript><textarea>--></noscript><base href=x>"
      "</textarea><p><noscript></p><base href=y>";
  const StringPiece input(kInput);
  const int64 token = input.find("<!--");
  for (int64 limit = token + 1; limit <= static_cast<int64>(input.size());
       ++limit) {
    SetupWriter();
    output_buffer_.clear();
    html_parse_.set_pass_through_after(limit);
    html_parse_.StartParse("http://test.com/limit.html");
    html_parse_.ParseText(input);
    html_parse_.FinishParse();
    EXPECT_EQ(input, output_buffer_) << "limit " << limit;
    EXPECT_TRUE(html_parse_.hidden_end_tag_seen()) << "limit " << limit;
  }
  // An end tag of another element, when the limit falls right after it.
  static const char kOther[] = "<p><noscript></p><base href=y>";
  html_parse_.set_pass_through_after(StringPiece(kOther).find("<base"));
  ValidateNoChanges("limit_after_other_end_tag", kOther);
  EXPECT_TRUE(html_parse_.hidden_end_tag_seen());
  html_parse_.set_pass_through_after(kHtmlPageLimitBytes);
}

// Browsers leave the outermost element at the first end tag of its name, so
// where this parser stays in it (a nested element of that name, a template),
// or closes an element of these names at an end tag of another name, the
// rest is passed through.  Each of the three names is watched while an
// element of that name is open.
TEST_F(HtmlHiddenEndTagTest, NestedElementsPassTheRestThrough) {
  for (const char* input : {
           "<noscript><noscript></noscript><img id=M></noscript>",
           "<noscript><template></noscript><img id=M></template></noscript>",
           "<noembed><noembed></noembed><noframes></noembed><img id=M>",
           "<noembed><noscript></noembed><img id=M></noscript>",
           "<noscript><noembed><!--</noembed>--><img id=M></noembed>",
       }) {
    CheckEveryFlush(input, true);
  }
  // A nested element of another name closed by its own end tag: browsers
  // read all of it as the outer element's text, and so does this parser.
  CheckEveryFlush("<noframes><noscript></noscript><img id=M></noframes>",
                  false);
  ResetAnnotation();
  ValidateNoChanges(
      "nested_noscript",
      "<noscript><noscript></noscript><img id=M></noscript><img id=N>");
  EXPECT_EQ(
      "+noscript +noscript -noscript(e) '<img id=M></noscript><img id=N>' "
      "-noscript(u)",
      annotation());
  ResetAnnotation();
  // A start tag holding the end tag in a URL is not an element, so its URL
  // is not rewritten.
  ValidateNoChanges("end_tag_in_url",
                    "<noscript><img src=\"a.png?</noscript><textarea>\">"
                    "</noscript><img id=M></textarea>");
  EXPECT_EQ(
      "+noscript '<img src=\"a.png?</noscript><textarea>\"></noscript>"
      "<img id=M></textarea>' -noscript(u)",
      annotation());
}

// In the attributes of a literal element's end tag, the end tag goes out as
// text with the rest, and the element is closed without an end tag.
TEST_F(HtmlHiddenEndTagTest, EndTagInTheAttributesOfALiteralEndTag) {
  for (const char* input : {
           "<noscript><style></style x=\"</noscript>\"><img id=M>",
           "<noscript><script></script\t/x='</noscript>'><img id=M>",
           "<noembed><textarea></textarea x=</noembed><img id=M>",
       }) {
    CheckEveryFlush(input, true);
  }
  ResetAnnotation();
  ValidateNoChanges("style_end_tag_attribute",
                    "<noscript><style>a</style x=\"</noscript>\"><img id=M>");
  EXPECT_EQ(
      "+noscript +style -style(u) 'a</style x=\"</noscript>\"><img id=M>' "
      "-noscript(u)",
      annotation());
  ResetAnnotation();
  // Elsewhere such an end tag closes the element at its '>', as before.
  ValidateExpected("style_end_tag_attribute_plain",
                   "<style>a</style x=\"y\"><img id=M>",
                   "<style>a</style><img id=M>");
  EXPECT_EQ("+style 'a' -style(e) +img:id=M -img(i)", annotation());
  ResetAnnotation();
}

// A literal element's end tag with attributes: the element's text and its
// close are written in order whatever the flushes, also with a flush inside
// the text and another inside the end tag.
TEST_F(HtmlHiddenEndTagTest, LiteralEndTagWithAttributesAcrossFlushes) {
  static const char* const kInputs[][2] = {
      {"<script>var a=1;</script >x", "<script>var a=1;</script>x"},
      {"<style>a{}</style x>y", "<style>a{}</style>y"},
      {"<textarea>t</textarea foo>z", "<textarea>t</textarea>z"},
      {"<title>t</title >u", "<title>t</title>u"},
  };
  for (const auto& input : kInputs) {
    ValidateExpected("literal_end_tag_attributes", input[0], input[1]);
    CheckEveryFlush(input[0], false, false);
    const StringPiece in(input[0]);
    const size_t end = in.find("</");
    for (size_t first = 1; first < end; ++first) {
      for (size_t second = end + 1; second < in.size(); ++second) {
        SetupWriter();
        output_buffer_.clear();
        html_parse_.StartParse("http://test.com/two.html");
        html_parse_.ParseText(in.substr(0, first));
        html_parse_.Flush();
        html_parse_.ParseText(in.substr(first, second - first));
        html_parse_.Flush();
        html_parse_.ParseText(in.substr(second));
        html_parse_.FinishParse();
        EXPECT_EQ(input[1], output_buffer_)
            << input[0] << " flushes at " << first << " and " << second;
      }
    }
  }
  // The same where the rest is passed through inside the end tag.
  static const char kHidden[] =
      "<noscript><style>a{}</style x=\"</noscript>\"><img id=M>";
  const StringPiece hidden(kHidden);
  for (size_t first = 1; first < hidden.size(); ++first) {
    for (size_t second = first + 1; second < hidden.size(); ++second) {
      SetupWriter();
      output_buffer_.clear();
      html_parse_.StartParse("http://test.com/two_hidden.html");
      html_parse_.ParseText(hidden.substr(0, first));
      html_parse_.Flush();
      html_parse_.ParseText(hidden.substr(first, second - first));
      html_parse_.Flush();
      html_parse_.ParseText(hidden.substr(second));
      html_parse_.FinishParse();
      EXPECT_EQ(kHidden, output_buffer_)
          << "flushes at " << first << " and " << second;
    }
  }
  ResetAnnotation();
}

// An XML parser reads the content of a noscript as markup.
TEST_F(HtmlHiddenEndTagTest, XmlDocumentsAreNotAffected) {
  static const char kInput[] = "<noscript><!--</noscript>--></noscript><img/>";
  ResetAnnotation();
  SetupWriter();
  output_buffer_.clear();
  html_parse_.StartParseWithType("http://test.com/x.xhtml", kContentTypeXhtml);
  html_parse_.ParseText(kInput);
  html_parse_.FinishParse();
  EXPECT_EQ(kInput, output_buffer_);
  EXPECT_FALSE(html_parse_.passing_through());
  EXPECT_NE(GoogleString::npos, annotation().find("+img"));
}

// A block-level start tag closes an open paragraph through inline elements,
// as browsers do ("close a p element").  The elements it closes get no end
// tag; their end tags later in the input match nothing and stay text, so
// the output bytes do not change.
TEST_F(HtmlAnnotationTest, BlockClosesParagraphThroughSpan) {
  ValidateNoChanges("block_closes_paragraph_through_span",
                    "<p><span><div>x</div></span></p>");
  EXPECT_EQ("+p +span -span(u) -p(u) +div 'x' -div(e) '</span></p>'",
            annotation());
}

TEST_F(HtmlAnnotationTest, BlockClosesParagraphThroughTwoElements) {
  ValidateNoChanges("block_closes_paragraph_through_two_elements",
                    "<p><span><label><ul><li>x</ul>y");
  EXPECT_EQ(
      "+p +span +label -label(u) -span(u) -p(u) +ul +li 'x' -li(u) -ul(e) 'y'",
      annotation());
}

// The page shape: the paragraph closes at the <div>, so the </span> inside
// the SVG matches nothing.  The <span> was closed without its end tag, so
// the parser cannot tell that browsers have closed it too, and the rest of
// the page is passed through from that end tag on.
TEST_F(HtmlAnnotationTest, BlockClosesParagraphBeforeSvg) {
  ValidateNoChanges(
      "block_closes_paragraph_before_svg",
      "<p><span><div>X</div><svg width=10 height=10></span><noscript/></svg>"
      "<div class=hero>HERO</div>");
  EXPECT_EQ(
      "+p +span -span(u) -p(u) +div 'X' -div(e) +svg:width=10,height=10 "
      "'</span><noscript/></svg><div class=hero>HERO</div>' -svg(u)",
      annotation());
  EXPECT_TRUE(html_parse_.passing_through());
}

// Each boundary of the button scope stops the search; the block nests, as
// before.
TEST_F(HtmlAnnotationTest, BlockDoesNotCloseParagraphPastScopeBoundary) {
  const char* const kInputs[][2] = {
      {"<p><button><div>x</div></button></p>",
       "+p +button +div 'x' -div(e) -button(e) -p(e)"},
      {"<p><object><div>x</div></object></p>",
       "+p +object +div 'x' -div(e) -object(e) -p(e)"},
      {"<p><template><div>x</div></template></p>",
       "+p +template +div 'x' -div(e) -template(e) -p(e)"},
      {"<p><span><table><tr><td><div>x</div></td></tr></table></span></p>",
       "+p +span +table +tr +td +div 'x' -div(e) -td(e) -tr(e) -table(e) "
       "-span(e) -p(e)"},
      {"<p><svg><foreignObject><div>x</div></foreignObject></svg></p>",
       "+p +svg +foreignObject +div 'x' -div(e) -foreignObject(e) -svg(e) "
       "-p(e)"},
      {"<p><math><mi><div>x</div></mi></math></p>",
       "+p +math +mi +div 'x' -div(e) -mi(e) -math(e) -p(e)"},
      {"<p><span><noscript><div>x</div></noscript></span></p>",
       "+p +span +noscript +div 'x' -div(e) -noscript(e) -span(e) -p(e)"},
  };
  for (const auto& input : kInputs) {
    SCOPED_TRACE(input[0]);
    ResetAnnotation();
    ValidateNoChanges("block_does_not_close_paragraph_past_boundary", input[0]);
    EXPECT_EQ(input[1], annotation());
  }
}

// Past a formatting element browsers close the paragraph and then reopen the
// formatting element inside the block, which this parser does not model:
// the block nests as before.  The paragraph is closed in browsers, so its
// end tag matches nothing and stays text.
TEST_F(HtmlAnnotationTest, BlockDoesNotCloseParagraphPastFormatting) {
  ValidateNoChanges("block_past_b", "<p><b><div>x</div></b></p>");
  EXPECT_EQ("+p +b +div 'x' -div(e) -b(e) '</p>' -p(u)", annotation());
  ResetAnnotation();
  ValidateNoChanges("block_past_a_span",
                    "<p><a href=x><span><div>y</div></span></a></p>");
  EXPECT_EQ("+p +a:href=x +span +div 'y' -div(e) -span(e) -a(e) '</p>' -p(u)",
            annotation());
}

// A block directly inside the paragraph closes it as before.
TEST_F(HtmlAnnotationTest, BlockDirectlyInParagraph) {
  ValidateNoChanges("block_directly_in_paragraph", "<p>a<div>b</div>");
  EXPECT_EQ("+p 'a' -p(a) +div 'b' -div(e)", annotation());
}

// <table> closes the paragraph only outside quirks mode, which the parser
// knows from <!DOCTYPE html>.
TEST_F(HtmlAnnotationTest, TableClosesParagraphOnlyInStandardsMode) {
  ValidateNoChanges("table_in_quirks",
                    "<p><span><table><tr><td>x</td></tr></table>");
  EXPECT_EQ(
      "+p +span +table +tr +td 'x' -td(e) -tr(e) -table(e) -span(u) -p(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("table_in_standards",
                    "<!DOCTYPE html><p><span><table><tr><td>x</td></tr>"
                    "</table>");
  EXPECT_EQ(
      "+p +span -span(u) -p(u) +table +tr +td 'x' -td(e) -tr(e) -table(e)",
      annotation());
}

// The document mode comes only from a doctype before any element or text:
// after the "x", <!DOCTYPE html> leaves the page in quirks mode, where the
// <table> nests in the <span>, and the </span> then closes the SVG.
TEST_F(HtmlAnnotationTest, LateDoctypeLeavesQuirksMode) {
  ValidateNoChanges(
      "late_doctype_leaves_quirks_mode",
      "x<!DOCTYPE html><p><span><table></table><svg></span><style><img src=x>"
      "</style>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "'x' +p +span +table -table(e) +svg -svg(u) -span(e) '<style><img "
      "src=x></style>' -p(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("doctype_after_comment",
                    "<!--c--> <!DOCTYPE html><p><span><table></table>");
  EXPECT_EQ("' ' +p +span -span(u) -p(u) +table -table(e)", annotation());
}

// Where browsers close the paragraph but this parser leaves it open (a
// formatting element in between, or, possibly, a <table> under a doctype
// whose mode is not worked out), a later block start tag closes nothing past
// that paragraph: the elements above it were opened after browsers closed
// it.  <form> with no form open closes the paragraph like a block.
TEST_F(HtmlAnnotationTest, LaterBlockDoesNotCloseStaleParagraph) {
  ValidateNoChanges("stale_paragraph_after_formatting",
                    "<p><b><div></b><span><section></section><svg></span>"
                    "<style><img src=x></style>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +b +div -div(u) -b(e) +span +section -section(e) +svg -svg(u) "
      "-span(e) '<style><img src=x></style>' -p(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("stale_paragraph_after_form",
                    "<p><span><form></span><span><section></section><svg>"
                    "</span><style><img src=x></style>");
  // With no form open, <form> closes the paragraph like a block.
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +span -span(u) -p(u) +form '</span>' +span +section -section(e) "
      "+svg -svg(u) -span(e) '<style><img src=x></style>' -form(u)",
      annotation());
  ResetAnnotation();
  // A doctype that the parser does not classify: the mode is not known.
  ValidateNoChanges(
      "stale_paragraph_after_table_unknown_doctype",
      "<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0 Strict//EN\">"
      "<p><span><table></table></span><span><section></section><svg></span>"
      "<style><img src=x></style>");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +span +table -table(e) -span(e) +span +section -section(e) +svg "
      "-svg(u) -span(e) '<style><img src=x></style>' -p(u)",
      annotation());
}

// The end tag of a paragraph that browsers have closed matches nothing:
// browsers insert an empty paragraph there, and the elements opened after
// they closed it stay open.
TEST_F(HtmlAnnotationTest, EndTagOfStaleParagraphStaysText) {
  static const char* const kInputs[][2] = {
      {"<p><b><div></b><span></p><svg></span><style><img src=x></style>",
       "+p +b +div -div(u) -b(e) +span '</p>' +svg -svg(u) -span(e) "
       "'<style><img src=x></style>' -p(u)"},
      {"<p><span><form></span><span></p><svg></span><style><img src=x>"
       "</style>",
       "+p +span -span(u) -p(u) +form '</span>' +span '</p>' +svg -svg(u) "
       "-span(e) '<style><img src=x></style>' -form(u)"},
      {"<p><a href=x><ul></a><em></p><svg></em><style><img src=x></style>",
       "+p +a:href=x +ul -ul(u) -a(e) +em '</p>' +svg -svg(u) -em(e) "
       "'<style><img src=x></style>' -p(u)"},
  };
  for (const auto& input : kInputs) {
    SCOPED_TRACE(input[0]);
    ResetAnnotation();
    ValidateNoChanges("end_tag_of_stale_paragraph", input[0]);
    EXPECT_EQ(input[1], annotation());
    const StringPiece html(input[0]);
    for (int i = 1; i < static_cast<int>(html.size()); ++i) {
      output_buffer_.clear();
      html_parse_.StartParse(absl::StrFormat("http://test.com/s%d.html", i));
      html_parse_.ParseText(html.substr(0, i));
      html_parse_.Flush();
      html_parse_.ParseText(html.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(html, output_buffer_) << "flush at " << i;
    }
  }
}

// With a doctype that puts the page in no-quirks mode, <table> closes the
// paragraph through the <span>.
TEST_F(HtmlAnnotationTest, TableClosesParagraphUnderHtml4StrictDoctype) {
  ValidateNoChanges(
      "table_closes_paragraph_html4_strict",
      "<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01//EN\" "
      "\"http://www.w3.org/TR/html4/strict.dtd\"><p><span><table></table>"
      "</span>x");
  EXPECT_EQ("+p +span -span(u) -p(u) +table -table(e) '</span>x'",
            annotation());
}

// A <table> directly inside a <p> closes it only in standards mode; in
// quirks mode browsers keep the paragraph open around the table.
TEST_F(HtmlAnnotationTest, TableDirectlyInParagraph) {
  ValidateNoChanges("table_directly_in_paragraph_quirks",
                    "<p><table><tr><td>a</td></tr></table>b<div>c</div>");
  EXPECT_EQ(
      "+p +table +tr +td 'a' -td(e) -tr(e) -table(e) 'b' -p(a) +div 'c' "
      "-div(e)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("table_directly_in_paragraph_standards",
                    "<!DOCTYPE html><p><table><tr><td>a</td></tr></table>b"
                    "<div>c</div>");
  EXPECT_EQ(
      "+p -p(a) +table +tr +td 'a' -td(e) -tr(e) -table(e) 'b' +div 'c' "
      "-div(e)",
      annotation());
}

// A leading byte order mark, and an XML declaration, which browsers read as
// a bogus comment, come before the doctype without fixing the mode.
TEST_F(HtmlAnnotationTest, DoctypeAfterByteOrderMarkOrXmlDeclaration) {
  ValidateNoChanges(
      "doctype_after_bom",
      "\xEF\xBB\xBF<!DOCTYPE html><p><table></table><span><div></div><svg>"
      "</span><style><img src=x></style>");
  EXPECT_EQ(
      "'\xEF\xBB\xBF' +p -p(a) +table -table(e) +span +div -div(e) +svg "
      "-svg(u) -span(e) '<style><img src=x></style>'",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("doctype_after_xml_declaration",
                    "<?xml version=\"1.0\"?><!DOCTYPE html PUBLIC "
                    "\"-//W3C//DTD XHTML 1.0 Strict//EN\" "
                    "\"http://www.w3.org/TR/xhtml1/DTD/xhtml1-strict.dtd\">"
                    "<p><span><table></table>x");
  EXPECT_EQ(
      "'<?xml version=\"1.0\"?>' +p +span -span(u) -p(u) +table -table(e) "
      "'x'",
      annotation());
}

// Inside an open form, browsers ignore a nested <form> start tag, so the
// paragraph stays open and its end tag closes it, as before.  The </span>
// in the SVG names an element closed without its end tag: the rest is
// passed through.
TEST_F(HtmlAnnotationTest, NestedFormLeavesParagraphOpen) {
  ValidateNoChanges(
      "nested_form_leaves_paragraph_open",
      "<form><p><span><form></form></p><svg></span><noscript/></svg>"
      "<div class=hero>HERO</div>");
  EXPECT_EQ(
      "+form +p +span +form -form(e) -span(u) -p(e) +svg '</span><noscript/>"
      "</svg><div class=hero>HERO</div>' -svg(u) -form(u)",
      annotation());
}

// Under a doctype whose mode is not worked out here, a <table> may or may
// not have closed the paragraph: a later block start tag closes nothing past
// it, and its end tag closes it as before.  The same holds for doctypes that
// browsers treat as quirks although DocType recognizes them: the IBM system
// identifier, and a quoted identifier that the '>' cuts off.
TEST_F(HtmlAnnotationTest, EndTagOfPossiblyClosedParagraph) {
  const char* const kInputs[][2] = {
      {"<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\">"
       "<p><span><table></table></p><svg></span><noscript/></svg>x",
       "+p +span +table -table(e) -span(u) -p(e) +svg '</span><noscript/>"
       "</svg>x' -svg(u)"},
      {"<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0 Transitional//EN\" "
       "\"http://www.ibm.com/data/dtd/v11/ibmxhtml1-transitional.dtd\">"
       "<p><span><table></table></p>x",
       "+p +span +table -table(e) -span(u) -p(e) 'x'"},
      {"<!DOCTYPE html PUBLIC \"-//W3C//DTD XHTML 1.0 Strict//EN\" \"x>y\">"
       "<p><span><table></table></p>x",
       "'y\">' +p +span +table -table(e) -span(u) -p(e) 'x'"},
  };
  for (const auto& input : kInputs) {
    SCOPED_TRACE(input[0]);
    ResetAnnotation();
    ValidateNoChanges("end_tag_of_possibly_closed_paragraph", input[0]);
    EXPECT_EQ(input[1], annotation());
  }
}

// An end tag with attributes clears the form element pointer too.  After a
// <form> or </form> inside a noscript, which browsers read as text when they
// run scripts and as HTML when they do not, the pointer is not known, and a
// <form> closes no paragraph past other elements, as before.  Where browsers
// end the noscript at a </noscript> in a comment, or this parser would end
// it at a </form>, the rest is passed through as text.
TEST_F(HtmlAnnotationTest, FormElementPointer) {
  const char* const kInputs[][2] = {
      {"<noscript><form></noscript><p><span><form></form><svg></span>"
       "<style><img src=x></style>",
       "+noscript +form -form(u) -noscript(e) +p +span +form -form(e) +svg "
       "-svg(u) -span(e) '<style><img src=x></style>' -p(u)"},
      {"<noscript><!--</noscript>--><form></noscript><p><span><form></form>"
       "<svg></span><style><img src=x></style>",
       "+noscript '<!--</noscript>--><form></noscript><p><span><form></form>"
       "<svg></span><style><img src=x></style>' -noscript(u)"},
      {"<form></form x><p><form></form><span><section></section><svg></span>"
       "<style><img src=x></style>",
       "+form -form(u) '</form x>' +p -p(a) +form -form(e) +span +section "
       "-section(e) +svg -svg(u) -span(e) '<style><img src=x></style>'"},
      {"<noscript><form></noscript><p><form></form><span><section></section>"
       "<svg></span><style><img src=x></style>",
       "+noscript +form -form(u) -noscript(e) +p -p(a) +form -form(e) +span "
       "+section -section(e) +svg -svg(u) -span(e) '<style><img "
       "src=x></style>'"},
      {"<form><noscript></form></noscript><p><span><form></form><svg></span>"
       "<noscript/></svg><div class=hero>HERO</div>",
       "+form +noscript -noscript(u) -form(e) '</noscript><p><span><form>"
       "</form><svg></span><noscript/></svg><div class=hero>HERO</div>'"},
  };
  for (const auto& input : kInputs) {
    SCOPED_TRACE(input[0]);
    ResetAnnotation();
    ValidateNoChanges("form_element_pointer", input[0]);
    EXPECT_EQ(input[1], annotation());
  }
}

// A byte order mark counts only at the very start of the input; after a
// comment it is text, and the page is in quirks mode.  "</>", which browsers
// drop, does not fix the mode.
TEST_F(HtmlAnnotationTest, DocumentModeAfterCommentOrEmptyEndTag) {
  ValidateNoChanges("bom_after_comment",
                    "<!--c-->\xEF\xBB\xBF<!DOCTYPE html><p><span><table>"
                    "</table>");
  EXPECT_EQ("'\xEF\xBB\xBF' +p +span +table -table(e) -span(u) -p(u)",
            annotation());
  ResetAnnotation();
  ValidateNoChanges("empty_end_tag_before_doctype",
                    "</><!DOCTYPE html><p><span><table></table>");
  EXPECT_EQ("'</>' +p +span -span(u) -p(u) +table -table(e)", annotation());
}

// A <table> that the paragraph stays open around (quirks mode) bounds the
// button scope: the </p> matches nothing, and the </table> then closes the
// SVG.
TEST_F(HtmlAnnotationTest, ParagraphEndTagStopsAtScopeBoundary) {
  ValidateNoChanges("paragraph_end_tag_stops_at_table",
                    "<p><table></p><svg></table><noscript/></svg>x");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +table '</p>' +svg -svg(u) -table(e) '<noscript/></svg>x' -p(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("paragraph_end_tag_stops_at_button",
                    "<p><button></p>x</button></p>");
  EXPECT_EQ("+p +button '</p>x' -button(e) -p(e)", annotation());
}

// Browsers ignore the "/>" of these scope boundaries and keep them open; this
// parser closes them there.  A later block start tag then closes nothing
// past the paragraph around them.
TEST_F(HtmlAnnotationTest, BriefScopeBoundaryInParagraph) {
  for (const char* name : {"button", "object", "marquee", "applet", "select"}) {
    SCOPED_TRACE(name);
    ResetAnnotation();
    ValidateNoChanges("brief_scope_boundary_in_paragraph",
                      StrCat("<p><span><", name, "/><div></div></", name,
                             "><svg></span><noscript/></svg>x"));
    EXPECT_EQ(
        StrCat("+p +span +", name, " -", name, "(b) +div -div(e) '</", name,
               ">' +svg -svg(u) -span(e) '<noscript/></svg>x' -p(u)"),
        annotation());
  }
}

// A brief scope boundary inside another one: browsers keep both open, so
// </button> matches nothing there; this parser closes the <button>.  The
// paragraph is still marked, and the <div> closes nothing past it.
TEST_F(HtmlAnnotationTest, BriefScopeBoundaryInsideScopeBoundary) {
  ValidateNoChanges(
      "brief_scope_boundary_inside_scope_boundary",
      "<p><span><button><object/></button><div></div></object></button><svg>"
      "</span><noscript/></svg>x");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +span +button +object -object(b) -button(e) +div -div(e) "
      "'</object></button>' +svg -svg(u) -span(e) '<noscript/></svg>x' -p(u)",
      annotation());
}

// The same inside an integration point: browsers keep the <object> open, so
// they ignore the </foreignObject> and </svg>.  There the slash is ignored
// here too: the <object> stays open, those end tags stay text, and the
// <div> is inside the <object>.
TEST_F(HtmlAnnotationTest, BriefScopeBoundaryInForeignObject) {
  ValidateNoChanges(
      "brief_scope_boundary_in_foreign_object",
      "<p><span><svg><foreignObject><object/></foreignObject></svg><div>"
      "</div></object></foreignObject></svg><svg></span><noscript/></svg>x");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +span +svg +foreignObject +object "
      "'</foreignObject></svg><div></div></object></foreignObject></svg><svg></"
      "span><noscript/></svg>x' "
      "-object(u) -foreignObject(u) -svg(u) -span(u) -p(u)",
      annotation());
}

// Browsers ignore a nested <html> start tag, so it is not on their stack:
// the marking walk goes past it, and it bounds no scope for a block start
// tag or a </p>.  In the first input the paragraph is marked as possibly
// closed; the <div>, once it is the direct parent's child, closes it by the
// auto-close rules, as before.
TEST_F(HtmlAnnotationTest, NestedHtmlElementAndParagraph) {
  ValidateNoChanges(
      "nested_html_around_brief_scope_boundary",
      "<p><span><html><object/></span><div></div></object><svg></span>"
      "<noscript/></svg>x");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+p +span +html +object -object(b) -html(u) -span(e) -p(a) +div "
      "-div(e) '</object>' +svg '</span><noscript/></svg>x' -svg(u)",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("block_closes_paragraph_past_nested_html",
                    "<p><span><html><div>x</div></span></p>");
  EXPECT_EQ(
      "+p +span +html -html(u) -span(u) -p(u) +div 'x' -div(e) "
      "'</span></p>'",
      annotation());
  ResetAnnotation();
  ValidateNoChanges("paragraph_end_tag_past_nested_html", "<p><html></p>x");
  EXPECT_EQ("+p +html -html(u) -p(e) 'x'", annotation());
}

// A paragraph that browsers only may have closed is closed by the
// auto-close rules when it is the direct parent of a block, as before.
TEST_F(HtmlAnnotationTest, PossiblyClosedParagraphAsDirectParent) {
  const char* const kInputs[][2] = {
      {"<!DOCTYPE HTML PUBLIC \"-//W3C//DTD HTML 4.01 Transitional//EN\">"
       "<p><table></table><div><span></p><svg></span><style><img src=x>"
       "</style>",
       "+p +table -table(e) -p(a) +div +span '</p>' +svg -svg(u) -span(e) "
       "'<style><img src=x></style>' -div(u)"},
      {"<p><object/><div><span></p><svg></span><style><img src=x></style>",
       "+p +object -object(b) -p(a) +div +span '</p>' +svg -svg(u) -span(e) "
       "'<style><img src=x></style>' -div(u)"},
      {"<p><object/><div></div><span></p><svg></span><noscript/></svg>x",
       "+p +object -object(b) -p(a) +div -div(e) +span '</p>' +svg -svg(u) "
       "-span(e) '<noscript/></svg>x'"},
  };
  for (const auto& input : kInputs) {
    SCOPED_TRACE(input[0]);
    ResetAnnotation();
    ValidateNoChanges("possibly_closed_paragraph_as_direct_parent", input[0]);
    EXPECT_EQ(input[1], annotation());
  }
}

// A table that browsers have closed (at a later <table> in its row) bounds
// nothing: the </p> closes the paragraph, as in browsers.
TEST_F(HtmlAnnotationTest, ParagraphEndTagPastClosedTable) {
  ValidateNoChanges("paragraph_end_tag_past_closed_table",
                    "<p><table><tr><table></table></p>");
  EXPECT_EQ("+p +table +tr +table -table(e) -tr(u) -table(u) -p(e)",
            annotation());
  ResetAnnotation();
  ValidateNoChanges(
      "paragraph_end_tag_past_closed_table_in_div",
      "<div><p><table><tr><table></table></p><svg></div><noscript/></svg>x");
  // The rest of the input is passed through as text.
  EXPECT_EQ(
      "+div +p +table +tr +table -table(e) -tr(u) -table(u) -p(e) +svg "
      "-svg(u) -div(e) '<noscript/></svg>x'",
      annotation());
}

// The stray end tags stay text, also with a flush at any position.
TEST_F(HtmlAnnotationTest, BlockClosesParagraphAcrossFlushes) {
  static const char kInput[] =
      "<p><span><div>X</div><svg width=10 height=10></span><noscript/></svg>"
      "<div class=hero>HERO</div></span></p>";
  ValidateNoChanges("block_closes_paragraph_across_flushes", kInput);
  const StringPiece input(kInput);
  for (int i = 1; i < static_cast<int>(input.size()); ++i) {
    output_buffer_.clear();
    html_parse_.StartParse(absl::StrFormat("http://test.com/p%d.html", i));
    html_parse_.ParseText(input.substr(0, i));
    html_parse_.Flush();
    html_parse_.ParseText(input.substr(i));
    html_parse_.FinishParse();
    EXPECT_EQ(kInput, output_buffer_) << "flush at " << i;
  }
}

TEST_F(HtmlAnnotationTest, OverlappingStyleTags) {
  ValidateNoChanges("overlapping_style_tags", "n<b>b<i>bi</b>i</i>n");

  // TODO(jmarantz): The behavior of this sequence is well-specified, but
  // is not currently implemented by PSA.  We should have
  // EXPECT_EQ("'n' +b 'b' +i 'bi' -i(u) -b(e) +i* 'i' -i(e) 'n'",
  //           annotation());
  // Note that we will need to render a synthetic <i> that shows up in our
  // DOM tree but does not get serialized.  We have no current representation
  // for that, but we could easily add a bool to HtmlElement to suppress the
  // serialization of the open tag.  Above that's represented by "+i*".
  //
  // But we actually get this, which does not have the 'i' in italics.
  EXPECT_EQ("'n' +b 'b' +i 'bi' -i(u) -b(e) 'i</i>n'", annotation());

  // There is no real drawback to implementing this; but at the moment
  // no filters are likely to care.
}

TEST_F(HtmlAnnotationTest, AClosedByP) {
  ValidateNoChanges("a_closed_by_p", "<P>This is a <A>link<P>More");

  // According to Chrome("data:text/html,<P>This is a <A>link<P>More") the
  // structure should be something like this:
  //     "+p 'This is a' +a link -a -p +p +a more -a -p"
  // In this fashion a&p overlap together in a fashion similar to bold and
  // italic.
  //
  // But we actually product this markup:
  EXPECT_EQ("+P 'This is a ' +A 'link' +P 'More' -P(u) -A(u) -P(u)",
            annotation());
}

TEST_F(HtmlAnnotationTest, PFont) {
  ValidateNoChanges("p_font", "<P><FONT>a<P>b</FONT>");

  // TODO(jmarantz): The second <P> should force the close of
  // the first one, despite the intervening <font>.  In other words
  // we need to keep track of which formatting elements are active:
  // <p> does not nest but I suppose <font> likely does.
  //
  // Chrome("data:text/html,<P><FONT>a<P>b</FONT>") yields
  // "<p><font>a</font</p><p><font><b></font></p>"
  EXPECT_EQ("+P +FONT 'a' +P 'b' -P(u) -FONT(e) -P(u)", annotation());
}

TEST_F(HtmlAnnotationTest, HtmlTbodyCol) {
  // The spaces before the tag names are invalid.  Chrome parses these as
  // literals; our behavior is consistent.
  ValidateNoChanges("html_tbody_col", "< HTML> < TBODY> < COL SPAN=999999999>");
  EXPECT_EQ("'< HTML> < TBODY> < COL SPAN=999999999>'", annotation());
}

TEST_F(HtmlAnnotationTest, WeirdAttrQuotes) {
  // Note that in the expected results, a space was inserted before
  // 'position:absolute' and before 'Windings'.  I think this is correct.
  //
  // TODO(jmarantz): check in Chrome.
  ValidateExpected("weird_attr_quotes",
                   "<DIV STYLE=\"top:214px; left:139px;\""
                   "position:absolute; font-size:26px;\">"
                   "<NOBR><SPAN STYLE=\"font-family:\"Wingdings 2\";\">"
                   "</SPAN></NOBR></DIV>",
                   "<DIV STYLE=\"top:214px; left:139px;\" "
                   "position:absolute; font-size:26px;\">"
                   "<NOBR><SPAN STYLE=\"font-family:\" Wingdings 2\";\">"
                   "</SPAN></NOBR></DIV>");
  EXPECT_EQ(
      "+DIV:STYLE=\"top:214px; left:139px;\",position:absolute;,"
      "font-size:26px;\" +NOBR "
      "+SPAN:STYLE=\"font-family:\",Wingdings,2\";\" "
      "-SPAN(e) -NOBR(e) -DIV(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, Misc) {
  //
  // 1. This is <B>bold, <I>bold italic, </b>italic, </i>normal text
  // 2. <P>This is a <A>link<P>More
  // 3. <P><FONT>a<P>b</FONT>
  // 7. <img title=="><script>alert('foo')</script>">
  // 8. < HTML> < TBODY> < COL SPAN=999999999>
  // 9. <DIV STYLE="top:214px; left:139px; position:absolute; font-size:26px;">
  //    <NOBR><SPAN STYLE="font-family:"Wingdings 2";"></SPAN></NOBR></DIV>
  // 10. <a href="http://www.cnn.com/"' title="cnn.com">cnn</a>
  // 11. do <![if !supportLists]>not<![endif]> lose this text
  // 12. <table><tr><td>row1<tr><td>row2</td>
  // 13. <table><tr><td>foo<td>bar<tr><td>baz<td>boo</table>
  // 14. <p>The quick <strong>brown fox</strong></p>\njumped over the\n
  //     <p>lazy</strong> dog.</p>
  // 15. <p> paragraph <h1> heading </h1>
  // 16. <a href="h">1<a>2</a></a>
  ValidateNoChanges("quote_balance",
                    "<img title=\"><script>alert('foo')"
                    "</script>\">");
  EXPECT_EQ("+img:title=\"><script>alert('foo')</script>\" -img(i)",
            annotation());
}

TEST_F(HtmlAnnotationTest, DoubleEquals) {
  // Note that the attr-value is not in fact a quoted string.  The second
  // "=" begins the attr-value and its terminated by the ">".  The script
  // is not in the quote.  The closing quote and > are stray and rendered
  // as characters in our DOM.  We are byte accurate.  This behavior
  // was hand-confirmed as consistent with Chrome by typing
  //      data:text/html,<img title=="><script>alert('foo')</script>">
  // into the URL bar on 12/13/2011.  The "alert" popped up which is
  // consistent with the dom annotation below.
  ValidateNoChanges("double_equals",
                    "<img title==\"><script>alert('foo')</script>\">");
  EXPECT_EQ("+img:title==\" -img(i) +script 'alert('foo')' -script(e) '\">'",
            annotation());
}

TEST_F(HtmlAnnotationTest, AttrEqStartWithSlash) {
  // Note the "/>" here does *not* briefly end the 'body'; it's part of the
  // attribute.  Verified with chrome using
  // data:text/html,<body title=/>hello</body>
  ValidateNoChanges("attr_eq_starts_with_slash", "<body title=/>1</body>");
  EXPECT_EQ("+body:title=/ '1' -body(e)", annotation());
}

TEST_F(HtmlAnnotationTest, AttrEqEndsWithSlash) {
  // Note again the "/>" here does *not* briefly end the 'body'; it's part of
  // the attribute.  Verified with chrome using
  // data:text/html,<body title=x/>hello</body>
  ValidateNoChanges("attr_eq_ends_with_slash", "<body title=x/></body>");
  EXPECT_EQ("+body:title=x/ -body(e)", annotation());
}

TEST_F(HtmlAnnotationTest, AttrNameStartingWithEqAfterNameWithoutValue) {
  // The '/' ends the name "title", and "=x" is the name of a second
  // attribute.  Both are written back as two attributes.
  ValidateNoChanges("attr_name_starts_with_eq", "<div title/=x></div>");
  EXPECT_EQ("+div:title,=x -div(e)", annotation());
  ResetAnnotation();

  // Likewise when the second name is "=" alone, here with the value "x".
  ValidateNoChanges("attr_name_is_eq", "<div title/==x></div>");
  EXPECT_EQ("+div:title,==x -div(e)", annotation());
  ResetAnnotation();

  // A space after the '/' is not needed to keep the two apart.
  ValidateExpected("attr_name_starts_with_eq_after_space",
                   "<div title/ =x></div>", "<div title/=x></div>");
  EXPECT_EQ("+div:title,=x -div(e)", annotation());
}

TEST_F(HtmlAnnotationTest, AttrNameStartingWithEqAfterValueOrTagName) {
  // After a value, or directly after the tag name, a space is written.
  ValidateNoChanges("attr_name_starts_with_eq_after_value",
                    "<a id=\"b\" =x></a><a id=b =x></a><a =x></a>");
}

TEST_F(HtmlAnnotationTest, TableForm) {
  ValidateNoChanges("table_form", "<table><form><input></table><input></form>");
  EXPECT_EQ(
      "+table +form +input -input(i) -form(u) -table(e)"
      " +input -input(i) '</form>'",
      annotation());
}

TEST_F(HtmlAnnotationTest, ComplexQuotedAttribute) {
  ValidateNoChanges("complex_quoted_attr",
                    "<div x='\\'><img onload=alert(42)"
                    "src=http://json.org/img/json160.gif>'></div>");
  EXPECT_EQ(
      "+div:x='\\' "
      "+img:onload=alert(42)src=http://json.org/img/json160.gif "
      "-img(i) ''>' -div(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, DivNbsp) {
  ValidateNoChanges("div_nbsp",
                    "<div&nbsp &nbsp style=\\-\\mo\\z\\-b\\i\\nd\\in\\g:\\url("
                    "//business\\i\\nfo.co.uk\\/labs\\/xbl\\/xbl\\.xml\\#xss)"
                    ">");
  // A tag name runs to whitespace, '/' or '>', as in browsers, so this is
  // an element named "div&nbsp", not text.
  EXPECT_EQ(
      "+div&nbsp:&nbsp,style=\\-\\mo\\z\\-b\\i\\nd\\in\\g:\\url(//business\\i"
      "\\nfo.co.uk\\/labs\\/xbl\\/xbl\\.xml\\#xss) -div&nbsp(u)",
      annotation());
}

TEST_F(HtmlAnnotationTest, ExtraQuote) {
  ValidateExpected(
      "extra_quote",
      "<a href=\"http://www.cnn.com/\"' title=\"cnn.com\">cnn</a>",
      "<a href=\"http://www.cnn.com/\" ' title=\"cnn.com\">cnn</a>");
}

TEST_F(HtmlAnnotationTest, TrNesting) {
  ValidateNoChanges("nesting", "<tr><td><tr a=b><td c=d></td></tr>");
  EXPECT_EQ("+tr +td -td(a) -tr(a) +tr:a=b +td:c=d -td(e) -tr(e)",
            annotation());
}

TEST_F(HtmlAnnotationTest, AttrEndingWithOpenAngle) {
  ValidateNoChanges("weird_attr", "<script src=foo<bar>Content");
  EXPECT_EQ("+script:src=foo<bar 'Content' -script(u)", annotation());
}

TEST_F(HtmlAnnotationTest, ScriptQuirkBasic) {
  ValidateNoChanges("script_quirk_1",
                    "<script><!--<script></script>a</script>b");
  EXPECT_EQ("+script '<!--<script></script>a' -script(e) 'b'", annotation());

  ResetAnnotation();
  ValidateNoChanges("script_quirk_2", "<script><!--</script>a</script>b");
  EXPECT_EQ("+script '<!--' -script(e) 'a</script>b'", annotation());

  ResetAnnotation();
  ValidateNoChanges("script_quirk_3", "<script><script></script>a</script>b");
  EXPECT_EQ("+script '<script>' -script(e) 'a</script>b'", annotation());

  ResetAnnotation();
  ValidateNoChanges("script_quirk_4",
                    "<script><!--<script>--></script>a</script>b");
  EXPECT_EQ("+script '<!--<script>-->' -script(e) 'a</script>b'", annotation());
}

// Cross-ported from pagespeed-optimizer (We-Amp/pagespeed-optimizer)
// html_parse_test.cc, where the lexer tracks this with the
// HtmlCommentEscapeState enum that this change adopts.
TEST_F(HtmlAnnotationTest, ScriptDoubleEscapedCommentState) {
  // WHATWG script double-escape: <script> inside <script><!-- ... enters a
  // second escape level.  The first </script> only pops back to the comment
  // level, --> clears both levels, and the final </script> closes the
  // element, so everything up to it stays script literal text.
  ValidateNoChanges("script_double_escaped_state",
                    "<script><!--<script>var y = 1;</script>--></script>");
  EXPECT_EQ("+script '<!--<script>var y = 1;</script>-->' -script(e)",
            annotation());
}

TEST_F(HtmlAnnotationTest, ScriptDoubleEscapingMultipleCloses) {
  // The inner </script> exits only the double-escaped level, so the outer
  // script element stays open until the second </script>; <p>after</p> is
  // parsed as HTML.
  ValidateNoChanges("script_double_escaping_multiple_closes",
                    "<script><!--<script>inner code</script>outer code"
                    "</script><p>after</p>");
  EXPECT_EQ(
      "+script '<!--<script>inner code</script>outer code' -script(e)"
      " +p 'after' -p(e)",
      annotation());
}

TEST_F(HtmlAnnotationTest, ScriptQuirkCloseAttr) {
  // HTML5 script parsing is weird in that </script> actually gets attribute
  // parsing.
  ValidateExpected("script_quirk_close", "<script></script a=\"foo>\">Bar",
                   "<script></script>Bar");
  EXPECT_EQ("+script -script(e) 'Bar'", annotation());

  ResetAnnotation();
  ValidateExpected("script_quirk_close2",
                   "<script></script a=\"foo>\" bar=\'>' bax>Bar",
                   "<script></script>Bar");
  EXPECT_EQ("+script -script(e) 'Bar'", annotation());

  ResetAnnotation();
  ValidateExpected("script_quirk_close_slash",
                   "<script></script a=\"foo>\"/>Bar", "<script></script>Bar");
  EXPECT_EQ("+script -script(e) 'Bar'", annotation());
}

TEST_F(HtmlAnnotationTest, ScriptQuirkBriefClose) {
  // HTML5 script parsing --- closing </style />
  ValidateExpected("script_quirk_close_brief", "<script></script/>Bar",
                   "<script></script>Bar");
  EXPECT_EQ("+script -script(e) 'Bar'", annotation());

  ResetAnnotation();
  ValidateExpected("script_quirk_close_brief", "<script></script /foo>Bar",
                   "<script></script>Bar");
  EXPECT_EQ("+script -script(e) 'Bar'", annotation());
}

// As for </script, the end tag of the other literal tags is complete as soon
// as its name is followed by white space or '/', and the rest of the tag is
// dropped.
TEST_F(HtmlAnnotationTest, LiteralElementsEndLikeScript) {
  ValidateExpected("textarea_close_newline", "<textarea>a</textarea\n>c",
                   "<textarea>a</textarea>c");
  EXPECT_EQ("+textarea 'a' -textarea(e) 'c'", annotation());

  ResetAnnotation();
  ValidateExpected("style_close_space", "<style>a{}</STYLE >Bar",
                   "<style>a{}</style>Bar");
  EXPECT_EQ("+style 'a{}' -style(e) 'Bar'", annotation());

  ResetAnnotation();
  ValidateExpected("title_close_slash", "<title>a</title/>Bar",
                   "<title>a</title>Bar");
  EXPECT_EQ("+title 'a' -title(e) 'Bar'", annotation());

  ResetAnnotation();
  ValidateExpected("iframe_close_attr", "<iframe></iframe a=\"foo>\">Bar",
                   "<iframe></iframe>Bar");
  EXPECT_EQ("+iframe -iframe(e) 'Bar'", annotation());

  // A longer name is not the end tag.
  ResetAnnotation();
  ValidateNoChanges("xmp_close_longer_name", "<xmp></xmpx ></xmp>");
}

// TODO(jmarantz): fix this case; we lose the stray "=".
// TEST_F(HtmlAnnotationTest, StrayEq) {
//   ValidateNoChanges("stray_eq", "<a href='foo.html'=>b</a>");
//   EXPECT_EQ("+a:href=foo.html -a(e)", annotation());
// }

TEST_F(HtmlAnnotationTest, FlushDoesNotBreakCharacterBlock) {
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<div></div>");  // will get flushed.
  html_parse_.ParseText("bytes:");       // will not get flushed till the end.
  html_parse_.Flush();
  html_parse_.ParseText(":more:");
  html_parse_.Flush();
  html_parse_.ParseText(":still more:");
  html_parse_.Flush();
  html_parse_.ParseText(":final bytes:");
  html_parse_.FinishParse();
  EXPECT_STREQ(
      "+div -div(e)[F][F][F] 'bytes::more::still more::final bytes:'[F]",
      annotation());
}

TEST_F(HtmlAnnotationTest, FlushDoesNotBreakScriptTag) {
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<script>");
  html_parse_.Flush();
  html_parse_.ParseText("a=b;");
  html_parse_.Flush();
  html_parse_.ParseText("c=d;");
  html_parse_.Flush();
  html_parse_.ParseText("</scr");
  html_parse_.Flush();
  html_parse_.ParseText("ipt><script>");
  html_parse_.Flush();
  html_parse_.ParseText("e=f;");
  html_parse_.Flush();
  html_parse_.ParseText("g=h;");
  // No explicit </script> but the lexer will help us close it.
  html_parse_.FinishParse();
  EXPECT_STREQ(
      "[F][F][F][F] +script 'a=b;c=d;' -script(e)[F][F]"
      " +script 'e=f;g=h;' -script(u)[F]",  // "(u)" for unclosed.
      annotation());
}

TEST_F(HtmlAnnotationTest, FlushDoesNotBreakScriptTagWithComment) {
  SetupWriter();
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<script>");
  html_parse_.InsertComment("c1");
  html_parse_.Flush();
  html_parse_.ParseText("a=b;");
  html_parse_.Flush();
  html_parse_.ParseText("</script><script>");
  html_parse_.InsertComment("c2");
  html_parse_.Flush();
  html_parse_.ParseText("</script>");
  html_parse_.FinishParse();
  EXPECT_STREQ("[F][F] +script 'a=b;' -script(e)[F] +script -script(e)[F]",
               annotation());
  EXPECT_STREQ("<!--c1--><script>a=b;</script><!--c2--><script></script>",
               output_buffer_);
}

TEST_F(HtmlAnnotationTest, FlushDoesNotBreakStyleTag) {
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<style>");
  html_parse_.Flush();
  html_parse_.ParseText(".blue {color: ");
  html_parse_.Flush();
  html_parse_.ParseText("blue;}");
  html_parse_.Flush();
  html_parse_.ParseText("</style>");
  html_parse_.FinishParse();
  EXPECT_STREQ("[F][F][F] +style '.blue {color: blue;}' -style(e)[F]",
               annotation());
}

TEST_F(HtmlAnnotationTest, UnclosedScriptOnly) {
  SetupWriter();
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<script>");
  html_parse_.FinishParse();

  // Note that we will get an EndElement callback.  See -script(u) in
  // annotation. However we will not insert a </script> in the output, since
  // there was none in the input.
  EXPECT_STREQ("+script -script(u)[F]", annotation());
  EXPECT_STREQ("<script>", output_buffer_);
}

TEST_F(HtmlAnnotationTest, UnclosedScriptOnlyWithFlush) {
  SetupWriter();
  annotation_.set_annotate_flush(true);
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<script>");
  html_parse_.Flush();
  html_parse_.FinishParse();

  // Note that we will get an EndElement callback.  See -script(u) in
  // annotation. However we will not insert a </script> in the output, since
  // there was none in the input.
  EXPECT_STREQ("[F] +script -script(u)[F]", annotation());
  EXPECT_STREQ("<script>", output_buffer_);
}

TEST_F(HtmlAnnotationTest, NulInAttrName) {
  // Tests that we don't crash with an embedded NUL in an attribute name.
  // Without '%compare-lengths' in html_name.gperf, this would fail when built
  // with asan.
  SetupWriter();
  html_parse_.StartParse("http://test.com/nul_in_attr.html");
  html_parse_.ParseText("<img src");
  html_parse_.ParseText(StringPiece("\0", 1));
  html_parse_.ParseText("file:-1675375991 />");
  html_parse_.FinishParse();
}

TEST_F(HtmlParseTest, MakeName) {
  EXPECT_EQ(0, HtmlTestingPeer::symbol_table_size(&html_parse_));

  // Empty names are a corner case that we hope does not crash.  Note
  // that empty-string atoms are special-cased in the symbol table
  // and require no new allocated bytes.
  {
    HtmlName empty = html_parse_.MakeName("");
    EXPECT_EQ(0, HtmlTestingPeer::symbol_table_size(&html_parse_));
    EXPECT_EQ(HtmlName::kNotAKeyword, empty.keyword());
    EXPECT_EQ("", empty.value());
  }

  // When we make a name using its enum, there should be no symbol table growth.
  HtmlName body_symbol = html_parse_.MakeName(HtmlName::kBody);
  EXPECT_EQ(0, HtmlTestingPeer::symbol_table_size(&html_parse_));
  EXPECT_EQ(HtmlName::kBody, body_symbol.keyword());

  // When we make a name using the canonical form (all-lower-case) there
  // should still be no symbol table growth.
  HtmlName body_canonical = html_parse_.MakeName("body");
  EXPECT_EQ(0, HtmlTestingPeer::symbol_table_size(&html_parse_));
  EXPECT_EQ(HtmlName::kBody, body_canonical.keyword());

  // But when we introduce a new capitalization, we want to retain the
  // case, even though we do html keyword matching.  We will have to
  // store the new form in the symbol table so we'll be allocating
  // some bytes, including the nul terminator.
  HtmlName body_new_capitalization = html_parse_.MakeName("Body");
  EXPECT_EQ(4, HtmlTestingPeer::symbol_table_size(&html_parse_));
  EXPECT_EQ(HtmlName::kBody, body_new_capitalization.keyword());

  // Make a name out of something that is not a keyword.
  // This should also increase the symbol-table size.
  HtmlName non_keyword = html_parse_.MakeName("hiybbprqag");
  EXPECT_EQ(14, HtmlTestingPeer::symbol_table_size(&html_parse_));
  EXPECT_EQ(HtmlName::kNotAKeyword, non_keyword.keyword());

  // Empty names are a corner case that we hope does not crash.  Note
  // that empty-string atoms are special-cased in the symbol table
  // and require no new allocated bytes.
  {
    HtmlName empty = html_parse_.MakeName("");
    EXPECT_EQ(14, HtmlTestingPeer::symbol_table_size(&html_parse_));
    EXPECT_EQ(HtmlName::kNotAKeyword, empty.keyword());
    EXPECT_EQ("", empty.value());
  }
}

// bug 2508140 : <noscript> in <head>
TEST_F(HtmlParseTestNoBody, NoscriptInHead) {
  // Some real websites (ex: google.com) have <noscript> in the <head> even
  // though this is technically illegal according to the HTML4 spec.
  // We should support the case in use.
  ValidateNoChanges(
      "noscript_in_head",
      "<head><noscript><title>You don't have JS enabled :(</title>"
      "</noscript></head>");
}

TEST_F(HtmlParseTestNoBody, NoCaseFold) {
  // Case folding is off by default.  However, we don't keep the
  // closing-tag separate in the IR so we will always make that
  // match.
  ValidateExpected("no_case_fold",
                   "<DiV><Other xY='AbC' Href='dEf'>Hello</OTHER></diV>",
                   "<DiV><Other xY='AbC' Href='dEf'>Hello</Other></DiV>");
  // Despite the fact that we retain case, in our IR, and the cases did not
  // match between opening and closing tags, there should be no messages
  // warning about unmatched tags.
  EXPECT_EQ(0, message_handler_.TotalMessages());
}

TEST_F(HtmlParseTestNoBody, CaseFold) {
  SetupWriter();
  html_writer_filter_->set_case_fold(true);
  ValidateExpected("case_fold",
                   "<DiV><Other xY='AbC' Href='dEf'>Hello</OTHER></diV>",
                   "<div><other xy='AbC' href='dEf'>Hello</other></div>");
}

// Bool that is auto-initialized to false
class Bool {
 public:
  Bool() : value_(false) {}
  Bool(bool value) : value_(value) {}  // Copy constructor // NOLINT
  bool Test() const { return value_; }

 private:
  bool value_;
};

// Class simply keeps track of which handlers have been called.
class HandlerCalledFilter : public HtmlFilter {
 public:
  HandlerCalledFilter() : enabled_value_(true) {}

  void StartDocument() override { called_start_document_ = true; }
  void EndDocument() override { called_end_document_ = true; }
  void StartElement(HtmlElement* element) override {
    called_start_element_ = true;
  }
  void EndElement(HtmlElement* element) override { called_end_element_ = true; }
  void Cdata(HtmlCdataNode* cdata) override { called_cdata_ = true; }
  void Comment(HtmlCommentNode* comment) override { called_comment_ = true; }
  void IEDirective(HtmlIEDirectiveNode* directive) override {
    called_ie_directive_ = true;
  }
  void Characters(HtmlCharactersNode* characters) override {
    called_characters_ = true;
  }
  void Directive(HtmlDirectiveNode* directive) override {
    called_directive_ = true;
  }
  void Flush() override { called_flush_ = true; }

  void DetermineEnabled(GoogleString* disabled_reason) override {
    set_is_enabled(enabled_value_);
  }

  bool CanModifyUrls() override { return false; }
  ScriptUsage GetScriptUsage() const override { return kNeverInjectsScripts; }

  void SetEnabled(bool enabled_value) { enabled_value_ = enabled_value; }
  const char* Name() const override { return "HandlerCalled"; }

  Bool called_start_document_;
  Bool called_end_document_;
  Bool called_start_element_;
  Bool called_end_element_;
  Bool called_cdata_;
  Bool called_comment_;
  Bool called_ie_directive_;
  Bool called_characters_;
  Bool called_directive_;
  Bool called_flush_;

 private:
  bool enabled_value_;

  HandlerCalledFilter(const HandlerCalledFilter&) = delete;
  HandlerCalledFilter& operator=(const HandlerCalledFilter&) = delete;
};

class HandlerCalledTest : public HtmlParseTest {
 protected:
  HandlerCalledTest() {
    html_parse_.AddFilter(&handler_called_filter_);
    first_event_listener_ = new HandlerCalledFilter();
    second_event_listener_ = new HandlerCalledFilter();
    html_parse_.add_event_listener(first_event_listener_);
    html_parse_.add_event_listener(second_event_listener_);
  }

  HandlerCalledFilter handler_called_filter_;
  HandlerCalledFilter* first_event_listener_;
  HandlerCalledFilter* second_event_listener_;

 private:
  HandlerCalledTest(const HandlerCalledTest&) = delete;
  HandlerCalledTest& operator=(const HandlerCalledTest&) = delete;
};

// Check that StartDocument and EndDocument were called for filters.
TEST_F(HandlerCalledTest, StartEndDocumentCalled) {
  Parse("start_end_document_called", "");
  EXPECT_TRUE(handler_called_filter_.called_start_document_.Test());
  EXPECT_TRUE(handler_called_filter_.called_end_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_end_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_end_document_.Test());
}

// Check that StartDocument and EndDocument were called for filters.
TEST_F(HandlerCalledTest, StartEndDocumentWithFilterDisabled) {
  handler_called_filter_.SetEnabled(false);
  Parse("start_end_document_called", "");
  EXPECT_FALSE(handler_called_filter_.called_start_document_.Test());
  EXPECT_FALSE(handler_called_filter_.called_end_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_end_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_end_document_.Test());

  handler_called_filter_.SetEnabled(true);
  Parse("start_end_document_called", "");
  EXPECT_TRUE(handler_called_filter_.called_start_document_.Test());
  EXPECT_TRUE(handler_called_filter_.called_end_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(first_event_listener_->called_end_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_start_document_.Test());
  EXPECT_TRUE(second_event_listener_->called_end_document_.Test());
}

TEST_F(HandlerCalledTest, StartEndElementCalled) {
  Parse("start_end_element_called", "<p>...</p>");
  EXPECT_TRUE(handler_called_filter_.called_start_element_.Test());
  EXPECT_TRUE(handler_called_filter_.called_end_element_.Test());
  EXPECT_TRUE(first_event_listener_->called_start_element_.Test());
  EXPECT_TRUE(first_event_listener_->called_end_element_.Test());
  EXPECT_TRUE(second_event_listener_->called_start_element_.Test());
  EXPECT_TRUE(second_event_listener_->called_end_element_.Test());
}

TEST_F(HandlerCalledTest, CdataCalled) {
  // A CDATA section is one in SVG content; in HTML content browsers read
  // "<![CDATA[" as a bogus comment.
  Parse("cdata_called", "<svg><![CDATA[...]]></svg>");
  // Looks like a directive, but isn't.
  EXPECT_FALSE(handler_called_filter_.called_directive_.Test());
  EXPECT_TRUE(handler_called_filter_.called_cdata_.Test());
  EXPECT_FALSE(first_event_listener_->called_directive_.Test());
  EXPECT_TRUE(first_event_listener_->called_cdata_.Test());
  EXPECT_FALSE(second_event_listener_->called_directive_.Test());
  EXPECT_TRUE(second_event_listener_->called_cdata_.Test());
}

TEST_F(HandlerCalledTest, CommentCalled) {
  Parse("comment_called", "<!--...-->");
  EXPECT_TRUE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_comment_.Test());
}

TEST_F(HandlerCalledTest, IEDirectiveCalled1) {
  Parse("ie_directive_called", "<!--[if IE]>...<![endif]-->");
  // Looks like a comment, but isn't.
  EXPECT_FALSE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(handler_called_filter_.called_ie_directive_.Test());
  EXPECT_FALSE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_ie_directive_.Test());
  EXPECT_FALSE(second_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_ie_directive_.Test());
}

TEST_F(HandlerCalledTest, IEDirectiveCalled2) {
  // See http://github.com/apache/incubator-pagespeed-mod/issues/136 and
  // http://msdn.microsoft.com/en-us/library/ms537512(VS.85).aspx#dlrevealed
  Parse("ie_directive_called", "<!--[if lte IE 8]>...<![endif]-->");
  EXPECT_FALSE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(handler_called_filter_.called_ie_directive_.Test());
  EXPECT_FALSE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_ie_directive_.Test());
  EXPECT_FALSE(second_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_ie_directive_.Test());
}

TEST_F(HandlerCalledTest, IEDirectiveCalled3) {
  Parse("ie_directive_called", "<!--[if false]>...<![endif]-->");
  EXPECT_FALSE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(handler_called_filter_.called_ie_directive_.Test());
  EXPECT_FALSE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_ie_directive_.Test());
  EXPECT_FALSE(second_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_ie_directive_.Test());
}

// Downlevel-revealed commments normally look like <![if foo]>...<![endif]>.
// However, although most (non-IE) browsers will ignore those, they're
// technically not valid, so some sites use the below trick (which is valid
// HTML, and still works for IE).  For an explanation, see
// http://en.wikipedia.org/wiki/Conditional_comment#
// Downlevel-revealed_conditional_comment
TEST_F(HandlerCalledTest, IEDirectiveCalledRevealedOpen) {
  Parse("ie_directive_called", "<!--[if !IE]><!-->");
  EXPECT_FALSE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(handler_called_filter_.called_ie_directive_.Test());
  EXPECT_FALSE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_ie_directive_.Test());
  EXPECT_FALSE(second_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_ie_directive_.Test());
}
TEST_F(HandlerCalledTest, IEDirectiveCalledRevealedClose) {
  Parse("ie_directive_called", "<!--<![endif]-->");
  EXPECT_FALSE(handler_called_filter_.called_comment_.Test());
  EXPECT_TRUE(handler_called_filter_.called_ie_directive_.Test());
  EXPECT_FALSE(first_event_listener_->called_comment_.Test());
  EXPECT_TRUE(first_event_listener_->called_ie_directive_.Test());
  EXPECT_FALSE(second_event_listener_->called_comment_.Test());
  EXPECT_TRUE(second_event_listener_->called_ie_directive_.Test());
}

// Unit tests for event-list manipulation.  In these tests, we do not parse
// HTML input text, but instead create two 'Characters' nodes and use the
// event-list manipulation methods and make sure they render as expected.
class EventListManipulationTest : public HtmlParseTest {
 protected:
  EventListManipulationTest() {}

  void SetUp() override {
    HtmlParseTest::SetUp();
    static const char kUrl[] = "http://html.parse.test/event_list_test.html";
    ASSERT_TRUE(html_parse_.StartParse(kUrl));
    node1_ = html_parse_.NewCharactersNode(nullptr, "1");
    HtmlTestingPeer::AddEvent(&html_parse_,
                              new HtmlCharactersEvent(node1_, -1));
    node2_ = html_parse_.NewCharactersNode(nullptr, "2");
    node3_ = html_parse_.NewCharactersNode(nullptr, "3");
    // Note: the last 2 are not added in SetUp.
  }

  void TearDown() override {
    html_parse_.FinishParse();
    HtmlParseTest::TearDown();
  }

  void CheckExpected(const GoogleString& expected) {
    SetupWriter();
    html_parse()->ApplyFilter(html_writer_filter_.get());
    EXPECT_EQ(expected, output_buffer_);
  }

  HtmlCharactersNode* node1_;
  HtmlCharactersNode* node2_;
  HtmlCharactersNode* node3_;

 private:
  EventListManipulationTest(const EventListManipulationTest&) = delete;
  EventListManipulationTest& operator=(const EventListManipulationTest&) =
      delete;
};

TEST_F(EventListManipulationTest, TestReplace) {
  EXPECT_TRUE(html_parse_.ReplaceNode(node1_, node2_));
  CheckExpected("2");
}

TEST_F(EventListManipulationTest, TestInsertNodeBeforeNode) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  html_parse_.InsertNodeBeforeNode(node1_, node2_);
  CheckExpected("21");
  html_parse_.InsertNodeBeforeNode(node1_, node3_);
  CheckExpected("231");
}

TEST_F(EventListManipulationTest, TestInsertNodeAfterNode) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  html_parse_.InsertNodeAfterNode(node1_, node2_);
  CheckExpected("12");
  html_parse_.InsertNodeAfterNode(node1_, node3_);
  CheckExpected("132");
}

TEST_F(EventListManipulationTest, TestInsertNodeBeforeCurrent) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  html_parse_.InsertNodeBeforeCurrent(node2_);
  // Current is left at queue_.end() after the AddEvent.
  CheckExpected("12");

  HtmlTestingPeer::SetCurrent(&html_parse_, node1_);
  html_parse_.InsertNodeBeforeCurrent(node3_);
  CheckExpected("312");
}

TEST_F(EventListManipulationTest, TestInsertNodeAfterCurrent) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::SetCurrent(&html_parse_, node1_);
  html_parse_.InsertNodeAfterCurrent(node2_);
  // Note that if we call CheckExpected here it will mutate current_.
  html_parse_.InsertNodeAfterCurrent(node3_);
  CheckExpected("123");
}

TEST_F(EventListManipulationTest, TestDeleteOnly) {
  html_parse_.DeleteNode(node1_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestDeleteFirst) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  html_parse_.DeleteNode(node1_);
  CheckExpected("23");
  html_parse_.DeleteNode(node2_);
  CheckExpected("3");
  html_parse_.DeleteNode(node3_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestDeleteLast) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  html_parse_.DeleteNode(node3_);
  CheckExpected("12");
  html_parse_.DeleteNode(node2_);
  CheckExpected("1");
  html_parse_.DeleteNode(node1_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestDeleteMiddle) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  html_parse_.DeleteNode(node2_);
  CheckExpected("13");
}

// Note that an unconditionally sanity check runs after every
// filter, verifying that all the parent-pointers are correct.
// CheckExpected applies the HtmlWriterFilter, so it runs the
// parent-pointer check.
TEST_F(EventListManipulationTest, TestAddParentToSequence) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node3_, div));
  CheckExpected("<div>123</div>");

  // Now interpose a span between the div and the Characters nodes.
  HtmlElement* span = html_parse_.NewElement(div, HtmlName::kSpan);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node2_, span));
  CheckExpected("<div><span>12</span>3</div>");

  // Next, add an HTML block above the div.  Note that we pass 'div' in as
  // both 'first' and 'last'.
  HtmlElement* html = html_parse_.NewElement(nullptr, HtmlName::kHtml);
  EXPECT_TRUE(html_parse_.AddParentToSequence(div, div, html));
  CheckExpected("<html><div><span>12</span>3</div></html>");
}

TEST_F(EventListManipulationTest, TestPrependChild) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.InsertNodeBeforeCurrent(div);
  CheckExpected("1<div></div>");

  html_parse_.PrependChild(div, node2_);
  CheckExpected("1<div>2</div>");
  html_parse_.PrependChild(div, node3_);
  CheckExpected("1<div>32</div>");

  // TODO(sligocki): Test with elements that don't explicitly end like image.
}

TEST_F(EventListManipulationTest, TestAppendChild) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.InsertNodeBeforeCurrent(div);
  CheckExpected("1<div></div>");

  html_parse_.AppendChild(div, node2_);
  CheckExpected("1<div>2</div>");
  html_parse_.AppendChild(div, node3_);
  CheckExpected("1<div>23</div>");

  // TODO(sligocki): Test with elements that don't explicitly end like image.
}

TEST_F(EventListManipulationTest, TestAddParentToSequenceDifferentParents) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node2_, div));
  CheckExpected("<div>12</div>");
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  CheckExpected("<div>12</div>3");
  EXPECT_FALSE(html_parse_.AddParentToSequence(node2_, node3_, div));
}

TEST_F(EventListManipulationTest, TestDeleteGroup) {
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node2_, div));
  CheckExpected("<div>12</div>");
  html_parse_.DeleteNode(div);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestMoveElementIntoParent1) {
  HtmlElement* head = html_parse_.NewElement(nullptr, HtmlName::kHead);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, head));
  CheckExpected("<head>1</head>");
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node2_, node2_, div));
  CheckExpected("<head>1</head><div>2</div>");
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  CheckExpected("<head>1</head><div>2</div>3");
  HtmlTestingPeer::SetCurrent(&html_parse_, div);
  EXPECT_TRUE(html_parse_.MoveCurrentInto(head));
  CheckExpected("<head>1<div>2</div></head>3");
}

TEST_F(EventListManipulationTest, TestMoveElementIntoParent2) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* head = html_parse_.NewElement(nullptr, HtmlName::kHead);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, head));
  CheckExpected("<head>1</head>");
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  CheckExpected("<head>1</head>23");
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node3_, node3_, div));
  CheckExpected("<head>1</head>2<div>3</div>");
  HtmlTestingPeer::SetCurrent(&html_parse_, div);
  EXPECT_TRUE(html_parse_.MoveCurrentInto(head));
  CheckExpected("<head>1<div>3</div></head>2");
  EXPECT_TRUE(html_parse_.DeleteSavingChildren(div));
  CheckExpected("<head>13</head>2");
  EXPECT_TRUE(html_parse_.DeleteSavingChildren(head));
  CheckExpected("132");
}

TEST_F(EventListManipulationTest, TestDeleteSavingChildrenEnd) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, div));
  CheckExpected("<div>1</div>");
  EXPECT_TRUE(html_parse_.DeleteSavingChildren(div));
  CheckExpected("1");
}

TEST_F(EventListManipulationTest, TestMoveCurrentBefore) {
  // Setup events.
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node2_, div));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  CheckExpected("<div>12</div>3");
  HtmlTestingPeer::SetCurrent(&html_parse_, node3_);

  // Test MoveCurrentBefore().
  EXPECT_TRUE(html_parse_.MoveCurrentBefore(node2_));
  CheckExpected("<div>132</div>");

#ifdef NDEBUG
  // Test that current_ pointing to end() does not crash in non-debug build.
  // In debug build, there is a LOG(DFATAL), so we cannot run this.
  // NOTE: We do not expect this case ever to happen in normal code.
  EXPECT_FALSE(html_parse_.MoveCurrentBefore(node2_));
  CheckExpected("<div>132</div>");
#endif

  // Test that current_ pointing to a containing object will not work.
  HtmlElement* span = html_parse_.NewElement(nullptr, HtmlName::kSpan);
  EXPECT_TRUE(html_parse_.AddParentToSequence(div, div, span));
  CheckExpected("<span><div>132</div></span>");
  HtmlTestingPeer::SetCurrent(&html_parse_, span);

  EXPECT_FALSE(html_parse_.MoveCurrentBefore(node2_));
  CheckExpected("<span><div>132</div></span>");
}

// Template content is inert: no node is moved into, out of or across a
// <template>, and the refused move leaves the events as they were.
TEST_F(EventListManipulationTest, TestMoveCurrentIntoRefusesTemplateBoundary) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* head = html_parse_.NewElement(nullptr, HtmlName::kHead);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, head));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* style = html_parse_.NewElement(nullptr, HtmlName::kStyle);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node2_, node2_, style));
  HtmlElement* templ = html_parse_.NewElement(nullptr, HtmlName::kTemplate);
  EXPECT_TRUE(html_parse_.AddParentToSequence(style, style, templ));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node3_, node3_, div));
  CheckExpected(
      "<head>1</head><template><style>2</style></template><div>3</div>");
  EXPECT_EQ(templ, NearestTemplateAncestor(style));
  EXPECT_EQ(templ, NearestTemplateAncestor(node2_));
  EXPECT_EQ(nullptr, NearestTemplateAncestor(templ));
  EXPECT_EQ(nullptr, NearestTemplateAncestor(div));

  // Out of the template.
  HtmlTestingPeer::SetCurrent(&html_parse_, style);
  EXPECT_FALSE(html_parse_.MoveCurrentInto(head));
  // Into the template.
  HtmlTestingPeer::SetCurrent(&html_parse_, div);
  EXPECT_FALSE(html_parse_.MoveCurrentInto(templ));
  CheckExpected(
      "<head>1</head><template><style>2</style></template><div>3</div>");

  // Outside any template the move still happens.
  HtmlTestingPeer::SetCurrent(&html_parse_, div);
  EXPECT_TRUE(html_parse_.MoveCurrentInto(head));
  CheckExpected("<head>1<div>3</div></head><template><style>2</style>"
                "</template>");
}

TEST_F(EventListManipulationTest,
       TestMoveCurrentBeforeRefusesTemplateBoundary) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* script = html_parse_.NewElement(nullptr, HtmlName::kScript);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, script));
  HtmlElement* templ = html_parse_.NewElement(nullptr, HtmlName::kTemplate);
  EXPECT_TRUE(html_parse_.AddParentToSequence(script, script, templ));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* style = html_parse_.NewElement(nullptr, HtmlName::kStyle);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node2_, node2_, style));
  CheckExpected("<template><script>1</script></template><style>2</style>");

  // Before a node inside the template.
  HtmlTestingPeer::SetCurrent(&html_parse_, style);
  EXPECT_FALSE(html_parse_.MoveCurrentBefore(script));
  CheckExpected("<template><script>1</script></template><style>2</style>");

  // Before the template itself, which is outside it, is fine.
  HtmlTestingPeer::SetCurrent(&html_parse_, style);
  EXPECT_TRUE(html_parse_.MoveCurrentBefore(templ));
  CheckExpected("<style>2</style><template><script>1</script></template>");
}

class TextElementMoveTest : public EventListManipulationTest {
 protected:
  void CheckBoundary(HtmlName::Keyword keyword) {
    HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
    HtmlElement* head = html_parse_.NewElement(nullptr, HtmlName::kHead);
    EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, head));
    HtmlTestingPeer::AddEvent(&html_parse_,
                              new HtmlCharactersEvent(node2_, -1));
    HtmlElement* style = html_parse_.NewElement(nullptr, HtmlName::kStyle);
    EXPECT_TRUE(html_parse_.AddParentToSequence(node2_, node2_, style));
    HtmlElement* text = html_parse_.NewElement(nullptr, keyword);
    EXPECT_TRUE(html_parse_.AddParentToSequence(style, style, text));
    HtmlTestingPeer::AddEvent(&html_parse_,
                              new HtmlCharactersEvent(node3_, -1));
    HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
    EXPECT_TRUE(html_parse_.AddParentToSequence(node3_, node3_, div));
    const GoogleString name(text->name_str());
    const GoogleString before = StrCat(
        "<head>1</head><", name, "><style>2</style></", name, "><div>3</div>");
    CheckExpected(before);
    EXPECT_TRUE(IsSometimesLiteralElement(text));
    EXPECT_FALSE(IsSometimesLiteralElement(style));
    EXPECT_EQ(text, NearestSometimesLiteralAncestor(style));
    EXPECT_EQ(text, NearestSometimesLiteralAncestor(node2_));
    EXPECT_EQ(nullptr, NearestSometimesLiteralAncestor(text));
    EXPECT_EQ(nullptr, NearestSometimesLiteralAncestor(div));

    // Out of the element, into it, and before a node inside it.
    HtmlTestingPeer::SetCurrent(&html_parse_, style);
    EXPECT_FALSE(html_parse_.MoveCurrentInto(head));
    EXPECT_FALSE(html_parse_.MoveCurrentBefore(node1_));
    HtmlTestingPeer::SetCurrent(&html_parse_, div);
    EXPECT_FALSE(html_parse_.MoveCurrentInto(text));
    EXPECT_FALSE(html_parse_.MoveCurrentBefore(style));
    CheckExpected(before);

    // Outside any such element the move still happens.
    HtmlTestingPeer::SetCurrent(&html_parse_, div);
    EXPECT_TRUE(html_parse_.MoveCurrentInto(head));
    CheckExpected(StrCat("<head>1<div>3</div></head><", name,
                         "><style>2</style></", name, ">"));
  }
};

// Browsers read the content of <noscript>, <noembed> and <noframes> as text
// (<noscript> when scripts run): no node is moved into, out of or across one,
// and the refused move leaves the events as they were.
TEST_F(TextElementMoveTest, Noscript) { CheckBoundary(HtmlName::kNoscript); }

// A move that stays inside the same <noscript> is still made.
TEST_F(TextElementMoveTest, MoveWithinTheSameNoscript) {
  HtmlTestingPeer::set_coalesce_characters(&html_parse_, false);
  HtmlElement* head = html_parse_.NewElement(nullptr, HtmlName::kHead);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node1_, node1_, head));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlElement* style = html_parse_.NewElement(nullptr, HtmlName::kStyle);
  EXPECT_TRUE(html_parse_.AddParentToSequence(node2_, node2_, style));
  HtmlElement* noscript = html_parse_.NewElement(nullptr, HtmlName::kNoscript);
  EXPECT_TRUE(html_parse_.AddParentToSequence(head, style, noscript));
  CheckExpected("<noscript><head>1</head><style>2</style></noscript>");
  HtmlTestingPeer::SetCurrent(&html_parse_, style);
  EXPECT_TRUE(html_parse_.MoveCurrentInto(head));
  CheckExpected("<noscript><head>1<style>2</style></head></noscript>");
}

TEST_F(TextElementMoveTest, Noembed) { CheckBoundary(HtmlName::kNoembed); }

TEST_F(TextElementMoveTest, Noframes) { CheckBoundary(HtmlName::kNoframes); }

TEST_F(EventListManipulationTest, TestCoalesceOnAdd) {
  CheckExpected("1");
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  CheckExpected("12");

  // this will coalesce node1 and node2 togethers.  So there is only
  // one node1_="12", and node2_ is gone.  Deleting node1_ will now
  // leave us empty
  html_parse_.DeleteNode(node1_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestCoalesceReleasesData) {
  CheckExpected("1");
  EXPECT_TRUE(HtmlTestingPeer::LeafNodeHasData(node2_));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));

  // Applying a filter coalesces node2_ into node1_, marking node2_ dead.
  // The merged-away node must release its Data buffer at that point
  // at merge time, not hold it until end-of-parse.
  CheckExpected("12");
  EXPECT_FALSE(node2_->live());
  EXPECT_FALSE(HtmlTestingPeer::LeafNodeHasData(node2_));

  // The surviving node keeps the merged contents, and deleting it still
  // removes everything.
  EXPECT_TRUE(HtmlTestingPeer::LeafNodeHasData(node1_));
  html_parse_.DeleteNode(node1_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestCoalesceOnDelete) {
  CheckExpected("1");
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div, -1);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer testing_peer;
  testing_peer.SetNodeParent(node2_, div);
  html_parse_.CloseElement(div, HtmlElement::EXPLICIT_CLOSE, -1);
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node3_, -1));
  CheckExpected("1<div>2</div>3");

  // Removing the div, leaving the children intact...
  EXPECT_TRUE(html_parse_.DeleteSavingChildren(div));
  CheckExpected("123");

  // At this point, node1, node2, and node3 are automatically coalesced.
  // This means when we remove node1, all the content will disappear.
  html_parse_.DeleteNode(node1_);
  CheckExpected("");
}

TEST_F(EventListManipulationTest, TestHasChildren) {
  CheckExpected("1");
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div, -1);
  EXPECT_FALSE(html_parse_.HasChildrenInFlushWindow(div));
  HtmlTestingPeer::AddEvent(&html_parse_, new HtmlCharactersEvent(node2_, -1));
  HtmlTestingPeer testing_peer;
  testing_peer.SetNodeParent(node2_, div);

  // Despite having added a new element into the stream, the div is not
  // closed yet, so it's not recognized as a child.
  EXPECT_FALSE(html_parse_.HasChildrenInFlushWindow(div));

  html_parse_.CloseElement(div, HtmlElement::EXPLICIT_CLOSE, -1);
  EXPECT_TRUE(html_parse_.HasChildrenInFlushWindow(div));
  EXPECT_TRUE(html_parse_.DeleteNode(node2_));
  EXPECT_FALSE(html_parse_.HasChildrenInFlushWindow(div));
}

TEST_F(EventListManipulationTest, AppendComment) {
  html_parse_.InsertComment("hello");
  CheckExpected("1<!--hello-->");
}

TEST_F(EventListManipulationTest, AppendCommentWithEscaping) {
  html_parse_.InsertComment("<i>hello</i> <!--world-->");
  CheckExpected("1<!--&lt;i&gt;hello&lt;/i&gt; &lt;!--world--&gt;-->");
}

TEST_F(EventListManipulationTest, CommentBeforeDiv1) {
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div, -1);
  html_parse_.InsertComment("hello");
  html_parse_.CloseElement(div, HtmlElement::EXPLICIT_CLOSE, -1);
  CheckExpected("1<!--hello--><div></div>");
}

TEST_F(EventListManipulationTest, CommentBeforeDiv2) {
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.InsertComment("hello");
  html_parse_.AddElement(div, -1);
  html_parse_.CloseElement(div, HtmlElement::EXPLICIT_CLOSE, -1);
  CheckExpected("1<!--hello--><div></div>");
}

TEST_F(EventListManipulationTest, CommentAfterDiv) {
  HtmlElement* div = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div, -1);
  html_parse_.CloseElement(div, HtmlElement::EXPLICIT_CLOSE, -1);
  html_parse_.InsertComment("hello");
  CheckExpected("1<div></div><!--hello-->");
}

TEST_F(EventListManipulationTest, CommentAfterFirstDiv) {
  HtmlElement* div1 = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div1, -1);
  html_parse_.CloseElement(div1, HtmlElement::EXPLICIT_CLOSE, -1);
  HtmlElement* div2 = html_parse_.NewElement(nullptr, HtmlName::kDiv);
  html_parse_.AddElement(div2, -1);
  html_parse_.CloseElement(div2, HtmlElement::EXPLICIT_CLOSE, -1);
  HtmlTestingPeer::SetCurrent(&html_parse_, div1);
  html_parse_.InsertComment("hello");
  CheckExpected("1<div></div><!--hello--><div></div>");
}

class InsertCommentOnFirstDivFilter : public EmptyHtmlFilter {
 public:
  InsertCommentOnFirstDivFilter(bool at_start, HtmlParse* parse)
      : html_parse_(parse), at_start_(at_start), first_(true) {}

  void StartDocument() override { first_ = true; }
  void StartElement(HtmlElement* element) override { Insert(true, element); }
  void EndElement(HtmlElement* element) override { Insert(false, element); }
  const char* Name() const override { return "InsertCommentOnFirstDivFilter"; }

 private:
  void Insert(bool at_start, HtmlElement* element) {
    if (first_ && (at_start == at_start_) &&
        (element->keyword() == HtmlName::kDiv)) {
      html_parse_->InsertComment("hello");
      first_ = false;
    }
  }

 private:
  HtmlParse* html_parse_;
  bool at_start_;
  bool first_;

  InsertCommentOnFirstDivFilter(const InsertCommentOnFirstDivFilter&) = delete;
  InsertCommentOnFirstDivFilter& operator=(
      const InsertCommentOnFirstDivFilter&) = delete;
};

TEST_F(HtmlParseTestNoBody, CommentInsideFirstDiv) {
  InsertCommentOnFirstDivFilter insert_at_first_div(true, &html_parse_);
  html_parse_.AddFilter(&insert_at_first_div);
  SetupWriter();
  ValidateExpected("comment_inside_first_div", "1<div>2</div>3<div>4</div>5",
                   "1<!--hello--><div>2</div>3<div>4</div>5");
}

TEST_F(HtmlParseTestNoBody, CommentAfterFirstDiv) {
  InsertCommentOnFirstDivFilter insert_at_first_div(false, &html_parse_);
  html_parse_.AddFilter(&insert_at_first_div);
  SetupWriter();
  ValidateExpected("comment_inside_first_div", "1<div>2</div>3<div>4</div>5",
                   "1<div>2</div><!--hello-->3<div>4</div>5");
}

TEST_F(HtmlParseTestNoBody, InsertCommentFromEmpty) {
  html_parse_.InsertComment("hello");
  SetupWriter();
  html_parse()->ApplyFilter(html_writer_filter_.get());
  EXPECT_EQ("<!--hello-->", output_buffer_);
}

TEST_F(HtmlParseTestNoBody, InsertCommentFromFlushInLargeCharactersBlock) {
  SetupWriter();
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<style>bytes:");
  // This should be inserted before <style>.
  EXPECT_TRUE(html_parse_.InsertComment("FLUSH1"));
  html_parse_.Flush();
  html_parse_.ParseText(":more:");
  html_parse_.Flush();
  html_parse_.ParseText(":still more:");
  // We are inside a literal block, so it's not safe to insert a comment here.
  // This should not show up in output_buffer_.
  EXPECT_FALSE(html_parse_.InsertComment("FLUSH2"));
  html_parse_.Flush();
  html_parse_.ParseText(":final bytes:</style>");
  EXPECT_TRUE(html_parse_.InsertComment("FLUSH3"));
  html_parse_.FinishParse();

  EXPECT_EQ(
      "<!--FLUSH1--><style>bytes::more::still more::final bytes:</style>"
      "<!--FLUSH3-->",
      output_buffer_);
}

TEST_F(HtmlParseTestNoBody, InsertCommentFromFlushInEmptyCharactersBlock) {
  SetupWriter();
  html_parse_.StartParse("http://test.com/blank_flush.html");
  html_parse_.ParseText("<style>");
  // This should be inserted before <style>.
  EXPECT_TRUE(html_parse_.InsertComment("FLUSH1"));
  EXPECT_TRUE(html_parse_.InsertComment("FLUSH2"));
  html_parse_.Flush();
  html_parse_.ParseText("</style>");
  EXPECT_TRUE(html_parse_.InsertComment("FLUSH3"));
  html_parse_.FinishParse();

  EXPECT_EQ("<!--FLUSH1--><!--FLUSH2--><style></style><!--FLUSH3-->",
            output_buffer_);
}

// Unit tests for attribute manipulation.
// Goal is to make sure we don't (eg) read deallocated storage
// while manipulating attribute values.
class AttributeManipulationTest : public HtmlParseTest {
 protected:
  AttributeManipulationTest() {}

  void SetUp() override {
    HtmlParseTest::SetUp();
    static const char kUrl[] =
        "http://html.parse.test/attribute_manipulation_test.html";
    ASSERT_TRUE(html_parse_.StartParse(kUrl));
    node_ = html_parse_.NewElement(nullptr, HtmlName::kA);
    html_parse_.AddElement(node_, 0);
    html_parse_.AddAttribute(node_, HtmlName::kHref, "http://www.google.com/");
    node_->AddAttribute(html_parse_.MakeName(HtmlName::kId), "37",
                        HtmlElement::NO_QUOTE);
    node_->AddAttribute(html_parse_.MakeName(HtmlName::kClass), "search!",
                        HtmlElement::SINGLE_QUOTE);
    // Add a binary attribute (one without value).
    node_->AddAttribute(html_parse_.MakeName(HtmlName::kSelected),
                        StringPiece(), HtmlElement::NO_QUOTE);
    html_parse_.CloseElement(node_, HtmlElement::BRIEF_CLOSE, 0);
  }

  void TearDown() override {
    html_parse_.FinishParse();
    HtmlParseTest::TearDown();
  }

  void CheckExpected(const GoogleString& expected) {
    SetupWriter();
    html_parse_.ApplyFilter(html_writer_filter_.get());
    EXPECT_EQ(expected, output_buffer_);
  }

  int NumAttributes(HtmlElement* element) {
    int size = 0;
    const HtmlElement::AttributeList& attrs = element->attributes();
    for (HtmlElement::AttributeConstIterator i(attrs.begin()); i != attrs.end();
         ++i) {
      ++size;
    }

    return size;
  }

  HtmlElement::Attribute* AttributeAt(HtmlElement* element, int index) {
    int pos = 0;
    HtmlElement::AttributeList* attrs = element->mutable_attributes();
    for (HtmlElement::AttributeIterator i(attrs->begin()); i != attrs->end();
         ++i) {
      if (pos == index) {
        return i.Get();
      }
      ++pos;
    }
    return nullptr;
  }

  HtmlElement* node_;

 private:
  AttributeManipulationTest(const AttributeManipulationTest&) = delete;
  AttributeManipulationTest& operator=(const AttributeManipulationTest&) =
      delete;
};

TEST_F(AttributeManipulationTest, PropertiesAndDeserialize) {
  StringPiece google("http://www.google.com/");
  StringPiece number37("37");
  StringPiece search("search!");
  EXPECT_EQ(4, NumAttributes(node_));
  EXPECT_EQ(google, node_->AttributeValue(HtmlName::kHref));
  EXPECT_EQ(number37, node_->AttributeValue(HtmlName::kId));
  EXPECT_EQ(search, node_->AttributeValue(HtmlName::kClass));
  // Returns NULL for attributes that do not exist ...
  EXPECT_TRUE(nullptr == node_->AttributeValue(HtmlName::kNotAKeyword));
  // ... and for attributes which have no value.
  EXPECT_TRUE(nullptr == node_->AttributeValue(HtmlName::kSelected));
  // Returns NULL for attributes that do not exist.
  EXPECT_TRUE(nullptr == node_->FindAttribute(HtmlName::kNotAKeyword));
  // Returns an attribute reference for attributes without values.
  HtmlElement::Attribute* selected = node_->FindAttribute(HtmlName::kSelected);
  EXPECT_TRUE(nullptr != selected);
  EXPECT_TRUE(nullptr == selected->DecodedValueOrNull());
  EXPECT_EQ(google, node_->AttributeValue(HtmlName::kHref));
  EXPECT_EQ(number37, node_->AttributeValue(HtmlName::kId));
  EXPECT_EQ(search, node_->AttributeValue(HtmlName::kClass));
  EXPECT_EQ(google, node_->FindAttribute(HtmlName::kHref)->escaped_value());
  EXPECT_EQ(number37, node_->FindAttribute(HtmlName::kId)->escaped_value());
  EXPECT_EQ(search, node_->FindAttribute(HtmlName::kClass)->escaped_value());
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected />");
}

TEST_F(AttributeManipulationTest, AddAttribute) {
  html_parse_.AddAttribute(node_, HtmlName::kLang, "ENG-US");
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected lang=\"ENG-US\"/>");
}

TEST_F(AttributeManipulationTest, AddAttributeAfterEmptyUnquotedValue) {
  // An empty value followed by another attribute is written as alt="".
  node_->AddAttribute(html_parse_.MakeName(HtmlName::kAlt), "",
                      HtmlElement::NO_QUOTE);
  html_parse_.AddAttribute(node_, HtmlName::kLang, "ENG-US");
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected alt=\"\" lang=\"ENG-US\"/>");
}

TEST_F(AttributeManipulationTest, EmptyUnquotedValueBeforeBriefClose) {
  // An empty value right before "/>" is written as alt="".
  node_->AddAttribute(html_parse_.MakeName(HtmlName::kAlt), "",
                      HtmlElement::NO_QUOTE);
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected alt=\"\" />");
}

TEST_F(AttributeManipulationTest, DeleteAttributeBeforeNameStartingWithEq) {
  // A name without a value and a following name that starts with '=' stay
  // two attributes when the attribute between them is deleted.
  html_parse_.AddAttribute(node_, HtmlName::kLang, "ENG-US");
  node_->AddAttribute(html_parse_.MakeName("=x"), StringPiece(),
                      HtmlElement::NO_QUOTE);
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected lang=\"ENG-US\" =x />");
  node_->DeleteAttribute(HtmlName::kLang);
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected/=x />");
}

TEST_F(AttributeManipulationTest, DeleteAttribute) {
  node_->DeleteAttribute(HtmlName::kId);
  CheckExpected(
      "<a href=\"http://www.google.com/\" class='search!'"
      " selected />");
  node_->DeleteAttribute(HtmlName::kSelected);
  CheckExpected("<a href=\"http://www.google.com/\" class='search!'/>");
}

TEST_F(AttributeManipulationTest, ModifyAttribute) {
  HtmlElement::Attribute* href = node_->FindAttribute(HtmlName::kHref);
  EXPECT_TRUE(href != nullptr);
  href->SetValue("google");
  href->set_quote_style(HtmlElement::SINGLE_QUOTE);
  html_parse_.SetAttributeName(href, HtmlName::kSrc);
  CheckExpected("<a src='google' id=37 class='search!' selected />");
}

TEST_F(AttributeManipulationTest, SetValueWithSpaceUpgradesUnquotedAttribute) {
  // id=37 is unquoted.  Rewriting it to a value containing characters
  // outside the unquoted-attribute-value set must upgrade its quoting;
  // otherwise the serialized form silently splits the value into extra
  // attributes.
  HtmlElement::Attribute* id = node_->FindAttribute(HtmlName::kId);
  ASSERT_TRUE(id != nullptr);
  id->SetValue("37 extra=1");
  EXPECT_EQ(HtmlElement::DOUBLE_QUOTE, id->quote_style());
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=\"37 extra=1\""
      " class='search!' selected />");
}

TEST_F(AttributeManipulationTest, SetValueWithoutUnsafeCharsKeepsNoQuote) {
  // A value that stays within the unquoted-safe set keeps its quoting.
  HtmlElement::Attribute* id = node_->FindAttribute(HtmlName::kId);
  ASSERT_TRUE(id != nullptr);
  id->SetValue("38");
  EXPECT_EQ(HtmlElement::NO_QUOTE, id->quote_style());
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=38 class='search!' selected />");
}

TEST_F(AttributeManipulationTest, EscapedValueWithDoubleQuoteGetsSingleQuote) {
  // An escaped value carrying a literal double quote (but no single quote)
  // must be wrapped in single quotes, or the double quote would terminate
  // the attribute in the serialized form.
  HtmlElement::Attribute* id = node_->FindAttribute(HtmlName::kId);
  ASSERT_TRUE(id != nullptr);
  id->SetEscapedValue("37\"a b");
  EXPECT_EQ(HtmlElement::SINGLE_QUOTE, id->quote_style());
  CheckExpected(
      "<a href=\"http://www.google.com/\" id='37\"a b' class='search!'"
      " selected />");
}

TEST_F(AttributeManipulationTest, ModifyKeepAttribute) {
  HtmlElement::Attribute* href = node_->FindAttribute(HtmlName::kHref);
  EXPECT_TRUE(href != nullptr);
  // This apparently do-nothing call to SetValue exposed an allocation bug.
  href->SetValue(href->DecodedValueOrNull());
  href->set_quote_style(href->quote_style());
  href->set_name(href->name());
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected />");
}

TEST_F(AttributeManipulationTest, BadUrl) {
  EXPECT_FALSE(html_parse_.StartParse(")(*&)(*&(*"));

  // To avoid having the TearDown crash, restart the parse.
  html_parse_.StartParse("http://www.example.com");
}

TEST_F(AttributeManipulationTest, CloneElement) {
  HtmlElement* clone = html_parse_.CloneElement(node_);

  // The clone is identical (but not the same object).
  EXPECT_NE(clone, node_);
  EXPECT_EQ(HtmlName::kA, clone->keyword());
  EXPECT_EQ(node_->style(), clone->style());
  EXPECT_EQ(4, NumAttributes(clone));
  EXPECT_EQ(HtmlName::kHref, AttributeAt(clone, 0)->keyword());
  EXPECT_STREQ("http://www.google.com/",
               AttributeAt(clone, 0)->DecodedValueOrNull());
  EXPECT_EQ(HtmlName::kId, AttributeAt(clone, 1)->keyword());
  EXPECT_STREQ("37", AttributeAt(clone, 1)->DecodedValueOrNull());
  EXPECT_EQ(HtmlName::kClass, AttributeAt(clone, 2)->keyword());
  EXPECT_STREQ("search!", AttributeAt(clone, 2)->DecodedValueOrNull());
  EXPECT_EQ(HtmlName::kSelected, AttributeAt(clone, 3)->keyword());
  EXPECT_EQ(nullptr, AttributeAt(clone, 3)->DecodedValueOrNull());

  HtmlElement::Attribute* id = clone->FindAttribute(HtmlName::kId);
  ASSERT_TRUE(id != nullptr);
  id->SetValue("38");

  // Clone is not added initially, and the original is not touched.
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected />");

  // Looks sane when added.
  html_parse_.InsertNodeBeforeNode(node_, clone);
  CheckExpected(
      "<a href=\"http://www.google.com/\" id=38 class='search!'"
      " selected />"
      "<a href=\"http://www.google.com/\" id=37 class='search!'"
      " selected />");
}

TEST_F(HtmlParseTest, NoDisabledFilter) {
  std::vector<GoogleString> disabled_filters;
  ASSERT_TRUE(disabled_filters.empty());

  html_parse_.SetDynamicallyDisabledFilterList(&disabled_filters);

  DisableTestFilter filter("not_disabled_filter", true, "Ignored reason");
  html_parse_.AddFilter(&filter);

  Parse("not_disabled_filter", "<!-- Empty body -->");

  EXPECT_TRUE(disabled_filters.empty());
}

TEST_F(HtmlParseTest, DisabledFilters) {
  std::vector<GoogleString> disabled_filters;
  ASSERT_TRUE(disabled_filters.empty());

  html_parse_.SetDynamicallyDisabledFilterList(&disabled_filters);

  DisableTestFilter filter1("not_disabled_filter1", true, "Ignored reason");
  html_parse_.AddFilter(&filter1);

  DisableTestFilter disabled_filter1("disabled_filter1", false, "");
  html_parse_.AddFilter(&disabled_filter1);

  DisableTestFilter filter2("not_disabled_filter2", true, "Ignored reason");
  html_parse_.AddFilter(&filter2);

  DisableTestFilter disabled_filter2("disabled_filter2", false, "");
  html_parse_.AddFilter(&disabled_filter2);

  DisableTestFilter filter3("not_disabled_filter3", true, "Ignored reason");
  html_parse_.AddFilter(&filter3);

  Parse("disabled_filter", "<!-- Empty body -->");

  EXPECT_THAT(disabled_filters,
              UnorderedElementsAre(disabled_filter1.ExpectedDisabledMessage(),
                                   disabled_filter2.ExpectedDisabledMessage()));
}

TEST_F(HtmlParseTest, DisabledFilterWithReason) {
  std::vector<GoogleString> disabled_filters;
  ASSERT_TRUE(disabled_filters.empty());
  html_parse_.SetDynamicallyDisabledFilterList(&disabled_filters);

  const GoogleString disabled_reason("Some reason");
  DisableTestFilter filter("disabled_filter_with_reason", false,
                           disabled_reason);
  html_parse_.AddFilter(&filter);

  Parse("disabled_filter_with_reason", "<!-- Empty body -->");

  EXPECT_THAT(disabled_filters,
              UnorderedElementsAre(filter.ExpectedDisabledMessage()));
}

class DisableFilterOnBody : public EmptyHtmlFilter {
 public:
  DisableFilterOnBody(HtmlFilter* filter_to_disable, HtmlParse* parse)
      : filter_to_disable_(filter_to_disable), html_parse_(parse) {}

  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kBody) {
      filter_to_disable_->set_is_enabled(false);
      HtmlTestingPeer::set_buffer_events(html_parse_, false);
    }
  }
  const char* Name() const override { return "DisableFilterOnBody"; }

 private:
  HtmlFilter* filter_to_disable_;
  HtmlParse* html_parse_;
};

class CountingCallbacksFilter : public EmptyHtmlFilter {
 public:
  CountingCallbacksFilter()
      : num_start_elements_(0), num_end_elements_(0), num_char_elements_(0) {}
  int num_start_elements() const { return num_start_elements_; }
  int num_end_elements() const { return num_end_elements_; }
  int num_char_elements() const { return num_char_elements_; }

 protected:
  void StartDocument() override {
    num_start_elements_ = 0;
    num_end_elements_ = 0;
    num_char_elements_ = 0;
  }

  void StartElement(HtmlElement* element) override { ++num_start_elements_; }

  void EndElement(HtmlElement* element) override { ++num_end_elements_; }

  void Characters(HtmlCharactersNode* characters) override {
    ++num_char_elements_;
  }

  const char* Name() const override { return "CountingCallbacksFilter"; }

 private:
  int num_start_elements_;
  int num_end_elements_;
  int num_char_elements_;

  CountingCallbacksFilter(const CountingCallbacksFilter&) = delete;
  CountingCallbacksFilter& operator=(const CountingCallbacksFilter&) = delete;
};

TEST_F(HtmlParseTest, BufferEventsOnEventListener) {
  CountingCallbacksFilter counter_that_stays_enabled;
  CountingCallbacksFilter counter_to_disable;
  html_parse_.AddFilter(&counter_that_stays_enabled);
  html_parse_.AddFilter(&counter_to_disable);
  html_parse_.add_event_listener(
      new DisableFilterOnBody(&counter_to_disable, &html_parse_));
  static const char kInput[] =
      "<html><head><title>foo</title><body>hello, world</body></html>";
  const StringPiece kInputPiece(kInput, STATIC_STRLEN(kInput));
  for (int i = 0, n = STATIC_STRLEN(kInput); i < n; ++i) {
    counter_to_disable.set_is_enabled(true);
    html_parse_.StartParse(
        absl::StrFormat("http://example.com/doc_%d.html", i));
    HtmlTestingPeer::set_buffer_events(&html_parse_, true);
    html_parse_.ParseText(kInputPiece.substr(0, i));
    html_parse_.Flush();
    html_parse_.ParseText(kInputPiece.substr(i));
    html_parse_.FinishParse();
    EXPECT_EQ(0, counter_to_disable.num_start_elements());
    EXPECT_EQ(0, counter_to_disable.num_end_elements());
    EXPECT_EQ(0, counter_to_disable.num_char_elements());
    EXPECT_EQ(4, counter_that_stays_enabled.num_start_elements());
    EXPECT_EQ(4, counter_that_stays_enabled.num_end_elements());
    EXPECT_EQ(2, counter_that_stays_enabled.num_char_elements());
  }
}

// Past the pass-through point the rest of a document is not parsed: it is
// written exactly as it came in, as characters.
class PassThroughCounter : public CountingCallbacksFilter {
 public:
  PassThroughCounter() : num_comments_(0) {}
  int num_comments() const { return num_comments_; }

 protected:
  void StartDocument() override {
    CountingCallbacksFilter::StartDocument();
    num_comments_ = 0;
  }
  void Comment(HtmlCommentNode* comment) override { ++num_comments_; }

 private:
  int num_comments_;
};

class HtmlPassThroughTest : public HtmlParseTestNoBodyNoHtml {
 protected:
  HtmlPassThroughTest() { html_parse_.AddFilter(&counter_); }

  // Parses input in pieces of at most piece bytes, flushing after each, with
  // the rest passed through after limit bytes.
  void ParseInPieces(StringPiece input, int64 limit, size_t piece) {
    SetupWriter();
    html_parse_.set_pass_through_after(limit);
    html_parse_.StartParse("http://example.com/large.html");
    for (size_t at = 0; at < input.size(); at += piece) {
      html_parse_.ParseText(input.substr(at, piece));
      html_parse_.Flush();
    }
    html_parse_.FinishParse();
  }

  PassThroughCounter counter_;
};

const char kPassThroughHead[] =
    "<!doctype html><html><head><title>Notes</title>"
    "<style>p { margin: 0 }</style></head><body><div><p class=first>One";
const char kPassThroughTail[] =
    "<p>Two<br><!-- note 3 --><pre>  four  </pre>"
    "<script>if (a < b) { c(); }</script><p>Five</div></body></html>";

TEST_F(HtmlPassThroughTest, NothingPastTheLimitIsParsed) {
  const GoogleString head = kPassThroughHead;
  const GoogleString input = StrCat(head, kPassThroughTail);
  ParseInPieces(input, head.size(), input.size());
  EXPECT_EQ(input, output_buffer_);
  EXPECT_TRUE(html_parse_.passing_through());
  // html, head, title, style, body, div and p: the tail adds no element,
  // comment or end tag; the open elements are closed without output.
  EXPECT_EQ(7, counter_.num_start_elements());
  EXPECT_EQ(0, counter_.num_comments());
}

TEST_F(HtmlPassThroughTest, TheRestIsWrittenAsItCameWhereverTheLimitFalls) {
  const GoogleString input = StrCat(kPassThroughHead, kPassThroughTail);
  for (size_t limit = 0; limit <= input.size(); ++limit) {
    for (size_t piece : {static_cast<size_t>(1), input.size()}) {
      ParseInPieces(input, limit, piece);
      EXPECT_EQ(input, output_buffer_)
          << "limit " << limit << " piece " << piece;
    }
  }
}

TEST_F(HtmlPassThroughTest, TheLimitIsTakenBetweenTokens) {
  const GoogleString head = kPassThroughHead;
  const GoogleString input = StrCat(head, kPassThroughTail);
  // In the middle of a tag: that element is still parsed, the next is not.
  ParseInPieces(input, head.size() + 1, input.size());
  EXPECT_EQ(input, output_buffer_);
  EXPECT_EQ(8, counter_.num_start_elements());
  // In the middle of a script: all of the script is parsed, nothing after it.
  const size_t script = input.find("if (a");
  ASSERT_NE(GoogleString::npos, script);
  ParseInPieces(input, script, 3);
  EXPECT_EQ(input, output_buffer_);
  EXPECT_EQ(11, counter_.num_start_elements());
  EXPECT_EQ(1, counter_.num_comments());
}

TEST_F(HtmlPassThroughTest, APageWithinTheLimitIsParsedWhole) {
  const GoogleString input = StrCat(kPassThroughHead, kPassThroughTail);
  ParseInPieces(input, input.size(), 5);
  EXPECT_EQ(input, output_buffer_);
  EXPECT_FALSE(html_parse_.passing_through());
  EXPECT_EQ(12, counter_.num_start_elements());
  EXPECT_EQ(1, counter_.num_comments());
  // And at the page limit every port uses.
  ParseInPieces(input, kHtmlPageLimitBytes, 5);
  EXPECT_EQ(input, output_buffer_);
  EXPECT_FALSE(html_parse_.passing_through());
  EXPECT_EQ(12, counter_.num_start_elements());
}

// Past the nesting cap the element that would go deeper is not created, and
// it and the rest of the page are written as they came, wherever the input is
// cut into pieces: nothing after the cap is lost.
TEST_F(HtmlPassThroughTest, ContentPastTheNestingCapIsWritten) {
  const int kDepth = HtmlLexer::kMaxNestingDepth;
  GoogleString input = "<html><body>";
  for (int i = 0; i < kDepth + 100; ++i) {
    input += "<span>";
  }
  input += "inside";
  for (int i = 0; i < kDepth + 100; ++i) {
    input += "</span>";
  }
  input += "<p>after</p><script>a()</script></body></html>";
  for (size_t piece :
       {static_cast<size_t>(1), static_cast<size_t>(7), input.size()}) {
    ParseInPieces(input, -1, piece);
    EXPECT_EQ(input, output_buffer_) << "piece " << piece;
    EXPECT_TRUE(html_parse_.passing_through());
    // html, body and the spans up to the cap.
    EXPECT_EQ(kDepth, counter_.num_start_elements()) << "piece " << piece;
  }
}

// The element at the cap can be brief-closed or a literal element: neither is
// created, and nothing is closed or read as its content.
TEST_F(HtmlPassThroughTest, ElementAtTheNestingCapIsWrittenAsText) {
  const int kDepth = HtmlLexer::kMaxNestingDepth;
  GoogleString open, close;
  for (int i = 0; i < kDepth; ++i) {
    open += "<div>";
    close += "</div>";
  }
  for (const char* at_cap :
       {"<x/>y", "<textarea><b>z</b></textarea>", "<br>w"}) {
    const GoogleString input = StrCat(open, at_cap, close, "<p>after</p>");
    ParseInPieces(input, -1, input.size());
    EXPECT_EQ(input, output_buffer_) << at_cap;
    EXPECT_EQ(kDepth, counter_.num_start_elements()) << at_cap;
  }
}

TEST_F(HtmlPassThroughTest, CommentsPastTheLimitAreNotNodes) {
  // A long run of comments costs a node each while it is parsed; past the
  // limit it costs one piece of text per call, however many comments.
  GoogleString input = "<html><body>";
  for (int i = 0; i < 5000; ++i) {
    StrAppend(&input, "<!-- note ", IntegerToString(i), " -->");
  }
  StrAppend(&input, "</body></html>");
  const size_t limit = 1000;
  const size_t piece = 100;
  ParseInPieces(input, limit, piece);
  EXPECT_EQ(input, output_buffer_);
  EXPECT_GT(counter_.num_comments(), 10);
  EXPECT_LT(counter_.num_comments(), 100);
  EXPECT_LE(counter_.num_char_elements(),
            static_cast<int>((input.size() - limit) / piece + 2));
}

// Checks that deleting nodes does not change the expected order of
// HTML parse events. We delete any node of del_node_type_, but we
// only delete it when we see a tag of type del_from_type_ (and
// del_from_start_tag indicates whether we do it when we see the start
// tag or the end tag of del_from_type). Can be configured to remove
// nodes using DeleteSavingChildren, DeleteNode, or
// MakeElementInvisible.
class DeleteNodesFilter : public CountingCallbacksFilter {
 public:
  explicit DeleteNodesFilter(HtmlParse* html_parse)
      : html_parse_(html_parse),
        delete_node_type_(HtmlName::kNotAKeyword),
        delete_from_type_(HtmlName::kNotAKeyword),
        delete_on_open_tag_(false),
        save_children_(true),
        make_invisible_(false),
        num_deleted_elements_(0),
        flushes_preventing_delete_(0) {}

  void set_delete_node_type(HtmlName::Keyword keyword) {
    delete_node_type_ = keyword;
  }

  void set_save_children(bool x) { save_children_ = x; }
  void set_make_invisible(bool x) { make_invisible_ = x; }

  void set_delete_from_type(HtmlName::Keyword keyword) {
    delete_from_type_ = keyword;
  }

  void set_delete_on_open_tag(bool del_from_start) {
    delete_on_open_tag_ = del_from_start;
  }

  int num_deleted_elements() const { return num_deleted_elements_; }
  int flushes_preventing_delete() const { return flushes_preventing_delete_; }

 protected:
  void StartDocument() override {
    pending_deletes_.clear();
    num_deleted_elements_ = 0;
    flushes_preventing_delete_ = 0;
    // Note: we do not clear save_children_ or make_invisible_ here because
    // we re-use these settings when repeating tests with different flush
    // windows.
  }

  void StartElement(HtmlElement* element) override {
    CountingCallbacksFilter::StartElement(element);
    if (element->keyword() == delete_node_type_) {
      pending_deletes_.push_back(element);
    }
    if (delete_on_open_tag_ && element->keyword() == delete_from_type_) {
      DeleteElements();
    }
  }

  void EndElement(HtmlElement* element) override {
    CountingCallbacksFilter::EndElement(element);
    if (!delete_on_open_tag_ && element->keyword() == delete_from_type_) {
      DeleteElements();
    }
  }

  void Flush() override {
    // We can't delete an element that has been flushed.
    for (int i = 0, n = pending_deletes_.size(); i < n; ++i) {
      ++flushes_preventing_delete_;
    }
    pending_deletes_.clear();
  }

  const char* Name() const override { return "DeleteNodesFilter"; }

 private:
  void DeleteElements() {
    for (auto element : pending_deletes_) {
      bool success =
          make_invisible_
              ? html_parse_->MakeElementInvisible(element)
              : (save_children_ ? html_parse_->DeleteSavingChildren(element)
                                : html_parse_->DeleteNode(element));
      if (success) {
        ++num_deleted_elements_;
      }
    }
    pending_deletes_.clear();
  }

  HtmlParse* html_parse_;
  std::vector<HtmlElement*> pending_deletes_;
  HtmlName::Keyword delete_node_type_;
  HtmlName::Keyword delete_from_type_;
  bool delete_on_open_tag_;
  bool save_children_;
  bool make_invisible_;
  int num_deleted_elements_;
  int flushes_preventing_delete_;

  DeleteNodesFilter(const DeleteNodesFilter&) = delete;
  DeleteNodesFilter& operator=(const DeleteNodesFilter&) = delete;
};

class HtmlParseDeleteTest : public HtmlParseTest {
 protected:
  HtmlParseDeleteTest()
      : delete_filter_(html_parse()), total_successes_(0), total_failures_(0) {
    html_parse()->AddFilter(&delete_filter_);
    SetupWriter();
  }

  void DeleteTest(StringPiece input,
                  StringPiece expected_output_if_deletes_worked) {
    for (int i = 0, n = input.size(); i < n; ++i) {
      ParseWithFlush(input, i);
      if (delete_filter_.num_deleted_elements() != 0) {
        EXPECT_STREQ(expected_output_if_deletes_worked, output_buffer_)
            << " flush " << i;
        ++total_successes_;
      } else {
        EXPECT_STREQ(input, output_buffer_) << " flush " << i;
        ++total_failures_;
      }
      output_buffer_.clear();
    }
  }

  DeleteNodesFilter delete_filter_;
  int total_successes_;
  int total_failures_;
};

TEST_F(HtmlParseDeleteTest, DeleteAtStartAcrossFlush) {
  delete_filter_.set_delete_on_open_tag(true);
  delete_filter_.set_save_children(false);
  delete_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_filter_.set_delete_from_type(HtmlName::kDiv);
  const StringPiece kInput("1<div id=a>hello</div>2");
  DeleteTest(kInput, "12");

  // We can utilize the infrastructure in DeferCurrentNode to make it
  // possible to delete nodes from their StartElement even if their
  // EndElement is not in the flush window
  EXPECT_EQ(0, total_failures_);

  // If the both the StartElement and EndElement are visible, then
  // we should successfully eliminate the div and its contents.  That
  // will happen every time.
  EXPECT_EQ(kInput.size(), total_successes_);
}

TEST_F(HtmlParseDeleteTest, DeleteAtEndAcrossFlush) {
  delete_filter_.set_delete_on_open_tag(false);
  delete_filter_.set_save_children(false);
  delete_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_filter_.set_delete_from_type(HtmlName::kDiv);
  DeleteTest("1<div id=a>hello</div>2", "12");

  // If the flush happened in the middle of the div, then we will
  // fail.  That will happen at least sometimes.
  EXPECT_LT(0, total_failures_);

  // If the both the StartElement and EndElement are visible, then
  // we should successfully eliminate the div and its contents.  That
  // will happen at least sometimes.
  EXPECT_LT(0, total_successes_);
}

TEST_F(HtmlParseDeleteTest, InvisibleAtStart) {
  delete_filter_.set_delete_on_open_tag(true);
  delete_filter_.set_make_invisible(true);
  delete_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_filter_.set_delete_from_type(HtmlName::kDiv);
  const StringPiece kInput("1<div id=a>hello</div>2");
  DeleteTest(kInput, "1hello2");

  // It is always possible to make nodes invisible as long as their
  // StartElement has not been flushed.
  EXPECT_EQ(0, total_failures_);
  EXPECT_EQ(kInput.size(), total_successes_);
}

TEST_F(HtmlParseDeleteTest, InvisibleAtEnd) {
  delete_filter_.set_delete_on_open_tag(false);
  delete_filter_.set_make_invisible(true);
  delete_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_filter_.set_delete_from_type(HtmlName::kDiv);
  DeleteTest("1<div id=a>hello</div>2", "1hello2");

  // If the flush happened in the middle of the div, then we will
  // fail.  That will happen at least sometimes.
  EXPECT_LT(0, total_failures_);

  // If the both the StartElement and EndElement are visible, then
  // we should successfully eliminate the div and its contents.  That
  // will happen at least sometimes.
  EXPECT_LT(0, total_successes_);
}

class EventListOrderTest : public HtmlParseTest {
 protected:
  EventListOrderTest() : delete_nodes_filter_(&html_parse_) {
    html_parse_.AddFilter(&delete_nodes_filter_);
  }

  bool AddBody() const override { return false; }
  bool AddHtmlTags() const override { return false; }

  DeleteNodesFilter delete_nodes_filter_;

 private:
  EventListOrderTest(const EventListOrderTest&) = delete;
  EventListOrderTest& operator=(const EventListOrderTest&) = delete;
};

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledOnOpen) {
  delete_nodes_filter_.set_delete_on_open_tag(true);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kDiv);
  ValidateExpected("delete_saving_children_open",
                   "<div><p>1</p></div><span>2</span>",
                   "<p>1</p><span>2</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledOnClose) {
  delete_nodes_filter_.set_delete_on_open_tag(false);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kDiv);
  ValidateExpected("delete_saving_children_close",
                   "<div><p>1</p></div><span>2</span>",
                   "<p>1</p><span>2</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledInner) {
  delete_nodes_filter_.set_delete_on_open_tag(true);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kP);
  ValidateExpected("delete_saving_children_inner",
                   "<div><p>1</p></div><span>2</span>",
                   "<p>1</p><span>2</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledOuter) {
  delete_nodes_filter_.set_delete_on_open_tag(true);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kSpan);
  ValidateExpected("delete_saving_children_outer",
                   "<div><p>1</p></div><span>2</span>",
                   "<p>1</p><span>2</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledInnerMiddle) {
  delete_nodes_filter_.set_delete_on_open_tag(false);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kP);
  ValidateExpected("delete_saving_children_inner_middle",
                   "<div><p>1</p>2<span>3</span></div><span>4</span>",
                   "<p>1</p>2<span>3</span><span>4</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledInnerEnd) {
  delete_nodes_filter_.set_delete_on_open_tag(false);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kP);
  ValidateExpected("delete_saving_children_inner_end",
                   "<div><p>1</p></div><span>2</span>",
                   "<p>1</p><span>2</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 2);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledInnerDeep) {
  delete_nodes_filter_.set_delete_on_open_tag(false);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kP);
  ValidateExpected("delete_saving_children_inner_deep",
                   "<div><a><p>1</p>2<span>3</span></a></div><span>4</span>",
                   "<a><p>1</p>2<span>3</span></a><span>4</span>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 5);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

TEST_F(EventListOrderTest, DeleteSavingChildrenCalledOuterDistant) {
  delete_nodes_filter_.set_delete_on_open_tag(false);
  delete_nodes_filter_.set_delete_node_type(HtmlName::kDiv);
  delete_nodes_filter_.set_delete_from_type(HtmlName::kA);
  ValidateExpected("delete_saving_children_outer_distant",
                   "<div><p>1</p></div><span>2</span><a>3</a>",
                   "<p>1</p><span>2</span><a>3</a>");
  EXPECT_EQ(delete_nodes_filter_.num_start_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_end_elements(), 4);
  EXPECT_EQ(delete_nodes_filter_.num_char_elements(), 3);
  EXPECT_EQ(delete_nodes_filter_.num_deleted_elements(), 1);
}

// Filter to remove nodes during parsing and restore them sometime later.
class RestoreNodesFilter : public CountingCallbacksFilter {
 public:
  explicit RestoreNodesFilter(HtmlParse* html_parse)
      : html_parse_(html_parse),
        outstanding_deferred_elements_(0),
        num_deletes_(0),
        restore_on_open_(false) {}

  // Establishes the ID or text of an element to defer, and the ID of an
  // element to move after.
  void MoveOnStart(const char* id_or_text, const char* restore_point) {
    remove_map_[id_or_text] = restore_point;
  }

  void DeleteOnStart(const char* id_or_text) { delete_set_.insert(id_or_text); }

  void set_restore_on_open(bool restore) { restore_on_open_ = restore; }

  // Returns the number of nodes that have been deferred, but not yet restored.
  bool AllRestored() const { return restore_map_.empty(); }
  int outstanding_deferred_elements() const {
    return outstanding_deferred_elements_;
  }
  int num_deletes() const { return num_deletes_; }

 protected:
  void StartDocument() override {
    CountingCallbacksFilter::StartDocument();
    restore_map_.clear();
    outstanding_deferred_elements_ = 0;
    num_deletes_ = 0;
  }

  void Characters(HtmlCharactersNode* node) override {
    CountingCallbacksFilter::Characters(node);
    const GoogleString& text = node->contents();
    if (!MaybeRemoveNode(text, node) && !MaybeDeleteNode(text, node)) {
      MaybeRestoreNode(text);
    }
  }

  void StartElement(HtmlElement* element) override {
    CountingCallbacksFilter::StartElement(element);
    const char* id = FindId(element);
    if (id != nullptr) {
      if (!MaybeRemoveNode(id, element)) {
        MaybeDeleteNode(id, element);
      }
      if (restore_on_open_) {
        MaybeRestoreNode(id);
      }
    }
  }

  void EndElement(HtmlElement* element) override {
    CountingCallbacksFilter::EndElement(element);
    const char* id = FindId(element);
    if (id != nullptr && !restore_on_open_) {
      MaybeRestoreNode(id);
    }
  }
  const char* Name() const override { return "RestoreNodesFilter"; }

 private:
  using RestoreMap = std::map<GoogleString, HtmlNode*>;

  const char* FindId(HtmlElement* element) {
    const HtmlElement::Attribute* attr = element->FindAttribute("id");
    if (attr == nullptr) {
      return nullptr;
    }
    return attr->DecodedValueOrNull();
  }

  bool MaybeRemoveNode(const GoogleString& id, HtmlNode* node) {
    StringStringMap::iterator p = remove_map_.find(id);
    if (p != remove_map_.end()) {
      const GoogleString& restore_id = p->second;
      EXPECT_TRUE(restore_map_[restore_id] == nullptr);
      restore_map_[restore_id] = node;
      html_parse_->DeferCurrentNode();
      if (dynamic_cast<HtmlElement*>(node) != nullptr) {
        ++outstanding_deferred_elements_;
      }
      return true;
    }
    return false;
  }

  bool MaybeDeleteNode(const GoogleString& id, HtmlNode* node) {
    if (delete_set_.find(id) != delete_set_.end() &&
        html_parse_->DeleteNode(node)) {
      ++num_deletes_;
      return true;
    }
    return false;
  }

  void MaybeRestoreNode(const GoogleString& id) {
    RestoreMap::iterator p = restore_map_.find(id);
    if (p != restore_map_.end()) {
      HtmlNode* restore_node = p->second;
      html_parse_->RestoreDeferredNode(restore_node);
      restore_map_.erase(p);
      if (dynamic_cast<HtmlElement*>(restore_node) != nullptr) {
        --outstanding_deferred_elements_;
      }
    }
  }

  HtmlParse* html_parse_;
  StringStringMap remove_map_;
  StringSet delete_set_;
  RestoreMap restore_map_;
  int outstanding_deferred_elements_;
  int num_deletes_;
  bool restore_on_open_;

  RestoreNodesFilter(const RestoreNodesFilter&) = delete;
  RestoreNodesFilter& operator=(const RestoreNodesFilter&) = delete;
};

class HtmlRestoreTest : public HtmlParseTest {
 protected:
  HtmlRestoreTest()
      : upstream_writer_filter_(&html_parse_),
        upstream_writer_(&upstream_buffer_),
        restore_nodes_filter_(&html_parse_),
        expect_restored_(true) {
    // We are interested in the effect on deferring nodes on (a) the
    // filter that does the deferring, (b) upstream filters and (c)
    // downstream filters.  Downstream is covered by the normal
    // HtmlWriterFilter filter that gets installed by SetupWriter.
    // But Upstream is interesting too, especially when a FLUSH occurs
    // while a deferred node is open.  Sowe simply install another
    // writer filter before the RestoreNodesFilter, which should see
    // the input unmodified.
    html_parse_.AddFilter(&upstream_writer_filter_);
    html_parse_.AddFilter(&pre_counts_filter_);
    upstream_writer_filter_.set_writer(&upstream_writer_);
    html_parse_.AddFilter(&restore_nodes_filter_);
    html_parse_.AddFilter(&post_counts_filter_);
  }

  bool AddBody() const override { return false; }
  bool AddHtmlTags() const override { return false; }

  // Runs a test like ValidateExpected, but puts one or two Flush
  // calls at aribtrary points in the text, covering all n^2 places
  // to put the two flushes.
  //
  // Don't call this with an especially large 'before', otherwise the
  // time taken will grow quadratically.  Calling this with 70 byte
  // inputs appears to be OK, taking <300ms to run even in a debug build.
  void RunTestsWithManyFlushWindows(StringPiece before, StringPiece expected) {
    SetupWriter();
    int before_size = before.size();
    for (int flush1 = 0; flush1 < before_size; ++flush1) {
      for (int flush2 = flush1; flush2 < before_size; ++flush2) {
        GoogleString this_id =
            absl::StrFormat("http://test.com/%d_%d", flush1, flush2);
        html_parse_.StartParse(this_id);
        if (flush1 != 0) {
          html_parse_.ParseText(before.substr(0, flush1));
        }
        if (flush2 != flush1) {
          html_parse_.Flush();
          html_parse_.ParseText(before.substr(flush1, flush2 - flush1));
        }
        if (flush2 != before_size) {
          html_parse_.Flush();
          html_parse_.ParseText(before.substr(flush2));
        }
        html_parse_.FinishParse();
        ASSERT_STREQ(expected, output_buffer_) << this_id;
        output_buffer_.clear();
        ASSERT_STREQ(before, upstream_buffer_) << this_id;
        upstream_buffer_.clear();

        // If we expect that everything that was removed was restored, then the
        // start/end/char-counts should all match before and during
        // the RestoreNodes filter.
        if (expect_restored_) {
          EXPECT_TRUE(restore_nodes_filter_.AllRestored()) << this_id;
          if (restore_nodes_filter_.num_deletes() == 0) {
            ASSERT_EQ(pre_counts_filter_.num_start_elements(),
                      restore_nodes_filter_.num_start_elements())
                << this_id;
            ASSERT_EQ(pre_counts_filter_.num_end_elements(),
                      restore_nodes_filter_.num_end_elements())
                << this_id;
            ASSERT_EQ(pre_counts_filter_.num_start_elements(),
                      post_counts_filter_.num_start_elements())
                << this_id;
            ASSERT_EQ(pre_counts_filter_.num_end_elements(),
                      post_counts_filter_.num_end_elements())
                << this_id;
          }
          ASSERT_EQ(pre_counts_filter_.num_char_elements(),
                    restore_nodes_filter_.num_char_elements())
              << this_id;

          // We use ASSERT_GE here because some of the tests will result in
          // characters being coalesced on the defer or on the restore.
          ASSERT_GE(pre_counts_filter_.num_char_elements(),
                    post_counts_filter_.num_char_elements())
              << this_id;

          // Of course, start and end element count must be balanced,
          // as long as all deferred nodes were restored.
          ASSERT_EQ(restore_nodes_filter_.num_start_elements(),
                    (restore_nodes_filter_.num_end_elements() +
                     restore_nodes_filter_.num_deletes()))
              << this_id;
        } else {
          // Otherwise there will be an extra Start tag for every
          // unrestored element.
          EXPECT_FALSE(restore_nodes_filter_.AllRestored()) << this_id;
          ASSERT_EQ(restore_nodes_filter_.num_start_elements(),
                    (restore_nodes_filter_.num_end_elements() +
                     restore_nodes_filter_.outstanding_deferred_elements()))
              << this_id;
        }

        // Note that only the restore_nodes_filter itself can have mismatched
        // start/end callback-counts.  Filters running before or after that one
        // see a balanced set of callbacks.
        ASSERT_EQ(pre_counts_filter_.num_start_elements(),
                  pre_counts_filter_.num_end_elements())
            << this_id;
        ASSERT_EQ(post_counts_filter_.num_start_elements(),
                  post_counts_filter_.num_end_elements())
            << this_id;
      }
    }
  }

  void TestTwoFilters(const char* src1, const char* dest1, const char* src2,
                      const char* dest2, const char* node_to_delete,
                      StringPiece input, StringPiece expected) {
    RestoreNodesFilter restore_nodes_filter2(&html_parse_);
    html_parse_.AddFilter(&restore_nodes_filter2);
    SetupWriter();
    restore_nodes_filter_.MoveOnStart(src1, dest1);
    if (node_to_delete != nullptr) {
      restore_nodes_filter_.DeleteOnStart(node_to_delete);
    }
    restore_nodes_filter2.MoveOnStart(src2, dest2);
    RunTestsWithManyFlushWindows(input, expected);
  }

  HtmlWriterFilter upstream_writer_filter_;
  CountingCallbacksFilter pre_counts_filter_;
  StringWriter upstream_writer_;
  GoogleString upstream_buffer_;
  RestoreNodesFilter restore_nodes_filter_;
  CountingCallbacksFilter post_counts_filter_;
  bool expect_restored_;

 private:
  HtmlRestoreTest(const HtmlRestoreTest&) = delete;
  HtmlRestoreTest& operator=(const HtmlRestoreTest&) = delete;
};

TEST_F(HtmlRestoreTest, MoveAAfterB) {
  restore_nodes_filter_.MoveOnStart("a", "b");  // moves div 'a' after div 'b'
  RunTestsWithManyFlushWindows(("0<div id=a>1<span>2</span>3</div>"
                                "4<div id=b>5<span>6</span></div>7"),
                               ("04<div id=b>5<span>6</span></div>"
                                "<div id=a>1<span>2</span>3</div>7"));
}

TEST_F(HtmlRestoreTest, MoveAAfterBUnclosed) {
  restore_nodes_filter_.MoveOnStart("a", "b");  // moves div 'a' after div 'b'
  RunTestsWithManyFlushWindows(
      ("0<div id=a>1<span>2</span>3</div>"
       "4<div id=b>5<span>6</span>7"),  // b unclosed, but lexer auto-closes it.
      // a now follows b, so b's end tag, omitted at the end of the input, is
      // written before it.
      ("04<div id=b>5<span>6</span>7</div>"
       "<div id=a>1<span>2</span>3</div>"));
}

TEST_F(HtmlRestoreTest, MoveAAfterNestedB) {
  restore_nodes_filter_.MoveOnStart("a", "b");  // moves div 'a' after div 'b'
  RunTestsWithManyFlushWindows(("0<div id=a>1<span>2</span>3</div>"
                                "4<div><div id=b>5<span>6</span></div>7</div>"),
                               ("04<div><div id=b>5<span>6</span></div>"
                                "<div id=a>1<span>2</span>3</div>7</div>"));
}

TEST_F(HtmlRestoreTest, MoveABAfterC) {
  restore_nodes_filter_.MoveOnStart("a", "c");
  restore_nodes_filter_.MoveOnStart("b", "a");
  RunTestsWithManyFlushWindows("0<img id=a />1<img id=b />2<img id=c />3",
                               "012<img id=c /><img id=a /><img id=b />3");
}

TEST_F(HtmlRestoreTest, MoveTextAfterDiv) {
  restore_nodes_filter_.MoveOnStart("start", "a");
  RunTestsWithManyFlushWindows("start<div id=a></div>",
                               "<div id=a></div>start");
}

TEST_F(HtmlRestoreTest, MoveDivAfterText) {
  restore_nodes_filter_.MoveOnStart("a", "hello");
  RunTestsWithManyFlushWindows("<div id=a></div>hello",
                               "hello<div id=a></div>");
}

TEST_F(HtmlRestoreTest, MoveTextfterText) {
  restore_nodes_filter_.MoveOnStart("one", "two");
  RunTestsWithManyFlushWindows("one<p>two", "<p>twoone");
}

TEST_F(HtmlRestoreTest, MoveStartWithEndNotVisibleAUnclosed) {
  message_handler_.AddPatternToSkipPrinting(
      "*Removed node <div id=a> (unclosed)*");
  SetupWriter();
  restore_nodes_filter_.MoveOnStart("a", "b");
  expect_restored_ = false;
  RunTestsWithManyFlushWindows("<div id=a>1<div id=b>2</div>", "");
  EXPECT_LT(0, message_handler_.MessagesOfType(kWarning));
}

TEST_F(HtmlRestoreTest, MoveDivWithMissingDestination) {
  message_handler_.AddPatternToSkipPrinting("*Removed node <div id=a></div>*");
  SetupWriter();
  restore_nodes_filter_.MoveOnStart("a", "b");
  expect_restored_ = false;
  RunTestsWithManyFlushWindows("<div id=a>1</div>", "");
  EXPECT_LT(0, message_handler_.MessagesOfType(kWarning));
}

TEST_F(HtmlRestoreTest, MoveCharsWithMissingDestination) {
  message_handler_.AddPatternToSkipPrinting(
      "*Removed node Characters text never replaced*");
  SetupWriter();
  restore_nodes_filter_.MoveOnStart("text", "no_such_destination");
  expect_restored_ = false;
  RunTestsWithManyFlushWindows("text", "");
  EXPECT_LT(0, message_handler_.MessagesOfType(kWarning));
}

TEST_F(HtmlRestoreTest, TwoDeleteAcrossFlush) {
  SetupWriter();
  restore_nodes_filter_.DeleteOnStart("a");
  RunTestsWithManyFlushWindows("1<div id=a></div>2", "12");
}

TEST_F(HtmlRestoreTest, RestoreOnOpenTag) {
  SetupWriter();
  restore_nodes_filter_.MoveOnStart("a", "b");
  restore_nodes_filter_.set_restore_on_open(true);
  RunTestsWithManyFlushWindows("<div id=a>abc</div><div id=b>def</div>",
                               "<div id=b><div id=a>abc</div>def</div>");
}

// This tests having two filters that each do deferrals.  The
// interesting case is where the second filter in the chain defers a
// node first, and then, before restoring first deferred node, another
// filter defers a different node.
TEST_F(HtmlRestoreTest, TwoDeferringFilters) {
  TestTwoFilters("b", "c", "a", "d",
                 nullptr,  // Node to delete
                 "<img id=a /><img id=b /><img id=c /><img id=d />",
                 "<img id=c /><img id=b /><img id=d /><img id=a />");
}

TEST_F(HtmlRestoreTest, TwoDeferringFiltersWithDelete) {
  TestTwoFilters("b", "c",  // In first filter, mov div b to after to div c.
                 "a", "d",  // In second filter, move div a to after div d.
                 "a",       // In first filter, delete node "a"
                 "<img id=a /><img id=b /><img id=c /><img id=d />",
                 "<img id=c /><img id=b /><img id=d />");
}

TEST_F(HtmlRestoreTest, TwoDeferringFiltersNestingOuterFirst) {
  TestTwoFilters(
      "a", "d", "b", "c",
      nullptr,  // Node to delete
      "<div id=a><div id=b></div><div id=c></div></div><div id=d></div>",
      "<div id=d></div><div id=a><div id=c></div><div id=b></div></div>");
}

TEST_F(HtmlRestoreTest, TwoDeferringFiltersNestingOuterFirstWithDelete) {
  TestTwoFilters(
      "a", "d", "b", "c", "b",
      "<div id=a><div id=b></div><div id=c></div></div><div id=d></div>",
      "<div id=d></div><div id=a><div id=c></div></div>");
}

TEST_F(HtmlRestoreTest, TwoDeferringFiltersNestingInnerFirst) {
  TestTwoFilters(
      "b", "c", "a", "d",
      nullptr,  // Node to delete
      "<div id=a><div id=b></div><div id=c></div></div><div id=d></div>",
      "<div id=d></div><div id=a><div id=c></div><div id=b></div></div>");
}

TEST_F(HtmlRestoreTest, TwoDeferringFiltersNestingInnerFirstWithDelete) {
  TestTwoFilters(
      "b", "c", "a", "d", "a",
      "<div id=a><div id=b></div><div id=c></div></div><div id=d></div>",
      "<div id=d></div>");
}

TEST_F(HtmlRestoreTest, DeferringAndDeletingFilters) {
  DeleteNodesFilter delete_nodes_filter(&html_parse_);
  RestoreNodesFilter restore_nodes_filter2(&html_parse_);
  html_parse_.AddFilter(&delete_nodes_filter);    // Upstream
  html_parse_.AddFilter(&restore_nodes_filter2);  // Downstream
  SetupWriter();
  // Don't do anything with restore_nodes_filter_
  delete_nodes_filter.set_delete_node_type(HtmlName::kSpan);
  delete_nodes_filter.set_delete_from_type(HtmlName::kDiv);
  delete_nodes_filter.set_delete_on_open_tag(true);
  restore_nodes_filter2.MoveOnStart("a", "d");
  const StringPiece kInput(
      "<span id=a><div id=b></div><div id=c></div></span><div id=d></div>");
  ValidateExpected("defer_and_delete", kInput,
                   "<div id=b></div><div id=c></div><div id=d></div>");
  EXPECT_EQ(1, delete_nodes_filter.num_deleted_elements());

  // With the same filter setup, put a flush in the middle.
  output_buffer_.clear();
  html_parse_.StartParse("http://test.com/with_flush");
  html_parse_.ParseText(kInput.substr(0, kInput.size() / 2));
  html_parse_.Flush();
  html_parse_.ParseText(kInput.substr(kInput.size() / 2));
  html_parse_.FinishParse();

  // Because of the flush, deleting the 'span' did not work.  However,
  // moving the span (and all its contents) after the 'd' did.
  //
  // TODO(jmarantz): consider making DeleteSavingChildren work even if
  // the EndElement is not yet parsed, in which case we can switch to
  // using RunTestsWithManyFlushWindows and expect the same results
  // regardless of when the flush occurs.
  EXPECT_STREQ(
      "<div id=d></div><span id=a><div id=b></div><div id=c></div></span>",
      output_buffer_);
  EXPECT_EQ(0, delete_nodes_filter.num_deleted_elements());
}

TEST_F(HtmlRestoreTest, DeleteDeferredNode) {
  DeleteNodesFilter delete_nodes_filter(&html_parse_);
  RestoreNodesFilter restore_nodes_filter2(&html_parse_);
  html_parse_.AddFilter(&delete_nodes_filter);    // Upstream
  html_parse_.AddFilter(&restore_nodes_filter2);  // Downstream
  SetupWriter();
  // Don't do anything with restore_nodes_filter_
  delete_nodes_filter.set_delete_node_type(HtmlName::kSpan);
  delete_nodes_filter.set_delete_from_type(HtmlName::kDiv);
  delete_nodes_filter.set_delete_on_open_tag(true);
  restore_nodes_filter2.MoveOnStart("a", "d");
  const StringPiece kInput("<span id=a></span><div id=d></div>");
  ValidateExpected("delete_deferred", kInput, "<div id=d></div>");
  EXPECT_EQ(1, delete_nodes_filter.num_deleted_elements());
  EXPECT_EQ(0, delete_nodes_filter.flushes_preventing_delete());

  // With the same filter setup, put a flush in the middle.
  output_buffer_.clear();
  html_parse_.StartParse("http://test.com/with_flush");
  html_parse_.ParseText(kInput.substr(0, kInput.size() / 2));
  html_parse_.Flush();
  html_parse_.ParseText(kInput.substr(kInput.size() / 2));
  html_parse_.FinishParse();

  // Because of the flush, deleting the 'span' did not work.  However,
  // moving the span after the 'd' did.
  //
  // TODO(jmarantz): consider making DeleteSavingChildren work even if
  // the EndElement is not yet parsed, in which case we can switch to
  // using RunTestsWithManyFlushWindows and expect the same results
  // regardless of when the flush occurs.
  EXPECT_STREQ("<div id=d></div><span id=a></span>", output_buffer_);
  EXPECT_EQ(0, delete_nodes_filter.num_deleted_elements());
  EXPECT_EQ(1, delete_nodes_filter.flushes_preventing_delete());
}

TEST_F(HtmlRestoreTest, CoalesceCharsAfterRestore) {
  restore_nodes_filter_.MoveOnStart("1", "a");
  SetupWriter();

  const StringPiece kInput("1<img id=a />2");
  int num_times_chars_are_coalesced = 0;
  int num_times_chars_are_not_coalesced = 0;
  for (int i = 0, n = kInput.size(); i < n; ++i) {
    ParseWithFlush(kInput, i);
    EXPECT_STREQ("<img id=a />12", output_buffer_) << i;

    // Before the deferral, we had two Characters nodes.
    EXPECT_EQ(2, pre_counts_filter_.num_char_elements()) << i;

    // The filter that does the deferring also sees two Characters nodes.
    EXPECT_EQ(2, restore_nodes_filter_.num_char_elements()) << i;

    // After the restore, the Characters nodes may be coalesced,
    // depending on the flush window.
    EXPECT_TRUE((post_counts_filter_.num_char_elements() == 1) ||
                (post_counts_filter_.num_char_elements() == 2))
        << i;
    if (post_counts_filter_.num_char_elements() == 1) {
      ++num_times_chars_are_coalesced;
    } else {
      ++num_times_chars_are_not_coalesced;
    }
  }
  EXPECT_LT(0, num_times_chars_are_coalesced);
  EXPECT_LT(0, num_times_chars_are_not_coalesced);
}

TEST_F(HtmlRestoreTest, CoalesceCharsOnDefer) {
  restore_nodes_filter_.MoveOnStart("a", "b");
  SetupWriter();

  const StringPiece kInput("1<img id=a />2<p id=b />");
  int num_times_chars_are_coalesced = 0;
  int num_times_chars_are_not_coalesced = 0;
  for (int i = 0, n = kInput.size(); i < n; ++i) {
    ParseWithFlush(kInput, i);
    EXPECT_STREQ(output_buffer_, "12<p id=b /><img id=a />");

    // Before the deferral, we had two Characters nodes.
    EXPECT_EQ(2, pre_counts_filter_.num_char_elements()) << i;

    // The filter that does the deferring also sees two Characters nodes.
    EXPECT_EQ(2, restore_nodes_filter_.num_char_elements()) << i;

    // After the restore, the Characters nodes may be coalesced,
    // depending on the flush window.

    // After the deferral, the Characters nodes may be coalesced,
    // depending on the flush window.
    EXPECT_TRUE((post_counts_filter_.num_char_elements() == 1) ||
                (post_counts_filter_.num_char_elements() == 2))
        << i;
    if (post_counts_filter_.num_char_elements() == 1) {
      ++num_times_chars_are_coalesced;
    } else {
      ++num_times_chars_are_not_coalesced;
    }
  }
  EXPECT_LT(0, num_times_chars_are_coalesced);
  EXPECT_LT(0, num_times_chars_are_not_coalesced);
}

// This test just shows that the lexer will, in the absense of Defer or
// Delete calls, coalesce Characters nodes across Flush.  It does this
// by being lazy and not emitting literals until it seems some HTML syntax.
TEST_F(HtmlRestoreTest, CoalesceCharsAcrossFlush) {
  SetupWriter();

  const StringPiece kInput("12");
  for (int i = 0, n = kInput.size(); i < n; ++i) {
    ParseWithFlush(kInput, i);
    EXPECT_STREQ("12", output_buffer_) << i;
    EXPECT_EQ(1, pre_counts_filter_.num_char_elements()) << i;
  }
}

class InsertScriptsFilter : public EmptyHtmlFilter {
 public:
  explicit InsertScriptsFilter(HtmlParse* parse)
      : html_parse_(parse),
        at_start_(false),
        before_(false),
        external_(false) {}

  void set_insert_before(bool before) { before_ = before; }
  void set_at_start(bool at_start) { at_start_ = at_start; }
  void set_external(bool external) { external_ = external; }

 protected:
  void StartElement(HtmlElement* element) override { Insert(true, element); }
  void EndElement(HtmlElement* element) override { Insert(false, element); }
  const char* Name() const override { return "InsertScriptsFilter"; }
  ScriptUsage GetScriptUsage() const override { return kWillInjectScripts; }

 private:
  void Insert(bool at_start, HtmlElement* element) {
    if (element->keyword() == HtmlName::kHead) {
      if (at_start == at_start_) {
        if (before_) {
          html_parse_->InsertScriptBeforeCurrent("inserted", external_);
        } else {
          html_parse_->InsertScriptAfterCurrent("inserted", external_);
        }
      }
    }
  }

 private:
  HtmlParse* html_parse_;
  bool at_start_;
  bool before_;
  bool external_;

  InsertScriptsFilter(const InsertScriptsFilter&) = delete;
  InsertScriptsFilter& operator=(const InsertScriptsFilter&) = delete;
};

TEST_F(HtmlParseTestNoBody, InsertInlineScriptAfterStartOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(false);
  insert_scripts.set_at_start(true);
  insert_scripts.set_external(false);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head><script>inserted</script>text</head>");
}

TEST_F(HtmlParseTestNoBody, InsertInlineScriptBeforeEndOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(true);
  insert_scripts.set_at_start(false);
  insert_scripts.set_external(false);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head>text<script>inserted</script></head>");
}

TEST_F(HtmlParseTestNoBody, InsertInlineScriptBeforeStartOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(true);
  insert_scripts.set_at_start(true);
  insert_scripts.set_external(false);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<script>inserted</script><head>text</head>");
}

TEST_F(HtmlParseTestNoBody, InsertInlineScriptAfterEndOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(false);
  insert_scripts.set_at_start(false);
  insert_scripts.set_external(false);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head>text</head><script>inserted</script>");
}

TEST_F(HtmlParseTestNoBody, InsertExternalScriptAfterStartOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(false);
  insert_scripts.set_at_start(true);
  insert_scripts.set_external(true);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head><script src=\"inserted\"></script>text</head>");
}

TEST_F(HtmlParseTestNoBody, InsertExternalScriptBeforeEndOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(true);
  insert_scripts.set_at_start(false);
  insert_scripts.set_external(true);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head>text<script src=\"inserted\"></script></head>");
}

TEST_F(HtmlParseTestNoBody, InsertExternalScriptBeforeStartOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(true);
  insert_scripts.set_at_start(true);
  insert_scripts.set_external(true);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<script src=\"inserted\"></script><head>text</head>");
}

TEST_F(HtmlParseTestNoBody, InsertExternalScriptAfterEndOfHead) {
  InsertScriptsFilter insert_scripts(&html_parse_);
  insert_scripts.set_insert_before(false);
  insert_scripts.set_at_start(false);
  insert_scripts.set_external(true);
  html_parse_.AddFilter(&insert_scripts);
  SetupWriter();
  ValidateExpected("1", "<head>text</head>",
                   "<head>text</head><script src=\"inserted\"></script>");
}

// Adds <script>s</script> at the end of the document, the way
// CommonFilter::InsertNodeAtBodyEnd does: appended to <body> when it is still
// in the flush window, otherwise inserted before the end of the document.
class AppendScriptAtEndFilter : public EmptyHtmlFilter {
 public:
  explicit AppendScriptAtEndFilter(HtmlParse* html_parse)
      : html_parse_(html_parse) {}

  void StartDocument() override {
    body_ = nullptr;
    appended_to_body_ = false;
    styles_.clear();
  }
  void StartElement(HtmlElement* element) override {
    if (element->keyword() == HtmlName::kBody) {
      body_ = element;
    }
  }
  void EndElement(HtmlElement* element) override {
    StrAppend(&styles_, styles_.empty() ? "" : " ", element->name_str());
    if (element->style() == HtmlElement::UNCLOSED_AT_EOF) {
      styles_ += "(eof)";
    } else if (element->style() == HtmlElement::UNCLOSED) {
      styles_ += "(u)";
    }
  }
  void EndDocument() override {
    if (!enabled_) {
      return;
    }
    HtmlElement* script = html_parse_->NewElement(nullptr, HtmlName::kScript);
    if (body_ != nullptr && html_parse_->CanAppendChild(body_)) {
      html_parse_->AppendChild(body_, script);
      appended_to_body_ = true;
    } else {
      html_parse_->InsertNodeBeforeCurrent(script);
    }
    html_parse_->AppendChild(script,
                             html_parse_->NewCharactersNode(script, "s"));
  }
  const char* Name() const override { return "AppendScriptAtEnd"; }
  ScriptUsage GetScriptUsage() const override { return kWillInjectScripts; }

  void set_enabled(bool enabled) { enabled_ = enabled; }
  bool appended_to_body() const { return appended_to_body_; }
  // The names of closed elements in order, with (eof) for those closed at
  // the end of the input and (u) for those closed without an end tag
  // elsewhere.
  const GoogleString& styles() const { return styles_; }

 private:
  HtmlParse* html_parse_;
  HtmlElement* body_ = nullptr;
  bool appended_to_body_ = false;
  bool enabled_ = true;
  GoogleString styles_;
};

// An end tag omitted at end of input is written when content is added after
// the element; with nothing added, the output matches the input.
class HtmlEndTagAtEofTest : public HtmlParseTestNoBodyNoHtml {
 protected:
  HtmlEndTagAtEofTest() : append_(&html_parse_) {}

  void SetUp() override {
    HtmlParseTestNoBodyNoHtml::SetUp();
    html_parse_.AddFilter(&append_);
  }

  // Checks input with no filter output added, then with the script added,
  // then with the script added and a flush at every position of the input.
  // A flush can leave <body> out of the final flush window; the script then
  // goes at the end of the document and the output is expected_at_end
  // (expected when that is empty).
  void CheckAppend(StringPiece input, StringPiece expected,
                   StringPiece expected_at_end = "") {
    append_.set_enabled(false);
    ValidateNoChanges("no_append", input);
    append_.set_enabled(true);
    ValidateExpected("append", input, expected);
    if (expected_at_end.empty()) {
      expected_at_end = expected;
    }
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      output_buffer_.clear();
      html_parse_.StartParse(absl::StrFormat("http://test.com/%d.html", i));
      html_parse_.ParseText(input.substr(0, i));
      html_parse_.Flush();
      html_parse_.ParseText(input.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(append_.appended_to_body() ? expected : expected_at_end,
                output_buffer_)
          << "flush at " << i;
    }
    output_buffer_.clear();
  }

  AppendScriptAtEndFilter append_;
};

TEST_F(HtmlEndTagAtEofTest, StyleOfElementsOpenAtEof) {
  append_.set_enabled(false);
  ValidateNoChanges("styles", "<html><body><b><i></b><template><div>x");
  EXPECT_EQ("i(u) b div(eof) template(eof) body(eof) html(eof)",
            append_.styles());
}

TEST_F(HtmlEndTagAtEofTest, RawTextElementsWithSlash) {
  for (const char* tag : {"script", "style", "textarea", "xmp", "iframe",
                          "noscript", "noembed", "noframes", "plaintext"}) {
    CheckAppend(StrCat("<", tag, "/>x"),
                StrCat("<", tag, "/>x</", tag, "><script>s</script>"));
  }
}

TEST_F(HtmlEndTagAtEofTest, TemplateWithSlash) {
  CheckAppend("<template/>x", "<template/>x</template><script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, TitleWithSlash) {
  CheckAppend("<title/>x", "<title/>x</title><script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, Template) {
  CheckAppend("<html><body><template>x",
              "<html><body><template>x</template><script>s</script>",
              "<html><body><template>x</template></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, TemplateWithDiv) {
  CheckAppend("<html><body><template><div>x",
              "<html><body><template><div>x</div></template>"
              "<script>s</script>",
              "<html><body><template><div>x</div></template></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, EmptyTemplate) {
  CheckAppend("<html><body><template>",
              "<html><body><template></template><script>s</script>",
              "<html><body><template></template></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, Textarea) {
  CheckAppend("<html><body><textarea>a</b><p>",
              "<html><body><textarea>a</b><p></textarea><script>s</script>",
              "<html><body><textarea>a</b><p></textarea></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, Title) {
  CheckAppend("<title>a<b>", "<title>a<b></title><script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, Script) {
  CheckAppend("<html><body><script>var a = '<p>';",
              "<html><body><script>var a = '<p>';</script>"
              "<script>s</script>",
              "<html><body><script>var a = '<p>';</script></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, Noscript) {
  CheckAppend("<html><body><noscript><p>x",
              "<html><body><noscript><p>x</p></noscript><script>s</script>",
              "<html><body><noscript><p>x</p></noscript></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, MathMl) {
  CheckAppend("<html><body><math><mi>x",
              "<html><body><math><mi>x</mi></math><script>s</script>",
              "<html><body><math><mi>x</mi></math></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, SvgKeepsNameSpelling) {
  CheckAppend("<html><body><svg><foreignObject><p>x",
              "<html><body><svg><foreignObject><p>x</p></foreignObject></svg>"
              "<script>s</script>",
              "<html><body><svg><foreignObject><p>x</p></foreignObject></svg>"
              "</body></html><script>s</script>");
}

// Without <body> the script goes at the end of the document, after <html>.
TEST_F(HtmlEndTagAtEofTest, NoBody) {
  CheckAppend("<template>x", "<template>x</template><script>s</script>");
  CheckAppend("<html><template>x",
              "<html><template>x</template></html><script>s</script>");
}

// An element closed by a mid-document end tag keeps its omitted end tag
// omitted.
TEST_F(HtmlEndTagAtEofTest, ClosedMidDocumentStaysUnchanged) {
  CheckAppend("<html><body><b><i></b>x",
              "<html><body><b><i></b>x<script>s</script>",
              "<html><body><b><i></b>x</body></html><script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, ExplicitEndTagsUnchanged) {
  CheckAppend("<html><body><template>x</template></body></html>",
              "<html><body><template>x</template><script>s</script></body>"
              "</html>",
              "<html><body><template>x</template></body></html>"
              "<script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, CaseFoldedEndTag) {
  SetupWriter();
  html_writer_filter_->set_case_fold(true);
  append_.set_enabled(true);
  ValidateExpected("case_fold", "<HTML><BODY><TEMPLATE>x",
                   "<html><body><template>x</template><script>s</script>");
}

// ExplicitCloseTag writes every end tag, including those omitted at the end of
// the input.
TEST_F(HtmlEndTagAtEofTest, ExplicitCloseTagWritesEofEndTags) {
  ExplicitCloseTag explicit_close;
  html_parse_.AddFilter(&explicit_close);
  append_.set_enabled(false);
  ValidateExpected("explicit_close", "<html><body><template>x",
                   "<html><body><template>x</template></body></html>");
}

// Input that ends inside unfinished markup. In a comment, or in a script in
// the double-escaped state, browsers still read the written end tags and the
// added content as part of that comment or script, as before. In a half
// written tag, the ">" of the first written end tag ends that tag, so the
// added content after it is parsed as markup.
TEST_F(HtmlEndTagAtEofTest, UnfinishedMarkupAtEof) {
  ValidateExpected("comment", "<html><body><div>x<!-- c",
                   "<html><body><div>x<!-- c</div><script>s</script>");
  ValidateExpected("tag", "<html><body><div>x<sp",
                   "<html><body><div>x<sp</div><script>s</script>");
  ValidateExpected("script", "<html><body><script><!--<script>a",
                   "<html><body><script><!--<script>a</script>"
                   "<script>s</script>");
}

// Elements open at the end of the input are closed one by one from the
// innermost, even where an end tag for one of them would close several.
TEST_F(HtmlEndTagAtEofTest, NestedElementsOfOneNameOpenAtEof) {
  CheckAppend("<noscript><noscript>",
              "<noscript><noscript></noscript></noscript><script>s</script>");
  EXPECT_EQ("noscript(eof) noscript(eof)", append_.styles());
  CheckAppend("<noscript><img src=a><noscript><img src=b>",
              "<noscript><img src=a><noscript><img src=b></noscript>"
              "</noscript><script>s</script>");
  CheckAppend("<noembed><div><noembed>",
              "<noembed><div><noembed></noembed></div></noembed>"
              "<script>s</script>");
  EXPECT_EQ("noembed(eof) div(eof) noembed(eof)", append_.styles());
  // SVG content in a noscript: the rest of the input is passed through as
  // text, and nothing is written for the elements open there.
  CheckAppend("<noscript><svg><noscript>",
              "<noscript><svg><noscript><script>s</script>");
  EXPECT_EQ("svg(u) noscript(u)", append_.styles());
}

TEST_F(HtmlEndTagAtEofTest, NestedTablesInForeignObjectOpenAtEof) {
  CheckAppend(
      "<table><tr><td><svg><foreignObject><table><tr><svg>"
      "<foreignObject><table>",
      "<table><tr><td><svg><foreignObject><table><tr><svg>"
      "<foreignObject><table></table></foreignObject></svg></tr>"
      "</table></foreignObject></svg></td></tr></table>"
      "<script>s</script>");
  EXPECT_EQ(
      "table(eof) foreignObject(eof) svg(eof) tr(eof) table(eof) "
      "foreignObject(eof) svg(eof) td(eof) tr(eof) table(eof)",
      append_.styles());
}

// Elements open at the end of the input, with no filter adding content: the
// output is the input.
TEST_F(HtmlEndTagAtEofTest, RoundTripsWithoutAddedContent) {
  append_.set_enabled(false);
  const char* const kInputs[] = {
      "<template>",
      "<template>x",
      "<template><div>x",
      "<template><template>x",
      "<html><body><template><p>x",
      "<textarea>a</b>",
      "<title>a",
      "<script>var a",
      "<style>a{}",
      "<noscript><p>x",
      "<noembed>x",
      "<noframes>x",
      "<xmp>x",
      "<iframe>x",
      "<plaintext>x</plaintext>",
      "<math><mi>x",
      "<svg><foreignObject><div>x",
      "<svg><desc><template>x",
      "<table><tr><td>x",
      "<select><option>x",
      "<ul><li>x<li>y",
      "<p>x",
      "<b><i></b>x",
      "<div>x<!-- comment",
      "<div><![CDATA[x",
  };
  for (const char* input : kInputs) {
    ValidateNoChanges("round_trip", input);
  }
}

// Past the parse limit the rest of the page is passed through as text. The
// elements open where it begins (<p>, <body>, <html>) have their end tags in
// that text, so none are written for them: the text is the end of the page as
// it came in, with or without content added after it.
TEST_F(HtmlEndTagAtEofTest, PassedThroughTailGetsNoEndTags) {
  const GoogleString head = StrCat(
      "<html><head><title>t</title></head><body><p>", GoogleString(64, 'x'));
  const GoogleString tail =
      StrCat(GoogleString(16, 'y'), "</p><p>after</p></body></html>");
  const GoogleString input = StrCat(head, tail);
  SetupWriter();
  for (bool append : {false, true}) {
    append_.set_enabled(append);
    for (size_t piece :
         {static_cast<size_t>(1), static_cast<size_t>(7), input.size()}) {
      output_buffer_.clear();
      // Switch inside the run of 'x', where all that is pending is text.
      html_parse_.set_pass_through_after(head.size() - 10);
      html_parse_.StartParse("http://test.com/pass_through.html");
      for (size_t at = 0; at < input.size(); at += piece) {
        html_parse_.ParseText(StringPiece(input).substr(at, piece));
        html_parse_.Flush();
      }
      html_parse_.FinishParse();
      EXPECT_TRUE(html_parse_.passing_through());
      // This pass-through is the byte limit's, not the token ceiling's.
      EXPECT_FALSE(html_parse_.token_limit_reached());
      EXPECT_EQ(append ? StrCat(input, "<script>s</script>") : input,
                output_buffer_)
          << "append " << append << " piece " << piece;
    }
  }
  html_parse_.set_pass_through_after(kHtmlPageLimitBytes);
}

// Past the nesting cap the rest of the page is passed through as text too:
// the <div>s open there get no end tags written, with content added after.
TEST_F(HtmlEndTagAtEofTest, PassedThroughPastNestingCapGetsNoEndTags) {
  const int kDivs = HtmlLexer::kMaxNestingDepth + 10;
  GoogleString input = "<html><body>";
  for (int i = 0; i < kDivs; ++i) {
    input += "<div>";
  }
  input += "x";
  for (int i = 0; i < kDivs; ++i) {
    input += "</div>";
  }
  input += "</body></html>";
  append_.set_enabled(true);
  html_parse_.set_pass_through_after(-1);
  ValidateExpected("nesting_cap", input, StrCat(input, "<script>s</script>"));
  EXPECT_TRUE(html_parse_.passing_through());
  // This pass-through is the nesting cap's, not the token ceiling's.
  EXPECT_FALSE(html_parse_.token_limit_reached());
  html_parse_.set_pass_through_after(kHtmlPageLimitBytes);
}

// Coverage: html_lexer.cc Restart() empty-literal release-mode guard.
// Parse() normally guarantees literal_ is non-empty when Restart runs; if
// that invariant is ever violated, the guard degrades gracefully instead of
// computing literal_.resize(SIZE_MAX) in a release build.  Restored from
// pagespeed-optimizer, where the test was dropped in the
// vendoring migration because canonical granted the lexer no test peer.
TEST_F(HtmlParseTest, RestartWithEmptyLiteralDoesNotUnderflow) {
  html_parse_.StartParse("http://test.com/");
  HtmlLexer* lexer = HtmlTestingPeer::GetLexer(&html_parse_);
  // Force the invariant violation: Restart with an empty literal_ must not
  // crash or abort (release builds used to hit resize(SIZE_MAX) here).
  HtmlTestingPeer::RestartWithEmptyLiteral(lexer, 'x');
  html_parse_.FinishParse();
  SUCCEED();
}

// Records, for each element start, its name and whether it is inside a
// <template>.
class TemplateAncestorRecorder : public EmptyHtmlFilter {
 public:
  void StartDocument() override { starts_.clear(); }
  void StartElement(HtmlElement* element) override {
    StrAppend(&starts_, starts_.empty() ? "" : " ", element->name_str(),
              NearestTemplateAncestor(element) != nullptr ? "(t)" : "");
  }
  const char* Name() const override { return "TemplateAncestorRecorder"; }
  const GoogleString& starts() const { return starts_; }

 private:
  GoogleString starts_;
};

// An HTML parser ignores the "/" of "/>" on <template> and <title>: the
// element stays open. The output keeps the slash.
class HtmlIgnoredSlashTest : public HtmlParseTestNoBodyNoHtml {
 protected:
  void SetUp() override {
    HtmlParseTestNoBodyNoHtml::SetUp();
    html_parse_.AddFilter(&recorder_);
  }

  // Parses input with a flush at every position; the output must match.
  void CheckFlushes(StringPiece input, StringPiece expected) {
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      output_buffer_.clear();
      html_parse_.StartParse(absl::StrFormat("http://test.com/%d.html", i));
      html_parse_.ParseText(input.substr(0, i));
      html_parse_.Flush();
      html_parse_.ParseText(input.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(expected, output_buffer_) << "flush at " << i;
    }
  }

  TemplateAncestorRecorder recorder_;
};

TEST_F(HtmlIgnoredSlashTest, TemplateWithSlashStaysOpen) {
  const char kInput[] =
      "<template/><base href=\"x\"><p>a</p></template><i>b</i>";
  ValidateNoChanges("template_slash", kInput);
  EXPECT_EQ("template base(t) p(t) i", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

TEST_F(HtmlIgnoredSlashTest, TemplateWithSlashAndSpace) {
  const char kInput[] = "<template /><p>a</p></template>";
  // The space before the slash is not kept, as for any "/>".
  ValidateExpected("template_space_slash", kInput,
                   "<template/><p>a</p></template>");
  EXPECT_EQ("template p(t)", recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, TemplateWithSlashAndAttributes) {
  ValidateNoChanges("quoted", "<template id=\"a\"/><p>a</p></template>");
  EXPECT_EQ("template p(t)", recorder_.starts());
  // A valueless or unquoted last attribute gets a space before the slash.
  ValidateExpected("valueless", "<template a/><p>a</p></template>",
                   "<template a /><p>a</p></template>");
  EXPECT_EQ("template p(t)", recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, ShadowRootTemplateWithSlashStaysOpen) {
  const char kInput[] =
      "<div><template shadowrootmode=\"open\"/><base href=\"x\"></template>"
      "</div>";
  ValidateNoChanges("shadow_slash", kInput);
  EXPECT_EQ("div template base(t)", recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, UnclosedTemplateWithSlash) {
  const char kInput[] = "<template/><base href=\"x\"><p>a";
  ValidateNoChanges("unclosed_template_slash", kInput);
  EXPECT_EQ("template base(t) p(t)", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

TEST_F(HtmlIgnoredSlashTest, NestedTemplatesWithSlash) {
  const char kInput[] =
      "<template/><template/><base href=\"x\"></template></template><i>b</i>";
  ValidateNoChanges("nested_template_slash", kInput);
  EXPECT_EQ("template template(t) base(t) i", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

TEST_F(HtmlIgnoredSlashTest, TitleWithSlashKeepsItsText) {
  // The text after <title/> is the title, up to </title>.
  const char kInput[] = "<title/><b>x</b></title><i>y</i>";
  ValidateNoChanges("title_slash", kInput);
  EXPECT_EQ("title i", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

TEST_F(HtmlIgnoredSlashTest, OtherElementsWithSlashAreUnchanged) {
  ValidateNoChanges("div_slash", "<div/><p>a</p>");
  EXPECT_EQ("div p", recorder_.starts());
  ValidateNoChanges("br_slash", "<br/><p>a</p>");
  EXPECT_EQ("br p", recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, ForeignTemplateAndTitleWithSlashAreClosed) {
  // In SVG, the slash closes the element.
  const char kInput[] = "<svg><title/><template/><g></g></svg>";
  ValidateNoChanges("svg_slash", kInput);
  EXPECT_EQ("svg title template g", recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, XmlDocumentHonorsTheSlash) {
  // An XML parser closes <template/> at once.
  SetupWriter();
  output_buffer_.clear();
  html_parse_.StartParseWithType("http://test.com/x.xhtml", kContentTypeXhtml);
  html_parse_.ParseText("<template/><base href=\"x\"/>");
  html_parse_.FinishParse();
  EXPECT_EQ("<template/><base href=\"x\"/>", output_buffer_);
  EXPECT_EQ("template base", recorder_.starts());
}

// The same for the elements whose text a browser reads as text up to their
// end tag, for <noscript>, <noembed> and <noframes>, and for <plaintext>,
// after which a browser reads all of the input as text.
TEST_F(HtmlIgnoredSlashTest, RawTextElementsWithSlashStayOpen) {
  struct Case {
    const char* tag;
    const char* starts;  // what the parse records
  };
  const Case kCases[] = {
      // Text up to the end tag: the <base> is not an element.
      {"script", "script i"},
      {"style", "style i"},
      {"textarea", "textarea i"},
      {"xmp", "xmp i"},
      {"iframe", "iframe i"},
      {"title", "title i"},
      // Parsed as markup here; the <base> is inside the element.
      {"noscript", "noscript base i"},
      {"noembed", "noembed base i"},
      {"noframes", "noframes base i"},
      {"plaintext", "plaintext base i"},
  };
  for (const Case& c : kCases) {
    const GoogleString input =
        StrCat("<", c.tag, "/><base href=\"x\"></", c.tag, "><i>b</i>");
    ValidateNoChanges(c.tag, input);
    EXPECT_EQ(c.starts, recorder_.starts()) << c.tag;
    CheckFlushes(input, input);
    // The parent of the <base>, when it is an element, is the open element.
  }
}

TEST_F(HtmlIgnoredSlashTest, RawTextElementsWithSlashInXmlAreClosed) {
  for (const char* tag : {"script", "style", "textarea", "xmp", "iframe",
                          "noscript", "noembed", "noframes", "plaintext"}) {
    SetupWriter();
    output_buffer_.clear();
    html_parse_.StartParseWithType("http://test.com/x.xhtml",
                                   kContentTypeXhtml);
    const GoogleString input = StrCat("<", tag, "/><base href=\"x\"/>");
    html_parse_.ParseText(input);
    html_parse_.FinishParse();
    EXPECT_EQ(input, output_buffer_) << tag;
    EXPECT_EQ(StrCat(tag, " base"), recorder_.starts()) << tag;
  }
}

// The parser keeps foreign content of a template's table-less contents in
// the template: a cell end tag does not end the outer template.
TEST_F(HtmlIgnoredSlashTest, CellEndInTemplateForeignContent) {
  const char kInput[] =
      "<template><td><svg><foreignObject><div><svg></td>"
      "<template><div></template><base href=\"x\">";
  ValidateNoChanges("template_cell_foreign", kInput);
  EXPECT_EQ("template td(t) svg(t) foreignObject(t) div(t) svg(t)",
            recorder_.starts());
}

TEST_F(HtmlIgnoredSlashTest, EndTagWithAttributesAcrossFlushes) {
  const char kInput[] =
      "<p>a</p <base href=\"x\">b<p>c</p title=\">\">d<a& x>e</a&>";
  ValidateNoChanges("end_tag_attributes_flushes", kInput);
  CheckFlushes(kInput, kInput);
}

// A NUL is part of a tag name, and starts an attribute name, as in browsers
// (which read it as U+FFFD). The <base> in these is an attribute name, not an
// element; "</p\0" names no open element and stays text.
TEST_F(HtmlIgnoredSlashTest, NulInTagNameOrEndTag) {
  const GoogleString kInputs[] = {
      GoogleString("<a\0 <base href=\"x\">t", 20),
      GoogleString("<p>x</p\0 <base href=\"x\">y", 25),
      GoogleString("<p>x</p \0<base href=\"x\">y", 25),
  };
  for (const GoogleString& input : kInputs) {
    ValidateNoChanges("nul_in_tag", input);
    EXPECT_EQ(GoogleString::npos, recorder_.starts().find("base"))
        << recorder_.starts();
    CheckFlushes(input, input);
  }
}

TEST_F(HtmlIgnoredSlashTest, EndTagOpenWithoutALetterAcrossFlushes) {
  const char kInput[] =
      "</1 a='><!--'><base href=\"x\">--></1 a='><template>'><base "
      "href=\"x\"></template><p>a</1/>b</-x>c</\xe9x>d</p>";
  ValidateNoChanges("bogus_comment_end_tags_flushes", kInput);
  // The only <base> element is the one in the template.
  EXPECT_EQ("template base(t) p", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

TEST_F(HtmlIgnoredSlashTest, MarkupDeclarationMismatchAcrossFlushes) {
  const char kInput[] =
      "<!<base href=\"x\">a<! <base href=\"x\">b<!-<base href=\"x\">c"
      "<![<base href=\"x\">d<!-x<base href=\"x\">e<![C<base href=\"x\">f"
      "<![CDATA<base href=\"x\">g<!>h<![if !IE]><p>i</p><![endif]>";
  ValidateNoChanges("markup_declaration_flushes", kInput);
  EXPECT_EQ("p", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

// Only ASCII letters start a tag name, also under a C locale that classifies
// bytes above 0x7f as letters.
TEST_F(HtmlIgnoredSlashTest, NonAsciiByteDoesNotStartATagName) {
  const char* const kLocales[] = {"en_US.ISO-8859-1", "de_DE.ISO-8859-1",
                                  "en_US.iso88591", "C.UTF-8", "C"};
  const GoogleString saved = std::setlocale(LC_CTYPE, nullptr);
  const char kInput[] =
      "</\xe9x a='><!--'><base href=\"x\">--><\xe9x a='><!--'><base "
      "href=\"x\">-->";
  for (const char* locale : kLocales) {
    if (std::setlocale(LC_CTYPE, locale) == nullptr) {
      continue;
    }
    ValidateNoChanges("non_ascii_tag_start", kInput);
    EXPECT_EQ("", recorder_.starts()) << locale;
  }
  std::setlocale(LC_CTYPE, saved.c_str());
}

// In HTML content "<![CDATA[" starts a bogus comment that ends at the first
// '>', as in browsers, so what follows that '>' is markup. In SVG or MathML
// content, and in an XML document, it is a CDATA section.
TEST_F(HtmlIgnoredSlashTest, CdataInHtmlContentIsABogusComment) {
  const char kInput[] = "<![CDATA[ > <base href=\"x\"> ]]>";
  ValidateNoChanges("cdata_html", kInput);
  EXPECT_EQ("base", recorder_.starts());
  CheckFlushes(kInput, kInput);

  ValidateNoChanges("cdata_svg",
                    "<svg><![CDATA[ > <base href=\"x\"> ]]></svg>");
  EXPECT_EQ("svg", recorder_.starts());

  SetupWriter();
  output_buffer_.clear();
  html_parse_.StartParseWithType("http://test.com/x.xhtml", kContentTypeXhtml);
  html_parse_.ParseText(kInput);
  html_parse_.FinishParse();
  EXPECT_EQ(kInput, output_buffer_);
  EXPECT_EQ("", recorder_.starts());
}

// Parses inputs as XHTML, CE-HTML and HTML.
class HtmlXhtmlSectionTest : public HtmlIgnoredSlashTest {
 protected:
  struct Case {
    const char* input;
    const char* xhtml_starts;
    const char* html_starts;
    // If it is not the input.
    const char* html_output = nullptr;
  };

  // Checks which elements are seen, and that the output is as expected, with a
  // flush at every position.
  void Check(const Case& test) {
    const struct {
      const ContentType& type;
      const char* starts;
      const char* output;
    } kTypes[] = {
        {kContentTypeXhtml, test.xhtml_starts, test.input},
        {kContentTypeCeHtml, test.xhtml_starts, test.input},
        {kContentTypeHtml, test.html_starts,
         test.html_output != nullptr ? test.html_output : test.input}};
    SetupWriter();
    const StringPiece input(test.input);
    for (const auto& type : kTypes) {
      for (int i = 0; i < static_cast<int>(input.size()); ++i) {
        output_buffer_.clear();
        html_parse_.StartParseWithType(absl::StrFormat("http://test.com/%d", i),
                                       type.type);
        html_parse_.ParseText(input.substr(0, i));
        html_parse_.Flush();
        html_parse_.ParseText(input.substr(i));
        html_parse_.FinishParse();
        EXPECT_STREQ(type.output, output_buffer_)
            << type.type.mime_type() << " flush at " << i;
        EXPECT_EQ(type.starts, recorder_.starts())
            << input << " " << type.type.mime_type() << " flush at " << i;
      }
    }
  }
};

// In XHTML a comment, CDATA section or processing instruction in a <script> or
// <style> hides an end tag, as in the rest of the document. In HTML it does
// not.
TEST_F(HtmlXhtmlSectionTest, EndTagInSectionOfLiteralElement) {
  const Case kCases[] = {
      {"<script><![CDATA[</script><i>]]></script><b></b>", "script b",
       "script i b"},
      {"<style><![CDATA[</style><i>]]></style><b></b>", "style b", "style i b"},
      {"<script>/*<![CDATA[*/ x /*]]>*/</script><b></b>", "script b",
       "script b"},
      {"<style><!-- </style><i> --></style><b></b>", "style b", "style i b"},
      {"<script><!-- </script><i> --></script><b></b>", "script b",
       "script i b"},
      {"<script><?x </script><i> ?></script><b></b>", "script b", "script i b"},
      {"<script><![CDATA[]]]></script><b></b>", "script b", "script b"},
      {"<script><!--> </script><i> --></script><b></b>", "script b",
       "script i b"},
      // HTML's rule for a <script> in a comment is not one of XML.
      {"<script><!--<script>--></script><b></b>", "script b", "script b"},
      {"<script>a</script><b></b>", "script b", "script b"},
      {"<title><!-- </title><i> --></title><b></b>", "title b", "title i b"},
      {"<textarea><![CDATA[</textarea><i>]]></textarea><b></b>", "textarea b",
       "textarea i b"},
      // Not closed.
      {"<style><!-- </style><i>", "style", "style i"},
      {"<script><![CDATA[</script><i>", "script", "script i"},
  };
  for (const Case& test : kCases) {
    Check(test);
  }
}

// Outside such elements, a comment ends only at "-->" in XHTML, and a
// processing instruction only at "?>".
TEST_F(HtmlXhtmlSectionTest, CommentsAndInstructions) {
  const Case kCases[] = {
      {"<!--><i> --><b></b>", "b", "i b", "<!----><i> --><b></b>"},
      {"<!---><i> --><b></b>", "b", "i b", "<!----><i> --><b></b>"},
      {"<!-- x --!><i> --><b></b>", "b", "i b", "<!-- x --><i> --><b></b>"},
      {"<p><?x ><i> ?></p><b></b>", "p b", "p i b"},
      {"<?><i> ?><b></b>", "b", "i b"},
      {"<?x ?><i></i><?y ><u> ?"
       "?><b></b>",
       "i b", "i u b"},
      {"<!----><b></b>", "b", "b"},
      {"<!-- x --><b></b>", "b", "b"},
      {"<?x?><b></b>", "b", "b"},
      // Not closed.
      {"<b></b><!--><i>", "b", "b i", "<b></b><!----><i>"},
      {"<b></b><?x ><i>", "b", "b i"},
  };
  for (const Case& test : kCases) {
    Check(test);
  }
}

TEST_F(HtmlIgnoredSlashTest, CdataSectionEndAfterMoreBracketsAcrossFlushes) {
  const char kInput[] =
      "<svg><![CDATA[x]]]></svg><base href=\"x\"><svg><![CDATA[]]]></svg>]]>"
      "<title><base href=\"y\"></title><svg><![CDATA[a]]]]>b</svg>";
  ValidateNoChanges("cdata_end_brackets_flushes", kInput);
  EXPECT_EQ("svg base svg title svg", recorder_.starts());
  CheckFlushes(kInput, kInput);
}

// HTML inside SVG and MathML integration points (foreignObject, desc, mi,
// annotation-xml): "/>" follows the browser's rules, and where browsers may
// build a different tree from what follows (an end tag that closes nothing
// here, or SVG or MathML elements by the HTML rules; a start tag browsers
// ignore or handle apart; content browsers may read as text), the rest of
// the input is passed through as text.
class HtmlIntegrationPointTest : public HtmlAnnotationTest {
 protected:
  // Parses input in one piece, then with a flush at every position: the
  // output always matches the input, and the parse passes the rest through
  // (or not) as expected.
  void Check(StringPiece input, StringPiece expected_annotation,
             bool passes_through) {
    ResetAnnotation();
    ValidateNoChanges("foreign", input);
    if (!expected_annotation.empty()) {
      EXPECT_EQ(expected_annotation, annotation()) << input;
    }
    EXPECT_EQ(passes_through, html_parse_.passing_through()) << input;
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      output_buffer_.clear();
      html_parse_.StartParse(absl::StrFormat("http://test.com/%d.html", i));
      html_parse_.ParseText(input.substr(0, i));
      html_parse_.Flush();
      html_parse_.ParseText(input.substr(i));
      html_parse_.FinishParse();
      EXPECT_EQ(input, output_buffer_) << input << " flush at " << i;
      EXPECT_EQ(passes_through, html_parse_.passing_through())
          << input << " flush at " << i;
    }
  }
  // The same, without checking the events.
  void Check(StringPiece input, bool passes_through) {
    Check(input, "", passes_through);
  }
};

// Inline SVG and MathML written as browsers expect are parsed as before.
TEST_F(HtmlIntegrationPointTest, WellNestedForeignContentIsParsed) {
  const char* const kInputs[] = {
      "<svg viewBox=\"0 0 10 10\"><path d=\"M0 0h10\"/><g><circle r=\"1\"/>"
      "</g></svg><link href=x>",
      "<p><svg width=10><use href=\"#i\"/></svg> text</p><link href=x>",
      "<svg><title>t</title><desc>d</desc><style>g{}</style><script>s</script>"
      "<a href=y><text>t</text></a></svg><link href=x>",
      "<svg/><svg><g/></svg><link href=x>",
      "<table><tr><td><svg><rect/></svg></td></tr></table><link href=x>",
      "<ul><li><svg><path/></svg></li><li>b</li></ul><link href=x>",
      "<math><mi>x</mi><mo>+</mo><mn>1</mn></math><link href=x>",
      "<math><mrow><mi>x</mi></mrow><annotation-xml encoding=text/html>"
      "<span>x</span></annotation-xml></math><link href=x>",
      "<svg><foreignObject><div><p>a</p><span>b</span><b>c</b></div>"
      "</foreignObject></svg><link href=x>",
      "<svg><foreignObject><ul><li>a</li><li>b<li>c</ul><table><tr><td>d"
      "</td></tr></table></foreignObject></svg><link href=x>",
      "<svg><foreignObject><h1>a</h1><h2>b</h2><button>c</button><dl><dt>d"
      "<dd>e</dl></foreignObject></svg><link href=x>",
      "<svg><foreignObject><ruby>a<rp>(</rp><rt>b</rt><rp>)</rp></ruby>"
      "</foreignObject></svg><link href=x>",
      "<svg><foreignObject><p>c<p>d</p></foreignObject></svg><link href=x>",
      "<svg><foreignObject><select><option>e<option>f</select>"
      "</foreignObject></svg><link href=x>",
      "<svg><foreignObject><div><b>x</b></div></foreignObject><link href=x>",
      "<svg><foreignObject><div><span></div></svg></span></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><br/><img/>x</foreignObject><link href=x>",
      "<svg><foreignObject><template><div/></template></foreignObject>"
      "</svg><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, false);
  }
}

// Inside an integration point, browsers ignore the slash on an HTML element
// that is not void; it stays open here too, and the slash is written back.
TEST_F(HtmlIntegrationPointTest, SlashIgnoredInIntegrationPoint) {
  Check(
      "<svg><foreignObject><span/>a</span><div/>b</div></foreignObject>"
      "</svg><link href=x>",
      "+svg +foreignObject +span 'a' -span(e) +div 'b' -div(e) "
      "-foreignObject(e) -svg(e) +link:href=x -link(i)",
      false);
  Check("<math><mi><span/>x</span></mi></math><link href=x>",
        "+math +mi +span 'x' -span(e) -mi(e) -math(e) +link:href=x -link(i)",
        false);
  // The </svg> is ignored in browsers too, but the rest is passed through.
  Check(
      "<svg><foreignObject><span/></svg></span></foreignObject>"
      "<link href=x>",
      "+svg +foreignObject +span '</svg></span></foreignObject><link href=x>' "
      "-span(u) -foreignObject(u) -svg(u)",
      true);
}

// In <mi>, <mglyph> is a MathML element here; inside the <span/>, browsers
// make it an HTML one.  The </mi> after it closes nothing.
TEST_F(HtmlIntegrationPointTest, SlashIgnoredInMathMlTextIntegrationPoint) {
  Check("<math><mi><span/><mglyph></mi></math>",
        "+math +mi +span +mglyph '</mi></math>' -mglyph(u) -span(u) -mi(u) "
        "-math(u)",
        true);
}

TEST_F(HtmlIntegrationPointTest, XmlDocumentHonorsTheSlashInIntegrationPoint) {
  SetupWriter();
  output_buffer_.clear();
  html_parse_.StartParseWithType("http://test.com/x.xhtml", kContentTypeXhtml);
  const char kInput[] =
      "<svg><foreignObject><div/><p>a</p></foreignObject></svg>";
  html_parse_.ParseText(kInput);
  html_parse_.FinishParse();
  EXPECT_EQ(kInput, output_buffer_);
  EXPECT_EQ(
      "+svg +foreignObject +div -div(b) +p 'a' -p(e) -foreignObject(e) "
      "-svg(e)",
      annotation());
  EXPECT_FALSE(html_parse_.passing_through());
}

// An end tag in SVG or MathML content, or in an integration point, that
// closes nothing here: browsers may close an element with it that this
// parser closed early (<div/>, or one skipped by an end tag), or that they
// reopened, or ignore it where this parser would not.  The rest is passed
// through.
TEST_F(HtmlIntegrationPointTest, UnmatchedEndTagStopsTheParse) {
  const char* const kInputs[] = {
      "<div/><svg></div><link href=x>",
      "<span/><svg></span><link href=x>",
      "<x-foo/><svg></x-foo><link href=x>",
      "<div><b></div><svg></b><link href=x>",
      "<div><span/></div><svg></span><link href=x>",
      "<svg></b><link href=x>",
      "<em><div></em><svg></em><link href=x>",
      "<svg><foreignObject><span><div></span></svg></div></span>"
      "</foreignObject><link href=x>",
      "<math><mi><span><div></span></math></div></span></mi><link href=x>",
      "<svg><desc><span><div></span></svg></div></span></desc><link href=x>",
      "<math><annotation-xml encoding=text/html><span><div></span></math>"
      "</div></span></annotation-xml><link href=x>",
      "<svg><foreignObject><em><div></em></svg></div></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><em><div><svg></em></div></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject></p><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// An end tag matched by the HTML rules that closes SVG or MathML elements
// on the way: the rest is passed through.
TEST_F(HtmlIntegrationPointTest, EndTagClosingForeignElementsStopsTheParse) {
  const char* const kInputs[] = {
      "<div><svg><g></div><link href=x>",
      "<b><svg><foreignObject><b/><svg></b><link href=x>",
      "<a><div><a><svg></a><link href=x>",
      "<table><tr><td><svg><foreignObject><div><svg></td><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// Browsers reopen a formatting element closed by another element's end tag
// or start tag at the next text, also in another integration point of the
// same SVG, and close an open <a> at an <a> start tag (<nobr> likewise).
TEST_F(HtmlIntegrationPointTest, FormattingElementsInIntegrationPoint) {
  const char* const kInputs[] = {
      "<svg><foreignObject><div><b></div>x</foreignObject></svg></b>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><b><i></b>x</foreignObject></svg></i>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><b><li>x</foreignObject></svg></b>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><a>x<a>y</foreignObject></svg></a>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><nobr>x<nobr>y</foreignObject></svg></nobr>"
      "</foreignObject><link href=x>",
      "<a><svg><foreignObject><a>x</foreignObject></svg><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// Start tags that browsers ignore, convert, or close other elements for
// inside an integration point.
TEST_F(HtmlIntegrationPointTest, StartTagsHandledApartStopTheParse) {
  const char* const kInputs[] = {
      "<svg><foreignObject><button><button></button></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><li><span><li></li></foreignObject><link href=x>",
      "<svg><foreignObject><h1><h2></h2></foreignObject><link href=x>",
      "<svg><foreignObject><dd><span><dt></dt></foreignObject><link href=x>",
      "<form><svg><foreignObject><form></form></foreignObject><link href=x>",
      "<svg><foreignObject><table><table></table></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><select><select></foreignObject><link href=x>",
      "<svg><foreignObject><body></foreignObject><link href=x>",
      "<svg><foreignObject><head></foreignObject><link href=x>",
      "<svg><foreignObject><html></foreignObject><link href=x>",
      "<svg><foreignObject><frameset></foreignObject><link href=x>",
      "<svg><foreignObject><caption></foreignObject><link href=x>",
      "<svg><foreignObject><tr><td></td></foreignObject><link href=x>",
      "<svg><foreignObject><image></foreignObject><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// Elements that the auto-close rules here close at a start tag, where
// browsers keep them open (an inline element such as <q> or <cite> at a
// list start tag, <optgroup> at <optgroup>) or close them only in a ruby
// (<rp>, <rt>).
TEST_F(HtmlIntegrationPointTest, AutoCloseBrowsersDoNotApplyStopsTheParse) {
  const char* const kInputs[] = {
      "<svg><foreignObject><q><li></li></foreignObject></svg></q>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><cite><ul><li>a</ul></cite></foreignObject>"
      "<link href=x>",
      "<math><mi><kbd><dd>x</mi></math></kbd></mi><link href=x>",
      "<svg><foreignObject><optgroup><optgroup>x</foreignObject></svg>"
      "</optgroup></foreignObject><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// The same for a <rp> closed at a <rt> with no <ruby> open.  The writer adds
// the end tag of an auto-closed <rp>, as elsewhere.
TEST_F(HtmlIntegrationPointTest, RubyAutoCloseWithoutRubyStopsTheParse) {
  ValidateExpected(
      "rp_without_ruby",
      "<svg><foreignObject><rp>(<rt>x</foreignObject></svg></rp>"
      "</foreignObject><link href=x>",
      "<svg><foreignObject><rp>(</rp><rt>x</foreignObject></svg></rp>"
      "</foreignObject><link href=x>");
  EXPECT_TRUE(html_parse_.passing_through());
}

// A </form> closes the form element when it is the current node, as in
// browsers; past other elements browsers remove the form element alone, and
// the rest is passed through.
TEST_F(HtmlIntegrationPointTest, FormEndTagInIntegrationPoint) {
  Check(
      "<svg><foreignObject><form>a</form></foreignObject></svg>"
      "<link href=x>",
      "+svg +foreignObject +form 'a' -form(e) -foreignObject(e) -svg(e) "
      "+link:href=x -link(i)",
      false);
  Check(
      "<svg><foreignObject><form><div></form></div></foreignObject>"
      "<link href=x>",
      true);
}

// Browsers that run scripts read the content of <noscript> as text, and
// all browsers that of <noembed> and <noframes>, and everything after
// <plaintext>.  Open together with SVG or MathML content, in either order,
// the rest is passed through.
TEST_F(HtmlIntegrationPointTest,
       TextInBrowsersWithForeignContentStopsTheParse) {
  const char* const kInputs[] = {
      "<svg><foreignObject><noscript><div><svg></noscript></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><noscript><div></noscript></foreignObject></svg>"
      "<link href=x>",
      "<svg><foreignObject><noembed><div></noembed></foreignObject>"
      "<link href=x>",
      "<svg><foreignObject><noframes><svg></noframes></foreignObject>"
      "<link href=x>",
      "<noscript><svg><desc><div></noscript><svg></div><link href=x>",
      "<noembed><svg><desc><div></noembed><svg></div><link href=x>",
      "<math><mi><plaintext/><link href=x>",
  };
  for (const char* input : kInputs) {
    Check(input, true);
  }
}

// No element is made from the markup after the point where the parse
// stops; it is written out as it came in.
TEST_F(HtmlIntegrationPointTest, MarkupAfterTheStopIsNotParsed) {
  Check("<div><div/><svg></div><svg></div><link href=x><p>a</p>",
        "+div +div -div(b) +svg -svg(u) -div(e) '<svg></div><link "
        "href=x><p>a</p>'",
        true);
}

// Elements left open by an ignored slash get their end tags written only
// when content is added after them, as elsewhere.  After the point where
// the parse stops, nothing is written for the elements open there.
TEST_F(HtmlEndTagAtEofTest, ElementsWithIgnoredSlashInIntegrationPoint) {
  CheckAppend("<html><body><svg><foreignObject><div/>x",
              "<html><body><svg><foreignObject><div/>x</div></foreignObject>"
              "</svg><script>s</script>",
              "<html><body><svg><foreignObject><div/>x</div></foreignObject>"
              "</svg></body></html><script>s</script>");
  CheckAppend("<html><body><math><mi><span/>x",
              "<html><body><math><mi><span/>x</span></mi></math>"
              "<script>s</script>",
              "<html><body><math><mi><span/>x</span></mi></math></body>"
              "</html><script>s</script>");
}

TEST_F(HtmlEndTagAtEofTest, PassedThroughInIntegrationPointGetsNoEndTags) {
  const char kInput[] = "<html><body><svg><foreignObject><div><b></div>x";
  append_.set_enabled(true);
  ValidateExpected("foreign_stop", kInput,
                   StrCat(kInput, "<script>s</script>"));
  EXPECT_TRUE(html_parse_.passing_through());
}

}  // namespace net_instaweb

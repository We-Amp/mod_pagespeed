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

#include "net/instaweb/rewriter/public/css_move_to_head_filter.h"

#include <cstddef>

#include "base/logging.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

namespace {

class CssMoveToHeadFilterTest : public RewriteTestBase {
 protected:
};

TEST_F(CssMoveToHeadFilterTest, MovesCssToHead) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char html_input[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "</head>\n"
      "<body>\n"
      "  Hello,\n"
      "  <link rel='stylesheet' href='a.css' type='text/css'>"  // no newline
      "<link rel='stylesheet' href='b.css' type='text/css'>\n"  // no indent
      "  <style type='text/css'>a {color: red }</style>\n"
      "  World!\n"
      "  <link rel='stylesheet' href='c.css' type='text/css'>\n"
      "</body>\n";

  static const char expected_output[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "<link rel='stylesheet' href='a.css' type='text/css'>"  // no newline
      "<link rel='stylesheet' href='b.css' type='text/css'>"  // no newline
      "<style type='text/css'>a {color: red }</style>"        // no newline
      "<link rel='stylesheet' href='c.css' type='text/css'>"  // no newline
      "</head>\n"
      "<body>\n"
      "  Hello,\n"
      "  \n"
      "  \n"
      "  World!\n"
      "  \n"
      "</body>\n";

  ValidateExpected("move_css_to_head", html_input, expected_output);
}

// An svg element opened in head and never closed is still open where the
// page writes </head>, so the end of head is inside that svg.  The style is
// left in body rather than moved into the svg.
TEST_F(CssMoveToHeadFilterTest, DoesntMoveIntoUnclosedSvgInHead) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  ValidateNoChanges("svg_in_head",
                    "<head><svg><g></head>"
                    "<body><p>x</p><style>.a{color:red}</style></body>");
  ValidateExpected("no_svg",
                   "<head></head>"
                   "<body><p>x</p><style>.a{color:red}</style></body>",
                   "<head><style>.a{color:red}</style></head>"
                   "<body><p>x</p></body>");
}

// A move the parser refuses is not counted as one.
TEST_F(CssMoveToHeadFilterTest, RefusedMoveIsNotCounted) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  Variable* moved = statistics()->GetVariable("css_elements_moved");
  moved->Clear();
  ValidateNoChanges("svg_in_head_count",
                    "<head><svg><g></head>"
                    "<body><p>x</p><style>.a{color:red}</style></body>");
  EXPECT_EQ(0, moved->Get());
}

TEST_F(CssMoveToHeadFilterTest, DoesntMoveOutOfNoScript) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "</head>\n"
      "<body>\n"
      "  <style>a {color: red}</style>\n"
      "  <noscript>\n"
      "    <link rel='stylesheet' href='a.css'>\n"
      "  </noscript>\n"
      "  <style>p {color: blue}</style>\n"
      "</body>\n";
  static const char expected_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "<style>a {color: red}</style>"
      "</head>\n"
      "<body>\n"
      "  \n"
      "  <noscript>\n"
      "    <link rel='stylesheet' href='a.css'>\n"
      "  </noscript>\n"
      "  <style>p {color: blue}</style>\n"
      "</body>\n";

  ValidateExpected("noscript", input_html, expected_html);
}

TEST_F(CssMoveToHeadFilterTest, DoesntMoveScopedStyle) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "</head>\n"
      "<body>\n"
      "  <style>div {color: green}</style>\n"
      "  <style scoped>a {color: red}</style>\n"
      "  <style scoped='scoped'>p {color: blue}</style>\n"
      "  <link rel='stylesheet' href='a.css'>\n"
      "  <p>Blue with a <a href='scoped_style.html'>red link</a>"
      "</body>\n";
  static const char expected_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "<style>div {color: green}</style>"
      "</head>\n"
      "<body>\n"
      "  \n"
      "  <style scoped>a {color: red}</style>\n"
      "  <style scoped='scoped'>p {color: blue}</style>\n"
      "  <link rel='stylesheet' href='a.css'>\n"
      "  <p>Blue with a <a href='scoped_style.html'>red link</a>"
      "</body>\n";
  ValidateExpected("scoped_style", input_html, expected_html);
}

// Styles in a declarative shadow root apply only to that shadow tree; moving
// them to head would unstyle the component and style the page instead.
// Styles around the template keep moving.
TEST_F(CssMoveToHeadFilterTest, DoesntMoveOutOfDeclarativeShadowRoot) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head><title>Example</title></head>"
      "<body>"
      "<style>a {color: red}</style>"
      "<my-card>"
      "<template shadowrootmode='open'>"
      "<style>:host {display: block}</style>"
      "<link rel='stylesheet' href='card.css'>"
      "<slot></slot>"
      "</template>"
      "</my-card>"
      "<link rel='stylesheet' href='b.css'>"
      "</body>";
  static const char expected_html[] =
      "<head><title>Example</title>"
      "<style>a {color: red}</style>"
      "<link rel='stylesheet' href='b.css'>"
      "</head>"
      "<body>"
      "<my-card>"
      "<template shadowrootmode='open'>"
      "<style>:host {display: block}</style>"
      "<link rel='stylesheet' href='card.css'>"
      "<slot></slot>"
      "</template>"
      "</my-card>"
      "</body>";
  ValidateExpected("dsd", input_html, expected_html);
}

TEST_F(CssMoveToHeadFilterTest, DoesntMoveOutOfTemplates) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  // A plain (inert) template and a template nested in another one.
  static const char input_html[] =
      "<head></head>"
      "<body>"
      "<template id='row'><style>td {color: red}</style></template>"
      "<template id='outer'>"
      "<link rel='stylesheet' href='outer.css'>"
      "<template shadowrootmode='open'>"
      "<style>p {color: blue}</style>"
      "</template>"
      "<style>b {color: green}</style>"
      "</template>"
      "<style>i {color: gray}</style>"
      "</body>";
  static const char expected_html[] =
      "<head><style>i {color: gray}</style></head>"
      "<body>"
      "<template id='row'><style>td {color: red}</style></template>"
      "<template id='outer'>"
      "<link rel='stylesheet' href='outer.css'>"
      "<template shadowrootmode='open'>"
      "<style>p {color: blue}</style>"
      "</template>"
      "<style>b {color: green}</style>"
      "</template>"
      "</body>";
  ValidateExpected("templates", input_html, expected_html);
}

// A script inside a template is not the place to move page styles to: page
// CSS cannot go into a shadow tree (or into inert template content). Styles
// are neither moved into the template nor moved out of it.
TEST_F(CssMoveToHeadFilterTest, MoveAboveScriptsIgnoresTemplateContent) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);

  static const char input_html[] =
      "<head></head>"
      "<body>"
      "<template shadowrootmode='open'>"
      "<script src='in-template.js'></script>"
      "<style>p {color: blue}</style>"
      "</template>"
      "<script src='live.js'></script>"
      "<style>a {color: red}</style>"
      "</body>";
  static const char expected_html[] =
      "<head></head>"
      "<body>"
      "<template shadowrootmode='open'>"
      "<script src='in-template.js'></script>"
      "<style>p {color: blue}</style>"
      "</template>"
      "<style>a {color: red}</style>"
      "<script src='live.js'></script>"
      "</body>";
  ValidateExpected("template_script", input_html, expected_html);
}

// A <head> inside a template that closes before the page's own head is no
// place to move the page's styles to.
TEST_F(CssMoveToHeadFilterTest, TemplateHeadIsNoAnchor) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head><template><head><title>t</title></head></template>"
      "<title>x</title></head>"
      "<body><style>a {color: red}</style></body>";
  static const char expected_html[] =
      "<head><template><head><title>t</title></head></template>"
      "<title>x</title><style>a {color: red}</style></head>"
      "<body></body>";
  ValidateExpected("template_head", input_html, expected_html);
}

// The template check holds across a flush between the <template> start and
// its content, and a style that is not moved is not counted as moved.
TEST_F(CssMoveToHeadFilterTest, TemplateAcrossFlush) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);
  Variable* moved = statistics()->GetVariable("css_elements_moved");
  moved->Clear();

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<head></head><body><my-card><template shadowrootmode='open'>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "<script src='in-template.js'></script>"
      "<style>p {color: blue}</style>"
      "</template></my-card>"
      "<script src='live.js'></script>"
      "<style>a {color: red}</style>"
      "</body>");
  rewrite_driver()->FinishParse();

  EXPECT_EQ(
      "<head></head><body><my-card><template shadowrootmode='open'>"
      "<script src='in-template.js'></script>"
      "<style>p {color: blue}</style>"
      "</template></my-card>"
      "<style>a {color: red}</style>"
      "<script src='live.js'></script>"
      "</body>",
      output_buffer_);
  EXPECT_EQ(1, moved->Get());
}

// A </td> inside SVG <foreignObject> closes the cell, and the SVG elements
// open inside it.  Browsers close it there too, but from that end tag on the
// page is passed through as it came in: neither the template's style nor
// the style after the table is moved.
TEST_F(CssMoveToHeadFilterTest, TemplateAfterCellEndInForeignObject) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  ValidateNoChanges(
      "template_after_cell_end_in_foreign_object",
      "<head></head><body><table><tr><td><svg><foreignObject><div><svg></td>"
      "<template><style>p {color: blue}</style></template></tr></table>"
      "<style>i {color: gray}</style></body>");
}

// A </noscript> inside a template does not close the noscript around it, so
// the template's style stays where it is, also after a </noscript> that is
// hidden in a comment.
TEST_F(CssMoveToHeadFilterTest, NoscriptEndTagInTemplateKeepsStyle) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  ValidateNoChanges("noscript_end_tag_in_template_keeps_style",
                    "<head></head><body><noscript><!--</noscript>--><template>"
                    "</noscript><style>a {color: red}</style></template>"
                    "</noscript></body>");
}

// "@scope { ... }" without a scope-start selector styles only the subtree of
// the <style>'s parent, so moving that <style> to head would make it style
// the whole page. It stays, and like <style scoped> it is a barrier: moving
// the later style above it would flip the order of the two "i" rules, and
// the text would turn red instead of blue.
TEST_F(CssMoveToHeadFilterTest, DoesntMoveParentScopedStyle) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head></head>"
      "<body>"
      "<style>div {color: green}</style>"
      "<div class='card'>"
      "<style>@scope {p {color: red}} i {color: red}</style><p>x</p></div>"
      "<style>i {color: blue}</style>"
      "</body>";
  static const char expected_html[] =
      "<head><style>div {color: green}</style></head>"
      "<body>"
      "<div class='card'>"
      "<style>@scope {p {color: red}} i {color: red}</style><p>x</p></div>"
      "<style>i {color: blue}</style>"
      "</body>";
  ValidateExpected("parent_scoped", input_html, expected_html);
}

TEST_F(CssMoveToHeadFilterTest, MovesSelectorScopedStyle) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  // With a scope-start selector the rule does not depend on where the
  // <style> is.
  static const char input_html[] =
      "<head></head>"
      "<body>"
      "<div><style>@scope (.card) {p {color: red}}</style></div>"
      "</body>";
  static const char expected_html[] =
      "<head><style>@scope (.card) {p {color: red}}</style></head>"
      "<body>"
      "<div></div>"
      "</body>";
  ValidateExpected("selector_scoped", input_html, expected_html);
}

TEST_F(CssMoveToHeadFilterTest, MovePastScopedDiv) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char input_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "</head>\n"
      "<body>\n"
      "  <style>div {color: green}</style>\n"
      "  <div scoped>Just a div, move along!</div>\n"
      "  <style>p {color: blue}</style>\n"
      "  <link rel='stylesheet' href='a.css'>\n"
      "</body>\n";
  static const char expected_html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "<style>div {color: green}</style>"
      "<style>p {color: blue}</style>"
      "<link rel='stylesheet' href='a.css'>"
      "</head>\n"
      "<body>\n"
      "  \n"
      "  <div scoped>Just a div, move along!</div>\n"
      "  \n"
      "  \n"
      "</body>\n";
  ValidateExpected("scoped_div", input_html, expected_html);
}

TEST_F(CssMoveToHeadFilterTest, DoesntReorderCss) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  static const char html[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "</head>\n"
      "<body>\n"
      "  <link rel='stylesheet' href='a.css' type='text/css'>\n"
      "  <link rel='stylesheet' href='b.css' type='text/css'>\n"
      "  <style type='text/css'>a { color: red }</style>\n"
      "  <link rel='stylesheet' href='d.css' type='text/css'>\n"
      "</body>\n";

  Parse("no_reorder_css", html);
  LOG(INFO) << "output_buffer_ = " << output_buffer_;
  size_t a_loc = output_buffer_.find("href='a.css'");
  size_t b_loc = output_buffer_.find("href='b.css'");
  size_t c_loc = output_buffer_.find("a { color: red }");
  size_t d_loc = output_buffer_.find("href='d.css'");

  // Make sure that all attributes are in output_buffer_ ...
  EXPECT_NE(output_buffer_.npos, a_loc);
  EXPECT_NE(output_buffer_.npos, b_loc);
  EXPECT_NE(output_buffer_.npos, c_loc);
  EXPECT_NE(output_buffer_.npos, d_loc);

  // ... and that they are still in the right order (specifically, that
  // the last link wasn't moved above the style).
  EXPECT_LE(a_loc, b_loc);
  EXPECT_LE(b_loc, c_loc);
  EXPECT_LE(c_loc, d_loc);
}

TEST_F(CssMoveToHeadFilterTest, MovesAboveFirstScript) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);

  static const char input[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  <script src='b.js'></script>\n"
      "  <!-- Comment -->\n"
      "  <style>.foo { color: red }</style>\n"
      "  <script src='c.js'></script>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  <link rel='stylesheet' href='e.css'>\n"
      "</head>\n"
      "<body>\n"
      "  <link rel='stylesheet' type='text/css' href='f.css'>\n"
      "</body>\n";
  static const char expected_output[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  "
      "<style>.foo { color: red }</style>"
      "<link rel='stylesheet' href='e.css'>"
      "<link rel='stylesheet' type='text/css' href='f.css'>"
      "<script src='b.js'></script>\n"
      "  <!-- Comment -->\n"
      "  \n"
      "  <script src='c.js'></script>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  \n"
      "</head>\n"
      "<body>\n"
      "  \n"
      "</body>\n";
  ValidateExpected("move_above_first_script", input, expected_output);
}

TEST_F(CssMoveToHeadFilterTest, MovesAboveScriptAfterHead) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);

  static const char input[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  <!-- Comment -->\n"
      "  <style>.foo { color: red }</style>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  <link rel='stylesheet' href='e.css'>\n"
      "</head>\n"
      "<body>\n"
      "  <script src='b.js'></script>\n"
      "  <link rel='stylesheet' type='text/css' href='f.css'>\n"
      "</body>\n";
  static const char expected_output[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  <!-- Comment -->\n"
      "  <style>.foo { color: red }</style>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  <link rel='stylesheet' href='e.css'>\n"
      "</head>\n"
      "<body>\n"
      "  <link rel='stylesheet' type='text/css' href='f.css'>"
      "<script src='b.js'></script>\n"
      "  \n"
      "</body>\n";
  ValidateExpected("move_above_script_after_head", input, expected_output);
}

TEST_F(CssMoveToHeadFilterTest, MovesToHeadEvenIfScriptAfter) {
  options()->EnableFilter(RewriteOptions::kMoveCssToHead);
  options()->EnableFilter(RewriteOptions::kMoveCssAboveScripts);
  rewrite_driver_->AddFilters();

  static const char input[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  <!-- Comment -->\n"
      "  <style>.foo { color: red }</style>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  <link rel='stylesheet' href='e.css'>\n"
      "</head>\n"
      "<body>\n"
      "  <script src='b.js'></script>\n"
      "  <link rel='stylesheet' type='text/css' href='f.css'>\n"
      "</body>\n";
  static const char expected_output[] =
      "<head>\n"
      "  <title>Example</title>\n"
      "  <link rel='stylesheet' type='text/css' href='a.css'>\n"
      "  <meta name='application-name' content='Foo'>\n"
      "  <!-- Comment -->\n"
      "  <style>.foo { color: red }</style>\n"
      "  <link rel='icon' href='d.png'>\n"
      "  <link rel='stylesheet' href='e.css'>\n"
      "<link rel='stylesheet' type='text/css' href='f.css'>"
      "</head>\n"
      "<body>\n"
      "  <script src='b.js'></script>\n"
      "  \n"
      "</body>\n";
  ValidateExpected("move_above_first_script", input, expected_output);
}

TEST_F(CssMoveToHeadFilterTest, MoveToHeadFlushEdge) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>");
  rewrite_driver()->Flush();
  // Make it so that the </head> is the first thing in this flush window.
  // Test to make sure we don't break this corner case.
  rewrite_driver()->ParseText(
      // NOTE: It is important there are not spaces, etc. before the <script>
      // tag, those would become the first event.
      "</head>\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  </body>\n"
      "</html>\n");
  rewrite_driver()->FinishParse();

  // Check that we do still move the <link> tag to the edge of the flush window.
  // And more importantly that we don't lose the <link> or crash, etc.
  EXPECT_EQ(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "<link rel='stylesheet' type='text/css' href='f.css'>"
      "</head>\n"
      "  <body>\n"
      "    \n"
      "  </body>\n"
      "</html>\n",
      output_buffer_);
}

TEST_F(CssMoveToHeadFilterTest, MoveToHeadOverFlushEdge) {
  AddFilter(RewriteOptions::kMoveCssToHead);

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "</head>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  </body>\n"
      "</html>\n");
  rewrite_driver()->FinishParse();

  // </head> is out of flush window at rewrite time, so we don't move anything.
  EXPECT_EQ(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "</head>\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>\n"
      "  </body>\n"
      "</html>\n",
      output_buffer_);
}

TEST_F(CssMoveToHeadFilterTest, MoveAboveScriptsFlushEdge) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>");
  rewrite_driver()->Flush();
  // Make it so that the <script> is the first thing in this flush window.
  // Test to make sure we don't break this corner case.
  rewrite_driver()->ParseText(
      // NOTE: It is important there are not spaces, etc. before the <script>
      // tag, those would become the first event.
      "<script src='b.js'></script>\n"
      "  </head>\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  </body>\n"
      "</html>\n");
  rewrite_driver()->FinishParse();

  // Check that we do still move the <link> tag to the edge of the flush window.
  // And more importantly that we don't lose the <link> or crash, etc.
  EXPECT_EQ(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "<link rel='stylesheet' type='text/css' href='f.css'>"
      "<script src='b.js'></script>\n"
      "  </head>\n"
      "  <body>\n"
      "    \n"
      "  </body>\n"
      "</html>\n",
      output_buffer_);
}

TEST_F(CssMoveToHeadFilterTest, MoveAboveScriptsOverFlushEdge) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);

  SetupWriter();
  rewrite_driver()->StartParse(kTestDomain);
  rewrite_driver()->ParseText(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "<script src='b.js'></script>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  </head>\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>");
  rewrite_driver()->Flush();
  rewrite_driver()->ParseText(
      "\n"
      "  </body>\n"
      "</html>\n");
  rewrite_driver()->FinishParse();

  // <script> is out of flush window at rewrite time, so we don't move anything.
  // TODO(sligocki): Technically, we could move it into <head> still, but
  // I'm guessing this situation won't come up too much.
  EXPECT_EQ(
      "<html>\n"
      "  <head>\n"
      "    <title>Example</title>"
      "<script src='b.js'></script>\n"
      "  </head>\n"
      "  <body>\n"
      "    <link rel='stylesheet' type='text/css' href='f.css'>\n"
      "  </body>\n"
      "</html>\n",
      output_buffer_);
}

// Browsers read the content of <noembed> and <noframes> as text, and that of
// <noscript> as text when scripts run. Nothing is moved out of them, and a
// </head> or <script> inside one is no anchor for the page's styles.
const char* const kSometimesLiteralTags[] = {"noscript", "noembed", "noframes"};

TEST_F(CssMoveToHeadFilterTest, ToHeadDoesntMoveOutOfTextElements) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    ValidateNoChanges(StrCat("to_head_", tag),
                      StrCat("<head></head><body><", tag,
                             "><style>a {color: red}</style>"
                             "<link rel=stylesheet href=a.css></",
                             tag, "></body>"));
  }
}

TEST_F(CssMoveToHeadFilterTest, AboveScriptsDoesntMoveOutOfTextElements) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    ValidateNoChanges(
        StrCat("above_scripts_", tag),
        StrCat("<head></head><body><script src=x.js></script><", tag,
               "><style>a {color: red}</style>"
               "<link rel=stylesheet href=a.css></",
               tag, "></body>"));
  }
}

TEST_F(CssMoveToHeadFilterTest, TextElementScriptIsNoAnchor) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    ValidateNoChanges(
        StrCat("script_anchor_", tag),
        StrCat("<head></head><body><", tag, "><script src=x.js></script></",
               tag, "><style>a {color: red}</style></body>"));
    // A real script after the element is the anchor instead.
    ValidateExpected(StrCat("script_anchor_control_", tag),
                     StrCat("<head></head><body><", tag,
                            "><script src=x.js></script></", tag,
                            "><script src=y.js></script>"
                            "<style>a {color: red}</style></body>"),
                     StrCat("<head></head><body><", tag,
                            "><script src=x.js></script></", tag,
                            "><style>a {color: red}</style>"
                            "<script src=y.js></script></body>"));
  }
}

TEST_F(CssMoveToHeadFilterTest, TextElementHeadIsNoAnchor) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    // The style goes to the head the filters add for the page instead.
    ValidateExpected(StrCat("head_anchor_", tag),
                     StrCat("<body><", tag, "><head></head></", tag,
                            "><style>a {color: red}</style></body>"),
                     StrCat("<head><style>a {color: red}</style></head><body><",
                            tag, "><head></head></", tag, "></body>"));
  }
}

// The same styles outside those elements are still moved, in both modes.
TEST_F(CssMoveToHeadFilterTest, StylesBesideTextElementsStillMove) {
  AddFilter(RewriteOptions::kMoveCssToHead);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    ValidateExpected(StrCat("to_head_control_", tag),
                     StrCat("<head></head><body><", tag, "><p>x</p></", tag,
                            "><style>a {color: red}</style>"
                            "<link rel=stylesheet href=a.css></body>"),
                     StrCat("<head><style>a {color: red}</style>"
                            "<link rel=stylesheet href=a.css></head><body><",
                            tag, "><p>x</p></", tag, "></body>"));
  }
}

TEST_F(CssMoveToHeadFilterTest, StylesBesideTextElementsStillMoveAboveScript) {
  AddFilter(RewriteOptions::kMoveCssAboveScripts);
  for (const char* tag : kSometimesLiteralTags) {
    SCOPED_TRACE(tag);
    ValidateExpected(
        StrCat("above_scripts_control_", tag),
        StrCat("<head></head><body><script src=x.js></script><", tag,
               "><p>x</p></", tag, "><style>a {color: red}</style></body>"),
        StrCat("<head></head><body><style>a {color: red}</style>"
               "<script src=x.js></script><",
               tag, "><p>x</p></", tag, "></body>"));
  }
}

}  // namespace

}  // namespace net_instaweb

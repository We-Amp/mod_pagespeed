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

#include "net/instaweb/rewriter/public/redirect_on_size_limit_filter.h"

#include <algorithm>

#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/string_writer.h"
#include "test/net/instaweb/rewriter/rewrite_test_base.h"
#include "test/net/instaweb/rewriter/test_rewrite_driver_factory.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {

namespace {

static const char kScript[] =
    "<script type=\"text/javascript\">"
    "window.location=\"http://test.com/in.html?PageSpeed=off\";"
    "</script>";

}  // namespace

class RedirectOnSizeLimitFilterTest : public RewriteTestBase {
 public:
  RedirectOnSizeLimitFilterTest() : writer_(&output_) {}

 protected:
  void SetUp() override {}

  void SetupDriver(int size_limit) {
    options_->set_max_html_parse_bytes(size_limit);
    options_->EnableFilter(RewriteOptions::kHtmlWriterFilter);
    RewriteTestBase::SetUp();
    rewrite_driver()->AddFilters();
    rewrite_driver()->SetWriter(&writer_);
  }

  void ClearAndResetDriver(int size_limit) {
    delete rewrite_driver();
    delete other_rewrite_driver();
    output_.clear();
    options_ = new RewriteOptions(factory()->thread_system());
    other_options_ = new RewriteOptions(factory()->thread_system());
    SetupDriver(size_limit);
  }

  void CheckOutput(int start_index, int end_index,
                   bool should_flush_before_size, const GoogleString& input,
                   const GoogleString& expected_output) {
    for (int i = start_index; i < end_index; ++i) {
      ClearAndResetDriver(i);
      if (should_flush_before_size && i > 2) {
        html_parse()->StartParse("http://test.com/in.html");
        int split = std::min(static_cast<int>(input.size()) - 1, i);
        html_parse()->ParseText(input.substr(0, split));
        html_parse()->Flush();
        html_parse()->ParseText(input.substr(split, input.size() - 1));
        html_parse()->FinishParse();
      } else {
        Parse("in", input);
      }
      EXPECT_EQ(expected_output, output_);
    }
  }

  bool AddHtmlTags() const override { return false; }
  bool AddBody() const override { return false; }

  GoogleString output_;

 private:
  StringWriter writer_;

  RedirectOnSizeLimitFilterTest(const RedirectOnSizeLimitFilterTest&) = delete;
  RedirectOnSizeLimitFilterTest& operator=(const RedirectOnSizeLimitFilterTest&) = delete;
};

TEST_F(RedirectOnSizeLimitFilterTest, TestOneFlushWindow) {
  static const char input[] =
      "<html>"                                                   // 6 chars
      "<input type=\"text\"/>"                                   // 20 chars
      "<script type=\"text/javascript\">alert('123');</script>"  // 53 chars
      "<!--[if IE]>...<![endif]-->"                              // 27 chars
      "<table><tr><td>blah</td></tr></table>"                    // 37 chars
      "</html>";                                                 // 7 chars

  SetupDriver(-1);
  Parse("in", input);
  EXPECT_EQ(input, output_);

  CheckOutput(0, 1, false, input, input);

  CheckOutput(1, 149, false, input,
              absl::StrFormat("<html>%s</html>", kScript));

  CheckOutput(150, 180, false, input, input);
}

TEST_F(RedirectOnSizeLimitFilterTest, TestFlushBeforeLimit) {
  const char input[] =
      "<html>"                                                   // 6 chars
      "<input type=\"text\"/>"                                   // 20 chars
      "<script type=\"text/javascript\">alert('123');</script>"  // 53 chars
      "<!--[if IE]>...<![endif]-->"                              // 27 chars
      "<table><tr><td>blah</td></tr></table>"                    // 37 chars
      "</html>";                                                 // 7 chars

  SetupDriver(-1);
  Parse("in", input);
  EXPECT_EQ(input, output_);

  CheckOutput(0, 1, true, input, input);

  CheckOutput(1, 6, true, input, absl::StrFormat("<html>%s</html>", kScript));

  CheckOutput(
      6, 26, true, input,
      absl::StrFormat("<html>%s<input type=\"text\"/></html>", kScript));

  CheckOutput(
      26, 57, true, input,
      absl::StrFormat("<html><input type=\"text\"/>%s"
                      "<script type=\"text/javascript\"></script></html>",
                      kScript));

  CheckOutput(57, 79, true, input,
              absl::StrFormat(
                  "<html><input type=\"text\"/>"
                  "%s<script type=\"text/javascript\">alert('123');</script>"
                  "</html>",
                  kScript));

  CheckOutput(
      79, 113, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->%s<table></table></html>",
                      kScript));

  CheckOutput(
      113, 117, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->"
                      "<table>%s<tr></tr></table></html>",
                      kScript));

  CheckOutput(
      117, 121, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->"
                      "<table><tr>%s<td></td></tr></table></html>",
                      kScript));

  CheckOutput(
      121, 130, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->"
                      "<table><tr><td>blah</td>%s</tr></table></html>",
                      kScript));

  CheckOutput(
      130, 135, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->"
                      "<table><tr><td>blah</td></tr>%s</table></html>",
                      kScript));

  CheckOutput(
      135, 150, true, input,
      absl::StrFormat("<html><input type=\"text\"/>"
                      "<script type=\"text/javascript\">alert('123');</script>"
                      "<!--[if IE]>...<![endif]-->"
                      "<table><tr><td>blah</td></tr></table>%s</html>",
                      kScript));

  CheckOutput(150, 160, true, input, input);
}

// Whatever the limit, the redirect script is never put inside a <template>,
// where it would not run: the </template> end gets it instead.
TEST_F(RedirectOnSizeLimitFilterTest, NotInsideTemplate) {
  const GoogleString input =
      "<html><div>a</div>"
      "<template><p>bbbbbbbbbb</p><p>cc</p></template>"
      "<my-card><template shadowrootmode=\"open\"><p>dddddddddd</p>"
      "</template></my-card><div>e</div></html>";
  SetupDriver(-1);
  Parse("in", input);
  EXPECT_EQ(input, output_);

  for (bool flush : {false, true}) {
    for (int i = 1; i < static_cast<int>(input.size()); ++i) {
      ClearAndResetDriver(i);
      if (flush && i > 2) {
        html_parse()->StartParse("http://test.com/in.html");
        int split = std::min(static_cast<int>(input.size()) - 1, i);
        html_parse()->ParseText(input.substr(0, split));
        html_parse()->Flush();
        html_parse()->ParseText(input.substr(split));
        html_parse()->FinishParse();
      } else {
        Parse("in", input);
      }
      // Every limit below the input size gets a redirect.
      const size_t redirect = output_.find("window.location");
      EXPECT_NE(GoogleString::npos, redirect)
          << "limit " << i << (flush ? " with flush: " : ": ") << output_;
      if (redirect == GoogleString::npos) {
        continue;
      }
      // The redirect is not between a <template> and its </template>.
      const size_t open = output_.rfind("<template", redirect);
      if (open != GoogleString::npos) {
        const size_t close = output_.find("</template>", open);
        EXPECT_TRUE(close != GoogleString::npos && close < redirect)
            << "limit " << i << (flush ? " with flush: " : ": ") << output_;
      }
    }
  }
}

// A <template> that is never closed, with the limit crossed in a final chunk
// that holds only text: the template's close is written and the redirect is
// never inside the template. Checked for a plain and a declarative shadow
// root template, with and without a flush before the text.
TEST_F(RedirectOnSizeLimitFilterTest, UnclosedTemplateTextOnlyFinalChunk) {
  SetupDriver(-1);
  for (const char* tmpl :
       {"<template>", "<template shadowrootmode=\"open\">"}) {
    const GoogleString prefix = StrCat("<html><body>", tmpl, "<p>x</p>");
    const GoogleString text = "yyyyyyyyyyyyyyyyyyyy";
    const int input_size = prefix.size() + text.size();
    for (bool flush : {false, true}) {
      for (int i = prefix.size(); i < input_size; ++i) {
        ClearAndResetDriver(i);
        html_parse()->StartParse("http://test.com/in.html");
        html_parse()->ParseText(prefix);
        if (flush) {
          html_parse()->Flush();
        }
        html_parse()->ParseText(text);
        html_parse()->FinishParse();
        // Without a flush the filter sees the whole document after the limit
        // is reached, so the redirect goes first in <html>. With one, the
        // template's close is the first element event after the limit.
        const GoogleString content =
            StrCat("<body>", tmpl, "<p>x</p>", text, "</template>");
        const GoogleString expected =
            flush ? StrCat("<html>", content, kScript, "</body></html>")
                  : StrCat("<html>", kScript, content, "</body></html>");
        EXPECT_EQ(expected, output_)
            << "limit " << i << (flush ? " with flush" : "");
      }
    }
  }
}

// Whatever the limit, the redirect script is never put inside a <noscript>,
// <noembed> or <noframes>, whose content browsers may read as text.
TEST_F(RedirectOnSizeLimitFilterTest, NotInsideTextElements) {
  SetupDriver(-1);
  for (const char* tag : {"noscript", "noembed", "noframes"}) {
    SCOPED_TRACE(tag);
    const GoogleString input =
        StrCat("<html><div>a</div><", tag, "><p>bbbbbbbbbb</p><p>cc</p></", tag,
               "><div>e</div></html>");
    const GoogleString open_tag = StrCat("<", tag, ">");
    const GoogleString close_tag = StrCat("</", tag, ">");
    for (bool flush : {false, true}) {
      for (int i = 1; i < static_cast<int>(input.size()); ++i) {
        ClearAndResetDriver(i);
        if (flush && i > 2) {
          html_parse()->StartParse("http://test.com/in.html");
          int split = std::min(static_cast<int>(input.size()) - 1, i);
          html_parse()->ParseText(input.substr(0, split));
          html_parse()->Flush();
          html_parse()->ParseText(input.substr(split));
          html_parse()->FinishParse();
        } else {
          Parse("in", input);
        }
        const size_t redirect = output_.find("window.location");
        EXPECT_NE(GoogleString::npos, redirect)
            << "limit " << i << (flush ? " with flush: " : ": ") << output_;
        if (redirect == GoogleString::npos) {
          continue;
        }
        const size_t open = output_.rfind(open_tag, redirect);
        if (open != GoogleString::npos) {
          const size_t close = output_.find(close_tag, open);
          EXPECT_TRUE(close != GoogleString::npos && close < redirect)
              << "limit " << i << (flush ? " with flush: " : ": ") << output_;
        }
      }
    }
  }
}

TEST_F(RedirectOnSizeLimitFilterTest, TestEscapingAndFlush) {
  SetupDriver(100);
  static const char kOutput[] =
      "<html>"
      "<input type=\"text\"/>"
      "<script type=\"text/javascript\">"
      "window.location=\"http://test.com/in.html?"
      "%27"
      "(\\x26PageSpeed=off\";"
      "</script>"
      "<script type=\"text/javascript\">alert('123');</script>"
      "</html>";

  html_parse()->StartParse("http://test.com/in.html?'(");
  html_parse()->ParseText(
      "<html><input type=\"text\"/>"
      "<script type=\"text/javascript\">");
  html_parse()->Flush();
  html_parse()->ParseText(
      "alert('123');</script>"
      "<!--[if IE]>...<![endif]-->"
      "<table><tr><td>blah</td></tr></table></html>");
  html_parse()->FinishParse();

  EXPECT_EQ(kOutput, output_);
}

TEST_F(RedirectOnSizeLimitFilterTest, NoRedirectScriptWhenCspForbidsInline) {
  // The redirect is an inline script; a policy without 'unsafe-inline' would
  // block it, so none is injected.
  static const char kFirst[] =
      "<html>"
      "<meta http-equiv=\"Content-Security-Policy\" content=\"script-src *;\">";
  static const char kSecond[] = "<table><tr><td>blah</td></tr></table></html>";
  SetupDriver(80);
  html_parse()->StartParse("http://test.com/in.html");
  html_parse()->ParseText(kFirst);
  html_parse()->Flush();
  html_parse()->ParseText(kSecond);
  html_parse()->FinishParse();
  EXPECT_EQ(StringPiece::npos, output_.find("window.location")) << output_;
}

TEST_F(RedirectOnSizeLimitFilterTest, NoRedirectScriptWhenCspHeaderForbidsInline) {
  // Same as above with the policy delivered as a response header, so it is
  // known before the first byte of the document.
  static const char input[] =
      "<html><table><tr><td>blah</td></tr></table></html>";
  SetupDriver(10);
  ResponseHeaders headers;
  headers.Add("Content-Security-Policy", "script-src *;");
  rewrite_driver()->set_response_headers_ptr(&headers);
  Parse("in", input);
  EXPECT_EQ(StringPiece::npos, output_.find("window.location")) << output_;
}

}  // namespace net_instaweb

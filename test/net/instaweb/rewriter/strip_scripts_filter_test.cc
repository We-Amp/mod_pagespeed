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

#include "net/instaweb/rewriter/public/strip_scripts_filter.h"

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/html/html_parse.h"
#include "test/pagespeed/kernel/base/gtest.h"
#include "test/pagespeed/kernel/html/html_parse_test_base.h"

namespace net_instaweb {

class StripScriptsFilterTest : public HtmlParseTestBase {
 protected:
  StripScriptsFilterTest() : strip_scripts_filter_(&html_parse_) {
    html_parse_.AddFilter(&strip_scripts_filter_);
  }

  bool AddBody() const override { return false; }

 private:
  StripScriptsFilter strip_scripts_filter_;

  StripScriptsFilterTest(const StripScriptsFilterTest&) = delete;
  StripScriptsFilterTest& operator=(const StripScriptsFilterTest&) = delete;
};

TEST_F(StripScriptsFilterTest, RemoveScriptSrc) {
  ValidateExpected("remove_script_src",
                   "<head><script src='http://www.google.com/javascript"
                   "/ajax_apis.js'></script></head><body>Hello, world!</body>",
                   "<head></head><body>Hello, world!</body>");
}

TEST_F(StripScriptsFilterTest, RemoveScriptInline) {
  ValidateExpected("remove_script_src",
                   "<head><script>alert('Alert, alert!')"
                   "</script></head><body>Hello, world!</body>",
                   "<head></head><body>Hello, world!</body>");
}

TEST_F(StripScriptsFilterTest, KeepScriptInsideSometimesLiteralElement) {
  // Content of noscript, noembed and noframes is left as it is; a script
  // outside them is removed.
  for (const char* name : {"noscript", "noembed", "noframes"}) {
    ValidateExpected(
        name,
        StrCat("<body><", name, ">a<script>x</script>b</", name,
               "><script>y</script></body>"),
        StrCat("<body><", name, ">a<script>x</script>b</", name, "></body>"));
  }
}

// A script whose text passes the 10 MB token limit is closed before that
// text, which is passed through with its end tag; the script is kept, so its
// text is not served as page content.
TEST_F(StripScriptsFilterTest, KeepHugeScriptWithItsText) {
  GoogleString rest = "<script>var a = \"";
  rest.append(10 * 1024 * 1024 + 2, 'A');
  rest += "\";</script><script>y</script></body>";
  // The test base wraps the input in <html>, so the output starts with it.
  Parse("huge_script", StrCat("<head><script>x</script></head><body>", rest));
  const GoogleString expected =
      StrCat("<html>\n<head></head><body>", rest, "</html>");
  EXPECT_TRUE(expected == output_buffer_) << output_buffer_.substr(0, 200);
}

}  // namespace net_instaweb

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The curl fetcher is handed GoogleUrl's serialization of a URL and parses it
// again with its own parser.  It must connect to the host and port GoogleUrl
// reports -- the ones domain authorization and origin mapping looked at --
// or refuse the URL.  This runs every row of the shared URL corpus through
// GoogleUrl on the parser this build uses, then through curl.

#include <arpa/inet.h>
#include <curl/curl.h>

#include <cstdlib>
#include <cstring>

#include "base/logging.h"
#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/google_url.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

int HexValue(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// The corpus escapes (tools/url-corpus/README.md): \\, \t, \n, \r, \xHH.
GoogleString UnescapeField(StringPiece field) {
  GoogleString out;
  for (size_t i = 0; i < field.size(); ++i) {
    if (field[i] != '\\' || i + 1 >= field.size()) {
      out.push_back(field[i]);
      continue;
    }
    const char next = field[++i];
    if (next == 't') {
      out.push_back('\t');
    } else if (next == 'n') {
      out.push_back('\n');
    } else if (next == 'r') {
      out.push_back('\r');
    } else if (next == 'x' && i + 2 < field.size() &&
               HexValue(field[i + 1]) >= 0 && HexValue(field[i + 2]) >= 0) {
      out.push_back(static_cast<char>(HexValue(field[i + 1]) * 16 +
                                      HexValue(field[i + 2])));
      i += 2;
    } else {
      out.push_back(next);
    }
  }
  return out;
}

// Two host texts name the same host: equal ignoring case, or the same IPv6
// address written two ways ("[::102:304]" and "[::1.2.3.4]").
bool SameHost(StringPiece a, StringPiece b) {
  if (StringCaseEqual(a, b)) {
    return true;
  }
  if (a.size() < 2 || b.size() < 2 || a[0] != '[' || b[0] != '[') {
    return false;
  }
  unsigned char a6[16], b6[16];
  const GoogleString a_text(a.substr(1, a.size() - 2));
  const GoogleString b_text(b.substr(1, b.size() - 2));
  return inet_pton(AF_INET6, a_text.c_str(), a6) == 1 &&
         inet_pton(AF_INET6, b_text.c_str(), b6) == 1 &&
         memcmp(a6, b6, sizeof(a6)) == 0;
}

class CurlPart {
 public:
  CurlPart(CURLU* url, CURLUPart part, unsigned int flags) {
    ok_ = curl_url_get(url, part, &value_, flags) == CURLUE_OK;
  }
  ~CurlPart() { curl_free(value_); }
  bool ok() const { return ok_ && value_ != nullptr; }
  StringPiece value() const { return ok() ? StringPiece(value_) : ""; }

 private:
  char* value_ = nullptr;
  bool ok_ = false;
};

// The host and port curl would connect to, or false when it refuses the URL.
bool CurlTarget(const GoogleString& spec, GoogleString* host, int* port) {
  CURLU* url = curl_url();
  bool ok = curl_url_set(url, CURLUPART_URL, spec.c_str(), 0) == CURLUE_OK;
  if (ok) {
    CurlPart curl_host(url, CURLUPART_HOST, 0);
    CurlPart curl_port(url, CURLUPART_PORT, CURLU_DEFAULT_PORT);
    ok = curl_host.ok() && curl_port.ok();
    if (ok) {
      *host = curl_host.value().as_string();
      *port = atoi(curl_port.value().as_string().c_str());
    }
  }
  curl_url_cleanup(url);
  return ok;
}

TEST(CurlHostAgreementTest, CurlConnectsWhereGoogleUrlSays) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString text;
  const GoogleString path = StrCat(
      GTestSrcDir(), "/test/pagespeed/kernel/http/testdata/url-corpus-v1.tsv");
  ASSERT_TRUE(file_system.ReadFile(path.c_str(), &text, &handler)) << path;
  StringPieceVector lines;
  SplitStringPieceToVector(text, "\n", &lines, true);
  int web_valid = 0, agreed = 0, refused = 0;
  for (const StringPiece line : lines) {
    if (line.starts_with("#") || line.starts_with("id\t")) {
      continue;
    }
    StringPieceVector fields;
    SplitStringPieceToVector(line, "\t", &fields, false);
    ASSERT_GE(fields.size(), 3U) << line;
    const GoogleString base = UnescapeField(fields[1]);
    const GoogleString input = UnescapeField(fields[2]);
    GoogleUrl url;
    if (base.empty()) {
      url.Reset(input);
    } else {
      GoogleUrl base_url(base);
      if (!base_url.IsAnyValid()) {
        continue;
      }
      url.Reset(base_url, input);
    }
    if (!url.IsWebValid()) {
      continue;
    }
    ++web_valid;
    const GoogleString spec = url.Spec().as_string();
    GoogleString host;
    int port = 0;
    if (!CurlTarget(spec, &host, &port)) {
      ++refused;
      continue;
    }
    ++agreed;
    EXPECT_TRUE(SameHost(url.Host(), host))
        << fields[0] << ": " << spec << " curl host " << host;
    EXPECT_EQ(url.EffectiveIntPort(), port) << fields[0] << ": " << spec;
  }
  EXPECT_GT(web_valid, 1000);
  EXPECT_EQ(web_valid, agreed + refused);
  LOG(INFO) << web_valid << " web-valid rows: curl reads " << agreed
            << " alike and refuses " << refused;
}

}  // namespace
}  // namespace net_instaweb

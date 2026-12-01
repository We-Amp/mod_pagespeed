// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The shared URL corpus (testdata/url-corpus-v1.tsv) is checked into this
// repository and into pagespeed-optimizer with the same bytes; the googleurl
// reference file next to it (url-corpus-v1.gurl.tsv) is this repository's
// only. Each file's .sha256 pins its bytes: an edit that does not come from
// tools/url-corpus/generate.py, with the .sha256 files regenerated alongside,
// fails here. The test also checks the tables' shape, so a runner reading
// them can rely on it.

#include <openssl/sha.h>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "pagespeed/kernel/base/null_message_handler.h"
#include "pagespeed/kernel/base/stdio_file_system.h"
#include "pagespeed/kernel/base/string_util.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace {

constexpr char kDir[] = "/test/pagespeed/kernel/http/testdata/";
constexpr char kCorpusName[] = "url-corpus-v1.tsv";
constexpr char kGurlName[] = "url-corpus-v1.gurl.tsv";
constexpr char kCorpusHeader[] = "id\tbase\tinput\tvalid\thref\tclass\tsource";
constexpr char kGurlHeader[] = "id\tgurl_valid\tgurl_href";
// The reference file's header names the corpus it was generated with.
constexpr char kCorpusShaPrefix[] = "# url-corpus-v1.tsv sha256: ";

// The values the class and source columns may take (tools/url-corpus/README.md).
const char* const kClasses[] = {
    "non-web-scheme", "ipv6-host-form",   "idn-host",
    "star-host",      "space-in-host",    "quote-in-userinfo",
    "pipe-in-path",   "pct2e-in-segment", "pct2e2e-segment"};
const char* const kSources[] = {"curated",      "wpt",
                                "module-edge",  "module-golden-rel",
                                "module-tests", "module-sweep"};

template <size_t N>
bool OneOf(const char* const (&values)[N], const GoogleString& value) {
  for (const char* v : values) {
    if (value == v) return true;
  }
  return false;
}

GoogleString ReadTestFile(const char* name) {
  StdioFileSystem file_system;
  NullMessageHandler handler;
  GoogleString text;
  const GoogleString path = StrCat(GTestSrcDir(), kDir, name);
  EXPECT_TRUE(file_system.ReadFile(path.c_str(), &text, &handler)) << path;
  return text;
}

GoogleString Sha256Hex(StringPiece data) {
  static constexpr char kHex[] = "0123456789abcdef";
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const uint8_t*>(data.data()), data.size(), digest);
  GoogleString out;
  out.reserve(size_t{2} * SHA256_DIGEST_LENGTH);
  for (const uint8_t b : digest) {
    out.push_back(kHex[b >> 4]);
    out.push_back(kHex[b & 0x0f]);
  }
  return out;
}

// The data lines (after the "#" comment block and the column header) split
// into fields; fails the test when the header is not `header`.
std::vector<std::vector<GoogleString>> DataRows(const GoogleString& text,
                                                const char* header) {
  std::vector<std::vector<GoogleString>> rows;
  EXPECT_FALSE(text.empty());
  if (text.empty()) return rows;
  EXPECT_EQ('\n', text.back());
  StringPieceVector lines;
  SplitStringPieceToVector(StringPiece(text).substr(0, text.size() - 1), "\n",
                           &lines, false);
  size_t at = 0;
  while (at < lines.size() && !lines[at].empty() && lines[at][0] == '#') ++at;
  EXPECT_LT(at, lines.size());
  if (at >= lines.size()) return rows;
  EXPECT_EQ(header, lines[at]);
  for (size_t i = at + 1; i < lines.size(); ++i) {
    StringPieceVector fields;
    SplitStringPieceToVector(lines[i], "\t", &fields, false);
    std::vector<GoogleString> row;
    for (const StringPiece& f : fields) row.push_back(f.as_string());
    rows.push_back(row);
  }
  return rows;
}

void ExpectChecksum(const char* name) {
  const GoogleString text = ReadTestFile(name);
  const GoogleString checksum = ReadTestFile(StrCat(name, ".sha256").c_str());
  ASSERT_FALSE(text.empty()) << name << " missing or empty";
  // The .sha256 file is in sha256sum format: "<hex>  <name>\n".
  EXPECT_EQ(StrCat(Sha256Hex(text), "  ", name, "\n"), checksum)
      << name << " does not match " << name << ".sha256. The corpus is "
      << "generated; regenerate it (and its .sha256 files) with "
      << "tools/url-corpus/generate.py, in this repository and in "
      << "pagespeed-optimizer.";
}

TEST(UrlCorpusTest, CorpusChecksumMatches) { ExpectChecksum(kCorpusName); }

TEST(UrlCorpusTest, GurlChecksumMatches) { ExpectChecksum(kGurlName); }

TEST(UrlCorpusTest, GurlHeaderNamesCorpus) {
  const GoogleString corpus = ReadTestFile(kCorpusName);
  const GoogleString gurl = ReadTestFile(kGurlName);
  const size_t at = gurl.find(kCorpusShaPrefix);
  ASSERT_NE(GoogleString::npos, at)
      << kGurlName << " does not name the corpus it was generated with";
  const size_t start = at + sizeof(kCorpusShaPrefix) - 1;
  const size_t end = gurl.find('\n', start);
  ASSERT_NE(GoogleString::npos, end);
  EXPECT_EQ(Sha256Hex(corpus), gurl.substr(start, end - start))
      << kCorpusName << " was regenerated without " << kGurlName
      << "; regenerate both with tools/url-corpus/generate.py.";
}

TEST(UrlCorpusTest, TableShape) {
  const std::vector<std::vector<GoogleString>> corpus =
      DataRows(ReadTestFile(kCorpusName), kCorpusHeader);
  const std::vector<std::vector<GoogleString>> gurl =
      DataRows(ReadTestFile(kGurlName), kGurlHeader);
  ASSERT_FALSE(corpus.empty());
  ASSERT_EQ(corpus.size(), gurl.size());
  std::map<GoogleString, int> per_class;
  for (size_t i = 0; i < corpus.size(); ++i) {
    const std::vector<GoogleString>& row = corpus[i];
    const std::vector<GoogleString>& ref = gurl[i];
    ASSERT_EQ(7u, row.size()) << "corpus row " << i + 1;
    ASSERT_EQ(3u, ref.size()) << "googleurl row " << i + 1;
    EXPECT_EQ(static_cast<int>(i + 1), std::atoi(row[0].c_str()));
    EXPECT_EQ(row[0], ref[0]);
    EXPECT_TRUE(row[3] == "0" || row[3] == "1") << row[0];
    EXPECT_EQ(row[3] == "1", !row[4].empty()) << row[0];
    EXPECT_TRUE(ref[1] == "0" || ref[1] == "1") << row[0];
    EXPECT_EQ(ref[1] == "1", !ref[2].empty()) << row[0];
    EXPECT_TRUE(row[5] == "-" || OneOf(kClasses, row[5]))
        << row[0] << ": unknown class " << row[5];
    EXPECT_TRUE(OneOf(kSources, row[6]))
        << row[0] << ": unknown source " << row[6];
    ++per_class[row[5]];
    for (const std::vector<GoogleString>* fields : {&row, &ref}) {
      for (const GoogleString& field : *fields) {
        for (const char c : field) {
          const auto u = static_cast<unsigned char>(c);
          ASSERT_TRUE(u >= 0x20 && u <= 0x7e)
              << row[0] << ": byte outside printable ASCII";
        }
      }
    }
  }
  for (const char* cls : kClasses) {
    EXPECT_GE(per_class[cls], 3) << "class " << cls;
  }
}

}  // namespace
}  // namespace net_instaweb

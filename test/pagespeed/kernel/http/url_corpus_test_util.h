// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Reading the shared URL corpus (testdata/url-corpus-v2.tsv) and its
// googleurl reference file (url-corpus-v2.gurl.tsv) for the tests that run
// it through GoogleUrl.  tools/url-corpus/README.md describes the format.

#ifndef TEST_PAGESPEED_KERNEL_HTTP_URL_CORPUS_TEST_UTIL_H_
#define TEST_PAGESPEED_KERNEL_HTTP_URL_CORPUS_TEST_UTIL_H_

#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace url_corpus {

// One corpus row with its googleurl answer, fields unescaped.
struct Row {
  GoogleString id;
  bool has_base = false;
  GoogleString base;
  GoogleString input;
  bool valid = false;  // ada's answer
  GoogleString href;
  GoogleString cls;  // "-" when the row is in no known difference class
  GoogleString source;
  bool gurl_valid = false;  // googleurl's answer
  GoogleString gurl_href;
};

// The file names, under testdata/.
inline constexpr char kCorpusName[] = "url-corpus-v2.tsv";
inline constexpr char kGurlName[] = "url-corpus-v2.gurl.tsv";

// The corpus file's path in the test's runfiles.
GoogleString TestDataPath(StringPiece name);

// Reads a test data file; fails the current test when it cannot.
GoogleString ReadTestData(StringPiece name);

// Lowercase hex SHA-256 of data.
GoogleString Sha256Hex(StringPiece data);

// Fails the current test unless name matches name.sha256.
void ExpectChecksum(StringPiece name);

// Inverse of the generator's escaping: \\ \t \n \r and \xHH.  Fails the
// current test on a malformed escape.
GoogleString Unescape(StringPiece field);

// The generator's escaping: \\ \t \n \r, and \xHH for every other byte
// outside printable ASCII (and, with escape_space, for a space too).
GoogleString Escape(StringPiece field, bool escape_space = false);

// Both files, joined on id.  Fails the current test when the files cannot
// be read or do not line up.
std::vector<Row> ReadCorpus();

// True when the scheme of a valid spec is http or https.
bool IsHttpScheme(StringPiece spec);

}  // namespace url_corpus
}  // namespace net_instaweb

#endif  // TEST_PAGESPEED_KERNEL_HTTP_URL_CORPUS_TEST_UTIL_H_

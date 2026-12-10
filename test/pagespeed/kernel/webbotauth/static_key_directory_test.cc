// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Hermetic unit test for StaticKeyDirectory: in-memory JWKS lookup, no network,
// no filesystem. A 43-char base64url string of 'A's decodes to 32 zero bytes,
// which is a valid OKP/Ed25519 `x` value (avoids needing an encoder here).

#include "pagespeed/kernel/webbotauth/static_key_directory.h"

#include <fstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/base64.h"
#include "pagespeed/kernel/webbotauth/jwks.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "test/pagespeed/kernel/base/gtest.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

// base64url (no pad) of 32 zero bytes: 43 'A' characters.
const char kX[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

GoogleString MakeDoc(StringPiece kid, StringPiece x) {
  return StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"",
                kid, "\",\"x\":\"", x, "\"}]}");
}

TEST(StaticKeyDirectoryTest, FindsConfiguredKid) {
  GoogleString expected;
  ASSERT_TRUE(Base64UrlDecode(kX, &expected));
  ASSERT_EQ(32u, expected.size());

  StaticKeyDirectory dir(MakeDoc("k1", kX));
  KeyLookupResult r = dir.GetKey("any.host", "k1", 0);
  EXPECT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(expected, r.raw_key_32);
}

TEST(StaticKeyDirectoryTest, UnknownKidIsNotFound) {
  StaticKeyDirectory dir(MakeDoc("k1", kX));
  KeyLookupResult r = dir.GetKey("any.host", "nope", 0);
  EXPECT_EQ(KeyLookupResult::kNotFound, r.status);
}

TEST(StaticKeyDirectoryTest, EmptyKidIsNotFound) {
  StaticKeyDirectory dir(MakeDoc("k1", kX));
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "", 0).status);
}

TEST(StaticKeyDirectoryTest, MalformedDocumentIsNotFound) {
  StaticKeyDirectory dir("this is not json");
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "k1", 0).status);
}

TEST(StaticKeyDirectoryTest, EmptyDocumentIsNotFound) {
  StaticKeyDirectory dir("");
  EXPECT_TRUE(dir.empty());
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "k1", 0).status);
}

// A JWKS *array* whose entry omits "kid".
GoogleString MakeKidlessArrayDoc(StringPiece x) {
  return StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x,
                "\"}]}");
}

// A single top-level JWK (shape 2) that omits "kid".
GoogleString MakeKidlessSingleDoc(StringPiece x) {
  return StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x, "\"}");
}

// A kid-less key inside a JWKS *array* must NOT wildcard-match an arbitrary
// requested keyid. Accepting it lets the holder of a low-trust kid-less key
// impersonate any registered (e.g. verified-bot) keyid -- a key-directory
// fail-open the lookup is supposed to prevent. (bug 274-h1)
TEST(StaticKeyDirectoryTest, KidlessKeyInArrayDoesNotMatchArbitraryKid) {
  StaticKeyDirectory dir(MakeKidlessArrayDoc(kX));
  EXPECT_EQ(KeyLookupResult::kNotFound,
            dir.GetKey("any.host", "some-unknown-kid", 0).status);
}

// A kid-less entry alongside a real keyed entry in an array must not shadow the
// keyed lookup: an unknown keyid stays kNotFound, and the keyed lookup resolves.
TEST(StaticKeyDirectoryTest, KidlessEntryDoesNotShadowKeyedLookupInArray) {
  GoogleString doc =
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX,
             "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"",
             kX, "\"}]}");
  StaticKeyDirectory dir(doc);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            dir.GetKey("any.host", "unknown", 0).status);
  EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("any.host", "k1", 0).status);
}

// The documented single-JWK convenience is preserved: a lone top-level JWK that
// omits "kid" still resolves (single key, host already allowlisted). This is a
// regression guard -- it must stay green after the array-shape fix.
TEST(StaticKeyDirectoryTest, KidlessSingleJwkStillResolves) {
  GoogleString expected;
  ASSERT_TRUE(Base64UrlDecode(kX, &expected));
  StaticKeyDirectory dir(MakeKidlessSingleDoc(kX));
  KeyLookupResult r = dir.GetKey("any.host", "whatever-kid", 0);
  EXPECT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(expected, r.raw_key_32);
}

// A \uXXXX escape in a member must be decoded like any other JSON string
// escape: silently dropping the escape would change the keyid the directory
// matches against, so "k1" written with an escaped digit must match "k1".
TEST(StaticKeyDirectoryTest, UnicodeEscapeInKidIsDecoded) {
  StaticKeyDirectory dir(MakeDoc("k\\u0031", kX));
  EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("any.host", "k1", 0).status);
}

// Non-BMP code points arrive as a UTF-16 surrogate pair; the pair must decode
// to the UTF-8 encoding of the combined code point. "a" U+1F600 "b".
TEST(StaticKeyDirectoryTest, UnicodeEscapeSurrogatePairIsDecoded) {
  StaticKeyDirectory dir(MakeDoc("a\\uD83D\\uDE00b", kX));
  EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("any.host",
                                                "a\xF0\x9F\x98\x80"
                                                "b",
                                                0)
                                         .status);
}

// A lone surrogate half has no valid decoding; the document is rejected rather
// than parsed with a silently mangled keyid.
TEST(StaticKeyDirectoryTest, LoneSurrogateEscapeIsRejected) {
  StaticKeyDirectory dir(MakeDoc("a\\uD83Db", kX));
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("any.host", "ab", 0).status);
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("any.host", "a", 0).status);
}

// Truncated or non-hex \u escapes are malformed, not skippable.
TEST(StaticKeyDirectoryTest, MalformedUnicodeEscapeIsRejected) {
  StaticKeyDirectory dir(MakeDoc("k\\u03", kX));
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("any.host", "k", 0).status);
  StaticKeyDirectory dir2(MakeDoc("k\\u00zz", kX));
  EXPECT_EQ(KeyLookupResult::kNotFound, dir2.GetKey("any.host", "k", 0).status);
}

// A key whose kid holds a control character is not loaded at all: not under
// that kid, not under the kid with the character removed, and not under its
// thumbprint. The other keys of the document still load.
TEST(StaticKeyDirectoryTest, KidWithControlCharacterIsNotLoaded) {
  const char kOther[] = "BAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
  for (const char* kid : {"bad\\u0000kid", "bad\\u000akid", "bad\\nkid",
                          "bad\\tkid", "bad\\u001fkid", "bad\\u007fkid"}) {
    GoogleString doc =
        StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"",
               kid, "\",\"x\":\"", kOther,
               "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"good\","
               "\"x\":\"",
               kX, "\"}]}");
    std::vector<DirectoryKey> keys;
    EXPECT_EQ(1u, ParseEd25519Keys(doc, &keys)) << kid;
    ASSERT_EQ(1u, keys.size()) << kid;
    EXPECT_EQ("good", keys[0].kid) << kid;

    StaticKeyDirectory dir(doc);
    EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("h", "good", 0).status);
    EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "badkid", 0).status)
        << kid;
    EXPECT_EQ(KeyLookupResult::kNotFound,
              dir.GetKey("h", Ed25519JwkThumbprint(kOther), 0).status)
        << kid;
  }
}

// Such a key is not the "single key without a kid" either: a single-JWK file
// whose kid holds a control character answers no keyid.
TEST(StaticKeyDirectoryTest, SingleJwkWithControlCharacterKidAnswersNothing) {
  StaticKeyDirectory dir(
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"so\\u0001lo\","
             "\"x\":\"",
             kX, "\"}"));
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "solo", 0).status);
  EXPECT_EQ(KeyLookupResult::kNotFound, dir.GetKey("h", "anything", 0).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            dir.GetKey("h", Ed25519JwkThumbprint(kX), 0).status);
}

// ---- Shared JSON string-escape vectors -------------------------------------
//
// testdata/jwks_vectors.json is shared, byte for byte, with the other
// implementation of this JWKS parser, so that both read a kid the same way.
// Each line is one vector: a JWKS document (base64url) and the decoded kid
// (hex; "" for a key without kid) of every key the parser must accept, in
// document order. No value in the file needs JSON unescaping.

GoogleString HexEncode(StringPiece in) {
  static const char kHex[] = "0123456789abcdef";
  GoogleString out;
  for (char c : in) {
    out.push_back(kHex[(static_cast<unsigned char>(c) >> 4) & 0x0F]);
    out.push_back(kHex[static_cast<unsigned char>(c) & 0x0F]);
  }
  return out;
}

// The value of string member `name` on `line` ("name":"value").
bool StringMember(StringPiece line, StringPiece name, GoogleString* value) {
  const GoogleString needle = StrCat("\"", name, "\":\"");
  const StringPiece::size_type at = line.find(needle);
  if (at == StringPiece::npos) return false;
  const StringPiece::size_type start = at + needle.size();
  const StringPiece::size_type end = line.find('"', start);
  if (end == StringPiece::npos) return false;
  *value = GoogleString(line.substr(start, end - start));
  return true;
}

// The values of the array-of-strings member `name` on `line`.
bool StringArrayMember(StringPiece line, StringPiece name,
                       std::vector<GoogleString>* values) {
  const GoogleString needle = StrCat("\"", name, "\":[");
  const StringPiece::size_type at = line.find(needle);
  if (at == StringPiece::npos) return false;
  StringPiece::size_type pos = at + needle.size();
  while (pos < line.size() && line[pos] != ']') {
    if (line[pos] == ',') {
      ++pos;
      continue;
    }
    if (line[pos] != '"') return false;
    const StringPiece::size_type end = line.find('"', pos + 1);
    if (end == StringPiece::npos) return false;
    values->push_back(GoogleString(line.substr(pos + 1, end - pos - 1)));
    pos = end + 1;
  }
  return pos < line.size();
}

TEST(JwksVectorsTest, SharedEscapeVectors) {
  const GoogleString path = RunfilePath(
      "test/pagespeed/kernel/webbotauth/testdata/jwks_vectors.json");
  std::ifstream in(path.c_str(), std::ios::binary);
  ASSERT_TRUE(in.good()) << path;
  int vectors = 0;
  std::string line;
  while (std::getline(in, line)) {
    GoogleString name, doc_b64;
    if (!StringMember(line, "name", &name)) continue;  // framing lines
    ASSERT_TRUE(StringMember(line, "jwks_b64url", &doc_b64)) << name;
    std::vector<GoogleString> want_kids_hex;
    ASSERT_TRUE(StringArrayMember(line, "kids_hex", &want_kids_hex)) << name;
    GoogleString doc;
    ASSERT_TRUE(Base64UrlDecode(doc_b64, &doc)) << name;

    std::vector<DirectoryKey> keys;
    ParseEd25519Keys(doc, &keys);
    std::vector<GoogleString> got_kids_hex;
    for (const DirectoryKey& key : keys) {
      got_kids_hex.push_back(HexEncode(key.kid));
    }
    EXPECT_EQ(want_kids_hex, got_kids_hex) << name;

    // Every accepted kid is also what a lookup matches on.
    StaticKeyDirectory dir(doc);
    for (const DirectoryKey& key : keys) {
      if (key.kid.empty()) continue;
      EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("h", key.kid, 0).status)
          << name;
    }
    ++vectors;
  }
  EXPECT_EQ(27, vectors);
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/jwks.h"

#include <cstdint>
#include <set>
#include <utility>
#include <vector>

#include "openssl/sha.h"
#include "pagespeed/kernel/webbotauth/base64.h"

namespace net_instaweb {
namespace webbotauth {

namespace {

// A minimal, tolerant JSON scanner sufficient for the JWK/JWKS shape. It does
// NOT validate the whole document; it extracts string members and walks object
// boundaries. It is deliberately conservative and total (never throws).
class JsonScanner {
 public:
  explicit JsonScanner(StringPiece s) : s_(s), pos_(0) {}

  bool Eof() const { return pos_ >= s_.size(); }
  char Peek() const { return Eof() ? '\0' : s_[pos_]; }

  void SkipWs() {
    while (!Eof()) {
      char c = s_[pos_];
      if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
        ++pos_;
      } else {
        break;
      }
    }
  }

  bool Consume(char c) {
    SkipWs();
    if (Peek() == c) {
      ++pos_;
      return true;
    }
    return false;
  }

  // Parse a JSON string (assumes current non-ws char is '"'). Handles the
  // common escapes plus \uXXXX (decoded to UTF-8, including surrogate pairs);
  // rejects on malformed input.
  bool ParseString(GoogleString* out) {
    SkipWs();
    if (Peek() != '"') return false;
    ++pos_;
    out->clear();
    while (!Eof()) {
      char c = s_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (Eof()) return false;
        char e = s_[pos_++];
        switch (e) {
          case '"':
            out->push_back('"');
            break;
          case '\\':
            out->push_back('\\');
            break;
          case '/':
            out->push_back('/');
            break;
          case 'n':
            out->push_back('\n');
            break;
          case 't':
            out->push_back('\t');
            break;
          case 'r':
            out->push_back('\r');
            break;
          case 'b':
            out->push_back('\b');
            break;
          case 'f':
            out->push_back('\f');
            break;
          case 'u': {
            // Decode the escape to its code point and emit it as UTF-8, so an
            // escaped member byte-compares equal to its literal form.
            uint32_t cp;
            if (!ParseHex4(&cp)) return false;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
              // High surrogate: only valid as the first half of a pair.
              uint32_t lo;
              if (pos_ + 6 > s_.size() || s_[pos_] != '\\' ||
                  s_[pos_ + 1] != 'u') {
                return false;
              }
              pos_ += 2;
              if (!ParseHex4(&lo)) return false;
              if (lo < 0xDC00 || lo > 0xDFFF) return false;
              cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
              return false;  // lone low surrogate
            }
            if (cp < 0x80) {
              out->push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
              out->push_back(static_cast<char>(0xC0 | (cp >> 6)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
              out->push_back(static_cast<char>(0xE0 | (cp >> 12)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
              out->push_back(static_cast<char>(0xF0 | (cp >> 18)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
              out->push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
          }
          default:
            return false;
        }
      } else if (static_cast<unsigned char>(c) < 0x20) {
        return false;  // unescaped control char
      } else {
        out->push_back(c);
      }
    }
    return false;  // unterminated
  }

 private:
  // Consume exactly 4 hex digits as a code point value.
  bool ParseHex4(uint32_t* out) {
    if (pos_ + 4 > s_.size()) return false;
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) {
      char h = s_[pos_++];
      v <<= 4;
      if (h >= '0' && h <= '9') {
        v |= static_cast<uint32_t>(h - '0');
      } else if (h >= 'a' && h <= 'f') {
        v |= static_cast<uint32_t>(h - 'a' + 10);
      } else if (h >= 'A' && h <= 'F') {
        v |= static_cast<uint32_t>(h - 'A' + 10);
      } else {
        return false;
      }
    }
    *out = v;
    return true;
  }

 public:
  // Skip a JSON value (string, number, object, array, literal). Returns false
  // on malformed nesting.
  bool SkipValue() {
    SkipWs();
    char c = Peek();
    if (c == '"') {
      GoogleString ignore;
      return ParseString(&ignore);
    }
    if (c == '{') return SkipBalanced('{', '}');
    if (c == '[') return SkipBalanced('[', ']');
    // number / true / false / null
    while (!Eof()) {
      char d = s_[pos_];
      if (d == ',' || d == '}' || d == ']' || d == ' ' || d == '\t' ||
          d == '\n' || d == '\r') {
        break;
      }
      ++pos_;
    }
    return true;
  }

  bool SkipBalanced(char open, char close) {
    SkipWs();
    if (Peek() != open) return false;
    int depth = 0;
    bool in_string = false;
    while (!Eof()) {
      char c = s_[pos_++];
      if (in_string) {
        if (c == '\\') {
          if (Eof()) return false;
          ++pos_;  // skip escaped char
        } else if (c == '"') {
          in_string = false;
        }
        continue;
      }
      if (c == '"') {
        in_string = true;
      } else if (c == open) {
        ++depth;
      } else if (c == close) {
        --depth;
        if (depth == 0) return true;
      }
    }
    return false;
  }

  size_t pos() const { return pos_; }
  void set_pos(size_t p) { pos_ = p; }
  StringPiece s() const { return s_; }

 private:
  StringPiece s_;
  size_t pos_;
};

// Parse a single JWK object (cursor positioned at the opening '{'). On success
// fills kty/crv/kid/x members it recognises and advances past the object.
struct Jwk {
  GoogleString kty, crv, kid, x;
};

bool ParseJwkObject(JsonScanner* sc, Jwk* jwk) {
  if (!sc->Consume('{')) return false;
  sc->SkipWs();
  if (sc->Consume('}')) return true;  // empty object
  while (true) {
    GoogleString key;
    if (!sc->ParseString(&key)) return false;
    if (!sc->Consume(':')) return false;
    sc->SkipWs();
    if (sc->Peek() == '"') {
      GoogleString val;
      if (!sc->ParseString(&val)) return false;
      if (key == "kty")
        jwk->kty = val;
      else if (key == "crv")
        jwk->crv = val;
      else if (key == "kid")
        jwk->kid = val;
      else if (key == "x")
        jwk->x = val;
    } else {
      if (!sc->SkipValue()) return false;
    }
    if (sc->Consume(',')) continue;
    if (sc->Consume('}')) return true;
    return false;
  }
}

// Validate a parsed JWK as an OKP/Ed25519 key and, if valid, fill *key with
// its kid (possibly empty; see IsJwkThumbprintShaped), RFC 7638 thumbprint and
// raw 32-byte key.
bool JwkToDirectoryKey(const Jwk& jwk, DirectoryKey* key) {
  if (jwk.kty != "OKP") return false;
  if (jwk.crv != "Ed25519") return false;
  if (jwk.x.empty()) return false;
  GoogleString raw;
  if (!Base64UrlDecode(jwk.x, &raw)) return false;
  if (raw.size() != 32) return false;
  // A kid is compared with the keyid of a signature and shown in operator
  // configuration and logs. A control character can be in neither, so a key
  // that carries one (written as an escape in the document) is not loaded at
  // all, rather than loaded under a different name or as a key without kid.
  for (char c : jwk.kid) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F) return false;
  }
  // The thumbprint is computed over the canonical encoding of the decoded
  // key, so a padded `x` or one with non-zero trailing bits names the same key
  // by the same thumbprint.
  key->thumbprint = Ed25519JwkThumbprint(Base64UrlEncodeUnpadded(raw));
  // A `kid` in thumbprint form must be this key's own thumbprint; any other
  // such `kid` is ignored, so a thumbprint only ever names the key it is the
  // thumbprint of.
  if (IsJwkThumbprintShaped(jwk.kid) && jwk.kid != key->thumbprint) {
    key->kid.clear();
  } else {
    key->kid = jwk.kid;
  }
  key->raw_key_32 = std::move(raw);
  return true;
}

}  // namespace

GoogleString Ed25519JwkThumbprint(StringPiece x_member) {
  // RFC 7638 section 3: the required members of an OKP key (RFC 8037 section
  // 2) in lexicographic order, no whitespace. `x` is base64url, so it never
  // needs JSON escaping.
  const GoogleString canonical =
      StrCat("{\"crv\":\"Ed25519\",\"kty\":\"OKP\",\"x\":\"", x_member, "\"}");
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(reinterpret_cast<const uint8_t*>(canonical.data()), canonical.size(),
         digest);
  return Base64UrlEncodeUnpadded(
      StringPiece(reinterpret_cast<const char*>(digest), sizeof(digest)));
}

GoogleString Ed25519KeyThumbprint(StringPiece raw_key_32) {
  if (raw_key_32.size() != 32) return GoogleString();
  return Ed25519JwkThumbprint(Base64UrlEncodeUnpadded(raw_key_32));
}

size_t ParseEd25519Keys(StringPiece jwks_document,
                        std::vector<DirectoryKey>* out, bool* single_jwk) {
  if (single_jwk != nullptr) *single_jwk = false;
  const size_t before = out->size();
  JsonScanner sc(jwks_document);
  sc.SkipWs();
  if (sc.Peek() != '{') return 0;

  // Two accepted shapes:
  //   (1) JWKS: { "keys": [ {jwk}, ... ] }
  //   (2) single JWK: { "kty":"OKP", ... }
  // Try to find a top-level "keys" array; if present, iterate it. Otherwise,
  // treat the top-level object as a single JWK.
  size_t start = sc.pos();

  if (!sc.Consume('{')) return 0;
  sc.SkipWs();
  bool found_keys = false;
  if (!sc.Consume('}')) {
    while (true) {
      GoogleString key;
      if (!sc.ParseString(&key)) break;
      if (!sc.Consume(':')) break;
      if (key == "keys") {
        found_keys = true;
        if (!sc.Consume('[')) return out->size() - before;
        sc.SkipWs();
        if (sc.Consume(']')) return out->size() - before;  // empty keys
        while (true) {
          Jwk jwk;
          if (!ParseJwkObject(&sc, &jwk)) return out->size() - before;
          DirectoryKey dk;
          if (JwkToDirectoryKey(jwk, &dk)) out->push_back(std::move(dk));
          if (sc.Consume(',')) continue;
          if (sc.Consume(']')) break;
          return out->size() - before;
        }
        return out->size() - before;
      } else {
        if (!sc.SkipValue()) break;
      }
      if (sc.Consume(',')) continue;
      break;
    }
  }

  if (found_keys) return out->size() - before;

  // Shape (2): single JWK object.
  JsonScanner sc2(jwks_document);
  sc2.set_pos(start);
  Jwk jwk;
  if (!ParseJwkObject(&sc2, &jwk)) return 0;
  DirectoryKey dk;
  if (JwkToDirectoryKey(jwk, &dk)) {
    out->push_back(std::move(dk));
    if (single_jwk != nullptr) *single_jwk = true;
  }
  return out->size() - before;
}

bool IsJwkThumbprintShaped(StringPiece s) {
  if (s.size() != 43) return false;
  for (char c : s) {
    const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

const DirectoryKey* FindDirectoryKey(const std::vector<DirectoryKey>& keys,
                                     StringPiece keyid) {
  if (keyid.empty()) return nullptr;
  for (const DirectoryKey& key : keys) {
    if (StringPiece(key.thumbprint) == keyid) return &key;
  }
  for (const DirectoryKey& key : keys) {
    if (!key.kid.empty() && StringPiece(key.kid) == keyid) return &key;
  }
  return nullptr;
}

bool SingleKidlessKeyMatches(const std::vector<DirectoryKey>& keys,
                             StringPiece keyid) {
  if (keys.size() != 1 || !keys[0].kid.empty()) return false;
  // A keyid in thumbprint form names one key only: the wildcard never
  // stands in for another key's thumbprint.
  return !IsJwkThumbprintShaped(keyid) ||
         StringPiece(keys[0].thumbprint) == keyid;
}

bool ExtractEd25519Key(StringPiece jwks_document, StringPiece kid,
                       GoogleString* raw_key_32) {
  std::vector<DirectoryKey> keys;
  bool single_jwk = false;
  ParseEd25519Keys(jwks_document, &keys, &single_jwk);
  const DirectoryKey* match = FindDirectoryKey(keys, kid);
  // Single-JWK shape: a missing kid is the documented operator convenience.
  // In a JWKS *array* a kid-less entry must NOT match an arbitrary requested
  // keyid: that would let the holder of a low-trust kid-less key impersonate
  // any registered (e.g. verified-bot) keyid. It matches by thumbprint only.
  if (match == nullptr && single_jwk && SingleKidlessKeyMatches(keys, kid)) {
    match = &keys[0];
  }
  if (match == nullptr) return false;
  *raw_key_32 = match->raw_key_32;
  return true;
}

size_t AppendKeyIdPairs(
    const std::vector<DirectoryKey>& keys,
    std::vector<std::pair<GoogleString, GoogleString> >* out) {
  const size_t before = out->size();
  // Every thumbprint first, so a thumbprint wins over an equal kid of
  // another key, the same precedence FindDirectoryKey applies.
  std::set<GoogleString> emitted;
  for (const DirectoryKey& key : keys) {
    if (!emitted.insert(key.thumbprint).second) continue;
    out->push_back(std::make_pair(key.thumbprint, key.raw_key_32));
  }
  for (const DirectoryKey& key : keys) {
    if (key.kid.empty() || !emitted.insert(key.kid).second) continue;
    out->push_back(std::make_pair(key.kid, key.raw_key_32));
  }
  return out->size() - before;
}

size_t ExtractAllEd25519Keys(
    StringPiece jwks_document,
    std::vector<std::pair<GoogleString, GoogleString> >* out) {
  std::vector<DirectoryKey> keys;
  ParseEd25519Keys(jwks_document, &keys);
  return AppendKeyIdPairs(keys, out);
}

}  // namespace webbotauth
}  // namespace net_instaweb

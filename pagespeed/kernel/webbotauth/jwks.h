// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Parse a JWKS document (`{"keys":[ ... ]}`) or a single JWK and extract the
// raw 32-byte Ed25519 public key for a given keyid (a `kid` or an RFC 7638
// JWK thumbprint). Only OKP/Ed25519 keys are accepted; the `x` member is
// base64url-decoded to exactly 32 bytes.
//
// A small, tolerant JSON scanner restricted to the JWK shape is used (objects,
// string members, arrays of objects). It never throws and never reads out of
// bounds; anything it cannot parse yields a not-found result.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_JWKS_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_JWKS_H_

#include <utility>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace webbotauth {

// One OKP/Ed25519 public key read from a key directory.
struct DirectoryKey {
  GoogleString kid;         // the JWK "kid" member; empty when absent
  GoogleString thumbprint;  // RFC 7638 JWK SHA-256 thumbprint, base64url
  GoogleString raw_key_32;  // the 32-byte Ed25519 public key
};

// The RFC 7638 JWK SHA-256 thumbprint of an OKP/Ed25519 key whose `x` member
// is `x_member` (RFC 8037 Appendix A.3): base64url, unpadded, of the SHA-256
// of {"crv":"Ed25519","kty":"OKP","x":"<x_member>"}. The Web Bot Auth
// architecture draft makes this the signature's `keyid`, and key directories
// are not required to carry a `kid`.
GoogleString Ed25519JwkThumbprint(StringPiece x_member);

// The same thumbprint computed from the raw 32-byte public key, i.e. from the
// canonical (unpadded base64url) form of `x`. This is the thumbprint of the
// key itself, independent of how a directory happened to write the member.
// Empty when `raw_key_32` is not 32 bytes.
GoogleString Ed25519KeyThumbprint(StringPiece raw_key_32);

// Read every valid OKP/Ed25519 key in `jwks_document` (a `{"keys":[...]}` JWKS
// or a single JWK), appending each to *out with its thumbprint computed. Keys
// are kept with or without a `kid`. Malformed entries, other key types, `x`
// values that do not decode to 32 bytes, and keys whose decoded `kid` holds a
// control character (a byte below 0x20, or 0x7F) are skipped; parsing stops at the
// first structurally malformed array entry, keeping what came before it. If
// `single_jwk` is non-null it is set to true when the document is a single
// JWK rather than a JWKS. Never throws. Returns the number of keys appended.
size_t ParseEd25519Keys(StringPiece jwks_document,
                        std::vector<DirectoryKey>* out,
                        bool* single_jwk = nullptr);

// True when `s` has the form of an RFC 7638 SHA-256 thumbprint: exactly 43
// base64url characters. A `kid` of this form that is not the key's own
// thumbprint is ignored when a directory is read.
bool IsJwkThumbprintShaped(StringPiece s);

// The key in `keys` that `keyid` names, or nullptr. A key whose thumbprint
// equals `keyid` wins; otherwise a key whose `kid` equals `keyid`. A key is
// never chosen because it lacks a `kid`, and a keyid in thumbprint form only
// ever matches the key it is the thumbprint of.
const DirectoryKey* FindDirectoryKey(const std::vector<DirectoryKey>& keys,
                                     StringPiece keyid);

// True when `keys` is exactly one key without a `kid` and the single-JWK
// convenience may resolve `keyid` to it: any keyid, except one in thumbprint
// form that is not that key's thumbprint.
bool SingleKidlessKeyMatches(const std::vector<DirectoryKey>& keys,
                             StringPiece keyid);

// On success, *raw_key_32 receives the 32-byte Ed25519 public key and returns
// true. `kid` is the signature's keyid: it matches a key's RFC 7638 thumbprint or
// its `kid` member (see FindDirectoryKey). A single JWK without a `kid`
// matches as SingleKidlessKeyMatches allows (the operator-local single-key
// convenience). Returns false if no key matches, or the document is
// malformed, or `x` does not decode to 32 bytes.
bool ExtractEd25519Key(StringPiece jwks_document, StringPiece kid,
                       GoogleString* raw_key_32);

// Append (keyid, raw_key_32) pairs for every keyid that names one of `keys`:
// each key's RFC 7638 thumbprint, then each key's `kid` when present unless
// that string was already emitted (a thumbprint takes precedence, and the
// first key wins among duplicates, as in FindDirectoryKey). Returns the
// number of pairs appended.
size_t AppendKeyIdPairs(
    const std::vector<DirectoryKey>& keys,
    std::vector<std::pair<GoogleString, GoogleString> >* out);

// Enumerate every OKP/Ed25519 key in `jwks_document` under every keyid that
// names it (ParseEd25519Keys followed by AppendKeyIdPairs). This is the
// whole-directory-per-host read the background warmer uses to populate the
// cache from one fetch: the request path then resolves each keyid cache-only,
// never fetching. A key without a `kid` is cached under its thumbprint only.
// Malformed entries, non-OKP/Ed25519 keys, and `x` values that do not decode
// to 32 bytes are skipped. Never throws. Returns the number of pairs appended.
size_t ExtractAllEd25519Keys(
    StringPiece jwks_document,
    std::vector<std::pair<GoogleString, GoogleString> >* out);

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_JWKS_H_

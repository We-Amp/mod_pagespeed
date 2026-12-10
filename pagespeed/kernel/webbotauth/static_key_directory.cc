// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/static_key_directory.h"

#include "pagespeed/kernel/webbotauth/jwks.h"

namespace net_instaweb {
namespace webbotauth {

StaticKeyDirectory::StaticKeyDirectory(StringPiece jwks_document)
    : empty_(jwks_document.empty()) {
  bool single_jwk = false;
  ParseEd25519Keys(jwks_document, &keys_, &single_jwk);
  single_jwk_ = single_jwk;
}

KeyLookupResult StaticKeyDirectory::GetKey(StringPiece /*host*/,
                                           StringPiece keyid,
                                           int64_t /*now_unix_sec*/) {
  if (empty_ || keyid.empty()) {
    return KeyLookupResult::NotFound();
  }
  const DirectoryKey* match = FindDirectoryKey(keys_, keyid);
  bool wildcard = false;
  // Single-JWK shape: a missing kid is the documented operator convenience.
  if (match == nullptr && single_jwk_ &&
      SingleKidlessKeyMatches(keys_, keyid)) {
    match = &keys_[0];
    wildcard = true;
  }
  if (match == nullptr) return KeyLookupResult::NotFound();
  KeyLookupResult result =
      KeyLookupResult::Found(match->raw_key_32, kKeySourceFile);
  result.wildcard = wildcard;
  return result;
}

}  // namespace webbotauth
}  // namespace net_instaweb

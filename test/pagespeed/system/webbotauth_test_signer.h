// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// A test signer for Web Bot Auth: a fixed Ed25519 keypair from a seed, its
// JWK, its RFC 7638 thumbprint, and Signature-Input / Signature headers
// over ("@authority") tagged web-bot-auth, for tests that classify signed
// requests against keys they place in a key directory themselves.

#ifndef TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_TEST_SIGNER_H_
#define TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_TEST_SIGNER_H_

#include <cstdint>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class WbaTestSigner {
 public:
  // The keypair derives from a 32-byte seed filled with `seed_byte`.
  explicit WbaTestSigner(unsigned char seed_byte);

  // The public key as a JWK; without a "kid" member when `kid` is empty.
  GoogleString Jwk(StringPiece kid) const;
  // A JWKS document holding Jwk(kid).
  GoogleString Jwks(StringPiece kid) const;
  // The key's RFC 7638 thumbprint, a keyid that names it in any directory.
  GoogleString Thumbprint() const;
  const GoogleString& raw_public_key() const { return public_key_; }

  // Signs ("@authority") for `authority` with `keyid`, created at
  // `created_unix_sec` and expiring five minutes later.
  void Sign(StringPiece authority, StringPiece keyid, int64_t created_unix_sec,
            GoogleString* signature_input, GoogleString* signature) const;

  // As above, over ("@authority" "signature-agent"), for a request that
  // sends `signature_agent` as its Signature-Agent field value.
  void SignWithAgent(StringPiece authority, StringPiece signature_agent,
                     StringPiece keyid, int64_t created_unix_sec,
                     GoogleString* signature_input,
                     GoogleString* signature) const;

 private:
  void SignBase(StringPiece base, StringPiece params,
                GoogleString* signature_input, GoogleString* signature) const;

  GoogleString public_key_;   // 32 bytes
  GoogleString private_key_;  // 64 bytes, the library's expanded form
};

}  // namespace net_instaweb

#endif  // TEST_PAGESPEED_SYSTEM_WEBBOTAUTH_TEST_SIGNER_H_

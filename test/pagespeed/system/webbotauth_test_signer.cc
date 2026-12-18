// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "test/pagespeed/system/webbotauth_test_signer.h"

#include "ed25519.h"
#include "pagespeed/kernel/webbotauth/base64.h"
#include "pagespeed/kernel/webbotauth/jwks.h"

namespace net_instaweb {

namespace {

// Standard base64 with padding, from the URL-safe form.
GoogleString Base64Standard(StringPiece raw) {
  GoogleString out = webbotauth::Base64UrlEncodeUnpadded(raw);
  for (char& c : out) {
    if (c == '-') c = '+';
    if (c == '_') c = '/';
  }
  while (out.size() % 4 != 0) out += '=';
  return out;
}

}  // namespace

WbaTestSigner::WbaTestSigner(unsigned char seed_byte) {
  unsigned char seed[32];
  for (unsigned char& b : seed) b = seed_byte;
  unsigned char pub[32];
  unsigned char priv[64];
  ed25519_create_keypair(pub, priv, seed);
  public_key_.assign(reinterpret_cast<const char*>(pub), sizeof(pub));
  private_key_.assign(reinterpret_cast<const char*>(priv), sizeof(priv));
}

GoogleString WbaTestSigner::Jwk(StringPiece kid) const {
  GoogleString jwk = "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",";
  if (!kid.empty()) StrAppend(&jwk, "\"kid\":\"", kid, "\",");
  StrAppend(&jwk, "\"x\":\"", webbotauth::Base64UrlEncodeUnpadded(public_key_),
            "\"}");
  return jwk;
}

GoogleString WbaTestSigner::Jwks(StringPiece kid) const {
  return StrCat("{\"keys\":[", Jwk(kid), "]}");
}

GoogleString WbaTestSigner::Thumbprint() const {
  return webbotauth::Ed25519KeyThumbprint(public_key_);
}

void WbaTestSigner::Sign(StringPiece authority, StringPiece keyid,
                         int64_t created_unix_sec,
                         GoogleString* signature_input,
                         GoogleString* signature) const {
  const GoogleString params =
      StrCat("(\"@authority\");created=", Integer64ToString(created_unix_sec),
             ";expires=", Integer64ToString(created_unix_sec + 300),
             ";keyid=\"", keyid, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  const GoogleString base = StrCat("\"@authority\": ", authority,
                                   "\n\"@signature-params\": ", params);
  SignBase(base, params, signature_input, signature);
}

void WbaTestSigner::SignWithAgent(StringPiece authority,
                                  StringPiece signature_agent,
                                  StringPiece keyid, int64_t created_unix_sec,
                                  GoogleString* signature_input,
                                  GoogleString* signature) const {
  const GoogleString params =
      StrCat("(\"@authority\" \"signature-agent\");created=",
             Integer64ToString(created_unix_sec),
             ";expires=", Integer64ToString(created_unix_sec + 300),
             ";keyid=\"", keyid, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  const GoogleString base = StrCat("\"@authority\": ", authority,
                                   "\n\"signature-agent\": ", signature_agent,
                                   "\n\"@signature-params\": ", params);
  SignBase(base, params, signature_input, signature);
}

void WbaTestSigner::SignBase(StringPiece base, StringPiece params,
                             GoogleString* signature_input,
                             GoogleString* signature) const {
  unsigned char sig[64];
  ed25519_sign(sig, reinterpret_cast<const unsigned char*>(base.data()),
               base.size(),
               reinterpret_cast<const unsigned char*>(public_key_.data()),
               reinterpret_cast<const unsigned char*>(private_key_.data()));
  *signature_input = StrCat("sig1=", params);
  *signature = StrCat(
      "sig1=:",
      Base64Standard(StringPiece(reinterpret_cast<const char*>(sig), 64)), ":");
}

}  // namespace net_instaweb

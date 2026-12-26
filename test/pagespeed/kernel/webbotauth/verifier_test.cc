// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Hermetic, offline unit test for the Web-Bot-Auth (RFC 9421) verifier core.
// Mints its own Ed25519 keypair with @ed25519 (ed25519_create_keypair /
// ed25519_sign), builds a canonical signature base with the SAME serializer the
// library uses, and injects a FAKE key-directory provider -- so it touches NO
// network, NO nginx, NO serf fetcher, and NO Cyclone. Mirrors the style of
// license_verifier_test.cc.

#include "pagespeed/kernel/webbotauth/verifier.h"

#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "ed25519.h"
#include "gtest/gtest.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/webbotauth/base64.h"
#include "pagespeed/kernel/webbotauth/classifier.h"
#include "pagespeed/kernel/webbotauth/header_parser.h"
#include "pagespeed/kernel/webbotauth/jwks.h"
#include "pagespeed/kernel/webbotauth/key_directory.h"
#include "pagespeed/kernel/webbotauth/signature_base.h"
#include "pagespeed/kernel/webbotauth/static_key_directory.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

const char kTestKeyId[] = "test-key-1";
const char kTestHost[] = "directory.example";  // operator-mapped dir host
const char kAuthority[] = "example.com";

// The Signature-Agent field value as sent on the wire: an sf-string, i.e.
// INCLUDING the quotes (the signature base covers the raw serialization).
const char kSignatureAgentValue[] =
    "\"https://directory.example/.well-known/"
    "http-message-signatures-directory\"";

// Encode raw bytes as standard base64 (with padding), for building a Signature
// header value. Implemented locally so the test does not depend on the library
// encoder (the library only provides a decoder).
GoogleString Base64Encode(StringPiece in) {
  static const char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  GoogleString out;
  size_t i = 0;
  while (i + 3 <= in.size()) {
    unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                 (static_cast<unsigned char>(in[i + 1]) << 8) |
                 static_cast<unsigned char>(in[i + 2]);
    out.push_back(kAlphabet[(v >> 18) & 0x3F]);
    out.push_back(kAlphabet[(v >> 12) & 0x3F]);
    out.push_back(kAlphabet[(v >> 6) & 0x3F]);
    out.push_back(kAlphabet[v & 0x3F]);
    i += 3;
  }
  size_t rem = in.size() - i;
  if (rem == 1) {
    unsigned v = static_cast<unsigned char>(in[i]) << 16;
    out.push_back(kAlphabet[(v >> 18) & 0x3F]);
    out.push_back(kAlphabet[(v >> 12) & 0x3F]);
    out.push_back('=');
    out.push_back('=');
  } else if (rem == 2) {
    unsigned v = (static_cast<unsigned char>(in[i]) << 16) |
                 (static_cast<unsigned char>(in[i + 1]) << 8);
    out.push_back(kAlphabet[(v >> 18) & 0x3F]);
    out.push_back(kAlphabet[(v >> 12) & 0x3F]);
    out.push_back(kAlphabet[(v >> 6) & 0x3F]);
    out.push_back('=');
  }
  return out;
}

GoogleString Base64UrlEncodeNoPad(StringPiece in) {
  GoogleString std = Base64Encode(in);
  GoogleString out;
  for (char c : std) {
    if (c == '+')
      out.push_back('-');
    else if (c == '/')
      out.push_back('_');
    else if (c == '=')
      continue;  // strip padding
    else
      out.push_back(c);
  }
  return out;
}

// A fake key-directory provider that records the (host, keyid) it was asked for
// and returns the test key only for the matching host. Any other host yields
// kError, modeling an off-allowlist / SSRF-refused lookup WITHOUT a network.
class FakeKeyDirectoryProvider : public KeyDirectoryProvider {
 public:
  FakeKeyDirectoryProvider(StringPiece host, StringPiece keyid,
                           StringPiece raw_key_32)
      : host_(host.data(), host.size()),
        keyid_(keyid.data(), keyid.size()),
        raw_key_(raw_key_32.data(), raw_key_32.size()) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t /*now*/) override {
    ++call_count_;
    last_host_.assign(host.data(), host.size());
    last_keyid_.assign(keyid.data(), keyid.size());
    if (StringPiece(host_) != host) {
      // Off-allowlist host: refuse, return no key material.
      return KeyLookupResult::Error();
    }
    if (StringPiece(keyid_) != keyid) {
      return KeyLookupResult::NotFound();
    }
    return KeyLookupResult::Found(raw_key_);
  }

  int call_count() const { return call_count_; }
  const GoogleString& last_host() const { return last_host_; }

 private:
  GoogleString host_;
  GoogleString keyid_;
  GoogleString raw_key_;
  int call_count_ = 0;
  GoogleString last_host_;
  GoogleString last_keyid_;
};

// Test fixture: mints a keypair once.
class VerifierTest : public ::testing::Test {
 protected:
  void SetUp() override {
    unsigned char seed[32] = {0};
    // A non-zero, deterministic seed.
    for (int i = 0; i < 32; ++i) seed[i] = static_cast<unsigned char>(i + 1);
    ed25519_create_keypair(public_key_, private_key_, seed);
    pub_.assign(reinterpret_cast<const char*>(public_key_), 32);
    now_ = 1700000000;  // fixed wall clock for the test
  }

  // Common signature params: created (optional), keyid, alg, tag (optional).
  static void AppendParams(SfvInnerList* list, int64_t created,
                           bool with_created, StringPiece tag) {
    if (with_created) {
      SfvParam created_p;
      created_p.name = "created";
      created_p.type = SfvParam::kInteger;
      created_p.int_value = created;
      list->params.push_back(created_p);
    }
    SfvParam keyid_p;
    keyid_p.name = "keyid";
    keyid_p.type = SfvParam::kString;
    keyid_p.str_value = kTestKeyId;
    list->params.push_back(keyid_p);
    SfvParam alg_p;
    alg_p.name = "alg";
    alg_p.type = SfvParam::kString;
    alg_p.str_value = "ed25519";
    list->params.push_back(alg_p);
    if (!tag.empty()) {
      SfvParam tag_p;
      tag_p.name = "tag";
      tag_p.type = SfvParam::kString;
      tag_p.str_value = GoogleString(tag.data(), tag.size());
      list->params.push_back(tag_p);
    }
  }

  // Sign `base` and fill the request's signature headers under `label`.
  void SignInto(StringPiece base, StringPiece label, StringPiece params,
                RequestView* req, GoogleString* sig_input_storage,
                GoogleString* sig_storage) {
    unsigned char sig[64];
    ed25519_sign(sig, reinterpret_cast<const unsigned char*>(base.data()),
                 base.size(), public_key_, private_key_);
    GoogleString sig_bytes(reinterpret_cast<const char*>(sig), 64);
    *sig_input_storage = StrCat(label, "=", params);
    *sig_storage = StrCat(label, "=:", Base64Encode(sig_bytes), ":");
    req->signature_input = *sig_input_storage;
    req->signature = *sig_storage;
  }

  // Build a well-formed web-bot-auth-tagged signed request over
  // (@method @authority @path). `created` is the signature timestamp; pass
  // now_ for fresh. `tag` defaults to the required web-bot-auth tag; pass ""
  // to omit it or another value for non-web-bot-auth material.
  void BuildSignedRequest(int64_t created, RequestView* req,
                          GoogleString* sig_input_storage,
                          GoogleString* sig_storage,
                          StringPiece tag = kWebBotAuthTag) {
    // Build the @signature-params serialization that BOTH the header and the
    // signature base must agree on, using the library serializer.
    SfvInnerList list;
    list.components = {"@method", "@authority", "@path"};
    AppendParams(&list, created, /*with_created=*/true, tag);

    GoogleString params = SerializeSignatureParams(list);

    // Signature base.
    BaseRequestView brv;
    brv.method = "GET";
    brv.authority = kAuthority;
    brv.path = "/";
    GoogleString base;
    ASSERT_TRUE(BuildSignatureBase(brv, list.components, params, &base));

    req->method = "GET";
    req->authority = kAuthority;
    req->path = "/";
    req->user_agent = "Mozilla/5.0";
    req->directory_host = kTestHost;
    SignInto(base, "sig1", params, req, sig_input_storage, sig_storage);
  }

  // Build a signed request whose @signature-params carries NEITHER created NOR
  // expires (only keyid + alg + tag). Such a signature has no bounded
  // lifetime. The crypto is genuinely valid over the no-timestamp params, so
  // only the freshness gate can keep it from being trusted.
  void BuildSignedRequestNoTimestamps(RequestView* req,
                                      GoogleString* sig_input_storage,
                                      GoogleString* sig_storage) {
    SfvInnerList list;
    list.components = {"@method", "@authority", "@path"};
    AppendParams(&list, 0, /*with_created=*/false, kWebBotAuthTag);

    GoogleString params = SerializeSignatureParams(list);
    BaseRequestView brv;
    brv.method = "GET";
    brv.authority = kAuthority;
    brv.path = "/";
    GoogleString base;
    ASSERT_TRUE(BuildSignatureBase(brv, list.components, params, &base));
    req->method = "GET";
    req->authority = kAuthority;
    req->path = "/";
    req->user_agent = "Mozilla/5.0";
    req->directory_host = kTestHost;
    SignInto(base, "sig1", params, req, sig_input_storage, sig_storage);
  }

  // Build a scanner-probe-shaped signed request: covered components
  // ("@authority" "signature-agent"), params created/expires/keyid/alg/
  // nonce/tag="web-bot-auth", plus the Signature-Agent request field carrying
  // an sf-string key-directory URL -- the exact shape
  // agent-readability-scanner's signedAgentVerification probe sends.
  void BuildScannerShapedRequest(int64_t now, RequestView* req,
                                 GoogleString* sig_input_storage,
                                 GoogleString* sig_storage) {
    SfvInnerList list;
    list.components = {"@authority", "signature-agent"};
    SfvParam created_p;
    created_p.name = "created";
    created_p.type = SfvParam::kInteger;
    created_p.int_value = now;
    list.params.push_back(created_p);
    SfvParam expires_p;
    expires_p.name = "expires";
    expires_p.type = SfvParam::kInteger;
    expires_p.int_value = now + 300;
    list.params.push_back(expires_p);
    SfvParam keyid_p;
    keyid_p.name = "keyid";
    keyid_p.type = SfvParam::kString;
    keyid_p.str_value = kTestKeyId;
    list.params.push_back(keyid_p);
    SfvParam alg_p;
    alg_p.name = "alg";
    alg_p.type = SfvParam::kString;
    alg_p.str_value = "ed25519";
    list.params.push_back(alg_p);
    SfvParam nonce_p;
    nonce_p.name = "nonce";
    nonce_p.type = SfvParam::kString;
    nonce_p.str_value = "abc123nonce";
    list.params.push_back(nonce_p);
    SfvParam tag_p;
    tag_p.name = "tag";
    tag_p.type = SfvParam::kString;
    tag_p.str_value = kWebBotAuthTag;
    list.params.push_back(tag_p);

    GoogleString params = SerializeSignatureParams(list);

    BaseRequestView brv;
    brv.authority = kAuthority;
    brv.fields.push_back({"signature-agent", kSignatureAgentValue});
    GoogleString base;
    ASSERT_TRUE(BuildSignatureBase(brv, list.components, params, &base));

    req->method = "GET";
    req->authority = kAuthority;
    req->path = "/";
    req->user_agent = "RenderPeek-SignedAgentProbe/1.0";
    req->directory_host = kTestHost;
    req->fields.push_back({"Signature-Agent", kSignatureAgentValue});
    SignInto(base, "sig1", params, req, sig_input_storage, sig_storage);
  }

  // Typed-param factories for ad-hoc signature profiles.
  static SfvParam IntParam(StringPiece name, int64_t v) {
    SfvParam p;
    p.name = GoogleString(name.data(), name.size());
    p.type = SfvParam::kInteger;
    p.int_value = v;
    return p;
  }
  static SfvParam StrParam(StringPiece name, StringPiece v) {
    SfvParam p;
    p.name = GoogleString(name.data(), name.size());
    p.type = SfvParam::kString;
    p.str_value = GoogleString(v.data(), v.size());
    return p;
  }

  // Sign an arbitrary components+params profile over the fixture request
  // (GET example.com /). Uses any fields already present on *req for base
  // construction, so callers can cover field components.
  void BuildCustomSignedRequest(const std::vector<GoogleString>& components,
                                const std::vector<SfvParam>& params,
                                RequestView* req,
                                GoogleString* sig_input_storage,
                                GoogleString* sig_storage) {
    SfvInnerList list;
    list.components = components;
    list.params = params;
    GoogleString p = SerializeSignatureParams(list);
    BaseRequestView brv;
    brv.method = "GET";
    brv.authority = kAuthority;
    brv.path = "/";
    brv.fields = req->fields;
    GoogleString base;
    ASSERT_TRUE(BuildSignatureBase(brv, components, p, &base));
    req->method = "GET";
    req->authority = kAuthority;
    req->path = "/";
    req->directory_host = kTestHost;
    SignInto(base, "sig1", p, req, sig_input_storage, sig_storage);
  }

  unsigned char public_key_[32];
  unsigned char private_key_[64];
  GoogleString pub_;
  int64_t now_;
};

// (a) Valid signed request, key from fake dir -> signed-agent.
TEST_F(VerifierTest, ValidSignedRequestIsSignedAgent) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;  // empty: not a verified bot

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(kTestKeyId, r.keyid);
}

// (a') Same request but keyid registered in the operator map -> verified-bot.
TEST_F(VerifierTest, RegisteredKeyIdIsVerifiedBot) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
}

// (b) Spoofed UA, NO signature headers -> NOT a trusted tier (human here).
TEST_F(VerifierTest, SpoofedUaNoSignatureEarnsNoTrust) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.user_agent = "GPTBot/1.0";  // spoofed bot UA
  req.signature_input = "";
  req.signature = "";
  req.directory_host = kTestHost;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");  // even if registered...

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  // A spoofed UA with no signature gains no trust.
  EXPECT_NE(Verdict::kSignedAgent, r.verdict);
  EXPECT_NE(Verdict::kVerifiedBot, r.verdict);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  // The provider must not have been consulted.
  EXPECT_EQ(0, provider.call_count());
}

// (b') Spoofed UA WITH a present-but-garbage Signature-Input -> strict unknown.
TEST_F(VerifierTest, SpoofedUaGarbageSignatureIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.user_agent = "GPTBot/1.0";
  req.signature_input = "this is not a valid structured field !!!";
  req.signature = "sig1=:AAAA:";
  req.directory_host = kTestHost;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// (c) Tampered signature (flip one byte) -> unknown.
TEST_F(VerifierTest, TamperedSignatureIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  // Decode the signature, flip a byte, re-encode.
  // s looks like  sig1=:BASE64:
  size_t colon1 = s.find(':');
  size_t colon2 = s.rfind(':');
  ASSERT_NE(colon1, GoogleString::npos);
  ASSERT_NE(colon2, colon1);
  GoogleString b64 = s.substr(colon1 + 1, colon2 - colon1 - 1);
  GoogleString raw;
  ASSERT_TRUE(Base64Decode(b64, &raw));
  ASSERT_EQ(64u, raw.size());
  raw[10] = static_cast<char>(raw[10] ^ 0x01);  // flip 1 bit
  GoogleString tampered = StrCat("sig1=:", Base64Encode(raw), ":");
  req.signature = tampered;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// (d) Off-allowlist directory host -> unknown, and no key returned.
TEST_F(VerifierTest, OffAllowlistHostIsUnknownNoKey) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);
  // Point the operator-mapped directory host at a host the provider refuses.
  req.directory_host = "evil.example";  // not the fake provider's host

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;

  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  // The provider was asked, but refused (off-allowlist) and returned no key.
  EXPECT_EQ(1, provider.call_count());
  EXPECT_EQ("evil.example", provider.last_host());
}

// --- Robustness cases (cheap, high value) ---

// Unsupported covered component (@query) -> unknown.
TEST_F(VerifierTest, UnsupportedComponentIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  // RequestView fields are non-owning StringPieces, so back the header value
  // with storage that outlives the VerifyAndClassify call (assigning a StrCat
  // temporary directly would leave signature_input dangling).
  GoogleString sig_input = StrCat(
      "sig1=(\"@method\" \"@query\");created=", Integer64ToString(now_),
      ";keyid=\"", kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  // Any non-empty signature; parse fails before crypto.
  req.signature = "sig1=:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// alg != ed25519 -> unknown.
TEST_F(VerifierTest, NonEd25519AlgIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  // Non-owning StringPiece field: keep the value alive past the verify call.
  GoogleString sig_input =
      StrCat("sig1=(\"@method\" \"@authority\" \"@path\");created=",
             Integer64ToString(now_), ";keyid=\"", kTestKeyId,
             "\";alg=\"rsa-pss-sha512\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// A token-typed alg (`alg=ed25519`, no quotes) is not the sf-string RFC 9421
// defines: refused, although the signature itself is genuine.
TEST_F(VerifierTest, TokenTypedAlgIsUnknown) {
  RequestView req;
  GoogleString si, s;
  SfvParam token_alg = StrParam("alg", "ed25519");
  token_alg.type = SfvParam::kToken;
  BuildCustomSignedRequest({"@method", "@authority", "@path"},
                           {IntParam("created", now_),
                            StrParam("keyid", kTestKeyId), token_alg,
                            StrParam("tag", "web-bot-auth")},
                           &req, &si, &s);
  ASSERT_NE(GoogleString::npos, si.find(";alg=ed25519;")) << si;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("alg-not-string", r.reason);
  EXPECT_EQ(0, provider.call_count());
}

// A present alg must name Ed25519, whatever else is right: a genuine
// signature that states another algorithm, or an empty one, is refused
// before any key lookup.
TEST_F(VerifierTest, GenuineSignatureWithOtherAlgIsUnknown) {
  for (const char* alg : {"rsa-pss-sha512", "", "Ed25519", "ed25519 "}) {
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", kTestKeyId),
         StrParam("alg", alg), StrParam("tag", "web-bot-auth")},
        &req, &si, &s);

    FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
    VerifiedBotRegistry registry;
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict) << "alg=" << alg;
    EXPECT_EQ("alg-not-ed25519", r.reason) << "alg=" << alg;
    EXPECT_EQ(0, provider.call_count()) << "alg=" << alg;
  }
}

// A repeated alg parameter resolves to its last occurrence (structured
// fields: the last one wins), like tag. `alg="x";alg="ed25519"` states
// Ed25519, and is accepted only if everything else verifies;
// `alg="ed25519";alg="x"` states x and is refused.
TEST_F(VerifierTest, DuplicateAlgLastOneDecides) {
  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  {
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", kTestKeyId),
         StrParam("alg", "x"), StrParam("alg", "ed25519"),
         StrParam("tag", "web-bot-auth")},
        &req, &si, &s);
    ASSERT_NE(GoogleString::npos, si.find(";alg=\"x\";alg=\"ed25519\";"))
        << si;
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;

    // The same headers on another path: the signature does not verify.
    req.path = "/other";
    r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", kTestKeyId),
         StrParam("alg", "ed25519"), StrParam("alg", "x"),
         StrParam("tag", "web-bot-auth")},
        &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("alg-not-ed25519", r.reason);
  }
}

// The parser leaves no alg behind when the signature has none.
TEST(HeaderParserTest, AbsentAlgLeavesTheFieldEmpty) {
  SignatureRequest sig;
  sig.alg = "left-over";
  GoogleString reason;
  EXPECT_EQ(ParseStatus::kOk,
            ParseSignatureHeaders(
                "sig1=(\"@authority\");created=1;keyid=\"k\""
                ";tag=\"web-bot-auth\"",
                StrCat("sig1=:", Base64Encode(GoogleString(64, 'x')), ":"),
                &sig, &reason))
      << reason;
  EXPECT_TRUE(sig.alg.empty());
}

// --- A signature without the alg parameter ---
//
// RFC 9421 section 2.3 does not require alg, and section 3.2 step 6 lets the
// verifier take the algorithm from the key material. Every key this verifier
// holds is an Ed25519 key, so a signature that does not state its algorithm
// is verified as Ed25519. Everything else is checked as before.

// The profile of the tests below: fresh, tagged, no alg.
#define NO_ALG_PARAMS(created)                                   \
  {IntParam("created", (created)), StrParam("keyid", kTestKeyId), \
   StrParam("tag", "web-bot-auth")}

TEST_F(VerifierTest, MissingAlgVerifies) {
  RequestView req;
  GoogleString si, s;
  BuildCustomSignedRequest({"@method", "@authority", "@path"},
                           NO_ALG_PARAMS(now_), &req, &si, &s);
  ASSERT_EQ(GoogleString::npos, si.find("alg")) << si;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("verified", r.reason);

  // And with the key registered under a name: a verified bot.
  registry.Register(kTestKeyId, "ExampleBot");
  r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << "reason=" << r.reason;
}

TEST_F(VerifierTest, MissingAlgAlteredRequestIsUnknown) {
  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");
  {
    // Another path than the one signed.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_), &req, &si, &s);
    req.path = "/other";
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // Another method than the one signed.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_), &req, &si, &s);
    req.method = "POST";
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // A covered field whose value changed after signing.
    RequestView req;
    req.fields.push_back({"signature-agent", kSignatureAgentValue});
    GoogleString si, s;
    BuildCustomSignedRequest({"@authority", "signature-agent"},
                             NO_ALG_PARAMS(now_), &req, &si, &s);
    req.fields[0].value = "\"https://other.example/\"";
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // The signature parameters changed after signing (a later `created`).
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_ - 10), &req, &si, &s);
    GoogleString altered = si;
    GlobalReplaceSubstring(Integer64ToString(now_ - 10),
                           Integer64ToString(now_), &altered);
    ASSERT_NE(si, altered);
    req.signature_input = altered;
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // One bit of the signature flipped.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_), &req, &si, &s);
    const size_t colon1 = s.find(':');
    const size_t colon2 = s.rfind(':');
    GoogleString raw;
    ASSERT_TRUE(
        Base64Decode(s.substr(colon1 + 1, colon2 - colon1 - 1), &raw));
    raw[10] = static_cast<char>(raw[10] ^ 0x01);
    GoogleString tampered = StrCat("sig1=:", Base64Encode(raw), ":");
    req.signature = tampered;
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
}

TEST_F(VerifierTest, MissingAlgExpiredSignatureIsUnknown) {
  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  {
    // Created ten hours ago, no expires: past the accepted age.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_ - 36000), &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("stale-or-future-signature", r.reason);
  }
  {
    // An explicit expires in the past.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_ - 7200), IntParam("expires", now_ - 3600),
         StrParam("keyid", kTestKeyId), StrParam("tag", "web-bot-auth")},
        &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("stale-or-future-signature", r.reason);
  }
  {
    // Created in the future.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_ + 36000), &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("stale-or-future-signature", r.reason);
  }
  {
    // Neither created nor expires.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {StrParam("keyid", kTestKeyId), StrParam("tag", "web-bot-auth")}, &req,
        &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("stale-or-future-signature", r.reason);
  }
}

TEST_F(VerifierTest, MissingAlgWrongKeyIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildCustomSignedRequest({"@method", "@authority", "@path"},
                           NO_ALG_PARAMS(now_), &req, &si, &s);
  VerifiedBotRegistry registry;
  {
    // The keyid names another signer's key: the signature was not made with
    // it.
    unsigned char other_seed[32];
    for (int i = 0; i < 32; ++i) {
      other_seed[i] = static_cast<unsigned char>(0x80 + i);
    }
    unsigned char other_public[32];
    unsigned char other_private[64];
    ed25519_create_keypair(other_public, other_private, other_seed);
    GoogleString other_pub(reinterpret_cast<const char*>(other_public), 32);
    ASSERT_NE(pub_, other_pub);
    FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, other_pub);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // The directory does not hold the keyid.
    FakeKeyDirectoryProvider provider(kTestHost, "some-other-key", pub_);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("key-not-found", r.reason);
  }
  {
    // No keyid at all.
    RequestView no_keyid;
    GoogleString si2, s2;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("tag", "web-bot-auth")},
        &no_keyid, &si2, &s2);
    FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
    VerifyResult r = VerifyAndClassify(no_keyid, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("missing-keyid", r.reason);
    EXPECT_EQ(0, provider.call_count());
  }
}

TEST_F(VerifierTest, MissingAlgWrongTagIsNotSelected) {
  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");
  {
    // Another scheme's tag.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", kTestKeyId),
         StrParam("tag", "some-other-protocol")},
        &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  }
  {
    // No tag.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", kTestKeyId)}, &req, &si,
        &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  }
  EXPECT_EQ(0, provider.call_count());
}

TEST_F(VerifierTest, MissingAlgWrongAuthorityIsUnknown) {
  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");
  {
    // Signed for example.com, sent to another host.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@authority", "@path"},
                             NO_ALG_PARAMS(now_), &req, &si, &s);
    req.authority = "other.example";
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-verify-failed", r.reason);
  }
  {
    // "@authority" not covered at all.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@method", "@path"}, NO_ALG_PARAMS(now_), &req,
                             &si, &s);
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("authority-not-covered", r.reason);
  }
  {
    // A Signature-Agent header that the signature does not cover.
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest({"@authority"}, NO_ALG_PARAMS(now_), &req, &si,
                             &s);
    req.fields.push_back({"Signature-Agent", kSignatureAgentValue});
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("signature-agent-not-covered", r.reason);
  }
}

#undef NO_ALG_PARAMS

// Signature not 64 bytes -> unknown.
TEST_F(VerifierTest, ShortSignatureIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);
  // Replace with a 10-byte signature. Reuse the persistent `s` storage so the
  // non-owning req.signature StringPiece does not dangle on a StrCat temporary.
  GoogleString shortsig(10, '\x01');
  s = StrCat("sig1=:", Base64Encode(shortsig), ":");
  req.signature = s;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Expired (created far in the past, no expires) -> unknown.
TEST_F(VerifierTest, ExpiredSignatureIsUnknown) {
  RequestView req;
  GoogleString si, s;
  // created 10 hours ago; default max age is 1 hour.
  BuildSignedRequest(now_ - 36000, &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Future-dated (created far in the future) -> unknown.
TEST_F(VerifierTest, FutureDatedSignatureIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_ + 36000, &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// A signature carrying NEITHER created NOR expires has an unbounded lifetime and
// is replayable forever. The fake provider holds the key AND the keyid is
// registered as a verified bot, so the freshness gate is the ONLY thing that can
// keep it from being trusted -- even ten years after signing. (bug 274-h2)
TEST_F(VerifierTest, NoTimestampSignatureIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequestNoTimestamps(&req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  registry.Register(kTestKeyId, "ExampleBot");

  VerifyResult r =
      VerifyAndClassify(req, &provider, registry, now_ + 315360000);  // +10y
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Malformed structured field -> unknown, no throw/crash.
TEST_F(VerifierTest, MalformedSignatureInputIsUnknownNoThrow) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  req.signature_input = "sig1=((((";  // garbage
  req.signature = "sig1=:!!!!:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Key not found in the (allowlisted) directory -> unknown.
TEST_F(VerifierTest, KeyNotFoundIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  // Provider has a DIFFERENT keyid registered, so the lookup is kNotFound.
  FakeKeyDirectoryProvider provider(kTestHost, "some-other-key", pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// key_not_held marks only complete signature material whose keyid the
// provider does not hold: the verdict and reason stay "unknown" /
// "key-not-found", and every other failure leaves it false.
TEST_F(VerifierTest, KeyNotHeldOnlyForCompleteMaterial) {
  VerifiedBotRegistry registry;
  FakeKeyDirectoryProvider other_key(kTestHost, "some-other-key", pub_);
  {
    RequestView req;
    GoogleString si, s;
    BuildScannerShapedRequest(now_, &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &other_key, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_EQ("key-not-found", r.reason);
    EXPECT_TRUE(r.key_not_held);
    EXPECT_TRUE(r.bot_name.empty());
  }
  {
    // A covered field that never arrived, key not held either.
    RequestView req;
    GoogleString si, s;
    BuildScannerShapedRequest(now_, &req, &si, &s);
    req.fields.clear();
    VerifyResult r = VerifyAndClassify(req, &other_key, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_FALSE(r.key_not_held);
  }
  {
    // Expired, key not held.
    RequestView req;
    GoogleString si, s;
    BuildSignedRequest(now_ - 36000, &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &other_key, registry, now_);
    EXPECT_EQ("stale-or-future-signature", r.reason);
    EXPECT_FALSE(r.key_not_held);
  }
  {
    // Malformed Signature-Input.
    RequestView req;
    req.method = "GET";
    req.authority = kAuthority;
    req.path = "/";
    req.directory_host = kTestHost;
    req.signature_input = "sig1=((((";
    req.signature = "sig1=:!!!!:";
    VerifyResult r = VerifyAndClassify(req, &other_key, registry, now_);
    EXPECT_EQ(Verdict::kUnknown, r.verdict);
    EXPECT_FALSE(r.key_not_held);
  }
  {
    // A signature that fails against a key the provider DOES hold.
    RequestView req;
    GoogleString si, s;
    BuildSignedRequest(now_, &req, &si, &s);
    GoogleString b64 = s.substr(s.find(':') + 1);
    b64.resize(b64.size() - 1);
    GoogleString raw;
    ASSERT_TRUE(Base64Decode(b64, &raw));
    raw[10] = static_cast<char>(raw[10] ^ 0x01);
    const GoogleString tampered = StrCat("sig1=:", Base64Encode(raw), ":");
    req.signature = tampered;
    FakeKeyDirectoryProvider held(kTestHost, kTestKeyId, pub_);
    VerifyResult r = VerifyAndClassify(req, &held, registry, now_);
    EXPECT_EQ("signature-verify-failed", r.reason);
    EXPECT_FALSE(r.key_not_held);
  }
  {
    // A provider that could not answer is not "not held".
    RequestView req;
    GoogleString si, s;
    BuildSignedRequest(now_, &req, &si, &s);
    req.directory_host = "elsewhere.example";
    VerifyResult r = VerifyAndClassify(req, &other_key, registry, now_);
    EXPECT_EQ("key-lookup-error", r.reason);
    EXPECT_FALSE(r.key_not_held);
  }
}

// A directory with two keys and no `kid` members: a request signed by either
// key with keyid = that key's RFC 7638 thumbprint verifies, and the thumbprint
// works as a verified-bot registry key. A keyid that matches no thumbprint and
// no kid stays unknown.
TEST_F(VerifierTest, KidlessDirectoryKeysVerifyByThumbprint) {
  unsigned char seed2[32];
  for (int i = 0; i < 32; ++i) seed2[i] = static_cast<unsigned char>(200 - i);
  unsigned char pub2[32];
  unsigned char priv2[64];
  ed25519_create_keypair(pub2, priv2, seed2);

  const GoogleString x1 = Base64UrlEncodeNoPad(pub_);
  const GoogleString x2 = Base64UrlEncodeNoPad(
      StringPiece(reinterpret_cast<const char*>(pub2), 32));
  const GoogleString doc =
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x1,
             "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x2, "\"}]}");
  StaticKeyDirectory file_dir(doc);

  const GoogleString tp1 = Ed25519JwkThumbprint(x1);
  const GoogleString tp2 = Ed25519JwkThumbprint(x2);
  VerifiedBotRegistry registry;
  registry.Register(tp2, "MappedBot");

  unsigned char saved_pub[32];
  unsigned char saved_priv[64];
  memcpy(saved_pub, public_key_, 32);
  memcpy(saved_priv, private_key_, 64);
  struct Signer {
    const unsigned char* pub;
    const unsigned char* priv;
    GoogleString keyid;
    Verdict expected;
  };
  const Signer signers[] = {
      {saved_pub, saved_priv, tp1, Verdict::kSignedAgent},
      {pub2, priv2, tp2, Verdict::kVerifiedBot},
      {saved_pub, saved_priv, "not-a-thumbprint", Verdict::kUnknown},
  };
  for (const Signer& signer : signers) {
    memcpy(public_key_, signer.pub, 32);
    memcpy(private_key_, signer.priv, 64);
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", signer.keyid),
         StrParam("alg", "ed25519"), StrParam("tag", kWebBotAuthTag)},
        &req, &si, &s);
    VerifyResult r = VerifyAndClassify(req, &file_dir, registry, now_);
    EXPECT_EQ(signer.expected, r.verdict)
        << "keyid=" << signer.keyid << " reason=" << r.reason;
    memcpy(public_key_, saved_pub, 32);
    memcpy(private_key_, saved_priv, 64);
  }
}

// A key whose kid is another key's thumbprint is not matched by that kid: a
// keyid in thumbprint form resolves only to the key it is the thumbprint of.
TEST_F(VerifierTest, ThumbprintKeyidMatchesOnlyItsOwnKey) {
  unsigned char seed2[32];
  for (int i = 0; i < 32; ++i) seed2[i] = static_cast<unsigned char>(100 + i);
  unsigned char pub2[32];
  unsigned char priv2[64];
  ed25519_create_keypair(pub2, priv2, seed2);
  const GoogleString x1 = Base64UrlEncodeNoPad(pub_);
  const GoogleString x2 = Base64UrlEncodeNoPad(
      StringPiece(reinterpret_cast<const char*>(pub2), 32));
  const GoogleString tp2 = Ed25519JwkThumbprint(x2);

  // This key's kid is another key's thumbprint.
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(
      &cache, "wba", kTestHost,
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"", tp2,
             "\",\"x\":\"", x1, "\"}]}"),
      now_, 3600);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  StaticKeyDirectory local_file(StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x2, "\"}]}"));
  ChainedKeyDirectoryProvider provider({&fetched, &local_file});
  VerifiedBotRegistry registry;
  registry.Register(tp2, "MappedBot");

  auto verify = [&](StringPiece keyid) {
    RequestView req;
    GoogleString si, s;
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", keyid),
         StrParam("alg", "ed25519"), StrParam("tag", kWebBotAuthTag)},
        &req, &si, &s);
    return VerifyAndClassify(req, &provider, registry, now_);
  };

  // Signed by the key whose kid is the other key's thumbprint, with that
  // thumbprint as keyid.
  VerifyResult r1 = verify(tp2);
  EXPECT_EQ(Verdict::kUnknown, r1.verdict) << "reason=" << r1.reason;
  EXPECT_NE("MappedBot", r1.bot_name);

  // Signed by the key the thumbprint belongs to.
  unsigned char saved_pub[32];
  unsigned char saved_priv[64];
  memcpy(saved_pub, public_key_, 32);
  memcpy(saved_priv, private_key_, 64);
  memcpy(public_key_, pub2, 32);
  memcpy(private_key_, priv2, 64);
  VerifyResult r2 = verify(tp2);
  memcpy(public_key_, saved_pub, 32);
  memcpy(private_key_, saved_priv, 64);
  EXPECT_EQ(Verdict::kVerifiedBot, r2.verdict) << "reason=" << r2.reason;
  EXPECT_EQ("MappedBot", r2.bot_name);
}

// --- Covered-components / tag-filtering (upstreamed from the optimizer) ---

// The scanner probe shape -- ("@authority" "signature-agent"), created/
// expires/keyid/alg/nonce/tag="web-bot-auth", quoted sf-string
// Signature-Agent -- verifies. The request field is provided with the
// original wire-case name ("Signature-Agent") to prove field-name matching
// is ASCII-case-insensitive.
TEST_F(VerifierTest, ScannerShapedProbeVerifies) {
  RequestView req;
  GoogleString si, s;
  BuildScannerShapedRequest(now_, &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;

  // With the keyid registered, the same probe is a verified bot.
  registry.Register(kTestKeyId, "RenderPeek");
  VerifyResult r2 = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kVerifiedBot, r2.verdict) << "reason=" << r2.reason;
  EXPECT_EQ("RenderPeek", r2.bot_name);
}

// A covered field component with no matching request field fails closed.
TEST_F(VerifierTest, MissingCoveredFieldIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildScannerShapedRequest(now_, &req, &si, &s);
  req.fields.clear();  // the Signature-Agent field never arrived

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("missing-covered-field", r.reason);
}

// A signature with NO tag param is not web-bot-auth material: classified as
// if unsigned (kHuman), never invalid, and no key lookup happens.
TEST_F(VerifierTest, UntaggedSignatureClassifiedAsUnsigned) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s, /*tag=*/"");

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(0, provider.call_count());
}

// Same for a signature tagged with some OTHER scheme's tag.
TEST_F(VerifierTest, WrongTagClassifiedAsUnsigned) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s, /*tag=*/"some-other-protocol");

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(0, provider.call_count());
}

// The tag must be an sf-string: a bare token `tag=web-bot-auth` is not a
// match (fail toward "not web-bot-auth material").
TEST_F(VerifierTest, TokenTypedTagClassifiedAsUnsigned) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input =
      StrCat("sig1=(\"@method\");created=", Integer64ToString(now_),
             ";keyid=\"", kTestKeyId, "\";alg=\"ed25519\";tag=web-bot-auth");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
}

// A multi-signature request (CDN signature + web-bot-auth signature): the
// tagged member is selected and verified even when it is not first, and an
// unselected member's component params cannot poison the parse.
TEST_F(VerifierTest, MultiSignatureSelectsTaggedMember) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  // Prepend an untagged CDN-style member (with component params) to BOTH
  // headers; the storage strings must outlive the verify call.
  GoogleString multi_si = StrCat(
      "cdn=(\"@method\" \"@query-param\";name=\"x\");created=1;"
      "keyid=\"cdn-key\";alg=\"rsa-v1_5-sha256\", ",
      si);
  GoogleString multi_s = StrCat("cdn=:QUJD:, ", s);
  req.signature_input = multi_si;
  req.signature = multi_s;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(kTestKeyId, r.keyid);
  // Exactly one key lookup: at most one signature is ever verified.
  EXPECT_EQ(1, provider.call_count());
}

// Deterministic selection: the FIRST web-bot-auth-tagged member wins. When
// it fails validation, the verdict is kUnknown -- we never "try the next
// tagged signature" (that would multiply verify work under hostile input).
TEST_F(VerifierTest, FirstTaggedMemberWinsAndFailsClosed) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);

  // A tagged-but-garbage member BEFORE the valid one.
  GoogleString multi_si =
      StrCat("siga=(\"@method\");created=", Integer64ToString(now_),
             ";keyid=\"other\";alg=\"ed25519\";tag=\"web-bot-auth\", ", si);
  GoogleString multi_s = StrCat("siga=:AAAA:, ", s);
  req.signature_input = multi_si;
  req.signature = multi_s;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  // The valid second signature was never verified.
  EXPECT_EQ(0, provider.call_count());
}

// Duplicate dictionary labels are ambiguous signature material: fail closed.
TEST_F(VerifierTest, DuplicateLabelsAreUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);
  GoogleString dup_si = StrCat(si, ", ", si);
  req.signature_input = dup_si;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Hostile input: more dictionary members than the bound -> kUnknown.
TEST_F(VerifierTest, TooManySignatureInputMembersIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildSignedRequest(now_, &req, &si, &s);
  GoogleString many;
  for (int i = 0; i < 9; ++i) {
    if (i != 0) many += ", ";
    StrAppend(&many, "m", IntegerToString(i), "=(\"@method\");created=1");
  }
  req.signature_input = many;

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Hostile input: a huge covered-components list -> kUnknown (bounded).
TEST_F(VerifierTest, TooManyCoveredComponentsIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString comps;
  for (int i = 0; i < 17; ++i) {
    if (i != 0) comps += " ";
    StrAppend(&comps, "\"x-hdr-", IntegerToString(i), "\"");
  }
  GoogleString sig_input = StrCat(
      "sig1=(", comps, ");created=", Integer64ToString(now_), ";keyid=\"",
      kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// RFC 9421: the same component identifier must not appear twice.
TEST_F(VerifierTest, DuplicateCoveredComponentIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input = StrCat(
      "sig1=(\"@method\" \"@method\");created=", Integer64ToString(now_),
      ";keyid=\"", kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// RFC 9421 component identifiers are lowercase: an uppercase field-name
// component is unsupported.
TEST_F(VerifierTest, UppercaseFieldComponentIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input =
      StrCat("sig1=(\"@authority\" \"Signature-Agent\");created=",
             Integer64ToString(now_), ";keyid=\"", kTestKeyId,
             "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// Component parameters on the SELECTED member are unsupported profile.
TEST_F(VerifierTest, ComponentParamsOnSelectedMemberIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input = StrCat(
      "sig1=(\"@method\";req);created=", Integer64ToString(now_), ";keyid=\"",
      kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// --- Signature-base field canonicalization (RFC 9421 section 2.1) ---

TEST(SignatureBaseTest, FieldValueOwsTrimmedPerLine) {
  BaseRequestView req;
  req.fields.push_back({"signature-agent", "  \t\"https://d.example\" \t "});
  GoogleString base;
  ASSERT_TRUE(BuildSignatureBase(req, {"signature-agent"}, "(x)", &base));
  EXPECT_EQ(
      "\"signature-agent\": \"https://d.example\"\n"
      "\"@signature-params\": (x)",
      base);
}

TEST(SignatureBaseTest, RepeatedFieldLinesJoinedWithCommaSpace) {
  BaseRequestView req;
  req.fields.push_back({"x-multi", " a "});
  req.fields.push_back({"x-other", "zzz"});
  req.fields.push_back({"X-Multi", "b"});  // wire-case name still matches
  GoogleString base;
  ASSERT_TRUE(BuildSignatureBase(req, {"x-multi"}, "(x)", &base));
  EXPECT_EQ("\"x-multi\": a, b\n\"@signature-params\": (x)", base);
}

TEST(SignatureBaseTest, EmptyFieldValueIsEmptyComponentValue) {
  BaseRequestView req;
  req.fields.push_back({"x-empty", ""});
  GoogleString base;
  ASSERT_TRUE(BuildSignatureBase(req, {"x-empty"}, "(x)", &base));
  EXPECT_EQ("\"x-empty\": \n\"@signature-params\": (x)", base);
}

TEST(SignatureBaseTest, MissingCoveredFieldFailsBaseConstruction) {
  BaseRequestView req;
  req.method = "GET";
  GoogleString base;
  EXPECT_FALSE(BuildSignatureBase(req, {"@method", "x-absent"}, "(x)", &base));
}

TEST(SignatureBaseTest, UnknownDerivedComponentFailsBaseConstruction) {
  BaseRequestView req;
  req.method = "GET";
  GoogleString base;
  EXPECT_FALSE(BuildSignatureBase(req, {"@query"}, "(x)", &base));
}

// --- Header-parser tag selection unit coverage ---

TEST(HeaderParserTest, SupportedComponentGrammar) {
  EXPECT_TRUE(IsSupportedComponent("@method"));
  EXPECT_TRUE(IsSupportedComponent("@authority"));
  EXPECT_TRUE(IsSupportedComponent("@path"));
  EXPECT_TRUE(IsSupportedComponent("signature-agent"));
  EXPECT_TRUE(IsSupportedComponent("user-agent"));
  EXPECT_FALSE(IsSupportedComponent("@query"));
  EXPECT_FALSE(IsSupportedComponent(""));
  EXPECT_FALSE(IsSupportedComponent("Signature-Agent"));      // uppercase
  EXPECT_FALSE(IsSupportedComponent("bad header"));           // space
  EXPECT_FALSE(IsSupportedComponent("hdr\"quote"));           // dquote
  EXPECT_FALSE(IsSupportedComponent(GoogleString(65, 'a')));  // too long
}

TEST(HeaderParserTest, NoTagYieldsNoWebBotAuthSignature) {
  SignatureRequest out;
  GoogleString reason;
  EXPECT_EQ(ParseStatus::kNoWebBotAuthSignature,
            ParseSignatureHeaders(
                "sig1=(\"@method\");created=1;keyid=\"k\";alg=\"ed25519\"",
                "sig1=:AAAA:", &out, &reason));
  EXPECT_EQ("no-web-bot-auth-tag", reason);
}

TEST(HeaderParserTest, MalformedInputYieldsMalformed) {
  SignatureRequest out;
  GoogleString reason;
  EXPECT_EQ(ParseStatus::kMalformed,
            ParseSignatureHeaders("sig1=((((", "sig1=:AAAA:", &out, &reason));
}

// --- Required covered components (draft section 4.2) ---

// "@authority" is mandatory: a signature covering only "signature-agent"
// carries no request identity and would replay against any host. Rejected.
TEST_F(VerifierTest, CoveredWithoutAuthorityIsUnknown) {
  RequestView req;
  req.fields.push_back({"signature-agent", kSignatureAgentValue});
  GoogleString si, s;
  BuildCustomSignedRequest(
      {"signature-agent"},
      {IntParam("created", now_), StrParam("keyid", kTestKeyId),
       StrParam("alg", "ed25519"), StrParam("tag", "web-bot-auth")},
      &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(0, provider.call_count());  // rejected before any key lookup
}

// "@authority" alone is a valid minimal profile (no Signature-Agent header
// sent, so nothing else is mandatory).
TEST_F(VerifierTest, AuthorityOnlyCoveredVerifies) {
  RequestView req;
  GoogleString si, s;
  BuildCustomSignedRequest(
      {"@authority"},
      {IntParam("created", now_), StrParam("keyid", kTestKeyId),
       StrParam("alg", "ed25519"), StrParam("tag", "web-bot-auth")},
      &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;
}

// Draft section 4.2: a Signature-Agent header, when sent, MUST be covered.
// A valid @authority-only signature on a request that DOES carry
// Signature-Agent fails closed.
TEST_F(VerifierTest, SignatureAgentHeaderNotCoveredIsUnknown) {
  RequestView req;
  GoogleString si, s;
  BuildCustomSignedRequest(
      {"@authority"},
      {IntParam("created", now_), StrParam("keyid", kTestKeyId),
       StrParam("alg", "ed25519"), StrParam("tag", "web-bot-auth")},
      &req, &si, &s);
  // The header arrives on the wire but the signature does not cover it.
  req.fields.push_back({"Signature-Agent", kSignatureAgentValue});

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("signature-agent-not-covered", r.reason);
}

// A signature with expires but no created is acceptable (bounded lifetime).
TEST_F(VerifierTest, ExpiresOnlySignatureVerifies) {
  RequestView req;
  GoogleString si, s;
  BuildCustomSignedRequest(
      {"@authority"},
      {IntParam("expires", now_ + 300), StrParam("keyid", kTestKeyId),
       StrParam("alg", "ed25519"), StrParam("tag", "web-bot-auth")},
      &req, &si, &s);

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << "reason=" << r.reason;
}

// --- Tag last-wins semantics (RFC 8941) ---

// tag="x";tag="web-bot-auth": the LAST tag wins -> selected (and then fails
// on the garbage signature, i.e. kUnknown -- proving selection happened).
TEST_F(VerifierTest, DuplicateTagLastIsWebBotAuthSelects) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input = StrCat(
      "sig1=(\"@authority\");created=", Integer64ToString(now_), ";keyid=\"",
      kTestKeyId, "\";alg=\"ed25519\";tag=\"x\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// tag="web-bot-auth";tag="x": effective tag is "x" -> NOT selected, treated
// as non-web-bot-auth material.
TEST_F(VerifierTest, DuplicateTagLastIsOtherNotSelected) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input = StrCat(
      "sig1=(\"@authority\");created=", Integer64ToString(now_), ";keyid=\"",
      kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\";tag=\"x\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ(0, provider.call_count());
}

// An escaped quote inside the tag sf-string is part of the VALUE:
// tag="web-bot-auth\" x" is the string `web-bot-auth" x` -> not selected.
TEST_F(VerifierTest, EscapedTagValueNotSelected) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input = StrCat(
      "sig1=(\"@authority\");created=", Integer64ToString(now_), ";keyid=\"",
      kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\\\" x\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kHuman, r.verdict) << "reason=" << r.reason;
}

// RFC 8941 integers cap at 15 digits: a 16-digit created is malformed.
TEST_F(VerifierTest, SixteenDigitCreatedIsUnknown) {
  RequestView req;
  req.method = "GET";
  req.authority = kAuthority;
  req.path = "/";
  req.directory_host = kTestHost;
  GoogleString sig_input =
      StrCat("sig1=(\"@authority\");created=1234567890123456;keyid=\"",
             kTestKeyId, "\";alg=\"ed25519\";tag=\"web-bot-auth\"");
  req.signature_input = sig_input;
  req.signature = "sig1=:AAAA:";

  FakeKeyDirectoryProvider provider(kTestHost, kTestKeyId, pub_);
  VerifiedBotRegistry registry;
  VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << "reason=" << r.reason;
}

// --- Cross-implementation wire-compat fixture (production probe signer) ---

// The literals below were minted by the PRODUCTION scanner signer
// (agent-readability-scanner src/signedAgentVerification.mjs,
// buildSignedHeaders) with a throwaway deterministic test seed
// (sha256("mps2-crossimpl-fixture-v1") -- never a real probe key), url
// https://example.com/, now=1700000000, nonce "fixture-nonce-abc123".
// This pins wire compatibility with the real probe signer across BOTH
// implementations (the same literals are asserted in pagespeed-optimizer's
// verifier_test.cc CrossImplementationTest). If this test breaks, wire
// compat broke: fix the code -- do NOT re-mint the fixture to make it pass
// unless the scanner itself changed intentionally.
TEST(CrossImplementationTest, ScannerMintedFixtureVerifies) {
  const char kFixtureKeyId[] = "QE4FtAHnaqPt9OILJOsHWmlAdLtJnlxq2C0woGWztrY";
  const char kFixturePubB64Url[] =
      "Dq9hy_8pCLuBmokHy_M0jZ83pMR8_Clh3V6odzZ3V-E";
  const int64_t kFixtureNow = 1700000000;
  const char kFixtureSignatureAgent[] =
      "\"https://modpagespeed.com/.well-known/"
      "http-message-signatures-directory\"";
  const char kFixtureSignatureInput[] =
      "sig1=(\"@authority\" \"signature-agent\");created=1700000000;"
      "expires=1700000300;"
      "keyid=\"QE4FtAHnaqPt9OILJOsHWmlAdLtJnlxq2C0woGWztrY\";"
      "alg=\"ed25519\";nonce=\"fixture-nonce-abc123\";tag=\"web-bot-auth\"";
  const char kFixtureSignature[] =
      "sig1=:/lRBQFCArSw+RSPOYKE7w+McFV8yTSidOyr4gag+hvz793mLz9zKSMCUvUF5o/"
      "X2U+ClkALsy++qAkl+I/z2BQ==:";

  GoogleString raw_key;
  ASSERT_TRUE(Base64UrlDecode(kFixturePubB64Url, &raw_key));
  ASSERT_EQ(32u, raw_key.size());

  RequestView req;
  req.method = "GET";
  req.authority = "example.com";
  req.path = "/";
  req.signature_input = kFixtureSignatureInput;
  req.signature = kFixtureSignature;
  req.user_agent = "RenderPeek-SignedAgentProbe/1.0";
  req.directory_host = "directory.example";
  req.fields.push_back({"Signature-Agent", kFixtureSignatureAgent});

  FakeKeyDirectoryProvider provider("directory.example", kFixtureKeyId,
                                    raw_key);
  VerifiedBotRegistry registry;
  registry.Register(kFixtureKeyId, "RenderPeek");

  VerifyResult r = VerifyAndClassify(req, &provider, registry, kFixtureNow);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << "reason=" << r.reason;
  EXPECT_EQ("RenderPeek", r.bot_name);
  EXPECT_EQ(kFixtureKeyId, r.keyid);
}

// --- Unit tests of internal helpers ---

TEST(Base64Test, RoundTripStandardAndUrl) {
  // Good input decodes; bad input is rejected.
  GoogleString good;
  ASSERT_TRUE(Base64Decode("QUJD", &good));  // "ABC"
  EXPECT_EQ("ABC", good);
  GoogleString urlgood;
  ASSERT_TRUE(Base64UrlDecode("QUJD", &urlgood));
  EXPECT_EQ("ABC", urlgood);
  // Unpadded base64url (JWK style) decodes too.
  GoogleString urlnopad;
  ASSERT_TRUE(Base64UrlDecode("QUJD", &urlnopad));
  EXPECT_EQ("ABC", urlnopad);
  // Bad char.
  GoogleString bad;
  EXPECT_FALSE(Base64Decode("@@@@", &bad));
  EXPECT_FALSE(Base64UrlDecode("ab+/", &bad));  // std chars invalid in url mode
}

TEST(JwksTest, ExtractsEd25519Key) {
  // Build a JWKS with a 32-byte key.
  GoogleString raw32(32, '\x07');
  GoogleString x = Base64UrlEncodeNoPad(raw32);
  GoogleString doc = StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"",
      x, "\"}]}");
  GoogleString out;
  ASSERT_TRUE(ExtractEd25519Key(doc, "k1", &out));
  EXPECT_EQ(raw32, out);
  // Wrong kid -> not found.
  GoogleString out2;
  EXPECT_FALSE(ExtractEd25519Key(doc, "nope", &out2));
}

TEST(CacheEntryCodecTest, RoundTrip) {
  GoogleString key32(32, '\x09');
  GoogleString blob =
      SerializeCacheEntry(KeyLookupResult::kFound, key32, 1000, 1300);
  KeyLookupResult::Status st;
  GoogleString k;
  int64_t fetched = 0, expires = 0;
  ASSERT_TRUE(DeserializeCacheEntry(blob, &st, &k, &fetched, &expires));
  EXPECT_EQ(KeyLookupResult::kFound, st);
  EXPECT_EQ(key32, k);
  EXPECT_EQ(1000, fetched);
  EXPECT_EQ(1300, expires);
}

// RFC 8037 Appendix A.3: the RFC 7638 JWK SHA-256 thumbprint of the
// Appendix A.2 Ed25519 public key.
TEST(JwksTest, Ed25519ThumbprintKnownAnswer) {
  EXPECT_EQ(
      "kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k",
      Ed25519JwkThumbprint("11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"));
}

TEST(Base64Test, UrlEncodeUnpaddedRoundTrips) {
  EXPECT_EQ("", Base64UrlEncodeUnpadded(""));
  EXPECT_EQ("QQ", Base64UrlEncodeUnpadded("A"));
  EXPECT_EQ("QUI", Base64UrlEncodeUnpadded("AB"));
  EXPECT_EQ("QUJD", Base64UrlEncodeUnpadded("ABC"));
  EXPECT_EQ("-_8", Base64UrlEncodeUnpadded("\xfb\xff"));
  GoogleString raw32(32, '\x07');
  GoogleString back;
  ASSERT_TRUE(Base64UrlDecode(Base64UrlEncodeUnpadded(raw32), &back));
  EXPECT_EQ(raw32, back);
}

// A key directory whose keys carry no `kid` (as several published directories
// do): the signature's keyid is the key's RFC 7638 thumbprint, and the key is
// found by it.
TEST(JwksTest, KidlessKeysResolveByThumbprint) {
  const char kRfcX[] = "11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo";
  GoogleString raw2(32, '\x07');
  GoogleString x2 = Base64UrlEncodeNoPad(raw2);
  GoogleString doc =
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kRfcX,
             "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x2, "\"}]}");
  GoogleString out;
  ASSERT_TRUE(ExtractEd25519Key(
      doc, "kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k", &out));
  GoogleString expected;
  ASSERT_TRUE(Base64UrlDecode(kRfcX, &expected));
  EXPECT_EQ(expected, out);
  ASSERT_TRUE(ExtractEd25519Key(doc, Ed25519JwkThumbprint(x2), &out));
  EXPECT_EQ(raw2, out);
  // A keyid that is neither a kid nor a thumbprint finds nothing.
  EXPECT_FALSE(ExtractEd25519Key(doc, "some-unknown-kid", &out));
}

// A key that has a kid is found by its thumbprint as well. A thumbprint takes
// precedence over a kid, and a kid in thumbprint form that is not the key's
// own thumbprint is ignored.
TEST(JwksTest, ThumbprintWinsOverKid) {
  GoogleString raw_a(32, '\x01');
  GoogleString raw_b(32, '\x02');
  GoogleString x_a = Base64UrlEncodeNoPad(raw_a);
  GoogleString x_b = Base64UrlEncodeNoPad(raw_b);
  const GoogleString tp_a = Ed25519JwkThumbprint(x_a);
  // Key B carries key A's thumbprint as its kid.
  GoogleString doc = StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"a\",\"x\":\"",
      x_a, "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"", tp_a,
      "\",\"x\":\"", x_b, "\"}]}");
  GoogleString out;
  ASSERT_TRUE(ExtractEd25519Key(doc, "a", &out));
  EXPECT_EQ(raw_a, out);
  ASSERT_TRUE(ExtractEd25519Key(doc, tp_a, &out));
  EXPECT_EQ(raw_a, out);
  ASSERT_TRUE(ExtractEd25519Key(doc, Ed25519JwkThumbprint(x_b), &out));
  EXPECT_EQ(raw_b, out);
  // Same order when the thumbprint-form kid comes first in the document.
  GoogleString rev =
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"", tp_a,
             "\",\"x\":\"", x_b,
             "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x_a, "\"}]}");
  ASSERT_TRUE(ExtractEd25519Key(rev, tp_a, &out));
  EXPECT_EQ(raw_a, out);
}

// The thumbprint is computed over the canonical encoding of the decoded key:
// a padded `x`, or one whose unused trailing bits are set, yields the same
// thumbprint as the canonical `x`.
TEST(JwksTest, ThumbprintIsCanonical) {
  const char kCanon[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
  const char kPadded[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=";
  const char kTrailingBits[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAB";
  for (const char* x : {kCanon, kPadded, kTrailingBits}) {
    std::vector<DirectoryKey> keys;
    ASSERT_EQ(1u, ParseEd25519Keys(
                      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x,
                             "\"}"),
                      &keys))
        << x;
    EXPECT_EQ(Ed25519JwkThumbprint(kCanon), keys[0].thumbprint) << x;
  }
}

// A single JWK without a kid does not stand in for a keyid in thumbprint form
// other than its own thumbprint.
TEST(JwksTest, SingleKidlessJwkMatchesOnlyItsOwnThumbprintForm) {
  GoogleString raw(32, '\x03');
  GoogleString x = Base64UrlEncodeNoPad(raw);
  GoogleString doc =
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", x, "\"}");
  GoogleString out;
  EXPECT_TRUE(ExtractEd25519Key(doc, "any-label", &out));
  EXPECT_TRUE(ExtractEd25519Key(doc, Ed25519JwkThumbprint(x), &out));
  EXPECT_FALSE(ExtractEd25519Key(
      doc, Ed25519JwkThumbprint(Base64UrlEncodeNoPad(GoogleString(32, '\x04'))),
      &out));
  StaticKeyDirectory dir(doc);
  EXPECT_EQ(KeyLookupResult::kFound, dir.GetKey("h", "any-label", 0).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            dir.GetKey("h",
                       Ed25519JwkThumbprint(
                           Base64UrlEncodeNoPad(GoogleString(32, '\x04'))),
                       0)
                .status);
}

// ---- Verified-bot names and key sources ------------------------------------

// A provider that answers from a fixed list of (keyid, key, source) rows, in
// order, as a key source would.
class SourceProvider : public KeyDirectoryProvider {
 public:
  void Add(StringPiece keyid, StringPiece raw_key_32, StringPiece source) {
    rows_.push_back({GoogleString(keyid.data(), keyid.size()),
                     GoogleString(raw_key_32.data(), raw_key_32.size()),
                     GoogleString(source.data(), source.size())});
  }
  KeyLookupResult GetKey(StringPiece /*host*/, StringPiece keyid,
                         int64_t /*now*/) override {
    for (const Row& row : rows_) {
      if (StringPiece(row.keyid) == keyid) {
        return KeyLookupResult::Found(row.key, row.source);
      }
    }
    return KeyLookupResult::NotFound();
  }

 private:
  struct Row {
    GoogleString keyid, key, source;
  };
  std::vector<Row> rows_;
};

const char kDirSource[] = "crawler.example";

class KeySourceTest : public VerifierTest {
 protected:
  void SetUp() override {
    VerifierTest::SetUp();
    unsigned char seed2[32];
    for (int i = 0; i < 32; ++i) seed2[i] = static_cast<unsigned char>(200 - i);
    ed25519_create_keypair(public_key2_, private_key2_, seed2);
    pub2_.assign(reinterpret_cast<const char*>(public_key2_), 32);
    tp1_ = Ed25519KeyThumbprint(pub_);
    tp2_ = Ed25519KeyThumbprint(pub2_);
  }

  // A fresh request signed with the fixture's first key (second == false) or
  // second key, carrying `keyid`.
  void Sign(bool second, StringPiece keyid, RequestView* req, GoogleString* si,
            GoogleString* s) {
    unsigned char saved_pub[32];
    unsigned char saved_priv[64];
    memcpy(saved_pub, public_key_, 32);
    memcpy(saved_priv, private_key_, 64);
    if (second) {
      memcpy(public_key_, public_key2_, 32);
      memcpy(private_key_, private_key2_, 64);
    }
    BuildCustomSignedRequest(
        {"@method", "@authority", "@path"},
        {IntParam("created", now_), StrParam("keyid", keyid),
         StrParam("alg", "ed25519"), StrParam("tag", kWebBotAuthTag)},
        req, si, s);
    memcpy(public_key_, saved_pub, 32);
    memcpy(private_key_, saved_priv, 64);
  }

  VerifyResult Classify(bool second, StringPiece keyid,
                        KeyDirectoryProvider* provider,
                        const VerifiedBotRegistry& registry) {
    RequestView req;
    GoogleString si, s;
    Sign(second, keyid, &req, &si, &s);
    return VerifyAndClassify(req, provider, registry, now_);
  }

  static GoogleString Jwk(StringPiece kid, StringPiece raw_key) {
    GoogleString out = "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",";
    if (!kid.empty()) StrAppend(&out, "\"kid\":\"", kid, "\",");
    StrAppend(&out, "\"x\":\"", Base64UrlEncodeNoPad(raw_key), "\"}");
    return out;
  }
  static GoogleString Jwks(const GoogleString& jwk) {
    return StrCat("{\"keys\":[", jwk, "]}");
  }

  unsigned char public_key2_[32];
  unsigned char private_key2_[64];
  GoogleString pub2_;
  GoogleString tp1_, tp2_;
};

TEST(JwksTest, KeyThumbprintIsTheCanonicalJwkThumbprint) {
  // RFC 8037 Appendix A.3.
  GoogleString raw;
  ASSERT_TRUE(
      Base64UrlDecode("11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo", &raw));
  EXPECT_EQ("kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k",
            Ed25519KeyThumbprint(raw));
  EXPECT_EQ("", Ed25519KeyThumbprint("short"));
  EXPECT_TRUE(
      IsJwkThumbprintShaped("kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k"));
  EXPECT_FALSE(IsJwkThumbprintShaped("test-key-1"));
  EXPECT_FALSE(
      IsJwkThumbprintShaped("kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k="));
  EXPECT_FALSE(
      IsJwkThumbprintShaped("kPrK+qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k"));
}

// The verifier reports the source of the key that verified.
TEST_F(KeySourceTest, ResultCarriesTheKeySource) {
  SourceProvider provider;
  provider.Add("bot-key", pub_, kDirSource);
  VerifiedBotRegistry registry;
  VerifyResult r = Classify(false, "bot-key", &provider, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ(kDirSource, r.key_source);
}

// One key source: a kid entry names that source's key, as before.
TEST_F(KeySourceTest, UnqualifiedEntryAppliesWithOneSource) {
  SourceProvider provider;
  provider.Add("bot-key", pub_, kKeySourceFile);
  VerifiedBotRegistry registry;
  ParseVerifiedBotMap("bot-key=ExampleBot", {kKeySourceFile}, &registry,
                      nullptr);
  VerifyResult r = Classify(false, "bot-key", &provider, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
  EXPECT_EQ("bot-key", r.counter_key);
}

// Two key sources and an entry that is only a kid: the kid does not say
// which source's key is meant, so the name is applied to neither -- whichever
// source answers, and whichever of the two is consulted first.
TEST_F(KeySourceTest, UnqualifiedEntryAppliesOnlyWithOneSource) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  ParseVerifiedBotMap("bot-key=ExampleBot", sources, &registry, &diag);
  ASSERT_EQ(1u, diag.needs_source.size());
  EXPECT_EQ("bot-key", diag.needs_source[0]);

  // The file's key under that kid.
  SourceProvider from_file;
  from_file.Add("bot-key", pub_, kKeySourceFile);
  VerifyResult r = Classify(false, "bot-key", &from_file, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);

  // The directory's key for that kid.
  SourceProvider from_dir;
  from_dir.Add("bot-key", pub2_, kDirSource);
  r = Classify(true, "bot-key", &from_dir, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);

  // Both sources hold the kid; the answer does not depend on which is first.
  SourceProvider dir_first;
  dir_first.Add("bot-key", pub2_, kDirSource);
  dir_first.Add("bot-key", pub_, kKeySourceFile);
  r = Classify(true, "bot-key", &dir_first, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  SourceProvider file_first;
  file_first.Add("bot-key", pub_, kKeySourceFile);
  file_first.Add("bot-key", pub2_, kDirSource);
  r = Classify(false, "bot-key", &file_first, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
}

// Two sources publishing the SAME key bytes under the same kid: a kid entry
// still names no source, so it is not applied; a thumbprint entry is.
TEST_F(KeySourceTest, TwoSourcesIdenticalKeyBytes) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  SourceProvider provider;
  provider.Add("bot-key", pub_, kDirSource);
  provider.Add("bot-key", pub_, kKeySourceFile);
  provider.Add(tp1_, pub_, kDirSource);

  VerifiedBotRegistry kid_entry;
  ParseVerifiedBotMap("bot-key=ExampleBot", sources, &kid_entry, nullptr);
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(false, "bot-key", &provider, kid_entry).verdict);

  VerifiedBotRegistry thumbprint_entry;
  VerifiedBotMapDiagnostics diag;
  ParseVerifiedBotMap(StrCat(tp1_, "=ExampleBot"), sources, &thumbprint_entry,
                      &diag);
  EXPECT_TRUE(diag.needs_source.empty());
  VerifyResult r = Classify(false, tp1_, &provider, thumbprint_entry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
}

// A thumbprint entry names one key. It is applied to that key from any
// source, and to no other key.
TEST_F(KeySourceTest, ThumbprintEntryAppliesOnlyToItsOwnKey) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  ParseVerifiedBotMap(StrCat(tp1_, "=ExampleBot"), sources, &registry, nullptr);

  SourceProvider own_key_from_dir;
  own_key_from_dir.Add(tp1_, pub_, kDirSource);
  VerifyResult r = Classify(false, tp1_, &own_key_from_dir, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
  EXPECT_EQ(tp1_, r.counter_key);

  SourceProvider own_key_from_file;
  own_key_from_file.Add(tp1_, pub_, kKeySourceFile);
  EXPECT_EQ(Verdict::kVerifiedBot,
            Classify(false, tp1_, &own_key_from_file, registry).verdict);

  // A lookup that answers the first key's thumbprint with the second key.
  SourceProvider other_key_same_name;
  other_key_same_name.Add(tp1_, pub2_, kDirSource);
  r = Classify(true, tp1_, &other_key_same_name, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);
  EXPECT_EQ(StrCat(kDirSource, "\n", tp1_), r.counter_key);
}

// A source-qualified entry applies to a key from that source and to no other,
// with two sources and with one.
TEST_F(KeySourceTest, QualifiedEntryAppliesOnlyToItsSource) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  // The source is matched case-insensitively.
  ParseVerifiedBotMap("bot-key@Crawler.Example=ExampleBot,probe@file=Probe",
                      sources, &registry, &diag);
  EXPECT_TRUE(diag.needs_source.empty());

  SourceProvider from_dir;
  from_dir.Add("bot-key", pub_, kDirSource);
  from_dir.Add("probe", pub_, kDirSource);
  VerifyResult r = Classify(false, "bot-key", &from_dir, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
  EXPECT_EQ("bot-key@Crawler.Example", r.counter_key);
  // "probe" is named for the file; the entry does not apply to the
  // directory's "probe".
  r = Classify(false, "probe", &from_dir, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ(StrCat(kDirSource, "\nprobe"), r.counter_key);

  SourceProvider from_file;
  from_file.Add("bot-key", pub2_, kKeySourceFile);
  from_file.Add("probe", pub2_, kKeySourceFile);
  r = Classify(true, "bot-key", &from_file, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);
  r = Classify(true, "probe", &from_file, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("Probe", r.bot_name);

  // A provider that names no source never satisfies a qualified entry.
  SourceProvider unnamed;
  unnamed.Add("bot-key", pub_, "");
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(false, "bot-key", &unnamed, registry).verdict);

  // One configured source: the qualifier still has to match it.
  VerifiedBotRegistry single;
  single.RegisterForSource("bot-key", kDirSource, "ExampleBot");
  single.set_key_source_count(1);
  EXPECT_EQ(Verdict::kSignedAgent,
            Classify(true, "bot-key", &from_file, single).verdict);
  EXPECT_EQ(Verdict::kVerifiedBot,
            Classify(false, "bot-key", &from_dir, single).verdict);
}

// The per-signer counter key can be joined to a registry name (by the entry's
// key spec, as ForEach reports it) only when that name was applied.
TEST_F(KeySourceTest, CounterKeyJoinsANameOnlyWhenApplied) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  ParseVerifiedBotMap(
      StrCat("bot-key@file=FileBot,other=OtherBot,", tp1_, "=ThumbBot"),
      sources, &registry, nullptr);
  std::map<GoogleString, GoogleString> names;  // key spec -> name
  registry.ForEach([&names](StringPiece spec, StringPiece name) {
    names[GoogleString(spec.data(), spec.size())] =
        GoogleString(name.data(), name.size());
  });
  ASSERT_EQ(3u, names.size());
  EXPECT_EQ("FileBot", names["bot-key@file"]);
  EXPECT_EQ("OtherBot", names["other"]);
  EXPECT_EQ("ThumbBot", names[tp1_]);

  SourceProvider provider;
  provider.Add("bot-key", pub2_, kDirSource);   // the directory's bot-key
  provider.Add("other", pub2_, kDirSource);     // kid entry, two sources
  provider.Add("unlisted", pub2_, kDirSource);  // not in the registry
  provider.Add(tp1_, pub_, kDirSource);         // the thumbprint's own key

  VerifyResult r = Classify(true, "bot-key", &provider, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict);
  EXPECT_EQ(0u, names.count(r.counter_key)) << r.counter_key;
  r = Classify(true, "other", &provider, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict);
  EXPECT_EQ(0u, names.count(r.counter_key)) << r.counter_key;
  r = Classify(true, "unlisted", &provider, registry);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict);
  EXPECT_EQ("unlisted", r.counter_key);  // unchanged for unregistered signers
  r = Classify(false, tp1_, &provider, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict);
  EXPECT_EQ("ThumbBot", names[r.counter_key]);

  SourceProvider file_provider;
  file_provider.Add("bot-key", pub_, kKeySourceFile);
  r = Classify(false, "bot-key", &file_provider, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict);
  EXPECT_EQ("FileBot", names[r.counter_key]);
}

// The map syntax: keyid[@source]=name, the qualifier being the text after the
// LAST "@" and only when it names a configured source.
TEST(VerifiedBotMapTest, ParsesQualifiedAndUnqualifiedEntries) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  // Space, tab, CR and LF are trimmed around entries and their parts.
  ParseVerifiedBotMap(
      " plain=One , q@file=Two,\tmail@elsewhere.example =\r\n Three\n,"
      "a@crawler.example@crawler.example=Four,@file=Skipped,=Skipped,"
      "novalue,noname=, ,,kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k=Five",
      sources, &registry, &diag);
  EXPECT_EQ(2u, registry.key_source_count());

  GoogleString name, spec;
  EXPECT_TRUE(registry.Lookup("plain", &name));
  EXPECT_EQ("One", name);
  EXPECT_TRUE(registry.LookupForSource("q", "FILE", &name, &spec));
  EXPECT_EQ("Two", name);
  EXPECT_EQ("q@file", spec);
  EXPECT_FALSE(registry.Lookup("q", &name));
  EXPECT_FALSE(registry.LookupForSource("q", kDirSource, &name, &spec));
  // "elsewhere.example" is not a configured source: the whole text is a keyid.
  EXPECT_TRUE(registry.Lookup("mail@elsewhere.example", &name));
  EXPECT_EQ("Three", name);
  EXPECT_FALSE(
      registry.LookupForSource("mail", "elsewhere.example", &name, &spec));
  // A keyid that itself ends in "@<source>" is qualified by repeating it.
  EXPECT_TRUE(
      registry.LookupForSource("a@crawler.example", kDirSource, &name, &spec));
  EXPECT_EQ("Four", name);
  EXPECT_FALSE(registry.Lookup("@file", &name));
  EXPECT_FALSE(registry.Lookup("", &name));
  EXPECT_FALSE(registry.Lookup("novalue", &name));
  EXPECT_FALSE(registry.Lookup("noname", &name));
  EXPECT_TRUE(
      registry.Lookup("kPrK_qmxVWaYVA9wwBF6Iuo3vVzz7TxHCTwXBygrS4k", &name));
  // With two sources a qualified entry is not also a keyid as written.
  EXPECT_FALSE(registry.Lookup("q@file", &name));

  EXPECT_TRUE(registry.HasKeyid("plain"));
  EXPECT_TRUE(registry.HasKeyid("q"));
  EXPECT_TRUE(registry.HasKeyid("a@crawler.example"));
  EXPECT_FALSE(registry.HasKeyid("a"));
  EXPECT_FALSE(registry.HasKeyid("nobody"));
  EXPECT_TRUE(registry.IsQualifiedKeySpec("q@file"));
  EXPECT_TRUE(registry.IsQualifiedKeySpec("q@FILE"));
  EXPECT_FALSE(registry.IsQualifiedKeySpec("q@crawler.example"));
  EXPECT_FALSE(registry.IsQualifiedKeySpec("plain"));
  EXPECT_FALSE(registry.IsQualifiedKeySpec("mail@elsewhere.example"));

  // Reported at configuration load.
  EXPECT_EQ((std::vector<GoogleString>{"@file=Skipped", "=Skipped", "novalue",
                                       "noname="}),
            diag.malformed);
  EXPECT_EQ((std::vector<GoogleString>{"plain", "mail@elsewhere.example"}),
            diag.needs_source);
  EXPECT_EQ((std::vector<GoogleString>{"q@file",
                                       "a@crawler.example@crawler.example"}),
            diag.read_as_qualified);
  EXPECT_TRUE(diag.file_suffix_without_file.empty());
}

// One key source: nothing needs a source, and an entry whose text ends in
// "@<that source>" works both ways -- as the keyid before the "@" from that
// source, and as a keyid written exactly like the entry.
TEST_F(KeySourceTest, OneSourceKeepsKeyidsThatEndInTheSourceName) {
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  ParseVerifiedBotMap("plain=One,q@file=Two,q@other=Three", {kKeySourceFile},
                      &registry, &diag);
  EXPECT_TRUE(diag.needs_source.empty());
  EXPECT_TRUE(diag.read_as_qualified.empty());
  EXPECT_TRUE(diag.malformed.empty());
  EXPECT_EQ(1u, registry.key_source_count());
  GoogleString name, spec;
  EXPECT_TRUE(registry.Lookup("plain", &name));
  EXPECT_TRUE(registry.LookupForSource("q", "file", &name, &spec));
  EXPECT_TRUE(registry.Lookup("q@file", &name));
  EXPECT_EQ("Two", name);
  EXPECT_TRUE(registry.Lookup("q@other", &name));  // not a configured source

  SourceProvider file;
  file.Add("q@file", pub_, kKeySourceFile);
  file.Add("q", pub_, kKeySourceFile);
  file.Add("q@other", pub_, kKeySourceFile);
  VerifyResult r = Classify(false, "q@file", &file, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("Two", r.bot_name);
  r = Classify(false, "q", &file, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("Two", r.bot_name);
  r = Classify(false, "q@other", &file, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("Three", r.bot_name);
}

// An entry that ends in "@file" while no local key file is configured is a
// keyid as written, and is reported.
TEST(VerifiedBotMapTest, FileSuffixWithoutAKeyFileIsReported) {
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  ParseVerifiedBotMap("q@File=Two,r@crawler.example=Three", {kDirSource},
                      &registry, &diag);
  GoogleString name, spec;
  EXPECT_TRUE(registry.Lookup("q@File", &name));
  EXPECT_FALSE(registry.LookupForSource("q", "file", &name, &spec));
  EXPECT_EQ((std::vector<GoogleString>{"q@File"}),
            diag.file_suffix_without_file);
  EXPECT_TRUE(diag.needs_source.empty());
}

// A fetched directory whose host is literally "file" shares its source name
// with the local key file: "@file" then names neither, and nothing written
// with it is registered.
TEST(VerifiedBotMapTest, SharedSourceNameIsNotApplied) {
  const std::vector<GoogleString> sources = {kKeySourceFile, "File"};
  VerifiedBotRegistry registry;
  VerifiedBotMapDiagnostics diag;
  ParseVerifiedBotMap("q@file=Two,plain=One", sources, &registry, &diag);
  GoogleString name, spec;
  EXPECT_FALSE(registry.LookupForSource("q", "file", &name, &spec));
  EXPECT_FALSE(registry.Lookup("q@file", &name));
  EXPECT_FALSE(registry.HasKeyid("q"));
  EXPECT_TRUE(registry.Lookup("plain", &name));
  EXPECT_EQ((std::vector<GoogleString>{"q@file"}), diag.shared_source);
  EXPECT_TRUE(diag.read_as_qualified.empty());
}

// A signer whose keyid is spelled like a source-qualified entry, but which
// that entry does not name, is never counted under the entry's key spec.
TEST_F(KeySourceTest, CounterKeyNeverEqualsAnEntryThatDidNotNameTheKey) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  VerifiedBotRegistry registry;
  ParseVerifiedBotMap("probe@file=Probe", sources, &registry, nullptr);
  std::vector<GoogleString> specs;
  registry.ForEach([&specs](StringPiece spec, StringPiece /*name*/) {
    specs.push_back(GoogleString(spec.data(), spec.size()));
  });
  ASSERT_EQ((std::vector<GoogleString>{"probe@file"}), specs);

  // The entry's own key: counted under the entry.
  SourceProvider file;
  file.Add("probe", pub_, kKeySourceFile);
  VerifyResult r = Classify(false, "probe", &file, registry);
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("probe@file", r.counter_key);

  // A key whose keyid is the text "probe@file", from either source.
  for (const char* source : {kDirSource, kKeySourceFile}) {
    SourceProvider other;
    other.Add("probe@file", pub2_, source);
    other.Add("probe@FILE", pub2_, source);
    for (const char* keyid : {"probe@file", "probe@FILE"}) {
      r = Classify(true, keyid, &other, registry);
      EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
      EXPECT_EQ("", r.bot_name);
      EXPECT_EQ(StrCat(source, "\n", keyid), r.counter_key);
      for (const GoogleString& spec : specs) {
        EXPECT_NE(spec, r.counter_key);
      }
    }
  }
}

// The same key in the local file and in the fetched directory, under the
// same keyid: the key belongs to both sources, so an entry (or pin) that
// names either source applies, whichever source answered the lookup.
TEST_F(KeySourceTest, SameKeyInBothSourcesBelongsToBoth) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  StaticKeyDirectory file(Jwks(Jwk("bot-key", pub_)));
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", kDirSource,
                        StrCat("{\"keys\":[", Jwk("bot-key", pub_), ",",
                               Jwk("other", pub2_), "]}"),
                        now_, 3600);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  LocalFirstKeyDirectoryProvider provider(&file, &fetched);

  for (const char* map :
       {"bot-key@crawler.example=ExampleBot", "bot-key@file=ExampleBot"}) {
    VerifiedBotRegistry registry;
    ParseVerifiedBotMap(map, sources, &registry, nullptr);
    RequestView req;
    GoogleString si, s;
    Sign(false, "bot-key", &req, &si, &s);
    req.directory_host = kDirSource;
    VerifyResult r = VerifyAndClassify(req, &provider, registry, now_);
    EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << map << " " << r.reason;
    EXPECT_EQ("ExampleBot", r.bot_name) << map;
    EXPECT_EQ(kKeySourceFile, r.key_source);  // the file answered
  }

  // A different key under that keyid in the directory is not the same key:
  // only the file's entry applies to the file's key.
  LRUCache cache2(1 << 16);
  WarmKeyDirectoryCache(&cache2, "wba", kDirSource, Jwks(Jwk("bot-key", pub2_)),
                        now_, 3600);
  CachedKeyDirectoryProvider fetched2(nullptr, &cache2, "wba",
                                      /*read_through=*/false);
  LocalFirstKeyDirectoryProvider provider2(&file, &fetched2);
  VerifiedBotRegistry registry;
  ParseVerifiedBotMap("bot-key@crawler.example=ExampleBot", sources, &registry,
                      nullptr);
  RequestView req;
  GoogleString si, s;
  Sign(false, "bot-key", &req, &si, &s);
  req.directory_host = kDirSource;
  VerifyResult r = VerifyAndClassify(req, &provider2, registry, now_);
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);
}

// The local key file layered over a fetched directory, end to end: the file's
// key is the key for a keyid the file names, and a name is applied only to
// the key its entry is bound to.
TEST_F(KeySourceTest, FileKeyTakesPrecedenceForItsKid) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  // File: key 1 as "bot-key". Directory: key 2 under the same kid, and under
  // "dir-only".
  StaticKeyDirectory file(Jwks(Jwk("bot-key", pub_)));
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", kDirSource,
                        StrCat("{\"keys\":[", Jwk("bot-key", pub2_), ",",
                               Jwk("dir-only", pub2_), "]}"),
                        now_, 3600);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  LocalFirstKeyDirectoryProvider provider(&file, &fetched);

  VerifiedBotRegistry registry;
  ParseVerifiedBotMap("bot-key@file=ExampleBot,dir-only=DirBot", sources,
                      &registry, nullptr);

  auto classify = [&](bool second, StringPiece keyid) {
    RequestView req;
    GoogleString si, s;
    Sign(second, keyid, &req, &si, &s);
    req.directory_host = kDirSource;
    return VerifyAndClassify(req, &provider, registry, now_);
  };

  // Signed with the file's key: verified with it and named.
  VerifyResult r = classify(false, "bot-key");
  EXPECT_EQ(Verdict::kVerifiedBot, r.verdict) << r.reason;
  EXPECT_EQ("ExampleBot", r.bot_name);
  EXPECT_EQ(kKeySourceFile, r.key_source);
  // The same kid signed with the directory's key: the kid is checked against
  // the file's key.
  r = classify(true, "bot-key");
  EXPECT_EQ(Verdict::kUnknown, r.verdict) << r.reason;
  EXPECT_EQ("", r.bot_name);
  // The directory's own kid verifies from the directory; its kid entry names
  // no source, so it stays a signed agent.
  r = classify(true, "dir-only");
  EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << r.reason;
  EXPECT_EQ(kDirSource, r.key_source);
  EXPECT_EQ("", r.bot_name);
}

// A local file holding a single key without a kid answers any keyid, but only
// after the fetched directory: while the directory's entry is live its key is
// used, and once that entry has lapsed the file's key verifies the keyid as a
// signed agent: the name stays bound to the directory's key.
TEST_F(KeySourceTest, SingleKeyFileAnswersAfterTheDirectory) {
  const std::vector<GoogleString> sources = {kKeySourceFile, kDirSource};
  StaticKeyDirectory file(Jwk("", pub2_));  // single JWK, no kid
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", kDirSource, Jwks(Jwk("bot-key", pub_)),
                        now_, kTtlMinSec);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  LocalFirstKeyDirectoryProvider provider(&file, &fetched);

  for (const char* map :
       {"bot-key@crawler.example=ExampleBot", "bot-key=ExampleBot"}) {
    VerifiedBotRegistry registry;
    ParseVerifiedBotMap(map, sources, &registry, nullptr);
    const bool qualified = strchr(map, '@') != nullptr;
    auto classify = [&](bool second, int64_t now) {
      RequestView req;
      GoogleString si, s;
      now_ = now;
      Sign(second, "bot-key", &req, &si, &s);
      req.directory_host = kDirSource;
      return VerifyAndClassify(req, &provider, registry, now);
    };
    const int64_t live = 1700000000;
    const int64_t lapsed = live + kTtlMinSec + 1;

    // Live entry: the directory's key is the key for "bot-key".
    VerifyResult r = classify(false, live);
    EXPECT_EQ(qualified ? Verdict::kVerifiedBot : Verdict::kSignedAgent,
              r.verdict)
        << map << " " << r.reason;
    EXPECT_EQ(kDirSource, r.key_source);
    r = classify(true, live);  // signed with the file's key
    EXPECT_EQ(Verdict::kUnknown, r.verdict) << map << " " << r.reason;

    // Lapsed entry: the file's single key answers, as a signed agent.
    r = classify(true, lapsed);
    EXPECT_EQ(Verdict::kSignedAgent, r.verdict) << map << " " << r.reason;
    EXPECT_EQ(kKeySourceFile, r.key_source);
    EXPECT_EQ("", r.bot_name);
    r = classify(false, lapsed);  // the directory's entry has lapsed
    EXPECT_EQ(Verdict::kUnknown, r.verdict) << map << " " << r.reason;
    now_ = live;
  }
}

// VerdictToken stability (used by the nginx variable surface).
TEST(ClassifierTest, VerdictTokens) {
  EXPECT_STREQ("human", VerdictToken(Verdict::kHuman));
  EXPECT_STREQ("signed-agent", VerdictToken(Verdict::kSignedAgent));
  EXPECT_STREQ("verified-bot", VerdictToken(Verdict::kVerifiedBot));
  EXPECT_STREQ("unknown", VerdictToken(Verdict::kUnknown));
}

// RFC 9421 Appendix B.2.6, byte for byte: the signature base built from the
// Appendix B.2 test request and the published Signature-Input is the one the
// RFC prints, and the published signature verifies over it with the
// Appendix B.1.4 test-key-ed25519. (VerifyAndClassify selects only
// web-bot-auth-tagged signatures, and this one carries no tag; the
// conformance vectors re-sign the same request with the tag.)
TEST(Rfc9421ExampleTest, AppendixB26Ed25519Verifies) {
  BaseRequestView req;
  req.method = "POST";
  req.authority = "example.com";
  req.path = "/foo";
  req.fields.push_back({"date", "Tue, 20 Apr 2021 02:07:55 GMT"});
  req.fields.push_back({"content-type", "application/json"});
  req.fields.push_back({"content-length", "18"});
  const std::vector<GoogleString> covered = {"date",         "@method",
                                             "@path",        "@authority",
                                             "content-type", "content-length"};
  const char kParams[] =
      "(\"date\" \"@method\" \"@path\" \"@authority\" \"content-type\" "
      "\"content-length\");created=1618884473;keyid=\"test-key-ed25519\"";
  GoogleString base;
  ASSERT_TRUE(BuildSignatureBase(req, covered, kParams, &base));
  EXPECT_EQ(StrCat("\"date\": Tue, 20 Apr 2021 02:07:55 GMT\n"
                   "\"@method\": POST\n"
                   "\"@path\": /foo\n"
                   "\"@authority\": example.com\n"
                   "\"content-type\": application/json\n"
                   "\"content-length\": 18\n"
                   "\"@signature-params\": ",
                   kParams),
            base);

  GoogleString public_key, signature;
  ASSERT_TRUE(Base64UrlDecode("JrQLj5P_89iXES9-vFgrIy29clF9CC_oPPsw3c5D0bs",
                              &public_key));
  ASSERT_TRUE(Base64Decode(
      "wqcAqbmYJ2ji2glfAMaRy4gruYYnx2nEFN2HN6jrnDnQCK1u02Gb04v9EDgwUPiu4A0w6"
      "vuQv5lIp5WPpBKRCw==",
      &signature));
  ASSERT_EQ(32u, public_key.size());
  ASSERT_EQ(64u, signature.size());
  const auto verify = [&](const GoogleString& message) {
    return ed25519_verify(
        reinterpret_cast<const unsigned char*>(signature.data()),
        reinterpret_cast<const unsigned char*>(message.data()), message.size(),
        reinterpret_cast<const unsigned char*>(public_key.data()));
  };
  EXPECT_EQ(1, verify(base));
  GoogleString altered = base;
  altered[altered.find("POST")] = 'G';
  EXPECT_EQ(0, verify(altered));
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

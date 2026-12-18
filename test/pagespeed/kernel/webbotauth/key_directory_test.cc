// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// Hermetic unit tests for the key-directory cache layer: WarmKeyDirectoryCache
// (whole-directory population), CachedKeyDirectoryProvider read-through vs
// cache-only (the non-blocking request path), ChainedKeyDirectoryProvider, and
// ExtractAllEd25519Keys. No network, no nginx, no threads -- a real in-memory
// blocking LRUCache and explicit unix-second clocks.

#include "pagespeed/kernel/webbotauth/key_directory.h"

#include <atomic>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/cache/lru_cache.h"
#include "pagespeed/kernel/webbotauth/base64.h"
#include "pagespeed/kernel/webbotauth/jwks.h"
#include "pagespeed/kernel/webbotauth/static_key_directory.h"

namespace net_instaweb {
namespace webbotauth {
namespace {

// base64url (no pad) of 32 bytes. kX -> all-zero; kX2 -> first byte 0x04 (a
// distinct, valid 32-byte key; the trailing char stays 'A' so the 2-byte tail
// stays well-formed). See static_key_directory_test.cc for the same trick.
const char kX[] = "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";
const char kX2[] = "BAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

GoogleString TwoKeyDoc() {
  return StrCat("{\"keys\":[",
                "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\",\"x\":\"",
                kX, "\"},",
                "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k2\",\"x\":\"",
                kX2, "\"}]}");
}

// JWKS array with exactly one keyed entry "only".
GoogleString OneKeyDoc() {
  return StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"only\",\"x\":"
      "\"",
      kX, "\"}]}");
}

GoogleString Raw(const char* x) {
  GoogleString out;
  EXPECT_TRUE(Base64UrlDecode(x, &out));
  return out;
}

// A KeyDirectoryProvider that records how many times it was consulted, so a
// cache-only read can be proven to NOT fall through to it.
class CountingProvider : public KeyDirectoryProvider {
 public:
  explicit CountingProvider(const KeyLookupResult& result) : result_(result) {}
  KeyLookupResult GetKey(StringPiece, StringPiece, int64_t) override {
    ++calls_;
    return result_;
  }
  int calls() const { return calls_; }

 private:
  KeyLookupResult result_;
  int calls_ = 0;
};

// ---- ExtractAllEd25519Keys -------------------------------------------------

TEST(ExtractAllEd25519KeysTest, EnumeratesEveryThumbprintThenEveryKid) {
  std::vector<std::pair<GoogleString, GoogleString> > out;
  EXPECT_EQ(4u, ExtractAllEd25519Keys(TwoKeyDoc(), &out));
  ASSERT_EQ(4u, out.size());
  EXPECT_EQ(Ed25519JwkThumbprint(kX), out[0].first);
  EXPECT_EQ(Raw(kX), out[0].second);
  EXPECT_EQ(Ed25519JwkThumbprint(kX2), out[1].first);
  EXPECT_EQ(Raw(kX2), out[1].second);
  EXPECT_EQ("k1", out[2].first);
  EXPECT_EQ(Raw(kX), out[2].second);
  EXPECT_EQ("k2", out[3].first);
  EXPECT_EQ(Raw(kX2), out[3].second);
}

TEST(ExtractAllEd25519KeysTest, KidlessArrayEntryIsKeyedByThumbprint) {
  GoogleString doc =
      StrCat("{\"keys\":[", "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX,
             "\"},",  // no kid
             "{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k2\",\"x\":\"",
             kX2, "\"}]}");
  std::vector<std::pair<GoogleString, GoogleString> > out;
  EXPECT_EQ(3u, ExtractAllEd25519Keys(doc, &out));
  ASSERT_EQ(3u, out.size());
  EXPECT_EQ(Ed25519JwkThumbprint(kX), out[0].first);
  EXPECT_EQ(Raw(kX), out[0].second);
  EXPECT_EQ(Ed25519JwkThumbprint(kX2), out[1].first);
  EXPECT_EQ("k2", out[2].first);
}

TEST(ExtractAllEd25519KeysTest, SingleJwkWithKidIsEnumerated) {
  GoogleString doc =
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"solo\",\"x\":\"",
             kX, "\"}");
  std::vector<std::pair<GoogleString, GoogleString> > out;
  EXPECT_EQ(2u, ExtractAllEd25519Keys(doc, &out));
  ASSERT_EQ(2u, out.size());
  EXPECT_EQ(Ed25519JwkThumbprint(kX), out[0].first);
  EXPECT_EQ("solo", out[1].first);
}

// A kid-less single JWK is cached under its thumbprint only: the warmed cache
// never treats it as a wildcard for an arbitrary keyid.
TEST(ExtractAllEd25519KeysTest, KidlessSingleJwkIsKeyedByThumbprintOnly) {
  GoogleString doc =
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX, "\"}");
  std::vector<std::pair<GoogleString, GoogleString> > out;
  EXPECT_EQ(1u, ExtractAllEd25519Keys(doc, &out));
  ASSERT_EQ(1u, out.size());
  EXPECT_EQ(Ed25519JwkThumbprint(kX), out[0].first);
}

TEST(ExtractAllEd25519KeysTest, MalformedAndEmptyYieldNothing) {
  std::vector<std::pair<GoogleString, GoogleString> > out;
  EXPECT_EQ(0u, ExtractAllEd25519Keys("not json", &out));
  EXPECT_EQ(0u, ExtractAllEd25519Keys("{\"keys\":[]}", &out));
  EXPECT_EQ(0u, ExtractAllEd25519Keys("", &out));
  EXPECT_TRUE(out.empty());
}

// ---- WarmKeyDirectoryCache + cache-only request path -----------------------

TEST(WarmKeyDirectoryCacheTest, PopulatesEveryKidAndRequestPathResolves) {
  LRUCache cache(1 << 16);
  ASSERT_TRUE(cache.IsBlocking());
  const int64_t now = 1000;
  std::set<GoogleString> written;
  EXPECT_EQ(2, WarmKeyDirectoryCache(&cache, "wba", "keys.example.com",
                                     TwoKeyDoc(), now, 3600, &written));
  EXPECT_EQ((std::set<GoogleString>{"k1", "k2", Ed25519JwkThumbprint(kX),
                                    Ed25519JwkThumbprint(kX2)}),
            written);

  // Cache-only request path: inner must NEVER be consulted.
  CountingProvider trap(KeyLookupResult::Error());
  CachedKeyDirectoryProvider cache_only(&trap, &cache, "wba",
                                        /*read_through=*/false);

  KeyLookupResult k1 = cache_only.GetKey("keys.example.com", "k1", now);
  EXPECT_EQ(KeyLookupResult::kFound, k1.status);
  EXPECT_EQ(Raw(kX), k1.raw_key_32);
  KeyLookupResult k2 = cache_only.GetKey("keys.example.com", "k2", now);
  EXPECT_EQ(KeyLookupResult::kFound, k2.status);
  EXPECT_EQ(Raw(kX2), k2.raw_key_32);
  KeyLookupResult t1 =
      cache_only.GetKey("keys.example.com", Ed25519JwkThumbprint(kX), now);
  EXPECT_EQ(KeyLookupResult::kFound, t1.status);
  EXPECT_EQ(Raw(kX), t1.raw_key_32);
  EXPECT_EQ(0, trap.calls());  // resolved purely from cache, zero fetch
}

// A warmed directory whose two keys carry no `kid`: each resolves cache-only
// by its RFC 7638 thumbprint, and an unknown keyid still misses (fail-closed).
TEST(WarmKeyDirectoryCacheTest, KidlessKeysResolveByThumbprint) {
  LRUCache cache(1 << 16);
  const int64_t now = 1000;
  const GoogleString doc =
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX,
             "\"},{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX2, "\"}]}");
  EXPECT_EQ(2, WarmKeyDirectoryCache(&cache, "wba", "h", doc, now, 3600));
  CountingProvider trap(KeyLookupResult::Error());
  CachedKeyDirectoryProvider cache_only(&trap, &cache, "wba",
                                        /*read_through=*/false);
  KeyLookupResult r1 = cache_only.GetKey("h", Ed25519JwkThumbprint(kX), now);
  EXPECT_EQ(KeyLookupResult::kFound, r1.status);
  EXPECT_EQ(Raw(kX), r1.raw_key_32);
  KeyLookupResult r2 = cache_only.GetKey("h", Ed25519JwkThumbprint(kX2), now);
  EXPECT_EQ(KeyLookupResult::kFound, r2.status);
  EXPECT_EQ(Raw(kX2), r2.raw_key_32);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            cache_only.GetKey("h", "some-unknown-kid", now).status);
  EXPECT_EQ(0, trap.calls());
}

TEST(WarmKeyDirectoryCacheTest, CacheOnlyMissFailsClosedWithoutInner) {
  LRUCache cache(1 << 16);
  CountingProvider trap(KeyLookupResult::Found("x"));
  CachedKeyDirectoryProvider cache_only(&trap, &cache, "wba",
                                        /*read_through=*/false);

  // Cold cache: unknown host/kid -> kNotFound, never calls inner.
  KeyLookupResult r = cache_only.GetKey("keys.example.com", "k1", 1000);
  EXPECT_EQ(KeyLookupResult::kNotFound, r.status);
  EXPECT_EQ(0, trap.calls());
}

TEST(WarmKeyDirectoryCacheTest, CacheOnlyExpiresStrictly) {
  LRUCache cache(1 << 16);
  const int64_t now = 1000;
  // ttl below the floor clamps to kTtlMinSec (300s).
  EXPECT_EQ(1, WarmKeyDirectoryCache(&cache, "wba", "h", OneKeyDoc(), now, 10));
  CachedKeyDirectoryProvider cache_only(nullptr, &cache, "wba",
                                        /*read_through=*/false);

  EXPECT_EQ(KeyLookupResult::kFound,
            cache_only.GetKey("h", "only", now + 299).status);
  // At/after the (clamped 300s) expiry -> fail closed.
  EXPECT_EQ(KeyLookupResult::kNotFound,
            cache_only.GetKey("h", "only", now + 300).status);
}

// Distinct realms never share a cache entry, even for the same host+kid -- the
// guard against A1 (web-bot-auth) <-> A3 (RSL-CAP) cross-feature key confusion.
TEST(WarmKeyDirectoryCacheTest, RealmsAreIsolated) {
  LRUCache cache(1 << 16);
  const int64_t now = 1000;
  EXPECT_EQ(1, WarmKeyDirectoryCache(&cache, "wba", "shared.example.com",
                                     OneKeyDoc(), now, 3600));

  CachedKeyDirectoryProvider wba_reader(nullptr, &cache, "wba",
                                        /*read_through=*/false);
  CachedKeyDirectoryProvider rsl_reader(nullptr, &cache, "rsl",
                                        /*read_through=*/false);
  EXPECT_EQ(KeyLookupResult::kFound,
            wba_reader.GetKey("shared.example.com", "only", now).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            rsl_reader.GetKey("shared.example.com", "only", now).status);
}

// ---- read-through (the background warm path) --------------------------------

TEST(CachedKeyDirectoryProviderTest, ReadThroughStoresAndServesPositive) {
  LRUCache cache(1 << 16);
  CountingProvider inner(KeyLookupResult::Found(Raw(kX)));
  CachedKeyDirectoryProvider rt(&inner, &cache, "wba", /*read_through=*/true);

  EXPECT_EQ(KeyLookupResult::kFound, rt.GetKey("h", "k", 1000).status);
  EXPECT_EQ(1, inner.calls());
  // Second call within TTL served from cache; inner not consulted again.
  EXPECT_EQ(KeyLookupResult::kFound, rt.GetKey("h", "k", 1001).status);
  EXPECT_EQ(1, inner.calls());
}

TEST(CachedKeyDirectoryProviderTest, ReadThroughNegativeCacheSuppressesStorms) {
  LRUCache cache(1 << 16);
  CountingProvider inner(KeyLookupResult::NotFound());
  CachedKeyDirectoryProvider rt(&inner, &cache, "wba", /*read_through=*/true);

  EXPECT_EQ(KeyLookupResult::kNotFound, rt.GetKey("h", "k", 1000).status);
  EXPECT_EQ(1, inner.calls());
  // Within the negative TTL the inner is not re-consulted.
  EXPECT_EQ(KeyLookupResult::kNotFound, rt.GetKey("h", "k", 1010).status);
  EXPECT_EQ(1, inner.calls());
}

// ---- ChainedKeyDirectoryProvider -------------------------------------------

TEST(ChainedKeyDirectoryProviderTest, RemoteCacheWinsOverLocalFallback) {
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "h", TwoKeyDoc(), 1000, 3600);  // k1->kX
  CachedKeyDirectoryProvider remote(nullptr, &cache, "wba",
                                    /*read_through=*/false);
  // Local file maps k1 to a DIFFERENT key (kX2) -- remote-first must win.
  StaticKeyDirectory local(
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\","
             "\"x\":\"",
             kX2, "\"}]}"));

  std::vector<KeyDirectoryProvider*> chain;
  chain.push_back(&remote);
  chain.push_back(&local);
  ChainedKeyDirectoryProvider provider(chain);

  KeyLookupResult r = provider.GetKey("h", "k1", 1000);
  EXPECT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX), r.raw_key_32);  // the warm-fetched (remote) key
}

TEST(ChainedKeyDirectoryProviderTest, FallsBackToLocalWhenCacheCold) {
  LRUCache cache(1 << 16);  // empty
  CachedKeyDirectoryProvider remote(nullptr, &cache, "wba",
                                    /*read_through=*/false);
  StaticKeyDirectory local(
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\","
             "\"x\":\"",
             kX2, "\"}]}"));
  std::vector<KeyDirectoryProvider*> chain;
  chain.push_back(&remote);
  chain.push_back(&local);
  ChainedKeyDirectoryProvider provider(chain);

  KeyLookupResult r = provider.GetKey("h", "k1", 1000);
  EXPECT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);  // from the local file
}

TEST(ChainedKeyDirectoryProviderTest, UnknownKidIsNotFoundAndEmptyChainErrors) {
  StaticKeyDirectory local(
      StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"k1\","
             "\"x\":\"",
             kX, "\"}]}"));
  std::vector<KeyDirectoryProvider*> one;
  one.push_back(&local);
  ChainedKeyDirectoryProvider provider(one);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            provider.GetKey("h", "unknown", 1000).status);

  ChainedKeyDirectoryProvider empty((std::vector<KeyDirectoryProvider*>()));
  EXPECT_EQ(KeyLookupResult::kError, empty.GetKey("h", "k1", 1000).status);
}

// ---- Key sources -----------------------------------------------------------

// Every found key names the source it came from: the local file is "file", a
// warmed directory is its directory host.
TEST(KeySourceTest, ProvidersNameTheirSource) {
  StaticKeyDirectory local(OneKeyDoc());
  KeyLookupResult r = local.GetKey("ignored.example", "only", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  EXPECT_FALSE(r.wildcard);

  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "keys.example.com", TwoKeyDoc(), 1000,
                        3600);
  CachedKeyDirectoryProvider cache_only(nullptr, &cache, "wba",
                                        /*read_through=*/false);
  r = cache_only.GetKey("keys.example.com", "k1", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ("keys.example.com", r.source);
  EXPECT_FALSE(r.wildcard);

  // Read-through: a key the inner provider found without naming a source is
  // attributed to the host it was looked up under.
  LRUCache cache2(1 << 16);
  CountingProvider inner(KeyLookupResult::Found(Raw(kX)));
  CachedKeyDirectoryProvider read_through(&inner, &cache2, "wba");
  r = read_through.GetKey("keys.example.com", "k1", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ("keys.example.com", r.source);
}

// A single JWK without a kid answers any keyid, and says so; a keyid that is
// that key's thumbprint names it and is not a wildcard answer.
TEST(KeySourceTest, SingleKeyWithoutKidIsMarkedWildcard) {
  StaticKeyDirectory local(
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX, "\"}"));
  KeyLookupResult r = local.GetKey("h", "anything", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_TRUE(r.wildcard);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  r = local.GetKey("h", Ed25519JwkThumbprint(kX), 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_FALSE(r.wildcard);
}

TEST(KeySourceTest, SplitKeySourceQualifier) {
  const std::vector<GoogleString> sources = {"file", "keys.example.com"};
  StringPiece id, source;
  EXPECT_TRUE(SplitKeySourceQualifier("k1@file", sources, &id, &source));
  EXPECT_EQ("k1", id.as_string());
  EXPECT_EQ("file", source.as_string());
  EXPECT_TRUE(
      SplitKeySourceQualifier("k1@KEYS.example.com", sources, &id, &source));
  EXPECT_EQ("k1", id.as_string());
  EXPECT_EQ("KEYS.example.com", source.as_string());
  // The LAST "@" splits.
  EXPECT_TRUE(SplitKeySourceQualifier("a@file@file", sources, &id, &source));
  EXPECT_EQ("a@file", id.as_string());
  // Not a configured source, no "@", or nothing after it: not a qualifier.
  EXPECT_FALSE(
      SplitKeySourceQualifier("k1@other.example", sources, &id, &source));
  EXPECT_FALSE(SplitKeySourceQualifier("k1", sources, &id, &source));
  EXPECT_FALSE(SplitKeySourceQualifier("k1@", sources, &id, &source));
  EXPECT_FALSE(SplitKeySourceQualifier("k1@file", std::vector<GoogleString>(),
                                       &id, &source));
  // A bare qualifier splits with an empty identifier, for the caller to
  // reject.
  EXPECT_TRUE(SplitKeySourceQualifier("@file", sources, &id, &source));
  EXPECT_TRUE(id.empty());
}

// ---- LocalFirstKeyDirectoryProvider ----------------------------------------

GoogleString KidDoc(StringPiece kid, const char* x) {
  return StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"",
                kid, "\",\"x\":\"", x, "\"}]}");
}

// A keyid that names a key in the local file is answered from the local file,
// also when the fetched directory has that keyid.
TEST(LocalFirstKeyDirectoryProviderTest, LocalKidMatchIsAnsweredFirst) {
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "h", TwoKeyDoc(), 1000, 3600);  // k1->kX
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  StaticKeyDirectory local(KidDoc("k1", kX2));  // k1 -> a DIFFERENT key
  LocalFirstKeyDirectoryProvider provider(&local, &fetched);

  KeyLookupResult r = provider.GetKey("h", "k1", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);  // the local file's key
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);

  // A keyid only the fetched directory has comes from there.
  r = provider.GetKey("h", "k2", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_EQ("h", r.source);
}

// The same holds for a keyid that is the thumbprint of a local key: the local
// file answers it, also when the fetched directory holds that key too.
TEST(LocalFirstKeyDirectoryProviderTest, LocalThumbprintMatchIsAnsweredFirst) {
  const GoogleString tp = Ed25519JwkThumbprint(kX2);
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "h", KidDoc("fetched-kid", kX2), 1000,
                        3600);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  KeyLookupResult from_fetched = fetched.GetKey("h", tp, 1000);
  ASSERT_EQ(KeyLookupResult::kFound, from_fetched.status);
  EXPECT_EQ("h", from_fetched.source);
  StaticKeyDirectory local(KidDoc("local-kid", kX2));
  LocalFirstKeyDirectoryProvider provider(&local, &fetched);

  KeyLookupResult r = provider.GetKey("h", tp, 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
}

// The local file's single key without a kid answers any keyid, but only when
// the fetched directory does not have the keyid.
TEST(LocalFirstKeyDirectoryProviderTest,
     FetchedIsAnsweredBeforeLocalSingleKey) {
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "h", OneKeyDoc(), 1000,
                        3600);  // only->kX
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  StaticKeyDirectory local(
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX2, "\"}"));
  LocalFirstKeyDirectoryProvider provider(&local, &fetched);

  KeyLookupResult r = provider.GetKey("h", "only", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX), r.raw_key_32);  // the fetched directory's key
  EXPECT_EQ("h", r.source);
  EXPECT_FALSE(r.wildcard);

  // A keyid nothing names falls to the local single key, last.
  r = provider.GetKey("h", "something-else", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  EXPECT_TRUE(r.wildcard);

  // The single key's own thumbprint names it: local first, not a wildcard.
  r = provider.GetKey("h", Ed25519JwkThumbprint(kX2), 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_FALSE(r.wildcard);

  // Once the fetched entry has lapsed the local single key answers.
  r = provider.GetKey("h", "only", 1000 + 3600);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_TRUE(r.wildcard);
}

// The same key bytes under the keyid in both: the result lists the other
// source, whichever answered. Different bytes: it does not.
TEST(LocalFirstKeyDirectoryProviderTest, SameKeyInBothListsTheOtherSource) {
  LRUCache cache(1 << 16);
  WarmKeyDirectoryCache(&cache, "wba", "h", TwoKeyDoc(), 1000, 3600);
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);

  StaticKeyDirectory same(KidDoc("k1", kX));  // k1 -> kX in both
  LocalFirstKeyDirectoryProvider both(&same, &fetched);
  KeyLookupResult r = both.GetKey("h", "k1", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  EXPECT_EQ((std::vector<GoogleString>{"h"}), r.other_sources);

  StaticKeyDirectory different(KidDoc("k1", kX2));
  LocalFirstKeyDirectoryProvider differing(&different, &fetched);
  r = differing.GetKey("h", "k1", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  EXPECT_TRUE(r.other_sources.empty());

  // The local file's single key without a kid, the same key as the fetched
  // directory's k2: the directory answers and lists the file.
  StaticKeyDirectory single(
      StrCat("{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX2, "\"}"));
  LocalFirstKeyDirectoryProvider with_single(&single, &fetched);
  r = with_single.GetKey("h", "k2", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ("h", r.source);
  EXPECT_EQ((std::vector<GoogleString>{kKeySourceFile}), r.other_sources);
  r = with_single.GetKey("h", "k1", 1000);  // k1 -> kX, not the single key
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ("h", r.source);
  EXPECT_TRUE(r.other_sources.empty());
}

TEST(LocalFirstKeyDirectoryProviderTest, MissesAndAbsentProviders) {
  LRUCache cache(1 << 16);  // empty
  CachedKeyDirectoryProvider fetched(nullptr, &cache, "wba",
                                     /*read_through=*/false);
  StaticKeyDirectory local(KidDoc("k1", kX));

  LocalFirstKeyDirectoryProvider both(&local, &fetched);
  EXPECT_EQ(KeyLookupResult::kNotFound, both.GetKey("h", "nope", 1000).status);
  EXPECT_EQ(KeyLookupResult::kFound, both.GetKey("h", "k1", 1000).status);

  // Only a fetched directory configured.
  WarmKeyDirectoryCache(&cache, "wba", "h", KidDoc("k9", kX2), 1000, 3600);
  LocalFirstKeyDirectoryProvider fetched_only(nullptr, &fetched);
  KeyLookupResult r = fetched_only.GetKey("h", "k9", 1000);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ("h", r.source);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            fetched_only.GetKey("h", "k1", 1000).status);

  LocalFirstKeyDirectoryProvider local_only(&local, nullptr);
  EXPECT_EQ(KeyLookupResult::kFound, local_only.GetKey("h", "k1", 1000).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            local_only.GetKey("h", "k9", 1000).status);

  LocalFirstKeyDirectoryProvider neither(nullptr, nullptr);
  EXPECT_EQ(KeyLookupResult::kError, neither.GetKey("h", "k1", 1000).status);

  // Both errored -> kError; one error and one miss -> kNotFound.
  CountingProvider erroring(KeyLookupResult::Error());
  LocalFirstKeyDirectoryProvider errors(&erroring, &erroring);
  EXPECT_EQ(KeyLookupResult::kError, errors.GetKey("h", "k1", 1000).status);
  LocalFirstKeyDirectoryProvider mixed(&local, &erroring);
  EXPECT_EQ(KeyLookupResult::kNotFound, mixed.GetKey("h", "nope", 1000).status);
}

// ---- MultiSourceKeyDirectoryProvider --------------------------------------

// Two directories warmed into one cache, each under its own source name: a
// keyid of either resolves cache-only from the directory that has it, named
// by that directory, a kid-less key by its thumbprint, and nothing is fetched.
TEST(MultiSourceKeyDirectoryProviderTest, MergesWarmedDirectories) {
  LRUCache cache(1 << 16);
  const int64_t now = 1000;
  const GoogleString kid_a = StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":"
      "\"a1\",\"x\":\"",
      kX, "\"}]}");
  const GoogleString kidless_b = StrCat(
      "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"x\":\"", kX2, "\"}]}");
  EXPECT_EQ(1,
            WarmKeyDirectoryCache(&cache, "wba", "a.test", kid_a, now, 3600));
  EXPECT_EQ(
      1, WarmKeyDirectoryCache(&cache, "wba", "b.test", kidless_b, now, 3600));

  CountingProvider trap(KeyLookupResult::Error());
  CachedKeyDirectoryProvider cache_only(&trap, &cache, "wba",
                                        /*read_through=*/false);
  MultiSourceKeyDirectoryProvider merged(&cache_only, {"a.test", "b.test"});

  // The host the caller passes does not pick the directory.
  KeyLookupResult a = merged.GetKey("ignored", "a1", now);
  ASSERT_EQ(KeyLookupResult::kFound, a.status);
  EXPECT_EQ(Raw(kX), a.raw_key_32);
  EXPECT_EQ("a.test", a.source);
  EXPECT_TRUE(a.other_sources.empty());

  KeyLookupResult b = merged.GetKey("", Ed25519JwkThumbprint(kX2), now);
  ASSERT_EQ(KeyLookupResult::kFound, b.status);
  EXPECT_EQ(Raw(kX2), b.raw_key_32);
  EXPECT_EQ("b.test", b.source);

  EXPECT_EQ(KeyLookupResult::kNotFound,
            merged.GetKey("", "unknown", now).status);
  EXPECT_EQ(0, trap.calls());

  // No directories: fail closed.
  MultiSourceKeyDirectoryProvider none(&cache_only, {});
  EXPECT_EQ(KeyLookupResult::kError, none.GetKey("", "a1", now).status);
}

// The same key in two directories belongs to both; another key under the
// same keyid in a later directory is not used: the list order decides.
TEST(MultiSourceKeyDirectoryProviderTest, ListOrderAndSharedKeys) {
  LRUCache cache(1 << 16);
  const int64_t now = 1000;
  auto doc = [](const char* kid, const char* x) {
    return StrCat(
        "{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\","
        "\"kid\":\"",
        kid, "\",\"x\":\"", x, "\"}]}");
  };
  WarmKeyDirectoryCache(&cache, "wba", "a.test", doc("k", kX), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "b.test", doc("k", kX2), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "c.test", doc("k", kX), now, 3600);
  CachedKeyDirectoryProvider cache_only(nullptr, &cache, "wba",
                                        /*read_through=*/false);

  MultiSourceKeyDirectoryProvider abc(&cache_only,
                                      {"a.test", "b.test", "c.test"});
  KeyLookupResult r = abc.GetKey("", "k", now);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX), r.raw_key_32);
  EXPECT_EQ("a.test", r.source);
  EXPECT_EQ(std::vector<GoogleString>({"c.test"}), r.other_sources);

  MultiSourceKeyDirectoryProvider ba(&cache_only, {"b.test", "a.test"});
  r = ba.GetKey("", "k", now);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(Raw(kX2), r.raw_key_32);
  EXPECT_EQ("b.test", r.source);
  EXPECT_TRUE(r.other_sources.empty());

  // Layered under the local file, a fetched key that is also the file's
  // carries every directory that holds it.
  StaticKeyDirectory file_dir(doc("k", kX));
  LocalFirstKeyDirectoryProvider layered(&file_dir, &abc);
  r = layered.GetKey("", "k", now);
  ASSERT_EQ(KeyLookupResult::kFound, r.status);
  EXPECT_EQ(GoogleString(kKeySourceFile), r.source);
  EXPECT_EQ(std::vector<GoogleString>({"a.test", "c.test"}), r.other_sources);
}

// ---- KeyDirectoryIndex -----------------------------------------------------

// A blocking in-memory cache that counts its reads; safe across threads.
class CountingCache : public CacheInterface {
 public:
  CountingCache() : lru_(1 << 16) {}
  void Get(const GoogleString& key, Callback* callback) override {
    gets_.fetch_add(1);
    std::lock_guard<std::mutex> lock(mutex_);
    lru_.Get(key, callback);
  }
  void Put(const GoogleString& key, const SharedString& value) override {
    std::lock_guard<std::mutex> lock(mutex_);
    lru_.Put(key, value);
  }
  void Delete(const GoogleString& key) override {
    std::lock_guard<std::mutex> lock(mutex_);
    lru_.Delete(key);
  }
  GoogleString Name() const override { return "CountingCache"; }
  bool IsBlocking() const override { return true; }
  bool IsHealthy() const override { return true; }
  void ShutDown() override {}

  int gets() const { return gets_.load(); }
  void ResetGets() { gets_.store(0); }

 private:
  std::mutex mutex_;
  LRUCache lru_;
  std::atomic<int> gets_{0};
};

GoogleString KeyDoc(const char* kid, const char* x) {
  return StrCat("{\"keys\":[{\"kty\":\"OKP\",\"crv\":\"Ed25519\",\"kid\":\"",
                kid, "\",\"x\":\"", x, "\"}]}");
}

const char kX3[] = "CAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA";

TEST(KeyDirectoryManifestTest, RoundTripsAndRejectsDamage) {
  KeyDirectoryManifest manifest;
  manifest.fetched_at = 1000;
  manifest.expires_at = 4600;
  manifest.keys = {{"k1", Raw(kX)}, {GoogleString("a\nb:c", 5), Raw(kX2)}};
  const GoogleString blob = SerializeKeyDirectoryManifest(manifest);
  KeyDirectoryManifest parsed;
  ASSERT_TRUE(ParseKeyDirectoryManifest(blob, &parsed));
  EXPECT_EQ(1000, parsed.fetched_at);
  EXPECT_EQ(4600, parsed.expires_at);
  EXPECT_EQ(manifest.keys, parsed.keys);
  for (size_t cut = 0; cut < blob.size(); ++cut) {
    EXPECT_FALSE(ParseKeyDirectoryManifest(blob.substr(0, cut), &parsed))
        << cut;
  }
  EXPECT_FALSE(ParseKeyDirectoryManifest(StrCat(blob, "x"), &parsed));
  EXPECT_FALSE(
      ParseKeyDirectoryManifest(StrCat("m2", blob.substr(2)), &parsed));
  // A directory that publishes no keys any more writes an empty manifest:
  // its keys are gone at the next read. A document that does not parse
  // leaves the manifest as it was.
  CountingCache cache;
  WarmKeyDirectoryCache(&cache, "wba", "a.test", TwoKeyDoc(), 1000, 3600);
  KeyDirectoryIndex index(&cache, "wba", {"a.test"});
  index.Reread(1000);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "k1", 1000).status);
  EXPECT_EQ(0, WarmKeyDirectoryCache(&cache, "wba", "a.test", "not json", 1001,
                                     3600));
  index.Reread(1001);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "k1", 1001).status);
  // Whitespace inside a string is part of it: this names no "keys" member.
  WarmKeyDirectoryCache(&cache, "wba", "a.test", "{\"ke ys\":[]}", 1001, 3600);
  index.Reread(1001);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "k1", 1001).status);
  EXPECT_EQ(0, WarmKeyDirectoryCache(&cache, "wba", "a.test",
                                     " { \"keys\" : [ ] }\n", 1002, 3600));
  index.Reread(1002);
  EXPECT_EQ(KeyLookupResult::kNotFound, index.GetKey("", "k1", 1002).status);
}

// The cost of a lookup: an index lookup reads no cache entry, for a keyid
// no directory has as for one that resolves. The manifests are read once per
// source per kRereadSec, however many lookups there are.
TEST(KeyDirectoryIndexTest, LookupsReadNoCacheEntry) {
  CountingCache cache;
  const int64_t now = 1000;
  WarmKeyDirectoryCache(&cache, "wba", "a.test", TwoKeyDoc(), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "b.test", KeyDoc("b1", kX3), now, 3600);
  const std::vector<GoogleString> sources = {"a.test", "b.test"};

  // For comparison: the per-source cache read costs one read per source,
  // also for a keyid nobody has.
  CachedKeyDirectoryProvider cache_only(nullptr, &cache, "wba",
                                        /*read_through=*/false);
  MultiSourceKeyDirectoryProvider per_source(&cache_only, sources);
  cache.ResetGets();
  EXPECT_EQ(KeyLookupResult::kNotFound,
            per_source.GetKey("", "nope", now).status);
  EXPECT_EQ(2, cache.gets());

  KeyDirectoryIndex index(&cache, "wba", sources);
  cache.ResetGets();
  index.Reread(now);
  EXPECT_EQ(2, cache.gets());  // one manifest per source

  cache.ResetGets();
  for (int i = 0; i < 1000; ++i) {
    EXPECT_EQ(
        KeyLookupResult::kNotFound,
        index.GetKey("", StrCat("nope-", IntegerToString(i)), now).status);
  }
  EXPECT_EQ(0, cache.gets());
  KeyLookupResult k2 = index.GetKey("", "k2", now);
  ASSERT_EQ(KeyLookupResult::kFound, k2.status);
  EXPECT_EQ(Raw(kX2), k2.raw_key_32);
  EXPECT_EQ("a.test", k2.source);
  KeyLookupResult b1 = index.GetKey("", Ed25519JwkThumbprint(kX3), now);
  ASSERT_EQ(KeyLookupResult::kFound, b1.status);
  EXPECT_EQ("b.test", b1.source);
  EXPECT_EQ(0, cache.gets());

  // Due again: the first lookup reads the manifests, the rest read nothing.
  for (int i = 0; i < 100; ++i) {
    index.GetKey("", "nope", now + KeyDirectoryIndex::kRereadSec);
  }
  EXPECT_EQ(2, cache.gets());
}

// A changed manifest replaces the source's keys at the next read: a new
// key appears, a key the directory no longer lists disappears, and keys
// expire on their own lifetime. A manifest that went missing keeps what
// the source had.
TEST(KeyDirectoryIndexTest, FollowsManifestChanges) {
  CountingCache cache;
  const int64_t now = 1000;
  WarmKeyDirectoryCache(&cache, "wba", "a.test", KeyDoc("old", kX), now, 600);
  KeyDirectoryIndex index(&cache, "wba", {"a.test"});
  index.Reread(now);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "old", now).status);

  // The directory rotates. Until the index reads again, it answers as before.
  WarmKeyDirectoryCache(&cache, "wba", "a.test", KeyDoc("new", kX2), now + 1,
                        600);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "old", now + 1).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            index.GetKey("", "new", now + 1).status);
  const int64_t later = now + KeyDirectoryIndex::kRereadSec;
  KeyLookupResult rotated = index.GetKey("", "new", later);
  ASSERT_EQ(KeyLookupResult::kFound, rotated.status);
  EXPECT_EQ(Raw(kX2), rotated.raw_key_32);
  EXPECT_EQ(KeyLookupResult::kNotFound, index.GetKey("", "old", later).status);

  // The manifest is gone (evicted): the keys stay until they expire.
  cache.Delete(KeyDirectoryManifestCacheKey("wba", "a.test"));
  index.Reread(later + 1);
  EXPECT_EQ(KeyLookupResult::kFound, index.GetKey("", "new", later + 1).status);
  EXPECT_EQ(KeyLookupResult::kNotFound,
            index.GetKey("", "new", now + 1 + 600).status);
}

// Before the first manifest is read, nothing is found, as with a cold
// cache; with no source the result is an error, as for the per-source read.
TEST(KeyDirectoryIndexTest, ColdStart) {
  CountingCache cache;
  const int64_t now = 1000;
  KeyDirectoryIndex index(&cache, "wba", {"a.test"});
  EXPECT_EQ(KeyLookupResult::kNotFound, index.GetKey("", "k1", now).status);
  WarmKeyDirectoryCache(&cache, "wba", "a.test", TwoKeyDoc(), now, 3600);
  // Read at the first lookup above; the next read is due kRereadSec later.
  EXPECT_EQ(KeyLookupResult::kNotFound, index.GetKey("", "k1", now + 1).status);
  EXPECT_EQ(KeyLookupResult::kFound,
            index.GetKey("", "k1", now + KeyDirectoryIndex::kRereadSec).status);

  KeyDirectoryIndex none(&cache, "wba", {});
  EXPECT_EQ(KeyLookupResult::kError, none.GetKey("", "k1", now).status);
  KeyDirectoryIndex no_cache(nullptr, "wba", {"a.test"});
  EXPECT_EQ(KeyLookupResult::kNotFound, no_cache.GetKey("", "k1", now).status);
}

// The index answers exactly as the per-source read does: the first listed
// source that has the keyid answers, later ones with the same key bytes
// share it, a later one with other key bytes is not used, whatever order
// the directories were warmed in.
TEST(KeyDirectoryIndexTest, AnswersAsThePerSourceRead) {
  CountingCache cache;
  const int64_t now = 1000;
  WarmKeyDirectoryCache(&cache, "wba", "c.test", KeyDoc("k", kX), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "b.test", KeyDoc("k", kX2), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "a.test", KeyDoc("k", kX), now, 3600);
  WarmKeyDirectoryCache(&cache, "wba", "d.test", KeyDoc("d", kX3), now, 600);
  CachedKeyDirectoryProvider cache_only(nullptr, &cache, "wba",
                                        /*read_through=*/false);
  const std::vector<std::vector<GoogleString>> orders = {
      {"a.test", "b.test", "c.test"},
      {"b.test", "a.test"},
      {"c.test", "a.test", "d.test", "a.test"},
      {"d.test"},
      {"x.test"}};
  const std::vector<GoogleString> keyids = {"k",
                                            "d",
                                            "nope",
                                            Ed25519JwkThumbprint(kX),
                                            Ed25519JwkThumbprint(kX2),
                                            Ed25519JwkThumbprint(kX3)};
  for (const auto& sources : orders) {
    MultiSourceKeyDirectoryProvider per_source(&cache_only, sources);
    KeyDirectoryIndex index(&cache, "wba", sources);
    for (int64_t at : {now, now + 599, now + 600, now + 3600}) {
      index.Reread(at);
      for (const GoogleString& keyid : keyids) {
        const KeyLookupResult want = per_source.GetKey("", keyid, at);
        const KeyLookupResult got = index.GetKey("", keyid, at);
        SCOPED_TRACE(
            StrCat(sources[0], " ", keyid, " ", Integer64ToString(at)));
        EXPECT_EQ(want.status, got.status);
        EXPECT_EQ(want.raw_key_32, got.raw_key_32);
        EXPECT_EQ(want.source, got.source);
        EXPECT_EQ(want.other_sources, got.other_sources);
      }
    }
  }
}

// Lookups on several threads while the manifests change and the index is
// read again: each lookup sees one whole snapshot, so "k" is always one of
// the keys some manifest gave it, from the source that listed it.
TEST(KeyDirectoryIndexTest, LookupsWhileTheIndexIsReplaced) {
  CountingCache cache;
  const int64_t start = 1000;
  WarmKeyDirectoryCache(&cache, "wba", "a.test", KeyDoc("k", kX), start, 3600);
  KeyDirectoryIndex index(&cache, "wba", {"a.test"});
  index.Reread(start);
  std::atomic<bool> running{true};
  std::atomic<int64_t> clock{start};
  std::atomic<int> bad{0};
  std::atomic<int> found{0};
  const GoogleString key1 = Raw(kX);
  const GoogleString key2 = Raw(kX2);
  std::vector<std::thread> readers;
  readers.reserve(4);
  for (int t = 0; t < 4; ++t) {
    readers.emplace_back([&] {
      while (running.load()) {
        const KeyLookupResult r = index.GetKey("", "k", clock.load());
        if (r.status == KeyLookupResult::kFound) {
          found.fetch_add(1);
          if ((r.raw_key_32 != key1 && r.raw_key_32 != key2) ||
              r.source != "a.test") {
            bad.fetch_add(1);
          }
        } else {
          bad.fetch_add(1);  // every manifest lists "k"
        }
      }
    });
  }
  for (int i = 0; i < 400; ++i) {
    const int64_t at = start + i;
    WarmKeyDirectoryCache(&cache, "wba", "a.test",
                          KeyDoc("k", i % 2 == 0 ? kX2 : kX), at, 3600);
    clock.store(at);
    if (i % 7 == 0) index.Reread(at);
    std::this_thread::yield();
  }
  running.store(false);
  for (auto& reader : readers) reader.join();
  EXPECT_EQ(0, bad.load());
  EXPECT_GT(found.load(), 0);
}

}  // namespace
}  // namespace webbotauth
}  // namespace net_instaweb

// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").
//
// KeyDirectoryProvider: the injectable abstraction that maps a (host, keyid)
// to a raw 32-byte Ed25519 public key. The verifier depends ONLY on this
// interface, so the hermetic unit test substitutes a fake provider and never
// touches the network.
//
// CachedKeyDirectoryProvider memoizes an inner provider's results in a Cyclone
// CacheInterface -- the engine's own cache, deliberately not a second, parallel
// cache stack. Cyclone exposes only Get/Put/Delete (NO per-entry TTL), so the
// TTL/expiry is encoded INSIDE the serialized value and checked on Get;
// negative (not-found / error) results are cached with a shorter TTL to prevent
// fetch storms. Delete() invalidates.

#ifndef PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_H_
#define PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {
namespace webbotauth {

// The name of the key source that is the operator-local key file. A fetched
// key directory is named by its configured directory host instead.
constexpr char kKeySourceFile[] = "file";

struct KeyLookupResult {
  enum Status {
    kFound,     // raw_key_32 is a valid 32-byte Ed25519 public key
    kNotFound,  // host reachable + allowlisted but keyid not present
    kError,     // off-allowlist, SSRF-blocked, fetch/parse failure, timeout
  };
  Status status = kError;   // default FAIL-CLOSED
  GoogleString raw_key_32;  // valid only when status == kFound
  // The name of the key source the key came from: kKeySourceFile for the
  // local key file, the directory host for a fetched directory. Empty when a
  // provider does not name its source. Valid only when status == kFound.
  GoogleString source;
  // Other key sources that hold the same key bytes under the same keyid
  // (filled by LocalFirstKeyDirectoryProvider). The key is then as much
  // theirs as `source`'s, so an entry that names one of them names this key.
  std::vector<GoogleString> other_sources;
  // True when the key was returned only because the source holds a single
  // key without a `kid`, which answers any keyid (see StaticKeyDirectory),
  // rather than because the keyid named the key by `kid` or thumbprint.
  bool wildcard = false;

  static KeyLookupResult Found(GoogleString key) {
    KeyLookupResult r;
    r.status = kFound;
    r.raw_key_32 = std::move(key);
    return r;
  }
  static KeyLookupResult Found(GoogleString key, StringPiece source) {
    KeyLookupResult r = Found(std::move(key));
    r.source.assign(source.data(), source.size());
    return r;
  }
  static KeyLookupResult NotFound() {
    KeyLookupResult r;
    r.status = kNotFound;
    return r;
  }
  static KeyLookupResult Error() {
    KeyLookupResult r;
    r.status = kError;
    return r;
  }
};

// Injectable provider interface. Implementations MUST be total (never throw)
// and MUST fail closed (return kError) on any uncertainty. `now_unix_sec` is
// supplied so cache layers can evaluate expiry deterministically (testable).
class KeyDirectoryProvider {
 public:
  virtual ~KeyDirectoryProvider() = default;
  virtual KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                                 int64_t now_unix_sec) = 0;
};

// True when `a` and `b` name the same key source (ASCII case-insensitive).
bool SameKeySource(StringPiece a, StringPiece b);

// Splits an optional "@source" qualifier off `spec`. The text after the LAST
// '@' is a qualifier only when it names one of `sources` (the configured key
// sources); then *id is the text before that '@' (empty when `spec` starts
// with the qualifier; callers reject that), *source the text after it, and
// the result is true. Otherwise the result is false and the
// whole of `spec` is the identifier, so an identifier that itself contains
// '@' keeps its meaning.
bool SplitKeySourceQualifier(StringPiece spec,
                             const std::vector<GoogleString>& sources,
                             StringPiece* id, StringPiece* source);

// True when more than one of `sources` has the name `name`. Such a name
// cannot say which of those sources is meant, so nothing qualified with it
// applies.
bool IsSharedKeySourceName(const std::vector<GoogleString>& sources,
                           StringPiece name);

// TTL clamps (seconds).
constexpr int64_t kTtlMinSec = 300;       // 5 minutes
constexpr int64_t kTtlMaxSec = 86400;     // 24 hours
constexpr int64_t kNegativeTtlSec = 120;  // negative-cache: 2 minutes

// Serialize/deserialize a cache entry. Exposed for unit testing the value
// codec (status + raw key + fetched_at + expires_at). Returns false on a
// malformed blob.
GoogleString SerializeCacheEntry(KeyLookupResult::Status status,
                                 StringPiece raw_key_32, int64_t fetched_at,
                                 int64_t expires_at);
bool DeserializeCacheEntry(StringPiece blob, KeyLookupResult::Status* status,
                           GoogleString* raw_key_32, int64_t* fetched_at,
                           int64_t* expires_at);

// Populate `cache` with every OKP/Ed25519 key found in `jwks_body` for
// directory `host` within trust `realm`, as POSITIVE entries that expire at
// now_unix_sec + clamp(ttl_sec, [kTtlMinSec, kTtlMaxSec]). Each key is cached
// under its `kid` when it has one and under its RFC 7638 thumbprint (see
// ExtractAllEd25519Keys), so a keyid of either form resolves and a key without
// a `kid` is still found. Returns the number of keys written. `realm` namespaces the cache so distinct trust domains (A1
// Web-Bot-Auth vs A3 RSL-CAP) can never collide even under the same `host`.
// This is the cache-population core of the background warmer (A2), factored here
// (no fetcher/thread deps) so it is unit-testable with an in-memory cache and a
// literal JWKS document. `cache` must be a BLOCKING CacheInterface; a null or
// non-blocking cache writes nothing (the cache-only request reader can only read
// a blocking cache). Only positive entries are written -- the warmer never caches
// negatives or errors (strict-expiry: stale entries lapse on their own TTL).
// If `written_kids` is non-null it is filled with the set of keyids (kids and
// thumbprints) written, so a caller (the warmer) can prune keyids that have
// vanished from the directory since the previous refresh.
// When it writes any key it also writes the directory's manifest (every
// keyid with its key and their common expiry, under
// KeyDirectoryManifestCacheKey), which replaces the previous one; a
// KeyDirectoryIndex reads it. A document whose key set is explicitly empty
// ({"keys":[]}) writes an empty manifest, so the index drops the
// directory's keys; a document that does not parse leaves the manifest as
// it was.
int WarmKeyDirectoryCache(CacheInterface* cache, StringPiece realm,
                          StringPiece host, StringPiece jwks_body,
                          int64_t now_unix_sec, int64_t ttl_sec,
                          std::set<GoogleString>* written_kids = nullptr);

// A directory's manifest: the keyids it published at its last successful
// refresh, each with its raw key, and the fetch and expiry times they share.
struct KeyDirectoryManifest {
  int64_t fetched_at = 0;
  int64_t expires_at = 0;
  std::vector<std::pair<GoogleString, GoogleString>> keys;  // keyid, raw key
};

// The cache key of directory `host`'s manifest in `realm`. Distinct from
// every per-key entry (CachedKeyDirectoryProvider::CacheKey).
GoogleString KeyDirectoryManifestCacheKey(StringPiece realm, StringPiece host);

// The manifest codec, exposed for unit tests. Parsing returns false on a
// malformed blob.
GoogleString SerializeKeyDirectoryManifest(
    const KeyDirectoryManifest& manifest);
bool ParseKeyDirectoryManifest(StringPiece blob,
                               KeyDirectoryManifest* manifest);

// Memoizing provider. Wraps an inner provider and a CacheInterface (Cyclone).
// `cache_ttl_hint_sec` is the directory's HTTP cache hint (or 0 if none);
// positive results expire at fetched_at + clamp(hint, [min,max]); negative
// results use the shorter negative TTL.
class CachedKeyDirectoryProvider : public KeyDirectoryProvider {
 public:
  // Does NOT take ownership of inner or cache.
  //
  // read_through (default true): on a cache miss/expiry, consult `inner` and
  // store its result. This is the BACKGROUND warm path -- it may block on a
  // network fetch and so must NEVER run on the nginx event loop.
  //
  // read_through == false: CACHE-ONLY mode for the request path. A miss, an
  // expired entry, a corrupt entry, or a cached negative all return kNotFound
  // (fail-closed) WITHOUT consulting `inner` and WITHOUT mutating the cache (no
  // Put, no Delete) -- a pure, side-effect-free, non-blocking read that is safe
  // to call synchronously inside an nginx phase handler. `inner` may be nullptr.
  //
  // `realm` namespaces the cache keys (e.g. "wba" vs "rsl") so the two AgentPass
  // trust domains never share a key even under the same host.
  CachedKeyDirectoryProvider(KeyDirectoryProvider* inner, CacheInterface* cache,
                             StringPiece realm, bool read_through = true)
      : inner_(inner),
        cache_(cache),
        realm_(realm.data(), realm.size()),
        read_through_(read_through) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

  // Explicit invalidation (operator action / detected staleness).
  void Invalidate(StringPiece host, StringPiece keyid);

  // The directory HTTP cache hint to apply to the NEXT positive store. The
  // production fetch provider sets this from the fetched response; tests may
  // leave it at the default.
  void set_cache_ttl_hint_sec(int64_t s) { cache_ttl_hint_sec_ = s; }

  static GoogleString CacheKey(StringPiece realm, StringPiece host,
                               StringPiece keyid);

 private:
  KeyDirectoryProvider* inner_;
  CacheInterface* cache_;
  GoogleString realm_;
  int64_t cache_ttl_hint_sec_ = 0;
  bool read_through_ = true;
};

// Resolves a key by trying each provider in order and returning the first
// kFound. Does NOT own the providers. (The nginx request path layers the local
// key file and a fetched directory with LocalFirstKeyDirectoryProvider below,
// not with this class.)
//
// If no provider returns kFound, the chain returns kNotFound when ANY provider
// reported kNotFound (the host was reachable but the key is absent) and kError
// only when every provider errored -- so the most-informative non-found status
// wins. An empty chain returns kError (fail-closed).
class ChainedKeyDirectoryProvider : public KeyDirectoryProvider {
 public:
  explicit ChainedKeyDirectoryProvider(
      std::vector<KeyDirectoryProvider*> providers)
      : providers_(std::move(providers)) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

 private:
  std::vector<KeyDirectoryProvider*> providers_;  // not owned
};

// Merges several fetched key directories for lookup. Each directory's keys
// are cached under its source name, so GetKey() ignores the host it is
// given and asks `inner` once per source, in the order of `sources`. The
// first source that has the keyid answers, with its source name; every
// later source that holds the same key bytes under that keyid is listed in
// the result's other_sources. A later source with other key bytes under the
// same keyid is not used. If no source has the key the result is kNotFound
// when any source reported kNotFound, else kError (also for no sources).
// Does NOT own `inner`.
class MultiSourceKeyDirectoryProvider : public KeyDirectoryProvider {
 public:
  MultiSourceKeyDirectoryProvider(KeyDirectoryProvider* inner,
                                  std::vector<GoogleString> sources)
      : inner_(inner), sources_(std::move(sources)) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

 private:
  KeyDirectoryProvider* inner_;  // not owned
  std::vector<GoogleString> sources_;
};

// Answers like a MultiSourceKeyDirectoryProvider over a cache-only
// CachedKeyDirectoryProvider (same sources, same order, same results), but
// from an in-memory index of the directories' manifests instead of one
// cache read per source per lookup: a lookup reads no cache entry, whatever
// the keyid. The index is rebuilt from the manifests (one cache read per
// source) by Reread(), and by GetKey() once kRereadSec have passed since the
// last read, so every process follows what the warmers wrote, whichever
// process wrote it. A key whose entry expired is not returned, and a key a
// directory no longer lists is gone after the next read. When a source's
// manifest is missing or does not parse, the source keeps the keys it had
// (they still expire); before the first read, nothing is found.
//
// Thread-safe: lookups use an immutable snapshot, which a read replaces
// under a mutex; only one GetKey() at a time does the read. `cache` is not
// owned and must be blocking (a non-blocking cache is never read).
class KeyDirectoryIndex : public KeyDirectoryProvider {
 public:
  static constexpr int64_t kRereadSec = 5;

  KeyDirectoryIndex(CacheInterface* cache, StringPiece realm,
                    std::vector<GoogleString> sources);
  ~KeyDirectoryIndex() override;

  // Reads every source's manifest and swaps in the index built from them.
  void Reread(int64_t now_unix_sec);

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

  // Calls `fn` with every keyid the index holds and the source whose key
  // GetKey() would return for it (the first source in list order that lists
  // it), expired keys included: what names a signer counted earlier.  The
  // source is the one listing the keyid now, so a keyid that moved between
  // directories is named by its new one.  Reads the manifests again first
  // when they are due, as GetKey() does.
  void ForEachKeyid(
      int64_t now_unix_sec,
      const std::function<void(StringPiece keyid, StringPiece source)>& fn);

 private:
  struct Snapshot;

  // Reads the manifests when kRereadSec have passed since the last read.
  void RereadIfDue(int64_t now_unix_sec);

  std::shared_ptr<const Snapshot> Current() const;

  CacheInterface* const cache_;  // not owned
  const GoogleString realm_;
  const std::vector<GoogleString> sources_;
  // When GetKey() next reads the manifests (unix seconds).
  std::atomic<int64_t> next_read_sec_{0};
  mutable std::mutex mutex_;
  std::shared_ptr<const Snapshot> snapshot_;  // guarded by mutex_
};

// Layers the operator-local key file over a fetched key directory with a
// fixed precedence:
//
//   1. the local file, when the keyid names one of its keys by `kid` or by
//      thumbprint;
//   2. the fetched directory;
//   3. the local file's single key without a `kid`, which answers any keyid
//      (KeyLookupResult::wildcard).
//
// So a key the operator placed in the local file under a given keyid is the
// key used for that keyid, and the answer-anything single key applies only
// to a keyid nothing else names. The
// result carries the source of the provider that answered. When the other
// provider holds the SAME key bytes for the keyid, its source is listed in
// the result's other_sources: the key then belongs to both sources, whichever
// answered first. If neither has the key the result is kNotFound when either
// reported kNotFound, else kError. Does NOT own the providers; a null
// provider is skipped.
class LocalFirstKeyDirectoryProvider : public KeyDirectoryProvider {
 public:
  LocalFirstKeyDirectoryProvider(KeyDirectoryProvider* local_file,
                                 KeyDirectoryProvider* fetched)
      : local_file_(local_file), fetched_(fetched) {}

  KeyLookupResult GetKey(StringPiece host, StringPiece keyid,
                         int64_t now_unix_sec) override;

 private:
  KeyDirectoryProvider* local_file_;  // not owned
  KeyDirectoryProvider* fetched_;     // not owned
};

}  // namespace webbotauth
}  // namespace net_instaweb

#endif  // PAGESPEED_KERNEL_WEBBOTAUTH_KEY_DIRECTORY_H_

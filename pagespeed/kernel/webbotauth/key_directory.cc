// Copyright 2026 We-Amp B.V.
// Licensed under the Apache License, Version 2.0 (the "License").

#include "pagespeed/kernel/webbotauth/key_directory.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/shared_string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/jwks.h"

namespace net_instaweb {
namespace webbotauth {

bool SameKeySource(StringPiece a, StringPiece b) {
  return StringCaseEqual(a, b);
}

bool IsSharedKeySourceName(const std::vector<GoogleString>& sources,
                           StringPiece name) {
  int count = 0;
  for (const GoogleString& configured : sources) {
    if (SameKeySource(name, configured)) ++count;
  }
  return count > 1;
}

bool SplitKeySourceQualifier(StringPiece spec,
                             const std::vector<GoogleString>& sources,
                             StringPiece* id, StringPiece* source) {
  const StringPiece::size_type at = spec.rfind('@');
  if (at == StringPiece::npos) return false;
  const StringPiece suffix = spec.substr(at + 1);
  if (suffix.empty()) return false;
  for (const GoogleString& configured : sources) {
    if (SameKeySource(suffix, configured)) {
      *id = spec.substr(0, at);
      *source = suffix;
      return true;
    }
  }
  return false;
}

namespace {

// Synchronous collector callback. Valid only with a blocking cache
// (CycloneCache::IsBlocking() == true): the callbacks fire before Get()
// returns, so we can read the result inline.
class SyncCollector : public CacheInterface::Callback {
 public:
  CacheInterface::KeyState state = CacheInterface::kNotFound;
  bool done = false;
  GoogleString data;

  void Done(CacheInterface::KeyState s) override {
    state = s;
    if (s == CacheInterface::kAvailable) {
      // value() returns a const MappedSharedString& (NOT a pointer);
      // value_as_string_piece() is the zero-copy StringPiece accessor.
      StringPiece v = value_as_string_piece();
      data.assign(v.data(), v.size());
    }
    done = true;
  }
};

// True only for a JWKS document whose key set is explicitly empty,
// {"keys":[]} give or take whitespace: a directory that publishes no keys.
// Anything else without keys (a document that does not parse) is not.
bool IsEmptyKeySet(StringPiece jwks_body) {
  // JSON whitespace counts only outside strings: "ke ys" is not "keys".
  GoogleString compact;
  bool in_string = false;
  bool escaped = false;
  for (const char c : jwks_body) {
    if (in_string) {
      in_string = escaped || c != '"';
      escaped = !escaped && c == '\\';
    } else if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      continue;
    } else {
      in_string = c == '"';
    }
    compact.push_back(c);
  }
  return compact == "{\"keys\":[]}";
}

// A simple textual codec for the cache entry:
//   "<status>\n<fetched_at>\n<expires_at>\n<keylen>\n<raw_key_bytes>"
// status: 0=found 1=not_found. raw bytes follow verbatim (binary-safe because
// length-prefixed).
}  // namespace

GoogleString SerializeCacheEntry(KeyLookupResult::Status status,
                                 StringPiece raw_key_32, int64_t fetched_at,
                                 int64_t expires_at) {
  int code = (status == KeyLookupResult::kFound) ? 0 : 1;
  GoogleString out =
      StrCat(IntegerToString(code), "\n", Integer64ToString(fetched_at), "\n",
             Integer64ToString(expires_at), "\n");
  StrAppend(&out, Integer64ToString(static_cast<int64_t>(raw_key_32.size())),
            "\n");
  out.append(raw_key_32.data(), raw_key_32.size());
  return out;
}

bool DeserializeCacheEntry(StringPiece blob, KeyLookupResult::Status* status,
                           GoogleString* raw_key_32, int64_t* fetched_at,
                           int64_t* expires_at) {
  // Parse four newline-terminated header fields then the raw key tail.
  auto read_line = [](StringPiece* s, StringPiece* line) -> bool {
    size_t nl = s->find('\n');
    if (nl == StringPiece::npos) return false;
    *line = s->substr(0, nl);
    *s = s->substr(nl + 1);
    return true;
  };
  StringPiece s = blob;
  StringPiece code_s, fetched_s, expires_s, len_s;
  if (!read_line(&s, &code_s)) return false;
  if (!read_line(&s, &fetched_s)) return false;
  if (!read_line(&s, &expires_s)) return false;
  if (!read_line(&s, &len_s)) return false;

  int code = 0;
  int64_t fetched = 0, expires = 0, keylen = 0;
  if (!StringToInt(code_s, &code)) return false;
  if (!StringToInt64(fetched_s, &fetched)) return false;
  if (!StringToInt64(expires_s, &expires)) return false;
  if (!StringToInt64(len_s, &keylen)) return false;
  if (keylen < 0 || static_cast<size_t>(keylen) != s.size()) return false;

  *status = (code == 0) ? KeyLookupResult::kFound : KeyLookupResult::kNotFound;
  *fetched_at = fetched;
  *expires_at = expires;
  raw_key_32->assign(s.data(), s.size());
  return true;
}

int WarmKeyDirectoryCache(CacheInterface* cache, StringPiece realm,
                          StringPiece host, StringPiece jwks_body,
                          int64_t now_unix_sec, int64_t ttl_sec,
                          std::set<GoogleString>* written_kids) {
  // The cache-only request reader can only read a BLOCKING cache, so writing to
  // a null or non-blocking cache would be silently unreadable -- skip it.
  if (cache == nullptr || !cache->IsBlocking()) {
    return 0;
  }
  if (ttl_sec < kTtlMinSec) ttl_sec = kTtlMinSec;
  if (ttl_sec > kTtlMaxSec) ttl_sec = kTtlMaxSec;

  std::vector<webbotauth::DirectoryKey> keys;
  webbotauth::ParseEd25519Keys(jwks_body, &keys);
  std::vector<std::pair<GoogleString, GoogleString>> entries;
  webbotauth::AppendKeyIdPairs(keys, &entries);

  for (const auto& entry : entries) {
    const GoogleString& keyid = entry.first;
    const GoogleString& raw_key = entry.second;
    GoogleString blob = SerializeCacheEntry(
        KeyLookupResult::kFound, raw_key, now_unix_sec, now_unix_sec + ttl_sec);
    SharedString sv(blob);
    cache->Put(CachedKeyDirectoryProvider::CacheKey(realm, host, keyid), sv);
    if (written_kids != nullptr) {
      written_kids->insert(keyid);
    }
  }
  if (!entries.empty() || IsEmptyKeySet(jwks_body)) {
    KeyDirectoryManifest manifest;
    manifest.fetched_at = now_unix_sec;
    manifest.expires_at = now_unix_sec + ttl_sec;
    manifest.keys = std::move(entries);
    SharedString sv(SerializeKeyDirectoryManifest(manifest));
    cache->Put(KeyDirectoryManifestCacheKey(realm, host), sv);
  }
  return static_cast<int>(keys.size());
}

GoogleString KeyDirectoryManifestCacheKey(StringPiece realm, StringPiece host) {
  // "wba:dir:" names the per-key entries; this prefix cannot be one of them.
  return StrCat("wba:manifest:", realm, ":", host);
}

// The manifest codec:
//   "m1\n<fetched_at>\n<expires_at>\n<count>\n"
// then per key "<keyid length>:<key length>\n<keyid bytes><key bytes>".
// Binary-safe because every field is length-prefixed.
GoogleString SerializeKeyDirectoryManifest(
    const KeyDirectoryManifest& manifest) {
  GoogleString out = StrCat(
      "m1\n", Integer64ToString(manifest.fetched_at), "\n",
      Integer64ToString(manifest.expires_at), "\n",
      Integer64ToString(static_cast<int64_t>(manifest.keys.size())), "\n");
  for (const auto& key : manifest.keys) {
    StrAppend(&out, Integer64ToString(static_cast<int64_t>(key.first.size())),
              ":", Integer64ToString(static_cast<int64_t>(key.second.size())),
              "\n");
    out.append(key.first);
    out.append(key.second);
  }
  return out;
}

bool ParseKeyDirectoryManifest(StringPiece blob,
                               KeyDirectoryManifest* manifest) {
  auto read_line = [](StringPiece* s, StringPiece* line) -> bool {
    const size_t nl = s->find('\n');
    if (nl == StringPiece::npos) return false;
    *line = s->substr(0, nl);
    *s = s->substr(nl + 1);
    return true;
  };
  StringPiece s = blob;
  StringPiece version, fetched_s, expires_s, count_s;
  if (!read_line(&s, &version) || version != "m1") return false;
  if (!read_line(&s, &fetched_s) || !read_line(&s, &expires_s) ||
      !read_line(&s, &count_s)) {
    return false;
  }
  int64_t fetched = 0, expires = 0, count = 0;
  if (!StringToInt64(fetched_s, &fetched) ||
      !StringToInt64(expires_s, &expires) || !StringToInt64(count_s, &count) ||
      count < 0 || static_cast<uint64_t>(count) > s.size()) {
    return false;
  }
  std::vector<std::pair<GoogleString, GoogleString>> keys;
  keys.reserve(static_cast<size_t>(count));
  for (int64_t i = 0; i < count; ++i) {
    StringPiece lengths;
    if (!read_line(&s, &lengths)) return false;
    const size_t colon = lengths.find(':');
    if (colon == StringPiece::npos) return false;
    int64_t id_len64 = 0, key_len64 = 0;
    if (!StringToInt64(lengths.substr(0, colon), &id_len64) ||
        !StringToInt64(lengths.substr(colon + 1), &key_len64) || id_len64 < 0 ||
        key_len64 < 0) {
      return false;
    }
    const size_t id_len = static_cast<size_t>(id_len64);
    const size_t key_len = static_cast<size_t>(key_len64);
    if (id_len > s.size() || key_len > s.size() - id_len) return false;
    StringPiece id = s.substr(0, id_len);
    StringPiece key = s.substr(id_len, key_len);
    keys.emplace_back(GoogleString(id.data(), id.size()),
                      GoogleString(key.data(), key.size()));
    s = s.substr(id_len + key_len);
  }
  if (!s.empty()) return false;
  manifest->fetched_at = fetched;
  manifest->expires_at = expires;
  manifest->keys = std::move(keys);
  return true;
}

GoogleString CachedKeyDirectoryProvider::CacheKey(StringPiece realm,
                                                  StringPiece host,
                                                  StringPiece keyid) {
  return StrCat("wba:dir:", realm, ":", host, "/", keyid);
}

void CachedKeyDirectoryProvider::Invalidate(StringPiece host,
                                            StringPiece keyid) {
  if (cache_ != nullptr) cache_->Delete(CacheKey(realm_, host, keyid));
}

KeyLookupResult CachedKeyDirectoryProvider::GetKey(StringPiece host,
                                                   StringPiece keyid,
                                                   int64_t now_unix_sec) {
  const GoogleString key = CacheKey(realm_, host, keyid);

  // 1. Try cache (only meaningful with a blocking cache).
  if (cache_ != nullptr && cache_->IsBlocking()) {
    SyncCollector collector;
    cache_->Get(key, &collector);
    if (collector.done && collector.state == CacheInterface::kAvailable) {
      KeyLookupResult::Status st;
      GoogleString raw;
      int64_t fetched_at = 0, expires_at = 0;
      if (DeserializeCacheEntry(collector.data, &st, &raw, &fetched_at,
                                &expires_at)) {
        if (now_unix_sec < expires_at) {
          if (st == KeyLookupResult::kFound) {
            // The cache is keyed on the directory host, so the host names
            // the source of every key read from it.
            return KeyLookupResult::Found(raw, host);
          }
          // Negative cache hit still in TTL: fail closed without re-fetching.
          return KeyLookupResult::NotFound();
        }
        // Expired. In cache-only mode (request path) do NOT mutate the cache:
        // a Delete is a disk write we must not do on the nginx event loop, and
        // it could race the background warmer's fresh write. Just fail closed.
        if (read_through_) {
          cache_->Delete(key);  // invalidate, fall through to a fresh lookup
        }
      } else if (read_through_) {
        // Corrupt entry -> drop it (background path only; see above).
        cache_->Delete(key);
      }
    }
  }

  // 2a. Cache-only mode (request path): never consult `inner` (it could block on
  // a network fetch) and never store. A miss/expiry/corrupt entry fails closed.
  if (!read_through_) {
    return KeyLookupResult::NotFound();
  }

  // 2b. Read-through: miss / expired -> ask the inner provider.
  KeyLookupResult result = inner_->GetKey(host, keyid, now_unix_sec);
  if (result.status == KeyLookupResult::kFound && result.source.empty()) {
    result.source.assign(host.data(), host.size());
  }

  // 3. Store the result (positive and negative) with an encoded expiry.
  if (cache_ != nullptr) {
    if (result.status == KeyLookupResult::kFound) {
      int64_t ttl = cache_ttl_hint_sec_;
      if (ttl < kTtlMinSec) ttl = kTtlMinSec;
      if (ttl > kTtlMaxSec) ttl = kTtlMaxSec;
      GoogleString blob =
          SerializeCacheEntry(KeyLookupResult::kFound, result.raw_key_32,
                              now_unix_sec, now_unix_sec + ttl);
      SharedString sv(blob);
      cache_->Put(key, sv);
    } else if (result.status == KeyLookupResult::kNotFound) {
      // Cache negatives to prevent fetch storms; do NOT cache hard errors
      // (off-allowlist / SSRF) -- those should re-evaluate each time.
      GoogleString blob =
          SerializeCacheEntry(KeyLookupResult::kNotFound, StringPiece(),
                              now_unix_sec, now_unix_sec + kNegativeTtlSec);
      SharedString sv(blob);
      cache_->Put(key, sv);
    }
  }
  return result;
}

KeyLookupResult ChainedKeyDirectoryProvider::GetKey(StringPiece host,
                                                    StringPiece keyid,
                                                    int64_t now_unix_sec) {
  bool any_not_found = false;
  for (KeyDirectoryProvider* p : providers_) {
    if (p == nullptr) {
      continue;
    }
    KeyLookupResult r = p->GetKey(host, keyid, now_unix_sec);
    if (r.status == KeyLookupResult::kFound) {
      return r;
    }
    if (r.status == KeyLookupResult::kNotFound) {
      any_not_found = true;
    }
  }
  // No provider had the key. Prefer the more-informative "reachable but absent"
  // (kNotFound) over "all errored" (kError); both fail closed downstream.
  return any_not_found ? KeyLookupResult::NotFound() : KeyLookupResult::Error();
}

KeyLookupResult MultiSourceKeyDirectoryProvider::GetKey(StringPiece /*host*/,
                                                        StringPiece keyid,
                                                        int64_t now_unix_sec) {
  KeyLookupResult found = KeyLookupResult::Error();
  bool any_not_found = false;
  for (const GoogleString& source : sources_) {
    KeyLookupResult r = inner_->GetKey(source, keyid, now_unix_sec);
    if (r.status == KeyLookupResult::kFound) {
      if (r.source.empty()) r.source = source;
      if (found.status != KeyLookupResult::kFound) {
        found = std::move(r);
      } else if (r.raw_key_32 == found.raw_key_32) {
        // The same key in another directory: the key is that one's too.
        found.other_sources.push_back(r.source);
      }
    } else if (r.status == KeyLookupResult::kNotFound) {
      any_not_found = true;
    }
  }
  if (found.status == KeyLookupResult::kFound) return found;
  return any_not_found ? KeyLookupResult::NotFound() : KeyLookupResult::Error();
}

// One index generation: every key of every source, by keyid. Immutable once
// published.
struct KeyDirectoryIndex::Snapshot {
  struct Entry {
    size_t source;  // index into sources_
    GoogleString raw_key;
    int64_t expires_at;
  };
  // Each source name's manifest as last read; absent before the first one.
  std::map<GoogleString, std::shared_ptr<const KeyDirectoryManifest>> manifests;
  // A keyid's keys in the order of sources_, one per source that lists it.
  std::map<GoogleString, std::vector<Entry>, std::less<>> by_keyid;
};

KeyDirectoryIndex::KeyDirectoryIndex(CacheInterface* cache, StringPiece realm,
                                     std::vector<GoogleString> sources)
    : cache_(cache),
      realm_(realm.data(), realm.size()),
      sources_(std::move(sources)) {}

KeyDirectoryIndex::~KeyDirectoryIndex() = default;

std::shared_ptr<const KeyDirectoryIndex::Snapshot> KeyDirectoryIndex::Current()
    const {
  std::lock_guard<std::mutex> lock(mutex_);
  return snapshot_;
}

void KeyDirectoryIndex::Reread(int64_t now_unix_sec) {
  next_read_sec_.store(now_unix_sec + kRereadSec, std::memory_order_relaxed);
  const std::shared_ptr<const Snapshot> previous = Current();
  auto next = std::make_shared<Snapshot>();
  // One read per distinct source name; the reads happen outside the lock,
  // so lookups go on with the previous snapshot meanwhile.
  std::set<GoogleString> read;
  const bool readable = cache_ != nullptr && cache_->IsBlocking();
  for (const GoogleString& source : sources_) {
    if (!readable || !read.insert(source).second) continue;
    SyncCollector collector;
    cache_->Get(KeyDirectoryManifestCacheKey(realm_, source), &collector);
    KeyDirectoryManifest parsed;
    if (collector.done && collector.state == CacheInterface::kAvailable &&
        ParseKeyDirectoryManifest(collector.data, &parsed)) {
      next->manifests[source] =
          std::make_shared<const KeyDirectoryManifest>(std::move(parsed));
    } else if (previous != nullptr) {
      // Missing or unreadable: keep what this source had; it still expires.
      auto it = previous->manifests.find(source);
      if (it != previous->manifests.end()) {
        next->manifests[source] = it->second;
      }
    }
  }
  for (size_t i = 0; i < sources_.size(); ++i) {
    auto it = next->manifests.find(sources_[i]);
    if (it == next->manifests.end()) continue;
    const KeyDirectoryManifest& manifest = *it->second;
    for (const auto& key : manifest.keys) {
      next->by_keyid[key.first].push_back(
          Snapshot::Entry{i, key.second, manifest.expires_at});
    }
  }
  std::shared_ptr<const Snapshot> published = std::move(next);
  std::lock_guard<std::mutex> lock(mutex_);
  snapshot_.swap(published);
}

void KeyDirectoryIndex::RereadIfDue(int64_t now_unix_sec) {
  // Time decides when the manifests are read again, never the keyid. A
  // clock that went back reads them at once.
  int64_t due = next_read_sec_.load(std::memory_order_relaxed);
  if ((now_unix_sec >= due || due - now_unix_sec > kRereadSec + 1) &&
      next_read_sec_.compare_exchange_strong(due, now_unix_sec + kRereadSec,
                                             std::memory_order_relaxed)) {
    Reread(now_unix_sec);
  }
}

void KeyDirectoryIndex::ForEachKeyid(
    int64_t now_unix_sec,
    const std::function<void(StringPiece keyid, StringPiece source)>& fn) {
  RereadIfDue(now_unix_sec);
  const std::shared_ptr<const Snapshot> snapshot = Current();
  if (snapshot == nullptr) return;
  for (const auto& keyid : snapshot->by_keyid) {
    if (keyid.second.empty()) continue;
    fn(StringPiece(keyid.first), StringPiece(sources_[keyid.second[0].source]));
  }
}

KeyLookupResult KeyDirectoryIndex::GetKey(StringPiece /*host*/,
                                          StringPiece keyid,
                                          int64_t now_unix_sec) {
  RereadIfDue(now_unix_sec);
  if (sources_.empty()) return KeyLookupResult::Error();
  const std::shared_ptr<const Snapshot> snapshot = Current();
  if (snapshot == nullptr) return KeyLookupResult::NotFound();
  auto it =
      snapshot->by_keyid.find(std::string_view(keyid.data(), keyid.size()));
  if (it == snapshot->by_keyid.end()) return KeyLookupResult::NotFound();
  // As MultiSourceKeyDirectoryProvider: the first source in list order
  // answers; later ones with the same key bytes share it.
  KeyLookupResult found = KeyLookupResult::NotFound();
  for (const Snapshot::Entry& entry : it->second) {
    if (now_unix_sec >= entry.expires_at) continue;
    if (found.status != KeyLookupResult::kFound) {
      found = KeyLookupResult::Found(entry.raw_key, sources_[entry.source]);
    } else if (entry.raw_key == found.raw_key_32) {
      found.other_sources.push_back(sources_[entry.source]);
    }
  }
  return found;
}

KeyLookupResult LocalFirstKeyDirectoryProvider::GetKey(StringPiece host,
                                                       StringPiece keyid,
                                                       int64_t now_unix_sec) {
  KeyLookupResult local = KeyLookupResult::Error();
  if (local_file_ != nullptr) {
    local = local_file_->GetKey(host, keyid, now_unix_sec);
  }
  KeyLookupResult fetched = KeyLookupResult::Error();
  if (fetched_ != nullptr) {
    fetched = fetched_->GetKey(host, keyid, now_unix_sec);
  }
  const bool local_found = local.status == KeyLookupResult::kFound;
  const bool fetched_found = fetched.status == KeyLookupResult::kFound;
  // The same key bytes in both: the key belongs to both sources.
  const bool same_key =
      local_found && fetched_found && local.raw_key_32 == fetched.raw_key_32;
  if (local_found && !local.wildcard) {
    // 1. The keyid names a key in the local file.
    if (same_key && !fetched.source.empty()) {
      local.other_sources.push_back(fetched.source);
    }
    if (same_key) {
      // Further fetched directories that hold the same key.
      for (const GoogleString& other : fetched.other_sources) {
        local.other_sources.push_back(other);
      }
    }
    return local;
  }
  if (fetched_found) {
    // 2. The fetched directory.
    if (same_key && !local.source.empty()) {
      fetched.other_sources.push_back(local.source);
    }
    return fetched;
  }
  if (local_found) {
    return local;  // 3. the local file's single key without a kid
  }
  const bool any_not_found = local.status == KeyLookupResult::kNotFound ||
                             fetched.status == KeyLookupResult::kNotFound;
  return any_not_found ? KeyLookupResult::NotFound() : KeyLookupResult::Error();
}

}  // namespace webbotauth
}  // namespace net_instaweb

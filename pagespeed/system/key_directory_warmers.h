// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// The background key-directory warmers of one serving process, for every
// server type: one webbotauth::KeyDirectoryWarmer per fetched key directory
// and cache path, each over a dedicated curl transport of its own, sharing
// one bounded name resolver. A port starts them in each serving process after
// its caches and fetchers exist (nginx: worker init; Apache: child init) and
// stops them before those are torn down.
//
// Several serving processes on one cache path each start a warmer per
// directory; the warmers take turns through the directory's lease in the
// cache path's lock manager, so each directory is fetched once per refresh
// for the cache path (see key_directory_warmer.h). The request path only
// reads what they cached.

#ifndef PAGESPEED_SYSTEM_KEY_DIRECTORY_WARMERS_H_
#define PAGESPEED_SYSTEM_KEY_DIRECTORY_WARMERS_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/webbotauth/key_directory_list.h"

namespace net_instaweb {

class CacheInterface;
class CurlKeyDirectoryTransport;
class MessageHandler;
class NamedLockManager;
class Statistics;
class ThreadSystem;
class Timer;

namespace webbotauth {
class BoundedKeyDirectoryResolver;
class KeyDirectoryWarmer;
}  // namespace webbotauth

// What one server brings to the warmers it starts. None of the pointers are
// owned; all must outlive the warmers.
struct KeyDirectoryWarmerSite {
  // The server's metadata cache, which the request path reads. Warmers start
  // only for a blocking cache.
  CacheInterface* cache = nullptr;
  // The lock manager of the server's cache path; may be null, and then every
  // warmer fetches each refresh.
  NamedLockManager* lock_manager = nullptr;
  // Where kKeyDirectoryFetchDisabled is set when the fetch settings below
  // turn key-directory fetches off; may be null.
  Statistics* statistics = nullptr;
  ThreadSystem* thread_system = nullptr;
  Timer* timer = nullptr;
  MessageHandler* handler = nullptr;
  // The server's fetch settings (FetchHttps, FetcherProxy, SslCertFile,
  // SslCertDirectory).
  GoogleString fetch_https;
  GoogleString fetcher_proxy;
  GoogleString ssl_cert_file;
  GoogleString ssl_cert_dir;
  // The cache path the cache and lock manager belong to: servers with the
  // same one share a warmer per directory.
  GoogleString cache_path;
};

// Parses a comma-separated allowlist of https origins.
std::set<GoogleString> ParseKeyDirectoryAllowlist(StringPiece spec);

// Checks a feature's fetched key directories as configured (`urls`, the
// directory host override `host`, `allowlist`), for the startup log: appends
// one line per problem to *lines. A list that does not parse names
// `url_option` (and is not fetched at all); a URL whose origin is not on the
// allowlist is not fetched. Nothing is checked while `urls` or `allowlist` is
// empty (fetching is then off).
void CheckKeyDirectoryList(StringPiece url_option, StringPiece urls,
                           StringPiece host, StringPiece allowlist,
                           std::vector<GoogleString>* lines);

class KeyDirectoryWarmers {
 public:
  KeyDirectoryWarmers();
  KeyDirectoryWarmers(const KeyDirectoryWarmers&) = delete;
  KeyDirectoryWarmers& operator=(const KeyDirectoryWarmers&) = delete;
  // Stops every warmer (StopAll()).
  ~KeyDirectoryWarmers();

  // Starts a warmer for each of `directories` in `realm` ("wba" or "rsl")
  // for `site`, unless one already runs in this process for the same realm,
  // cache path, source name and URL. Nothing starts when `allowlist` is
  // empty, when the site's fetch settings turn key-directory fetches off
  // (kKeyDirectoryFetchDisabled is set then), or without a blocking cache; a
  // directory whose URL is not on the allowlist is skipped with a warning.
  // `refresh_sec` is the refresh setting as configured;
  // `jitter_sec` spreads this process's fetches (e.g. pid % 30). Returns the
  // number of warmers started.
  int Start(const KeyDirectoryWarmerSite& site, StringPiece realm,
            const std::vector<webbotauth::KeyDirectoryEntry>& directories,
            StringPiece allowlist, StringPiece refresh_sec, int64_t jitter_sec);

  // Stops and joins every warmer, then shuts their transports down.
  // Idempotent. Call before the caches and lock managers the warmers use
  // are torn down.
  void StopAll();

  size_t size() const { return warmers_.size(); }

 private:
  std::set<GoogleString> seen_;
  std::vector<std::unique_ptr<webbotauth::KeyDirectoryWarmer>> warmers_;
  std::vector<std::unique_ptr<CurlKeyDirectoryTransport>> transports_;
  // Name lookups run on a helper thread with a time limit, so stopping a
  // warmer never waits on a slow name server.
  std::unique_ptr<webbotauth::BoundedKeyDirectoryResolver> resolver_;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_KEY_DIRECTORY_WARMERS_H_

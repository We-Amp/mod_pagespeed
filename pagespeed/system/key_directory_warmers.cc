// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/key_directory_warmers.h"

#include <memory>
#include <utility>

#include "pagespeed/kernel/base/cache_interface.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/webbotauth/key_directory_warmer.h"
#include "pagespeed/kernel/webbotauth/net_fetch_key_directory.h"
#include "pagespeed/system/key_directory_fetch.h"

namespace net_instaweb {

std::set<GoogleString> ParseKeyDirectoryAllowlist(StringPiece spec) {
  std::set<GoogleString> out;
  StringPieceVector parts;
  SplitStringPieceToVector(spec, ",", &parts, /*omit_empty_strings=*/true);
  for (StringPiece part : parts) {
    TrimWhitespace(&part);
    if (!part.empty()) {
      out.insert(GoogleString(part.data(), part.size()));
    }
  }
  return out;
}

void CheckKeyDirectoryList(StringPiece url_option, StringPiece urls,
                           StringPiece host, StringPiece allowlist,
                           std::vector<GoogleString>* lines) {
  if (urls.empty() || allowlist.empty()) return;
  std::vector<webbotauth::KeyDirectoryEntry> directories;
  GoogleString error;
  if (!webbotauth::ParseKeyDirectoryList(urls, host, &directories, &error)) {
    lines->push_back(
        StrCat(url_option, " ", error, "; no key directory is fetched"));
    return;
  }
  const std::set<GoogleString> allowed = ParseKeyDirectoryAllowlist(allowlist);
  for (const webbotauth::KeyDirectoryEntry& directory : directories) {
    if (!webbotauth::IsAllowlistedHttpsUrl(directory.url, allowed)) {
      lines->push_back(StrCat("key directory ", directory.url,
                              " is not on the key-directory allowlist; it is "
                              "not fetched"));
    }
  }
}

KeyDirectoryWarmers::KeyDirectoryWarmers() = default;

KeyDirectoryWarmers::~KeyDirectoryWarmers() { StopAll(); }

void KeyDirectoryWarmers::StopAll() {
  // Each Stop() signals quit and joins, before the transports the warmers
  // fetch over are shut down.
  for (const auto& warmer : warmers_) {
    warmer->Stop();
  }
  warmers_.clear();
  transports_.clear();
  // A lookup still running keeps what it needs on its own thread.
  resolver_.reset();
  seen_.clear();
}

int KeyDirectoryWarmers::Start(
    const KeyDirectoryWarmerSite& site, StringPiece realm,
    const std::vector<webbotauth::KeyDirectoryEntry>& directories,
    StringPiece allowlist_spec, StringPiece refresh_sec, int64_t jitter_sec) {
  if (directories.empty() || allowlist_spec.empty()) {
    return 0;  // not configured
  }
  const KeyDirectoryFetchCheck fetch_check =
      CheckKeyDirectoryFetch(site.fetch_https, site.fetcher_proxy,
                             site.ssl_cert_file, site.ssl_cert_dir);
  if (!fetch_check.allowed()) {
    // Off for this server; the statistic shows it beyond the startup line.
    RecordKeyDirectoryFetchCheck(fetch_check, site.statistics);
    return 0;
  }
  if (site.cache == nullptr) {
    return 0;
  }
  // The cache-only request reader only consults a BLOCKING cache; on a
  // non-blocking metadata cache (an external memcached or redis backend) the
  // warmed keys would never be read, so skip rather than fetch uselessly.
  if (!site.cache->IsBlocking()) {
    if (site.handler != nullptr) {
      site.handler->Message(kWarning,
                            "key-directory fetches need a blocking metadata "
                            "cache; not fetching %s",
                            directories.front().url.c_str());
    }
    return 0;
  }
  const std::set<GoogleString> allowlist =
      ParseKeyDirectoryAllowlist(allowlist_spec);
  int started = 0;
  for (const webbotauth::KeyDirectoryEntry& directory : directories) {
    if (!webbotauth::IsAllowlistedHttpsUrl(directory.url, allowlist)) {
      if (site.handler != nullptr) {
        site.handler->Message(kWarning,
                              "key directory %s is not on the key-directory "
                              "allowlist; not fetching it",
                              directory.url.c_str());
      }
      continue;
    }
    // One warmer per (realm, cache path, source name, URL) in this process:
    // servers that share a cache path share the metadata cache, while
    // servers with distinct cache paths each need theirs warmed.
    const GoogleString dedup_key =
        StrCat(realm, "\n", site.cache_path, "\n", directory.source, "\n",
               directory.url);
    if (!seen_.insert(dedup_key).second) {
      continue;
    }

    webbotauth::KeyDirectoryWarmer::Config config;
    config.realm = GoogleString(realm.data(), realm.size());
    config.host = directory.source;
    config.url = directory.url;
    config.allowlist = allowlist;
    config.refresh_sec =
        webbotauth::KeyDirectoryWarmer::ParseRefreshSec(refresh_sec, nullptr);
    // The entry lifetime must outlast a full refresh cycle (interval,
    // jitter and fetch time), so keys written this cycle are still valid
    // when the next cycle refreshes them.
    config.positive_ttl_sec =
        webbotauth::KeyDirectoryWarmer::PositiveTtlSec(config.refresh_sec);
    config.jitter_sec = jitter_sec;

    auto transport = std::make_unique<CurlKeyDirectoryTransport>(
        site.thread_system, site.timer, site.handler, site.ssl_cert_file,
        site.ssl_cert_dir);
    if (resolver_ == nullptr) {
      resolver_ = std::make_unique<webbotauth::BoundedKeyDirectoryResolver>(
          std::make_shared<webbotauth::SystemKeyDirectoryResolver>(),
          site.thread_system, site.handler, config.fetch_timeout_ms);
    }
    auto warmer = std::make_unique<webbotauth::KeyDirectoryWarmer>(
        config, transport.get(), resolver_.get(), site.cache,
        site.thread_system, site.timer, site.handler);
    // Serving processes on this cache path share one lease per directory,
    // so only one of them fetches it per refresh interval.
    warmer->set_lock_manager(site.lock_manager);
    if (!warmer->Start()) {
      continue;  // never started, so nothing to join
    }
    warmers_.push_back(std::move(warmer));
    transports_.push_back(std::move(transport));
    ++started;
  }
  return started;
}

}  // namespace net_instaweb

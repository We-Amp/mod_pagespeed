// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_fence.h"

#include <utility>
#include <vector>

#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_adapter.h"
#include "pagespeed/system/daemon_health.h"
#include "pagespeed/system/daemon_html_purge_source.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/system_rewrite_options.h"

namespace net_instaweb {

namespace {

// Whether `host_and_port` ends in a port (":8080", "[::1]:8080").  A default
// port is never there: the key is normalised first.
bool NamesPort(StringPiece host_and_port) {
  if (!host_and_port.empty() && host_and_port[0] == '[') {
    const size_t close = host_and_port.find(']');
    return close != StringPiece::npos && close + 1 < host_and_port.size() &&
           host_and_port[close + 1] == ':';
  }
  return host_and_port.find(':') != StringPiece::npos;
}

}  // namespace

DaemonFilePurgeFence::DaemonFilePurgeFence(
    Deps deps, std::unique_ptr<DaemonHtmlPurgeSource> source)
    : deps_(std::move(deps)),
      source_(std::move(source)),
      oracle_(source_.get(), deps_.timer) {}

DaemonFilePurgeFence::~DaemonFilePurgeFence() = default;

bool DaemonFilePurgeFence::SplitPurgeUrl(StringPiece url, GoogleString* scheme,
                                         GoogleString* host_and_port,
                                         GoogleString* path_and_query) {
  const GoogleString key = DaemonHtmlNormalizePurgeUrl(url);
  const size_t sep = key.find("://");
  if (sep == GoogleString::npos) return false;
  const size_t path_start = key.find_first_of("/?#", sep + 3);
  *scheme = key.substr(0, sep);
  *host_and_port = key.substr(sep + 3, path_start == GoogleString::npos
                                           ? GoogleString::npos
                                           : path_start - sep - 3);
  // An empty path is the root ("https://host" names "https://host/").
  *path_and_query = path_start == GoogleString::npos ? GoogleString("/")
                                                     : key.substr(path_start);
  const size_t fragment = path_and_query->find('#');
  if (fragment != GoogleString::npos) path_and_query->resize(fragment);
  return !host_and_port->empty() && !path_and_query->empty() &&
         (*path_and_query)[0] == '/';
}

bool DaemonFilePurgeFence::Covers(StringPiece scheme, StringPiece host_and_port,
                                  StringPiece path_and_query, uint32 stamp_s) {
  return oracle_.Purged(DaemonHtmlNormalizePurgeUrl(StrCat(
                            scheme, "://", host_and_port, path_and_query)),
                        stamp_s);
}

void DaemonFilePurgeFence::NoteUrlPurge(StringPiece url, int64 now_ms) {
  oracle_.NoteUrlPurge(DaemonHtmlNormalizePurgeUrl(url), now_ms);
}

void DaemonFilePurgeFence::NoteGlobalPurge(int64 now_ms) {
  oracle_.NoteGlobalPurge(now_ms);
}

void DaemonFilePurgeFence::OnAdminPurge(StringPiece url, bool global,
                                        int64 now_ms, Done done) {
  if (global) {
    NoteGlobalPurge(now_ms);
    done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
    return;
  }
  // Noted first, before anything can wait or fail: a recording or a serve
  // of this process that is already under way sees it.
  NoteUrlPurge(url, now_ms);
  GoogleString scheme;
  GoogleString host_and_port;
  GoogleString path_and_query;
  if (!SplitPurgeUrl(url, &scheme, &host_and_port, &path_and_query)) {
    done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
    return;
  }
  // The HTML cache engine of this server removes the entry under the host
  // without its port, in its own site (the first).  With no port in the URL
  // that is the same key as a file entry's, so the engine's removal is the
  // one removal there and its outcome the answer; with a port, each removes
  // its own key.
  const DaemonHtmlEngine* engine = engine_.load();
  const bool engine_removes = engine != nullptr &&
                              engine->RemovesOnAdminPurge() &&
                              !NamesPort(host_and_port);
  std::vector<GoogleString> sites;
  for (size_t i = engine_removes ? 1 : 0; i < deps_.sites.size(); ++i) {
    sites.push_back(deps_.sites[i]);
  }
  if (sites.empty()) {
    done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
    return;
  }
  void* cache = deps_.cache_source ? deps_.cache_source() : nullptr;
  if (deps_.abi == nullptr || cache == nullptr) {
    done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
    return;
  }
  auto work = [this, cache, scheme, host_and_port, path_and_query,
               sites = std::move(sites), done] {
    DaemonHtmlPurgeOutcome outcome = DaemonHtmlPurgeOutcome::kNoneStored;
    for (const GoogleString& site : sites) {
      const int rc = deps_.abi->CacheRemoveSite(cache, path_and_query.c_str(),
                                                host_and_port.c_str(),
                                                scheme.c_str(), site.c_str());
      outcome = CombineDaemonHtmlPurgeOutcomes(
          outcome, rc == kPsOk            ? DaemonHtmlPurgeOutcome::kCleared
                   : rc == kPsErrNotFound ? DaemonHtmlPurgeOutcome::kNoneStored
                                          : DaemonHtmlPurgeOutcome::kFailed);
    }
    done(outcome,
         outcome == DaemonHtmlPurgeOutcome::kFailed
             ? GoogleString("the optimized file copies could not be removed")
             : GoogleString());
  };
  if (deps_.runner == nullptr) {
    work();
  } else {
    deps_.runner->RunBlocking(DaemonHtmlCommit(std::move(work)));
  }
}

std::unique_ptr<DaemonFilePurgeFence> NewDaemonFilePurgeFenceForServer(
    DaemonAdapter* adapter, bool open_on_purge, const RewriteOptions* options,
    FileSystem* file_system, std::vector<GoogleString> sites, Timer* timer,
    MessageHandler* handler, DaemonHtmlBlockingRunner* runner) {
  if (adapter == nullptr || adapter->abi() == nullptr || options == nullptr ||
      sites.empty() || !IsSiteId(sites[0])) {
    return nullptr;
  }
  const SystemRewriteOptions* system_options =
      SystemRewriteOptions::DynamicCast(options);
  if (system_options == nullptr) return nullptr;
  DaemonFilePurgeFence::Deps deps;
  deps.abi = adapter->abi();
  // Asked at each purge: the handle this process holds on the optimizer's
  // current volume, or none while the optimizer is not usable.
  if (open_on_purge) {
    deps.cache_source = [adapter]() -> void* {
      return adapter->ServingHealth() == DaemonHealth::kReady
                 ? adapter->RecordCacheForRequest()
                 : nullptr;
    };
  } else {
    deps.cache_source = [adapter]() -> void* {
      return adapter->health() == DaemonHealth::kReady
                 ? adapter->RecordCacheIfOpen()
                 : nullptr;
    };
  }
  deps.sites = std::move(sites);
  deps.timer = timer;
  deps.handler = handler;
  deps.runner = runner;
  return std::make_unique<DaemonFilePurgeFence>(
      std::move(deps),
      std::make_unique<SystemDaemonHtmlPurgeSource>(
          options, file_system,
          DaemonHtmlCacheFlushPath(system_options->cache_flush_filename(),
                                   system_options->file_cache_path())));
}

}  // namespace net_instaweb

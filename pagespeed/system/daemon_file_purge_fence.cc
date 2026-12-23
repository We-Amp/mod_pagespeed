// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

#include "pagespeed/system/daemon_file_purge_fence.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/scoped_signal_block.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_adapter.h"
#include "pagespeed/system/daemon_file_purge_refresher.h"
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

// A failed purge-time call as the log line names it: the error class, and
// the library's reason when it gives one, read straight after the call.
GoogleString DescribeEpochError(const DaemonAbi* abi, int rc) {
  const char* peer_reason = abi->LastErrorMessage();
  const GoogleString reason(peer_reason == nullptr ? "" : peer_reason);
  GoogleString described(abi->StrError(rc));
  if (!reason.empty() && described != reason) {
    StrAppend(&described, ": ", reason);
  }
  return described;
}

}  // namespace

const char DaemonFilePurgeFence::kEpochReadFailed[] =
    "ipro_daemon_purge_epoch_read_failed";

DaemonFilePurgeFence::DaemonFilePurgeFence(
    Deps deps, std::unique_ptr<DaemonHtmlPurgeSource> source)
    : deps_(std::move(deps)),
      source_(std::move(source)),
      oracle_(source_.get(), deps_.timer),
      read_failed_(deps_.statistics == nullptr
                       ? nullptr
                       : deps_.statistics->FindVariable(kEpochReadFailed)),
      epochs_(deps_.sites.size()) {
  if (deps_.volume_replaced_ms) {
    oracle_.set_volume_replaced_source(deps_.volume_replaced_ms);
  }
}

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

int DaemonFilePurgeFence::SiteIndex(StringPiece site) const {
  for (size_t i = 0; i < deps_.sites.size(); ++i) {
    if (site == deps_.sites[i]) return static_cast<int>(i);
  }
  return -1;
}

bool DaemonFilePurgeFence::ReadDue(const SiteEpoch& epoch, int64 now_ms) {
  return epoch.last_read_ms < 0 ||
         now_ms - epoch.last_read_ms >= kEpochReadIntervalMs;
}

bool DaemonFilePurgeFence::Covers(StringPiece site, StringPiece scheme,
                                  StringPiece host_and_port,
                                  StringPiece path_and_query, uint32 stamp_s) {
  const int index = SiteIndex(site);
  if (index >= 0) {
    bool covered = false;
    bool due = false;
    {
      std::lock_guard<std::mutex> lock(epoch_mutex_);
      SiteEpoch& epoch = epochs_[index];
      epoch.requested = true;
      covered = !epoch.read_ok || static_cast<uint64>(stamp_s) <= epoch.epoch_s;
      due = ReadDue(epoch, deps_.timer->NowMs());
    }
    if (due) PostRefresh();
    if (covered) return true;
  }
  return oracle_.Purged(DaemonHtmlNormalizePurgeUrl(StrCat(
                            scheme, "://", host_and_port, path_and_query)),
                        stamp_s);
}

void DaemonFilePurgeFence::RequestRead() {
  {
    std::lock_guard<std::mutex> lock(epoch_mutex_);
    for (SiteEpoch& epoch : epochs_) epoch.requested = true;
  }
  PostRefresh();
}

void DaemonFilePurgeFence::PostRefresh() {
  if (!deps_.post_refresh || refresh_queued_.exchange(true)) return;
  ScopedSignalBlock no_signals;
  std::lock_guard<std::mutex> lock(post_mutex_);
  if (closed_ || !deps_.post_refresh(this, [this] { Refresh(); })) {
    refresh_queued_.store(false);
  }
}

void DaemonFilePurgeFence::Close() {
  ScopedSignalBlock no_signals;
  std::lock_guard<std::mutex> lock(post_mutex_);
  closed_ = true;
}

bool DaemonFilePurgeFence::EngineActs() const {
  const DaemonHtmlEngine* engine = engine_.load();
  return engine != nullptr && engine->RemovesOnAdminPurge();
}

void DaemonFilePurgeFence::NoteEpochFailure(std::atomic<int64>* logged_ms,
                                            const char* operation,
                                            const GoogleString& site, int rc) {
  const GoogleString error = DescribeEpochError(deps_.abi, rc);
  if (deps_.handler == nullptr) return;
  // At most one line per operation per interval: of the threads that fail
  // at once, only the one that moves the time forward logs.
  const int64 now_ms = deps_.timer->NowMs();
  int64 last_ms = logged_ms->load(std::memory_order_relaxed);
  do {
    if (last_ms != kNeverLogged &&
        now_ms - last_ms < kEpochFailureLogIntervalMs) {
      return;
    }
  } while (!logged_ms->compare_exchange_weak(last_ms, now_ms,
                                             std::memory_order_relaxed));
  const bool read = StringPiece(operation) == "read";
  deps_.handler->Message(
      kWarning,
      "In-place optimization: %s the purge time for site %s beside the "
      "optimizer's cache failed (%s)%s; further %s failures are logged at "
      "most once a minute",
      read ? "reading" : "writing", site.c_str(), error.c_str(),
      read ? ", so the site's stored files are not served until a read "
             "succeeds"
           : "",
      operation);
}

bool DaemonFilePurgeFence::WriteEpoch(void* cache, uint64 epoch_s) {
  bool all_ok = true;
  for (const GoogleString& site : deps_.sites) {
    const int rc =
        deps_.abi->CacheWriteSitePurgeEpoch(cache, site.c_str(), epoch_s);
    if (rc != kPsOk) {
      all_ok = false;
      NoteEpochFailure(&write_failure_logged_ms_, "write", site, rc);
    }
  }
  if (!all_ok) return false;
  std::lock_guard<std::mutex> lock(epoch_mutex_);
  if (cache != epoch_cache_) {
    epoch_cache_ = cache;
    epoch_written_s_ = -1;
  }
  epoch_written_s_ = std::max(epoch_written_s_, static_cast<int64>(epoch_s));
  for (SiteEpoch& epoch : epochs_) {
    epoch.epoch_s = std::max(epoch.epoch_s, epoch_s);
  }
  return true;
}

void DaemonFilePurgeFence::Refresh() {
  const int64 global_ms = oracle_.Observe();
  void* cache = deps_.abi != nullptr && deps_.cache_source
                    ? deps_.cache_source()
                    : nullptr;
  const int64 now_ms = deps_.timer->NowMs();
  std::vector<size_t> due;
  bool write = false;
  uint64 write_s = 0;
  {
    std::lock_guard<std::mutex> lock(epoch_mutex_);
    for (size_t i = 0; i < epochs_.size(); ++i) {
      SiteEpoch& epoch = epochs_[i];
      if (!epoch.requested || !ReadDue(epoch, now_ms)) continue;
      // Asked for, and counted as read, with no handle too: the next read is
      // a full interval away, so a request never posts a refresh that cannot
      // read.
      epoch.requested = false;
      epoch.last_read_ms = now_ms;
      if (cache != nullptr) due.push_back(i);
    }
    if (cache != nullptr && cache != epoch_cache_) {
      epoch_cache_ = cache;
      epoch_written_s_ = -1;
    }
    if (cache != nullptr && global_ms >= 0 &&
        global_ms / Timer::kSecondMs > epoch_written_s_) {
      write = true;
      write_s = static_cast<uint64>(global_ms / Timer::kSecondMs);
    }
  }
  // A purge of everything another process made, seen through the purge set
  // (or one made here whose write failed): written once, unless the HTML
  // cache engine of this server writes it.
  if (write && !EngineActs()) WriteEpoch(cache, write_s);
  for (size_t i : due) {
    const GoogleString& site = deps_.sites[i];
    uint64_t epoch_s = 0;
    const int rc =
        deps_.abi->CacheReadSitePurgeEpoch(cache, site.c_str(), &epoch_s);
    if (rc != kPsOk) {
      if (read_failed_ != nullptr) read_failed_->Add(1);
      NoteEpochFailure(&read_failure_logged_ms_, "read", site, rc);
    }
    std::lock_guard<std::mutex> lock(epoch_mutex_);
    SiteEpoch& epoch = epochs_[i];
    epoch.read_ok = rc == kPsOk;
    if (rc == kPsOk) {
      epoch.epoch_s = std::max(epoch.epoch_s, static_cast<uint64>(epoch_s));
    }
  }
  refresh_queued_.store(false);
}

void DaemonFilePurgeFence::NoteUrlPurge(StringPiece url, int64 now_ms) {
  // Keyed as Covers asks: a fragment names no other entry.
  GoogleString key = DaemonHtmlNormalizePurgeUrl(url);
  const size_t fragment = key.find('#');
  if (fragment != GoogleString::npos) key.resize(fragment);
  oracle_.NoteUrlPurge(key, now_ms);
}

void DaemonFilePurgeFence::NoteGlobalPurge(int64 now_ms) {
  oracle_.NoteGlobalPurge(now_ms);
}

void DaemonFilePurgeFence::OnAdminPurge(StringPiece url, bool global,
                                        int64 now_ms, Done done) {
  if (global) {
    NoteGlobalPurge(now_ms);
    // Where the HTML cache engine of this server acts, it writes the purge
    // time for every site on the cache path.
    void* cache = EngineActs() || deps_.abi == nullptr || !deps_.cache_source
                      ? nullptr
                      : deps_.cache_source();
    if (cache == nullptr) {
      done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
      return;
    }
    const uint64 epoch_s = static_cast<uint64>(
        std::min(now_ms, deps_.timer->NowMs()) / Timer::kSecondMs);
    auto work = [this, cache, epoch_s, done] {
      if (WriteEpoch(cache, epoch_s)) {
        done(DaemonHtmlPurgeOutcome::kCleared, GoogleString());
      } else {
        done(DaemonHtmlPurgeOutcome::kFailed,
             "the optimizer cache's purge time could not be written");
      }
    };
    if (deps_.runner == nullptr) {
      work();
    } else {
      deps_.runner->RunBlocking(DaemonHtmlCommit(std::move(work)));
    }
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
  void* cache = deps_.cache_source ? deps_.cache_source() : nullptr;
  if (deps_.abi == nullptr || cache == nullptr) {
    done(DaemonHtmlPurgeOutcome::kNotCleared, GoogleString());
    return;
  }
  // The HTML cache engine of this server removes the entry under the host
  // without its port, in its own site.  With no port in the URL that is the
  // same key as a file entry's, so the engine's removal is the one removal
  // there and its outcome the answer; with a port, each removes its own key.
  const DaemonHtmlEngine* engine = engine_.load();
  const bool engine_removes = engine != nullptr &&
                              engine->RemovesOnAdminPurge() &&
                              !NamesPort(host_and_port);
  std::vector<GoogleString> sites;
  for (const GoogleString& site : deps_.sites) {
    if (!engine_removes || site != engine->config().site) {
      sites.push_back(site);
    }
  }
  if (sites.empty()) {
    // Left to the engine, which may answer kNotCleared for a host that is
    // not one of its configured names: the removal ran, and nothing this
    // fence vouches for was stored apart from what the engine reports.
    done(DaemonHtmlPurgeOutcome::kNoneStored, GoogleString());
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
    MessageHandler* handler, DaemonHtmlBlockingRunner* runner,
    Statistics* statistics) {
  // Only the sites a file entry can be stored under; a server record
  // without one stores nothing.
  sites.erase(
      std::remove_if(sites.begin(), sites.end(),
                     [](const GoogleString& site) { return !IsSiteId(site); }),
      sites.end());
  // Nothing is built for an unplugged server.
  if (adapter == nullptr || adapter->abi() == nullptr || options == nullptr ||
      options->unplugged() || sites.empty()) {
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
  deps.volume_replaced_ms = [adapter]() -> int64 {
    return adapter->VolumeReplacedAtMs();
  };
  deps.sites = std::move(sites);
  deps.timer = timer;
  deps.handler = handler;
  deps.runner = runner;
  deps.statistics = statistics;
  // The purge time is read and written off the request thread: on the
  // server's runner, or on the process's one refresher thread.
  if (runner != nullptr) {
    deps.post_refresh = [runner](DaemonFilePurgeFence*,
                                 std::function<void()> work) {
      runner->RunBlocking(DaemonHtmlCommit(std::move(work)));
      return true;
    };
  } else {
    deps.post_refresh = [](DaemonFilePurgeFence* fence,
                           std::function<void()> work) {
      return DaemonFilePurgeRefresher::ForProcess()->Post(fence,
                                                          std::move(work));
    };
  }
  return std::make_unique<DaemonFilePurgeFence>(
      std::move(deps),
      std::make_unique<SystemDaemonHtmlPurgeSource>(
          options, file_system,
          DaemonHtmlCacheFlushPath(system_options->cache_flush_filename(),
                                   system_options->file_cache_path())));
}

}  // namespace net_instaweb

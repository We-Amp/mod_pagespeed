// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// What an admin purge does to the optimizer's copies of the files one server
// serves in place: stylesheets, scripts and images, as the file record arm
// stored their originals and the optimizer stored their optimized copies.
//
// One per server context that uses the optimizer.  It is the cache path's
// purge observer for that server, registered when the server process starts,
// and it is the purge check (DaemonPurgeCheck) that server's record and serve
// arms ask:
//
//   - A URL purge is noted at once, so a recording or a serve already under
//     way in this process sees it; other processes see it once their purge
//     set has polled it in.  Then the URL's entry is removed under this
//     server's site.  Every observer on the cache path removes, whatever
//     host the URL names: a server that answers for hosts it does not list
//     (a default server, a wildcard name) may hold the entry, and a removal
//     that finds nothing costs one probe of the volume's index.
//   - A purge of everything is noted, and every entry stored at or before it
//     is covered from then on.  Where the HTML cache engine of the same
//     server does not write the purge time beside the optimizer's volume,
//     the fence writes it for its own sites, so the other server processes
//     and a restarted one find it too.
//   - The purge time is read for each of its sites that had a request, at
//     most once per site every kEpochReadIntervalMs, off the request thread
//     (Refresh).  Until the first good read, and after a failed one, every
//     entry of that site is covered.  A purge of everything another process
//     made, which this one sees through its purge set, is written once by
//     the same refresh.
//
// An entry the check covers is not stored, and not served: the request goes
// to the origin and the answer is recorded again under a new stamp.  That is
// what keeps a purged URL from being served again when the optimizer writes a
// copy after the removal, because a copy carries the stamp of the original
// it was built from.

#ifndef PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_FENCE_H_
#define PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_FENCE_H_

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_html_purge_observer.h"
#include "pagespeed/system/daemon_purge_check.h"

namespace net_instaweb {

class DaemonAbi;
class DaemonAdapter;
class FileSystem;
class MessageHandler;
class RewriteOptions;
class Statistics;
class Timer;
class Variable;

class DaemonFilePurgeFence : public DaemonPurgeCheck,
                             public DaemonHtmlPurgeObserver {
 public:
  struct Deps {
    // The bound library.  Borrowed.
    const DaemonAbi* abi = nullptr;
    // The volume handle this process holds now, or null; asked at each
    // purge, never held.
    std::function<void*()> cache_source;
    // The sites of the server this fence belongs to: its own first, then
    // those of the server records that share its configuration (Apache).
    std::vector<GoogleString> sites;
    // Borrowed; must outlive the fence.
    Timer* timer = nullptr;
    MessageHandler* handler = nullptr;
    // Where a removal, and a write of the purge time an admin purge makes,
    // runs; null runs it on the calling thread.
    DaemonHtmlBlockingRunner* runner = nullptr;
    // Holds the counter of failed purge-time reads (kEpochReadFailed); may
    // be null.  Borrowed.
    Statistics* statistics = nullptr;
    // Queues `work` (this fence's Refresh) off the request thread, and
    // returns false when it was not queued.  Null: nothing is queued, and
    // the owner calls Refresh itself.
    std::function<bool(DaemonFilePurgeFence*, std::function<void()>)>
        post_refresh;
  };

  // How often the purge time of a site with requests is read, at most.
  static constexpr int64 kEpochReadIntervalMs = 10 * 1000;
  // The most often a failing read, or a failing write, is logged.
  static constexpr int64 kEpochFailureLogIntervalMs = 60 * 1000;
  // The statistic that counts failed reads of the purge time.
  static const char kEpochReadFailed[];

  // `source` is where this process's purge state comes from (the server's
  // purge set and global purge); owned.
  DaemonFilePurgeFence(Deps deps,
                       std::unique_ptr<DaemonHtmlPurgeSource> source);
  ~DaemonFilePurgeFence() override;

  DaemonFilePurgeFence(const DaemonFilePurgeFence&) = delete;
  DaemonFilePurgeFence& operator=(const DaemonFilePurgeFence&) = delete;

  // DaemonPurgeCheck: the site's purge time as last read, the purges this
  // process made, the purge set and the global purge.  No file is read.  A
  // site of this fence counts as having had a request, and when its read is
  // due, the refresh is posted (Deps::post_refresh).  A site that is not
  // one of this fence's is asked of the rest only.
  bool Covers(StringPiece site, StringPiece scheme, StringPiece host_and_port,
              StringPiece path_and_query, uint32 stamp_s) override;

  // Off the request thread, one at a time: takes in the global purge and
  // the cache.flush file (DaemonHtmlPurgeOracle::Observe), writes the purge
  // time for a purge of everything not written yet, and reads it for every
  // site that had a request and is due.  Nothing is read or written while
  // there is no library or no volume handle.
  void Refresh();

  // Asks for the purge time of every site of this fence, as a request for
  // each would, and posts the refresh that reads it.  A serving process
  // calls it once at start: until a site's first good read every entry of
  // it is covered, so without it each process refuses to store or serve the
  // site's files until a request has come in and that read has run, which
  // a server with many processes spreads over many requests.  `before_read`,
  // when given, runs on the refresh's thread just before it: a process whose
  // volume handle is opened on first use (Apache) opens it there, so the
  // start read has a handle to read with.  A refresh already queued runs
  // without it.
  void RequestRead(std::function<void()> before_read = nullptr);

  // A URL purge (the full URL), and a purge of everything, at `now_ms`.
  void NoteUrlPurge(StringPiece url, int64 now_ms);
  void NoteGlobalPurge(int64 now_ms);

  // DaemonHtmlPurgeObserver.  A URL purge is noted, then removed from the
  // volume under each of this server's sites: kCleared when an entry was
  // removed, kNoneStored when none was found, kFailed when a removal failed,
  // and kNotCleared when there is no library or no volume handle.  Where the
  // HTML cache engine of the same server removes the same key (set_engine:
  // the engine's own site, and a URL that names no port), that key is left
  // to the engine, whose removal is the removal; with nothing else to
  // remove, this answers kNoneStored and the engine's outcome decides.  A purge of everything is noted;
  // then where that engine acts, it writes the purge time and this reports
  // kNotCleared, and otherwise the purge time is written for each of this
  // fence's sites: kCleared, kFailed when a write failed, kNotCleared with
  // no library or no volume handle.
  void OnAdminPurge(StringPiece url, bool global, int64 now_ms,
                    Done done) override;

  // The HTML cache engine of the same server (its site is one of `sites`),
  // once it is registered as a purge observer, and null before it is
  // unregistered.  Borrowed.
  void set_engine(const DaemonHtmlEngine* engine) { engine_.store(engine); }

  const std::vector<GoogleString>& sites() const { return deps_.sites; }

  // Posts no refresh from now on.  The owner calls it before it cancels the
  // fence's refresh (DaemonFilePurgeRefresher::CancelFor), so no refresh is
  // posted after the cancel; a post under way finishes first.
  void Close();
  DaemonHtmlPurgeOracle* oracle() { return &oracle_; }

  // The URL's scheme, host and port, and path and query, split as the file
  // entries are keyed (lowercase host, no default port, no fragment).  False
  // for a URL that names no file entry.
  static bool SplitPurgeUrl(StringPiece url, GoogleString* scheme,
                            GoogleString* host_and_port,
                            GoogleString* path_and_query);

 private:
  // The purge time of one site, as this process last read it.
  struct SiteEpoch {
    // False until the first good read, and after a failed one: every entry
    // of the site is covered.
    bool read_ok = false;
    uint64 epoch_s = 0;
    // A request asked for the site since its last read.
    bool requested = false;
    // When its last read was made, or -1.
    int64 last_read_ms = -1;
  };

  static constexpr int64 kNeverLogged = -1;

  // The index of `site` in deps_.sites, or -1.
  int SiteIndex(StringPiece site) const;
  static bool ReadDue(const SiteEpoch& epoch, int64 now_ms);
  // `before`, when given, runs just before the refresh, on its thread.
  void PostRefresh(std::function<void()> before = nullptr);
  // Writes `epoch_s` for every site; true when every write succeeded, and
  // then each site's purge time is raised to it.
  bool WriteEpoch(void* cache, uint64 epoch_s);
  // Whether the HTML cache engine of the same server acts on an admin
  // purge, and so writes the purge time itself.
  bool EngineActs() const;
  void NoteEpochFailure(std::atomic<int64>* logged_ms, const char* operation,
                        const GoogleString& site, int rc);

  const Deps deps_;
  const std::unique_ptr<DaemonHtmlPurgeSource> source_;
  DaemonHtmlPurgeOracle oracle_;
  std::atomic<const DaemonHtmlEngine*> engine_{nullptr};
  Variable* const read_failed_;

  std::mutex epoch_mutex_;
  // One per site, in the order of deps_.sites.
  std::vector<SiteEpoch> epochs_;
  // The volume the purge time was last written beside, and the newest
  // purge time written there: a replaced volume has none of them.
  void* epoch_cache_ = nullptr;
  int64 epoch_written_s_ = -1;

  // A refresh is queued or running.
  std::atomic<bool> refresh_queued_{false};
  // Held while a refresh is posted, with every signal blocked.
  std::mutex post_mutex_;
  bool closed_ = false;
  std::atomic<int64> read_failure_logged_ms_{kNeverLogged};
  std::atomic<int64> write_failure_logged_ms_{kNeverLogged};
};

// The fence of one server context, or null when the server does not use the
// optimizer: no adapter, no bound library, or no site id in `sites`.
// `options` are the server's (its purge set, global purge and cache.flush
// file); `open_on_purge` says how a purge finds the volume handle: through
// DaemonAdapter::RecordCacheForRequest, which may open it, on a port whose
// admin thread may block (Apache, IIS), or through RecordCacheIfOpen
// (nginx).  The refresh runs on `runner` when there is one (nginx), and
// otherwise on this process's DaemonFilePurgeRefresher (Apache, IIS), from
// which the owner cancels it (DaemonFilePurgeRefresher::CancelFor) before
// the fence goes.  Every pointer is borrowed and must outlive the fence.
std::unique_ptr<DaemonFilePurgeFence> NewDaemonFilePurgeFenceForServer(
    DaemonAdapter* adapter, bool open_on_purge, const RewriteOptions* options,
    FileSystem* file_system, std::vector<GoogleString> sites, Timer* timer,
    MessageHandler* handler, DaemonHtmlBlockingRunner* runner,
    Statistics* statistics);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_FENCE_H_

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
//     is covered from then on.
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
class Timer;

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
    // Where a removal runs; null runs it on the calling thread.
    DaemonHtmlBlockingRunner* runner = nullptr;
  };

  // `source` is where this process's purge state comes from (the server's
  // purge set and global purge); owned.
  DaemonFilePurgeFence(Deps deps,
                       std::unique_ptr<DaemonHtmlPurgeSource> source);
  ~DaemonFilePurgeFence() override;

  DaemonFilePurgeFence(const DaemonFilePurgeFence&) = delete;
  DaemonFilePurgeFence& operator=(const DaemonFilePurgeFence&) = delete;

  // DaemonPurgeCheck: the purges this process made, the purge set and the
  // global purge.  No file is read.
  bool Covers(StringPiece scheme, StringPiece host_and_port,
              StringPiece path_and_query, uint32 stamp_s) override;

  // A URL purge (the full URL), and a purge of everything, at `now_ms`.
  void NoteUrlPurge(StringPiece url, int64 now_ms);
  void NoteGlobalPurge(int64 now_ms);

  // DaemonHtmlPurgeObserver.  A URL purge is noted, then removed from the
  // volume under each of this server's sites: kCleared when an entry was
  // removed, kNoneStored when none was found, kFailed when a removal failed,
  // and kNotCleared when there is no library or no volume handle.  Where the
  // HTML cache engine of the same server removes the same key (set_engine:
  // the first site, and a URL that names no port), that key is left to the
  // engine, whose removal is the removal.  A purge of everything is noted
  // and reported as kNotCleared.
  void OnAdminPurge(StringPiece url, bool global, int64 now_ms,
                    Done done) override;

  // The HTML cache engine of the same server (its site is the first of
  // `sites`), once it is registered as a purge observer, and null before it
  // is unregistered.  Borrowed.
  void set_engine(const DaemonHtmlEngine* engine) { engine_.store(engine); }

  const std::vector<GoogleString>& sites() const { return deps_.sites; }
  DaemonHtmlPurgeOracle* oracle() { return &oracle_; }

  // The URL's scheme, host and port, and path and query, split as the file
  // entries are keyed (lowercase host, no default port, no fragment).  False
  // for a URL that names no file entry.
  static bool SplitPurgeUrl(StringPiece url, GoogleString* scheme,
                            GoogleString* host_and_port,
                            GoogleString* path_and_query);

 private:
  const Deps deps_;
  const std::unique_ptr<DaemonHtmlPurgeSource> source_;
  DaemonHtmlPurgeOracle oracle_;
  std::atomic<const DaemonHtmlEngine*> engine_{nullptr};
};

// The fence of one server context, or null when the server does not use the
// optimizer: no adapter, no bound library, or no site id in `sites`.
// `options` are the server's (its purge set, global purge and cache.flush
// file); `open_on_purge` says how a purge finds the volume handle: through
// DaemonAdapter::RecordCacheForRequest, which may open it, on a port whose
// admin thread may block (Apache, IIS), or through RecordCacheIfOpen
// (nginx).  Every pointer is borrowed and must outlive the fence.
std::unique_ptr<DaemonFilePurgeFence> NewDaemonFilePurgeFenceForServer(
    DaemonAdapter* adapter, bool open_on_purge, const RewriteOptions* options,
    FileSystem* file_system, std::vector<GoogleString> sites, Timer* timer,
    MessageHandler* handler, DaemonHtmlBlockingRunner* runner);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_FILE_PURGE_FENCE_H_

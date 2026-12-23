/*
 * Licensed to the Apache Software Foundation (ASF) under one
 * or more contributor license agreements.  See the NOTICE file
 * distributed with this work for additional information
 * regarding copyright ownership.  The ASF licenses this file
 * to you under the Apache License, Version 2.0 (the
 * "License"); you may not use this file except in compliance
 * with the License.  You may obtain a copy of the License at
 *
 *   http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing,
 * software distributed under the License is distributed on an
 * "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
 * KIND, either express or implied.  See the License for the
 * specific language governing permissions and limitations
 * under the License.
 */

#ifndef PAGESPEED_SYSTEM_DAEMON_ADAPTER_H_
#define PAGESPEED_SYSTEM_DAEMON_ADAPTER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>

#ifndef _WIN32
#include <sys/types.h>  // uid_t
#endif
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_abi.h"
#include "pagespeed/system/daemon_health.h"
#include "pagespeed/system/optimizer_volume_state.h"

namespace net_instaweb {

class MessageHandler;

#ifdef _WIN32
// The access a client requests when it opens the worker's pipe:
// FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE.  Not GENERIC_WRITE, which
// includes FILE_APPEND_DATA -- on a named pipe the bit of
// FILE_CREATE_PIPE_INSTANCE, which the worker's access rules withhold from
// other accounts.
inline constexpr unsigned long kPipeClientDesiredAccess = 0x00100003;
#endif

// Whether the server may start at all.  StartupCheck() answers kOk in every
// state it knows.
enum class DaemonStartupStatus {
  kOk,
  kRefuseToStart,
};

// ---------------------------------------------------------------------------
// The adapter's startup half: configuration, the inherited volume size, and
// the health verdict the serving seam reads.
//
// THE PROBLEM.  The daemon derives its cache volume's on-disk FILENAME from the
// volume's geometry, and the size is the geometry input an operator sets.  A
// process that uses another size uses another file, shares nothing, and runs a
// permanently cold cache, with no error on either side.
//
// WHAT PREVENTS IT.  The module does not carry a size of its own.  It INHERITS
// the size the daemon publishes and ATTACHES to the volume of exactly that
// size (DaemonAbi::CacheAttach), which opens that volume or fails.  It never
// creates, resizes, repairs or removes a volume file.  While the size is
// unknown nothing is opened at all.
//
// THE STATE MACHINE, in the order Resolve() walks it:
//
//   neither path configured        -> kNotConfigured, start.  Classic path.
//   only one path configured       -> kUnavailable,   start.  Config mistake,
//                                     and a loud one already.
//   library absent / wrong ABI     -> kUnavailable,   start.
//   daemon does not publish a size -> kUnavailable,   start.  An older daemon
//                                     package; there is no size to attach with,
//                                     so the volume is not touched.
//   generation published and NOT
//     this build's                 -> kUnavailable,   start.  The versioned
//                                     cold-start cache directories (vN) share
//                                     nothing across N, so a skew is a loud
//                                     handshake failure, never a silent
//                                     split-brain; nothing is opened.  Looked
//                                     at again later when the published one is
//                                     lower: the daemon may be about to
//                                     restart after an upgrade.
//   library cannot attach          -> kUnavailable,   start.  An older daemon
//                                     package.
//   generation matches, no size,
//     directory v<M> with M < N    -> kUnavailable,   start.  The daemon moved
//                                     to directory vN and marked this one; it
//                                     never gets a volume again.  The message
//                                     names the path to configure.
//   generation unknown (0)         -> proceed, and NOTE once on the healthy
//                                     path.  A pre-H1 daemon publishes no
//                                     cache_dir_generation; that is the legacy
//                                     layout, tolerated with the configured
//                                     paths as-is.
//   published size is 0 (unknown)  -> kUnavailable,   start.  No shared config
//                                     (the daemon has never run), unreadable,
//                                     or a schema this build refuses.
//   size known, no volume on disk  -> kUnavailable,   start.  The daemon has
//                                     not created its volume; we must not.
//   size known, >1 volume on disk  -> proceed, and WARN.  Left-over files from
//                                     an earlier cache size are the expected
//                                     steady state after a resize.  The
//                                     published size names exactly one of
//                                     them, so this is wasted disk, not a
//                                     split.
//   no volume of that size, busy,
//     damaged, or not to be opened -> kUnavailable,   start.  Looked at again
//                                     later: the daemon creates or repairs its
//                                     volume when it (re)starts, and sets the
//                                     file's mode just after creating it.
//   attached, but the published
//     values changed meanwhile     -> kUnavailable,   start.  Looked at again
//                                     later.
//   attached                       -> kReady, start.
//
// Every outcome starts the server.  Each failure is loud and none can make the
// module use the wrong volume, so there is nothing worth refusing a start for.
// DaemonStartupStatus::kRefuseToStart is not returned at present; the ports
// still handle it.
//
// THE RAM TIER.  It does not participate in the
// filename derivation, so it cannot split the cache in two.  The adapter
// forces it to zero unconditionally: this module must never opt in to a
// per-process RAM tier over a volume another process writes, because such a
// tier is keyed without any validation against the on-disk entry and would
// keep serving bytes the daemon has already replaced.  Relying on the peer's
// default is not enough — the peer documents that callers may opt in, so "we
// did not opt in" has to be something this module enforces.
// ---------------------------------------------------------------------------
class DaemonAdapter {
 public:
  // Produces a bound client library or nullptr with *error set.  Injectable
  // so the startup logic can be exercised against a peer that is absent,
  // older, mis-sized, or well-behaved, none of which a unit test can install.
  using AbiLoader =
      std::function<DaemonAbi*(StringPiece path, GoogleString* error)>;

  // The RAM tier this module opens the shared volume with.  Not a mirror: a
  // fixed floor.  MUST stay zero.
  static constexpr size_t kMirroredRamCacheSizeBytes = 0;

  // The record-cache open's retry schedule.
  //
  // WHY THERE IS ONE AT ALL.  The open used to be a permanent one-shot: the
  // first failure in a request-serving process turned in-place optimization
  // off for that process's LIFE, and nothing said so again.  The most likely
  // reason to fail is also the most likely to pass a moment later -- a worker
  // that came up while the daemon was still starting, or during a daemon
  // restart -- so the one-shot converted a race lasting seconds into a worker
  // that never records again, silently, while the module keeps serving.  A
  // bounded retry costs one open attempt on the request that crosses each
  // deadline and nothing at all in between.
  //
  // WHY IT IS BOUNDED.  A durable failure (a mis-permissioned volume, a
  // daemon that is simply not installed) must not become one open syscall per
  // request forever, and must not become one log line per request either.
  // Past the bound the condition is not transient and the answer is an
  // operator's, so the arm gives up loudly and stays off.
  //
  // THE BOUND IS TWELVE ATTEMPTS, WHICH IS 363 SECONDS -- a little over six
  // minutes.  Worth spelling out because the total is not the attempt count
  // times anything: eleven waits separate twelve attempts (the last failure
  // gives up rather than scheduling a thirteenth), and the doubling stops at
  // the cap after the seventh, so the series is
  //
  //     1 + 2 + 4 + 8 + 16 + 32 + 60 + 60 + 60 + 60 + 60 = 363s
  //
  // The cap is what makes the count cheap past that point: each further
  // attempt buys a whole minute of tolerance for one open syscall.  Twelve
  // rather than ten because ten stops at 243s, and a daemon restart that
  // takes longer than four minutes -- a slow host, a large volume, a unit
  // that waits on something else first -- would strand the worker for good,
  // which is the exact failure this schedule exists to prevent.  Any change
  // here must update the arithmetic above with it.
  static constexpr int kRecordCacheMaxAttempts = 12;
  static constexpr int64_t kRecordCacheFirstBackoffMs = 1000;
  static constexpr int64_t kRecordCacheMaxBackoffMs = 60000;

  // The volume-open lock's two timings, one per caller (VolumeOpenLock in
  // the .cc takes the lock around every open of the shared cache volume).
  //
  // START-UP WAITS for its lock: the check runs once per start, not per
  // request, and an open takes milliseconds.  Five seconds covers a web
  // garden or a fleet of
  // children recycling onto one volume; past it, the check answers with the
  // retryable "not running yet" verdict, which ServingHealth() looks for
  // again after kUnavailableRetryIntervalMs.
  static constexpr int64_t kVolumeOpenLockStartupWaitMs = 5000;
  // SERVING DOES NOT WAIT: the open runs on request threads (Apache and IIS)
  // or on nginx's record pool thread, never on nginx's event loop, and the contended case is common and benign -- a
  // server's children all starting at once.  A busy try counts no attempt
  // of the schedule above, logs nothing, and is tried again after this
  // quiet delay, so a fleet of workers converges on the optimizer's volume
  // without spending their retry schedules on each other.
  static constexpr int64_t kVolumeOpenLockBusyRetryMs = 250;

  // How long one open may wait for other processes that are opening the
  // volume at that moment, the daemon included.  Past it the open answers
  // "busy": the start-up check leaves it to ServingHealth(), and a serving
  // process tries again every kRecordCacheMaxBackoffMs, without counting an
  // attempt, because a busy volume is one that somebody is working on.  A
  // volume that is missing or damaged is treated the same way, and so is a
  // published size or generation that cannot be read at the moment, unless
  // the reason is that this process has no permission.
  static constexpr uint32_t kVolumeOpenServingWaitMs = 250;
  static constexpr uint32_t kVolumeOpenStartupWaitMs = 5000;

  // A source of monotonic milliseconds.  Injectable ONLY so the schedule
  // above can be tested by advancing a number instead of by sleeping out its
  // 363 seconds; production always uses the steady clock.
  using MonotonicClock = std::function<int64_t()>;

  // The cache-directory generation this module is built for: the N in the
  // daemon's versioned cold-start cache directory
  // (/var/cache/pagespeed-optimizer/vN), introduced with the daemon's
  // privilege drop (H1-H3).  Stamped identically into the daemon, which
  // publishes it in its shared config as `cache_dir_generation`.  A daemon
  // publishing a DIFFERENT non-zero generation is a loud handshake failure
  // (substrate down, fail open to plain serving) -- the two layouts share
  // nothing, and a quiet attach would be a split-brain.  A daemon publishing
  // none (a pre-H1 package) is tolerated as the legacy layout; see Resolve.
  //
  // WHEN N MOVES, and why it did NOT move for the cache format major going
  // 6 -> 7 in this train.  The daemon side owns this rule and states it in
  // full; the short form, kept here so the two records agree, is that N
  // counts SHIPPED generations.  The daemon's privilege drop introduced v1
  // and the format major bumped in the SAME unreleased train, so both
  // triggers collapse into the single 0 -> 1 move: no released binary ever
  // resolved a v1 directory, so there is no peer to skew against.  A format
  // major that bumps after this train ships takes N to 2, in both products
  // at once.
  //
  // What that leaves uncovered here, and what covers it instead.  Across a
  // format-major skew at the same N the handshake above passes (1 == 1) and
  // cannot be the thing that catches it.  On THIS side it does not have to
  // be: the volume's name carries the format, so a library of another format
  // finds no volume to attach to, and says so in the log.  So the skew is
  // loud here by a different mechanism.  Do not read that as
  // permission to let N drift from the daemon's: a generation mismatch and a
  // format mismatch are different failures and only one of them is caught
  // twice.
  //
  // N = 2: the cache format major went 7 -> 8 (CRC-32C) after generation 1
  // shipped, so the daemon moved to /var/cache/pagespeed-optimizer/v2 and
  // publishes cache_dir_generation=2.  This moved with it, in lockstep.
  //
  // N = 3: the cache format major went 8 -> 9 (the checksum also covers the
  // fixed document header) after generation 2 shipped, so the daemon moves
  // to /var/cache/pagespeed-optimizer/v3 and publishes
  // cache_dir_generation=3.  This moves with it, in lockstep.
  //
  // N = 4: the cache format major went 9 -> 10 (the entry directory is sized
  // from the volume) after generation 3 shipped, so the daemon moves to
  // /var/cache/pagespeed-optimizer/v4 and publishes cache_dir_generation=4.
  // From this generation on it also retires the older directories: it rewrites
  // their shared config with its own generation and no volume size, and removes
  // their volumes.
  static constexpr uint32_t kCacheDirGeneration = 4;

  // What stands between this process and the directory the daemon's volume
  // lives in.  After the privilege drop the volume, socket and shared config
  // are group-rw (0660/0640 pagespeed:pagespeed), which makes "the
  // web-server user is not in the `pagespeed` group" the most likely field
  // failure -- and EACCES reads exactly like "the daemon is not there" to a
  // scan that swallows errors, so the two must be told apart explicitly.
  enum class DirAccess { kReadable, kAbsent, kDenied };

  // Whether the directory holding the daemon's volume for `volume_path` can
  // be looked inside: the path itself when it names a directory, its parent
  // otherwise.  kDenied means permission denied (EACCES/EPERM on POSIX, a
  // listing refused with access denied on Windows), kAbsent any other
  // failure.
  static DirAccess VolumeDirAccess(StringPiece volume_path);

  // Empty, unless the worker's pagespeed-shared.conf beside `volume_path` is
  // there and this process may not read it: then what is wrong and what to
  // do, for a log line (no full stop at the end).  The library reads such a
  // file as a missing one, so without this the log names another cause.
  static GoogleString SharedConfigDenied(StringPiece volume_path);

  // `socket_path` and `volume_path` come straight from configuration; either
  // or both may be empty, which is the unconfigured state.  Does not take
  // ownership of `handler`.
  DaemonAdapter(StringPiece socket_path, StringPiece volume_path,
                MessageHandler* handler);
  ~DaemonAdapter();

  DaemonAdapter(const DaemonAdapter&) = delete;
  DaemonAdapter& operator=(const DaemonAdapter&) = delete;

  // Resolves health once and returns whether the server may start.
  //
  // Announces at most one message, and announces each DISTINCT condition at
  // most once PER PROCESS — not per adapter.  A server re-reads its
  // configuration during startup and rebuilds its contexts, so a per-object
  // latch would say "exactly one line" and deliver two; the operator
  // instruction in the deployment doc ("read the error log once") depends on
  // the stronger property.  Distinct rather than global so a second virtual
  // host failing for a different reason is still heard.
  DaemonStartupStatus StartupCheck();

  DaemonHealth health() const {
    return health_.load(std::memory_order_acquire);
  }

  // How long ServingHealth() waits before looking for a daemon whose
  // start-up verdict was only "not running".  DELIBERATELY LONGER THAN THE
  // PROBE LATCH (kSocketVerdictLatchMs, ten seconds, in the .cc): a retry
  // interval shorter than the latch would land inside it and be answered by
  // the latched deadline verdict without ever really asking, so at thirty
  // seconds every retry is a real probe while the latch still bounds a busy
  // pipe on its own.
  static constexpr int64_t kUnavailableRetryIntervalMs = 30000;

  // The per-request verdict for the serving seams; the ports read it through
  // their daemon_health() accessor.  May turn the ONE verdict that is not
  // final for the process -- the daemon was not running when the start-up
  // check ran -- back into kReady, at most one probe per adapter per
  // kUnavailableRetryIntervalMs and one direction only (kUnavailable ->
  // kReady, never back).  Never for any configuration or
  // package fault, all of which stay exactly as final as Resolve() left
  // them.  The probe opens nothing and reloads nothing (abi() is borrowed by
  // the serve arms): it re-reads what the daemon publishes, requires a
  // current-format volume file to be there, and asks the socket;
  // RecordCache() performs the checked open on first use.
  DaemonHealth ServingHealth() const;

  // Whether the serving recheck's interval has passed for a verdict it
  // rechecks: the request path of a port that must not probe inline (nginx)
  // asks this before posting the probe, so a post happens only when the
  // probe would really run -- about once per kUnavailableRetryIntervalMs per
  // adapter -- instead of on every request that finds the verdict
  // unavailable.  False for every verdict ServingHealth() does not recheck,
  // and false again right after a probe until the next interval, because the
  // probe itself advances the due time.  Thread-safe, const, no I/O, and it
  // changes nothing: the claim the probe makes is not made here.
  bool ServingRecheckDue() const;

  // Whether health() is kUnavailable only because the daemon was not
  // running yet when the start-up check ran: the ONE verdict
  // ServingHealth() rechecks.  Every other unavailable verdict -- half a
  // configuration, package and permission faults -- is final for the
  // process, so a report that promises a recheck must name only this one.
  // Written only inside Resolve(), before the adapter is published to
  // serving threads, so a plain read is safe on any thread.
  bool unavailable_is_retryable() const { return unavailable_is_retryable_; }

  // Whether the start-up check stopped at the daemon's cache volume, not at a
  // daemon that did not answer: it published a size, and the volume of that
  // size was missing, busy or not usable.  Lets a report name what is
  // missing.  Keeps its value after a recovery.  Safe on any thread, for the
  // same reason as unavailable_is_retryable().
  bool volume_not_ready() const { return volume_not_ready_; }

  // Publishes in the shared statistics whether this process can use the
  // daemon's volume (see OptimizerVolumeState), and says so at once when the
  // daemon is unavailable.  Called in each serving process, once per server;
  // does nothing for a server with in-place optimization off.  A caller whose
  // statistics go away before this adapter does removes them first.
  void PublishVolumeState(Statistics* statistics, bool in_place_optimization);
  void RemoveVolumeStateStatistics(Statistics* statistics) {
    volume_state_.RemoveStatistics(statistics);
  }

  // Records that a request found the daemon unavailable, which
  // ServingHealth() does itself, after its recheck.  For the port that reads
  // health() instead; it leaves the note to the recheck when one is due.
  // Writes at most once per OptimizerVolumeState::kRenewMs; no file I/O.
  void NoteUnavailable() const;

  // Whether the daemon answers and this process nevertheless has been without
  // its cache volume for longer than a start or a purge takes.
  bool VolumeUnavailable() const {
    return health() == DaemonHealth::kReady &&
           volume_state_.failing_past_grace(monotonic_clock_());
  }
  OptimizerVolumeState* volume_state_for_testing() { return &volume_state_; }

  // The text StartupCheck() produced when its verdict left in-place
  // optimization off, whether or not the once-per-process latch let it be
  // announced; empty when the arm is ready.  Lets a caller name this
  // adapter's own cause.  Written by StartupCheck() and cleared by
  // ServingHealth() on a late recovery: read it right after StartupCheck().
  const GoogleString& startup_refusal() const { return startup_refusal_; }

  // Logs the start-up refusal once more, as a warning, through the same
  // handler; nothing when the start-up check left the arm ready or found no
  // daemon configured.  For a serving child process, once its message
  // history is attached: the web server runs StartupCheck() in its parent,
  // before that buffer exists, so the first line never reaches the admin
  // console.  At most once per distinct text per process.
  void ReannounceStartupRefusal();

  // The bound client library, or nullptr when there is none.  Borrowed.
  const DaemonAbi* abi() const { return abi_.get(); }

  // The shared cache handle this process records through, opening it on first
  // use.  Returns nullptr unless health() is kReady.
  //
  // OPENED HERE, NOT AT STARTUP, and the difference is the fork.  The startup
  // check runs in the server's parent process and closes the volume again
  // precisely so that no child inherits a handle it never asked for.  A
  // request-serving process opens its own and keeps it -- until the daemon
  // replaces its volume, when it opens the new one (see "a volume the daemon
  // replaced" below): the handle is per-process state, and there is no
  // correct way to have made it before the process existed.
  //
  // Thread-safe; at most one open is in flight per adapter however many
  // threads race for it, and a successful handle is opened exactly once
  // per volume the daemon has published.
  //
  // RETRIES ON A BOUNDED BACKOFF rather than latching on the first failure --
  // see kRecordCacheMaxAttempts.  Returns nullptr while the arm is between
  // attempts and after it has given up, so every caller still sees the same
  // two outcomes it always did; nothing blocks and nothing sleeps on a
  // request thread.  The volume-open lock held by another process of this
  // server is the same quiet nullptr: it counts no attempt, logs nothing,
  // and is tried again after kVolumeOpenLockBusyRetryMs.
  void* RecordCache();

  // RecordCache() for a worker's start-up hook, where the open is off the
  // event loop and before any request: a held volume-open lock is waited
  // for up to kVolumeOpenLockStartupWaitMs instead of answered with
  // nullptr, so workers that start together all end with a handle.  A lock
  // still held after the budget behaves like RecordCache()'s busy try.
  void* RecordCacheAtWorkerStart();

  // RecordCache() for a request thread (the Apache and IIS serve and record
  // factories).  Same result in steady state, but without taking the lock:
  // the published handle is returned directly.  When nothing usable is
  // published it performs the open on the calling thread as RecordCache()
  // does, EXCEPT that if another thread is already inside an open (or
  // closing), it returns nullptr at once instead of waiting, so the request
  // goes to the origin.  RecordCache() keeps its blocking contract for
  // callers that are not request threads and want the open to happen.
  void* RecordCacheForRequest();

  // Closes this process's volume handle if one is open, and clears it.  For
  // a port that tears workers down and wants the close -- and the storage
  // layer's background-thread joins that come with it -- to happen inside
  // the worker's own shutdown sequence rather than at adapter destruction.
  //
  // IDEMPOTENT: a second call is a no-op, and it is safe when no handle was
  // ever opened.  FINAL: afterwards RecordCache() returns nullptr and never
  // reopens.  Finality has its own flag rather than reusing the retry
  // schedule's "gave up" latch: giving up is an operator-visible failure, a
  // clean close is not, and nothing that later reports the one may mistake
  // it for the other.  The attempt counter and next-attempt time are left
  // alone because they cannot fire once the handle is closed.  THREAD-SAFE the same
  // way RecordCache() is: it takes record_cache_mutex_, the lock RecordCache
  // holds across the whole open, so a concurrent RecordCache() and
  // CloseRecordCache() cannot race on the handle -- one of them completes
  // first, and the loser either reopens nothing or has its fresh handle
  // closed.
  //
  // ~DaemonAdapter keeps closing a handle that is still open (ports that
  // never call this rely on the destructor), and never closes a second time
  // after this method has run.
  void CloseRecordCache();

  // The volume handle this process already holds, or nullptr when there is
  // none.  For ports whose caller must not wait: on nginx the caller is the
  // event-loop thread, and nothing on it may block.
  //
  // NEVER OPENS THE VOLUME: performs no volume open and consumes nothing from
  // the retry schedule -- the attempt counter, the next-attempt time and the gave-up
  // latch are untouched, and nothing is logged, so a following RecordCache()
  // behaves exactly as if the accessor had not been called.  NEVER WAITS: it
  // reads the handle off an atomic that RecordCache() publishes under its
  // mutex after a successful open, so it returns promptly even while another
  // thread sits inside a slow open with record_cache_mutex_ held.  After
  // CloseRecordCache() it returns nullptr, and so it does from the moment a
  // replaced volume is noticed until RecordCache() has opened the new one.
  // To notice, it reads the daemon's generation file -- one small file beside
  // the volume -- once per kVolumeGenerationCheckIntervalMs, and once more
  // for each caller that arrives while that read is in flight; on a port
  // whose caller is an event loop that read runs on the loop, so a cache
  // directory on a file system that hangs would stall it for that read.
  // Callers that need the open to
  // happen call RecordCache() instead; this accessor only reports what
  // already is.
  //
  // Unlike RecordCache() it does not consult health(): it reports what was
  // published, and a caller that must honour the health verdict checks it
  // first, as both recorder factories do.
  //
  // The handle is BORROWED, and this accessor is a report, not a lease:
  // nothing here keeps it open.  CloseRecordCache() and ~DaemonAdapter
  // invalidate it, and a holder that outlives either -- a recorder keeps the
  // handle until DoneAndSetHeaders -- uses a closed handle.  A port that
  // closes at worker exit must have finished or joined every holder before
  // it closes.
  void* RecordCacheIfOpen() const;

  // ---- a volume the daemon replaced ---------------------------------------
  //
  // A full cache purge makes the daemon delete its volume file and create a
  // new one.  A process that keeps the handle it opened before keeps the
  // DELETED file: it records originals nobody reads, never sees what the
  // daemon writes into the new file, and can go on serving copies the purge
  // was meant to drop.  The daemon publishes every replacement by rewriting
  // "<volume path>.gen" with a new number, and this adapter reads that file
  // at most once per kVolumeGenerationCheckIntervalMs per process.
  //
  // THE RULE IS TO FAIL CLOSED.  Whenever it is not certain that a handle is
  // on the daemon's current volume, no handle is handed out and requests are
  // answered by the origin, which is always safe.
  //
  // A HANDLE IS HELD AGAINST A NUMBER.  The number is read just before the
  // open and again just after it; the handle is handed out only when both
  // reads answered and agree.  While the number cannot be read nothing is
  // opened, and a handle whose number moved during its open was never
  // handed out, so it is closed at once and the open is tried again.
  //
  // WHEN THE NUMBER MOVED, in this order:
  //   1. RecordCacheIfOpen() returns nullptr from that moment;
  //   2. the next RecordCache() decides again under its lock.  A number that
  //      was read and differs is a replacement; a number that was read and
  //      is the handle's own puts the handle back in use; a read that gave
  //      no answer changes nothing -- the handle stays out of use and the
  //      question is asked again one interval later;
  //   3. on a replacement the old handle is set aside and the volume is
  //      opened again on the ordinary retry schedule.  Set-aside handles are
  //      closed only by CloseRecordCache() and the destructor: a recorder
  //      borrows the handle until its response is complete, so closing one
  //      earlier could pull a mapping out from under a request.  A failed
  //      reopen stays closed; it never falls back to the old handle.
  //
  // WHEN THE NUMBER CANNOT BE READ and nothing has been detected -- the file
  // is there but could not be opened, or does not hold a complete number --
  // nothing is decided: the handle in use stays in use and the next look
  // asks again.  Only a number that was read and differs from the handle's
  // own is a replacement.
  //
  // EVERY OPEN LOOKS BEFORE AND AFTER.  Every open in a serving process -- a
  // process's first as much as a reopen -- asks the daemon for the size it
  // publishes NOW (not the one this server read when it started) and attaches
  // to the volume of that size.  The attach creates nothing, so other files
  // beside that volume do not matter, whether they were there before or
  // appear during the open: after a resize without a purge the old file lies
  // beside the new one.  Those looks and the open between them run under one
  // lock per cache directory (VolumeOpenLock in the .cc).
  //
  // After the open it looks once more.  If a volume file that was there is
  // gone or is another file, or the daemon publishes other values, the handle
  // may be on a volume the daemon has left: it is closed without ever having
  // been handed out.
  //
  // WHEN THERE IS NOTHING TO USE YET -- no published size, no readable
  // generation, no volume file, none of the published size, a busy or damaged
  // one, or one replaced during the open -- the process tries again every
  // kRecordCacheMaxBackoffMs for as long as it takes, with one log line.
  // Nothing on disk is created or removed.  A process that is not PERMITTED
  // to look takes the bounded schedule of kRecordCacheMaxAttempts instead.
  //
  // When the configured path is a directory the volume file cannot be told
  // from the other files in it.  No supported configuration has that shape.
  // There a first open is made unchecked, as it always was, and there is no
  // reopen: the process stops using the cache at the first replacement,
  // with one error line.
  //
  // A SECOND PURGE WHILE A PROCESS IS REOPENING AFTER THE FIRST.  Where this
  // process's open falls decides what happens; each window is a few
  // milliseconds wide, and each ends safe and logged:
  //   1. the open and the look after it come before the daemon deletes the
  //      file: the handle is handed out, and the next check sees the newer
  //      number and sets it aside like any replaced volume (one info line);
  //   2. the open or the look after it finds no file, or another file under
  //      the name: nothing is used, and the process tries again after its
  //      pause (one warning);
  //   3. the look before the open already saw the second purge's file but
  //      the first purge's number: the handle is handed out on the CURRENT
  //      file, and the next check sets it aside and opens the same file
  //      again.  Harmless, but it spends one of the kMaxVolumeReplacements
  //      and leaves a second mapping of the live file until the process
  //      ends (one info line).
  // A daemon that replaced its volume without publishing a new number is
  // not noticed at all.
  //
  // THE BOUND, and what it costs.  Each set-aside handle keeps one deleted
  // volume file open and mapped, so its disk space and this process's
  // address space for it are held until the process ends.  The bound is per
  // adapter, and a server has one adapter per distinct socket and volume
  // pair: the server blocks, virtual hosts or sites that name the same pair
  // share one.  Each adapter follows the daemon through
  // kMaxVolumeReplacements replacements; the next one sets the handle aside
  // like the others and then stops: nothing is handed out any more,
  // in-place optimization is off for every host on that adapter in this
  // process until it ends, and one error line says so.  At that point it
  // holds kMaxVolumeReplacements + 1 replaced volumes.  Disk: up to five
  // times the configured cache size on the host, whatever the number of
  // processes and hosts (they all hold the same deleted files).  Address
  // space: up to five times the cache size per adapter, in each worker
  // process.
  static constexpr int64_t kVolumeGenerationCheckIntervalMs = 1000;
  static constexpr int kMaxVolumeReplacements = 4;

  // Reads the generation the daemon has published for the volume at
  // `volume_path`: the decimal number in "<volume_path>.gen".  Returns true
  // when the answer is KNOWN, with it in *generation: the number in the
  // file, or 0 when the file does not exist (a daemon that has never
  // replaced its volume has not written one).  Returns false, with
  // *generation 0, when the answer is UNKNOWN: the file exists but could not
  // be opened or read, or does not hold a number followed by a newline (a
  // carriage return before the newline is accepted).
  static bool ReadVolumeGeneration(StringPiece volume_path,
                                   uint64_t* generation);

  // When the daemon last replaced its volume (a purge of the whole cache),
  // as the handle this process holds knows it: the time "<volume_path>.gen"
  // was last written, in milliseconds since the epoch, read when the handle
  // was opened.  0 while no handle was opened or the daemon has never
  // replaced its volume.  A time that could not be read counts as the
  // moment of the open, so nothing older than the open passes for newer
  // than the replacement.  Never decreases.  One atomic load: no lock, no
  // file.
  //
  // For the purge fences: a response that was on its way while the cache
  // was emptied started before this time, and is not stored into the new
  // volume.
  int64_t VolumeReplacedAtMs() const {
    return volume_replaced_at_ms_.load(std::memory_order_acquire);
  }

  bool configured() const {
    return !socket_path_.empty() && !volume_path_.empty();
  }

  const GoogleString& socket_path() const { return socket_path_; }
  const GoogleString& volume_path() const { return volume_path_; }

  // Applies this module's fixed RAM-tier floor and the INHERITED volume size
  // to a config the daemon has just initialised.  `inherited_size` must be a
  // size the daemon published; passing 0 is a programming error and is
  // rejected rather than defaulted.
  static bool ApplyInheritedSizing(PsCacheConfig* config,
                                   uint64_t inherited_size);

  // The daemon volume files present for `volume_path`.
  //
  // The daemon names its volume `<stem>-<format>-<geohash>`, so a
  // geometry-sensitive rename shows up as a SECOND file beside the configured
  // stem rather than as an error.  Counting them before and after an open is
  // what turns "did we land on the daemon's file" into an observation instead
  // of an assumption.  Both the stem-prefix and inside-the-directory shapes
  // are scanned because the configured path may be either.
  static std::vector<GoogleString> VolumeFiles(StringPiece volume_path);

  // Overrides the library binder and the library path.  Test seam only.
  void set_abi_loader(AbiLoader loader) { abi_loader_ = std::move(loader); }
  void set_library_path(StringPiece path) { path.CopyToString(&library_path_); }

  // Overrides the retry schedule's clock.  Test seam only.
  void set_monotonic_clock(MonotonicClock clock) {
    monotonic_clock_ = std::move(clock);
  }

  // Forget every condition announced so far.  Tests only: the latch is
  // process-wide by design, and a test binary is one process.
  static void ResetAnnouncementsForTesting();

  // Forget every latched probe verdict, and restore the latch interval to
  // its default.  Tests only: the latch is process-wide by design, and a
  // test binary is one process.
  static void ResetSocketVerdictsForTesting();

  // Overrides the probe verdict latch interval.  Tests only.
  static void SetSocketVerdictLatchMsForTesting(int64_t latch_ms);

  // Makes every volume-open lock acquisition answer "unsupported"
  // process-wide, so opens run exactly as they did before the lock
  // existed.  Tests only.
  static void SetVolumeOpenLockDisabledForTesting(bool disabled);

  // Holds the volume-open lock for `volume_path` in *out, playing a
  // sibling process or thread that is opening the volume.
  // Release by resetting the slot; the slot type is opaque because the
  // lock's class lives in an anonymous namespace in the .cc.  Tests only.
  using VolumeOpenLockSlot = std::shared_ptr<void>;
  static bool HoldVolumeOpenLockForTesting(StringPiece volume_path,
                                           VolumeOpenLockSlot* out);

 private:
  // ServingHealth() without its note.
  DaemonHealth RecheckedHealth() const;

  // `deadline_budget_ms` bounds the wait on a backlogged listener or a busy
  // pipe.  Only a probe given the full kSocketConnectDeadlineMs records the
  // deadline latch.
  static bool SocketAnswers(StringPiece path, GoogleString* error,
                            int64_t deadline_budget_ms = 2000);

  // The body of RecordCache(); the caller holds record_cache_mutex_.
  void* RecordCacheLocked(int64_t lock_wait_ms);

  DaemonStartupStatus Resolve(GoogleString* error);

  // Milliseconds on the process's steady clock.  The production clock.
  static int64_t MonotonicNowMs();

  // How long to wait after `attempts` consecutive failures: the first
  // backoff doubled each time and then capped.
  static int64_t BackoffMsAfter(int attempts);

  // Whether the daemon has replaced its volume since this process opened
  // the handle it holds.  Reads the generation file once per
  // kVolumeGenerationCheckIntervalMs; in between it answers from the last
  // read that FINISHED.  A caller that arrives while another thread's read
  // is in flight reads the file itself, so nobody is told "not replaced" by
  // a read whose answer is not in yet.  Takes no lock and never opens the
  // VOLUME, so the accessor that must not wait can call it -- but the read
  // itself is one open, one small read and one close of a file beside the
  // volume, on the calling thread.  Once it has answered yes it keeps
  // answering yes until RecordCache() has decided under its lock.
  bool VolumeWasReplaced() const;
  // One read of the generation file, compared with the number the handle is
  // held against.  Sets the replaced flag when they differ.
  bool LookAtVolumeGeneration(int64_t now_ms) const;

  GoogleString socket_path_;
  GoogleString volume_path_;
  GoogleString library_path_;
  MessageHandler* handler_;
  AbiLoader abi_loader_;
  std::unique_ptr<DaemonAbi> abi_;
  // Mutable and atomic because ServingHealth() may store kReady on a request
  // thread while other request threads read the verdict through health().
  mutable std::atomic<DaemonHealth> health_{DaemonHealth::kNotConfigured};
  // Whether the kUnavailable verdict means only "the daemon was not running
  // yet", and is therefore retried by ServingHealth().  Set at exactly the
  // Resolve() exits that say so -- a lower published generation, no published
  // size, no volume of that size, a volume that is busy, damaged or cannot be
  // opened, published values that changed during the open, no answer on the
  // socket -- and written only inside Resolve(), before the adapter is
  // published to serving threads, so a plain bool is read safely on the request
  // path.
  bool unavailable_is_retryable_ = false;
  // Whether that verdict came from the volume and not from a daemon that did
  // not answer: then a daemon that answers does not yet mean that the volume
  // can be opened, and the recovery line does not claim it.  Written only
  // inside Resolve(), like unavailable_is_retryable_ above.
  bool volume_not_ready_ = false;
  // Why the daemon cannot be used, for the published state.  Set by Resolve()
  // and kept current by the recheck in ServingHealth().
  mutable std::atomic<OptimizerVolumeProblem> unavailable_problem_{
      OptimizerVolumeProblem::kNotAnswering};
  mutable OptimizerVolumeState volume_state_;
  // When ServingHealth() may next probe.  Claimed by compare-and-swap, so
  // one thread probes per interval; the others answer from the verdict.
  mutable std::atomic<int64_t> unavailable_retry_due_ms_{0};
  // The size the daemon published when the start-up check ran.  A serving
  // process's open asks the daemon again and looks at the disk before and
  // after (see "a volume the daemon replaced"); this one is used only where
  // that look is not possible, a configured path that is a directory.
  // Mutable because ServingHealth() refreshes it when a late recovery learns
  // the size the start-up check never saw -- on the success path only,
  // immediately before it publishes kReady, so exactly one thread ever
  // writes it.
  mutable uint64_t inherited_volume_size_ = 0;
  MonotonicClock monotonic_clock_;
  std::mutex record_cache_mutex_;
  void* record_cache_ = nullptr;
  // What RecordCacheIfOpen() reads: the handle, published under
  // record_cache_mutex_ after a successful open and cleared by
  // CloseRecordCache() and the destructor, so the accessor never has to take
  // the mutex to learn whether there is one.  The destructor's clear is
  // unsynchronized: destruction already requires every user to have
  // quiesced.
  std::atomic<void*> record_cache_published_{nullptr};
  // The retry schedule's state, all of it guarded by record_cache_mutex_.
  // Per-adapter and therefore per-process, which is the right scope: the
  // handle being opened is per-process state (see RecordCache), so a
  // process that is still racing the daemon's start must not be held off by
  // another one's history.
  int record_cache_attempts_ = 0;
  int64_t record_cache_next_attempt_ms_ = 0;
  // When RecordCache() may next try the volume-open lock after another
  // process of this server held it: a quiet, uncounted window, kept apart
  // from the schedule above because contention is not a condition.
  int64_t open_lock_retry_ms_ = 0;
  bool record_cache_gave_up_ = false;
  // Set by CloseRecordCache(), guarded by the same mutex.  Final: a closed
  // adapter never reopens.  Deliberately not the gave-up latch above.
  bool record_cache_closed_ = false;
  // The daemon's volume generation record_cache_ is held against: the number
  // read just before the open that produced it and read again, unchanged,
  // just after.  A handle is never published without one.
  mutable std::atomic<uint64_t> record_cache_generation_{0};
  // See VolumeReplacedAtMs().  Stored before the handle is published.
  std::atomic<int64_t> volume_replaced_at_ms_{0};
  // The next moment a read of the generation file is due.  Moved by
  // compare-and-swap, so one thread per interval starts the look.
  mutable std::atomic<int64_t> generation_next_check_ms_{0};
  // The reads of the generation file that are due-time looks and have not
  // finished.  While it is above zero the due time says nothing yet.
  mutable std::atomic<int> generation_looks_in_flight_{0};
  // Set by a read that found another generation.  While set,
  // RecordCacheIfOpen() hands out nothing.  Cleared only by RecordCache(),
  // under its lock, and only on a KNOWN answer: the handle was set aside,
  // or the number read is the handle's own after all.
  mutable std::atomic<bool> record_cache_replaced_{false};
  // When RecordCache() may next ask again after its own read of the
  // generation gave no answer.  Guarded by record_cache_mutex_, like the
  // three members below.
  int64_t replaced_recheck_ms_ = 0;
  // Handles to volumes the daemon has since replaced.  Kept open until
  // CloseRecordCache() or destruction, because a recorder may still hold
  // one.  Never more than kMaxVolumeReplacements + 1.
  std::vector<void*> retired_record_caches_;
  // How many replacements this process has seen.
  int volume_replacements_ = 0;
  // Set once a replacement has been seen: every open from then on is a
  // REOPEN, which needs the current-format volume file to be the only one.
  bool record_cache_reopening_ = false;
  // Set when the volume directory holds left-over files from an earlier cache
  // size.  Reported on the healthy path, where nothing else would mention it.
  GoogleString extra_volume_warning_;
  // Set when the daemon publishes no cache_dir_generation: a pre-H1 daemon on
  // the legacy layout.  Reported once on the healthy path, where the
  // tolerance would otherwise be invisible.
  bool legacy_generation_layout_ = false;

  // The text StartupCheck() logged when its verdict left in-place
  // optimization off; empty otherwise (including the healthy-path notes).
  // Repeated by ReannounceStartupRefusal(), and cleared by ServingHealth()
  // once a late recovery has made it no longer true.  Mutable for the same
  // reason inherited_volume_size_ is.
  mutable GoogleString startup_refusal_;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_ADAPTER_H_

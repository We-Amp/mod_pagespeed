// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The HTML cache circuit breaker: the first move of an invariant counter
// (one that correct code never moves) stops serving for that site, in every
// process that serves it and across restarts, until an operator re-arms it.
//
// THE CLASSES.  Two classes of invariant, each with the mode it drops the
// site to:
//
//   * "another client's content" (kContent): a stored page held a line a
//     stored page is never answered with (daemon_html_hit_forbidden_header),
//     or the library allowed a serve the credentialed policy forbids
//     (daemon_html_served_credentialed_refused).  The site drops to
//     report-only: no page and no Markdown copy is served, nothing stored.
//   * the hit path (kHitPath): a recording was started for a request the
//     cache answered (daemon_html_hit_recorded), or the library asked for a
//     validation the request ruled out (daemon_html_unexpected_validate).
//     The site drops from serve-cached-html to serve-variants: Markdown
//     copies keep being served.
//
// A site runs at the lower of its configured mode and the trip's
// (DaemonHtmlBreakerModeCap).  A later trip of the stronger class lowers it
// further; nothing raises it except a re-arm.
//
// THE RECORD.  One fixed-width record per site in a file beside the volume,
//
//   <volume_path>.html-trip.<site>
//
// holding a 64-bit GENERATION, the STATE (armed, hit path, content), the
// COUNTER that tripped it and the TRIP TIME, plus a checksum over those
// fields.  It is written as the per-site purge epoch file beside it is: the
// file is updated in place, never replaced or unlinked, under an exclusive
// OS advisory lock (fcntl F_SETLK on POSIX, LockFileEx on Windows) on one
// byte far past the record; readers take a shared lock on that byte; a
// process-wide mutex serialises this process's own uses (fcntl locks belong
// to the process).  Lock waits are bounded (about 2 s).
//
// READING IT FAILS CLOSED.  Only a missing file (ENOENT) is "not tripped"
// (armed, generation 0: the first install).  Every other outcome -- a
// permission or I/O error, a lock that cannot be taken in time, a short,
// long, malformed or checksum-failing record, a symbolic link -- reads as
// tripped at the strongest class (report-only) and counts
// daemon_html_breaker_file_unreadable.  An empty file (its creator has not
// written yet) is waited on for the lock's bound and then read as
// unreadable too.  A re-arm writes a cleared record; nothing ever unlinks
// the file, so after the first trip or re-arm it always exists.
//
// GENERATIONS.  Within one generation the state only rises: a trip is
// written as the larger of the stored state and its own, so a weaker trip
// never overwrites a stronger one, and a trip never changes the generation.
// A stronger trip over an earlier one moves the trip time forward (by at
// least a second), so every change of the record changes the pair below.
// Only a re-arm moves it, by one, and only by compare-and-clear: under the
// lock it clears the record only if it still holds the generation and trip
// time the operator named (as the console shows them), so a trip that
// landed after the operator looked makes the re-arm refuse.
//
// WHO WRITES.  A trip is written only by a process whose own invariant
// counter moved (NoteInvariant), never re-asserted from what a process read.
// The trip applies in that process's memory at once; the write follows
// (FlushPending, which may run on another thread).  A write that fails keeps
// the process tripped, counts daemon_html_trip_write_failed, logs once at
// error level, and is retried on every tick into the generation current
// then: the increment really happened, so a re-arm of an older trip does
// not cancel it.  Every process reads the record at creation and on its
// tick (OnTick) and adopts it as it is; a cleared record of a newer
// generation drops what it had adopted, and nothing it adopted is ever
// written back.
//
// WHO LOGS.  Only the process whose write changes the record logs, one
// error line per transition naming the site, the counter, the class and the
// generation; a process that learns of a trip from the file logs nothing.
// Each re-arm is logged once, by the process that made it.
//
// NO RECORD.  With no volume path (or a site that is not a site id) the
// breaker keeps the record in memory: it still trips, compares and re-arms
// for this process.  Such a configuration stores and serves nothing.
//
// The breaker is thread-safe.  state() is a lock-free read for the serve
// path; NoteInvariant takes a mutex and does no I/O; FlushPending, OnTick and
// Rearm do blocking file I/O and are serialised among themselves.

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_BREAKER_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_BREAKER_H_

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

class MessageHandler;
class Timer;
class Variable;

// Ordered: a larger state is a stronger trip.  Persisted in the record.
enum class DaemonHtmlBreakerState : uint8_t {
  kArmed = 0,
  kHitPath = 1,
  kContent = 2,
};

// The invariant counters.  The ids are persisted in the record: never
// renumber one.
enum class DaemonHtmlInvariant : uint8_t {
  kNone = 0,
  kHitForbiddenHeader = 1,
  kServedCredentialedRefused = 2,
  kHitRecorded = 3,
  kUnexpectedValidate = 4,
};
inline constexpr int kDaemonHtmlInvariantMax = 4;

// The class an invariant trips (kArmed for kNone).
DaemonHtmlBreakerState DaemonHtmlInvariantClass(DaemonHtmlInvariant counter);
// The counter's statistics name ("daemon_html_hit_forbidden_header"), or
// "none".
const char* DaemonHtmlInvariantName(DaemonHtmlInvariant counter);
// "armed", "hit-path" or "content".
const char* DaemonHtmlBreakerStateName(DaemonHtmlBreakerState state);

// The record.
struct DaemonHtmlTripRecord {
  uint64 generation = 0;
  DaemonHtmlBreakerState state = DaemonHtmlBreakerState::kArmed;
  DaemonHtmlInvariant counter = DaemonHtmlInvariant::kNone;
  int64 trip_time_s = 0;  // Unix seconds; 0 while armed.

  bool operator==(const DaemonHtmlTripRecord& o) const {
    return generation == o.generation && state == o.state &&
           counter == o.counter && trip_time_s == o.trip_time_s;
  }
};

// The record file's path, or empty when `volume_path` is empty or `site` is
// not 64 lowercase hex characters.
GoogleString DaemonHtmlTripPath(StringPiece volume_path, StringPiece site);

// The record's bytes, and the parser of them: false for anything but a
// whole, well-formed record whose checksum matches, a known state and a
// known counter, and an armed record that names no counter and no time.
GoogleString RenderDaemonHtmlTripRecord(const DaemonHtmlTripRecord& record);
bool ParseDaemonHtmlTripRecord(StringPiece bytes, DaemonHtmlTripRecord* out);
// The record's size in bytes.
size_t DaemonHtmlTripRecordBytes();

enum class DaemonHtmlTripRead {
  kOk,          // *record is the record
  kMissing,     // ENOENT: never tripped
  kUnreadable,  // any other outcome: fail closed
  // TryRead only: inconclusive, nothing learnt.
  kBusy,   // the lock (or this process's use of the file) is held now
  kEmpty,  // the file exists and holds nothing yet
};

// What an update is for.  kTrip may create the file, and reads an empty
// file as "nothing recorded yet".  kRearm never creates it (a missing file
// is "not tripped"), and reads an existing empty file as unreadable, as
// every reader does, so naming generation 0 and trip time 0 clears it.
enum class DaemonHtmlTripUpdate { kTrip, kRearm };

// Where the record lives.  The file store is the product's; tests wrap it
// to inject faults.
class DaemonHtmlTripStore {
 public:
  virtual ~DaemonHtmlTripStore() = default;
  // Under a shared lock, waited for.  An empty file is waited on (for the
  // lock's bound, the process's use of record files released in between)
  // only when `wait_for_empty`; otherwise, and after the wait, it is
  // unreadable.
  virtual DaemonHtmlTripRead Read(DaemonHtmlTripRecord* record,
                                  bool wait_for_empty) = 0;
  // Never waits: one attempt at the shared lock and one read.  kBusy or
  // kEmpty when that tells nothing.
  virtual DaemonHtmlTripRead TryRead(DaemonHtmlTripRecord* record) = 0;
  // Under an exclusive lock: reads the current record (`current_read` and
  // `current`, see DaemonHtmlTripUpdate for an empty or missing file), asks
  // `decide` for the record to write, and writes and flushes it when
  // `decide` returns true.  False, with nothing decided or with the decided
  // write not made, on any I/O or lock failure.
  virtual bool Update(
      DaemonHtmlTripUpdate kind,
      const std::function<bool(DaemonHtmlTripRead current_read,
                               const DaemonHtmlTripRecord& current,
                               DaemonHtmlTripRecord* next)>& decide) = 0;
};

// The record file at `path` (DaemonHtmlTripPath).
std::unique_ptr<DaemonHtmlTripStore> NewDaemonHtmlTripFileStore(
    const GoogleString& path);
// The record kept in memory (no volume path).
std::unique_ptr<DaemonHtmlTripStore> NewDaemonHtmlTripMemoryStore();

// What the console shows for a site.
struct DaemonHtmlBreakerStatus {
  // Whether the record lives in a file (false: in memory only).
  bool persisted = false;
  // The state this process runs at: the record's, this process's own trip
  // not yet written, or kContent while the record cannot be read.
  DaemonHtmlBreakerState state = DaemonHtmlBreakerState::kArmed;
  // The record as this process last read or wrote it.
  DaemonHtmlTripRecord record;
  // The record could not be read at the last attempt.
  bool unreadable = false;
  // A trip of this process that is not in the record yet, and what it is.
  bool write_pending = false;
  DaemonHtmlTripRecord pending;
};

enum class DaemonHtmlRearmOutcome {
  kRearmed,     // cleared; the record now holds generation + 1
  kNotTripped,  // nothing to clear: the record is armed
  kRefused,     // the record no longer holds the named generation and trip
  kFailed,      // the record, the purge or this process's trip could not
                // be written
};

struct DaemonHtmlRearmResult {
  DaemonHtmlRearmOutcome outcome = DaemonHtmlRearmOutcome::kFailed;
  // The record before the call (kRearmed: the trip that was cleared).
  DaemonHtmlTripRecord before;
  // The record after it.
  DaemonHtmlTripRecord after;
  // Whether the record before the call could not be read.
  bool before_unreadable = false;
  // One sentence for the operator.
  GoogleString message;
};

const char* DaemonHtmlRearmOutcomeName(DaemonHtmlRearmOutcome outcome);

// What an admin handler reaches: the breaker of the site it serves.
class DaemonHtmlBreakerControl {
 public:
  using RearmDone = std::function<void(const DaemonHtmlRearmResult&)>;
  virtual ~DaemonHtmlBreakerControl() = default;
  // In memory; no I/O.
  virtual DaemonHtmlBreakerStatus BreakerStatus() const = 0;
  // The mode name the site runs at now ("report-only", "serve-variants",
  // "serve-cached-html", "off").
  virtual const char* BreakerModeName() const = 0;
  // Re-arms (DaemonHtmlBreaker::Rearm) through the server's blocking runner
  // and calls `done` with the result, on whatever thread ran it.  To clear
  // a record that cannot be read, name generation 0 and trip time 0.
  virtual void RearmBreaker(uint64 generation, int64 trip_time_s,
                            RearmDone done) = 0;
};

class DaemonHtmlBreaker {
 public:
  struct Deps {
    // Where the record lives; a memory store when null.
    std::unique_ptr<DaemonHtmlTripStore> store;
    bool persisted = false;
    // Names the site in log lines (its host name and site id).
    GoogleString site_label;
    Timer* timer = nullptr;
    MessageHandler* handler = nullptr;
    // Counters; each may be null.
    Variable* tripped_hit_path = nullptr;
    Variable* tripped_content = nullptr;
    Variable* rearmed = nullptr;
    Variable* rearm_refused = nullptr;
    Variable* file_unreadable = nullptr;
    Variable* write_failed = nullptr;
  };

  // Reads nothing: the owner calls OnTick once before serving.
  explicit DaemonHtmlBreaker(Deps deps);
  ~DaemonHtmlBreaker();
  DaemonHtmlBreaker(const DaemonHtmlBreaker&) = delete;
  DaemonHtmlBreaker& operator=(const DaemonHtmlBreaker&) = delete;

  // The state this process runs at.  Lock-free, no I/O.
  DaemonHtmlBreakerState state() const {
    return state_.load(std::memory_order_acquire);
  }

  // A local increment of `counter`: unless a trip of this process of at
  // least that class is already waiting to be written, the trip applies in
  // memory now and waits to be written.  True when the caller must run
  // FlushPending (on a thread that may block).  No I/O.
  bool NoteInvariant(DaemonHtmlInvariant counter);

  // Writes this process's waiting trip, if any, as the larger of the stored
  // state and its own, into the record's current generation.  Blocking.
  void FlushPending();

  // The tick: writes a waiting trip (as FlushPending), then reads the
  // record and adopts it.  When the record's generation is not the one
  // adopted (a re-arm happened, whether or not this process ever saw the
  // trip), or adopting would lower the state from kContent, `refresh_fence`
  // runs first: the owner re-reads the site's purge epoch, so entries a
  // content re-arm purged are fenced before anything serves again, and
  // returns whether that read succeeded.  When it did not (or no hook is
  // given), nothing is adopted this tick.  Blocking.
  void OnTick(
      const std::function<bool()>& refresh_fence = std::function<bool()>());

  // A read that never waits, for a server that decides on its event thread
  // (nginx), run before a serve decision when a tick is due.  It can only
  // raise the state: a stronger trip in the record, or an unreadable one,
  // applies at once; nothing is ever lowered, adopted or written here.
  // False when it told nothing (the lock is held, the file is empty, or the
  // record is of another generation than the one adopted: a re-arm whose
  // adoption needs the purge epoch read, which is the tick's): the caller
  // must then not answer this request from the cache.  No wait.  When
  // given, *needs_tick says whether it told nothing because the record is
  // of another generation, so that only a tick (OnTick) can tell more.
  bool PeekRaise(bool* needs_tick = nullptr);

  // Compare-and-clear (see GENERATIONS).  A record that cannot be read is
  // cleared only for generation 0 and trip time 0, and counts as a content
  // trip.  Clearing a content trip first runs `purge_site`, and the record
  // is cleared only when it returns true (so the entries that existed at
  // the trip never serve again).  This process's own trip that is still
  // waiting to be written is written first, so the comparison sees it; if
  // that write fails and the record is armed, the answer is kFailed (not
  // kNotTripped), since the process stays tripped.  A trip that still waits
  // after the re-arm (one the record could not take, or one noted
  // meanwhile) survives and is written into the new generation.  Blocking.
  DaemonHtmlRearmResult Rearm(uint64 generation, int64 trip_time_s,
                              const std::function<bool()>& purge_site);

  DaemonHtmlBreakerStatus Status() const;

 private:
  // Recomputes state_ from the fields below.  Holds mutex_.
  void PublishLocked();
  // FlushPending's work.  Holds io_mutex_.
  void FlushPendingLocked();
  void Count(Variable* v);
  void LogTransition(const DaemonHtmlTripRecord& before,
                     const DaemonHtmlTripRecord& after);

  Deps deps_;
  std::atomic<DaemonHtmlBreakerState> state_{DaemonHtmlBreakerState::kArmed};

  // Serialises FlushPending, OnTick and Rearm.
  std::mutex io_mutex_;

  mutable std::mutex mutex_;
  // The record as last read or written by this process.
  DaemonHtmlTripRecord adopted_;
  bool unreadable_ = false;
  // A floor under the state, from what PeekRaise read or what a flush wrote
  // into a generation this process has not adopted yet: only raised there,
  // dropped when OnTick adopts.
  DaemonHtmlBreakerState floor_ = DaemonHtmlBreakerState::kArmed;
  // Moves with every raise of the floor, so OnTick drops only a floor that
  // was there before its read.
  uint64 floor_seq_ = 0;
  // This process's trip not yet in the record; `pending_seq_` changes with
  // every new one, so a write of an older one does not clear a newer.
  bool has_pending_ = false;
  DaemonHtmlTripRecord pending_;
  uint64 pending_seq_ = 0;
  // Logged once per streak of failed writes.
  bool write_failure_logged_ = false;
};

// The highest mode a site may run at in `state`.
//   kArmed: no limit (kServeCachedHtml); kHitPath: kServeVariants;
//   kContent: kReportOnly.
// Expressed as the RewriteOptions-independent rank the engine compares
// with: 3 serve-cached-html, 2 serve-variants, 1 report-only.
int DaemonHtmlBreakerModeRankCap(DaemonHtmlBreakerState state);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_BREAKER_H_

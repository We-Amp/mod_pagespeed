// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#ifndef PAGESPEED_SYSTEM_OPTIMIZER_VOLUME_STATE_H_
#define PAGESPEED_SYSTEM_OPTIMIZER_VOLUME_STATE_H_

#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"

namespace net_instaweb {

class Statistics;

// Why a process cannot use the optimizer's cache volume.  The numbers are
// published in optimizer_volume_reason and read by the admin console
// (console/src/lib/utils/optimizer-volume.ts): never renumber.
enum class OptimizerVolumeProblem {
  kNone = 0,
  kNotAnswering = 1,          // nothing answers on the optimizer's socket
  kMissing = 2,               // no volume of the published size
  kBusy = 3,                  // another process is opening or creating it
  kDamaged = 4,               //
  kNoPermission = 5,          // this process may not look at the volume
  kCannotOpen = 6,            // any other failed open; the log has the reason
  kNotPublished = 7,          // size or generation cannot be read
  kMismatch = 8,              // the two packages do not belong together
  kReplacedTooOften = 9,      // see DaemonAdapter::kMaxVolumeReplacements
  kMoved = 10,                // the configured directory is one it has left
  kLibraryUnusable = 11,      // the client library is missing or too old
  kHalfConfigured = 12,       // only one of the two paths is set
  kChangedWhileOpening = 13,  // the volume was replaced during the open
  kOpenToOthers = 14          // refused: other users have access to the file
};

// Whether this server's processes can use the optimizer's cache volume, in
// five gauges of the shared statistics:
//
//   optimizer_volume_attached_ms       last time a process had it open
//   optimizer_volume_failed_ms         last time a process could not use it
//   optimizer_volume_failing_since_ms  since when, 0 when none is known to
//   optimizer_volume_reason            why, with the last failure
//   optimizer_volume_gave_up_ms        last time a process that has stopped
//                                      trying said so
//
// All times are Unix milliseconds.  A process writes when its own state
// changes and then at most once per kRenewMs while it handles requests.  So a
// process that ended, however it ended, needs no cleanup: it stops renewing,
// and its failure ends once it is kStaleMs older than the last sign of a
// process that has the volume open.  The comparison is between the gauges, not
// with the clock: a server without requests keeps its last known state.
//
// A READER takes the state as failing when
//   failed_ms > 0 and failed_ms + kStaleMs > attached_ms,
// and as given up when that holds and gave_up_ms + kStaleMs > failed_ms.
//
// SEVERAL FAILING PROCESSES.  failing_since_ms ends with the recovery of the
// process that wrote the last failure, or with the first attached process that
// finds the failure over.  Another one that recovers leaves it: the last
// writer may still be failing.  A process that still fails puts its own start
// back at its next renewal.
//
// RELOAD AND RESTART.  The root process makes a new factory with a new
// statistics segment for each configuration (Apache's post_config, nginx's
// init_module), so the gauges start at 0 after a graceful reload as after a
// full restart.  Processes of the old configuration that still finish their
// requests write to the old segment, which nobody reads any more and which
// stays mapped in them until they end: only the root process unmaps it.  The
// root process itself never writes, because the statistics are added at child
// start.
//
// THE END OF A PROCESS.  The factory owns the statistics object, and no thread
// may write after it is deleted.  An Apache child that runs its static
// destructors deletes the factory there (~ApacheProcessContext), after it has
// stopped the tick threads and the purge refresher; when one does not stop in
// time, it leaves the factory, statistics included, to the process exit.
// nginx deletes the factory with the cycle pool, after its exit hook has
// joined the pools whose threads write.  IIS removes the statistics from this
// object, then waits a limited time for its tick threads and purge refreshes,
// and deletes the factory only when they have ended
// (IisProcessContext::Shutdown).
//
// THE WALL CLOCK CAN JUMP.  Each writer clears a time that lies in the future,
// so after a jump backwards a stale value neither keeps a failure up nor hides
// one for longer than one renewal.  The start of this process's own failure is
// kept on the monotonic clock.
//
// SEVERAL OPTIMIZER DIRECTORIES on one server share the gauges: one that fails
// shows as failing whatever the others do.
//
// Thread-safe.
class OptimizerVolumeState {
 public:
  using Clock = std::function<int64_t()>;

  static const char kAttachedMs[];
  static const char kFailedMs[];
  static const char kFailingSinceMs[];
  static const char kReason[];
  static const char kGaveUpMs[];

  static constexpr int64_t kRenewMs = int64_t{60} * 1000;
  static constexpr int64_t kStaleMs = int64_t{3} * 60 * 1000;
  // A failure that ends sooner is an ordinary start or purge.
  static constexpr int64_t kGraceMs = int64_t{2} * 60 * 1000;

  static void InitStats(Statistics* statistics);

  OptimizerVolumeState();
  OptimizerVolumeState(const OptimizerVolumeState&) = delete;
  OptimizerVolumeState& operator=(const OptimizerVolumeState&) = delete;

  // Starts writing to these statistics, with the state known so far.  Without
  // any, the state is only kept for this process.  They must have been through
  // InitStats and must outlive this object or be removed first.
  void AddStatistics(Statistics* statistics, int64_t monotonic_ms);
  void RemoveStatistics(Statistics* statistics);

  void NoteAttached(int64_t monotonic_ms);
  // `gave_up`: this process does not try again.
  void NoteFailing(OptimizerVolumeProblem problem, bool gave_up,
                   int64_t monotonic_ms);
  // Repeats the last state when that is due.
  void Renew(int64_t monotonic_ms);

  // Whether THIS process has been without the volume for kGraceMs, or has
  // given up.
  bool failing_past_grace(int64_t monotonic_ms) const;

  void set_wall_clock_for_testing(Clock clock);

 private:
  enum class State { kUnknown, kAttached, kFailing };

  void NoteLocked(State state, OptimizerVolumeProblem problem, bool gave_up,
                  int64_t monotonic_ms);
  void WriteLocked(Statistics* statistics, bool was_failing,
                   int64_t monotonic_ms);

  mutable std::mutex mu_;
  std::vector<Statistics*> statistics_;
  Clock wall_clock_;
  State state_ = State::kUnknown;
  OptimizerVolumeProblem problem_ = OptimizerVolumeProblem::kNone;
  bool gave_up_ = false;
  int64_t failing_since_monotonic_ms_ = 0;
  int64_t last_failed_wall_ms_ = 0;  // what this process last wrote
  int64_t next_renewal_ms_ = 0;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_OPTIMIZER_VOLUME_STATE_H_

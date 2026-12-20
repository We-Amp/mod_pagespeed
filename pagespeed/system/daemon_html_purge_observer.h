// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

// The seam between the shared admin purge (AdminSite::Purge) and the HTML
// cache engine, on its own so the system library can name it without
// depending on the engine.
//
// An admin purge is one of two scopes: a URL, or everything (a URL ending in
// "*").  The purge set itself is written by AdminSite::Purge, through the
// cache path's purge context; an observer adds what the purge set cannot
// reach: the entry the HTML cache stored for the URL in the optimizer's
// volume, or the per-site purge epoch beside that volume.  The admin response
// reports success only when the purge set AND every observer succeeded, so a
// purge an operator was told worked has reached both.  It also says what the
// observers did, combined over all of them (DaemonHtmlPurgeOutcome).

#ifndef PAGESPEED_SYSTEM_DAEMON_HTML_PURGE_OBSERVER_H_
#define PAGESPEED_SYSTEM_DAEMON_HTML_PURGE_OBSERVER_H_

#include <functional>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// What one observer did with one admin purge.  Ordered from weakest to
// strongest: the admin reply carries the strongest outcome over all the
// observers of the cache path that answered (CombineDaemonHtmlPurgeOutcomes),
// and kNotCleared when there are none.
enum class DaemonHtmlPurgeOutcome {
  // Nothing this observer can vouch for was removed: the removal did not
  // run, or it ran and found nothing for a host that is not one of the
  // observer's own configured names.
  kNotCleared = 0,
  // The removal ran and found nothing, for a host that is one of the
  // observer's own configured names: nothing was stored.
  kNoneStored = 1,
  // The removal ran and removed the entry, or the purge time of a purge of
  // everything was written.
  kCleared = 2,
  // The removal or the write ran and failed.
  kFailed = 3,
};

// "not_cleared", "none_stored", "cleared" or "failed": the name the admin
// reply gives the outcome.
const char* DaemonHtmlPurgeOutcomeName(DaemonHtmlPurgeOutcome outcome);

// The stronger of the two, in the order failed, cleared, none stored, not
// cleared.
DaemonHtmlPurgeOutcome CombineDaemonHtmlPurgeOutcomes(DaemonHtmlPurgeOutcome a,
                                                      DaemonHtmlPurgeOutcome b);

class DaemonHtmlPurgeObserver {
 public:
  // Called once with what the observer did, and with a short reason when
  // the outcome is kFailed (the observer could not carry the purge out; the
  // admin reply then reports failure).  May be called on another thread,
  // and before OnAdminPurge returns.
  using Done = std::function<void(DaemonHtmlPurgeOutcome outcome,
                                  const GoogleString& reason)>;

  virtual ~DaemonHtmlPurgeObserver() = default;

  // `url` is the purge as the admin gave it (for a global purge, the URL
  // ending in "*"); `now_ms` the time the purge set records for it.
  virtual void OnAdminPurge(StringPiece url, bool global, int64 now_ms,
                            Done done) = 0;
};

// The keys an admin purge of `url` adds to the purge set: the URL as given,
// and, when it differs, its normalised form -- the host lowercased and a
// default port (":80" for http, ":443" for https) removed, which is the form
// the HTML cache checks a stored entry under.  The normalised form is added
// only when it differs, so an already-normal URL takes one purge-set entry,
// not two.  A URL with a fragment also yields the normalised form without
// it, which is the form a stored file is checked under.  A URL that does not
// start with "http://" or "https://" yields only itself.
std::vector<GoogleString> DaemonHtmlPurgeKeys(StringPiece url);

// The normalised form alone (see above); `url` itself when it has no
// http or https scheme.
GoogleString DaemonHtmlNormalizePurgeUrl(StringPiece url);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_DAEMON_HTML_PURGE_OBSERVER_H_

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

//
// This contains some utilities for working with the critical_keys
// proto, and for updating support values. This is primarily used by
// CriticalSelectorFinder and CriticalImagesFinder.  These finders use the
// critical_keys proto to store a "support value" for each possible key (image
// URL or selector name) in the property cache.  When a beacon result arrives,
// the support for each critical key in the result is increased by
// support_interval.  When a new beacon is sent, existing support is decayed by
// multiplying by support_interval/(support_interval+1) and rounding down.  This
// means that a single key returned with a beacon will be considered critical
// until support_interval subsequent beacons have been injected.  Because
// support decays exponentially, repeated support for a key in multiple beacon
// results cause that key to be considered critical longer: two beacon results
// will expire after somewhat less than twice as long, three after rather less
// than three times as long, and so forth.
//
// Per page and kind of beacon there are two records: BeaconRequests, written
// by page views, and CriticalKeys, written when a report arrives. Neither
// writer changes the other's record; what follows from the two together is
// computed when they are read.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_FINDER_SUPPORT_UTIL_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_FINDER_SUPPORT_UTIL_H_

#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"

namespace net_instaweb {

// The amount of time after generating a nonce that we will accept it as valid.
// This keeps an attacker from accumulating large numbers of valid nonces to
// send many beacon responses at once.
const int64 kBeaconTimeoutIntervalMs = Timer::kMinuteMs;

// The number of valid beacons received that will switch from high frequency to
// low frequency beaconing.
const int64 kHighFreqBeaconCount = 3;

// The multiplier to apply to RewriteOptions::beacon_reinstrument_time_sec() to
// determine the low frequency beaconing interval. For example, the default
// value rebeaconing value is 5 seconds, so we will rebeacon every 5 seconds in
// high frequency mode, and every 500 seconds (~8 minutes) in low frequency
// mode.
const int64 kLowFreqBeaconMult = 100;

// The same for the critical-selector beacon. A page whose markup starts
// using a rule that matched nothing before is served without that rule in
// its inline CSS until a browser reports again, so the page is asked again
// sooner: after beacon_reinstrument_time_sec x 12 (a minute by default).
const int64 kCriticalSelectorLowFreqBeaconMult = 12;

// While requests are not answered, a page is asked less and less often: the
// interval doubles with each of them, up to beacon_reinstrument_time_sec times
// this for clients that look like browsers (a minute by default), and up to
// kLowFreqBeaconMult times for others.
const int64 kBrowserLaneMaxBeaconMult = 12;

// The number of candidate keys a page remembers that are no longer on the page
// and that no beacon result supports (or the page's own number of keys, if
// that is larger). A few let a page that alternates between variants settle
// on the union of their keys instead of looking changed on every view; the
// limit keeps a page whose keys differ on every view from keeping all of them.
const int64 kMaxStaleCandidateKeys = 100;

// The number of beacon nonces a page keeps pending at once. When all of them
// are live, the oldest is replaced by the next one handed out.
const int kMaxPendingNonces = 16;

class NonceGenerator;
class RewriteDriver;

enum BeaconStatus { kDoNotBeacon, kBeaconNoNonce, kBeaconWithNonce };

struct BeaconMetadata {
  BeaconMetadata() : status(kDoNotBeacon) {}
  BeaconStatus status;
  GoogleString nonce;
};

// The name of the BeaconRequests property in the cohorts that hold one.
extern const char kBeaconRequestsPropertyName[];

// Brings requests up to date with the reports that arrived and the time that
// passed: nonces that were answered are dropped, and those that timed out are
// dropped and counted as unanswered, unless a report arrived after they were
// handed out. To be called after reading the two records.
void SettleNonces(int64 now_ms, const CriticalKeys& reports,
                  BeaconRequests* requests);

// Starts requests for a page whose data has expired after ttl_ms: the reports
// that are still stored are not to be used any more.
void StartAfterExpiry(int64 now_ms, int64 ttl_ms, BeaconRequests* requests);

// Whether reports only holds what was there before the data of the page
// expired (see StartAfterExpiry).
bool ReportsPredateExpiry(const BeaconRequests& requests,
                          const CriticalKeys& reports);

// Checks whether nonce is one that requests has pending and that was not used
// before, and if so records it as used in reports.
bool AcceptNonce(int64 now_ms, StringPiece nonce,
                 const BeaconRequests& requests, CriticalKeys* reports);

// Records in reports that a complete report was accepted for the candidates in
// requests. To be called before its keys are merged.
void RecordCompleteReport(int64 now_ms, const BeaconRequests& requests,
                          CriticalKeys* reports);

// The number of valid reports on the present set of candidates.
int64 CurrentReportCount(const BeaconRequests& requests,
                         const CriticalKeys& reports);

// The candidate keys in requests.
StringSet CandidateKeys(const BeaconRequests& requests);

// Generate a list of the critical keys from a proto, storing it into keys.
// A key is considered critical if its support is at least support_percentage of the
// maximum possible support value (which ramps up as beacon results arrive).
// When support_percentage = 0, any support is sufficient; when
// support_percentage = 100 all beacon results must support criticality.
void GetCriticalKeysFromProto(int64 support_percentage,
                              const CriticalKeys& critical_keys,
                              StringSet* keys);

// Add support for new_set to existing support.  The new_set should be obtained
// from a fully-validated beacon result -- this means PrepareForBeaconInsertion
// should have been called if required, and the resulting nonce should have been
// checked.  If candidates is not NULL, keys that are not in it are ignored, so
// that a report cannot add keys of its own choosing.
void UpdateCriticalKeys(const StringSet* candidates, const StringSet& new_set,
                        int support_value, CriticalKeys* critical_keys);

// The same for critical selectors. When a reported candidate had no support,
// the report is news about the page: the count of agreeing reports restarts at
// 1 and the next page view is instrumented again, instead of waiting out the
// long interval.
void UpdateCandidateSupport(int64 now_ms, const StringSet& candidates,
                            const StringSet& matched, int support_value,
                            CriticalKeys* critical_keys);

// Which clients a request for a page belongs to.
enum BeaconLane {
  kBrowserLane,  // It looks like a browser opening the page.
  kOtherLane,    // Anything else, for example a crawler or a monitor.
  kNoLane,       // Never asked: a known crawler, or a page fetched in advance,
                 // which may never be shown.
};
BeaconLane GetBeaconLane(const RewriteDriver& driver);

// Whether the page should be instrumented now. In each lane a page is asked
// again after beacon_reinstrument_time_sec, and after low_freq_mult times as
// long once kHighFreqBeaconCount reports on the present candidates are in.
// Requests that are not answered make the interval longer (see
// kBrowserLaneMaxBeaconMult).
bool ShouldBeacon(const BeaconRequests& requests, const CriticalKeys& reports,
                  int64 low_freq_mult, const RewriteDriver& driver);

// If ShouldBeacon, adds a new nonce to requests and returns it in *result.
// If result->status != kDoNotBeacon, the caller should write requests back to
// the property cache using UpdateInPropertyCache.
void PrepareForBeaconInsertionHelper(const CriticalKeys& reports,
                                     int64 low_freq_mult,
                                     NonceGenerator* nonce_generator,
                                     RewriteDriver* driver,
                                     BeaconRequests* requests,
                                     BeaconMetadata* result);

// Adds keys to the candidates in requests. Returns true if any of them is new,
// which means that the reports so far do not describe the page any more. When
// the candidates change, those that are neither in keys nor supported by
// reports are forgotten once there are too many of them (see
// kMaxStaleCandidateKeys).
bool UpdateCandidateKeys(const StringSet& keys, const CriticalKeys& reports,
                         BeaconRequests* requests);

// Has the next client that looks like a browser asked whatever the interval.
// Other clients wait for their turn, so that one that fetches many variants of
// a page does not cause a write for each.
void AskNextBrowser(BeaconRequests* requests);

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_CRITICAL_FINDER_SUPPORT_UTIL_H_

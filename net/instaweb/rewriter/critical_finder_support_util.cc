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

#include "net/instaweb/rewriter/public/critical_finder_support_util.h"

#include <algorithm>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "base/logging.h"
#include "net/instaweb/public/global_constants.h"
#include "net/instaweb/rewriter/critical_keys.pb.h"
#include "net/instaweb/rewriter/public/request_properties.h"
#include "net/instaweb/rewriter/public/rewrite_driver.h"
#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "pagespeed/kernel/base/base64_util.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_hash.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/kernel/http/request_headers.h"
#include "pagespeed/kernel/util/nonce_generator.h"

namespace net_instaweb {

namespace {

using SupportMap = std::map<GoogleString, int>;

// Length of the nonces handed out by AddNonce: the first
// 11 web64 characters (66 bits) of an encoded 64-bit value. No nonce the
// server issues is longer than this.
const size_t kNonceSize = 11;

// *dest += addend, but capping at kint32max
inline void SaturatingAddTo(int32 addend, int32* dest) {
  int64 result = *dest;
  result += addend;
  *dest = (result > kint32max) ? kint32max : static_cast<int32>(result);
}

SupportMap ConvertCriticalKeysProtoToSupportMap(
    const CriticalKeys& critical_keys) {
  SupportMap support_map;
  // Start by reading in the support data.
  for (int i = 0; i < critical_keys.key_evidence_size(); ++i) {
    const CriticalKeys::KeyEvidence& evidence = critical_keys.key_evidence(i);
    if (!evidence.key().empty()) {
      // We aggregate here just in case of a corrupt duplicate entry.
      SaturatingAddTo(evidence.support(), &support_map[evidence.key()]);
    }
  }
  return support_map;
}

void WriteSupportMapToCriticalKeysProto(const SupportMap& support_map,
                                        CriticalKeys* critical_keys) {
  // Clean out the existing evidence and inject the fresh evidence.
  critical_keys->clear_key_evidence();
  for (const auto& entry : support_map) {
    CriticalKeys::KeyEvidence* evidence = critical_keys->add_key_evidence();
    evidence->set_key(entry.first);
    evidence->set_support(entry.second);
  }
}

// Decay a single support value by multiplying it by k / (k+1), rounding down.
// Fractional arithmetic done in int64 to avoid int overflow.
inline int Decay(int support_interval, int64 support_value) {
  support_value *= support_interval;
  support_value /= support_interval + 1;
  return support_value;
}

// Decay support, deleting elements whose support drops to 0.
void DecaySupportMap(int support_interval, SupportMap* support_map) {
  SupportMap::iterator next = support_map->begin(), end = support_map->end();
  while (next != end) {
    // We increment at the top of the loop so that we can erase curr
    // without invalidating next.  See:
    // http://stackoverflow.com/questions/2874441/deleting-elements-from-stl-set-while-iterating
    SupportMap::iterator curr = next++;
    // Multiply support_value by the fraction
    // support_interval / (support_interval + 1)
    // using int64 to avoid overflow.
    int support_value = Decay(support_interval, curr->second);
    if (support_value == 0 && curr->second > 0) {
      // Remove entry when its support falls to 0 (this will expire entries that
      // should not be candidates; if curr should still be a candidate, we will
      // re-insert it as part of beaconing).
      support_map->erase(curr);
    } else {
      curr->second = static_cast<int32>(support_value);
    }
  }
}

// Forget the candidate keys that are neither on the page now (in keys) nor
// supported by any beacon result, once there are more of them than the page
// has keys or kMaxStaleCandidateKeys, whichever is larger. A key that no beacon
// ever supported would otherwise stay forever. Keeping a few lets a page that
// alternates between variants settle on the union of their keys.
void ExpireStaleCandidates(const StringSet& keys, const CriticalKeys& reports,
                           StringSet* candidates) {
  const SupportMap support_map = ConvertCriticalKeysProtoToSupportMap(reports);
  StringVector stale;
  for (const GoogleString& candidate : *candidates) {
    SupportMap::const_iterator support = support_map.find(candidate);
    if (keys.find(candidate) == keys.end() &&
        (support == support_map.end() || support->second <= 0)) {
      stale.push_back(candidate);
    }
  }
  const size_t limit =
      std::max(static_cast<size_t>(kMaxStaleCandidateKeys), keys.size());
  if (stale.size() > limit) {
    for (const GoogleString& key : stale) {
      candidates->erase(key);
    }
  }
}

// The sizes are part of the hashed text, so that no two sets give the same.
uint64 Fingerprint(const StringSet& keys) {
  GoogleString text;
  for (const GoogleString& key : keys) {
    StrAppend(&text, IntegerToString(key.size()), ":", key);
  }
  return HashString<CasePreserve, uint64>(text.data(), text.size());
}

bool HasTimedOut(int64 now_ms, int64 timestamp_ms) {
  return timestamp_ms + kBeaconTimeoutIntervalMs < now_ms;
}

// Counts a request that was not answered, unless a beacon arrived since. One
// that was cut short has a count of its own.
void CountUnanswered(const BeaconRequests::PendingNonce& entry,
                     const CriticalKeys& reports, BeaconRequests* requests) {
  if (entry.timestamp_ms() >
      std::max(requests->unanswered_since_ms(), reports.last_cut_short_ms())) {
    BeaconRequests::Lane* lane = entry.browser()
                                     ? requests->mutable_browser_lane()
                                     : requests->mutable_other_lane();
    lane->set_unanswered(lane->unanswered() + 1);
  }
}

// Generate a nonce and record the existence of a beacon with that nonce sent at
// timestamp_ms, updating *nonce with the new value.
void AddNonce(const int64 timestamp_ms, bool browser,
              const CriticalKeys& reports, NonceGenerator* nonce_generator,
              BeaconRequests* requests, GoogleString* nonce) {
  CHECK(nonce_generator != nullptr);
  uint64 nonce_value = nonce_generator->NewNonce();
  StringPiece nonce_piece(reinterpret_cast<char*>(&nonce_value),
                          sizeof(nonce_value));
  Web64Encode(nonce_piece, nonce);
  if (nonce->size() > kNonceSize) {
    // Only keep the first 66 bits of nonce since original value is 64 bits.
    nonce->resize(kNonceSize);
  }
  BeaconRequests::PendingNonce* pending_nonce = nullptr;
  if (requests->pending_nonce_size() < kMaxPendingNonces) {
    pending_nonce = requests->add_pending_nonce();
  } else {
    // The list is full of live nonces: replace the oldest, whose beacon is
    // the least likely to still arrive. It counts as unanswered now, because
    // it will not be there to time out.
    for (int i = 0; i < requests->pending_nonce_size(); ++i) {
      BeaconRequests::PendingNonce* entry = requests->mutable_pending_nonce(i);
      if (pending_nonce == nullptr ||
          entry->timestamp_ms() < pending_nonce->timestamp_ms()) {
        pending_nonce = entry;
      }
    }
    CountUnanswered(*pending_nonce, reports, requests);
  }
  pending_nonce->set_timestamp_ms(timestamp_ms);
  pending_nonce->set_nonce(*nonce);
  pending_nonce->set_browser(browser);
}

bool HasWord(const RequestHeaders& headers, StringPiece name,
             StringPiece word) {
  ConstStringStarVector values;
  headers.Lookup(name, &values);
  for (const GoogleString* value : values) {
    if (value != nullptr && FindIgnoreCase(*value, word) != StringPiece::npos) {
      return true;
    }
  }
  return false;
}

// Browsers say what they fetch a page for in Sec-Fetch-Dest, but only on
// secure origins. On others we go by the headers that they send with a
// navigation and that simple clients leave out.
bool LooksLikeBrowserNavigation(const RequestHeaders& headers, bool is_http) {
  const char* dest = headers.Lookup1("Sec-Fetch-Dest");
  if (dest != nullptr) {
    return StringCaseEqual(dest, "document");
  }
  const char* upgrade = headers.Lookup1("Upgrade-Insecure-Requests");
  return is_http && !headers.Has("Sec-Fetch-Mode") &&
         !headers.Has("Sec-Fetch-Site") && !headers.Has("Sec-Fetch-User") &&
         !HasWord(headers, "X-Forwarded-Proto", "https") &&
         !HasWord(headers, "Forwarded", "proto=https") &&
         !HasWord(headers, "Forwarded", "proto=\"https") &&
         HasWord(headers, HttpAttributes::kAccept, "text/html") &&
         headers.Has("Accept-Language") && upgrade != nullptr &&
         StringPiece(upgrade) == "1";
}

bool HasRebeaconingKey(const RewriteOptions& options) {
  return options.IsDownstreamCacheIntegrationEnabled() &&
         options.IsDownstreamCacheRebeaconingKeyConfigured();
}

// Decays all support, and counts one more report in maximum_possible_support.
SupportMap DecayForNewReport(int support_value, CriticalKeys* critical_keys) {
  SupportMap support_map = ConvertCriticalKeysProtoToSupportMap(*critical_keys);
  DecaySupportMap(support_value, &support_map);
  int maximum_support =
      critical_keys->has_maximum_possible_support()
          ? Decay(support_value, critical_keys->maximum_possible_support())
          : 0;
  SaturatingAddTo(support_value, &maximum_support);
  critical_keys->set_maximum_possible_support(maximum_support);
  return support_map;
}

}  // namespace

const char kBeaconRequestsPropertyName[] = "beacon_requests";

void SettleNonces(int64 now_ms, const CriticalKeys& reports,
                  BeaconRequests* requests) {
  if (requests->unanswered_since_ms() != reports.last_accepted_ms()) {
    requests->set_unanswered_since_ms(reports.last_accepted_ms());
    if (requests->has_browser_lane()) {
      requests->mutable_browser_lane()->clear_unanswered();
    }
    if (requests->has_other_lane()) {
      requests->mutable_other_lane()->clear_unanswered();
    }
  }
  StringSet used;
  for (const CriticalKeys::UsedNonce& entry : reports.used_nonce()) {
    used.insert(entry.nonce());
  }
  BeaconRequests settled;
  for (const BeaconRequests::PendingNonce& entry : requests->pending_nonce()) {
    if (used.find(entry.nonce()) != used.end()) {
      continue;
    }
    if (!HasTimedOut(now_ms, entry.timestamp_ms())) {
      *settled.add_pending_nonce() = entry;
    } else {
      CountUnanswered(entry, reports, requests);
    }
  }
  requests->mutable_pending_nonce()->Swap(settled.mutable_pending_nonce());
}

void StartAfterExpiry(int64 now_ms, int64 ttl_ms, BeaconRequests* requests) {
  requests->Clear();
  // Not now_ms: with several servers on one cache a report can carry a time
  // that is a little behind.
  requests->set_reports_valid_from_ms(now_ms - ttl_ms);
}

bool ReportsPredateExpiry(const BeaconRequests& requests,
                          const CriticalKeys& reports) {
  return std::max(reports.last_accepted_ms(), reports.last_cut_short_ms()) <
         requests.reports_valid_from_ms();
}

bool AcceptNonce(int64 now_ms, StringPiece nonce,
                 const BeaconRequests& requests, CriticalKeys* reports) {
  if (nonce.empty() || nonce.size() > kNonceSize) {
    // Someone sent us a clearly bogus beacon result. A nonce longer than any
    // we issue is refused here rather than compared: ConstantTimeCompare below
    // runs for the length of its longer argument, once per pending entry, so
    // the sender must not get to choose that length. The length of a genuine
    // nonce is public, so returning early here reveals nothing.
    return false;
  }
  for (const CriticalKeys::UsedNonce& entry : reports->used_nonce()) {
    if (ConstantTimeCompare(nonce, entry.nonce())) {
      return false;
    }
  }
  for (const BeaconRequests::PendingNonce& entry : requests.pending_nonce()) {
    if (HasTimedOut(now_ms, entry.timestamp_ms()) ||
        !ConstantTimeCompare(nonce, entry.nonce())) {
      continue;
    }
    // Matched. Forget the used ones that time refuses by now.
    CriticalKeys kept;
    for (const CriticalKeys::UsedNonce& used : reports->used_nonce()) {
      if (!HasTimedOut(now_ms, used.timestamp_ms())) {
        *kept.add_used_nonce() = used;
      }
    }
    CriticalKeys::UsedNonce* used = kept.add_used_nonce();
    used->set_timestamp_ms(entry.timestamp_ms());
    used->set_nonce(entry.nonce());
    reports->mutable_used_nonce()->Swap(kept.mutable_used_nonce());
    return true;
  }
  return false;
}

void RecordCompleteReport(int64 now_ms, const BeaconRequests& requests,
                          CriticalKeys* reports) {
  if (reports->candidate_fingerprint() != requests.candidate_fingerprint()) {
    reports->set_candidate_fingerprint(requests.candidate_fingerprint());
    reports->clear_valid_beacons_received();
  }
  reports->set_last_accepted_ms(now_ms);
  reports->clear_cut_short_beacons();
}

int64 CurrentReportCount(const BeaconRequests& requests,
                         const CriticalKeys& reports) {
  return requests.candidate_fingerprint() == reports.candidate_fingerprint()
             ? reports.valid_beacons_received()
             : 0;
}

StringSet CandidateKeys(const BeaconRequests& requests) {
  return StringSet(requests.candidate().begin(), requests.candidate().end());
}

void GetCriticalKeysFromProto(int64 support_percentage,
                              const CriticalKeys& critical_keys,
                              StringSet* keys) {
  int64 support_threshold =
      (support_percentage == 0)
          ? 1
          : (support_percentage * critical_keys.maximum_possible_support());
  // Collect supported beacon results
  for (int i = 0; i < critical_keys.key_evidence_size(); ++i) {
    const CriticalKeys::KeyEvidence& evidence = critical_keys.key_evidence(i);
    // Do percentage conversion on support value using int64 to avoid overflow.
    int64 support = evidence.support();
    if (support * 100 >= support_threshold && !evidence.key().empty()) {
      keys->insert(evidence.key());
    }
  }
}

void UpdateCriticalKeys(const StringSet* candidates, const StringSet& new_set,
                        int support_value, CriticalKeys* critical_keys) {
  DCHECK(critical_keys != nullptr);
  SupportMap support_map = DecayForNewReport(support_value, critical_keys);
  for (const auto& s : new_set) {
    if (candidates == nullptr || candidates->find(s) != candidates->end()) {
      SaturatingAddTo(support_value, &support_map[s]);
    }
  }
  critical_keys->set_valid_beacons_received(
      critical_keys->valid_beacons_received() + 1);
  WriteSupportMapToCriticalKeysProto(support_map, critical_keys);
}

void UpdateCandidateSupport(int64 now_ms, const StringSet& candidates,
                            const StringSet& matched, int support_value,
                            CriticalKeys* critical_keys) {
  DCHECK(critical_keys != nullptr);
  SupportMap support_map = DecayForNewReport(support_value, critical_keys);
  bool newly_matching = false;
  for (const auto& s : matched) {
    if (candidates.find(s) != candidates.end()) {
      int32* support = &support_map[s];
      newly_matching |= (*support == 0);
      SaturatingAddTo(support_value, support);
    }
  }
  if (newly_matching) {
    critical_keys->set_valid_beacons_received(1);
    critical_keys->set_news_ms(now_ms);
  } else {
    critical_keys->set_valid_beacons_received(
        critical_keys->valid_beacons_received() + 1);
  }
  WriteSupportMapToCriticalKeysProto(support_map, critical_keys);
}

BeaconLane GetBeaconLane(const RewriteDriver& driver) {
  if (HasRebeaconingKey(*driver.options())) {
    // The cache in front of us decides which requests are asked.
    return kBrowserLane;
  }
  const RequestHeaders* headers = driver.request_headers();
  if (driver.request_properties()->IsBot() ||
      (headers != nullptr &&
       (HasWord(*headers, "Sec-Purpose", "prefetch") ||
        HasWord(*headers, HttpAttributes::kPurpose, "prefetch")))) {
    return kNoLane;
  }
  return headers != nullptr &&
                 LooksLikeBrowserNavigation(
                     *headers, driver.google_url().SchemeIs("http"))
             ? kBrowserLane
             : kOtherLane;
}

bool ShouldBeacon(const BeaconRequests& requests, const CriticalKeys& reports,
                  int64 low_freq_mult, const RewriteDriver& driver) {
  // When downstream cache integration is enabled, and there is a rebeaconing
  // key already specified in the config, we should only rebeacon when there
  // is a matching key in the beacon requesting header.
  if (HasRebeaconingKey(*driver.options())) {
    return driver.options()->MatchesDownstreamCacheRebeaconingKey(
        driver.request_headers()->Lookup1(kPsaShouldBeacon));
  }
  const BeaconLane beacon_lane = GetBeaconLane(driver);
  if (beacon_lane == kNoLane) {
    return false;
  }
  const bool browser = beacon_lane == kBrowserLane;
  const BeaconRequests::Lane& lane =
      browser ? requests.browser_lane() : requests.other_lane();
  if (!lane.has_last_ask_ms() ||
      (reports.has_news_ms() && reports.news_ms() != lane.news_seen_ms())) {
    return true;
  }
  int64 mult = 1;
  const int64 max_mult =
      browser ? kBrowserLaneMaxBeaconMult : kLowFreqBeaconMult;
  // A report that was cut short does not help the page either.
  const int64 unanswered = lane.unanswered() + reports.cut_short_beacons();
  for (int64 i = 0; i < unanswered && mult < max_mult; ++i) {
    mult *= 2;
  }
  mult = std::min(mult, max_mult);
  if (CurrentReportCount(requests, reports) >= kHighFreqBeaconCount) {
    mult = std::max(mult, low_freq_mult);
  }
  // TODO(jmaessen): Add noise to inter-beacon interval.  How? Currently first
  // visit to page after the interval will beacon.
  return driver.timer()->NowMs() >=
         lane.last_ask_ms() +
             mult * driver.options()->beacon_reinstrument_time_sec() *
                 Timer::kSecondMs;
}

void PrepareForBeaconInsertionHelper(const CriticalKeys& reports,
                                     int64 low_freq_mult,
                                     NonceGenerator* nonce_generator,
                                     RewriteDriver* driver,
                                     BeaconRequests* requests,
                                     BeaconMetadata* result) {
  result->status = kDoNotBeacon;
  CHECK(requests);
  if (!ShouldBeacon(*requests, reports, low_freq_mult, *driver)) {
    return;
  }

  if (driver->options()->IsDownstreamCacheIntegrationEnabled() &&
      !driver->options()->IsDownstreamCacheRebeaconingKeyConfigured()) {
    // Note that we do not put out this message on a per request basis, because
    // it will clutter up the logs. Instead we do it only once every beaconing
    // interval.
    driver->message_handler()->Message(
        kWarning,
        "You seem to have downstream caching configured on your server. "
        "DownstreamCacheRebeaconingKey should also be set for this to work "
        "correctly. Refer to "
        "https://modpagespeed.com/doc/"
        "downstream-caching#beaconing "
        "for more details.");
  }
  int64 now_ms = driver->timer()->NowMs();
  const bool browser = GetBeaconLane(*driver) == kBrowserLane;
  BeaconRequests::Lane* lane = browser ? requests->mutable_browser_lane()
                                       : requests->mutable_other_lane();
  lane->set_last_ask_ms(now_ms);
  lane->set_news_seen_ms(reports.news_ms());
  AddNonce(now_ms, browser, reports, nonce_generator, requests, &result->nonce);
  result->status = kBeaconWithNonce;
}

bool UpdateCandidateKeys(const StringSet& keys, const CriticalKeys& reports,
                         BeaconRequests* requests) {
  // Reports are only counted for candidates; other keys in them are ignored,
  // which avoids DoSing the pcache.
  StringSet candidates = CandidateKeys(*requests);
  const size_t old_size = candidates.size();
  candidates.insert(keys.begin(), keys.end());
  if (candidates.size() == old_size) {
    return false;
  }
  ExpireStaleCandidates(keys, reports, &candidates);
  requests->clear_candidate();
  for (const GoogleString& candidate : candidates) {
    requests->add_candidate(candidate);
  }
  requests->set_candidate_fingerprint(Fingerprint(candidates));
  return true;
}

void AskNextBrowser(BeaconRequests* requests) {
  if (requests->has_browser_lane()) {
    requests->mutable_browser_lane()->clear_last_ask_ms();
  }
}

}  // namespace net_instaweb

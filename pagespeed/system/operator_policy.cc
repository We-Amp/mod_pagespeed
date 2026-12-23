// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/operator_policy.h"

namespace net_instaweb {

namespace {

const char* const kWords[] = {"method", "console", "api", "whole"};

int BitFor(PurgeWay way) {
  switch (way) {
    case PurgeWay::kMethod:
      return kBlockPurgeMethod;
    case PurgeWay::kConsole:
      return kBlockPurgeConsole;
    case PurgeWay::kApi:
      return kBlockPurgeApi;
  }
  return kBlockPurgeWhole;
}

PurgeVerdict BlockedBy(PurgeWay way) {
  switch (way) {
    case PurgeWay::kMethod:
      return PurgeVerdict::kBlockedMethod;
    case PurgeWay::kConsole:
      return PurgeVerdict::kBlockedConsole;
    case PurgeWay::kApi:
      return PurgeVerdict::kBlockedApi;
  }
  return PurgeVerdict::kBlockedWhole;
}

PurgeVerdict Judge(int mask, PurgeWay way, bool whole) {
  if (whole && (mask & kBlockPurgeWhole) != 0) {
    return PurgeVerdict::kBlockedWhole;
  }
  return (mask & BitFor(way)) != 0 ? BlockedBy(way) : PurgeVerdict::kAllowed;
}

// What one level's value says about this purge.
PurgeVerdict JudgeSetting(const PurgeFacts& facts,
                          const PurgeFacts::Setting& setting) {
  const PurgeVerdict verdict = Judge(setting.mask, facts.way, facts.whole);
  if (verdict != PurgeVerdict::kAllowed || facts.way != PurgeWay::kConsole) {
    return verdict;
  }
  // Only an explicit "none" opens a public console to everyone: any other
  // list says nothing about console purges.
  const bool opened = setting.was_set && setting.mask == 0;
  return facts.console_is_public && !facts.request_is_local && !opened
             ? PurgeVerdict::kPublicConsole
             : PurgeVerdict::kAllowed;
}

}  // namespace

const KeywordList& BlockPurgesKeywords() {
  static const KeywordList kList = {kWords, 4};
  return kList;
}

bool BlocksWholePurge(int mask, PurgeWay way) {
  return Judge(mask, way, true /* whole */) != PurgeVerdict::kAllowed;
}

PurgeVerdict DecidePurge(const PurgeFacts& facts) {
  const PurgeFacts::Setting* setting = &facts.site;
  if (facts.way == PurgeWay::kApi || facts.server_wide_console) {
    setting = &facts.global;
  } else if (facts.way == PurgeWay::kMethod && !facts.whole &&
             facts.directory.was_set) {
    setting = &facts.directory;
  }
  const PurgeVerdict verdict = JudgeSetting(facts, *setting);
  if (verdict != PurgeVerdict::kAllowed) {
    return verdict;
  }

  if (facts.server_wide_console && !facts.whole) {
    for (const PurgeFacts::Setting& site : facts.url_sites) {
      const PurgeVerdict site_verdict = JudgeSetting(facts, site);
      if (site_verdict != PurgeVerdict::kAllowed) {
        return site_verdict;
      }
    }
  }

  // A site's value never reaches beyond the site: emptying a cache it shares
  // takes the global value and every other site's as well.
  if (facts.whole && facts.reaches_other_sites && !facts.server_wide_console &&
      facts.way != PurgeWay::kApi) {
    const PurgeVerdict global = Judge(facts.global.mask, facts.way, true);
    if (global != PurgeVerdict::kAllowed) {
      return global;
    }
    if (facts.other_site_refuses) {
      return PurgeVerdict::kBlockedWhole;
    }
  }
  return PurgeVerdict::kAllowed;
}

const char* PurgeVerdictName(PurgeVerdict verdict) {
  switch (verdict) {
    case PurgeVerdict::kAllowed:
      return "allowed";
    case PurgeVerdict::kBlockedMethod:
      return "method";
    case PurgeVerdict::kBlockedConsole:
      return "console";
    case PurgeVerdict::kBlockedApi:
      return "api";
    case PurgeVerdict::kBlockedWhole:
      return "whole";
    case PurgeVerdict::kPublicConsole:
      return "public_console";
  }
  return "whole";
}

bool IsPurgeRequest(StringPiece method, bool enable_cache_purge,
                    StringPiece purge_method) {
  return enable_cache_purge && !purge_method.empty() && method == purge_method;
}

}  // namespace net_instaweb

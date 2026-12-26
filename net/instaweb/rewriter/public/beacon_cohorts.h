// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#ifndef NET_INSTAWEB_REWRITER_PUBLIC_BEACON_COHORTS_H_
#define NET_INSTAWEB_REWRITER_PUBLIC_BEACON_COHORTS_H_

#include "net/instaweb/util/public/property_cache.h"

namespace net_instaweb {

// Where a page keeps its data for one kind of beacon. The two are separate
// because a cohort is always written as a whole: each has one kind of writer,
// so page views and reports do not undo each other's changes.
struct BeaconCohorts {
  // Written by page views (see BeaconRequests).
  const PropertyCache::Cohort* requests = nullptr;
  // Written by the beacon handler.
  const PropertyCache::Cohort* reports = nullptr;
};

}  // namespace net_instaweb

#endif  // NET_INSTAWEB_REWRITER_PUBLIC_BEACON_COHORTS_H_

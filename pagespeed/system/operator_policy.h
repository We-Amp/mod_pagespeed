// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.
//
// Whether a cache purge that arrives over the network is carried out, from
// the operator's BlockPurges setting.  A port collects the facts and sends
// the answer; the decision itself has no web-server type in it.  The flush
// file and other actions taken on the server itself never come here.

#ifndef PAGESPEED_SYSTEM_OPERATOR_POLICY_H_
#define PAGESPEED_SYSTEM_OPERATOR_POLICY_H_

#include <vector>

#include "pagespeed/kernel/base/keyword_mask.h"
#include "pagespeed/kernel/base/string_util.h"

namespace net_instaweb {

// The words of BlockPurges: a set bit means "refused".
enum PurgeKindBit {
  kBlockPurgeMethod = 1 << 0,   // a request with the configured PurgeMethod
  kBlockPurgeConsole = 1 << 1,  // purge or delete from an admin page
  kBlockPurgeApi = 1 << 2,      // the optimizer's HTTP API
  kBlockPurgeWhole = 1 << 3,    // the whole cache, by any of these ways
};

const KeywordList& BlockPurgesKeywords();

enum class PurgeWay { kMethod, kConsole, kApi };

struct PurgeFacts {
  // One level's value of BlockPurges: its mask, and whether it was set there
  // or at a level it inherits from.
  struct Setting {
    int mask = 0;
    bool was_set = false;
  };

  PurgeWay way = PurgeWay::kMethod;
  // The purge empties the whole cache; a URL that ends in * does.
  bool whole = false;
  // It comes from the server-wide console rather than a site's own.
  bool server_wide_console = false;

  Setting global;
  Setting site;
  // The value of the directory the URL is in (.htaccess, <Directory>,
  // location, match block), was_set only when one is set there.  It decides
  // about the purge method for a single URL and about nothing else.
  Setting directory;

  // A whole purge by this site would empty the cache of another site too,
  // and whether such a site's server-level value refuses it
  // (BlocksWholePurge).
  bool reaches_other_sites = false;
  bool other_site_refuses = false;

  // For one URL from the server-wide console: the values of the site that
  // answers and of the sites the caller asks for the URL's host, if any.
  // Each must allow the purge, as the global value must.
  std::vector<Setting> url_sites;

  // The console is public by configuration (PublicAdminAccess), and the
  // request was made on the server itself (AdminRequestIsLocal).
  bool console_is_public = false;
  bool request_is_local = false;
};

enum class PurgeVerdict {
  kAllowed,
  // Refused by the setting; the kind that refused it.
  kBlockedMethod,
  kBlockedConsole,
  kBlockedApi,
  kBlockedWhole,
  // Refused because the console is public, the request is not local, and no
  // server-level configuration says BlockPurges none.
  kPublicConsole,
};

PurgeVerdict DecidePurge(const PurgeFacts& facts);

// Whether a site's value refuses a whole purge that arrives by `way`.
bool BlocksWholePurge(int mask, PurgeWay way);

// The verdict's name in answers and logs: "allowed", the word of BlockPurges
// that refused, or "public_console".
const char* PurgeVerdictName(PurgeVerdict verdict);

// Whether a request with this method is a purge for the module.  Without
// EnableCachePurge or without a PurgeMethod no request is.
bool IsPurgeRequest(StringPiece method, bool enable_cache_purge,
                    StringPiece purge_method);

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_OPERATOR_POLICY_H_

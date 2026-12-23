// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

#include "pagespeed/system/operator_notices.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "pagespeed/kernel/base/keyword_mask.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/system/operator_policy.h"

namespace net_instaweb {

namespace {

// The texts in the order they first come up, with how many sites each has.
class Notices {
 public:
  void Add(bool warning, const GoogleString& before,
           const GoogleString& after) {
    auto it = std::find_if(lines_.begin(), lines_.end(), [&](const Line& line) {
      return line.before == before && line.after == after;
    });
    if (it == lines_.end()) {
      lines_.push_back({warning, before, after, 1});
    } else {
      ++it->sites;
    }
  }

  std::vector<OperatorNotice> Take() const {
    std::vector<OperatorNotice> notices;
    notices.reserve(lines_.size());
    for (const Line& line : lines_) {
      notices.push_back(
          {line.warning,
           StrCat(line.before, ": ", IntegerToString(line.sites),
                  line.sites == 1 ? " site" : " sites", line.after)});
    }
    return notices;
  }

 private:
  struct Line {
    bool warning;
    GoogleString before;
    GoogleString after;
    int sites;
  };
  std::vector<Line> lines_;
};

}  // namespace

std::vector<OperatorNotice> OperatorNotices(
    const std::vector<OperatorSettings>& sites) {
  Notices notices;
  for (const OperatorSettings& site : sites) {
    const int blocked = site.block_purges.mask;
    const GoogleString block_purges = StrCat(
        "BlockPurges ", KeywordMaskToString(blocked, BlockPurgesKeywords()));
    if (site.block_purges.was_set) {
      if (site.enable_cache_purge || blocked == 0) {
        notices.Add(false, block_purges, " (default: not set)");
      } else {
        notices.Add(true, block_purges,
                    ", no effect: EnableCachePurge is off, so nothing can be "
                    "purged over the network");
      }
      if ((blocked & kBlockPurgeApi) != 0 &&
          blocked != BlockPurgesKeywords().all()) {
        notices.Add(true, block_purges,
                    ", the word api has no effect here: start the optimizer "
                    "with --block-purges to block its API");
      }
    }
    const int ignored = site.ignored_client_directives;
    if (ignored != kDefaultIgnoredClientDirectives) {
      notices.Add(
          false,
          StrCat("IgnoreClientDirectives ",
                 KeywordMaskToString(ignored, ClientDirectiveKeywords())),
          StrCat(" (default: ",
                 KeywordMaskToString(kDefaultIgnoredClientDirectives,
                                     ClientDirectiveKeywords()),
                 ")"));
    }
    const int no_purge = kBlockPurgeMethod | kBlockPurgeConsole;
    if ((ignored & kIgnoreReloadHtml) != 0 &&
        (!site.enable_cache_purge || (blocked & no_purge) == no_purge)) {
      notices.Add(true, "A stored page stays until it expires",
                  StrCat(": reloads are ignored and purges are not possible "
                         "over the network. ",
                         site.flush_file_off
                             ? "To empty the cache, remove the "
                               "CacheFlushFilename line, reload the server "
                               "(on IIS, recycle the application pool) and "
                               "then touch cache.flush in the FileCachePath "
                               "directory"
                             : "Touch cache.flush in the FileCachePath "
                               "directory to empty the cache"));
    }
    if (site.public_admin_access && site.enable_cache_purge &&
        (blocked & kBlockPurgeConsole) == 0) {
      if (site.block_purges.was_set && blocked == 0) {
        notices.Add(true, "PublicAdminAccess on with BlockPurges none",
                    ": everyone who can open the console can purge");
      } else {
        notices.Add(false, "PublicAdminAccess on",
                    ": the console purges only for requests made on this "
                    "server itself. If a proxy on this server passes requests "
                    "on without a forwarding header such as X-Forwarded-For, "
                    "set BlockPurges console");
      }
    }
    if (!site.honor_csp) {
      notices.Add(true, "HonorCsp off",
                  ": optimizations that a page's Content-Security-Policy "
                  "refuses are applied anyway");
    }
  }
  return notices.Take();
}

}  // namespace net_instaweb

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

#ifndef PAGESPEED_SYSTEM_SYSTEM_SERVER_CONTEXT_H_
#define PAGESPEED_SYSTEM_SYSTEM_SERVER_CONTEXT_H_

#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/server_context.h"
#include "pagespeed/kernel/base/abstract_mutex.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/writer.h"
#include "pagespeed/kernel/util/copy_on_write.h"
#include "pagespeed/system/admin_site.h"
#include "pagespeed/system/daemon_html_agent_class.h"
#include "pagespeed/system/daemon_html_latency.h"
#include "pagespeed/system/operator_policy.h"
#include "pagespeed/system/serve_host_names.h"
#include "pagespeed/system/webbotauth_service.h"

namespace net_instaweb {

class AsyncFetch;
class DaemonHtmlBreakerControl;
class DaemonReader;
class GoogleUrl;
class Histogram;
class QueryParams;
class PurgeSet;
class RewriteDriver;
class RewriteDriverFactory;
class RewriteOptions;
class RewriteStats;
class SharedMemStatistics;
class Statistics;
class SystemCachePath;
class SystemCaches;
class SystemRewriteDriverFactory;
class SystemRewriteOptions;
class UpDownCounter;
class UrlAsyncFetcherStats;
class Variable;

// Test-only: re-arms the once-per-process INFO notice about a leftover
// pagespeed.license file (see SystemServerContext::PostInitHook) so a test can
// observe it being logged.
void ResetStaleLicenseFileNoticeForTesting();

// A server context with features specific to a PSOL port on a unix system.
class SystemServerContext : public ServerContext {
 public:
  // Identifies whether the user arrived at an admin page from a
  // /pagespeed_admin handler or a /*_pagespeed_statistics handler.
  // The main difference between these is that the _admin site might in the
  // future grant more privileges than the statistics site did, such as flushing
  // cache.  But it also affects the syntax of the links created to sub-pages
  // in the top navigation bar.

  SystemServerContext(RewriteDriverFactory* factory, StringPiece hostname,
                      int port);
  ~SystemServerContext() override;

  void SetCachePath(SystemCachePath* cache_path);

  // Implementations should call this method on every request, both for html and
  // resources, to avoid serving stale resources.
  //
  // TODO(jmarantz): allow a URL-based mechanism to flush cache, even if
  // we implement it by simply writing the cache.flush file so other
  // servers can see it.  Note that using shared-memory is not a great
  // plan because we need the cache-invalidation to persist across server
  // restart.
  void FlushCacheIfNecessary();

  SystemRewriteOptions* global_system_rewrite_options();
  GoogleString hostname_identifier() { return hostname_identifier_; }

  // The name the admin JSON reports as "host": the server's host name, with
  // ":port" only when the server was configured with an explicit port (an
  // unset port is 0 and is not part of the name). hostname_identifier() stays
  // the statistics/shared-memory segment name.
  const GoogleString& display_host() const { return display_host_; }

  // A site the configuration maps to this context: a server block or a virtual
  // host.  Several virtual hosts can share one context.
  struct ConfiguredSite {
    ConfiguredHostNames names;
    // The ports it listens on; 0 stands for every port.
    std::vector<int> ports;
    // The site's own cache fragment, or "" when it is the one of
    // global_options().
    GoogleString cache_fragment;
    // Apache's main server, which only serves what no virtual host does.
    bool is_main_server = false;
  };

  // Told by a port that knows its sites while it reads the configuration, in
  // the order of the configuration.  Not to be changed after that.
  void AddConfiguredSite(const ConfiguredSite& site) {
    configured_sites_.push_back(site);
  }
  const std::vector<ConfiguredSite>& configured_sites() const {
    return configured_sites_;
  }

  // Increases with every context created in this process.  Ports create their
  // contexts while they read the configuration, so this follows its order.
  int64 creation_index() const { return creation_index_; }

  // Updates the PurgeSet with a new version.  This is called when the system
  // picks up (by polling or API) a new version of the cache.purge file.
  void UpdateCachePurgeSet(const CopyOnWrite<PurgeSet>& purge_set);

  // Initialize this SystemServerContext to set up its admin site.
  void PostInitHook() override;

  // SystemServerContext doesn't proxy HTML by default. Subclasses like
  // ApacheServerContext override this to return true when appropriate.
  bool ProxiesHtml() const override { return false; }

  // The web server this module runs in, reported to the admin console in
  // the `/config` answer as `server_type`: "apache", "nginx", "envoy" or
  // "iis", set by each port.  The base answers "" (not known).
  virtual StringPiece server_type() const { return StringPiece(); }

  // Creates the DaemonReader backing the admin console's /v1/daemon/*
  // endpoints (a read-only proxy to the optimizer daemon's management API).
  // Called once from PostInitHook(); the AdminSite takes
  // ownership.  The default implementation returns nullptr -- ports without
  // a daemon transport override nothing, and the endpoints then report the
  // daemon unreachable (502).
  virtual DaemonReader* NewDaemonReader();

  // The HTML cache circuit breaker of the site this server context serves,
  // for the admin console (its state and the re-arm action), or nullptr: no
  // engine (the option is off), or a port without one.  A port that builds
  // its engine on first use (Apache) builds it here as a request would.
  virtual DaemonHtmlBreakerControl* daemon_html_breaker_control() {
    return nullptr;
  }

  static void InitStats(Statistics* statistics);

  // The agent-class counters every port counts HTML page responses in
  // (daemon_html_agent_class.h), resolved from statistics() once in
  // ChildInit; null before then and when AgentClassCounters is off.
  const DaemonHtmlAgentClassCounters* agent_class_counters() const {
    return agent_class_counters_.get();
  }

  // The HTML cache latency histograms (daemon_html_latency.h), resolved from
  // statistics() once in ChildInit with the agent-class counters, whose
  // population they sample; null before then and when AgentClassCounters is
  // off.
  const DaemonHtmlLatencyHistograms* daemon_html_latency_histograms() const {
    return daemon_html_latency_histograms_.get();
  }

  // Web Bot Auth for this server: built at ChildInit() when the factory
  // SupportsWebBotAuth() and WebBotAuth is on, else null.
  const WebBotAuthService* web_bot_auth_service() const {
    return web_bot_auth_service_.get();
  }

  // Called by SystemRewriteDriverFactory::ChildInit.  See documentation there.
  virtual void ChildInit(SystemRewriteDriverFactory* factory);

  // Initialize this ServerContext to have its own statistics domain.  Must be
  // called after global_statistics has been created and had ::InitStats called
  // on it.
  void CreateLocalStatistics(Statistics* global_statistics,
                             SystemRewriteDriverFactory* factory);

  // The statistics of this server alone, or null without
  // CreateLocalStatistics(). statistics() returns them after ChildInit().
  Statistics* per_host_statistics() const { return split_statistics_.get(); }

  // Whether ChildInit() has been called yet.  Exposed so debugging code can
  // verify initialization proceeded properly.
  bool initialized() const { return initialized_; }

  // Normally we just fetch with the default UrlAsyncFetcher, generally curl,
  // but there are some cases where we need to do something more complex:
  //  - Local requests: requests for resources on this host should go directly
  //    to the local IP.
  //  - Custom fetch headers: before continuing with the fetch we want to add
  //    request headers.
  // Session fetchers allow us to make these decisions.  Here we may update
  // driver->async_fetcher() to be a special fetcher just for this request.
  void ApplySessionFetchers(const RequestContextPtr& req,
                            RewriteDriver* driver) override;

  // Accumulate in a histogram the amount of time spent rewriting HTML.
  // TODO(sligocki): Remove in favor of RewriteStats::rewrite_latency_histogram.
  void AddHtmlRewriteTimeUs(int64 rewrite_time_us);

  SystemCachePath* cache_path() { return cache_path_; }

  // The server-wide configuration's BlockPurges, without this site's own
  // value merged in.  The port sets it while it merges the two; a port with
  // one configuration level leaves it out, and the site's value is used.
  void set_server_wide_block_purges(const PurgeFacts::Setting& setting) {
    server_wide_block_purges_ = setting;
  }
  // The port cannot tell which other sites use this site's cache directory
  // (they run in other processes): a whole purge then needs the server-wide
  // value's consent too.
  void set_cache_path_may_be_shared(bool x) { cache_path_may_be_shared_ = x; }

  // Whether BlockPurges and PublicAdminAccess let this purge go on.
  // `request_options` are the options of the request itself, with those of
  // its directory; null when there are none, and not read for the console.
  // `url_sites` are for one URL from the server-wide console: the sites that
  // have a say in the URL's host.
  PurgeVerdict JudgePurge(
      PurgeWay way, bool whole, bool server_wide_console,
      const RewriteOptions* request_options, bool request_is_local,
      const std::vector<SystemServerContext*>& url_sites = {});

  // Counts a purge that is refused for `verdict`, and logs it: one line per
  // kind per minute, with the number since the line before.
  void NoteBlockedPurge(PurgeVerdict verdict);

  // Answers a request made with the PurgeMethod (IsPurgeRequest): purges
  // `url`, or refuses with a 403.
  void PurgeMethodRequest(StringPiece url,
                          const RewriteOptions* request_options,
                          AsyncFetch* fetch);

  // Hook called after all configuration parsing is done to support implementers
  // like ApacheServerContext that need to collapse configuration inside the
  // config overlays into actual RewriteOptions objects.  It will also compute
  // signatures when done, and by default that's the only thing it does.
  virtual void CollapseConfigOverlaysAndComputeSignatures();

  // Handler which serves PSOL console.
  // Note: ConsoleHandler always succeeds.
  void ConsoleHandler(const SystemRewriteOptions& options,
                      AdminSite::AdminSource source,
                      const QueryParams& query_params, AsyncFetch* fetch);

  // Displays recent Info/Warning/Error messages.
  void MessageHistoryHandler(const RewriteOptions& options,
                             AdminSite::AdminSource source,
                             const QueryParams& query_params,
                             AsyncFetch* fetch);

  // Handle a request for /pagespeed_admin/*, which is a launching
  // point for all the administrator pages including stats,
  // message-histogram, console, etc.
  // `own_serve_host`: the host this request's own site records its serves
  // under -- the port computes it with VouchedServeHost from the request's
  // own configuration record; "" (the default) shows a per-virtual-host
  // console no site's row of the optimizer's serve savings.
  // `request_is_local`: the request can only have been made on the server
  // itself (AdminRequestIsLocal, computed by the port); see
  // AdminSite::AdminPage.  The default counts it as not local.
  void AdminPage(bool is_global, const GoogleUrl& stripped_gurl,
                 const QueryParams& query_params, const RewriteOptions* options,
                 AsyncFetch* fetch, StringPiece request_body = StringPiece(),
                 StringPiece own_serve_host = StringPiece(),
                 bool request_is_local = false);

  // Handle a request for the legacy /*_pagespeed_statistics page, which also
  // serves as a launching point for a subset of the admin pages.  Because the
  // admin pages are not uniformly sensitive, an existing PageSpeed user might
  // have granted public access to /mod_pagespeed_statistics, but we don't
  // want that to automatically imply access to the server cache.
  void StatisticsPage(bool is_global, const QueryParams& query_params,
                      const RewriteOptions* options, AsyncFetch* fetch);

  AdminSite* admin_site() { return admin_site_.get(); }

  // Tests that never run PostInitHook use this to install the AdminSite.
  void SetAdminSiteForTesting(std::unique_ptr<AdminSite> admin_site);

  // Whether this server keeps statistics per host (UsePerVHostStatistics):
  // the factory's setting, copied in ChildInit; false before then.
  bool use_per_vhost_statistics() const { return use_per_vhost_statistics_; }
  void set_use_per_vhost_statistics_for_testing(bool x) {
    use_per_vhost_statistics_ = x;
  }

  // Whether this port gives each server context the host name it serves, so
  // display_host() names a site.  Ports that create their contexts under a
  // placeholder name (one per server block, or one for the whole process)
  // keep the default; per-host figures are then not reported by host.
  virtual bool NamesHosts() const { return false; }

 protected:
  // Flush the cache by updating the cache flush timestamp in the global
  // options.  This will change its signature, which is part of the cache key,
  // and so all previously cached entries will be unreachable.
  //
  // Returns true if it actually updated the timestamp, false if the existing
  // cache flush timestamp was newer or the same as the one provided.
  //
  // Subclasses which add additional configurations need to override this method
  // to additionally update the cache flush timestamp in those other
  // configurations.
  virtual bool UpdateCacheFlushTimestampMs(int64 timestamp_ms);

  // Returns JSON used by the PageSpeed Console JavaScript.
  void ConsoleJsonHandler(const QueryParams& params, AsyncFetch* fetch);

  // Handler for /mod_pagespeed_statistics and
  // /ngx_pagespeed_statistics, as well as
  // /...pagespeed__global_statistics.  If the latter,
  // is_global_request should be true.
  void StatisticsHandler(const RewriteOptions& options, bool is_global_request,
                         AdminSite::AdminSource source, AsyncFetch* fetch);

  // Print details for configuration.
  void PrintConfig(AdminSite::AdminSource source, AsyncFetch* fetch);

  // Print statistics about the caches.  In the future this will also
  // be a launching point for examining cache entries and purging them.
  void PrintCaches(bool is_global, AdminSite::AdminSource source,
                   const GoogleUrl& stripped_gurl,
                   const QueryParams& query_params,
                   const RewriteOptions* options, AsyncFetch* fetch);

  // Print histograms showing the dynamics of server activity.
  void PrintHistograms(bool is_global_request, AdminSite::AdminSource source,
                       AsyncFetch* fetch);

  Variable* statistics_404_count();

 private:
  // Checks the timestamp of cache.flush, updating the purge context as
  // needed.
  //
  // TODO(jmarantz): Consider removing this if we decide to turn
  // enable_cache_purge always-on.  If we do that, "touch cache.flush"
  // will no longer work, and that will force users to use the new purge API
  // instead.  We could consider checking both cache.flush and cache.purge,
  // but it would be confusing what our semantics should be if both are
  // present.
  void CheckLegacyGlobalCacheFlushFile();

  std::unique_ptr<AdminSite> admin_site_;
  std::unique_ptr<const DaemonHtmlAgentClassCounters> agent_class_counters_;
  std::unique_ptr<const DaemonHtmlLatencyHistograms>
      daemon_html_latency_histograms_;
  std::unique_ptr<const WebBotAuthService> web_bot_auth_service_;

  bool initialized_;
  bool use_per_vhost_statistics_;

  // State used to implement periodic polling of $FILE_PREFIX/cache.flush.
  // last_cache_flush_check_sec_ is ctor-initialized to 0 so the first
  // time we Poll we will read the file.
  std::unique_ptr<AbstractMutex> cache_flush_mutex_;
  int64 last_cache_flush_check_sec_;  // seconds since 1970
  // The cache_flush_timestamp_ms statistic as of this context's last read of
  // cache.flush; a different value makes the next request read it again.
  int64 last_seen_cache_flush_timestamp_ms_;

  Variable* cache_flush_count_;
  UpDownCounter* cache_flush_timestamp_ms_;

  Histogram* html_rewrite_time_us_histogram_;

  // Non-NULL if we have per-vhost stats.
  std::unique_ptr<Statistics> split_statistics_;

  // May be NULL. Owned by *split_statistics_.
  SharedMemStatistics* local_statistics_;

  // These are non-NULL if we have per-vhost stats.
  std::unique_ptr<RewriteStats> local_rewrite_stats_;
  std::unique_ptr<UrlAsyncFetcherStats> stats_fetcher_;

  // hostname_identifier_ equals to "server_hostname:port" of the server.  It's
  // used to distinguish the name of shared memory so that each vhost has its
  // own SharedCircularBuffer.
  GoogleString hostname_identifier_;
  std::vector<ConfiguredSite> configured_sites_;
  GoogleString display_host_;
  const int64 creation_index_;

  SystemCaches* system_caches_;

  std::optional<PurgeFacts::Setting> server_wide_block_purges_;

  struct BlockedPurges {
    int64 last_logged_ms = 0;
    int unlogged = 0;
  };
  std::mutex blocked_purges_mutex_;
  std::map<PurgeVerdict, BlockedPurges> blocked_purges_;
  bool cache_path_may_be_shared_ = false;
  SystemCachePath* cache_path_;

  SystemServerContext(const SystemServerContext&) = delete;
  SystemServerContext& operator=(const SystemServerContext&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SYSTEM_SERVER_CONTEXT_H_

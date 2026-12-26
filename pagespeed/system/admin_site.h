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

#ifndef PAGESPEED_SYSTEM_ADMIN_SITE_H_
#define PAGESPEED_SYSTEM_ADMIN_SITE_H_

#include <atomic>
#include <cstddef>
#include <memory>
#include <set>
#include <vector>

#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/http/http_names.h"

namespace net_instaweb {

class AdminDaemonHandler;
class AsyncFetch;
class CacheInterface;
struct CycloneCacheFileStats;
class DaemonHtmlBreakerControl;
class DaemonReader;
class GoogleUrl;
class HTTPCache;
class MessageHandler;
struct PrometheusHostRow;
class PropertyCache;
class QueryParams;
class RewriteOptions;
class Statistics;
class SystemCachePath;
class SystemCaches;
class SystemRewriteOptions;
class SystemServerContext;
class Timer;

// Identifies which admin handler family a request hit, so the exposure
// warning can fire once per family per process lifetime instead of once
// globally (operators may have hardened one path but not another).
enum class AdminHandlerFamily {
  kAdmin = 0,         // /pagespeed_admin/*
  kGlobalAdmin,       // /pagespeed_global_admin/*
  kStatistics,        // /*_pagespeed_statistics
  kGlobalStatistics,  // /*_pagespeed_global_statistics
  kConsole,           // /pagespeed_console
  kMessages,          // /*_pagespeed_message
  kNumFamilies,       // Sentinel; keep last.
};

// Defense-in-depth log signal: if an admin/statistics handler is invoked
// for a non-loopback client, emit a single warning per handler family per
// process lifetime. This does NOT block the request — admins may have
// legitimately widened access (CDN admin IP, ops VLAN). The warning is a
// hint that the web-server-layer ACL the deployment relies on may not be
// effective; the warning text carries a link to the hardening docs. Safe to
// call from any thread; idempotent via atomic flag.
//
// `client_ip` is a textual IP (IPv4 dotted-quad or IPv6); empty string is
// treated as non-loopback (caller couldn't determine — flag it loudly).
// `handler_name` is the URL handler string used in the warning text (e.g.
// "pagespeed_admin"). Pass nullptr handler to skip logging (used to test
// the loopback predicate directly).
//
// `console_public` is the PublicAdminAccess option. When true the warning is
// not logged; one informational line saying the console is public by
// configuration is logged instead (same once-per-family rule). The loopback
// check does not change, nor does who may open the pages.
void WarnIfNonLoopbackAdminAccess(StringPiece client_ip,
                                  AdminHandlerFamily family,
                                  StringPiece handler_name,
                                  MessageHandler* message_handler,
                                  bool console_public = false);

// Returns true if `client_ip` represents an IPv4 or IPv6 loopback address
// (127.0.0.0/8, ::1, or the IPv4-mapped form ::ffff:127.x.y.z), in any
// notation. Also accepts the literal "localhost". Empty input and anything
// that is not exactly one address are NOT considered loopback.
bool IsLoopbackClientIp(StringPiece client_ip);

// Resets the per-family warning flags. Test-only.
void ResetAdminExposureWarningsForTesting();

// Message templates.  A message-history line is "[<time>] [<Level>] [<pid>] "
// (optionally followed by "[<file>:<line>] ") and the message; further lines
// of a multi-line message carry no header.  The admin console reduces lines to
// templates to group repeats, and implements exactly these rules again in
// TypeScript (console/src/lib/utils/message-template.ts); both are tested
// against test/pagespeed/system/testdata/message_templates.tsv.

// The message text of a line with its header removed.  A line without a
// "[<time>] [<Level>] " header (a continuation line) is returned unchanged, so
// a line has a header exactly when the result is shorter than the line.
StringPiece MessageLineBody(StringPiece line);

// The time in a line's header, in epoch milliseconds; -1 when the line has no
// header or its time does not parse.
int64 MessageLineTimeMs(StringPiece line);

// The template of a message body: every http:// or https:// URL becomes
// "URL", every hexadecimal identifier "ID" and every run of digits "N".
GoogleString MessageTemplate(StringPiece body);

// Upper bound on a grouped message-history answer (message_history?grouped=1).
constexpr size_t kMaxGroupedMessageBytes = 1 << 20;

// Largest window_s a grouped message-history answer accepts (one day).
constexpr int64 kMaxMessageWindowSeconds = 86400;

// Bounds on the statistics-log query of the graphs and console JSON leaves.
// A finer granularity than the lower bound returns no more useful data and
// costs more to compute; a query may also name only so many variables.
constexpr int64 kMinGraphGranularityMs = 1000;
constexpr int64 kMaxGraphGranularityMs = 86400000;  // one day
constexpr size_t kMaxGraphVarTitles = 64;

// The statistics-log query a graphs/console JSON request asks for, after the
// bounds above are applied.
struct GraphQuery {
  int64 start_time = 0;
  int64 end_time = 0;
  int64 granularity_ms = 3000;
  // true: the set of variables the graphs page uses; false: `var_titles`.
  bool dump_for_graphs = true;
  std::set<GoogleString> var_titles;
};

// Reads start_time, end_time, granularity and var_titles from `params`.
// Missing values take their defaults (the whole log up to `now_ms` at the
// default logging granularity); granularity is held to
// [kMinGraphGranularityMs, kMaxGraphGranularityMs], times to be non-negative
// and not after one day past `now_ms`, and at most kMaxGraphVarTitles
// variable names are kept.
GraphQuery ParseGraphQuery(const QueryParams& params, int64 now_ms);

// Whether an If-None-Match field value (all lines joined with ", ") names
// the console document's entity tag `etag` (a strong, quoted tag), under the
// weak comparison a GET calls for (RFC 9110 13.1.2): "*" matches; otherwise
// each list member is compared with a leading "W/" ignored.  A member that
// is the tag with "-gzip" or "-br" added inside the quotes matches too: that
// is how Apache's mod_deflate and mod_brotli mark the tag of a response they
// compressed, and the client sends that tag back.  An empty field matches
// nothing.
bool ConsoleEntityTagMatches(StringPiece if_none_match, StringPiece etag);

// The admin reads that cost the server real work, each admitted one at a time
// with a short wait for the slot, except where the read may complete
// asynchronously (see AdminSite::AcquireExpensiveSlot).
enum class ExpensiveLeaf {
  kGraphs = 0,   // graphs/console JSON: reads the statistics log
  kConfig,       // configuration dump
  kMessages,     // plain message history
  kCacheLookup,  // cache?url=: builds a rewrite driver per lookup
  kCacheStatus,  // global cache listing: queries memcached/redis servers
  kNumLeaves,    // Sentinel; keep last.
};

// How long a request waits for a busy slot before it is answered 429.
constexpr int kExpensiveSlotWaitMs = 100;

// Appends the cache listing's "cache_files" field to the JSON object being
// built in *json: one object per Cyclone cache file, with its path,
// configured_size_bytes, reported_size_bytes, write_buffer_wraps and
// current_entries.  The entries ride on the row so a reader need not pair
// it with the text block by path, which a public console shortens.
void AppendCacheFilesJson(const std::vector<CycloneCacheFileStats>& files,
                          GoogleString* json);

// Implements the /pagespeed_admin pages.
// All handlers return JSON responses; the SPA console is served as a
// single embedded HTML page generated by data2c from the Vite build output.
class AdminSite {
 public:
  // Identifies whether the user arrived at an admin page from a
  // /pagespeed_admin handler or a /*_pagespeed_statistics handler.
  // The main difference between these is that the _admin site might in the
  // future grant more privileges than the statistics site did, such as flushing
  // cache.  But it also affects the syntax of the links created to sub-pages
  // in the top navigation bar.
  enum AdminSource { kPageSpeedAdmin, kStatistics, kOther };

  // Takes ownership of |daemon_reader| (may be null: ports without a daemon
  // transport get a /v1/daemon/* proxy that reports the daemon as absent).
  AdminSite(Timer* timer, MessageHandler* message_handler,
            DaemonReader* daemon_reader);

  virtual ~AdminSite();

  // Serves the embedded SPA console HTML.
  void ServeSpaConsole(AsyncFetch* fetch);

  // Handler which serves PSOL console.
  // If ?json query param is present, returns JSON via ConsoleJsonHandler.
  // Otherwise, serves the SPA console.
  void ConsoleHandler(const SystemRewriteOptions& global_options,
                      const RewriteOptions& options, AdminSource source,
                      const QueryParams& query_params, AsyncFetch* fetch,
                      Statistics* statistics);

  // Displays recent Info/Warning/Error messages as JSON, scoped to this
  // process and carrying a `next` write-count cursor. `query_params` may
  // carry `since=<n>`: only messages written after write-count `n` are
  // returned (all retained messages if `since` predates what's retained,
  // none if `since` already equals `next`).  With `public_admin_access`
  // (PublicAdminAccess on) every server path in the messages keeps only its
  // last component (ShortenServerPaths).
  void MessageHistoryHandler(const RewriteOptions& options, AdminSource source,
                             const QueryParams& query_params, AsyncFetch* fetch,
                             bool public_admin_access,
                             bool request_is_local = false);

  // Handle a request for /pagespeed_admin/*, which is a launching
  // point for all the administrator pages including stats,
  // message-histogram, console, etc.
  // `own_serve_host` is the host this request's own site records its serves
  // under (VouchedServeHost, supplied by the port; "" when it has none): a
  // per-virtual-host console's daemon answers are narrowed to it.
  // `request_is_local`: the port found that the request can only have been
  // made on the server itself (AdminRequestIsLocal).  While PublicAdminAccess
  // is on, an HTML cache breaker re-arm, and a purge that carries one, is
  // refused unless it is; the default counts the request as not local.
  void AdminPage(bool is_global, const GoogleUrl& stripped_gurl,
                 const QueryParams& query_params, const RewriteOptions* options,
                 SystemCachePath* cache_path, AsyncFetch* fetch,
                 SystemCaches* system_caches,
                 CacheInterface* filesystem_metadata_cache,
                 HTTPCache* http_cache, CacheInterface* metadata_cache,
                 PropertyCache* page_property_cache,
                 SystemServerContext* server_context, Statistics* statistics,
                 Statistics* stats,
                 SystemRewriteOptions* global_system_rewrite_options,
                 StringPiece request_body = StringPiece(),
                 StringPiece own_serve_host = StringPiece(),
                 bool request_is_local = false);

  // Handle a request for the legacy /*_pagespeed_statistics page, which also
  // serves as a launching point for a subset of the admin pages.
  void StatisticsPage(bool is_global, const QueryParams& query_params,
                      const RewriteOptions* options, AsyncFetch* fetch,
                      SystemCaches* system_caches,
                      CacheInterface* filesystem_metadata_cache,
                      HTTPCache* http_cache, CacheInterface* metadata_cache,
                      PropertyCache* page_property_cache,
                      SystemServerContext* server_context,
                      Statistics* statistics, Statistics* stats,
                      SystemRewriteOptions* global_system_rewrite_options);

  // The read-only "Rule packs" page (/pagespeed_admin/rule_packs): the
  // vhost's rule-pack directives, the pack this process has loaded, the
  // rule_pack_* counters of `stats`, and the tail of today's decision log
  // (a bounded read of the end of the file). GET and HEAD only. HTML;
  // ?raw=1 answers the same lines as text/plain. ?limit=, ?rule=, ?action=
  // and ?reason= narrow the table.
  // `request_host` narrows a per-vhost table to the rows of that host. The
  // decision log is shared by all server processes, so its tail is shown
  // whether or not this process has loaded the pack yet.
  void RulePacksPage(bool is_global, StringPiece request_host,
                     const RewriteOptions& options,
                     const QueryParams& query_params, AsyncFetch* fetch,
                     SystemServerContext* server_context, Statistics* stats,
                     bool public_admin_access, bool request_is_local);

  // Returns JSON used by the PageSpeed Console JavaScript.
  void ConsoleJsonHandler(const QueryParams& params, AsyncFetch* fetch,
                          Statistics* statistics);

  // Handler for /mod_pagespeed_statistics and
  // /ngx_pagespeed_statistics, as well as
  // /...pagespeed__global_statistics.  Returns JSON via DumpJson.
  void StatisticsHandler(const RewriteOptions& options, AdminSource source,
                         AsyncFetch* fetch, Statistics* stats, bool is_global,
                         StringPiece host);

  // Responds to 'fetch' with data used on statistics page and graphs page
  // in JSON format.
  void StatisticsJsonHandler(AsyncFetch* fetch, Statistics* stats,
                             bool is_global, StringPiece host);

  // Display various charts on graphs page.
  // If ?json query param is present, returns JSON via ConsoleJsonHandler.
  // Otherwise, serves the SPA console.
  void GraphsHandler(const RewriteOptions& options, AdminSource source,
                     const QueryParams& query_params, AsyncFetch* fetch,
                     Statistics* stats);

  // Print details for configuration as JSON: the server-wide configuration
  // (`server_config`), the options actually in effect for this request/vhost
  // (`effective_options`), which scope this view is showing ("global" for
  // /pagespeed_global_admin/*, "vhost" otherwise), the host this
  // instance identifies as, whether the server keeps statistics per host
  // (`per_host_statistics`), and the web server the module runs in
  // (`server_type`: "apache", "nginx", "envoy", "iis", or "" when the port
  // does not say).  With `public_admin_access` (PublicAdminAccess on) both
  // configurations have their server paths and internal addresses shortened
  // (ShortenServerPathsInConfig), and unless `request_is_local` the queries
  // and passwords of URLs are masked (MaskUrlSecretsInConfig).
  void PrintConfig(AdminSource source, AsyncFetch* fetch,
                   const RewriteOptions& server_config,
                   const RewriteOptions& effective_options, bool is_global,
                   StringPiece host, bool per_host_statistics,
                   StringPiece server_type, bool public_admin_access,
                   bool request_is_local = false);

  // Print statistics about the caches as JSON. Cache-entry deletion (via
  // url=...&Delete) and cache purge (via purge=...) are state-changing
  // actions: they require a same-origin POST (see GateCacheAction in
  // admin_site.cc) and, when `is_global` is false, are scoped to the vhost
  // the request arrived on -- purging "*" or naming a URL on another host is
  // refused -- backend cache server status (memcached/redis) is included
  // only when `is_global` is true; a per-vhost response includes statistics
  // for the vhost's own cache path when one is available.  A purge that also
  // re-arms the HTML cache breaker is refused as a whole while
  // `public_admin_access` is on, unless `request_is_local`.
  void PrintCaches(bool is_global, AdminSource source,
                   const GoogleUrl& stripped_gurl,
                   const QueryParams& query_params,
                   const RewriteOptions* options, SystemCachePath* cache_path,
                   AsyncFetch* fetch, SystemCaches* system_caches,
                   CacheInterface* filesystem_metadata_cache,
                   HTTPCache* http_cache, CacheInterface* metadata_cache,
                   PropertyCache* page_property_cache,
                   SystemServerContext* server_context,
                   bool public_admin_access, bool request_is_local);

  // The module's served-bytes counters (image_, css_ and
  // javascript_served_{original,optimized}_bytes) of each virtual host, as
  // JSON, read from the host's own statistics.  The whole-server console
  // (`is_global`) gets every host; a per-host console gets its own row only.
  // Rows are ordered by original bytes, largest first; past
  // kSavingsByHostLimit rows the rest are added up under "other", with the
  // number of hosts folded.  Hosts are named as the other admin answers name
  // them (internal ones masked while `public_admin_access` is on); rows that
  // end up with the same name are added together, and a row whose six
  // counters are all 0 is left out.  Without per-host
  // statistics, or on a port whose contexts are not named by host
  // (SystemServerContext::NamesHosts), the answer is {"per_host":false}.
  static constexpr int kSavingsByHostLimit = 20;
  void SavingsByHostHandler(bool is_global, SystemServerContext* server_context,
                            bool public_admin_access, AsyncFetch* fetch);

  // The module's metrics in the Prometheus text format (prometheus_metrics.h):
  // what a statistics page answers to ?format=prometheus, under the access
  // rules of that page.  404 when there is nothing to show: no site has
  // statistics on, or the page is one site's and that site has them off
  // (`options` are the serving site's).  The per-host metrics follow
  // SavingsByHostHandler, except that at most kPrometheusHostLimit hosts, the
  // first in the configuration, are named, without their port.
  void PrometheusHandler(bool is_global, SystemServerContext* server_context,
                         Statistics* stats, const SystemRewriteOptions& options,
                         AsyncFetch* fetch);

  // The HTML cache circuit breaker of this site (daemon_html_breaker.h) as
  // JSON: its state, the mode it runs at, the record (generation, counter,
  // trip time) and a trip not yet written.  With rearm=<generation>:<trip
  // time> (POST with X-Requested-With, as a purge) it re-arms instead:
  // compare-and-clear, so a trip newer than the one named is refused.
  // While `public_admin_access` is on, the re-arm is accepted only when
  // `request_is_local`; reading the state is not affected.
  // `control` may be null (no engine).
  void HtmlCacheBreakerPage(const QueryParams& query_params,
                            DaemonHtmlBreakerControl* control,
                            AsyncFetch* fetch, bool public_admin_access,
                            bool request_is_local);

  // Print histograms showing the dynamics of server activity as JSON. With
  // names=<comma-separated names> only those histograms are printed (unknown
  // names are skipped; an empty value prints none).  A names parameter
  // without a value, or given more than once (names=a&names=b), is ignored
  // and every histogram is printed.
  void PrintHistograms(AdminSource source, const QueryParams& query_params,
                       AsyncFetch* fetch, Statistics* stats);

  // Purges url, or the whole cache when url ends in '*', with the rights of
  // the whole server (the PURGE method, the global console).
  //
  // The JSON answer carries "success" with "message" or "error", and says
  // what was done:
  //   "rewrite": "cleared" or "failed" -- the purge-set write for this
  //     module's cache;
  //   "optimizer_cache": "cleared", "none_stored", "not_cleared" or
  //     "failed" -- what the HTML cache engines on `cache_path` reported,
  //     the strongest over all of them (DaemonHtmlPurgeOutcome);
  //     "not_cleared" when there is none;
  //   "cache_path": "this" when the URL's host is exactly the name of a
  //     server context on `cache_path`, "other" when it is exactly the name
  //     of one on another cache path of `system_caches`, and "unknown"
  //     otherwise (an alias, a wildcard name, a default server, a host not
  //     listed, a target with no host, or `system_caches` null when the
  //     name is not on `cache_path`).
  //
  // Only the global console passes `system_caches`.  The PURGE method and a
  // per-host console pass null, so their answer says "this" or "unknown"
  // and never tells whether a host is a server on another cache path.
  void PurgeHandler(StringPiece url, SystemCachePath* cache_path,
                    AsyncFetch* fetch, SystemCaches* system_caches = nullptr) {
    Purge(url, cache_path, fetch, true /* allow_eviction */, HttpStatus::kOK,
          system_caches);
  }

  // As PurgeHandler.  With allow_eviction = false the record of this URL may
  // not evict another one, which would flush every site on the cache path: a
  // purge from a per-vhost console, and any other of a sender who may not
  // purge the whole cache.  When there is no room for it then, the answer has
  // the status `full_status`, and says "success":false and why.  Virtual for
  // tests.
  virtual void Purge(StringPiece url, SystemCachePath* cache_path,
                     AsyncFetch* fetch, bool allow_eviction,
                     HttpStatus::Code full_status, SystemCaches* system_caches);

  // Return the daemon proxy handler (for the /v1/daemon/* endpoints).
  AdminDaemonHandler* daemon_handler() { return daemon_handler_.get(); }

  // Return the message handler for debugging use.
  MessageHandler* MessageHandlerForTesting() { return message_handler_; }

  // Frees the slot of `leaf` (see ExpensiveSlot::Detach).
  void ReleaseExpensiveSlot(ExpensiveLeaf leaf) {
    expensive_in_flight_[static_cast<size_t>(leaf)].store(
        false, std::memory_order_release);
  }

  // Marks the slot of an expensive read as taken (true) or free.
  void SetExpensiveSlotBusyForTesting(ExpensiveLeaf leaf, bool busy) {
    expensive_in_flight_[static_cast<size_t>(leaf)].store(
        busy, std::memory_order_release);
  }

  // Marks the grouped message-history read as in flight (true) or free.
  void SetGroupedSlotBusyForTesting(bool busy) {
    grouped_in_flight_.store(busy, std::memory_order_release);
  }

 private:
  static void AppendPrometheusHosts(bool is_global,
                                    SystemServerContext* serving,
                                    bool public_admin_access,
                                    std::vector<PrometheusHostRow>* hosts);

  // Takes the slot of `leaf`, waiting up to `wait_ms` for it.  The wait
  // sleeps the calling thread, which can be the server's event loop: only a
  // read that finishes before its handler returns may wait.
  bool AcquireExpensiveSlot(ExpensiveLeaf leaf, int wait_ms);

  // Holds the slot of one expensive read for the length of a scope.  When the
  // slot could not be taken, held() is false and the caller answers 429.
  class ExpensiveSlot {
   public:
    ExpensiveSlot(AdminSite* site, ExpensiveLeaf leaf,
                  int wait_ms = kExpensiveSlotWaitMs)
        : site_(site),
          leaf_(leaf),
          held_(site->AcquireExpensiveSlot(leaf, wait_ms)) {}
    ExpensiveSlot(const ExpensiveSlot&) = delete;
    ExpensiveSlot& operator=(const ExpensiveSlot&) = delete;
    ~ExpensiveSlot() { Release(); }
    bool held() const { return held_; }
    // Frees the slot now; a later call and the destructor do nothing.
    void Release() {
      if (held_) site_->ReleaseExpensiveSlot(leaf_);
      held_ = false;
    }
    // Gives the slot up without freeing it: the caller frees it later with
    // ReleaseExpensiveSlot (an asynchronous read does so when it is done).
    void Detach() { held_ = false; }

   private:
    AdminSite* site_;
    ExpensiveLeaf leaf_;
    bool held_;
  };
  friend class ExpensiveSlot;

  MessageHandler* message_handler_;
  Timer* timer_;
  // The daemon reader is owned here; the handler borrows it.  Declaration
  // order matters: the handler is destroyed first and drains in-flight
  // fetches before the reader (and its transport) is torn down.
  std::unique_ptr<DaemonReader> daemon_reader_;
  std::unique_ptr<AdminDaemonHandler> daemon_handler_;
  // One grouped message-history read at a time per admin site: the grouping
  // walks the whole retained buffer.
  std::atomic<bool> grouped_in_flight_{false};
  // One slot per expensive leaf (ExpensiveLeaf): the read in flight, if any.
  std::atomic<bool>
      expensive_in_flight_[static_cast<size_t>(ExpensiveLeaf::kNumLeaves)] = {};
  AdminSite(const AdminSite&) = delete;
  AdminSite& operator=(const AdminSite&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_ADMIN_SITE_H_

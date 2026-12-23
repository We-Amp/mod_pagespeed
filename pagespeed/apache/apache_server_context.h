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

#ifndef PAGESPEED_APACHE_APACHE_SERVER_CONTEXT_H_
#define PAGESPEED_APACHE_APACHE_SERVER_CONTEXT_H_

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <set>

#include "net/instaweb/http/public/request_context.h"
#include "net/instaweb/rewriter/public/rewrite_stats.h"
#include "pagespeed/apache/apache_config.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_adapter.h"
#include "pagespeed/system/daemon_adapter_pool.h"
#include "pagespeed/system/daemon_file_purge_fence.h"
#include "pagespeed/system/daemon_file_purge_refresher.h"
#include "pagespeed/system/daemon_html_engine.h"
#include "pagespeed/system/daemon_html_tick_runner.h"
#include "pagespeed/system/daemon_serve_arm.h"
#include "pagespeed/system/serve_host_names.h"
#include "pagespeed/system/site_cache_fragment.h"
#include "pagespeed/system/system_server_context.h"

struct ap_directive_t;
struct request_rec;
struct server_rec;

namespace net_instaweb {

class ApacheDaemonHtmlInFlight;
class SystemDaemonHtmlPurgeSource;
class ApacheRewriteDriverFactory;
class ApacheRequestContext;
class MeasurementProxyUrlNamer;
class ProxyFetchFactory;
class RewriteDriverPool;
class RewriteDriver;
class Statistics;
class Variable;

// Creates an Apache-specific ServerContext.  This differs from base class
// that it incorporates by adding per-VirtualHost configuration, including:
//    - file-cache path & limits
//    - default RewriteOptions.
// Additionally, there are startup semantics for apache's prefork model
// that require a phased initialization.
class ApacheServerContext : public SystemServerContext {
 public:
  // Prefix for ProxyInterface stats (active in proxy_all_requests_mode() only).
  static const char kProxyInterfaceStatsPrefix[];

  ApacheServerContext(ApacheRewriteDriverFactory* factory, server_rec* server,
                      const StringPiece& version);
  ~ApacheServerContext() override;

  // This must be called for every statistics object in use before using this.
  static void InitStats(Statistics* statistics);

  ApacheRewriteDriverFactory* apache_factory() { return apache_factory_; }
  ApacheConfig* global_config();
  const ApacheConfig* global_config() const;
  bool InitPath(const GoogleString& path);

  // Takes this server's optimizer-daemon adapter from `pool`, which builds
  // one per distinct (DaemonSocketPath, DaemonVolumePath) pair and resolves
  // its health exactly once, at post-config time.  Returns false when the
  // server must not start; the reason has already been logged.
  //
  // Must run after directives are parsed and before any request is served:
  // the serving path only ever reads the verdict, so that it neither probes
  // nor logs per request.  `pool` is the post-config pass's own: a new pass
  // (the second start-up read, a graceful restart, a configuration re-read)
  // brings a new pool, so the check runs again for every configuration.
  bool RunDaemonStartupCheck(DaemonAdapterPool* pool);

  // This server's daemon health.  kNotConfigured until
  // RunDaemonStartupCheck() has run, which is also the correct answer for
  // every path that reaches serving without a daemon configured.  Asked
  // through ServingHealth(): a daemon that was not running when the check
  // ran is looked for again here, at most once per retry interval, so a
  // child that starts without the daemon picks it up without a restart.
  DaemonHealth daemon_health() const {
    return daemon_adapter_ == nullptr ? DaemonHealth::kNotConfigured
                                      : daemon_adapter_->ServingHealth();
  }

  // This server's daemon adapter, or nullptr before the startup check has
  // run.  Borrowed; the record arm asks it for the per-process cache handle,
  // which each child opens on its first use.  SHARED by every virtual host
  // of this configuration with the same socket and volume, so that handle is
  // too: nothing on this port calls CloseRecordCache(), and nothing may, as
  // it would close the handle for all of them.
  DaemonAdapter* daemon_adapter() { return daemon_adapter_.get(); }

  // The HTML cache engine of this configuration (DaemonHtmlCache), built on
  // first use so a server that never sets the option has none.  It holds the
  // report-only counters and decision log.  With serve-variants and
  // AgentOptimize on it stores this virtual host's pages and serves their
  // Markdown copies (apache_daemon_html.h), through the optimizer volume this
  // process holds, and takes this cache path's admin purges.
  DaemonHtmlEngine* daemon_html_engine();
  DaemonHtmlBreakerControl* daemon_html_breaker_control() override {
    return daemon_html_engine();
  }

  // Counts the engine's stores and Markdown answers in flight, which the
  // destructor waits for.
  ApacheDaemonHtmlInFlight* daemon_html_in_flight() {
    return daemon_html_in_flight_.get();
  }

  // Posts the engine's purge-poll, statistics and breaker ticks when they
  // are due, to a thread of their own (DaemonHtmlTickRunner): the request
  // never waits for their file I/O.  Called on every request, after
  // FlushCacheIfNecessary; cheap otherwise.
  void TickDaemonHtmlEngine();

  // The fence that keeps a purged URL from being stored or served from the
  // optimizer's cache (DaemonFilePurgeFence), built at ChildInit, or nullptr
  // when this configuration does not use the optimizer.
  DaemonFilePurgeFence* file_purge_fence() { return file_purge_fence_.get(); }

  // Creates the UDS-backed DaemonReader for the /v1/daemon/* admin
  // endpoints, from this server's DaemonApiSocketPath, or
  // nullptr when that path is empty (daemon API disabled).  See
  // SystemServerContext::NewDaemonReader().
  DaemonReader* NewDaemonReader() override;

  // The peer's serve-stats mmap for this server, or nullptr when no daemon
  // is configured.  Borrowed; PROCESS-lifetime, and deliberately not opened
  // here -- the object is built at configuration time and opens the file on
  // its first recorded serve, in whichever child process makes it.  Opening
  // in the parent would hand every child an inherited mapping it never asked
  // for, which is the same fork problem the record cache solves the same way.
  DaemonServeStats* daemon_serve_stats() { return daemon_serve_stats_.get(); }

  // These return configuration objects that hold settings from
  // <ModPagespeedIf spdy> and <ModPagespeedIf !spdy> sections of configuration.
  // They initialize lazily, so are not thread-safe; however they are only
  // meant to be used during configuration parsing. These methods should be
  // called only if there is actually a need to put something in them, since
  // otherwise we may end up constructing separate SPDY vs. non-SPDY
  // configurations needlessly.
  ApacheConfig* SpdyConfigOverlay();
  ApacheConfig* NonSpdyConfigOverlay();

  // These return true if the given overlays were constructed (in response
  // to having something in config files to put in them).
  bool has_spdy_config_overlay() const {
    return spdy_config_overlay_.get() != nullptr;
  }

  bool has_non_spdy_config_overlay() const {
    return non_spdy_config_overlay_.get() != nullptr;
  }

  // These two take ownership of their parameters.
  void set_spdy_config_overlay(ApacheConfig* x) {
    spdy_config_overlay_.reset(x);
  }

  void set_non_spdy_config_overlay(ApacheConfig* x) {
    non_spdy_config_overlay_.reset(x);
  }

  // This should be called after all configuration parsing is done to collapse
  // configuration inside the config overlays into actual ApacheConfig objects.
  // It will also compute signatures when done.
  void CollapseConfigOverlaysAndComputeSignatures() override;

  // Drops the queued ticks of the HTML cache, waits until `deadline` for a
  // running one, and lets no further purge refresh start.  False when a tick
  // is still running.  See ApacheRewriteDriverFactory::StopBackgroundThreads.
  bool StopBackgroundWork(std::chrono::steady_clock::time_point deadline);
  DaemonHtmlTickRunner* daemon_html_tick_runner_for_testing() {
    return daemon_html_tick_runner_.get();
  }

  // Called on notification from Apache on child exit. Returns true
  // if this is the last ServerContext that exists.
  bool PoolDestroyed();

  const server_rec* server() const { return server_rec_; }

  ProxyFetchFactory* proxy_fetch_factory() {
    return proxy_fetch_factory_.get();
  }

  void InitProxyFetchFactory();

  // We only proxy external HTML from mod_pagespeed in Apache using the
  // ProxyFetch flow if proxy_all_requests_mode() is on in config.  In the usual
  // case, we handle HTML as an Apache filter, letting something like mod_proxy
  // (or one of our own test modes like slurp) do the fetching.
  bool ProxiesHtml() const override {
    return global_config()->proxy_all_requests_mode();
  }

  StringPiece server_type() const override { return "apache"; }

  // Each virtual host's context is created with its ServerName.
  bool NamesHosts() const override { return true; }

  ApacheRequestContext* NewApacheRequestContext(request_rec* request);

  // Reports a not-found status to the HTTP resource request, counts it in
  // resource_404_count, and logs the exact request path at info. Info, not a
  // warning: a 404 for a resource is an answer to the client, and a cause
  // worth a warning (a failed input fetch, an unreadable input) is logged
  // where it is known. The line keeps the path the client sent, which the
  // other lines only show in its canonical (percent-encoded) form.
  void ReportResourceNotFound(StringPiece message, request_rec* request) {
    ReportNotFoundHelper(kInfo, message, request,
                         rewrite_stats()->resource_404_count());
  }

  // Reports an error status to the HTTP statistics request, and logs
  // the error as a Warning to the log file, and bumps a stat as
  // needed.
  void ReportStatisticsNotFound(StringPiece message, request_rec* request) {
    ReportNotFoundHelper(kWarning, message, request, statistics_404_count());
  }

  // Reports an error status to the HTTP slurp request, and logs
  // the error as a Warning to the log file, and bumps a stat as
  // needed.
  void ReportSlurpNotFound(StringPiece message, request_rec* request) {
    ReportNotFoundHelper(kInfo, message, request,
                         rewrite_stats()->slurp_404_count());
  }

  GoogleString FormatOption(StringPiece option_name, StringPiece args) override;

 private:
  void ChildInit(SystemRewriteDriverFactory* factory) override;

  void ReportNotFoundHelper(MessageType message_type, StringPiece url,
                            request_rec* request, Variable* error_count);

  ApacheRewriteDriverFactory* apache_factory_;
  server_rec* server_rec_;
  GoogleString version_;

  // May be NULL. Constructed once we see things in config files that should
  // be stored in these.
  std::unique_ptr<ApacheConfig> spdy_config_overlay_;
  std::unique_ptr<ApacheConfig> non_spdy_config_overlay_;

  // May be NULL. Only constructed in measurement proxy mode.
  std::unique_ptr<MeasurementProxyUrlNamer> measurement_url_namer_;

  std::unique_ptr<ProxyFetchFactory> proxy_fetch_factory_;
  // Shared with the other virtual hosts of this configuration that name the
  // same socket and volume; the serve-stats object below borrows the
  // adapter's bound library, and this reference keeps it alive.
  std::shared_ptr<DaemonAdapter> daemon_adapter_;
  std::once_flag daemon_html_engine_once_;
  // Declared before the engine, which reads it.
  std::unique_ptr<SystemDaemonHtmlPurgeSource> daemon_html_purge_source_;
  std::unique_ptr<ApacheDaemonHtmlInFlight> daemon_html_in_flight_;
  std::unique_ptr<DaemonHtmlEngine> daemon_html_engine_;
  // Whether the engine was registered as a purge observer of cache_path().
  bool daemon_html_observing_purges_ = false;
  // After the engine and the adapter, which it borrows.
  std::unique_ptr<DaemonFilePurgeFence> file_purge_fence_;
  // Runs the engine's ticks off the request threads; shut down before the
  // engine goes.
  std::unique_ptr<DaemonHtmlTickRunner> daemon_html_tick_runner_;
  std::unique_ptr<DaemonServeStats> daemon_serve_stats_;

  ApacheServerContext(const ApacheServerContext&) = delete;
  ApacheServerContext& operator=(const ApacheServerContext&) = delete;
};

// The names an Apache virtual host is configured with, from its own server
// record (`server`, the request's r->server), the main server's record
// (`main_server`) and the records whose configuration states a ServerName
// (`stated_server_names`, ApacheStatedServerNamesFromTree): ServerName as
// the primary name and the exact ServerAlias names (server->names).
// Wildcard aliases (server->wild_names) are left out -- a host one of them
// matched counts under the primary name.  There is NO primary name when
//  - the configuration does not state a ServerName for `server`: httpd
//    then derives one (the main server gets the machine's name, a virtual
//    host on its own address the reverse name of that address), and a
//    derived name can be another site's;
//  - `server` is a virtual host whose server_hostname is the main record's
//    pointer: httpd gives an unnamed virtual host on a default address the
//    main server's name (server/vhost.c, ap_fini_vhost_config), and such a
//    host must not record under -- or be shown -- the main site's row;
//  - the name is one of httpd's placeholders for a virtual host without a
//    usable address ("bogus_host_without_forward_dns",
//    "bogus_host_without_reverse_dns");
//  - the main record is unknown (nullptr, or itself a virtual host) and
//    `server` is a virtual host: inheritance cannot be told apart.
// Read per request, never stored on a server context: a virtual host
// without directives of its own shares the main server's context.  nullptr
// gives no names.
ConfiguredHostNames ApacheConfiguredHostNames(
    const server_rec* server, const server_rec* main_server,
    const std::set<const server_rec*>& stated_server_names);

// Whether httpd's parsed configuration (`tree`, the top level of the
// directive tree) states a ServerName for `server`:
//  - the main record (`server` == `main_server`, not a virtual host): a
//    top-level ServerName directive;
//  - a virtual host: a ServerName directive directly inside the top-level
//    <VirtualHost> node the record was created from (the node's file name
//    and line equal the record's defn_name and defn_line_number).
// Directive names compare case-insensitively.  Included files and
// conditional sections are already spliced into the tree where they were
// read.  Anything else -- no tree, no record, no main record, a record
// without defn_name, no matching node -- is false.
bool ApacheConfigStatesServerName(const ap_directive_t* tree,
                                  const server_rec* server,
                                  const server_rec* main_server);

// Every record -- the main record and the virtual hosts on its `next`
// chain -- whose configuration states a ServerName.  Computed once per
// configuration, while the tree and the records are those of the same
// configuration; empty without a tree or a (non-virtual) main record.
std::set<const server_rec*> ApacheStatedServerNamesFromTree(
    const ap_directive_t* tree, const server_rec* main_server);

// Adds what `server` is, for its cache keyspace, to `identity`: the stated
// names of ApacheConfiguredHostNames, its wildcard ServerAlias names and the
// addresses of its <VirtualHost> line.
void AppendApacheSiteIdentity(
    const server_rec* server, const server_rec* main_server,
    const std::set<const server_rec*>& stated_server_names,
    SiteIdentity* identity);

}  // namespace net_instaweb

#endif  // PAGESPEED_APACHE_APACHE_SERVER_CONTEXT_H_

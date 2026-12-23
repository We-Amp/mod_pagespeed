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

#include "pagespeed/apache/apache_server_context.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>

// http_protocol.h includes httpd.h. We need to include httpd_includes.h, which
// captures Apache's OK macro as APACHE_OK and undefines it.
#include "http_protocol.h"  // NOLINT
// After http_protocol.h, which brings in httpd.h: the directive tree.
#include "http_config.h"  // NOLINT
#include "net/instaweb/rewriter/config/measurement_proxy_rewrite_options_manager.h"
#include "net/instaweb/rewriter/public/integrity_pins.h"
#include "net/instaweb/rewriter/public/measurement_proxy_url_namer.h"
#include "pagespeed/apache/apache_config.h"
#include "pagespeed/apache/apache_daemon_html.h"
#include "pagespeed/apache/apache_httpd_includes.h"
#include "pagespeed/apache/apache_request_context.h"
#include "pagespeed/apache/apache_rewrite_driver_factory.h"
#include "pagespeed/apache/instaweb_context.h"
#include "pagespeed/automatic/proxy_fetch.h"
#include "pagespeed/automatic/proxy_interface.h"
#include "pagespeed/kernel/base/file_system.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/statistics.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/http/http_names.h"
#include "pagespeed/system/daemon_html_purge_source.h"
#include "pagespeed/system/system_cache_path.h"
#include "pagespeed/system/uds_daemon_reader.h"

namespace net_instaweb {

const char ApacheServerContext::kProxyInterfaceStatsPrefix[] =
    "proxy-all-mode-";

ApacheServerContext::ApacheServerContext(ApacheRewriteDriverFactory* factory,
                                         server_rec* server,
                                         const StringPiece& version)
    : SystemServerContext(factory, server->server_hostname, server->port),
      apache_factory_(factory),
      server_rec_(server),
      version_(version.data(), version.size()),
      daemon_html_in_flight_(std::make_unique<ApacheDaemonHtmlInFlight>()),
      daemon_html_tick_runner_(std::make_unique<DaemonHtmlTickRunner>()) {
  // We may need the message handler for error messages very early, before
  // we get to InitServerContext in ChildInit().
  set_message_handler(apache_factory_->message_handler());

  // Currently, mod_pagespeed always runs upstream of mod_headers when used as
  // an origin server.  Note that in a proxy application, this might not be the
  // case.  I'm not sure how we can detect this on a per-request basis so
  // that might require a small refactor.
  //
  // TODO(jmarantz): We'd like to change this for various reasons but are unsure
  // of the impact.
  set_response_headers_finalized(false);
}

ApacheServerContext::~ApacheServerContext() {
  // Bounded: a prefork child told to stop exits from its signal handler,
  // and a frame it interrupted never resumes.
  static constexpr int64 kInFlightWaitMs = 5000;
  // The file purge fence leaves the admin purge path first, and lets go of
  // the engine.  Its refresh on the process's refresher thread is dropped,
  // or waited for within the bound; one still running is left with the
  // fence, and the adapter whose handle it reads, to the process exit.
  if (file_purge_fence_ != nullptr) {
    if (cache_path() != nullptr) {
      cache_path()->RemovePurgeObserver(file_purge_fence_.get());
    }
    file_purge_fence_->set_engine(nullptr);
    file_purge_fence_->Close();
    if (!DaemonFilePurgeRefresher::ForProcess()->CancelFor(
            file_purge_fence_.get(), kInFlightWaitMs)) {
      DaemonFilePurgeFence* const fence = file_purge_fence_.release();
      auto* const adapter = new std::shared_ptr<DaemonAdapter>(  // NOLINT
          daemon_adapter_);
      static_cast<void>(fence);
      static_cast<void>(adapter);
    }
  }
  // The engine goes first: out of the admin purge path, then once nothing
  // it handed out is still running.
  if (daemon_html_engine_ != nullptr) {
    if (daemon_html_observing_purges_ && cache_path() != nullptr) {
      cache_path()->RemovePurgeObserver(daemon_html_engine_.get());
    }
    // Bounded: a prefork child told to stop exits from its signal handler,
    // and a frame it interrupted between Enter and Leave never resumes.
    // Then everything that frame can still reach is left to the process
    // exit, not destroyed under it: the engine, the in-flight count, the
    // purge source the engine reads, and the daemon adapter whose handle
    // the engine's volume source hands out.
    // The tick thread first: its queued ticks are dropped, and a running
    // one is waited for within the same bound.
    if (daemon_html_tick_runner_->ShutDownFor(kInFlightWaitMs) &&
        daemon_html_in_flight_->WaitIdleFor(kInFlightWaitMs)) {
      daemon_html_engine_.reset();
    } else {
      // Left to the process exit on purpose, with the tick thread that may
      // still be in a tick of this engine.
      DaemonHtmlTickRunner* const tick_runner =
          daemon_html_tick_runner_.release();
      static_cast<void>(tick_runner);
      DaemonHtmlEngine* const engine = daemon_html_engine_.release();
      ApacheDaemonHtmlInFlight* const in_flight =
          daemon_html_in_flight_.release();
      SystemDaemonHtmlPurgeSource* const purge_source =
          daemon_html_purge_source_.release();
      // One more owner of the adapter, never released.
      auto* const adapter = new std::shared_ptr<DaemonAdapter>(  // NOLINT
          daemon_adapter_);
      // The fence too: an interrupted request may hold it.
      DaemonFilePurgeFence* const fence = file_purge_fence_.release();
      static_cast<void>(engine);
      static_cast<void>(in_flight);
      static_cast<void>(purge_source);
      static_cast<void>(adapter);
      static_cast<void>(fence);
    }
  }
}

void ApacheServerContext::InitStats(Statistics* statistics) {
  ProxyInterface::InitStats(kProxyInterfaceStatsPrefix, statistics);
  SystemServerContext::InitStats(statistics);
}

bool ApacheServerContext::InitPath(const GoogleString& path) {
  if (file_system()->IsDir(path.c_str(), message_handler()).is_true()) {
    return true;
  }
  bool ok = file_system()->RecursivelyMakeDir(path, message_handler());
  if (ok) {
    apache_factory_->AddCreatedDirectory(path);
  }
  return ok;
}

bool ApacheServerContext::RunDaemonStartupCheck(DaemonAdapterPool* pool) {
  const ApacheConfig* config = global_config();
  // Shared with every other virtual host of this configuration that names
  // the same socket and volume: one adapter, so each child opens ONE handle
  // on the volume (and starts its storage threads once) instead of one per
  // virtual host.  The check itself runs once per pair; later virtual hosts
  // reuse its verdict.
  //
  // The adapter logs through the handler of the first virtual host that
  // asks for the pair, and keeps it.  That changes no log: every virtual
  // host logs through the factory's handler (see the constructor), which
  // writes to the main server's error log and the shared message history.
  DCHECK_EQ(message_handler(), apache_factory_->message_handler());
  const DaemonAdapterPool::Checked checked =
      pool->GetOrCheck(config->daemon_socket_path(),
                       config->daemon_volume_path(), message_handler());
  daemon_adapter_ = checked.adapter;
  const bool ok = checked.status == DaemonStartupStatus::kOk;
  // Built whatever the verdict, and holding nothing open.  The serve arm
  // records exactly one class per response through it, and a null object
  // here would make "the daemon was not usable" and "this serve was not
  // counted" the same absence in the counters.
  if (daemon_adapter_->abi() != nullptr) {
    daemon_serve_stats_ = std::make_unique<DaemonServeStats>(
        daemon_adapter_->abi(), daemon_adapter_->volume_path());
  }
  return ok;
}

DaemonHtmlEngine* ApacheServerContext::daemon_html_engine() {
  std::call_once(daemon_html_engine_once_, [this] {
    const ApacheConfig* config = global_config();
    // Nothing is built for an unplugged server.
    if (config->unplugged()) return;
    const DaemonAbi* abi =
        daemon_adapter_ == nullptr ? nullptr : daemon_adapter_->abi();
    if (!DaemonHtmlCacheServes(config->daemon_html_cache()) ||
        !config->agent_optimize() || abi == nullptr) {
      // Nothing to serve: report-only, exactly as before.
      daemon_html_engine_ = NewDaemonHtmlEngineForPort(
          config->daemon_html_cache(), config->daemon_html_max_bytes(),
          config->log_dir(), abi, statistics(), timer(), message_handler(),
          config->agent_optimize(), config);
      return;
    }
    DaemonHtmlEngine::Config engine_config;
    engine_config.mode = DaemonHtmlModeFor(config->daemon_html_cache());
    engine_config.max_bytes = config->daemon_html_max_bytes();
    engine_config.agent_optimize = true;
    FillDaemonHtmlServeSettings(*config, &engine_config);
    ApplyDaemonHtmlPolicySettingsForPort(abi, &engine_config,
                                         message_handler());
    // This record's own names; a request served for another record that
    // shares this configuration names another site and is never stored or
    // served here.
    engine_config.host_names =
        ApacheConfiguredHostNames(server_rec_, apache_factory_->main_server(),
                                  apache_factory_->stated_server_names());
    engine_config.site = ApacheDaemonHtmlSiteId(server_rec_, this);
    // Every record of this configuration's cache path, from the
    // configuration: a global purge is fenced for each of their sites.
    for (const server_rec* server = apache_factory_->main_server();
         server != nullptr; server = server->next) {
      ApacheServerContext* context =
          InstawebContext::ServerContextFromServerRec(
              const_cast<server_rec*>(server));
      if (context == nullptr || context->cache_path() != cache_path()) {
        continue;
      }
      const GoogleString site = ApacheDaemonHtmlSiteId(server, context);
      if (IsSiteId(site) && std::find(engine_config.epoch_sites.begin(),
                                      engine_config.epoch_sites.end(), site) ==
                                engine_config.epoch_sites.end()) {
        engine_config.epoch_sites.push_back(site);
      }
    }
    if (IsSiteId(engine_config.site) &&
        std::find(engine_config.epoch_sites.begin(),
                  engine_config.epoch_sites.end(),
                  engine_config.site) == engine_config.epoch_sites.end()) {
      engine_config.epoch_sites.push_back(engine_config.site);
    }
    DaemonHtmlEngine::Deps deps;
    deps.substrate.abi = abi;
    // Asked at each use: the handle this process holds on the optimizer's
    // current volume, or none while the daemon is not usable or its volume
    // was replaced and not yet reopened.
    DaemonAdapter* adapter = daemon_adapter_.get();
    deps.substrate.cache_source = [adapter]() -> void* {
      return adapter->ServingHealth() == DaemonHealth::kReady
                 ? adapter->RecordCacheForRequest()
                 : nullptr;
    };
    deps.substrate.volume_replaced_ms = [adapter]() -> int64 {
      return adapter->VolumeReplacedAtMs();
    };
    deps.substrate.cache_path = adapter->volume_path();
    deps.substrate.notify_socket = adapter->socket_path();
    // This server's purge set and global purge as the cache path's polling
    // keeps them, and its cache.flush file.
    daemon_html_purge_source_ = std::make_unique<SystemDaemonHtmlPurgeSource>(
        global_options(), file_system(),
        DaemonHtmlCacheFlushPath(config->cache_flush_filename(),
                                 config->file_cache_path()));
    deps.purge_source = daemon_html_purge_source_.get();
    if (integrity_pins() != nullptr) {
      deps.integrity_pins_created_ms = integrity_pins()->created_ms();
    }
    deps.statistics = statistics();
    deps.timer = timer();
    deps.handler = message_handler();
    deps.limiter = ProcessDaemonHealNotifyLimiter();
    deps.grace_leak = ProcessDaemonHtmlGraceLeak();
    deps.budget = ProcessDaemonHtmlByteBudget();
    // The admin path's volume I/O runs inline on its request thread; the
    // ticks, which run on the tick thread (TickDaemonHtmlEngine), run their
    // I/O inline there.
    deps.runner = nullptr;
    deps.log_dir = config->log_dir();
    if (deps.log_dir.empty()) {
      message_handler()->Message(
          kWarning, "DaemonHtmlCache decision log is off: LogDir is not set");
    }
    daemon_html_engine_ = std::make_unique<DaemonHtmlEngine>(
        std::move(engine_config), std::move(deps));
    // The ticks run on their own thread (TickDaemonHtmlEngine); before a
    // serve decision the engine reads the breaker's record without waiting
    // when the last read is a tick old, so no request is decided on a state
    // older than one tick.
    daemon_html_engine_->set_breaker_peek_before_serve(
        config->cache_flush_poll_interval_sec());
    // Test equipment for the live circuit-breaker rows, from httpd's
    // environment, once per process (DaemonHtmlEngine::
    // SetPlantedForbiddenLineFileForTesting).
    const char* planted = getenv(kDaemonHtmlPlantedForbiddenLineEnv);
    if (planted != nullptr && *planted != '\0') {
      daemon_html_engine_->SetPlantedForbiddenLineFileForTesting(planted);
    }
    if (cache_path() != nullptr) {
      cache_path()->AddPurgeObserver(daemon_html_engine_.get());
      daemon_html_observing_purges_ = true;
      if (file_purge_fence_ != nullptr) {
        file_purge_fence_->set_engine(daemon_html_engine_.get());
      }
    }
  });
  return daemon_html_engine_.get();
}

void ApacheServerContext::TickDaemonHtmlEngine() {
  const ApacheConfig* config = global_config();
  if (!DaemonHtmlCacheServes(config->daemon_html_cache()) ||
      !config->agent_optimize()) {
    return;
  }
  DaemonHtmlEngine* engine = daemon_html_engine();
  if (engine == nullptr) return;
  // The serving conditions and the global purge at the purge-poll interval,
  // the site's epoch and the unpaired keys every ten seconds, and the
  // circuit breaker's record at most every 5 s: posted to the tick thread,
  // so this request never waits for the purge-epoch file or the record.
  daemon_html_tick_runner_->PostDue(engine, timer()->NowMs(),
                                    config->cache_flush_poll_interval_sec());
}

ApacheConfig* ApacheServerContext::global_config() {
  return ApacheConfig::DynamicCast(global_options());
}

DaemonReader* ApacheServerContext::NewDaemonReader() {
  const GoogleString& socket_path = global_config()->daemon_api_socket_path();
  if (socket_path.empty()) {
    return nullptr;  // Daemon API disabled: the console says "not configured".
  }
  return new UdsDaemonReader(thread_system(), timer(), socket_path,
                             message_handler());
}

const ApacheConfig* ApacheServerContext::global_config() const {
  return ApacheConfig::DynamicCast(global_options());
}

ApacheConfig* ApacheServerContext::SpdyConfigOverlay() {
  // While we no longer actually use the spdy config overlay, it's still
  // useful for backwards compatibility during parsing.
  if (spdy_config_overlay_.get() == nullptr) {
    spdy_config_overlay_ =
        std::make_unique<ApacheConfig>("spdy_overlay", thread_system());
    // We want to copy any implicit rewrite level from the parent,
    // so we don't end up overriding it with passthrough. It's also OK
    // to forward explicit one to an implicit one here, since an implicit
    // will never override an explicit one (even if its different).
    spdy_config_overlay_->SetDefaultRewriteLevel(global_config()->level());
  }
  return spdy_config_overlay_.get();
}

ApacheConfig* ApacheServerContext::NonSpdyConfigOverlay() {
  if (non_spdy_config_overlay_.get() == nullptr) {
    non_spdy_config_overlay_ =
        std::make_unique<ApacheConfig>("non_spdy_overlay", thread_system());
    // See ::SpdyConfigOverlay for explanation.
    non_spdy_config_overlay_->SetDefaultRewriteLevel(global_config()->level());
  }
  return non_spdy_config_overlay_.get();
}

void ApacheServerContext::CollapseConfigOverlaysAndComputeSignatures() {
  // These days we ignore the spdy overlay and merge-in the non-spdy one
  // unconditionally. A non-null spdy overlay means a <ModPagespeedIf spdy>
  // block carried directives, which are now silently dropped; warn once per
  // config load so the operator can remove the dead block.
  if (spdy_config_overlay_.get() != nullptr) {
    message_handler()->Message(
        kWarning,
        "<ModPagespeedIf spdy> is deprecated; its directives are ignored. "
        "Please remove the block from your configuration.");
  }
  if (non_spdy_config_overlay_.get() != nullptr) {
    global_config()->Merge(*non_spdy_config_overlay_);
  }

  SystemServerContext::CollapseConfigOverlaysAndComputeSignatures();

  spdy_config_overlay_.reset();
  non_spdy_config_overlay_.reset();
}

bool ApacheServerContext::StopBackgroundWork(
    std::chrono::steady_clock::time_point deadline) {
  const int64 left_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
  // The ticks first: a tick can post a refresh.
  const bool stopped =
      daemon_html_tick_runner_->ShutDownFor(std::max<int64>(0, left_ms));
  if (file_purge_fence_ != nullptr) file_purge_fence_->Close();
  return stopped;
}

bool ApacheServerContext::PoolDestroyed() {
  DCHECK_EQ(num_active_rewrite_drivers(), 0u);
  return apache_factory_->PoolDestroyed(this);
}

void ApacheServerContext::InitProxyFetchFactory() {
  proxy_fetch_factory_ = std::make_unique<ProxyFetchFactory>(this);
}

ApacheRequestContext* ApacheServerContext::NewApacheRequestContext(
    request_rec* request) {
  return new ApacheRequestContext(thread_system()->NewMutex(), timer(),
                                  request);
}

void ApacheServerContext::ReportNotFoundHelper(MessageType message_type,
                                               StringPiece error_message,
                                               request_rec* request,
                                               Variable* error_count) {
  error_count->Add(1);
  request->status = HttpStatus::kNotFound;
  message_handler()->Message(
      message_type, "%s %s: not found (404)",
      (error_message.empty() ? "(null)" : error_message.as_string().c_str()),
      error_count->GetName().as_string().c_str());
}

GoogleString ApacheServerContext::FormatOption(StringPiece option_name,
                                               StringPiece args) {
  return StrCat("ModPagespeed", option_name, " ", args);
}

void ApacheServerContext::ChildInit(SystemRewriteDriverFactory* f) {
  if (global_config()->proxy_all_requests_mode()) {
    apache_factory_->SetNeedSchedulerThread();
    if (global_config()->measurement_proxy_mode()) {
      measurement_url_namer_ = std::make_unique<MeasurementProxyUrlNamer>(
          global_config()->measurement_proxy_root(),
          global_config()->measurement_proxy_password());
      set_url_namer(measurement_url_namer_.get());
      SetRewriteOptionsManager(new MeasurementProxyRewriteOptionsManager(
          this, global_config()->measurement_proxy_root(),
          global_config()->measurement_proxy_password()));
    }
  }
  SystemServerContext::ChildInit(f);
  // The optimizer-daemon start-up check ran in the parent, before the shared
  // message buffer existed; repeat a refusal so the admin console's message
  // history shows it.
  if (daemon_adapter_ != nullptr) {
    daemon_adapter_->ReannounceStartupRefusal();
    daemon_adapter_->PublishVolumeState(
        apache_factory_->statistics(),
        global_options()->in_place_rewriting_enabled());
  }
  // The fence that keeps a purged URL from being stored or served from the
  // optimizer's cache, at child start whatever the HTML cache does: this
  // record's site first, then those of the records that share this
  // configuration, whose files are stored under their own sites.
  std::vector<GoogleString> sites = {ApacheDaemonHtmlSiteId(server_rec_, this)};
  for (const server_rec* server = apache_factory_->main_server();
       server != nullptr; server = server->next) {
    if (InstawebContext::ServerContextFromServerRec(
            const_cast<server_rec*>(server)) != this) {
      continue;
    }
    const GoogleString site = ApacheDaemonHtmlSiteId(server, this);
    if (IsSiteId(site) &&
        std::find(sites.begin(), sites.end(), site) == sites.end()) {
      sites.push_back(site);
    }
  }
  file_purge_fence_ = NewDaemonFilePurgeFenceForServer(
      daemon_adapter_.get(), /*open_on_purge=*/true, global_options(),
      file_system(), std::move(sites), timer(), message_handler(),
      /*runner=*/nullptr, statistics());
  if (file_purge_fence_ == nullptr) return;
  if (cache_path() != nullptr) {
    cache_path()->AddPurgeObserver(file_purge_fence_.get());
  }
  // The child's volume handle is opened now, before it serves, as an nginx
  // worker does at start: the open waits for the volume-open lock, which the
  // children that start together take in turn, so each ends with a handle.
  // Opened on another thread instead, a request arriving while that thread
  // waits finds the open under way and goes to the origin, neither served
  // from the HTML cache nor stored in it.
  if (daemon_adapter_->ServingHealth() == DaemonHealth::kReady) {
    daemon_adapter_->RecordCacheAtWorkerStart();
  }
  // The purge time is read now, on this process's refresher thread, with
  // that handle, rather than on this child's first request: until it is
  // read, every file of the fence's sites is neither stored nor served, and
  // with prefork each child would otherwise fence its own first request.
  // The HTML cache engine is built on first use, so it is not set on the
  // fence yet.
  file_purge_fence_->RequestRead();
}

namespace {

// httpd's names for a virtual host it could not name (server/vhost.c,
// ap_fini_vhost_config): never a site's name.
bool IsHttpdPlaceholderName(StringPiece name) {
  return name == "bogus_host_without_forward_dns" ||
         name == "bogus_host_without_reverse_dns";
}

}  // namespace

namespace {

bool IsDirective(const ap_directive_t* node, const char* name) {
  return node->directive != nullptr && StringCaseEqual(node->directive, name);
}

// A ServerName directive among the siblings starting at `first`.
bool HasServerName(const ap_directive_t* first) {
  for (const ap_directive_t* node = first; node != nullptr; node = node->next) {
    if (IsDirective(node, "ServerName")) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool ApacheConfigStatesServerName(const ap_directive_t* tree,
                                  const server_rec* server,
                                  const server_rec* main_server) {
  if (tree == nullptr || server == nullptr || main_server == nullptr ||
      main_server->is_virtual) {
    return false;
  }
  if (!server->is_virtual) {
    // Only the main record itself; any other non-virtual record is unknown.
    return server == main_server && HasServerName(tree);
  }
  if (server->defn_name == nullptr) {
    return false;
  }
  for (const ap_directive_t* node = tree; node != nullptr; node = node->next) {
    if (IsDirective(node, "<VirtualHost") && node->filename != nullptr &&
        node->line_num >= 0 &&
        static_cast<unsigned>(node->line_num) == server->defn_line_number &&
        strcmp(node->filename, server->defn_name) == 0) {
      return HasServerName(node->first_child);
    }
  }
  return false;
}

std::set<const server_rec*> ApacheStatedServerNamesFromTree(
    const ap_directive_t* tree, const server_rec* main_server) {
  std::set<const server_rec*> stated;
  if (tree == nullptr || main_server == nullptr || main_server->is_virtual) {
    return stated;
  }
  for (const server_rec* server = main_server; server != nullptr;
       server = server->next) {
    if (ApacheConfigStatesServerName(tree, server, main_server)) {
      stated.insert(server);
    }
  }
  return stated;
}

ConfiguredHostNames ApacheConfiguredHostNames(
    const server_rec* server, const server_rec* main_server,
    const std::set<const server_rec*>& stated_server_names) {
  ConfiguredHostNames names;
  if (server == nullptr) {
    return names;
  }
  // A main record that is itself a virtual host is not one: unknown.
  if (main_server != nullptr && main_server->is_virtual) {
    main_server = nullptr;
  }
  const bool is_main = server == main_server || !server->is_virtual;
  // A virtual host without ServerName on a default address shares the main
  // server's server_hostname POINTER; a configured ServerName is always its
  // own allocation, so pointer equality means "inherited".  The stated set
  // already leaves such a host out; this stays as a second check.
  const bool inherited =
      !is_main && (main_server == nullptr ||
                   server->server_hostname == main_server->server_hostname);
  const bool stated = stated_server_names.count(server) != 0;
  if (stated && server->server_hostname != nullptr && !inherited &&
      !IsHttpdPlaceholderName(server->server_hostname)) {
    names.primary = server->server_hostname;
  }
  // Exact ServerAlias names only -- always stated by the configuration;
  // Apache keeps the wildcard ones apart in server->wild_names.
  if (server->names != nullptr) {
    const char* const* aliases =
        reinterpret_cast<const char* const*>(server->names->elts);
    for (int i = 0; i < server->names->nelts; ++i) {
      if (aliases[i] != nullptr) {
        names.aliases.push_back(aliases[i]);
      }
    }
  }
  return names;
}

void AppendApacheSiteIdentity(
    const server_rec* server, const server_rec* main_server,
    const std::set<const server_rec*>& stated_server_names,
    SiteIdentity* identity) {
  if (server == nullptr) {
    return;
  }
  ConfiguredHostNames names =
      ApacheConfiguredHostNames(server, main_server, stated_server_names);
  if (!names.primary.empty()) {
    identity->names.push_back(names.primary);
  }
  identity->names.insert(identity->names.end(), names.aliases.begin(),
                         names.aliases.end());
  if (server->wild_names != nullptr) {
    const char* const* wild =
        reinterpret_cast<const char* const*>(server->wild_names->elts);
    for (int i = 0; i < server->wild_names->nelts; ++i) {
      if (wild[i] != nullptr) {
        identity->names.push_back(wild[i]);
      }
    }
  }
  for (const server_addr_rec* addr = server->addrs; addr != nullptr;
       addr = addr->next) {
    if (addr->host_addr == nullptr) {
      continue;
    }
    char ip[64];
    if (apr_sockaddr_ip_getbuf(ip, sizeof(ip), addr->host_addr) !=
        APR_SUCCESS) {
      continue;
    }
    const bool v6 = addr->host_addr->family != APR_INET;
    identity->listen_addresses.push_back(StrCat(
        v6 ? "[" : "", ip, v6 ? "]:" : ":", IntegerToString(addr->host_port)));
  }
}

}  // namespace net_instaweb

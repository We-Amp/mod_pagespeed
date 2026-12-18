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

#ifndef NGX_REWRITE_DRIVER_FACTORY_H_
#define NGX_REWRITE_DRIVER_FACTORY_H_

extern "C" {
#include <ngx_auto_config.h>
#if (NGX_THREADS)
#include <ngx_thread.h>
#endif
#include <ngx_config.h>
#include <ngx_core.h>
#include <ngx_http.h>
#include <ngx_log.h>
}

#include <memory>
#include <set>

#include "pagespeed/kernel/base/md5_hasher.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/system/daemon_adapter_pool.h"
#include "pagespeed/system/system_rewrite_driver_factory.h"

namespace net_instaweb {

class CurlUrlAsyncFetcher;
class NgxMessageHandler;
class NgxRewriteOptions;
class NgxServerContext;
class NgxUrlAsyncFetcher;
class SharedCircularBuffer;
class SharedMemRefererStatistics;
class Statistics;
class SystemThreadSystem;

enum ProcessScriptVariablesMode { kOff, kLegacyRestricted, kAll };

class NgxRewriteDriverFactory : public SystemRewriteDriverFactory {
 public:
  // We take ownership of the thread system.
  explicit NgxRewriteDriverFactory(const ProcessContext& process_context,
                                   SystemThreadSystem* system_thread_system,
                                   StringPiece hostname, int port);
  ~NgxRewriteDriverFactory() override;
  Hasher* NewHasher() override;
  UrlAsyncFetcher* AllocateFetcher(SystemRewriteOptions* config) override;
  MessageHandler* DefaultHtmlParseMessageHandler() override;
  MessageHandler* DefaultMessageHandler() override;
  FileSystem* DefaultFileSystem() override;
  Timer* DefaultTimer() override;
  // Create a new RewriteOptions.  In this implementation it will be an
  // NgxRewriteOptions, and it will have CoreFilters explicitly set.
  RewriteOptions* NewRewriteOptions() override;
  RewriteOptions* NewRewriteOptionsForQuery() override;
  ServerContext* NewDecodingServerContext() override;
  // Check resolver configured or not.
  bool CheckResolver();

  // Initializes all the statistics objects created transitively by
  // NgxRewriteDriverFactory, including nginx-specific and
  // platform-independent statistics.
  static void InitStats(Statistics* statistics);
  NgxServerContext* MakeNgxServerContext(StringPiece hostname, int port);
  ServerContext* NewServerContext() override;
  void ShutDown() override;

  // Starts pagespeed threads if they've not been started already.  Must be
  // called after the caller has finished any forking it intends to do.
  void StartThreads();

  void SetServerContextMessageHandler(ServerContext* server_context,
                                      ngx_log_t* log);

  NgxMessageHandler* ngx_message_handler() { return ngx_message_handler_; }

  void NonStaticInitStats(Statistics* statistics) override {
    InitStats(statistics);
  }

  void SetMainConf(NgxRewriteOptions* main_conf);

  void set_resolver(ngx_resolver_t* resolver) { resolver_ = resolver; }
  void set_resolver_timeout(ngx_msec_t resolver_timeout) {
    resolver_timeout_ =
        resolver_timeout == NGX_CONF_UNSET_MSEC ? 1000 : resolver_timeout;
  }
  bool use_native_fetcher() { return use_native_fetcher_; }
  void set_use_native_fetcher(bool x) { use_native_fetcher_ = x; }
  int native_fetcher_max_keepalive_requests() {
    return native_fetcher_max_keepalive_requests_;
  }
  void set_native_fetcher_max_keepalive_requests(int x) {
    native_fetcher_max_keepalive_requests_ = x;
  }
  ProcessScriptVariablesMode process_script_variables() {
    return process_script_variables_mode_;
  }

  void LoggingInit(ngx_log_t* log, bool may_install_crash_handler);

  // The thread-count divisor: how many worker processes the master forks,
  // each with its own copy of this factory's worker pools.  Set from the core
  // module's configuration in ps_init_module, before FinalizeThreadCounts().
  void set_worker_process_count(int count) { worker_process_count_ = count; }

  // worker_processes is final only once the whole configuration, including
  // the core module's defaults, has been read -- after this factory's Init()
  // in ps_create_main_conf.  ps_init_module resolves the counts instead.
  bool ThreadCountsKnownAtInit() override { return false; }
  // nginx verifies Web Bot Auth signatures (ngx_webbotauth_handler.cc).
  bool SupportsWebBotAuth() const override { return true; }
  int ConcurrentProcessCount() override { return worker_process_count_; }

  // Informational unless the minimum counts had to be used: nginx's default
  // error_log level is error, but the summary is not a warning.
  void EmitThreadCountSummary(bool minimum_used,
                              const GoogleString& message) override;

  void ShutDownMessageHandlers() override;

  // The optimizer-daemon adapters of this configuration, one per distinct
  // (DaemonSocketPath, DaemonVolumePath) pair: every server block naming the
  // same pair shares one adapter, so a worker holds one handle on a volume
  // however many server blocks use it.  A reload builds a new factory, and
  // with it a new pool, so the start-up check runs again per configuration.
  DaemonAdapterPool* daemon_adapter_pool() { return &daemon_adapter_pool_; }

  void SetCircularBuffer(SharedCircularBuffer* buffer) override;

  bool SetProcessScriptVariables(ProcessScriptVariablesMode mode) {
    if (!process_script_variables_set_) {
      process_script_variables_mode_ = mode;
      process_script_variables_set_ = true;
      return true;
    }
    return false;
  }

  // Returns true the first time a given deprecated option name is seen
  // (case-insensitively) by this factory, so the deprecation warning is logged
  // once per name per configuration load rather than once per occurrence.
  bool FirstUseOfDeprecatedOption(StringPiece name) {
    return deprecated_options_seen_.insert(name.as_string()).second;
  }

 private:
  bool threads_started_;
  NgxMessageHandler* ngx_message_handler_;
  NgxMessageHandler* ngx_html_parse_message_handler_;

  std::vector<NgxUrlAsyncFetcher*> ngx_url_async_fetchers_;
  ngx_log_t* log_;
  ngx_msec_t resolver_timeout_;
  ngx_resolver_t* resolver_;
  bool use_native_fetcher_;
  int native_fetcher_max_keepalive_requests_;

  using NgxMessageHandlerSet = std::set<NgxMessageHandler*>;
  NgxMessageHandlerSet server_context_message_handlers_;

  // Owned by the superclass.
  // TODO(jefftk): merge the nginx and apache ways of doing this.
  SharedCircularBuffer* ngx_shared_circular_buffer_;

  GoogleString hostname_;
  int port_;
  ProcessScriptVariablesMode process_script_variables_mode_;
  bool process_script_variables_set_;
  bool shut_down_;
  int worker_process_count_;
  DaemonAdapterPool daemon_adapter_pool_;
  StringSetInsensitive deprecated_options_seen_;

  NgxRewriteDriverFactory(const NgxRewriteDriverFactory&) = delete;
  NgxRewriteDriverFactory& operator=(const NgxRewriteDriverFactory&) = delete;
};

}  // namespace net_instaweb

#endif  // NGX_REWRITE_DRIVER_FACTORY_H_

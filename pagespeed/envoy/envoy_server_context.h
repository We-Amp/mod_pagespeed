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

// Manage pagespeed state across requests.  Compare to ApacheResourceManager.

#pragma once

#include <map>
#include <memory>
#include <mutex>

#include "pagespeed/envoy/envoy_message_handler.h"
#include "pagespeed/envoy/envoy_vhost_config.h"
#include "pagespeed/system/system_server_context.h"

namespace net_instaweb {

class EnvoyRewriteDriverFactory;
class EnvoyRewriteOptions;
class SystemRequestContext;

class EnvoyServerContext : public SystemServerContext {
 public:
  EnvoyServerContext(EnvoyRewriteDriverFactory* factory, StringPiece hostname,
                     int port);

  // We don't allow ProxyFetch to fetch HTML via MapProxyDomain. We will call
  // set_trusted_input() on any ProxyFetches we use to transform internal HTML.
  bool ProxiesHtml() const override { return false; }

  StringPiece server_type() const override { return "envoy"; }

  // Creates the UDS-backed DaemonReader for the /v1/daemon/* admin
  // endpoints, from the configured DaemonApiSocketPath, or
  // nullptr when that path is empty (daemon API disabled).  See
  // SystemServerContext::NewDaemonReader().
  DaemonReader* NewDaemonReader() override;

  // Call only when you need an EnvoyRewriteOptions.  If you don't need
  // Envoy-specific behavior, call global_options() instead which doesn't
  // downcast.
  EnvoyRewriteOptions* config();

  EnvoyRewriteDriverFactory* envoy_rewrite_driver_factory() {
    return envoy_factory_;
  }
  // A context for work that belongs to no connection: this server is reached
  // at 127.0.0.1.
  SystemRequestContext* NewRequestContext();
  // `hostname` is the host the client asked for, without a port.  `local_ip`,
  // `local_port` and `local_scheme` say how this server reaches itself, and
  // come from the client's connection, never from the request.
  SystemRequestContext* NewRequestContext(StringPiece hostname,
                                          StringPiece local_ip, int local_port,
                                          StringPiece local_scheme);

  EnvoyMessageHandler* envoy_message_handler() {
    return dynamic_cast<EnvoyMessageHandler*>(message_handler());
  }

  GoogleString FormatOption(StringPiece option_name, StringPiece args) override;

  // VirtualHost configuration support.
  // Returns the VHost config manager for this server context.
  EnvoyVHostConfigManager* vhost_config_manager() {
    return &vhost_config_manager_;
  }

  // Find options for a given hostname. Returns nullptr if no VHost matches,
  // in which case global_options() should be used.
  const EnvoyRewriteOptions* FindOptionsForHost(StringPiece hostname) const;

  // Get options for a request, taking VHost configuration into account.
  // If a VHost matches the hostname, returns those options merged with global.
  // Otherwise returns global_options().
  // The returned pointer is valid for the lifetime of this server context.
  const RewriteOptions* GetOptionsForHost(StringPiece hostname);

  // Returns a copy of `base` (global_options() or a GetOptionsForHost()
  // result) for one request; the caller owns it.  Per-host options are cached
  // from the first request for the host, so the copy of per-host options
  // takes the server's current cache invalidation state (the flush timestamp
  // and the purged URLs): flushes and purges recorded since then apply to it.
  RewriteOptions* NewRequestOptions(const RewriteOptions& base);

 private:
  EnvoyRewriteDriverFactory* envoy_factory_;
  EnvoyVHostConfigManager vhost_config_manager_;
  // Merged global + VHost options, one entry per configured VHost (keyed by
  // that VHost's options), shared by all worker threads.
  std::mutex merged_options_mutex_;
  std::map<const EnvoyRewriteOptions*, std::unique_ptr<EnvoyRewriteOptions>>
      merged_options_cache_;
  EnvoyServerContext(const EnvoyServerContext&) = delete;
  EnvoyServerContext& operator=(const EnvoyServerContext&) = delete;
};

}  // namespace net_instaweb

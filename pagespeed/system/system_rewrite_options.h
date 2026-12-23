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

#ifndef PAGESPEED_SYSTEM_SYSTEM_REWRITE_OPTIONS_H_
#define PAGESPEED_SYSTEM_SYSTEM_REWRITE_OPTIONS_H_

#include <set>
#include <utility>

#include "net/instaweb/rewriter/public/rewrite_options.h"
#include "net/instaweb/rewriter/static_asset_config.pb.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/fast_wildcard_group.h"
#include "pagespeed/kernel/base/hasher.h"
#include "pagespeed/kernel/base/string.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/http/client_directives.h"
#include "pagespeed/kernel/http/google_url.h"
#include "pagespeed/kernel/util/copy_on_write.h"
#include "pagespeed/system/cache_flush_file.h"
#include "pagespeed/system/external_server_spec.h"
#include "pagespeed/system/operator_policy.h"

namespace net_instaweb {

class MessageHandler;

// This manages configuration options specific to server implementations of
// pagespeed optimization libraries, such as mod_pagespeed and ngx_pagespeed.
class SystemRewriteOptions : public RewriteOptions {
 public:
  using StaticAssetSet = std::set<StaticAssetEnum::StaticAsset>;

  static const char kBlockPurges[];
  static const char kCentralControllerPort[];
  static const char kDaemonServeHonorRequestFreshness[];
  static const char kPopularityContestMaxInFlight[];
  static const char kPopularityContestMaxQueueSize[];
  static const char kStaticAssetCDN[];
  static const char kRedisServer[];
  static const char kRedisReconnectionDelayMs[];
  static const char kRedisTimeoutUs[];
  static const char kRedisDatabaseIndex[];
  static const char kRedisTTLSec[];
  static const char kRedisPassword[];
  static const char kRedisUser[];

  static constexpr int kMemcachedDefaultPort = 11211;
  static constexpr int kRedisDefaultPort = 6379;

  static void Initialize();
  static void Terminate();

  SystemRewriteOptions(const StringPiece& description,
                       ThreadSystem* thread_system);
  explicit SystemRewriteOptions(ThreadSystem* thread_system);
  ~SystemRewriteOptions() override;

  void Merge(const RewriteOptions& src) override;

  OptionSettingResult ParseAndSetOptionFromName1(
      StringPiece name, StringPiece arg, GoogleString* msg,
      MessageHandler* handler) override;

  // RewriteOptions::DeprecatedOptionMessage plus the retired options of the
  // removed central controller.
  static bool DeprecatedOptionMessage(StringPiece name, GoogleString* message);

  OptionSettingResult ParseAndSetOptionFromName2(
      StringPiece name, StringPiece arg1, StringPiece arg2, GoogleString* msg,
      MessageHandler* handler) override;

  GoogleString SubclassSignatureLockHeld() override;

  int64 file_cache_clean_size_kb() const {
    return file_cache_clean_size_kb_.value();
  }
  bool has_file_cache_clean_size_kb() const {
    return file_cache_clean_size_kb_.was_set();
  }
  void set_file_cache_clean_size_kb(int64 x) {
    set_option(x, &file_cache_clean_size_kb_);
  }
  int file_cache_small_tier_percent() const {
    return file_cache_small_tier_percent_.value();
  }
  bool has_file_cache_small_tier_percent() const {
    return file_cache_small_tier_percent_.was_set();
  }
  void set_file_cache_small_tier_percent(int x) {
    set_option(x, &file_cache_small_tier_percent_);
  }
  int64 lru_cache_byte_limit() const { return lru_cache_byte_limit_.value(); }
  void set_lru_cache_byte_limit(int64 x) {
    set_option(x, &lru_cache_byte_limit_);
  }
  int64 lru_cache_kb_per_process() const {
    return lru_cache_kb_per_process_.value();
  }
  void set_lru_cache_kb_per_process(int64 x) {
    set_option(x, &lru_cache_kb_per_process_);
  }
  bool use_shared_mem_locking() const {
    return use_shared_mem_locking_.value();
  }
  void set_use_shared_mem_locking(bool x) {
    set_option(x, &use_shared_mem_locking_);
  }
  bool compress_metadata_cache() const {
    return compress_metadata_cache_.value();
  }
  void set_compress_metadata_cache(bool x) {
    set_option(x, &compress_metadata_cache_);
  }
  bool cyclone_zero_copy() const { return cyclone_zero_copy_.value(); }
  void set_cyclone_zero_copy(bool x) { set_option(x, &cyclone_zero_copy_); }
  bool cyclone_zero_copy_serve() const {
    return cyclone_zero_copy_serve_.value();
  }
  // Whether CycloneZeroCopyServe was explicitly configured (as opposed to
  // taking the default).  The Apache aliased serve is opt-in experimental:
  // it activates only on an explicit "CycloneZeroCopyServe on", mirroring
  // the nginx rollout posture of shipping the sink default-off first.
  bool has_cyclone_zero_copy_serve() const {
    return cyclone_zero_copy_serve_.was_set();
  }
  void set_cyclone_zero_copy_serve(bool x) {
    set_option(x, &cyclone_zero_copy_serve_);
  }
  int64 cyclone_ram_cache_kb() const { return cyclone_ram_cache_kb_.value(); }
  void set_cyclone_ram_cache_kb(int64 x) {
    set_option(x, &cyclone_ram_cache_kb_);
  }
  bool async_metadata_l2_writes() const {
    return async_metadata_l2_writes_.value();
  }
  void set_async_metadata_l2_writes(bool x) {
    set_option(x, &async_metadata_l2_writes_);
  }
  bool statistics_enabled() const { return statistics_enabled_.value(); }
  void set_statistics_enabled(bool x) { set_option(x, &statistics_enabled_); }
  bool statistics_logging_enabled() const {
    return statistics_logging_enabled_.value();
  }
  void set_statistics_logging_enabled(bool x) {
    set_option(x, &statistics_logging_enabled_);
  }
  int64 statistics_logging_max_file_size_kb() const {
    return statistics_logging_max_file_size_kb_.value();
  }
  const GoogleString& statistics_logging_charts_css() const {
    return statistics_logging_charts_css_.value();
  }
  const GoogleString& statistics_logging_charts_js() const {
    return statistics_logging_charts_js_.value();
  }
  int64 statistics_logging_interval_ms() const {
    return statistics_logging_interval_ms_.value();
  }
  void set_statistics_logging_interval_ms(int64 x) {
    set_option(x, &statistics_logging_interval_ms_);
  }
  const GoogleString& file_cache_path() const {
    return file_cache_path_.value();
  }
  void set_file_cache_path(const GoogleString& x) {
    set_option(x, &file_cache_path_);
  }
  const GoogleString& log_dir() const { return log_dir_.value(); }
  void set_log_dir(const GoogleString& x) { set_option(x, &log_dir_); }
  const ExternalClusterSpec& memcached_servers() const {
    return memcached_servers_.value();
  }
  void set_memcached_servers(const ExternalClusterSpec& x) {
    set_option(x, &memcached_servers_);
  }
  int memcached_threads() const { return memcached_threads_.value(); }
  void set_memcached_threads(int x) { set_option(x, &memcached_threads_); }
  int memcached_timeout_us() const { return memcached_timeout_us_.value(); }
  bool has_memcached_timeout_us() const {
    return memcached_timeout_us_.was_set();
  }
  void set_memcached_timeout_us(int x) {
    set_option(x, &memcached_timeout_us_);
  }
  const ExternalServerSpec& redis_server() const {
    return redis_server_.value();
  }
  void set_redis_server(const ExternalServerSpec& x) {
    set_option(x, &redis_server_);
  }
  int64 redis_reconnection_delay_ms() const {
    return redis_reconnection_delay_ms_.value();
  }
  int64 redis_timeout_us() const { return redis_timeout_us_.value(); }
  void set_redis_timeout_us(int64 x) { set_option(x, &redis_timeout_us_); }
  int redis_database_index() const { return redis_database_index_.value(); }
  bool has_redis_database_index() const {
    return redis_database_index_.was_set();
  }
  int redis_ttl_sec() const { return redis_ttl_sec_.value(); }
  bool has_redis_ttl_sec() const { return redis_ttl_sec_.was_set(); }
  const GoogleString& redis_password() const { return redis_password_.value(); }
  const GoogleString& redis_user() const { return redis_user_.value(); }
  int64 slow_file_latency_threshold_us() const {
    return slow_file_latency_threshold_us_.value();
  }
  bool has_slow_file_latency_threshold_us() const {
    return slow_file_latency_threshold_us_.was_set();
  }
  void set_slow_file_latency_threshold_us(int64 x) {
    set_option(x, &slow_file_latency_threshold_us_);
  }
  const GoogleString& fetcher_proxy() const { return fetcher_proxy_.value(); }
  void set_fetcher_proxy(const GoogleString& x) {
    set_option(x, &fetcher_proxy_);
  }

  // Cache flushing configuration.
  void set_cache_flush_poll_interval_sec(int64 num_seconds) {
    set_option(num_seconds, &cache_flush_poll_interval_sec_);
  }
  int64 cache_flush_poll_interval_sec() const {
    return cache_flush_poll_interval_sec_.value();
  }
  void set_cache_flush_filename(const StringPiece& sp) {
    set_option(sp.as_string(), &cache_flush_filename_);
  }
  const GoogleString& cache_flush_filename() const {
    return cache_flush_filename_.value();
  }
  // What names the purge record and the flush file.  Valid while these
  // options are.
  CacheFlushSettings cache_flush_settings() const {
    CacheFlushSettings settings;
    settings.enable_cache_purge = enable_cache_purge();
    settings.cache_flush_filename = cache_flush_filename();
    settings.file_cache_path = file_cache_path();
    return settings;
  }

  const GoogleString& https_options() const { return https_options_.value(); }
  const GoogleString& ssl_cert_directory() const {
    return ssl_cert_directory_.value();
  }
  const GoogleString& ssl_cert_file() const { return ssl_cert_file_.value(); }

  int64 slurp_flush_limit() const { return slurp_flush_limit_.value(); }
  void set_slurp_flush_limit(int64 x) { set_option(x, &slurp_flush_limit_); }
  bool slurp_read_only() const { return slurp_read_only_.value(); }
  void set_slurp_read_only(bool x) { set_option(x, &slurp_read_only_); }
  bool rate_limit_background_fetches() const {
    return rate_limit_background_fetches_.value();
  }
  const GoogleString& slurp_directory() const {
    return slurp_directory_.value();
  }
  void set_slurp_directory(const GoogleString& x) {
    set_option(x, &slurp_directory_);
  }
  bool disable_loopback_routing() const {
    return disable_loopback_routing_.value();
  }
  // OPT-IN, DEFAULT FALSE.  When false the admin/statistics/console/message
  // access checks behave exactly as they always have (Host-header matched,
  // default-open when no *Domains allowlist is configured).  When true the
  // checks deny non-loopback clients unless an explicit *Domains allowlist is
  // configured; the loopback decision uses the validated client IP supplied by
  // the caller, never the client-controlled Host header.  See AllowDomain().
  bool strict_admin_access() const { return strict_admin_access_.value(); }
  // OPT-IN, DEFAULT FALSE.  The operator declares the admin pages public on
  // purpose.  Changes what is logged and what the console reports about
  // non-loopback admin requests.  When on, HTML cache breaker re-arm requests
  // are accepted from the server itself only.
  bool public_admin_access() const { return public_admin_access_.value(); }
  bool fetch_with_gzip() const { return fetch_with_gzip_.value(); }

  // Web-Bot-Auth (default off; observe-only unless
  // WebBotAuthBotDetection is also on -- see that accessor below). Parsed on
  // every port; read only by ports whose factory SupportsWebBotAuth().
  bool web_bot_auth() const { return web_bot_auth_.value(); }
  bool web_bot_auth_telemetry() const {
    return web_bot_auth_telemetry_.value();
  }
  // Default off: only with this on does a verified signature feed PageSpeed's
  // bot detection (RequestProperties::IsBot). Everything WebBotAuth does
  // otherwise stays observe-only.
  bool web_bot_auth_bot_detection() const {
    return web_bot_auth_bot_detection_.value();
  }
  // Default off: with it on, a request signed by a key no configured source
  // holds is served as a known agent (agent class 3). It grants nothing that
  // needs a proven identity (see WebBotAuthService).
  bool web_bot_auth_accept_unknown_signers() const {
    return web_bot_auth_accept_unknown_signers_.value();
  }
  // Opt-in counter mode (experimental): "off" (default/empty) |
  // "private" | "public". Gates the /.well-known/webbotauth-counter endpoint.
  const GoogleString& web_bot_auth_public_counter() const {
    return web_bot_auth_public_counter_.value();
  }
  const GoogleString& web_bot_auth_directory_host() const {
    return web_bot_auth_directory_host_.value();
  }
  const GoogleString& web_bot_auth_verified_bots() const {
    return web_bot_auth_verified_bots_.value();
  }
  // Path to a local JWKS file (the signer's published key directory, copied
  // locally by the operator). A1 v1 verifies against this file; automatic
  // network refresh is a follow-up.
  const GoogleString& web_bot_auth_key_directory_file() const {
    return web_bot_auth_key_directory_file_.value();
  }
  // Network warm-fetch (all default empty => off; the local-file behavior is
  // preserved exactly when unset). The operator maps the signer's directory_host
  // to a JWKS `Url` that a background thread fetches off-request, SSRF-guarded by
  // the `Allowlist` of https origins; resolved keys are cached and read
  // cache-only on the request path. Warm-fetch is active only when the url AND
  // the allowlist AND web_bot_auth_directory_host are all non-empty.
  const GoogleString& web_bot_auth_key_directory_url() const {
    return web_bot_auth_key_directory_url_.value();
  }
  const GoogleString& web_bot_auth_key_directory_allowlist() const {
    return web_bot_auth_key_directory_allowlist_.value();
  }
  const GoogleString& web_bot_auth_key_directory_refresh_sec() const {
    return web_bot_auth_key_directory_refresh_sec_.value();
  }
  // True when the configuration sets any of the WebBotAuth* options, to any
  // value.
  bool AnyWebBotAuthOptionSet() const;
  int64 ipro_max_response_bytes() const {
    return ipro_max_response_bytes_.value();
  }
  int64 ipro_max_concurrent_recordings() const {
    return ipro_max_concurrent_recordings_.value();
  }
  int64 default_shared_memory_cache_kb() const {
    return default_shared_memory_cache_kb_.value();
  }
  void set_default_shared_memory_cache_kb(int64 x) {
    set_option(x, &default_shared_memory_cache_kb_);
  }
  int shm_metadata_cache_checkpoint_interval_sec() const {
    return shm_metadata_cache_checkpoint_interval_sec_.value();
  }
  // Which cache purges over the network are refused (BlockPurges).
  PurgeFacts::Setting block_purges() const {
    PurgeFacts::Setting setting;
    setting.mask = block_purges_.value();
    setting.was_set = block_purges_.was_set();
    return setting;
  }
  void set_block_purges(int mask) { set_option(mask, &block_purges_); }

  // IgnoreClientDirectives with DaemonServeHonorRequestFreshness, the older
  // name for its word reload-files, applied.
  int ignored_client_directives() const override;
  // Whether a client's reload bypasses the optimizer's copy of a file.
  bool daemon_serve_honor_request_freshness() const {
    return (ignored_client_directives() & kIgnoreReloadFiles) == 0;
  }

  void set_purge_method(const GoogleString& x) {
    set_option(x, &purge_method_);
  }
  const GoogleString& purge_method() const { return purge_method_.value(); }

  bool AllowDomain(const GoogleUrl& url,
                   const FastWildcardGroup& wildcard_group) const;

  // Strict-mode-aware variant of AllowDomain().  `client_is_loopback` must be
  // computed by the caller from the *validated* client connection IP (e.g.
  // Apache's useragent_ip / nginx's connection address), NOT from the
  // client-controlled Host header.
  //
  // When strict_admin_access() is false this is identical to the two-argument
  // AllowDomain() above (zero behavior change).  When strict_admin_access() is
  // true and no explicit allowlist is configured (wildcard_group is empty),
  // access is granted only to loopback clients; an explicitly configured
  // allowlist is still honored (default-deny Host match) regardless of the
  // loopback flag, so operators who deliberately widened access keep it.
  bool AllowDomain(const GoogleUrl& url,
                   const FastWildcardGroup& wildcard_group,
                   bool client_is_loopback) const;

  // The configured *Domains allowlists, for ports that need to tell "no
  // allowlist configured" (empty) from "host not on the allowlist".
  const FastWildcardGroup& statistics_domains() const {
    return *statistics_domains_;
  }
  const FastWildcardGroup& global_statistics_domains() const {
    return *global_statistics_domains_;
  }
  const FastWildcardGroup& messages_domains() const {
    return *messages_domains_;
  }
  const FastWildcardGroup& console_domains() const { return *console_domains_; }
  const FastWildcardGroup& admin_domains() const { return *admin_domains_; }
  const FastWildcardGroup& global_admin_domains() const {
    return *global_admin_domains_;
  }

  // For each of these AccessAllowed() methods, the url needs to have been
  // checked to make sure it is_valid().
  bool StatisticsAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *statistics_domains_);
  }
  bool GlobalStatisticsAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *global_statistics_domains_);
  }
  bool MessagesAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *messages_domains_);
  }
  bool ConsoleAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *console_domains_);
  }
  bool AdminAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *admin_domains_);
  }
  bool GlobalAdminAccessAllowed(const GoogleUrl& url) const {
    return AllowDomain(url, *global_admin_domains_);
  }

  // Strict-mode-aware overloads of the AccessAllowed() predicates above.  These
  // are identical to the single-argument forms when strict_admin_access() is
  // off; when on they additionally require either a loopback client or an
  // explicit *Domains allowlist.  Ports that have the validated client IP
  // available (Apache: useragent_ip) call these; ports that do not keep calling
  // the single-argument forms (unchanged default-open behavior).
  bool StatisticsAccessAllowed(const GoogleUrl& url,
                               bool client_is_loopback) const {
    return AllowDomain(url, *statistics_domains_, client_is_loopback);
  }
  bool GlobalStatisticsAccessAllowed(const GoogleUrl& url,
                                     bool client_is_loopback) const {
    return AllowDomain(url, *global_statistics_domains_, client_is_loopback);
  }
  bool MessagesAccessAllowed(const GoogleUrl& url,
                             bool client_is_loopback) const {
    return AllowDomain(url, *messages_domains_, client_is_loopback);
  }
  bool ConsoleAccessAllowed(const GoogleUrl& url,
                            bool client_is_loopback) const {
    return AllowDomain(url, *console_domains_, client_is_loopback);
  }
  bool AdminAccessAllowed(const GoogleUrl& url, bool client_is_loopback) const {
    return AllowDomain(url, *admin_domains_, client_is_loopback);
  }
  bool GlobalAdminAccessAllowed(const GoogleUrl& url,
                                bool client_is_loopback) const {
    return AllowDomain(url, *global_admin_domains_, client_is_loopback);
  }

  // If this is set to true, we'll turn on our fallback proxy-like behavior
  // on non-.pagespeed. URLs without changing the main fetcher
  // (the way the slurp options would).
  bool test_proxy() const { return test_proxy_.value(); }
  void set_test_proxy(bool x) { set_option(x, &test_proxy_); }

  // Returns true if we were asked to configure StaticAssetManager to
  // serve static assets that are usually compiled in from an external
  // base URL.
  bool has_static_assets_to_cdn() const {
    return static_assets_to_cdn_.was_set();
  }

  // Particular assets to serve of an external URL.
  const StaticAssetSet& static_assets_to_cdn() const {
    return static_assets_to_cdn_.asset_set();
  }

  // Base URL to serve them from.
  const GoogleString& static_assets_cdn_base() const {
    return static_assets_to_cdn_.value();
  }

  // Fills in an options proto based on the CDN settings passed above.
  void FillInStaticAssetCDNConf(StaticAssetConfig* out_conf) const;

  // This configures the fetcher we use for fallback handling if test_proxy()
  // is on:
  //  - If this is empty, we use the usual fetcher (e.g. Curl)
  //  - If it's non-empty, the fallback URLs will be fetched from the given
  //    slurp directory.  PageSpeed resource fetches, however, will still
  //    use the usual fetcher (e.g. Curl).
  GoogleString test_proxy_slurp() const { return test_proxy_slurp_.value(); }

  // Helper functions
  bool slurping_enabled() const { return !slurp_directory().empty(); }

  bool slurping_enabled_read_only() const {
    return slurping_enabled() && slurp_read_only();
  }

  SystemRewriteOptions* Clone() const override;
  SystemRewriteOptions* NewOptions() const override;

  // Returns a suitably down cast version of 'instance' if it is an instance
  // of this class, NULL if not.
  static const SystemRewriteOptions* DynamicCast(
      const RewriteOptions* instance);
  static SystemRewriteOptions* DynamicCast(RewriteOptions* instance);

  // Human-readable description of what this configuration is for.  This
  // may be a directory, or a string indicating a combination of directives
  // for multiple directories.  Should only be used for debugging.
  StringPiece description() const { return description_; }
  void set_description(const StringPiece& x) { x.CopyToString(&description_); }

 private:
  // We have some special parsing error-checking requirements for
  // FetchHttps
  class HttpsOptions : public Option<GoogleString> {
   public:
    bool SetFromString(StringPiece value_string,
                       GoogleString* error_detail) override;
  };

  class StaticAssetCDNOptions : public OptionTemplateBase<GoogleString> {
   public:
    bool SetFromString(StringPiece value_string,
                       GoogleString* error_detail) override;

    GoogleString Signature(const Hasher* hasher) const override;
    GoogleString ToString() const override;
    void Merge(const OptionBase* src) override;

    // value() here is just the base path.
    const StaticAssetSet& asset_set() const {
      return *static_assets_to_cdn_.get();
    }

   private:
    // The string is the base path,
    CopyOnWrite<StaticAssetSet> static_assets_to_cdn_;
  };

  template <typename Spec, int default_port>
  class ExternalServersOption : public OptionTemplateBase<Spec> {
   public:
    bool SetFromString(StringPiece value_string,
                       GoogleString* error_detail) override {
      return this->mutable_value().SetFromString(value_string, default_port,
                                                 error_detail);
    }
    GoogleString ToString() const override { return this->value().ToString(); }
    GoogleString Signature(const Hasher* hasher) const override {
      return hasher->Hash(ToString());
    }
  };

  // Keeps the properties added by this subclass.  These are merged into
  // RewriteOptions::all_properties_ during Initialize().
  static Properties* system_properties_;

  // Adds an option to system_properties_.
  //
  template <class OptionClass>
  static void AddSystemProperty(typename OptionClass::ValueType default_value,
                                OptionClass SystemRewriteOptions::* offset,
                                const char* id, StringPiece option_name,
                                const char* help, bool safe_to_print) {
    AddProperty(std::move(default_value), offset, id, option_name, kServerScope,
                help, safe_to_print, system_properties_);
  }

  template <class OptionClass>
  static void AddSystemProperty(typename OptionClass::ValueType default_value,
                                OptionClass SystemRewriteOptions::* offset,
                                const char* id, StringPiece option_name,
                                OptionScope scope, const char* help,
                                bool safe_to_print) {
    AddProperty(std::move(default_value), offset, id, option_name, scope, help,
                safe_to_print, system_properties_);
  }

  static void AddProperties();

  // Debug string useful in understanding config merges.
  GoogleString description_;

  Option<GoogleString> fetcher_proxy_;
  Option<GoogleString> file_cache_path_;
  Option<GoogleString> log_dir_;

  ExternalServersOption<ExternalClusterSpec, kMemcachedDefaultPort>
      memcached_servers_;
  ExternalServersOption<ExternalServerSpec, kRedisDefaultPort> redis_server_;
  Option<GoogleString> statistics_logging_charts_css_;
  Option<GoogleString> statistics_logging_charts_js_;
  Option<GoogleString> cache_flush_filename_;
  Option<GoogleString> ssl_cert_directory_;
  Option<GoogleString> ssl_cert_file_;
  HttpsOptions https_options_;

  Option<GoogleString> slurp_directory_;
  Option<GoogleString> test_proxy_slurp_;

  Option<bool> statistics_enabled_;
  Option<bool> statistics_logging_enabled_;
  Option<bool> use_shared_mem_locking_;
  Option<bool> compress_metadata_cache_;
  // Zero-copy serving of memory-mapped cache hits (Cyclone).  Experimental,
  // default off.
  Option<bool> cyclone_zero_copy_;
  // Zero-copy ALIASED serve: carry the mmap bytes into the port output
  // buffer by reference instead of copying (nginx IPRO; default off).
  Option<bool> cyclone_zero_copy_serve_;
  // Size (KB) of Cyclone's internal RAM cache tier, decoupled from the
  // PSOL LRU cache.  0 (default) disables the RAM tier (serve reads from the
  // mmap volume); -1 inherits LRUCacheKbPerProcess (legacy coupling);
  // >0 sets that many KB.
  Option<int64> cyclone_ram_cache_kb_;
  // Defer the metadata cache's blocking L2 (disk) write off the rewrite
  // critical path via a single-thread write-behind queue.  Experimental,
  // default off; reads and the shm L1 write stay synchronous.
  Option<bool> async_metadata_l2_writes_;

  Option<bool> slurp_read_only_;
  Option<bool> test_proxy_;
  Option<bool> rate_limit_background_fetches_;

  // If false (default) we will redirect all fetches to unknown hosts to
  // localhost.
  Option<bool> disable_loopback_routing_;

  // OPT-IN, DEFAULT FALSE.  See strict_admin_access() / AllowDomain() above.
  Option<bool> strict_admin_access_;

  // OPT-IN, DEFAULT FALSE.  See public_admin_access() above.
  Option<bool> public_admin_access_;

  // Makes fetches from PSA to origin-server request
  // accept-encoding:gzip, even when used in a context when we want
  // cleartext.  We'll decompress as we read the content if needed.
  Option<bool> fetch_with_gzip_;

  // Web-Bot-Auth options (default off / empty).
  Option<bool> web_bot_auth_;
  Option<bool> web_bot_auth_telemetry_;
  Option<bool> web_bot_auth_bot_detection_;
  Option<bool> web_bot_auth_accept_unknown_signers_;
  Option<GoogleString> web_bot_auth_public_counter_;
  Option<GoogleString> web_bot_auth_directory_host_;
  Option<GoogleString> web_bot_auth_verified_bots_;
  Option<GoogleString> web_bot_auth_key_directory_file_;
  // Network warm-fetch options (default empty / off).
  Option<GoogleString> web_bot_auth_key_directory_url_;
  Option<GoogleString> web_bot_auth_key_directory_allowlist_;
  Option<GoogleString> web_bot_auth_key_directory_refresh_sec_;

  static bool IsCentralControllerOption(StringPiece name);

  // Deprecated no-op options, kept registered so old configs still parse.
  // Setting any of these logs a deprecation warning (see
  // ParseAndSetOptionFromName1); the values are never read.
  Option<GoogleString> controller_port_;
  Option<int> popularity_contest_max_inflight_requests_;
  Option<int> popularity_contest_max_queue_size_;

  Option<int> memcached_threads_;
  Option<int> memcached_timeout_us_;
  Option<int64> redis_reconnection_delay_ms_;
  Option<int64> redis_timeout_us_;
  Option<int> redis_database_index_;
  Option<int> redis_ttl_sec_;
  Option<GoogleString> redis_password_;
  Option<GoogleString> redis_user_;

  Option<int64> slow_file_latency_threshold_us_;
  Option<int64> file_cache_clean_size_kb_;
  Option<int> file_cache_small_tier_percent_;
  Option<int64> lru_cache_byte_limit_;
  Option<int64> lru_cache_kb_per_process_;
  Option<int64> statistics_logging_interval_ms_;
  // If cache_flush_poll_interval_sec_<=0 then we turn off polling for
  // cache-flushes.
  Option<int64> cache_flush_poll_interval_sec_;
  Option<int64> statistics_logging_max_file_size_kb_;
  Option<int64> slurp_flush_limit_;
  Option<int64> ipro_max_response_bytes_;
  Option<int64> ipro_max_concurrent_recordings_;
  Option<int64> default_shared_memory_cache_kb_;
  Option<int> shm_metadata_cache_checkpoint_interval_sec_;
  Option<GoogleString> purge_method_;
  KeywordMaskOption<&BlockPurgesKeywords> block_purges_;
  Option<bool> daemon_serve_honor_request_freshness_;

  StaticAssetCDNOptions static_assets_to_cdn_;

  CopyOnWrite<FastWildcardGroup> statistics_domains_;
  CopyOnWrite<FastWildcardGroup> global_statistics_domains_;
  CopyOnWrite<FastWildcardGroup> messages_domains_;
  CopyOnWrite<FastWildcardGroup> console_domains_;
  CopyOnWrite<FastWildcardGroup> admin_domains_;
  CopyOnWrite<FastWildcardGroup> global_admin_domains_;

  SystemRewriteOptions(const SystemRewriteOptions&) = delete;
  SystemRewriteOptions& operator=(const SystemRewriteOptions&) = delete;
};

}  // namespace net_instaweb

#endif  // PAGESPEED_SYSTEM_SYSTEM_REWRITE_OPTIONS_H_

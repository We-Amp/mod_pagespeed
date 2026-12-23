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

#include "pagespeed/system/system_rewrite_options.h"

#include <cstddef>
#include <memory>
#include <vector>

#include "base/logging.h"
//#include "strings/stringpiece_utils.h"
#include "pagespeed/kernel/base/basictypes.h"
#include "pagespeed/kernel/base/message_handler.h"
#include "pagespeed/kernel/base/string_util.h"
#include "pagespeed/kernel/base/thread_system.h"
#include "pagespeed/kernel/base/timer.h"
#include "pagespeed/kernel/webbotauth/key_directory_list.h"

namespace net_instaweb {

namespace {

const int64 kDefaultCacheFlushIntervalSec = 5;
const int64 kDefaultRedisDatabaseIndex = 0;
const int64 kDefaultRedisTTLSec = -1;

const char kWebBotAuth[] = "WebBotAuth";
const char kWebBotAuthTelemetry[] = "WebBotAuthTelemetry";
const char kWebBotAuthBotDetection[] = "WebBotAuthBotDetection";
const char kWebBotAuthAcceptUnknownSigners[] = "WebBotAuthAcceptUnknownSigners";
const char kWebBotAuthPublicCounter[] = "WebBotAuthPublicCounter";
const char kWebBotAuthDirectoryHost[] = "WebBotAuthDirectoryHost";
const char kWebBotAuthVerifiedBots[] = "WebBotAuthVerifiedBots";
const char kWebBotAuthKeyDirectoryFile[] = "WebBotAuthKeyDirectoryFile";
const char kWebBotAuthKeyDirectoryUrl[] = "WebBotAuthKeyDirectoryUrl";
const char kWebBotAuthKeyDirectoryAllowlist[] =
    "WebBotAuthKeyDirectoryAllowlist";
const char kWebBotAuthKeyDirectoryRefreshSec[] =
    "WebBotAuthKeyDirectoryRefreshSec";
// Keeps the property registered last out of the options signature.
void NotForSignature(RewriteOptions::Properties* properties) {
  properties->property(properties->size() - 1)
      ->set_do_not_use_for_signature_computation(true);
}
}  // namespace

const char SystemRewriteOptions::kBlockPurges[] = "BlockPurges";
const char SystemRewriteOptions::kDaemonServeHonorRequestFreshness[] =
    "DaemonServeHonorRequestFreshness";
const char SystemRewriteOptions::kCentralControllerPort[] =
    "ExperimentalCentralControllerPort";
const char SystemRewriteOptions::kPopularityContestMaxInFlight[] =
    "ExperimentalPopularityContestMaxInFlight";
const char SystemRewriteOptions::kPopularityContestMaxQueueSize[] =
    "ExperimentalPopularityContestMaxQueueSize";
const char SystemRewriteOptions::kStaticAssetCDN[] = "StaticAssetCDN";
const char SystemRewriteOptions::kRedisServer[] = "RedisServer";
const char SystemRewriteOptions::kRedisReconnectionDelayMs[] =
    "RedisReconnectionDelayMs";
const char SystemRewriteOptions::kRedisTimeoutUs[] = "RedisTimeoutUs";
const char SystemRewriteOptions::kRedisDatabaseIndex[] = "RedisDatabaseIndex";
const char SystemRewriteOptions::kRedisTTLSec[] = "RedisTTLSec";
const char SystemRewriteOptions::kRedisPassword[] = "RedisPassword";
const char SystemRewriteOptions::kRedisUser[] = "RedisUser";

RewriteOptions::Properties* SystemRewriteOptions::system_properties_ = nullptr;

void SystemRewriteOptions::Initialize() {
  if (Properties::Initialize(&system_properties_)) {
    RewriteOptions::Initialize();
    AddProperties();
  }
}

void SystemRewriteOptions::Terminate() {
  if (Properties::Terminate(&system_properties_)) {
    RewriteOptions::Terminate();
  }
}

SystemRewriteOptions::SystemRewriteOptions(ThreadSystem* thread_system)
    : RewriteOptions(thread_system) {
  DCHECK(system_properties_ != nullptr)
      << "Call SystemRewriteOptions::Initialize() before construction";
  InitializeOptions(system_properties_);
}

SystemRewriteOptions::SystemRewriteOptions(const StringPiece& description,
                                           ThreadSystem* thread_system)
    : RewriteOptions(thread_system),
      description_(description.data(), description.size()) {
  DCHECK(system_properties_ != nullptr)
      << "Call SystemRewriteOptions::Initialize() before construction";
  InitializeOptions(system_properties_);
}

SystemRewriteOptions::~SystemRewriteOptions() {}

void SystemRewriteOptions::AddProperties() {
  AddSystemProperty("", &SystemRewriteOptions::fetcher_proxy_, "afp",
                    RewriteOptions::kFetcherProxy, "Set the fetch proxy",
                    false);
  // The proxy address may carry credentials (user:pass@host).
  MarkOptionSecret(system_properties_, RewriteOptions::kFetcherProxy);
  AddSystemProperty("", &SystemRewriteOptions::file_cache_path_, "afcp",
                    RewriteOptions::kFileCachePath,
                    "Set the path for file cache", false);
  AddSystemProperty("", &SystemRewriteOptions::log_dir_, "ald",
                    RewriteOptions::kLogDir, "Directory to store logs in.",
                    false);
  AddSystemProperty(ExternalClusterSpec(),
                    &SystemRewriteOptions::memcached_servers_, "ams",
                    RewriteOptions::kMemcachedServers,
                    "Comma-separated list of servers e.g. "
                    "host1:port1,host2:port2",
                    false);
  AddSystemProperty(1, &SystemRewriteOptions::memcached_threads_, "amt",
                    RewriteOptions::kMemcachedThreads,
                    "Number of background threads to use to run "
                    "memcached fetches",
                    true);
  AddSystemProperty(500 * Timer::kMsUs,  // half a second
                    &SystemRewriteOptions::memcached_timeout_us_, "amo",
                    RewriteOptions::kMemcachedTimeoutUs,
                    "Maximum time in microseconds to allow for memcached "
                    "transactions",
                    true);
  AddSystemProperty(ExternalServerSpec(), &SystemRewriteOptions::redis_server_,
                    "rds", SystemRewriteOptions::kRedisServer,
                    "Redis server to use in format: <host>[:<port>] or "
                    "unix:/<socket path>",
                    false);
  AddSystemProperty(Timer::kSecondMs,
                    &SystemRewriteOptions::redis_reconnection_delay_ms_, "rdr",
                    SystemRewriteOptions::kRedisReconnectionDelayMs,
                    "Time to wait after unsuccessful reconnection before "
                    "another attempt (ms)",
                    true);
  AddSystemProperty(50 * Timer::kMsUs,  // 50 ms
                    &SystemRewriteOptions::redis_timeout_us_, "rdt",
                    SystemRewriteOptions::kRedisTimeoutUs,
                    "Timeout for all Redis operations and connection (us)",
                    true);
  AddSystemProperty(kDefaultRedisDatabaseIndex,
                    &SystemRewriteOptions::redis_database_index_, "rdi",
                    SystemRewriteOptions::kRedisDatabaseIndex,
                    "Redis server database index selection", true);
  AddSystemProperty(kDefaultRedisTTLSec, &SystemRewriteOptions::redis_ttl_sec_,
                    "rdx", SystemRewriteOptions::kRedisTTLSec,
                    "Redis key TTL to use (seconds)", true);
  AddSystemProperty("", &SystemRewriteOptions::redis_password_, "rdp",
                    SystemRewriteOptions::kRedisPassword,
                    "Password sent with AUTH after every Redis connect", false);
  MarkOptionSecret(system_properties_, SystemRewriteOptions::kRedisPassword);
  AddSystemProperty("", &SystemRewriteOptions::redis_user_, "rdu",
                    SystemRewriteOptions::kRedisUser,
                    "Redis ACL user for AUTH (used together with "
                    "RedisPassword)",
                    false);
  AddSystemProperty(50 * Timer::kMsUs,  // 50 ms
                    &SystemRewriteOptions::slow_file_latency_threshold_us_,
                    "asflt", "SlowFileLatencyUs",
                    "Maximum time in microseconds to allow for file operations "
                    "before logging and bumping a stat",
                    true);
  AddSystemProperty(true, &SystemRewriteOptions::statistics_enabled_, "ase",
                    RewriteOptions::kStatisticsEnabled,
                    "Whether to collect cross-process statistics.", true);
  AddSystemProperty("", &SystemRewriteOptions::statistics_logging_charts_css_,
                    "aslcc", RewriteOptions::kStatisticsLoggingChartsCSS,
                    "Where to find an offline copy of the Google Charts Tools "
                    "API CSS.",
                    false);
  AddSystemProperty("", &SystemRewriteOptions::statistics_logging_charts_js_,
                    "aslcj", RewriteOptions::kStatisticsLoggingChartsJS,
                    "Where to find an offline copy of the Google Charts Tools "
                    "API JS.",
                    false);
  AddSystemProperty(false, &SystemRewriteOptions::statistics_logging_enabled_,
                    "asle", RewriteOptions::kStatisticsLoggingEnabled,
                    "Whether to log statistics if they're being collected.",
                    true);
  AddSystemProperty(10 * Timer::kMinuteMs,
                    &SystemRewriteOptions::statistics_logging_interval_ms_,
                    "asli", RewriteOptions::kStatisticsLoggingIntervalMs,
                    "How often to log statistics, in milliseconds.", true);
  // A sample is about 6 KB and a full log keeps between half this size and
  // all of it (see StatisticsLogger::TrimLogfileIfNeeded), so with a sample
  // every 10 minutes 2 megabytes always cover more than a day.
  AddSystemProperty(2L * 1024 /* 2 megabytes */,
                    &SystemRewriteOptions::statistics_logging_max_file_size_kb_,
                    "aslfs", RewriteOptions::kStatisticsLoggingMaxFileSizeKb,
                    "Max size for statistics logging file.", false);
  AddSystemProperty(true, &SystemRewriteOptions::use_shared_mem_locking_,
                    "ausml", RewriteOptions::kUseSharedMemLocking,
                    "Use shared memory for internal named lock service", true);
  AddSystemProperty(1024L * 1024 /* 1 gigabyte */,
                    &SystemRewriteOptions::file_cache_clean_size_kb_, "afc",
                    RewriteOptions::kFileCacheCleanSizeKb,
                    "Set the target size (in kilobytes) for file cache", true);
  AddSystemProperty(10, &SystemRewriteOptions::file_cache_small_tier_percent_,
                    "afstp", RewriteOptions::kFileCacheSmallTierPercent,
                    "Percentage of the file cache carved out as a separate "
                    "small-object volume that protects metadata and property "
                    "entries from payload churn. 0 disables the tier; values "
                    "are clamped to [0, 50]. Below roughly 256 MB of total "
                    "file cache the tier disables itself and entries share "
                    "the main volume. Applies in the default shared-memory "
                    "metadata cache configuration; with the shm metadata "
                    "cache disabled, metadata stays on the main volume.",
                    true);
  AddSystemProperty(0, &SystemRewriteOptions::lru_cache_byte_limit_, "alcb",
                    RewriteOptions::kLruCacheByteLimit,
                    "Set the maximum byte size entry to store in the "
                    "per-process in-memory LRU cache",
                    true);
  AddSystemProperty(0, &SystemRewriteOptions::lru_cache_kb_per_process_, "alcp",
                    RewriteOptions::kLruCacheKbPerProcess,
                    "Set the total size, in KB, of the per-process in-memory "
                    "LRU cache",
                    true);
  AddSystemProperty("", &SystemRewriteOptions::cache_flush_filename_, "acff",
                    RewriteOptions::kCacheFlushFilename,
                    "Name of file to check for timestamp updates used to flush "
                    "cache. This file will be relative to the "
                    "FileCachePath if it does not begin with a "
                    "slash.",
                    false);
  AddSystemProperty(kDefaultCacheFlushIntervalSec,
                    &SystemRewriteOptions::cache_flush_poll_interval_sec_,
                    "acfpi", RewriteOptions::kCacheFlushPollIntervalSec,
                    "Number of seconds to wait between polling for cache-flush "
                    "requests",
                    true);
  AddSystemProperty(true, &SystemRewriteOptions::compress_metadata_cache_, "cc",
                    RewriteOptions::kCompressMetadataCache,
                    "Whether to compress cache entries before writing them to "
                    "memory or disk.",
                    true);
  AddSystemProperty(false, &SystemRewriteOptions::cyclone_zero_copy_, "aczc",
                    RewriteOptions::kCycloneZeroCopy,
                    "Serve HTTP cache hits directly from the Cyclone cache's "
                    "memory-mapped storage without copying the payload "
                    "(zero-copy).  Off by default on every port; set it on "
                    "explicitly to opt in.",
                    true);
  AddSystemProperty(true, &SystemRewriteOptions::cyclone_zero_copy_serve_,
                    "aczs", RewriteOptions::kCycloneZeroCopyServe,
                    "Carry memory-mapped Cyclone cache-hit bytes into the "
                    "port output buffer by reference (aliased) instead of "
                    "copying them; the serve safely copies the tail out "
                    "before a cache eviction can overwrite it.  Engages only "
                    "once CycloneZeroCopy maps cache values; on Apache the "
                    "aliased serve is experimental "
                    "and activates only when this option is explicitly set. "
                    "Apache aliases only plain-HTTP/1.x main-request 200s "
                    "of at least 16KB served verbatim (no Range, no "
                    "deflate/ssl/http2 or other transforming filter), and "
                    "bytes an output filter parks for a slow client are "
                    "copied out at that point; everything else serves a "
                    "verified copy.",
                    true);
  AddSystemProperty(static_cast<int64>(0),
                    &SystemRewriteOptions::cyclone_ram_cache_kb_, "acrk",
                    RewriteOptions::kCycloneRamCacheKb,
                    "Set the size, in KB, of Cyclone's internal RAM cache "
                    "tier, decoupled from LRUCacheKbPerProcess.  0 (the "
                    "default) disables the RAM tier -- reads are served "
                    "from the memory-mapped volume, which the OS page cache "
                    "already keeps hot; -1 inherits LRUCacheKbPerProcess.",
                    true);
  AddSystemProperty(false, &SystemRewriteOptions::async_metadata_l2_writes_,
                    "amlw", RewriteOptions::kAsyncMetadataL2Writes,
                    "Defer the metadata cache's blocking L2 (disk) write off "
                    "the rewrite critical path onto a single-thread "
                    "write-behind queue.  Reads and the shared-memory L1 write "
                    "stay synchronous, so same-machine read-your-writes is "
                    "preserved.  Experimental; off by default.",
                    true);
  AddSystemProperty(
      "enable", &SystemRewriteOptions::https_options_, "fhs", kFetchHttps,
      "Controls direct fetching of HTTPS resources."
      "  Value is comma-separated list of keywords: "
      "enable,disable,allow_self_signed,"
      "allow_unknown_certificate_authority,allow_certificate_not_yet_valid",
      false);
  AddSystemProperty("", &SystemRewriteOptions::ssl_cert_directory_, "assld",
                    RewriteOptions::kSslCertDirectory,
                    "Directory to find SSL certificates.", false);
  AddSystemProperty("", &SystemRewriteOptions::ssl_cert_file_, "asslf",
                    RewriteOptions::kSslCertFile, "File with SSL certificates.",
                    false);
  AddSystemProperty("", &SystemRewriteOptions::slurp_directory_, "asd",
                    RewriteOptions::kSlurpDirectory,
                    "Directory from which to read slurped resources", false);
  AddSystemProperty(false, &SystemRewriteOptions::test_proxy_, "atp",
                    RewriteOptions::kTestProxy,
                    "Direct non-PageSpeed URLs to a fetcher, acting as a "
                    "simple proxy. Meant for test use only",
                    false);
  AddSystemProperty("", &SystemRewriteOptions::test_proxy_slurp_, "atps",
                    RewriteOptions::kTestProxySlurp,
                    "If set, the fetcher used by the TestProxy mode will be a "
                    "readonly slurp fetcher from the given directory",
                    false);
  AddSystemProperty(false, &SystemRewriteOptions::slurp_read_only_, "asro",
                    RewriteOptions::kSlurpReadOnly,
                    "Only read from the slurped directory, fail to fetch "
                    "URLs not already in the slurped directory",
                    false);
  AddSystemProperty(true, &SystemRewriteOptions::rate_limit_background_fetches_,
                    "rlbf", RewriteOptions::kRateLimitBackgroundFetches,
                    "Rate-limit the number of background HTTP fetches done at "
                    "once",
                    true);
  AddSystemProperty(0, &SystemRewriteOptions::slurp_flush_limit_, "asfl",
                    RewriteOptions::kSlurpFlushLimit,
                    "Set the maximum byte size for the slurped content to hold "
                    "before a flush",
                    false);
  AddSystemProperty("", &SystemRewriteOptions::controller_port_, "ccp",
                    SystemRewriteOptions::kCentralControllerPort,
                    kProcessScopeStrict,
                    "Deprecated and ignored: the experimental gRPC central "
                    "controller was removed",
                    false);
  AddSystemProperty(
      10, &SystemRewriteOptions::popularity_contest_max_inflight_requests_,
      "pci", SystemRewriteOptions::kPopularityContestMaxInFlight,
      kProcessScopeStrict,
      "Deprecated and ignored: the experimental gRPC central "
      "controller was removed",
      false);
  AddSystemProperty(
      1000, &SystemRewriteOptions::popularity_contest_max_queue_size_, "pcq",
      SystemRewriteOptions::kPopularityContestMaxQueueSize, kProcessScopeStrict,
      "Deprecated and ignored: the experimental gRPC central "
      "controller was removed",
      false);
  AddSystemProperty(false, &SystemRewriteOptions::disable_loopback_routing_,
                    "adlr", "DangerPermitFetchFromUnknownHosts",
                    kProcessScopeStrict,
                    "Disable security checks that prohibit fetching from "
                    "hostnames mod_pagespeed does not know about",
                    false);
  AddSystemProperty(false, &SystemRewriteOptions::strict_admin_access_, "saa",
                    "StrictAdminAccess", kProcessScopeStrict,
                    "OPT-IN, default off. When on, the admin, statistics, "
                    "console and message handlers deny "
                    "non-loopback clients unless an explicit *Domains "
                    "allowlist is configured. The loopback decision uses the "
                    "validated client connection IP, not the Host header. "
                    "When off (default) access checks behave exactly as "
                    "before.",
                    false);
  AddSystemProperty(false, &SystemRewriteOptions::public_admin_access_, "paa",
                    "PublicAdminAccess", kProcessScopeStrict,
                    "OPT-IN, default off. Declares that the admin pages are "
                    "reachable from the network on purpose. When on, the "
                    "loopback warning for admin handlers is replaced by one "
                    "informational line, and the console "
                    "shows an informational finding instead of the exposure "
                    "warning. Purging from the console, deleting a cache "
                    "entry and re-arming the HTML cache breaker then work "
                    "only for requests from the server itself, and other "
                    "readers do not see the query values of URLs. BlockPurges "
                    "none allows purging and deleting from everywhere again. "
                    "PURGE requests follow BlockPurges only.",
                    false);
  AddSystemProperty(false, &SystemRewriteOptions::fetch_with_gzip_, "afg",
                    "FetchWithGzip", kLegacyProcessScope,
                    "Request http content from origin servers using gzip",
                    true);
  AddSystemProperty(1024L * 1024 * 10, /* 10 Megabytes */
                    &SystemRewriteOptions::ipro_max_response_bytes_, "imrb",
                    "IproMaxResponseBytes", kLegacyProcessScope,
                    "Limit allowed size of IPRO responses. "
                    "Set to 0 for unlimited.",
                    true);
  AddSystemProperty(10, &SystemRewriteOptions::ipro_max_concurrent_recordings_,
                    "imcr", "IproMaxConcurrentRecordings", kLegacyProcessScope,
                    "Limit allowed number of IPRO recordings", true);
  AddSystemProperty(1024L * 50, /* 50 Megabytes */
                    &SystemRewriteOptions::default_shared_memory_cache_kb_,
                    "dsmc", "DefaultSharedMemoryCacheKB", kLegacyProcessScope,
                    "Size of the default shared memory cache used by all "
                    "virtual hosts that don't use "
                    "CreateSharedMemoryMetadataCache. "
                    "Set to 0 to turn off the default shared memory cache.",
                    false);
  AddSystemProperty(
      60 * 5, /* 5 minutes in seconds */
      &SystemRewriteOptions::shm_metadata_cache_checkpoint_interval_sec_,
      "smci", "ShmMetadataCacheCheckpointIntervalSec", kProcessScopeStrict,
      "How often to checkpoint the shared memory metadata cache "
      "to disk.  Set to 0 to turn off checkpointing.",
      true);
  AddSystemProperty("", &SystemRewriteOptions::purge_method_, "pm",
                    "PurgeMethod", kServerScope,
                    "HTTP method used for Cache Purge requests. Typically "
                    "this is set to PURGE, but you must ensure that only "
                    "authorized clients have access to this method.",
                    false);
  AddSystemProperty(
      0, &SystemRewriteOptions::block_purges_, "bp", kBlockPurges,
      kConfigFileScope,
      "Which cache purges over the network are refused: none, all, or a list "
      "of method, console, api and whole. Below server level only the purge "
      "method for single URLs is decided. The flush file always works.",
      true);
  NotForSignature(system_properties_);
  // The older name of one word of IgnoreClientDirectives.
  AddSystemProperty(
      false, &SystemRewriteOptions::daemon_serve_honor_request_freshness_,
      "dshrf", kDaemonServeHonorRequestFreshness, kServerScope,
      "Let a client's reload headers (Cache-Control: no-cache or max-age=0, "
      "or Pragma: no-cache without a Cache-Control) bypass the optimizer "
      "daemon's cached copy of a resource, so the origin's own bytes are "
      "sent. On takes reload-files out of IgnoreClientDirectives, off puts "
      "it in; IgnoreClientDirectives at the same level wins.",
      true);
  NotForSignature(system_properties_);
  AddSystemProperty("", &SystemRewriteOptions::static_assets_to_cdn_, "sacdn",
                    kStaticAssetCDN, kProcessScopeStrict,
                    "Configures serving of helper scripts from external "
                    "URLs rather than from compiled-in versions via static "
                    "handler.",
                    true);

  // Web-Bot-Auth (observe-only RFC 9421 verifier). All default off /
  // empty: zero behavior change unless the operator opts in. Every port
  // parses them; only the ports whose factory reports
  // SupportsWebBotAuth() act on them, the others log a notice and ignore
  // them.
  //
  // All but WebBotAuthBotDetection leave what PageSpeed produces unchanged:
  // they decide the verdict, which only $x_verified_bot, the counters and the
  // counter endpoint report. So they stay out of the options signature, and
  // turning them on never renames a configuration or splits its cache.
  // WebBotAuthBotDetection lets a verified signature mark the request as a
  // bot, which drops the measurement beacons and lazyload from the page, so it
  // stays in the signature.
  AddSystemProperty(
      false, &SystemRewriteOptions::web_bot_auth_, "wba", kWebBotAuth,
      kServerScope,
      "Enable observe-only Web-Bot-Auth (RFC 9421) request "
      "classification, surfaced as $x_verified_bot. Never blocks. "
      "Default off.",
      false);
  NotForSignature(system_properties_);
  AddSystemProperty(
      false, &SystemRewriteOptions::web_bot_auth_telemetry_, "wbat",
      kWebBotAuthTelemetry, kServerScope,
      "Count verified/signed-agent requests in the opt-in "
      "web_bot_auth_verified_signed_requests statistic (and non-web-bot-auth "
      "signature material in web_bot_auth_other_signature_requests, and "
      "signers no configured key source knows in "
      "web_bot_auth_unknown_signer). Default off.",
      false);
  NotForSignature(system_properties_);
  // The one directive that lets the Web-Bot-Auth verdict change behaviour.
  // Kept separate from WebBotAuth, and default off, because WebBotAuth shipped
  // as observe-only: a deployment that enabled it for telemetry must not
  // silently acquire a change in which requests beacon.
  AddSystemProperty(
      false, &SystemRewriteOptions::web_bot_auth_bot_detection_, "wbabd",
      kWebBotAuthBotDetection, kServerScope,
      "Let a verified Web-Bot-Auth signature classify the request as an "
      "automated client for PageSpeed's own bot detection, so a signed agent "
      "is recognised even when it presents a browser user-agent. Suppresses "
      "the measurement beacons and lazyload for that request; never blocks it. "
      "Requires WebBotAuth. Default off (verdict stays observe-only).",
      false);
  // Lets an agent that signs with a key no configured source holds be served
  // as an agent. Kept out of the signature like WebBotAuth itself: it only
  // widens which requests the HTML cache serve scope considers agents (agent
  // class 3), and changes nothing PageSpeed produces.
  AddSystemProperty(
      false, &SystemRewriteOptions::web_bot_auth_accept_unknown_signers_,
      "wbaus", kWebBotAuthAcceptUnknownSigners, kServerScope,
      "Treat a request with complete, current signature material whose key "
      "id names no key in any configured key source (the key is never "
      "fetched) as a known agent for serving, like a request whose "
      "User-Agent names a known agent: $x_verified_bot / X_VERIFIED_BOT reads "
      "\"unverified\". Anyone can attach signature headers, so this grants "
      "nothing that needs a proven identity: such a request never counts as "
      "verified, never gets a WebBotAuthVerifiedBots name and never feeds "
      "WebBotAuthBotDetection. With it on, a key id missing from a "
      "configured directory that the request's Signature-Agent names reads "
      "\"key-not-ready\" instead. A single key without a key id in "
      "WebBotAuthKeyDirectoryFile answers every key id, so with one no "
      "signer is unknown. Unknown signers are counted whether this is on or "
      "off; the counter document keeps up to 32 claimed hosts. A new host "
      "then takes the place of the one with the lowest count and counts on "
      "from it, so a count can include requests of hosts it replaced, and a "
      "host that sends more than 1 in 32 of these requests keeps its place. "
      "Requires WebBotAuth. Default off.",
      false);
  NotForSignature(system_properties_);
  // Experimental: opt-in verified-crawl counter mode. One of
  // off (default) | private | public; gates the well-known counter endpoint
  // /.well-known/webbotauth-counter. NON-secret; the gating bearer token is a
  // SEPARATE secret carried via the PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN env
  // var, NEVER a directive (a directive would land in world-readable config).
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_public_counter_, "wbapc",
      kWebBotAuthPublicCounter, kServerScope,
      "Opt-in verified-crawl counter mode (experimental): off (default) | "
      "private | public. Enabling a non-off mode publishes a discoverable "
      "marker at /.well-known/webbotauth-counter; the exact document is gated "
      "by the PAGESPEED_WEB_BOT_AUTH_COUNTER_TOKEN env bearer token. Default "
      "off (endpoint invisible).",
      false);
  NotForSignature(system_properties_);
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_directory_host_, "wbadh",
      kWebBotAuthDirectoryHost, kServerScope,
      "Overrides the name of a single fetched key directory: the "
      "warm-fetch cache key and the name of that key source in "
      "WebBotAuthVerifiedBots (keyid@host=name). Without it each directory "
      "in WebBotAuthKeyDirectoryUrl is named by its URL's host. Valid only "
      "with a single directory. Never request-derived. Default empty.",
      false);
  NotForSignature(system_properties_);
  AddSystemProperty("", &SystemRewriteOptions::web_bot_auth_verified_bots_,
                    "wbavb", kWebBotAuthVerifiedBots, kServerScope,
                    "Verified-bot registry: comma-separated keyid=name pairs. "
                    "With more than one key source configured (the "
                    "WebBotAuthKeyDirectoryFile and each directory of "
                    "WebBotAuthKeyDirectoryUrl), a name is applied only when "
                    "keyid is the key's JWK thumbprint or the entry names its "
                    "key source: keyid@file=name or keyid@<directory "
                    "host>=name.",
                    false);
  NotForSignature(system_properties_);
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_key_directory_file_, "wbakdf",
      kWebBotAuthKeyDirectoryFile, kServerScope,
      "Path to a local JWKS file (the signer's published key "
      "directory, copied locally by the operator) used to verify "
      "signatures. No network fetch. A key id that names a key in "
      "this file is verified with that key, also when "
      "WebBotAuthKeyDirectoryUrl is configured. Default empty.",
      false);
  NotForSignature(system_properties_);
  // Network warm-fetch (default empty => off; local-file behavior intact).
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_key_directory_url_, "wbakdu",
      kWebBotAuthKeyDirectoryUrl, kServerScope,
      "HTTPS URLs of signer JWKS directories, comma-separated; repeating "
      "the directive adds to the list (at most 16, one per host). Each is "
      "fetched off-request by a background thread and cached under its "
      "host; the request path reads cache-only and never fetches. Requires "
      "WebBotAuthKeyDirectoryAllowlist, which must list each URL's origin "
      "as written (a host with a final dot needs it on the allowlist too). "
      "When two directories publish one key id with different keys, the "
      "first listed is used. Default empty (no network fetch).",
      false);
  NotForSignature(system_properties_);
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_key_directory_allowlist_,
      "wbakda", kWebBotAuthKeyDirectoryAllowlist, kServerScope,
      "SSRF allowlist: comma-separated https origins (scheme://host[:port]) "
      "the "
      "warm-fetch may contact. Empty => warm-fetch disabled (fail-closed). "
      "Default empty.",
      false);
  NotForSignature(system_properties_);
  AddSystemProperty(
      "", &SystemRewriteOptions::web_bot_auth_key_directory_refresh_sec_,
      "wbakdr", kWebBotAuthKeyDirectoryRefreshSec, kServerScope,
      "Warm-fetch refresh interval in seconds (clamped). Empty => default "
      "3600. Default empty.",
      false);
  NotForSignature(system_properties_);

  MergeSubclassProperties(system_properties_);

  // We allow a special instantiation of the options with a null thread system
  // because we are only updating the static properties on process startup; we
  // won't have a thread-system yet or multiple threads.
  //
  // Leave slurp_read_only out of the signature as (a) we don't actually change
  // this spontaneously, and (b) it's useful to keep the metadata cache between
  // slurping read-only and slurp read/write.
  SystemRewriteOptions config("dummy_options", nullptr);
  config.slurp_read_only_.DoNotUseForSignatureComputation();

  // This one shouldn't be changed live either nor control any cache keys.
  config.static_assets_to_cdn_.DoNotUseForSignatureComputation();
}

SystemRewriteOptions* SystemRewriteOptions::Clone() const {
  SystemRewriteOptions* options = NewOptions();
  if (options == nullptr) {
    return nullptr;
  }

  options->Merge(*this);

  // Reset frozen_ and modified_ after Merge, just like base class Clone() does.
  // This is critical because the source options may be frozen (e.g., factory's
  // default_options), but the cloned options must be unfrozen to allow
  // configuration modifications.
  options->ClearFrozenAndModified();

  return options;
}

SystemRewriteOptions* SystemRewriteOptions::NewOptions() const {
  ThreadSystem* ts = thread_system();
  if (ts == nullptr) {
    return nullptr;
  }
  return new SystemRewriteOptions("new_options", ts);
}

const SystemRewriteOptions* SystemRewriteOptions::DynamicCast(
    const RewriteOptions* instance) {
  const SystemRewriteOptions* config =
      dynamic_cast<const SystemRewriteOptions*>(instance);
  DCHECK(config != nullptr);
  return config;
}

SystemRewriteOptions* SystemRewriteOptions::DynamicCast(
    RewriteOptions* instance) {
  SystemRewriteOptions* config = dynamic_cast<SystemRewriteOptions*>(instance);
  DCHECK(config != nullptr);
  return config;
}

RewriteOptions::OptionSettingResult
SystemRewriteOptions::ParseAndSetOptionFromName1(StringPiece name,
                                                 StringPiece arg,
                                                 GoogleString* msg,
                                                 MessageHandler* handler) {
  // The experimental gRPC central controller was removed; these options are
  // kept registered so old configs still parse, but they no longer do
  // anything. Warn when they are set.
  if (IsCentralControllerOption(name)) {
    GoogleString warning;
    DeprecatedOptionMessage(name, &warning);
    handler->MessageS(kWarning, warning);
  }
  // WebBotAuthKeyDirectoryUrl takes a comma-separated list of URLs, and
  // repeating it in one configuration block adds to that block's list. A
  // block that sets it replaces the list it would inherit. The list is
  // checked as a whole, so a bad entry is reported where it was written.
  if (StringCaseEqual(name, kWebBotAuthKeyDirectoryUrl)) {
    StringPiece added = arg;
    TrimWhitespace(&added);
    GoogleString urls(added.data(), added.size());
    if (web_bot_auth_key_directory_url_.was_set() &&
        !web_bot_auth_key_directory_url_.value().empty() && !urls.empty()) {
      urls = StrCat(web_bot_auth_key_directory_url_.value(), ",", urls);
    } else if (web_bot_auth_key_directory_url_.was_set() && urls.empty()) {
      urls = web_bot_auth_key_directory_url_.value();
    }
    std::vector<webbotauth::KeyDirectoryEntry> directories;
    GoogleString error;
    if (!webbotauth::ParseKeyDirectoryList(urls, "", &directories, &error)) {
      *msg = StrCat(kWebBotAuthKeyDirectoryUrl, " ", error);
      return RewriteOptions::kOptionValueInvalid;
    }
    return RewriteOptions::ParseAndSetOptionFromName1(name, urls, msg, handler);
  }
  const OptionSettingResult result =
      RewriteOptions::ParseAndSetOptionFromName1(name, arg, msg, handler);
  if (result == kOptionOk && has_ignored_client_directives() &&
      daemon_serve_honor_request_freshness_.was_set() &&
      (StringCaseEqual(name, kIgnoreClientDirectives) ||
       StringCaseEqual(name, kDaemonServeHonorRequestFreshness))) {
    handler->Message(kWarning,
                     "%s and %s are set at the same level: %s is used and %s "
                     "has no effect; please remove it.",
                     kIgnoreClientDirectives, kDaemonServeHonorRequestFreshness,
                     kIgnoreClientDirectives,
                     kDaemonServeHonorRequestFreshness);
  }
  return result;
}

namespace {

int WithReloadFiles(int ignored, bool honored) {
  return honored ? (ignored & ~kIgnoreReloadFiles)
                 : (ignored | kIgnoreReloadFiles);
}

}  // namespace

int SystemRewriteOptions::ignored_client_directives() const {
  const int ignored = RewriteOptions::ignored_client_directives();
  if (has_ignored_client_directives() ||
      !daemon_serve_honor_request_freshness_.was_set()) {
    return ignored;
  }
  return WithReloadFiles(ignored,
                         daemon_serve_honor_request_freshness_.value());
}

bool SystemRewriteOptions::DeprecatedOptionMessage(StringPiece name,
                                                   GoogleString* message) {
  if (IsCentralControllerOption(name)) {
    *message = StrCat("'", name,
                      "' is deprecated and ignored; the experimental gRPC "
                      "central controller was removed.");
    return true;
  }
  return RewriteOptions::DeprecatedOptionMessage(name, message);
}

bool SystemRewriteOptions::IsCentralControllerOption(StringPiece name) {
  return StringCaseEqual(name, kCentralControllerPort) ||
         StringCaseEqual(name, kPopularityContestMaxInFlight) ||
         StringCaseEqual(name, kPopularityContestMaxQueueSize);
}

bool SystemRewriteOptions::HttpsOptions::SetFromString(
    StringPiece value, GoogleString* error_detail) {
  StringPieceVector keywords;
  SplitStringPieceToVector(value, ",", &keywords, true);
  for (auto keyword : keywords) {
    if (!StringCaseEqual(keyword, "enable") &&
        !StringCaseEqual(keyword, "disable") &&
        !StringCaseEqual(keyword, "allow_self_signed") &&
        !StringCaseEqual(keyword, "allow_unknown_certificate_authority") &&
        !StringCaseEqual(keyword, "allow_certificate_not_yet_valid")) {
      StrAppend(error_detail, "Invalid HTTPS keyword: ", keyword,
                ", legal options are: enable,disable,allow_self_signed,"
                "allow_unknown_certificate_authority,"
                "allow_certificate_not_yet_valid");
      return false;
    }
  }
  set(value.as_string());
  return true;
}

bool SystemRewriteOptions::StaticAssetCDNOptions::SetFromString(
    StringPiece value, GoogleString* error_detail) {
  StringPieceVector args;
  SplitStringPieceToVector(value, ",", &args, true);
  if (args.size() < 2) {
    *error_detail = "Not enough arguments.";
    return false;
  }

  // Parse into a local set and commit only on full success, so a bad label
  // partway through doesn't destroy the previously configured set.
  StaticAssetSet parsed;
  for (int i = 1, n = args.size(); i < n; ++i) {
    StaticAssetEnum::StaticAsset value;
    TrimWhitespace(&args[i]);
    if (StaticAssetEnum::StaticAsset_Parse(args[i].as_string(), &value)) {
      parsed.insert(value);
    } else {
      *error_detail = StrCat("Invalid static asset label: ", args[i]);
      return false;
    }
  }

  *static_assets_to_cdn_.MakeWriteable() = parsed;
  args[0].CopyToString(&mutable_value());
  return true;
}

GoogleString SystemRewriteOptions::StaticAssetCDNOptions::Signature(
    const Hasher* hasher) const {
  LOG(DFATAL) << "StaticAssetCDNOptions shouldn't be in signature computation?";
  return "";
}

GoogleString SystemRewriteOptions::StaticAssetCDNOptions::ToString() const {
  GoogleString result = value();
  for (auto i : *static_assets_to_cdn_) {
    StrAppend(&result, "&", StaticAssetEnum::StaticAsset_Name(i));
  }
  return result;
}

void SystemRewriteOptions::StaticAssetCDNOptions::Merge(const OptionBase* src) {
  const SystemRewriteOptions::StaticAssetCDNOptions* cdn_src =
      dynamic_cast<const SystemRewriteOptions::StaticAssetCDNOptions*>(src);
  CHECK(cdn_src != nullptr);
  if (cdn_src->was_set()) {
    mutable_value() = cdn_src->value();
    static_assets_to_cdn_ = cdn_src->static_assets_to_cdn_;
  }
}

void SystemRewriteOptions::FillInStaticAssetCDNConf(
    StaticAssetConfig* out_conf) const {
  const SystemRewriteOptions::StaticAssetSet& assets_to_enable =
      static_assets_to_cdn();
  for (auto role : assets_to_enable) {
    GoogleString name = StaticAssetEnum::StaticAsset_Name(role);
    StaticAssetConfig::Asset* asset_out = out_conf->add_asset();
    asset_out->set_role(role);
    // For file base name, we just lowercase the enum and convert
    // the last _ into . Combined with prefixes set below, this mostly produces
    // sensible filenames, like opt-blank.gif, dbg-mobilize.js, as the last
    // word in the enum tends to be the extension. A few cases get a bit weird
    // (client_domain.rewriter, defer.iframe), but they don't seem worth
    // worrying about for a developer-targeted feature.
    LowerString(&name);
    size_t last_under = name.find_last_of('_');
    if (last_under != GoogleString::npos) {
      name[last_under] = '.';
    }
    asset_out->set_name(name);
    asset_out->set_debug_hash("dbg");
    asset_out->set_opt_hash("opt");
  }
}

void SystemRewriteOptions::Merge(const RewriteOptions& src) {
  RewriteOptions::Merge(src);

  const SystemRewriteOptions* ssrc = DynamicCast(&src);
  CHECK(ssrc != nullptr);

  // The nearer level uses the older name only: it changes its one word in the
  // list inherited here.
  if (has_ignored_client_directives() &&
      !ssrc->has_ignored_client_directives() &&
      ssrc->daemon_serve_honor_request_freshness_.was_set()) {
    set_ignored_client_directives(
        WithReloadFiles(RewriteOptions::ignored_client_directives(),
                        ssrc->daemon_serve_honor_request_freshness_.value()));
  }

  statistics_domains_.MergeOrShare(ssrc->statistics_domains_);
  global_statistics_domains_.MergeOrShare(ssrc->global_statistics_domains_);
  messages_domains_.MergeOrShare(ssrc->messages_domains_);
  console_domains_.MergeOrShare(ssrc->console_domains_);
  admin_domains_.MergeOrShare(ssrc->admin_domains_);
  global_admin_domains_.MergeOrShare(ssrc->global_admin_domains_);
}

RewriteOptions::OptionSettingResult
SystemRewriteOptions::ParseAndSetOptionFromName2(StringPiece name,
                                                 StringPiece arg1,
                                                 StringPiece arg2,
                                                 GoogleString* msg,
                                                 MessageHandler* handler) {
  CopyOnWrite<FastWildcardGroup>* wildcard_group = nullptr;
  if (StringCaseEqual(name, "StatisticsDomains")) {
    wildcard_group = &statistics_domains_;
  } else if (StringCaseEqual(name, "GlobalStatisticsDomains")) {
    wildcard_group = &global_statistics_domains_;
  } else if (StringCaseEqual(name, "MessagesDomains")) {
    wildcard_group = &messages_domains_;
  } else if (StringCaseEqual(name, "ConsoleDomains")) {
    wildcard_group = &console_domains_;
  } else if (StringCaseEqual(name, "AdminDomains")) {
    wildcard_group = &admin_domains_;
  } else if (StringCaseEqual(name, "GlobalAdminDomains")) {
    wildcard_group = &global_admin_domains_;
  }
  if (wildcard_group != nullptr) {
    FastWildcardGroup* mutable_wildcard_group = wildcard_group->MakeWriteable();
    if (StringCaseEqual(arg1, "allow")) {
      mutable_wildcard_group->Allow(arg2);
    } else if (StringCaseEqual(arg1, "disallow")) {
      mutable_wildcard_group->Disallow(arg2);
    } else {
      *msg = StrCat("expected 'allow' or 'disallow', got '", arg1, "'");
      return RewriteOptions::kOptionValueInvalid;
    }
    return RewriteOptions::kOptionOk;
  }

  return RewriteOptions::ParseAndSetOptionFromName2(name, arg1, arg2, msg,
                                                    handler);
}

GoogleString SystemRewriteOptions::SubclassSignatureLockHeld() {
  GoogleString out;
  StrAppend(&out, "_", "SD:", statistics_domains_->Signature());
  StrAppend(&out, "_", "GSD:", global_statistics_domains_->Signature());
  StrAppend(&out, "_", "MD:", messages_domains_->Signature());
  StrAppend(&out, "_", "CD:", console_domains_->Signature());
  StrAppend(&out, "_", "AD:", admin_domains_->Signature());
  StrAppend(&out, "_", "GAD:", global_admin_domains_->Signature());
  return out;
}

bool SystemRewriteOptions::AllowDomain(
    const GoogleUrl& url, const FastWildcardGroup& wildcard_group) const {
  StringPiece host = url.Host();
  if (host.empty()) {
    DCHECK(false);
    return false;
  }
  if (wildcard_group.empty()) {
    return true;  // Allow unless they disallowed anything.
  }
  // Otherwise, allow only if this host is whitelisted.
  return wildcard_group.Match(host.as_string(), false /* default deny */);
}

bool SystemRewriteOptions::AllowDomain(const GoogleUrl& url,
                                       const FastWildcardGroup& wildcard_group,
                                       bool client_is_loopback) const {
  if (!strict_admin_access_.value()) {
    // Default (opt-out) path: behave exactly as the two-argument form. The
    // client_is_loopback signal is intentionally ignored so there is zero
    // behavior change for deployments that have not opted in.
    return AllowDomain(url, wildcard_group);
  }

  // Strict mode. If the operator configured an explicit allowlist we honor it
  // unchanged (Host match, default-deny) so deliberately-widened access keeps
  // working. The only behavior change strict mode makes is to the previously
  // default-OPEN case: an empty allowlist no longer means "allow everyone" --
  // it means "loopback only", decided from the validated client IP rather than
  // the client-controlled Host header.
  if (wildcard_group.empty()) {
    return client_is_loopback;
  }
  StringPiece host = url.Host();
  if (host.empty()) {
    DCHECK(false);
    return false;
  }
  return wildcard_group.Match(host.as_string(), false /* default deny */);
}

bool SystemRewriteOptions::AnyWebBotAuthOptionSet() const {
  return web_bot_auth_.was_set() || web_bot_auth_telemetry_.was_set() ||
         web_bot_auth_bot_detection_.was_set() ||
         web_bot_auth_accept_unknown_signers_.was_set() ||
         web_bot_auth_public_counter_.was_set() ||
         web_bot_auth_directory_host_.was_set() ||
         web_bot_auth_verified_bots_.was_set() ||
         web_bot_auth_key_directory_file_.was_set() ||
         web_bot_auth_key_directory_url_.was_set() ||
         web_bot_auth_key_directory_allowlist_.was_set() ||
         web_bot_auth_key_directory_refresh_sec_.was_set();
}

}  // namespace net_instaweb

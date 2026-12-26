// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/** Parameters for time-range-based queries. */
export interface TimeRangeParams {
  start?: number;
  end?: number;
  granularity_ms?: number;
}

/** GET /stats_json */
export interface StatsResponse {
  variables: Record<string, number>;
  maxlength: number;
  /** Capture time, epoch milliseconds. Absent on module builds that predate it. */
  timestamp_ms?: number;
  /** Which scope this view reports: the whole server or one virtual host. */
  scope?: "global" | "vhost";
  /** The host:port this instance identifies as. */
  host?: string;
  /**
   * Timed counters as totals since start. A per-host answer has them only
   * here, not in `variables`; the client adds them there (withTimedVariables).
   */
  timed_variables?: Record<string, number>;
  /** Names of the up/down counters (gauges): always drawn raw, never
   *  differenced. Absent when the module predates the field. */
  gauges?: string[];
  /**
   * A per-host answer: the names in `variables` whose value is the whole
   * server's all the same. Absent when the module predates the field, and
   * where the host has no statistics of its own.
   */
  server_wide?: string[];
  [key: string]: unknown;
}

/** GET /config */
export interface ConfigResponse {
  config: string;
  /** The queries and passwords of URLs in the answer are hidden ("***"). */
  query_values_hidden?: boolean;
  effective_config?: string;
  scope?: "global" | "vhost";
  host?: string;
  /** Whether the server keeps statistics for each host (UsePerVHostStatistics). */
  per_host_statistics: boolean;
  /** The web server the module runs in: "apache", "nginx", "envoy" or "iis"; absent or "" when the module does not say. */
  server_type?: string;
  /** The settings that differ from their default, of a fixed set. Absent on an older module. */
  changed_defaults?: Array<{ name: string; value: string; default: string }>;
  [key: string]: unknown;
}

/** One bucket of a histogram, as served by GET /histograms. */
export interface HistogramBucket {
  start: number;
  limit: number;
  count: number;
}

/** One populated histogram, as served by GET /histograms. */
export interface HistogramJson {
  name: string;
  /** A per-host answer: true where the values are the whole server's all the same. */
  server_wide?: boolean;
  count: number;
  avg: number | null;
  stddev: number | null;
  min: number | null;
  median: number | null;
  max: number | null;
  p90: number | null;
  p95: number | null;
  p99: number | null;
  buckets: HistogramBucket[];
  [key: string]: unknown;
}

/** GET /histograms — populated histograms only, in HistogramNames() order. */
export interface HistogramsResponse {
  histograms: HistogramJson[];
  [key: string]: unknown;
}

/** GET /cache?url=... */
export interface CacheEntryResponse {
  url: string;
  value?: string;
  /**
   * Whole-server console: the host whose settings the module looked the URL
   * up with. Absent on a module that uses the settings of the console's own
   * host for every URL; empty when the only site the module knows has no
   * exact host name, and so answers for every host.
   */
  site?: string;
  error?: string;
  [key: string]: unknown;
}

/** GET /cache — returns a list of named caches with summary strings */
export interface CacheStructureResponse {
  caches?: Array<{ name: string; summary: string }>;
  backend_stats?: string;
  /** The module's cache files (one per cache path): what each reports, and its write-buffer wraps. */
  cache_files?: Array<{
    path: string;
    configured_size_bytes?: number;
    reported_size_bytes?: number;
    write_buffer_wraps?: number;
    current_entries?: number;
  }>;
  purge_enabled?: boolean;
  /**
   * What would refuse a purge of one URL by this reader; absent when nothing
   * would, and on a module that predates the field.
   */
  purge_blocked?: "console" | "public_console";
  /** Whole-server console: the same for the entire cache. */
  purge_all_blocked?: "console" | "whole" | "public_console";
  /** Whether touching the flush file on the server empties the cache. Absent on an older module. */
  flush_file?: boolean;
  /** Legacy fallback: a single pre-formatted string */
  structure?: string;
  [key: string]: unknown;
}

/** GET /cache?physical_caches */
export interface PhysicalCachesResponse {
  caches: Array<{
    name: string;
    entries: number;
    size: number;
  }>;
  [key: string]: unknown;
}

/** POST /cache?purge=... */
/** One state of the HTML cache circuit breaker's per-site record. */
export interface HtmlCacheBreakerRecord {
  /** A 64-bit value, as a decimal string. */
  generation: string;
  state: "armed" | "hit-path" | "content";
  /** The invariant counter that tripped it, or "none". */
  counter: string;
  /** Unix seconds; 0 while armed. */
  trip_time_s: number;
}

/** GET /html_cache_breaker: the site's breaker, or available: false (no engine). */
export interface HtmlCacheBreakerResponse {
  available: boolean;
  /** Whether the record lives in a file beside the volume. */
  persisted?: boolean;
  /** The state this server process runs at. */
  state?: "armed" | "hit-path" | "content";
  /** The mode the site runs at now. */
  mode?: string;
  /** The record could not be read: the site runs report-only. */
  unreadable?: boolean;
  record?: HtmlCacheBreakerRecord;
  /** A trip of this process not in the record yet. */
  write_pending?: boolean;
  pending?: HtmlCacheBreakerRecord;
}

/** POST /html_cache_breaker?rearm=<generation>:<trip time>. */
export interface HtmlCacheRearmResponse {
  success: boolean;
  outcome: "rearmed" | "not_tripped" | "refused" | "failed";
  message: string;
  before: HtmlCacheBreakerRecord;
  before_unreadable: boolean;
  after: HtmlCacheBreakerRecord;
}

export interface PurgeResponse {
  success: boolean;
  message?: string;
  /** Present on failure, e.g. "Purging not enabled: please add 'EnableCachePurge on'...". */
  error?: string;
  /** The module's cache: the purge-set write. */
  rewrite?: "cleared" | "failed";
  /** What the HTML cache engines on this cache path reported for the optimizer's cache. */
  optimizer_cache?: "cleared" | "none_stored" | "not_cleared" | "failed";
  /** Whether the URL's host is a server name on this cache path, another one, or neither as spelled. */
  cache_path?: "this" | "other" | "unknown";
  [key: string]: unknown;
}

/** Raw response from GET /cache?purge_set — the backend returns a single
 *  newline-delimited string: "Global@datestring\nurl1@datestring\n..." */
export interface RawPurgeSetResponse {
  purge_set?: string;
  /** The query values of URLs in the answer are hidden ("***"). */
  query_values_hidden?: boolean;
  [key: string]: unknown;
}

/** Parsed purge-set data used by the UI. */
export interface PurgeSetResponse {
  purge_set?: string[];
  /** The query values of URLs in the answer are hidden ("***"). */
  query_values_hidden?: boolean;
  /** The purged URLs with their times, newest first. */
  purged?: Array<{ url: string; atMs: number | null }>;
  global_invalidation_timestamp_ms?: number;
  purge_enabled?: boolean;
  [key: string]: unknown;
}

/** GET /console */
export interface ConsoleResponse {
  graphs?: Array<{
    name: string;
    data: number[];
  }>;
  timestamps?: number[];
  [key: string]: unknown;
}

/** GET /message_history */
export interface MessagesResponse {
  /** "process": the buffer is process-wide, shared by every virtual host. */
  scope?: string;
  /** Monotonic write-count cursor; pass back as `since` to poll incrementally. */
  next?: number;
  /** The query values of URLs in the answer are hidden ("***"). */
  query_values_hidden?: boolean;
  messages: Array<{
    timestamp: number;
    severity: string;
    message: string;
  }>;
  [key: string]: unknown;
}

/** One row of GET /message_history?grouped=1: one level and message template. */
export interface MessageGroupRow {
  level?: string;
  /** The message with URLs, hexadecimal ids and numbers folded (URL, ID, N). */
  template?: string;
  count?: number;
  /** Epoch ms of the newest line in the row; 0 when no line carried a time. */
  last_ms?: number;
  /** Lines within the requested window_s; present only when one was asked for. */
  recent?: number;
  [key: string]: unknown;
}

/**
 * GET /message_history?grouped=1&window_s=N. A module that predates the
 * grouped mode ignores both parameters and answers MessagesResponse.
 */
export interface GroupedMessagesResponse {
  scope?: string;
  next?: number;
  now_ms?: number;
  window_s?: number;
  truncated?: boolean;
  groups: MessageGroupRow[];
  [key: string]: unknown;
}

// ── Daemon (read-only proxy of the optimizer daemon's management API) ──────
//
// Every field is optional: older daemons omit newer blocks, and the daemon is
// an untrusted peer — its JSON is rendered defensively throughout.

/** GET /v1/daemon/health */
export interface DaemonHealthResponse {
  status?: string;
  ready?: boolean;
  version?: string;
  git_commit?: string;
  uptime_seconds?: number;
  inflight?: number;
  connections?: {
    active?: number;
    max?: number;
  };
  /** Named sub-health checks; values are daemon-defined (string or object). */
  checks?: Record<string, unknown>;
  /** Browser-based analysis state; absent when the daemon is older. */
  browser?: {
    enabled?: boolean;
    chrome_running?: boolean;
    chrome_consecutive_failures?: number;
    chrome_restart_delay_ms?: number;
  };
  /** The browser sandbox: "disabled" (browser analysis off) | "on" | "unavailable" (analysis refused) | "off". */
  browser_sandbox?: string;
  /** Whether some system call filter is attached to the optimizer: "unknown" | "none" | "filtered". */
  syscall_filter?: string;
  [key: string]: unknown;
}

/** One duration or size summary the optimizer keeps for image jobs. */
export interface DaemonJobSummary {
  count?: number;
  sum?: number;
  max?: number;
  p50?: number;
  p90?: number;
  p99?: number;
}

/** GET /v1/daemon/stats */
export interface DaemonStatsResponse {
  thread_pool?: {
    inflight?: number;
    size?: number;
  };
  connections?: {
    active?: number;
    max?: number;
  };
  notifications?: {
    received?: number;
    skipped_dedup?: number;
    skipped_inflight?: number;
    rejected_version?: number;
    rejected_malformed?: number;
    rejected_sentinel?: number;
    rejected_option_context?: number;
    rejected_empty_site?: number;
    rejected_hostname?: number;
    rejected_module_render?: number;
  };
  /** Optimized copies written per type, and the time spent on every notification of that type. */
  by_type?: Record<string, { count?: number; time_us?: number }>;
  /** Images written per output format. */
  by_format?: { webp?: number; avif?: number; jpeg?: number; png?: number };
  /** Image job time in milliseconds, split by whether the job decoded the image. */
  image_jobs?: {
    duration_ms?: { decoded?: DaemonJobSummary; skipped?: DaemonJobSummary };
  };
  /** WebP and AVIF copies refused for not being smaller than the original. */
  image_size_refused?: { webp?: number; avif?: number };
  /** Size refusals then rescued into a copy that is kept. */
  image_budget_rescued?: { webp?: number; avif?: number };
  image_no_savings_skipped?: number;
  ssimulacra2?: { declines?: number; [key: string]: unknown };
  /** Fetched answers not used in shared output, by reason. */
  subresource_refusals?: { cookie?: number; no_store?: number; private?: number; vary?: number; [key: string]: unknown };
  /** Source reads that failed after every retry. */
  cache_read_failures?: number;
  browser?: { chrome_crashes?: number; [key: string]: unknown };
  cache?: {
    entries?: number;
    size_bytes?: number;
  };
  /** Serve-savings counters from the daemon's shared statistics surface. */
  serve_savings?: Record<string, unknown>;
  /** Serve savings per host: the most served hosts and "other". Absent on older optimizers. */
  serve_savings_by_host?: unknown;
  /** Entries judged already optimal (no smaller variant produced), per type,
   *  counted once per entry over the worker process's lifetime. Absent on
   *  older optimizers. */
  verdicts?: Record<string, unknown>;
  /** Epoch milliseconds when the optimizer process started. Absent on older
   *  optimizers; 0 is "unknown", never "the epoch". */
  started_at_ms?: number;
  /** Epoch milliseconds since which the serve counters (`serve_savings`,
   *  `serve_savings_by_host`, `serve_classes`) count; they survive a restart
   *  of the optimizer. Absent on older optimizers, whose serve counters count
   *  since `started_at_ms`. Read it through serveClock (since.ts). */
  counters_since_ms?: number;
  /** Seconds the optimizer process has been up. Absent on older optimizers. */
  uptime_seconds?: number;
  /** Error counters; `origin_misconfiguration` counts compressed origin responses. */
  errors?: {
    total?: number;
    origin_misconfiguration?: number;
  };
  /** Optimized-variant writes; `write_failures` counts failed cache writes. */
  alternates?: {
    writes?: number;
    write_failures?: number;
    /** Writes dropped because a purge of the URL came after the work started. */
    writes_fenced?: number;
  };
  [key: string]: unknown;
}

/** One entry of GET /v1/daemon/cooldowns. */
export interface DaemonCooldownEntry {
  url?: string;
  /** The entry's host and scheme: with `url`, the cache key. */
  hostname?: string;
  scheme?: string;
  reason?: "processing" | "write_failure" | "revalidation" | string;
  remaining_seconds?: number;
  duration_seconds?: number;
  [key: string]: unknown;
}

/** GET /v1/daemon/cooldowns — a bare list or an object wrapping one. */
export type DaemonCooldownsResponse =
  | DaemonCooldownEntry[]
  | { cooldowns?: DaemonCooldownEntry[]; [key: string]: unknown };

/**
 * How the optimizer names one cached entry: `url` is the origin-form path +
 * query the module recorded (e.g. "/hero.png?v=2"), plus the host and scheme.
 * Required by every per-URL daemon leaf.
 */
export interface CacheEntryKey {
  url: string;
  host: string;
  scheme: "http" | "https";
  /** The optimizer's per-site cache namespace (64 lowercase hex), when the list entry carried one. */
  site?: string;
}

/** One entry of GET /v1/daemon/cache/urls. `url` is a path, not an absolute URL. */
export interface DaemonCacheUrlEntry {
  url?: string;
  hostname?: string;
  scheme?: string;
  site?: string;
  alternate_count?: number;
  cache_key?: string;
  /** The query values of `url` are hidden ("***"): for display only. */
  query_masked?: boolean;
  [key: string]: unknown;
}

/** GET /v1/daemon/cache/urls — one page of the URL index. */
export interface DaemonCacheUrlsResponse {
  urls?: DaemonCacheUrlEntry[];
  /** The answer is one for a reader of a public console (utils/public-reader.ts). */
  query_values_hidden?: boolean;
  offset?: number;
  limit?: number;
  next_offset?: number;
  has_more?: boolean;
  total?: number;
  [key: string]: unknown;
}

/** The decoded capability mask of a variant. */
export interface DaemonAlternateMask {
  raw?: number;
  format?: string; // "original" | "webp" | "avif" | "svg"
  viewport?: string; // "mobile" | "tablet" | "desktop"
  density?: string; // "1x" | "2x+"
  save_data?: boolean;
  encoding?: string; // "identity" | "gzip" | "brotli"
  [key: string]: unknown;
}

/** One cached variant of an entry, from GET /v1/daemon/cache/alternates. */
export interface DaemonAlternate {
  alternate_id?: number;
  size?: number;
  hit_count?: number;
  is_sentinel?: boolean;
  sentinel_name?: string;
  last_access?: number; // epoch milliseconds
  mask?: DaemonAlternateMask;
  /** "original" | "webp" | "avif" | "svg"; worker-processed originals: "jpeg" | "png" | "gif". */
  format?: string;
  viewport?: string;
  density?: string; // "1x" | "2x+"
  save_data?: boolean;
  encoding?: string; // "identity" | "gzip" | "brotli"
  /** A content CLASS, not a MIME type: "html" | "css" | "js" | "image" | "other" (or ""). */
  content_type?: string;
  /** The origin's MIME type, possibly empty. */
  origin_content_type?: string;
  flags?: number;
  needs_revalidation?: boolean;
  cache_inserted_at?: number; // epoch seconds
  origin_max_age?: number;
  origin_s_maxage?: number;
  origin_cc_flags?: number;
  version?: number;
  ssimulacra2_score?: number;
  content_class?: string; // "photo" | "screenshot" | "illustration" | "noisy"
  original_size?: number;
  [key: string]: unknown;
}

/** GET /v1/daemon/cache/alternates. */
export interface DaemonAlternatesResponse {
  url?: string;
  hostname?: string;
  scheme?: string;
  cache_key?: string;
  alternates?: DaemonAlternate[];
  count?: number;
  chain_length?: number;
  cooldown?: { reason?: string; remaining_seconds?: number; duration_seconds?: number };
  [key: string]: unknown;
}

/**
 * One entry of the optimizer's in-memory log ring, as GET /v1/daemon/logs
 * returns it (the daemon's GET /v1/logs, forwarded). Untrusted: an older or
 * newer daemon omits or adds fields, and `message` can embed
 * visitor-controlled strings — render it as plain text only.
 */
export interface DaemonLogEntry {
  type?: string;
  /** Per-process sequence number, ascending in ring order. */
  seq?: number;
  /** Epoch milliseconds. */
  timestamp?: number;
  source?: string;
  level?: string;
  module?: string;
  message?: string;
  details?: unknown;
  [key: string]: unknown;
}

/** A page of the optimizer log ring (ascending seq), plus poll cursors. */
export interface DaemonLogsResponse {
  entries?: DaemonLogEntry[];
  /** The cursor the next poll passes as `since`. */
  next_since?: number;
  /** The oldest / newest seq the ring still retains. */
  oldest_seq?: number;
  newest_seq?: number;
  /** True when the ring wrapped past the caller's cursor (entries dropped). */
  gap?: boolean;
  /** True when newer entries are waiting beyond this page: read again now. */
  more?: boolean;
  /** Entries the optimizer could not keep (never sequenced); monotonic per process. */
  shed_total?: number;
  /** Identifies the optimizer process; a change means it restarted and seqs started over. */
  stream_id?: string;
  [key: string]: unknown;
}


// ── Rule packs (rule_packs?json=1, schema 1) ─────────────────────────

/** The licence fields of a pack: metadata text only. */
export interface RulePackLicense {
  label?: string;
  expires?: string | null;
  terms?: string | null;
}

/** One RulePackFile of the scope, in load order. */
export interface RulePackEntry {
  position?: number;
  file?: string;
  /** loaded | failed-keeping-earlier | refused | none | duplicate-id */
  state?: string;
  /** null when the file has not been read yet. */
  id?: string | null;
  version?: string | null;
  publisher?: string | null;
  /** null when the pack was not verified against a key. */
  key_id?: string | null;
  sha256?: string | null;
  last_event_at?: string | null;
  last_error?: string | null;
  warnings?: string[];
  license?: RulePackLicense | null;
}

/** One decision-log row. */
export interface RulePackDecisionRow {
  at?: string;
  ts_ms?: number;
  pack_id?: string;
  pack_version?: string;
  sha256_prefix?: string;
  host?: string;
  path?: string;
  rule?: string;
  kind?: string;
  mode?: string;
  action?: string;
  reason?: string;
  defect?: string;
  before?: string;
  after?: string;
  removed?: string;
  header?: boolean;
  claimed_by?: string;
}

/** The rule-pack configuration of one virtual host (whole-server answer only). */
export interface RulePackVhost {
  host?: string;
  filter_enabled?: boolean;
  rule_pack_mode?: string;
  rule_pack_require_signed?: boolean;
  packs?: RulePackEntry[];
}

export interface RulePacksResponse {
  schema?: number;
  /** The query values of URLs in the answer are hidden ("***"). */
  query_values_hidden?: boolean;
  generated_at?: string;
  host?: string;
  scope?: string;
  configuration?: {
    filter_enabled?: boolean;
    rule_pack_files?: string[];
    rule_pack_mode?: string;
    rule_pack_require_signed?: boolean;
  };
  packs?: RulePackEntry[];
  /** Whole-server answer: every virtual host that configures rule packs. */
  vhosts?: RulePackVhost[];
  overlap_warnings?: string[];
  counters?: Record<string, number> | null;
  decisions?: {
    date?: string;
    pack?: string | null;
    limit?: number;
    /** ok | missing | error | log_dir_not_set | no_pack_file */
    status?: string;
    error?: string | null;
    rows?: RulePackDecisionRow[];
  };
}

/** The module's six delivered-size counters for one host (or the hosts past the limit). */
export interface SavingsByHostCounters {
  image_served_original_bytes?: number;
  image_served_optimized_bytes?: number;
  css_served_original_bytes?: number;
  css_served_optimized_bytes?: number;
  javascript_served_original_bytes?: number;
  javascript_served_optimized_bytes?: number;
}

/** GET <admin>/savings_by_host: the module's saving by virtual host; {"per_host":false} without per-host statistics. */
export interface SavingsByHostResponse {
  per_host: boolean;
  scope?: "global" | "vhost";
  limit?: number;
  hosts?: Array<SavingsByHostCounters & { host: string }>;
  other?: SavingsByHostCounters & { hosts: number };
}

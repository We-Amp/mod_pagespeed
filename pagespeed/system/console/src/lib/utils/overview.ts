// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Overview page model: one sample of the module statistics and the optimizer
 * daemon's health and statistics, and the figures the page shows from it.
 * Kept out of the component so the behaviour is unit-testable. The daemon is
 * an untrusted peer: every field is read defensively.
 */

import { ApiError } from "$lib/api/client";
import type { DaemonHealthResponse, DaemonStatsResponse, StatsResponse } from "$lib/api/types";
import type { AlertSnapshot, DaemonAvailability, HealthSummary } from "$lib/alerts";
import { DOCS } from "$lib/data/product-facts-console";
import { FAILED_FETCHES, TERMS, capitalize } from "$lib/data/terms";
import { perHostLine, type ConfigScope } from "$lib/utils/config-scope";
import { errorCode, NO_OPTIMIZER_CONFIGURED, OPTIMIZER_NOT_ANSWERING } from "$lib/utils/daemon";
import { MESSAGE_WINDOW_MS, MESSAGE_WINDOW_SECONDS, toMessageDigest, type MessageDigest } from "$lib/utils/message-groups";
import { formatBytes, formatClock, formatCount, formatShare, formatSignedBytes } from "$lib/utils/format";
import { ratioOf, type Ratio } from "$lib/utils/figure";
import { servedOptimizedText, type OptimizedCopyHitRate } from "$lib/utils/savings";
import { leadSavings, serveSavingsView, type ServeSavingsTotal } from "$lib/utils/serve-savings";
import { deliveredFamily, figure, smallerText, type DeliveredFigure } from "$lib/utils/delivered";
import { agoPhrase, sinceLabel, type ServeClockEvent, type StartedWord } from "$lib/utils/since";
import { htmlCacheAnswered, htmlRow, MIN_PAGES_FOR_RATE, SUMMARY_TEXT, type OptimizerState } from "$lib/utils/cache-answered";
import type { HtmlCacheBreakerView, HtmlCacheMode } from "$lib/utils/html-cache";
import { LAST_DAY_WINDOW, READING_LOG_TEXT, type HeadlineWindow } from "$lib/utils/headline-window";
import type { MostlyHost } from "$lib/utils/module-host-savings";

export type Fetched<T> = { ok: true; data: T } | { ok: false; error: Error };

export interface OverviewSample {
  /** Epoch ms when the sample completed. */
  at: number;
  module: Fetched<StatsResponse>;
  health: Fetched<DaemonHealthResponse>;
  daemonStats: Fetched<DaemonStatsResponse>;
  /** The module's message log, grouped; absent when the api has no reader for it. */
  messages?: Fetched<unknown>;
}

/** The reads of one sample; AdminApiClient satisfies this. */
export interface OverviewApi {
  getStats(): Promise<StatsResponse>;
  daemonHealth(): Promise<DaemonHealthResponse>;
  daemonStats(): Promise<DaemonStatsResponse>;
  /** The message log grouped by template over the last `windowSeconds`. */
  getMessageGroups?(windowSeconds: number): Promise<unknown>;
}

function settle<T>(r: PromiseSettledResult<T>): Fetched<T> {
  if (r.status === "fulfilled") return { ok: true, data: r.value };
  const reason: unknown = r.reason;
  return { ok: false, error: reason instanceof Error ? reason : new Error(String(reason)) };
}

export interface SampleOptions {
  /** Read the message log too (the default). A page that shows no findings passes false. */
  messages?: boolean;
}

/** Take one sample. Never rejects: each read's failure is carried in the sample. */
export async function sampleOverview(
  api: OverviewApi,
  now: () => number = Date.now,
  options: SampleOptions = {},
): Promise<OverviewSample> {
  const log =
    options.messages !== false && api.getMessageGroups !== undefined
      ? api.getMessageGroups(MESSAGE_WINDOW_SECONDS)
      : null;
  const [module, health, daemonStats, messages] = await Promise.allSettled([
    api.getStats(),
    api.daemonHealth(),
    api.daemonStats(),
    log ?? Promise.resolve(null),
  ]);
  const sample: OverviewSample = {
    at: now(),
    module: settle(module),
    health: settle(health),
    daemonStats: settle(daemonStats),
  };
  if (log !== null) sample.messages = settle(messages);
  return sample;
}

/**
 * What a failed v1/daemon read says about the optimizer:
 * 404 — this build has no daemon proxy; 503 with the proxy's own
 * `daemon_not_configured` code — none configured; 502 — configured but not
 * answering; 501 — too old for this console. Anything else (429 in-flight,
 * a network failure, an upstream status the proxy forwarded as-is) is
 * transient: the next refresh tries again.
 */
export function daemonAvailability(error: Error): Exclude<DaemonAvailability, "ok"> {
  if (!(error instanceof ApiError)) return "transient";
  switch (error.status) {
    case 404:
      return "not-configured";
    case 503:
      return errorCode(error) === "daemon_not_configured" ? "not-configured" : "transient";
    case 501:
      return "unsupported";
    case 502:
      return "unreachable";
    default:
      return "transient";
  }
}

/**
 * The oldest optimizer version (`health.version`) this console supports: the
 * version the current optimizer release reports. The module's only other
 * floor is the daemon ABI minor, which is not comparable with this string.
 */
export const MIN_OPTIMIZER_VERSION = "2.0.41";

export type FloorVerdict = "at-or-above" | "below" | "unknown";

function parseVersion(v: unknown): [number, number, number] | null {
  if (typeof v !== "string") return null;
  const m = /^v?(\d+)\.(\d+)\.(\d+)/.exec(v.trim());
  return m ? [Number(m[1]), Number(m[2]), Number(m[3])] : null;
}

/** Compare an optimizer version with the floor; unparsable is "unknown". */
export function optimizerFloor(version: unknown, floor: string = MIN_OPTIMIZER_VERSION): FloorVerdict {
  const v = parseVersion(version);
  const f = parseVersion(floor);
  if (v === null || f === null) return "unknown";
  for (let i = 0; i < 3; i++) {
    if (v[i] !== f[i]) return v[i] > f[i] ? "at-or-above" : "below";
  }
  return "at-or-above";
}

/** The finite numeric counters of a stats_json response. */
export function variablesOf(stats: StatsResponse | null | undefined): Record<string, number> {
  const out: Record<string, number> = {};
  const vars: unknown = stats?.variables;
  if (vars === null || typeof vars !== "object" || Array.isArray(vars)) return out;
  for (const [name, value] of Object.entries(vars as Record<string, unknown>)) {
    if (typeof value === "number" && Number.isFinite(value)) out[name] = value;
  }
  return out;
}

export function asObject<T>(value: T): T {
  return value !== null && typeof value === "object" && !Array.isArray(value) ? value : ({} as T);
}

/** A read that may well answer next time: no HTTP answer at all, or a 429 (busy). */
function mayAnswerNextTime(error: Error): boolean {
  return !(error instanceof ApiError) || error.status === 429;
}

/**
 * The rule inputs of one sample. `prev` is the previous snapshot: a transient
 * health, stats or message-log read (429 in-flight, network, forwarded 5xx)
 * re-uses its block, so a busy refresh neither blanks the optimizer view nor
 * clears a firing finding; carried counters show no rise to the rate rules.
 * `buildStamp` is the console's own build stamp.
 */
export function toSnapshot(s: OverviewSample, prev: AlertSnapshot | null = null, buildStamp?: string): AlertSnapshot {
  let daemon: DaemonAvailability = s.health.ok ? "ok" : daemonAvailability(s.health.error);
  let health: DaemonHealthResponse | null = s.health.ok ? asObject(s.health.data) : null;
  if (daemon === "transient" && prev !== null && prev.daemon === "ok") {
    daemon = "ok";
    health = prev.health;
  }
  const statsFailure = s.daemonStats.ok ? null : daemonAvailability(s.daemonStats.error);
  let daemonStats: DaemonStatsResponse | null = s.daemonStats.ok ? asObject(s.daemonStats.data) : null;
  let statsUnsupported = statsFailure === "unsupported";
  if (statsFailure === "transient" && prev !== null) {
    daemonStats = prev.daemonStats;
    statsUnsupported = prev.daemonStatsUnsupported;
  }
  let messages: MessageDigest | null | undefined;
  if (s.messages === undefined) {
    messages = undefined;
  } else if (s.messages.ok) {
    messages = toMessageDigest(s.messages.data, s.at, MESSAGE_WINDOW_MS);
  } else {
    messages = mayAnswerNextTime(s.messages.error) && prev !== null ? (prev.messages ?? null) : null;
  }
  return {
    module: s.module.ok ? variablesOf(s.module.data) : null,
    daemon,
    health,
    daemonStats,
    daemonStatsUnsupported: daemon === "ok" && statsUnsupported,
    belowFloor: daemon === "ok" && optimizerFloor(health?.version) === "below",
    at: s.at,
    messages,
    buildStamp,
    daemonDownAt: daemon === "unreachable" ? s.at : (prev?.daemonDownAt ?? null),
  };
}

export interface ModuleSummary {
  /** Any traffic or optimization recorded at all. */
  active: boolean;
  /** Rewrite-time savings: counted once per resource, when it is first optimized. */
  bytesSaved: number | null;
  /**
   * What this server's own rewriting saved in delivery: the sizes of the
   * optimized responses sent, from the cache as well. Null from a module that
   * does not count them; `counted` is false until one was sent.
   */
  delivered: DeliveredFigure | null;
  /**
   * What responses answered from the optimizer's cache saved in delivery,
   * counted by the module on the same time base. Never added to `delivered`:
   * a request is answered by one of the two. Null from a module that does not
   * count them.
   */
  cacheDelivered: DeliveredFigure | null;
  originalBytes: number | null;
  savedPercent: number | null;
  servedByOptimizer: number | null;
  inPlaceRequests: number | null;
  /**
   * Resource fetches for optimization that ended without usable content
   * (num_resource_fetch_failures): a failed fetch, an uncacheable answer, or
   * one remembered as uncacheable. Not failed fetches alone.
   */
  fetchFailures: number | null;
  /** Of those, the answers remembered as uncacheable (url_input_resource_recent_uncacheable_failure). */
  rememberedUncacheable: number | null;
  /**
   * Fetches that failed or were answered with a status outside 200 to 399
   * (curl_fetch_ultimate_failure; the module counts both); null where that
   * fetcher is not used.
   */
  failedFetches: number | null;
  /** That fetcher's fetches in all (curl_fetch_ultimate_success + _failure); null when it does not report its successes. */
  fetcherFetches: number | null;
  /** Not-found answers to requests for optimized (.pagespeed.) URLs (resource_404_count); null when not reported. */
  optimizedNotFound: number | null;
  /**
   * Resource fetches for optimization in all, usable or not
   * (num_resource_fetch_successes + num_resource_fetch_failures); null when
   * the module does not report the successes.
   */
  resourceFetches: number | null;
}

// The rewrite-time families, inline scripts included where the module counts
// them apart (sumOf skips a counter a module does not report), as the
// Savings total counts them (MODULE_SAVINGS_FAMILIES).
const SAVED = [
  "css_filter_total_bytes_saved",
  "javascript_total_bytes_saved",
  "javascript_inline_total_bytes_saved",
  "image_rewrite_total_bytes_saved",
];
const ORIGINAL = [
  "css_filter_total_original_bytes",
  "javascript_total_original_bytes",
  "javascript_inline_total_original_bytes",
  "image_rewrite_total_original_bytes",
];
const ACTIVITY = [
  ...ORIGINAL,
  "ipro_daemon_served",
  "ipro_daemon_served_original",
  "ipro_daemon_fallthrough",
  "num_flushes",
  "num_resource_fetch_successes",
  "num_resource_fetch_failures",
];

/** Sum of the named counters that are reported; null when none is. */
function sumOf(vars: Record<string, number>, names: readonly string[]): number | null {
  let seen = false;
  let total = 0;
  for (const name of names) {
    const v = vars[name];
    if (typeof v === "number" && Number.isFinite(v)) {
      seen = true;
      total += v;
    }
  }
  return seen ? total : null;
}

export function moduleSummary(vars: Record<string, number>): ModuleSummary {
  const saved = sumOf(vars, SAVED);
  const original = sumOf(vars, ORIGINAL);
  const bytesSaved = saved === null ? null : Math.max(0, saved);
  const savedPercent =
    bytesSaved !== null && original !== null && original > 0
      ? Math.min(100, Math.round((bytesSaved / original) * 100))
      : null;
  const sent = deliveredFamily(vars, "module");
  const fromCache = deliveredFamily(vars, "optimizer-cache");
  return {
    // An optimized response sent is traffic, also when nothing was optimized anew.
    active: ACTIVITY.some((name) => (vars[name] ?? 0) > 0) || sent.total.counted || fromCache.total.counted,
    bytesSaved,
    delivered: sent.reported ? sent.total : null,
    cacheDelivered: fromCache.reported ? fromCache.total : null,
    originalBytes: original,
    savedPercent,
    servedByOptimizer: sumOf(vars, ["ipro_daemon_served"]),
    inPlaceRequests: sumOf(vars, [
      "ipro_daemon_served",
      "ipro_daemon_served_original",
      "ipro_daemon_fallthrough",
    ]),
    fetchFailures: sumOf(vars, ["num_resource_fetch_failures"]),
    rememberedUncacheable: sumOf(vars, ["url_input_resource_recent_uncacheable_failure"]),
    failedFetches: sumOf(vars, ["curl_fetch_ultimate_failure"]),
    fetcherFetches:
      sumOf(vars, ["curl_fetch_ultimate_success"]) === null
        ? null
        : sumOf(vars, ["curl_fetch_ultimate_success", "curl_fetch_ultimate_failure"]),
    optimizedNotFound: sumOf(vars, ["resource_404_count"]),
    resourceFetches:
      sumOf(vars, ["num_resource_fetch_successes"]) === null
        ? null
        : sumOf(vars, ["num_resource_fetch_successes", "num_resource_fetch_failures"]),
  };
}

export interface UnusableResourcesText {
  /** Not-found answers to visitors' requests for optimized URLs; null at 0 or unreported. */
  notFound: string | null;
  /** "of 1,204 resource fetches": the scale of the tile's number; null when the fetch count is not reported. */
  scale: string | null;
  /**
   * "Not fetched again, remembered as not cacheable: 24 times.": a counter
   * of its own (a remembered answer never reaches the tile's counter); null
   * when it is absent or 0.
   */
  remembered: string | null;
  /**
   * "Fetches that failed or returned an error, by the fetcher: 5 of its 20
   * fetches.": the fetcher's own counter on its own base, never said to be
   * part of the tile's number; null where it is absent, and when both it
   * and the tile are 0. At 0 beside a tile above 0 it is said only where
   * the fetcher counted fetches: a fetcher the module does not use (a
   * native fetcher in its place) leaves the counter at 0 without counting.
   */
  network: string | null;
}

/**
 * The tile's context lines. The two sentences are independent: the
 * remembered answers and the fetches that failed or returned an error are
 * each a counter of their own, neither a part of the tile's number, and no
 * sentence adds them up.
 */
export function unusableResourcesText(
  summary: Pick<ModuleSummary, "fetchFailures" | "rememberedUncacheable" | "failedFetches" | "resourceFetches"> &
    Partial<Pick<ModuleSummary, "fetcherFetches" | "optimizedNotFound">>,
): UnusableResourcesText {
  const total = summary.fetchFailures;
  // A zero stays a plain zero.
  const scale =
    total === null || total <= 0 || summary.resourceFetches === null || summary.resourceFetches <= 0
      ? null
      : `of ${formatCount(summary.resourceFetches)} resource fetches`;
  const r = summary.rememberedUncacheable;
  const remembered = r === null || r <= 0 ? null : `Not fetched again, remembered as not cacheable: ${r === 1 ? "1 time" : `${formatCount(r)} times`}.`;
  const f = summary.failedFetches;
  // A healthy tile (nothing unusable, no network failure) carries no line about failures.
  // The counter also counts fetches answered with an error status, not network failures alone.
  const of = summary.fetcherFetches ?? null;
  const network =
    f === null || (f <= 0 && (total === null || total <= 0))
      ? null
      : f <= 0
        ? // Beside a figure above 0, a bare "0" reads as a contradiction: say in words what the
          // fetcher counted, and nothing where it counted no fetch at all.
          of !== null && of > 0
          ? `The fetcher counted no fetch that failed or returned an error among its ${formatCount(of)} fetches.`
          : null
        : `${capitalize(FAILED_FETCHES)}, by the fetcher: ${formatCount(f)}${of !== null && of > 0 ? ` of its ${formatCount(of)} fetches` : ""}.`;
  const nf = summary.optimizedNotFound ?? null;
  const notFound = nf === null || nf <= 0 ? null : `Requests for optimized URLs answered "not found": ${formatCount(nf)}.`;
  return { scale, remembered, network, notFound };
}

export type ServeSavings = ServeSavingsTotal;

/** Bytes saved on the responses served from the optimizer's cache, over all classes. */
export function daemonServeSavings(stats: DaemonStatsResponse | null): ServeSavings | null {
  return serveSavingsView(stats?.serve_savings)?.total ?? null;
}

export function availabilityText(a: DaemonAvailability): { word: string; detail: string } {
  switch (a) {
    case "ok":
      return { word: "Running", detail: "" };
    case "not-configured":
      return {
        word: "Not configured",
        detail: NO_OPTIMIZER_CONFIGURED,
      };
    case "unreachable":
      return {
        word: "Not answering",
        detail: OPTIMIZER_NOT_ANSWERING,
      };
    case "unsupported":
      return {
        word: "Outdated",
        detail: "This optimizer version does not provide the status this console reads. Update the optimizer package.",
      };
    case "transient":
      return { word: "Checking", detail: "The optimizer did not answer this refresh; the next refresh tries again." };
  }
}

/** The health line's levels, plus "unknown": no colour, because nothing is known. */
export interface OverviewHealth {
  text: string;
  level: HealthSummary["level"] | "unknown";
}

/**
 * The health line while the server is not answering. What the page last
 * read says nothing about now, so the line claims nothing: it names the time
 * of the server's last answer to the module read (an error answer counts)
 * instead of a verdict.
 */
export function unknownHealth(
  lastAnsweredAt: number | null,
  timeText: (ms: number) => string = (ms) => formatClock(ms),
): OverviewHealth {
  return {
    text:
      lastAnsweredAt === null
        ? "Status unknown. The web server has not answered"
        : `Status unknown. The web server has not answered since ${timeText(lastAnsweredAt)}`,
    level: "unknown",
  };
}

/** How much of an unrecognised status string the card will show. */
const STATUS_TEXT_MAX_LEN = 80;

function capStatusText(s: string): string {
  return s.length > STATUS_TEXT_MAX_LEN ? `${s.slice(0, STATUS_TEXT_MAX_LEN)}…` : s;
}

/**
 * The optimizer's state word from its status. `ready: false` is not a state:
 * the optimizer reports it while every worker thread is busy, so it is a
 * separate `busy` note. The daemon is untrusted: an unrecognised status is
 * capped so it cannot blow out the card's layout.
 */
export function optimizerStateText(
  health: DaemonHealthResponse | null,
): { word: string; ok: boolean; busy: boolean } {
  if (health === null) return { word: "Unknown", ok: false, busy: false };
  const busy = health.ready === false;
  if (health.status === "ok") return { word: "Running", ok: true, busy };
  const status = typeof health.status === "string" && health.status ? health.status : "unknown";
  return { word: `Status: ${capStatusText(status)}`, ok: false, busy };
}

/** Grouped count, or an em dash for a counter this scope does not report. */
export function countText(n: number | null): string {
  return n === null ? "—" : n.toLocaleString("en-US");
}

/**
 * Which statistics the overview shows. The configuration's own scope wins;
 * the admin path is the fallback (a renamed global admin path cannot be
 * recognised from the URL). A page that follows the host filter names the
 * host it is filtered to, and says which figures are not.
 */
export function overviewScopeLine(isGlobal: boolean, cfg: ConfigScope | null, lensHost: string | null = null): string {
  const global = cfg?.scope !== undefined ? cfg.scope === "global" : isGlobal;
  if (global && lensHost !== null) return `Filtered to ${lensHost}. Cards marked whole server are not filtered.`;
  if (global) return "Whole server (all hosts)";
  const host = cfg?.host ? ` (${cfg.host})` : "";
  return perHostLine(`This host${host}`, cfg?.perHostStatistics);
}

/**
 * The verdict: the one sentence the overview opens with. It states the state
 * in a word and backs it with one figure sentence: what visitors received,
 * from the module's delivered counters, since the web server started. Those
 * are two figures that are never added up (one is sized before compression,
 * the other after; see delivered.ts): what the module's own rewriting saved,
 * led by its percentage, and what responses from the optimizer's cache
 * saved. A request is answered by one of the two. Where the module does not
 * count delivered sizes, the sentence falls back to the optimizer's own
 * figure (whole server, since the optimizer started), then to rewrite-time
 * savings, each named as such.
 *
 * While the web server started less than WARMUP_MS ago the sentence says
 * when percentages show. A number from a failed read is never stated;
 * `lead` names the figure the page leads with.
 */
export type VerdictState = "working" | "warming" | "idle" | "attention" | "unknown";

/**
 * An active finding that needs action, as the verdict weighs it. `degraded`
 * marks one under which the product works at part strength (the optimizer
 * configured but not answering, an outdated optimizer): the answer to "is
 * it working" is then "needs attention", not "working".
 */
export interface VerdictFinding {
  id: string;
  label: string;
  severity: "warning" | "error";
  degraded?: boolean;
}

/**
 * The figure the page leads with: what visitors received ("delivered"), or,
 * where the module does not count it, the optimizer's own figure or the
 * module's rewrite-time savings. On a per-host console whose module figures
 * are minor, the optimizer's figure for the site ("site").
 */
export type LeadFigure = "delivered" | "optimizer" | "module" | "site";

/** What the optimizer's statistics say it served: responses from its cache and the transfer bytes saved on them. */
export interface OptimizerServes {
  responses: number;
  /** Signed: negative when the served responses grew. */
  saved: number;
  /** Where the optimizer splits its savings: optimization's and compression's parts (see leadSavings). */
  optimization?: number;
  compression?: number;
}

/** The serves of an optimizer statistics answer; null when nothing was served or the block is unusable. */
export function optimizerServes(stats: DaemonStatsResponse | null): OptimizerServes | null {
  const view = serveSavingsView(stats?.serve_savings);
  if (view === null || view.total === null) return null;
  const lead = leadSavings(view.total);
  const parts = lead?.kind === "optimization" ? { optimization: lead.optimization, compression: lead.compression } : {};
  return { responses: view.served.reduce((n, row) => n + row.hits, 0), saved: view.total.saved, ...parts };
}

/** The optimizer's serves for one site, from its per-host figures (compression not split out). */
export interface SiteServes {
  host: string;
  saved: number;
  hits: number;
  /** The originals' bytes; absent from an older caller, and then no percentage is stated. */
  original?: number;
}

export interface VerdictInput {
  /** The whole-server console (false: one virtual host's console). */
  wholeServer: boolean;
  /** Epoch ms of the sample the figures come from. */
  at: number;
  /** The server is not answering: nothing read earlier says anything about now. */
  down: boolean;
  /** Epoch ms of the server's last answer, for the sentence while it is down. */
  lastAnswerAt: number | null;
  /**
   * The module figures of this sample; null when that read failed. `window`:
   * the window the module's saving leads with (headline-window.ts); since
   * the start when absent. `mostly`: the host behind most of the module's
   * figure since the start (module-host-savings.ts), said only in that window.
   * `cacheWindow`: the window the optimizer's cache's figure is stated over
   * (cacheHeadlineWindow), the one its tile uses; absent, the module's day
   * or since the start.
   */
  module: {
    summary: ModuleSummary;
    startMs: number | null;
    /** What the web server did at `startMs` (startedWord); absent is "started". */
    started?: StartedWord;
    window?: HeadlineWindow;
    cacheWindow?: HeadlineWindow;
    mostly?: MostlyHost | null;
  } | null;
  /**
   * Epoch ms of the figures still on the page when this sample's module
   * read failed (the last good read); null or absent when there are none.
   */
  staleFiguresAt?: number | null;
  optimizer: {
    availability: DaemonAvailability;
    /** The optimizer's own figure; stated only on the whole-server console. */
    serves: OptimizerServes | null;
    /** Since when its serve counters count, and from what (serveClock); `event` absent is the optimizer's start. */
    startMs: number | null;
    event?: ServeClockEvent;
    /**
     * A per-host console: the optimizer's serves for this site, from its
     * per-host figures (which do not split compression from optimization).
     * Null or absent when it reports none for the site. Stated only where
     * the module does not count delivered sizes.
     */
    site?: SiteServes | null;
  };
  /** Active findings that need action, worst first; absent or empty when none. */
  findings?: readonly VerdictFinding[];
}

export interface OverviewVerdict {
  state: VerdictState;
  /**
   * The findings' level when a finding needs action ("warning", "error"):
   * the strip's colour follows it, also while the word stays "Working".
   */
  attention?: "warning" | "error" | null;
  /** The state in a word or two: the start of `text`. */
  word: string;
  /** The whole sentence, `word` included. */
  text: string;
  /** Which savings figure leads the page; null when there is none to lead with. */
  lead: LeadFigure | null;
}

/** The two sources of the overview's figures, as the page names them. */
export type FigureSource = "module" | ServeClockEvent;

const SOURCE_NAME: Record<FigureSource, string> = {
  module: "the web server",
  optimizer: "the optimizer",
  "optimizer's counters": "the optimizer's counters",
};

export interface TimeBase {
  /**
   * The time base in words, the one form the page uses in the sentence and
   * in the tiles: "since the web server started 3 h ago", or without an age
   * when the start is unknown.
   */
  text: string;
  /** "3 h ago"; null when the start is unknown or not believable. */
  ago: string | null;
  /** ISO timestamp for a tooltip; null when the start is unknown. */
  iso: string | null;
  /** The source started less than WARMUP_MS ago. */
  warming: boolean;
}

/**
 * A source's time base. The module's counters start over when the web
 * server starts (a restart or a reload; `started` says which, see
 * startedWord); the optimizer's serve counters as
 * serveClock (since.ts) says. An absent or unbelievable start (see sinceLabel) has no age and is
 * never warming.
 */
export function timeBase(source: FigureSource, startMs: number | null, at: number, started: StartedWord = "started"): TimeBase {
  const label = sinceLabel(startMs, at);
  const name = SOURCE_NAME[source];
  if (label.iso === null || startMs === null) return { text: `since ${name} started`, ago: null, iso: null, warming: false };
  // The one "ago" every page states a counter's window with (never floored to the hour).
  const ago = agoPhrase(startMs, at);
  return { text: `since ${name} ${started} ${ago}`, ago, iso: label.iso, warming: label.warming };
}

/**
 * The verdict of one sample. `timeText` formats the time of the last answer
 * while the server is down.
 */
export function overviewVerdict(
  input: VerdictInput,
  timeText: (ms: number) => string = (ms) => formatClock(ms),
): OverviewVerdict {
  const base = sampleVerdict(input, timeText);
  const findings = input.findings ?? [];
  if (base.state === "unknown" || findings.length === 0) return base;
  const attention = findings.some((f) => f.severity === "error") ? "error" : "warning";
  // An error, or a finding under which the product works at part strength:
  // the first word says so. A plain warning keeps "Working." (the answer to
  // "is it working" is yes) with the warning's colour; the findings clause
  // that follows says what to do.
  const first = findings.find((f) => f.severity === "error") ?? findings.find((f) => f.degraded === true);
  if (first === undefined) return { ...base, attention };
  const word = "Needs attention";
  if (first.id === "daemon-unreachable" && input.module !== null) {
    return { ...base, state: "attention", attention, word, text: `${word}. ${OPTIMIZER_NOT_ANSWERING_ALONE} ${moduleAlone(input)}` };
  }
  // The finding's title, then the sentence the page would have said.
  const rest = base.text.startsWith(`${base.word}. `) ? base.text.slice(base.word.length + 2) : base.text;
  return { ...base, state: "attention", attention, word, text: `${word}. ${first.label}. ${rest}` };
}

const OPTIMIZER_NOT_ANSWERING_ALONE = "The optimizer is not answering.";

/** "The module keeps rewriting on its own: 503 KB saved since the web server started 5 h ago." */
function moduleAlone(input: VerdictInput): string {
  const summary = input.module?.summary;
  const since = timeBase("module", input.module?.startMs ?? null, input.at, input.module?.started).text;
  const sent = summary?.delivered;
  const saved = sent !== null && sent !== undefined && sent.counted ? sent.saved : (summary?.bytesSaved ?? null);
  return saved !== null && saved > 0
    ? `The module keeps rewriting on its own: ${formatBytes(saved)} saved ${since}.`
    : "The module keeps rewriting on its own.";
}

/** The verdict of one sample, before findings weigh in. */
function sampleVerdict(
  input: VerdictInput,
  timeText: (ms: number) => string,
): OverviewVerdict {
  const unknown = (text: string): OverviewVerdict => ({ state: "unknown", word: "Status unknown", text, lead: null });
  if (input.down) return unknown(`${unknownHealth(input.lastAnswerAt, timeText).text}.`);
  if (input.module === null) {
    // The figures still on the page are older than this sample: say from when.
    const stale = input.staleFiguresAt;
    return unknown(
      stale === null || stale === undefined
        ? "Status unknown."
        : `Status unknown. The module statistics could not be read; the figures are from ${formatClock(stale)}.`,
    );
  }

  const { summary } = input.module;
  const { availability, serves } = input.optimizer;
  const module = timeBase("module", input.module.startMs, input.at, input.module.started);
  const optimizer = timeBase(input.optimizer.event ?? "optimizer", input.optimizer.startMs, input.at);
  const answers = availability === "ok";
  // An optimizer that does not answer is said in every state but unknown.
  const optimizerNote = availability === "unreachable" ? " The optimizer is not answering." : "";

  // The optimizer's own figure waits for its own warm-up; until then the next fallback leads.
  const head = headlineOf(
    summary,
    input.wholeServer && answers && !optimizer.warming ? serves : null,
    !input.wholeServer && answers && !optimizer.warming ? (input.optimizer.site ?? null) : null,
  );
  // The optimizer's figures run on its own clock: a web server restart neither idles nor warms them.
  const optimizerLed = head.lead === "optimizer" || head.lead === "site";
  // On the whole-server console an optimizer that served is traffic, also
  // right after a web server restart zeroed the module's counters.
  if (!summary.active && !optimizerLed) {
    return { state: "idle", word: "Running", text: `Running. No traffic seen yet.${optimizerNote}`, lead: null };
  }
  const started = module.ago === null ? "The web server just started." : `The web server ${input.module.started ?? "started"} ${module.ago}.`;
  const working = (rest: string): OverviewVerdict => ({ state: "working", word: "Working", text: `Working. ${rest}`, lead: head.lead });
  // A young figure since the start (headline-window.ts) gives way to the
  // statistics log's last 24 hours, named as such, also while warming up;
  // a young one near zero without a log is too early, an older one over too
  // few bytes not enough traffic yet, and while the log has not answered a
  // near-zero one waits for it: none of them states the near-zero figure.
  const window = input.module.window ?? { kind: "since-start" };
  // The optimizer's cache's clause follows its tile's window: its day, named; since the start; or, too early, not
  // enough traffic yet or while the log is read, no clause (and where it would lead alone, the state's words).
  const cacheWindow = input.module.cacheWindow ?? (window.kind === "day" ? window : { kind: "since-start" });
  if (head.lead === "delivered" && window.kind === "day") {
    // The cache's day is in the sentence where its tile states it too; a near-zero one has its own window.
    const cache =
      cacheWindow.kind === "day" && cacheWindow.day.cache !== null && !minorCacheFigure(cacheWindow.day.cache, cacheWindow.day.module)
        ? cacheWindow.day.cache
        : null;
    const rest = cacheWindow.kind === "since-start" ? cacheClause(head.cache, cacheWindow, "since then") : "";
    return working(`${deliveredSentence(window.day.module, cache, LAST_DAY_WINDOW)} ${started}${rest}${optimizerNote}`);
  }
  if (head.lead === "delivered" && head.module !== null && !module.warming) {
    const unstated = unstatedWords(window);
    // The module's figure is not stated; the optimizer's cache's, where it is not minor, still is, in its own window.
    if (unstated !== null) return working(`${started} ${unstated}${cacheClause(head.cache, cacheWindow, "since then")}${optimizerNote}`);
  }
  if (head.lead === "delivered" && head.module === null && head.cache !== null && !module.warming) {
    // The optimizer's cache's figure leads alone: over its day, or the state's words in place of a near-zero figure.
    if (cacheWindow.kind === "day" && cacheWindow.day.cache !== null) {
      return working(`${deliveredSentence(null, cacheWindow.day.cache, LAST_DAY_WINDOW)} ${started}${optimizerNote}`);
    }
    const unstated = unstatedWords(cacheWindow);
    if (unstated !== null) return working(`${started} ${unstated}${optimizerNote}`);
  }
  // Too early for percentages: the web server started less than WARMUP_MS
  // ago. The optimizer's own figure has its own time base, so a web server
  // restart does not make it early.
  if (!optimizerLed && module.warming) {
    return {
      state: "warming",
      word: "Running",
      text: `Running. ${started} Percentages show after 15 min.${optimizerNote}`,
      lead: head.lead,
    };
  }

  switch (head.lead) {
    case "delivered": {
      const mostly = input.module.mostly ?? null;
      if (cacheWindow.kind === "since-start") return working(`${deliveredSentence(head.module, head.cache, module.text, mostly)}${optimizerNote}`);
      // The optimizer's cache's figure is in another window than the module's: its own clause, or none.
      return working(`${deliveredSentence(head.module, null, module.text, mostly)}${cacheClause(head.cache, cacheWindow, module.text)}${optimizerNote}`);
    }
    case "optimizer":
      return working(optimizerSentence(head.serves, optimizer.text));
    case "site":
      return working(`${siteLeadSentence(head.site, optimizer.text)}${optimizerNote}`);
    case "module":
    case null:
      return working(`${rewriteTimeSentence(summary, module.text)}${siteSentence(input, optimizer)}${optimizerNote}`);
  }
}

/** The figures the headline is made of, in the fallback order (see overviewVerdict). */
type Headline =
  | { lead: "delivered"; module: DeliveredFigure | null; cache: DeliveredFigure | null }
  | { lead: "optimizer"; serves: OptimizerServes }
  | { lead: "site"; site: SiteServes; module: DeliveredFigure | null }
  | { lead: "module" | null };

/**
 * What the headline states. What visitors received leads once the module
 * counted an optimized response sent, from its own rewriting or from the
 * optimizer's cache. Without delivered sizes (or before the first one was
 * sent), the optimizer's own figure (`serves`, passed only where it may be
 * stated: on the whole-server console, from an optimizer that answers), then
 * the rewrite-time figure.
 *
 * A per-host console (`site`, passed only there, from an optimizer that
 * answers and is past its warm-up) leads with the optimizer's figure for
 * the site when the module's own figures for it are minor (under 1%
 * smaller, or nothing) and the site's is larger: "Working" then stands
 * beside the figure that is large, and the module's stays in the sentence.
 */
export function headlineOf(summary: ModuleSummary, serves: OptimizerServes | null, site: SiteServes | null = null): Headline {
  const sent = summary.delivered !== null && summary.delivered.counted ? summary.delivered : null;
  const counted = summary.cacheDelivered !== null && summary.cacheDelivered.counted ? summary.cacheDelivered : null;
  // A minor figure from the optimizer's cache is left to Savings, not given equal billing.
  const fromCache = counted !== null && minorCacheFigure(counted, sent) ? null : counted;
  if (site !== null && site.hits > 0 && site.saved > 0 && minorDelivered(sent) && minorDelivered(fromCache)) {
    const own = Math.max(0, sent?.saved ?? 0) + Math.max(0, fromCache?.saved ?? 0);
    if (site.saved > own) return { lead: "site", site, module: sent };
  }
  if (sent !== null || fromCache !== null) return { lead: "delivered", module: sent, cache: fromCache };
  if (serves !== null && serves.responses > 0) return { lead: "optimizer", serves };
  return { lead: summary.active && summary.bytesSaved !== null ? "module" : null };
}

/**
 * "The module sent optimized responses 96% smaller (21.5 MB saved) and the
 * optimizer's cache saved 4.3 MB, since the web server started 5 h ago." The
 * sentence carries one share of the bytes, the module's; the tiles carry
 * both. `mostly`: the host behind most of the module's figure, in the same
 * window ("21.5 MB saved, 99% of it for www.example.test").
 */
/** The words in place of a figure that is not stated: too early, not enough traffic yet, little left to save, savings held back, or reading the log; else null. */
function unstatedWords(w: HeadlineWindow): string | null {
  if (w.kind === "too-early") return `${capitalize(TERMS.tooEarly)} since then.`;
  if (w.kind === "little-traffic") return `${capitalize(TERMS.littleTraffic)}.`;
  if (w.kind === "little-left") return `${capitalize(TERMS.littleLeft)}: the files the module sent were already almost as small as it can make them.`;
  if (w.kind === "held-back") return `${capitalize(TERMS.heldBack)}. Optional tuning may save more: ${w.by}.`;
  if (w.kind === "reading") return READING_LOG_TEXT;
  return null;
}

/**
 * The optimizer's cache's clause in its window (cacheHeadlineWindow): " The
 * optimizer's cache saved 2.10 MB since then." since the start (`since`
 * names it), its day's figure over the last 24 hours, or "" without a figure
 * to state (none, minor, too early, not enough traffic yet, being read).
 */
function cacheClause(cache: DeliveredFigure | null, w: HeadlineWindow, since: string): string {
  if (w.kind === "day") {
    const day = w.day.cache;
    return day === null || minorCacheFigure(day, w.day.module) ? "" : ` ${capitalize(cachePartOf(day))} ${LAST_DAY_WINDOW}.`;
  }
  if (w.kind !== "since-start" || cache === null) return "";
  return ` ${capitalize(cachePartOf(cache))} ${since}.`;
}

/** What the optimizer's cache saved, or how much larger its responses were, as a clause. */
function cachePartOf(cache: DeliveredFigure): string {
  return cache.saved < 0 ? `responses from ${TERMS.optimizerCache} were sent ${formatBytes(-cache.saved)} larger` : `${TERMS.optimizerCache} saved ${formatBytes(cache.saved)}`;
}

function deliveredSentence(module: DeliveredFigure | null, cache: DeliveredFigure | null, since: string, mostly: MostlyHost | null = null): string {
  const cachePart = cache === null ? null : cachePartOf(cache);
  if (module === null) return `${capitalize(cachePart ?? "")} ${since}.`;
  const modulePart =
    module.direction === "larger"
      ? `The module sent optimized responses ${formatBytes(-module.saved)} larger than their originals`
      : module.direction === "same"
        ? "The module sent optimized responses the same size as their originals"
        : `The module sent optimized responses ${smallerText(module)} (${formatBytes(module.saved)} saved${mostly === null ? "" : `, ${mostly.share} of it for ${mostly.host}`})`;
  return cachePart === null ? `${modulePart} ${since}.` : `${modulePart} and ${cachePart}, ${since}.`;
}

/**
 * A delivered figure that says little: nothing counted, the same size, or
 * under 1% smaller. A larger-than-original figure is never minor.
 */
function minorDelivered(f: DeliveredFigure | null): boolean {
  if (f === null || !f.counted) return true;
  if (f.direction === "same") return true;
  return f.direction === "smaller" && f.percent !== null && f.percent < 1;
}

/**
 * A per-host console led by the optimizer's figure for the site, named as
 * the Savings ledger names it: "The optimizer's own count: 600 KB saved on
 * 40 responses for www.example.test (transfer bytes, compression included)
 * since the optimizer started 8 h ago." Its per-host figure does not split
 * compression out, so no "% smaller" is made of it: that share would credit
 * gzip or brotli as optimization. The module's figure, minor here by the
 * headline's rule, is left to its tile.
 */
function siteLeadSentence(site: SiteServes, optimizerSince: string): string {
  const responses = site.hits === 1 ? "1 response" : `${formatCount(site.hits)} responses`;
  return `${TERMS.countedByOptimizer}: ${formatBytes(site.saved)} saved on ${responses} for ${site.host} (transfer bytes, compression included) ${optimizerSince}.`;
}

/** The optimizer's own count: full answers whose saving it could measure, on its own time base. */
function optimizerSentence(serves: OptimizerServes, since: string): string {
  // The module counts more (SERVED_COUNTS_RELATION), so whose count it is is said.
  const responses = serves.responses === 1 ? "1 optimized response" : `${formatCount(serves.responses)} optimized responses`;
  // Optimization leads; compression is named apart, never added in (see leadSavings).
  if (serves.optimization !== undefined && serves.compression !== undefined) {
    return `The optimizer counted ${responses} served from its cache ${since}: ${
      serves.optimization > 0 ? formatBytes(serves.optimization) : "nothing"
    } saved by optimization, and ${formatBytes(Math.max(0, serves.compression))} by compression.`;
  }
  return serves.saved > 0
    ? `The optimizer counted ${responses} served from its cache, ${formatBytes(serves.saved)} saved ${since}.`
    : `The optimizer counted ${responses} served from its cache ${since}.`;
}

/**
 * A per-host console of a module that does not count delivered sizes: what
 * the optimizer's cache saved for this site, on the optimizer's time base,
 * labelled as including compression (its per-host figures are not split).
 */
function siteSentence(input: VerdictInput, optimizer: TimeBase): string {
  const s = input.optimizer.site;
  if (input.wholeServer || input.optimizer.availability !== "ok" || optimizer.warming) return "";
  if (s === null || s === undefined || s.hits <= 0 || s.saved <= 0) return "";
  const responses = s.hits === 1 ? "response" : "responses";
  return ` ${TERMS.countedByOptimizer} for ${s.host}: ${formatBytes(s.saved)} saved on ${formatCount(s.hits)} ${responses} ${optimizer.text} (transfer bytes, compression included).`;
}

/** The module's rewrite-time figure, named as such. */
function rewriteTimeSentence(summary: ModuleSummary, since: string): string {
  const saved = summary.bytesSaved;
  if (saved === null) return `No rewrite savings are reported ${since}.`;
  if (saved === 0) return `Nothing saved by rewriting ${since}.`;
  return `${formatBytes(saved)} saved by rewriting ${since}.`;
}

/** The share of requests the optimizer's cache answered, below which the tile says how to read it. */
export const LOW_SERVE_SHARE_PERCENT = 10;

/**
 * How to read a low share of serves from the optimizer's cache, once the
 * counters are past their warm-up; null when the share needs no comment or
 * is not known. Over all in-place requests a low share is ordinary (pages
 * are requests too, and the optimizer's cache answers CSS, JavaScript and
 * images); over CSS, JavaScript and image requests alone it is worth a look,
 * and Savings says why.
 */
export function serveShareJudgement(rate: OptimizedCopyHitRate | null, warming: boolean): string | null {
  if (rate === null || rate.percent === null || warming || rate.percent >= LOW_SERVE_SHARE_PERCENT) return null;
  return rate.mode === "all-in-place"
    ? "Normal when most requests are pages: the optimizer's cache answers CSS, JavaScript and images."
    : LOW_SERVE_SHARE;
}

/** The line under a low "Served optimized" share. */
export const LOW_SERVE_SHARE = "Low for CSS, JavaScript and images. Savings shows why.";

/**
 * Why the module's count of serves from the optimizer's cache is higher
 * than the optimizer's own (the verdict's): the module also counts its
 * answers to conditional requests, and serves whose saving is not known.
 */
export const SERVED_COUNTS_RELATION =
  'It also counts answers to conditional requests ("not modified"), so its count can be higher than the optimizer\'s.';

/** "Not included in Saved by the module.": the one line that keeps two savings figures apart. */
export function notIncludedIn(label: string): string {
  return `Not included in ${label}.`;
}

/** A delivered figure as its tile shows it: the share leads, then what was saved of what. */
export interface DeliveredTileText {
  value: string;
  context: string;
}

/**
 * The tile text of a delivered figure. The share leads ("96% smaller") and
 * the bytes follow ("21.5 MB of 22.4 MB"); while the counters are warming
 * up there is no share, only the bytes so far. `empty` is said while
 * nothing was sent.
 */
export function deliveredTileText(f: DeliveredFigure, warming: boolean, empty: string): DeliveredTileText {
  if (!f.counted) return { value: "—", context: empty };
  if (warming) return { value: formatSignedBytes(f.saved), context: `saved of ${formatBytes(f.original)} so far,` };
  if (f.direction === "larger") return { value: smallerText(f), context: `${formatBytes(-f.saved)} more than ${formatBytes(f.original)}` };
  return { value: smallerText(f), context: `${formatBytes(Math.max(0, f.saved))} of ${formatBytes(f.original)}` };
}

/** The share a delivered tile states, with its base and window; null when it states none. */
export function deliveredRatio(f: DeliveredFigure, window: string): Ratio | null {
  if (!f.counted || f.direction !== "smaller") return null;
  return ratioOf({ source: "module", window, data: f }, (d) => d.saved, (d) => d.original, "bytes of the originals");
}

/** The share the "Served optimized" tile states, with its base and window. */
export function servedRatio(rate: OptimizedCopyHitRate, window: string): Ratio {
  return ratioOf({ source: "module", window, data: rate }, (r) => r.served, (r) => r.total, servedOptimizedText(rate.mode).of);
}

/** "206 of 274 requests by their original URL": the base of the served share, printed because it can be narrow. */
export function servedBaseText(rate: OptimizedCopyHitRate): string {
  return `${formatCount(rate.served)} of ${formatCount(rate.total)} requests by their original URL`;
}

/** The colour of the strip's rule and dot: "neutral" has none. */
export type VerdictLevel = "ok" | "info" | "warning" | "error" | "neutral";

/**
 * The colour that repeats the verdict's word on the strip's rule and dot:
 * working is the ok colour, warming up and idle are information, unknown
 * has no colour. A finding that needs action gives its own colour (amber
 * for a warning, red for an error), also while the word stays "Working".
 */
export function verdictLevel(state: VerdictState, attention: "warning" | "error" | null = null): VerdictLevel {
  if (state === "unknown") return "neutral";
  if (attention !== null) return attention;
  if (state === "working") return "ok";
  return "info";
}

/**
 * The word that marks the findings count when a finding needs action
 * ("Error", "Warning"), with its level; null when none does.
 */
export function findingsMark(level: HealthSummary["level"], needAction: boolean): { level: "error" | "warning"; word: string } | null {
  if (!needAction) return null;
  if (level === "error") return { level: "error", word: "Error" };
  return level === "warning" ? { level: "warning", word: "Warning" } : null;
}

/** Where the documentation explains how to add the optimizer to a server. */
export const OPTIMIZER_SETUP_DOC = DOCS.optimizerSetup;

/** A table cell's figure on a clock younger than the warm-up: "96% so far"; a dash stays a dash. */
export function soFarText(figure: string): string {
  return figure === "—" ? figure : `${figure} so far`;
}

const HEADER_GREP = "grep -i -E 'x-mod-pagespeed|x-page-speed'";

/**
 * The first-run check: the module's own response header on this site's home
 * page, built from the console's origin (`location.origin`: scheme, host and
 * a non-default port; the console's own path is left out, so a console
 * mounted under a prefix still checks the site's root). An IPv6 literal
 * needs curl's -g, or its brackets are read as a URL pattern. An origin that
 * is not http(s) falls back to a generic host the reader fills in.
 */
export function responseHeaderCheck(origin: string): string {
  const site = /^https?:\/\/[^/'\s]+$/i.test(origin) ? origin : "http://example.com";
  const flags = site.includes("[") ? "-gsI" : "-sI";
  return `curl ${flags} '${site}/' | ${HEADER_GREP}`;
}

/** One line of the first-run checklist: what it checks, its state, and a short detail. */
export interface SetupCheck {
  id: "module" | "rewriting" | "traffic" | "admin" | "optimizer";
  label: string;
  /** done: in place; todo: not yet; warn: needs a look; unknown: not readable here; optional: not needed. */
  state: "done" | "todo" | "warn" | "unknown" | "optional";
  detail: string;
}

/** The words a screen reader hears for a line's mark, and the mark drawn. */
export const SETUP_MARK: Record<SetupCheck["state"], { word: string; glyph: string }> = {
  done: { word: "Done", glyph: "\u2713" },
  todo: { word: "Not yet", glyph: "\u25cb" },
  warn: { word: "Check", glyph: "!" },
  unknown: { word: "Not known", glyph: "?" },
  optional: { word: "Optional", glyph: "\u2013" },
};

export interface SetupInput {
  /** The configuration's state word ("on", "off", "unplugged", "standby"), null when not read. */
  rewriting: string | null;
  /** Requests were counted in this console's scope. */
  traffic: boolean;
  /** The admin-exposed finding is up. */
  adminExposed: boolean;
  /** The console is public by configuration. */
  adminPublic: boolean;
  /** The message log the admin rule reads is off or not readable. */
  logUnreadable: boolean;
  optimizer: DaemonAvailability | null;
}

/**
 * The first-run checklist, from data the Overview already read: the
 * statistics (the module answered, so it is loaded; traffic), the
 * configuration's state line, the admin-exposed rule, and the optimizer's
 * availability.
 */
export function setupChecklist(input: SetupInput): SetupCheck[] {
  const rewriting: SetupCheck =
    input.rewriting === null
      ? { id: "rewriting", label: "Rewriting on", state: "unknown", detail: "The configuration was not read." }
      : input.rewriting === "on"
        ? { id: "rewriting", label: "Rewriting on", state: "done", detail: "The configuration turns rewriting on." }
        : { id: "rewriting", label: "Rewriting on", state: "warn", detail: `The configuration sets rewriting ${input.rewriting}.` };
  const admin: SetupCheck = input.adminExposed
    ? { id: "admin", label: "Admin access restricted", state: "warn", detail: "An admin page was requested from another address." }
    : input.adminPublic
      ? { id: "admin", label: "Admin access: public by configuration", state: "warn", detail: "Check that this is intended." }
      : input.logUnreadable
        ? { id: "admin", label: "Admin access restricted", state: "unknown", detail: "The message log this check reads is not readable." }
        : // No log line is no proof: the check only sees requests that reached an admin page.
          { id: "admin", label: "Admin access restricted", state: "unknown", detail: "No admin request from another address in the log so far." };
  let optimizer: SetupCheck;
  switch (input.optimizer) {
    case "not-configured":
      optimizer = { id: "optimizer", label: "Optimizer: not configured (optional)", state: "optional", detail: "The module works without it." };
      break;
    case "ok":
      optimizer = { id: "optimizer", label: "Optimizer", state: "done", detail: "Answering." };
      break;
    case "unreachable":
      optimizer = { id: "optimizer", label: "Optimizer", state: "warn", detail: "Configured, but not answering." };
      break;
    case "unsupported":
      optimizer = { id: "optimizer", label: "Optimizer", state: "warn", detail: "Older than this console supports." };
      break;
    default:
      optimizer = { id: "optimizer", label: "Optimizer", state: "unknown", detail: "Its state is not known yet." };
  }
  return [
    { id: "module", label: "Module loaded", state: "done", detail: "This console is answered by the module." },
    rewriting,
    input.traffic
      ? { id: "traffic", label: "Traffic seen", state: "done", detail: "Requests were counted." }
      : { id: "traffic", label: "Traffic seen", state: "todo", detail: "No request counted yet." },
    admin,
    optimizer,
  ];
}

/** The Overview's one line on the HTML cache, under the tiles: its name (the link to its page) and the rest. */
export interface HtmlCacheLine {
  name: string;
  text: string;
  /** The same figure as a tile: the share of HTML pages served from the cache, or their count. */
  tile: { value: string; context: string; base?: string };
}

/**
 * The optimizer's cache's delivered figure is minor beside the module's: it
 * saved less than 1% of what the module's own responses saved, or reads
 * "under 1% smaller" itself. The Overview then leaves it to Savings instead of
 * a tile and a clause of the headline. A larger-than-original figure is never
 * minor: it is a problem to show.
 */
export function minorCacheFigure(cache: DeliveredFigure, module: DeliveredFigure | null): boolean {
  if (cache.saved < 0) return false;
  if (module !== null && module.counted && module.saved > 0 && cache.saved < module.saved * 0.01) return true;
  return module !== null && module.counted && cache.percent !== null && cache.percent < 1;
}

export interface HtmlCacheLineInput {
  vars: Record<string, unknown>;
  /** The configured DaemonHtmlCache mode; null when unread or unknown. */
  mode: HtmlCacheMode;
  wholeServer: boolean;
  /** The module's time base in words ("since the web server started 6 h ago"). */
  since: string;
  /** The optimizer as the Cache Summary reads it; null while not known yet. */
  optimizer: OptimizerState | null;
  /** The HTML cache breaker: its view when tripped, "armed" when not, null on a failed read, undefined when unread. */
  breaker?: HtmlCacheBreakerView | "armed" | null;
}

/** The Overview's optimizer availability, as the Cache Summary names it; null while not known yet. */
export function optimizerStateOf(availability: DaemonAvailability | null): OptimizerState | null {
  if (availability === null) return null;
  if (availability === "ok") return "in-use";
  return availability === "not-configured" ? "none" : "not-usable";
}

/**
 * The HTML cache in one line, from the figures the Cache Summary's row
 * uses (cache-answered.ts), so the two always agree. Shown only where the
 * HTML cache is set to serve (on the whole-server console: some host
 * served from it) and at least MIN_PAGES_FOR_RATE HTML pages were
 * answered, and never where the Summary's row says a state in place of a
 * figure (stopped by its breaker, optimizer not connected, set to serve but
 * nothing served). With the agent-class counters off there is no base, and
 * the line gives the pages served, again from MIN_PAGES_FOR_RATE on; so it
 * does when more pages were served than the base counts. The hit rate
 * clause comes from the lookup counters and is left out while they are all
 * zero.
 */
export function htmlCacheLine(input: HtmlCacheLineInput): HtmlCacheLine | null {
  if (input.optimizer === null) return null;
  const breaker = input.breaker;
  const row = htmlRow({
    vars: input.vars,
    optimizer: input.optimizer,
    mode: input.mode,
    wholeServer: input.wholeServer,
    breakerLeaf: breaker !== undefined && breaker !== null,
    breakerTrippedAtMs: typeof breaker === "object" && breaker !== null ? breaker.sinceMs : undefined,
  });
  // The row is a figure only where the HTML cache is set to serve (or, on the whole-server console, some host served).
  if (row.kind !== "rate" && row.kind !== "count") return null;
  const a = htmlCacheAnswered(input.vars);
  const lookups =
    a.lookups === null
      ? ""
      : `; ${TERMS.htmlCacheHitRate} ${formatShare(a.lookups.percent)} of ${formatCount(a.lookups.total)} pages looked up`;
  if (a.base === 0 || a.overBase) {
    if (a.served < MIN_PAGES_FOR_RATE) return null;
    return {
      name: SUMMARY_TEXT.htmlName,
      text: `${formatCount(a.served)} pages served from the cache ${input.since}${lookups}.`,
      tile: { value: formatCount(a.served), context: `pages served from the cache ${input.since}` },
    };
  }
  if (a.base < MIN_PAGES_FOR_RATE) return null;
  return {
    name: SUMMARY_TEXT.htmlName,
    text:
      `${formatShare(a.percent)} of ${TERMS.htmlPagesAnswered} were served from the cache ` +
      `(${formatCount(a.served)} of ${formatCount(a.base)} ${input.since})${lookups}.`,
    // On a tile the share and its base are two short lines, not one long clause.
    tile: {
      value: formatShare(a.percent),
      context: "of HTML pages served from the cache",
      base: `${formatCount(a.served)} of ${formatCount(a.base)} pages answered ${input.since}`,
    },
  };
}

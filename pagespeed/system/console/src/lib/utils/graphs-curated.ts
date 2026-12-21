// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Graphs view's key graphs: the ones that answer "is it working?" at a
 * glance, from figures the page already reads (the module's statistics,
 * the optimizer's statistics, the statistics log). One sample per poll goes
 * into the live store's "curated" group; the module's series are also
 * rebuilt from the statistics log, so they have history. Both endpoints
 * are untrusted: a figure that is absent or not a number is a gap (null),
 * never a zero. One exception, stated where it applies: a series the log
 * cannot have carried (the originals counter is new) reads as zero, because
 * its absence dates the log, not the datum.
 */

import { num } from "$lib/alerts";
import { TERMS, UNUSABLE_RESOURCES } from "$lib/data/terms";
import type { DaemonStatsResponse } from "$lib/api/types";
import { latestIndex, toRatesPerSecond, type Sample } from "./graph-series";
import { MIN_AVERAGE_COVERAGE, valuedCoverage } from "./chart-summary";
import type { GraphsView } from "./graphs-view";
import { parseHash } from "./hash-route";
import { hostRow, hostSavingsView } from "./host-savings";
import { LIVE_SERIES_CAPACITY, type LiveSeriesView } from "./live-series";
import { mergeSeries, outsideLiveRuns, sliceSince } from "./merge-series";
import { DELIVERED_FAMILIES } from "./delivered";
import { restartTimes } from "./graph-range";
import { MIN_PAGES_FOR_RATE } from "./cache-answered";
import { daemonSavedRaw, MODULE_SAVINGS_FAMILIES, optimizedCopyHitRate } from "./savings";

export const CURATED_GROUP = "curated";
export const CURATED_SERIES = [
  "requests",
  "delivered_original",
  "delivered_sent",
  "optimizer_saved",
  "hit_served",
  "hit_total",
  "http_hits",
  "http_total",
  "shm_hits",
  "shm_total",
  "fetch_failures",
  "queue",
] as const;
export type CuratedSeries = (typeof CURATED_SERIES)[number];

export type CuratedUnit = "per-second" | "bytes-per-second" | "percent" | "count";

export interface CuratedChartSpec {
  id: string;
  title: string;
  unit: CuratedUnit;
  source: "module" | "optimizer";
  /** Counted in the whole server's statistics only: a per-host console leaves the graph out. */
  globalOnly?: boolean;
}

// The module's own delivered bytes (sizes sent against the originals, counted
// on every response), not the rewrite-time count: a figure per response sent
// belongs beside the optimizer's, which is counted per response too.
export const CURATED_CHARTS: readonly CuratedChartSpec[] = [
  { id: "requests", title: "Lookups in the optimizer's cache", unit: "per-second", source: "module" },
  { id: "module_delivered", title: TERMS.savedByModule, unit: "bytes-per-second", source: "module" },
  { id: "optimizer_saved", title: TERMS.countedByOptimizer, unit: "bytes-per-second", source: "optimizer" },
  { id: "hit_rate", title: TERMS.servedOptimized, unit: "percent", source: "module" },
  { id: "http_fresh", title: TERMS.rewrittenFilesFoundFresh, unit: "percent", source: "module" },
  { id: "shm_found", title: TERMS.rewriteCacheShmFound, unit: "percent", source: "module", globalOnly: true },
  { id: "fetch_failures", title: UNUSABLE_RESOURCES, unit: "per-second", source: "module" },
  { id: "queue", title: "Optimizer jobs in progress", unit: "count", source: "optimizer" },
];

export interface CuratedChart extends CuratedChartSpec {
  timestamps: number[];
  series: Sample[];
  hasData: boolean;
  /** Samples in the range: the times every counter the graph reads has a value (not the plotted values). */
  samples: number;
  /** A share whose newest interval really had no requests (both counters read, neither moved). */
  noRequests: boolean;
  /** The figure over the whole drawn range (summed deltas, never a mean of the intervals); null when none. */
  average: number | null;
  /** Seconds the newest plotted interval spans (a live poll is seconds, a logged sample minutes); null when none. */
  latestSpanS: number | null;
  /** A share's newest interval: the requests or lookups it counted (the total's rise); null for other graphs or no value. */
  latestBase: number | null;
  /**
   * Web server restarts in the range, from this graph's own counters and the
   * current process's start (epoch seconds). The interval holding each one is
   * a gap in `series` and is left out of `average`. None on the optimizer's
   * graphs: the web server's restarts are not theirs.
   */
  markers: number[];
  /**
   * A share's intervals drawn as gaps because, even joined with the hour
   * before them, they counted fewer than MIN_SHARE_BASE requests or lookups
   * (pooledPercent); 0 for other graphs.
   */
  thinIntervals: number;
}

/** A share over fewer requests or lookups than this in an interval is not shown or drawn: it swings between 0 and 100%. */
export const MIN_SHARE_BASE = MIN_PAGES_FOR_RATE;

/** True when the newest interval had no requests: both samples read, the total unchanged. A reset or a missing sample is not that. */
export function lastIntervalIdle(served: readonly Sample[], total: readonly Sample[]): boolean {
  const n = Math.min(served.length, total.length);
  if (n < 2) return false;
  const [s0, s1, t0, t1] = [served[n - 2], served[n - 1], total[n - 2], total[n - 1]];
  if (s0 === null || s1 === null || t0 === null || t1 === null) return false;
  return t1 === t0 && s1 === s0;
}

export interface CuratedHistory {
  /** Epoch seconds. */
  timestamps: number[];
  series: Record<CuratedSeries, Sample[]>;
}

const CLASS_FALLTHROUGHS = ["ipro_daemon_fallthrough_css", "ipro_daemon_fallthrough_js", "ipro_daemon_fallthrough_image"] as const;

/**
 * The per-type serves the live "served optimized" share reads (inPlaceCounts):
 * optimized copies and stored originals of CSS, JavaScript and images. A log
 * sample that carries them all is counted exactly as the live figure is.
 */
const CLASS_SERVES = [
  "ipro_daemon_served_css",
  "ipro_daemon_served_js",
  "ipro_daemon_served_image",
  "ipro_daemon_served_original_css",
  "ipro_daemon_served_original_js",
  "ipro_daemon_served_original_image",
] as const;

/** Every counter inPlaceCounts reads, for one logged sample. */
const IN_PLACE_COUNTERS = ["ipro_daemon_served", "ipro_daemon_served_original", "ipro_daemon_fallthrough", ...CLASS_FALLTHROUGHS, ...CLASS_SERVES];

/** The module's delivered sizes: CSS, JavaScript and images this server optimized itself. */
const MODULE_DELIVERED = DELIVERED_FAMILIES.find((f) => f.key === "module")?.types ?? [];

/** The cache counters behind the two cache share graphs: found over looked up. */
const CACHE_PAIRS = [
  { hit: "http_hits", total: "http_total", hits: "cache_hits", misses: "cache_misses" },
  { hit: "shm_hits", total: "shm_total", hits: "shm_cache_hits", misses: "shm_cache_misses" },
] as const;

/**
 * Every counter curatedFromLog reads, asked of the statistics log by name.
 * The log's default reply is a fixed set of graph counters that leaves out
 * some of the savings families (JavaScript and CSS), so a history read
 * without these names would plot images only and the first live sample
 * (every family) as a jump.
 */
// The module answers at most 64 names (kMaxGraphVarTitles in admin_site.h);
// this list plus the pinned counters (at most 24) stays well under that.
export const CURATED_LOG_VARIABLES: readonly string[] = [
  "ipro_daemon_served",
  "ipro_daemon_served_original",
  "ipro_daemon_fallthrough",
  ...CLASS_FALLTHROUGHS,
  ...CLASS_SERVES,
  "num_resource_fetch_failures",
  ...MODULE_DELIVERED.flatMap((t) => [t.original, t.optimized]),
  ...CACHE_PAIRS.flatMap((p) => [p.hits, p.misses]),
];

/**
 * For the Savings page's history: the module's bytes saved at rewrite time
 * at one logged sample, the sum of
 * every family, or a gap when the log lacks any of them there. The live
 * sample (moduleSavedRaw) always sums every family, so a history summed
 * over fewer families would sit far below it and the step between the two
 * would plot as a burst of savings that never happened.
 */
export function moduleSavedAt(at: (name: string) => number | null, liveFamilies?: ReadonlySet<string>): number | null {
  let total = 0;
  for (const f of MODULE_SAVINGS_FAMILIES) {
    const x = at(f.savedCounter);
    if (f.optional) {
      // A family only newer modules count: part of the sum exactly when
      // the live sample has it. Then a log sample without it is a gap
      // (right after an upgrade the history is live-only until the log
      // fills); a module without it leaves it out on both sides. Without a
      // live sample yet, the log's own value is used where it has one.
      const inLive = liveFamilies === undefined ? x !== null : liveFamilies.has(f.savedCounter);
      if (!inLive) continue;
    }
    // Every family the live sample sums: the statistics log records a
    // fixed list of counters, so a family the live sample has and the log
    // lacks would otherwise step the history up to the live figure.
    if (x === null) return null;
    total += Math.max(0, x);
  }
  return total;
}

/** The savings families a live statistics sample reports (by saved counter), for moduleSavedAt. */
export function liveSavingsFamilies(vars: Record<string, unknown> | null): Set<string> | undefined {
  if (vars === null) return undefined;
  return new Set(MODULE_SAVINGS_FAMILIES.map((f) => f.savedCounter).filter((name) => typeof vars[name] === "number"));
}

function blankSeries(length: number): Record<CuratedSeries, Sample[]> {
  const out = {} as Record<CuratedSeries, Sample[]>;
  for (const name of CURATED_SERIES) out[name] = new Array<Sample>(length).fill(null);
  return out;
}

/**
 * One poll's raw values, in CURATED_SERIES order. `host`: the optimizer's
 * savings for that host only (the host lens, or a per-vhost console's own
 * host), compared exactly; null: the whole server.
 */
export function curatedSample(
  vars: Record<string, unknown> | null,
  daemon: DaemonStatsResponse | null,
  host: string | null,
): Array<number | null> {
  const v = (name: string): number | null => {
    if (vars === null) return null;
    const x = num(vars, name);
    return x === undefined ? null : x;
  };
  const served = v("ipro_daemon_served");
  // Stored-original serves are in-place requests too, and since the counter
  // split they are no longer inside `served`.  The series is new: a module
  // that predates it reports nothing, which reads as zero (the same rule
  // the log history applies), not as a gap.
  const servedOriginal = v("ipro_daemon_served_original") ?? 0;
  const fallthrough = v("ipro_daemon_fallthrough");
  const requests =
    served !== null && fallthrough !== null ? served + servedOriginal + fallthrough : null;
  // A sum is a gap when any of its counters is missing, never a partial sum.
  const sum = (names: readonly string[]): number | null => {
    let total = 0;
    for (const name of names) {
      const x = v(name);
      if (x === null) return null;
      total += x;
    }
    return total;
  };
  const hit = vars !== null && served !== null && fallthrough !== null ? optimizedCopyHitRate(vars) : null;
  let optimizerSaved: number | null = null;
  if (daemon !== null) {
    if (host !== null) {
      const row = hostRow(hostSavingsView(daemon.serve_savings_by_host), host);
      optimizerSaved = row === null ? null : row.original - row.served;
    } else {
      optimizerSaved = daemonSavedRaw(daemon.serve_savings);
    }
  }
  const queue = daemon === null ? null : (num(daemon, "thread_pool.inflight") ?? null);
  const cache = CACHE_PAIRS.flatMap((p) => [v(p.hits), sum([p.hits, p.misses])]);
  return [
    requests,
    sum(MODULE_DELIVERED.map((t) => t.original)),
    sum(MODULE_DELIVERED.map((t) => t.optimized)),
    optimizerSaved,
    hit === null ? null : hit.served,
    hit === null ? null : hit.total,
    ...cache,
    v("num_resource_fetch_failures"),
    queue,
  ];
}

/** The share served in each interval, in percent; a reset (a decrease) or an interval without requests is a gap. */
export function intervalPercent(served: readonly Sample[], total: readonly Sample[]): Sample[] {
  const n = Math.min(served.length, total.length);
  const out: Sample[] = new Array(n).fill(null);
  for (let i = 1; i < n; i++) {
    const s0 = served[i - 1];
    const s1 = served[i];
    const t0 = total[i - 1];
    const t1 = total[i];
    if (s0 === null || s1 === null || t0 === null || t1 === null) continue;
    const ds = s1 - s0;
    const dt = t1 - t0;
    if (ds < 0 || dt <= 0) continue;
    out[i] = Math.min(100, Math.max(0, (ds / dt) * 100));
  }
  return out;
}

/**
 * The ratio of summed deltas over a range: the rise of `num` over the rise
 * of `den`, each summed over the intervals where every given counter rose or
 * stayed (an interval with a reset, a decrease, or a gap is left out on both
 * sides, and so is every interval in `skip`, by the index of its newer
 * sample). `sub` is taken off the numerator's rise (sent from original).
 * This is "all hits over all lookups", never the mean of the per-interval
 * figures, so a quiet interval weighs as little as it counted. Null when
 * the denominator did not rise.
 */
export function ratioOfSummedDeltas(
  num: readonly Sample[],
  den: readonly Sample[],
  sub: readonly Sample[] | null = null,
  skip: ReadonlySet<number> = new Set(),
): number | null {
  let top = 0;
  let bottom = 0;
  const n = Math.min(num.length, den.length, sub === null ? Infinity : sub.length);
  for (let i = 1; i < n; i++) {
    if (skip.has(i)) continue;
    const parts = [num, den, ...(sub === null ? [] : [sub])].map((s) => [s[i - 1], s[i]] as const);
    if (parts.some(([a, b]) => a === null || b === null || !Number.isFinite(a) || !Number.isFinite(b) || b < a)) continue;
    const d = parts.map(([a, b]) => (b as number) - (a as number));
    top += d[0] - (sub === null ? 0 : d[2]);
    bottom += d[1];
  }
  return bottom > 0 ? top / bottom : null;
}

/** How far back a share's point may join earlier intervals to reach MIN_SHARE_BASE (seconds). */
export const SHARE_POOL_MAX_S = 3600;

/**
 * A share per interval, in percent, over at least `minBase` requests or
 * lookups: an interval that counted fewer is joined with the intervals
 * before it (never across a reset, a missing sample or a `skip` interval,
 * and reaching back at most `maxSpanS`) until together they do. A point that
 * cannot reach `minBase` is a gap: a share of a handful swings between 0
 * and 100%. An interval with no requests at all is a gap too.
 */
export function pooledPercent(
  timestamps: readonly number[],
  served: readonly Sample[],
  total: readonly Sample[],
  minBase: number,
  skip: ReadonlySet<number> = new Set(),
  maxSpanS = SHARE_POOL_MAX_S,
): Sample[] {
  const n = Math.min(timestamps.length, served.length, total.length);
  const out: Sample[] = new Array(n).fill(null);
  const delta = (i: number): [number, number] | null => {
    const [s0, s1, t0, t1] = [served[i - 1], served[i], total[i - 1], total[i]];
    if (s0 === null || s1 === null || t0 === null || t1 === null || skip.has(i)) return null;
    const ds = s1 - s0;
    const dt = t1 - t0;
    return ds < 0 || dt < 0 ? null : [ds, dt];
  };
  for (let i = 1; i < n; i++) {
    const own = delta(i);
    if (own === null || own[1] === 0) continue;
    let [hit, base] = own;
    for (let j = i - 1; base < minBase && j >= 1 && timestamps[i] - timestamps[j - 1] <= maxSpanS; j--) {
      const d = delta(j);
      if (d === null) break;
      hit += d[0];
      base += d[1];
    }
    if (base >= minBase) out[i] = Math.min(100, Math.max(0, (hit / base) * 100));
  }
  return out;
}

/** The byte rate saved per interval: originals' rise minus sent bytes' rise, per second; a reset in either is a gap. */
export function savedRatePerSecond(timestamps: readonly number[], original: readonly Sample[], sent: readonly Sample[]): Sample[] {
  const n = Math.min(timestamps.length, original.length, sent.length);
  const out: Sample[] = new Array(n).fill(null);
  for (let i = 1; i < n; i++) {
    const [o0, o1, s0, s1] = [original[i - 1], original[i], sent[i - 1], sent[i]];
    const dt = timestamps[i] - timestamps[i - 1];
    if (o0 === null || o1 === null || s0 === null || s1 === null || dt <= 0 || o1 < o0 || s1 < s0) continue;
    out[i] = (o1 - o0 - (s1 - s0)) / dt;
  }
  return out;
}

/** The raw series each key graph reads: its restarts, its samples and its idle intervals come from these alone. */
const CHART_SOURCES: Readonly<Record<string, readonly CuratedSeries[]>> = {
  requests: ["requests"],
  module_delivered: ["delivered_original", "delivered_sent"],
  optimizer_saved: ["optimizer_saved"],
  hit_rate: ["hit_served", "hit_total"],
  http_fresh: ["http_hits", "http_total"],
  shm_found: ["shm_hits", "shm_total"],
  fetch_failures: ["fetch_failures"],
  queue: ["queue"],
};

/** The intervals (by the index of their newer sample) that hold a restart at each of `markers`. */
export function restartIntervals(timestamps: readonly number[], markers: readonly number[]): Set<number> {
  const out = new Set<number>();
  for (const t of markers) {
    const i = timestamps.findIndex((ts) => ts >= t);
    if (i >= 1) out.add(i);
  }
  return out;
}

/**
 * The key graphs from raw series sharing `timestamps` (epoch seconds), in
 * CURATED_CHARTS order. `processStartSec`: when the web server process that
 * answered the newest statistics read started, for the module's graphs.
 */
export function curatedCharts(
  timestamps: readonly number[],
  raw: Record<CuratedSeries, Sample[]>,
  processStartSec: number | null = null,
): CuratedChart[] {
  const ts = [...timestamps];
  return CURATED_CHARTS.map((spec) => {
    const sources = CHART_SOURCES[spec.id].map((name) => raw[name]);
    // A restart of the web server breaks the module's lines: where one of
    // this graph's own counters went down, and where the current process
    // started. The interval holding it is no value, here and in the average.
    const markers = spec.source === "module" ? restartTimes(ts, sources, processStartSec) : [];
    const skip = restartIntervals(ts, markers);
    // A point is drawn only over at least MIN_SHARE_BASE requests or lookups
    // (pooledPercent); the average sums every interval.
    const share = (hit: readonly Sample[], total: readonly Sample[]) => {
      const r = ratioOfSummedDeltas(hit, total, null, skip);
      return { series: pooledPercent(ts, hit, total, MIN_SHARE_BASE, skip), average: r === null ? null : Math.min(100, Math.max(0, r * 100)) };
    };
    const rate = (series: readonly Sample[]) => ({ series: toRatesPerSecond(ts, series), average: ratioOfSummedDeltas(series, ts, null, skip) });
    let plotted: { series: Sample[]; average: number | null };
    switch (spec.id) {
      case "module_delivered":
        plotted = {
          series: savedRatePerSecond(ts, raw.delivered_original, raw.delivered_sent),
          average: ratioOfSummedDeltas(raw.delivered_original, ts, raw.delivered_sent, skip),
        };
        break;
      case "queue":
        plotted = { series: raw.queue.slice(), average: null };
        break;
      default:
        plotted = spec.unit === "percent" ? share(sources[0], sources[1]) : rate(sources[0]);
    }
    const series = plotted.series.map((v, i) => (skip.has(i) ? null : v));
    // A rate's "latest" is its newest value; a share's is its final interval,
    // value or not (the page shows "no requests" for an idle one), so its span
    // and its base are the final interval's too, when both its counters were
    // read at both ends.
    const final = ts.length - 1;
    const finalRead = final > 0 && sources.every((src) => src[final] != null && src[final - 1] != null);
    const newest = spec.unit === "percent" ? (finalRead ? final : -1) : latestIndex(series);
    const latestSpanS = newest > 0 ? ts[newest] - ts[newest - 1] : null;
    const total = sources[1];
    const latestBase =
      spec.unit === "percent" && newest > 0 && total[newest] !== null && total[newest - 1] !== null
        ? (total[newest] as number) - (total[newest - 1] as number)
        : null;
    let thinIntervals = 0;
    if (spec.unit === "percent") {
      const whole = intervalPercent(sources[0], sources[1]);
      for (let i = 0; i < series.length; i++) if (!skip.has(i) && series[i] === null && whole[i] !== null) thinIntervals++;
    }
    let samples = 0;
    for (let i = 0; i < ts.length; i++) if (sources.every((s) => s[i] !== null && s[i] !== undefined && Number.isFinite(s[i]))) samples++;
    return {
      ...spec,
      timestamps: [...timestamps],
      series,
      hasData: series.some((x) => x !== null && Number.isFinite(x)),
      samples,
      noRequests: spec.unit === "percent" && lastIntervalIdle(sources[0], sources[1]),
      // A rate over a small part of the range is not the range's average (a few live seconds on a long chart).
      average: spec.unit !== "percent" && valuedCoverage(ts, series) < MIN_AVERAGE_COVERAGE ? null : plotted.average,
      latestSpanS,
      latestBase,
      markers,
      thinIntervals,
    };
  });
}

/** The module's curated series rebuilt from the statistics log (the optimizer's are live only). */
export function curatedFromLog(view: GraphsView | null): CuratedHistory {
  if (view === null || view.kind !== "data") return { timestamps: [], series: blankSeries(0) };
  const timestamps = view.timestamps.map((t) => t / 1000);
  const byName = new Map(view.graphs.map((g) => [g.name, g.data]));
  const at = (name: string, i: number): number | null => {
    const x = byName.get(name)?.[i] ?? null;
    return x === null || !Number.isFinite(x) ? null : x;
  };
  const sum = (names: readonly string[], i: number): number | null => {
    let total = 0;
    for (const name of names) {
      const x = at(name, i);
      if (x === null) return null;
      total += x;
    }
    return total;
  };
  const series = blankSeries(timestamps.length);
  for (let i = 0; i < timestamps.length; i++) {
    const served = at("ipro_daemon_served", i);
    // Originals are answered in-place requests, and since the counter split
    // they are no longer inside served.  Their series is new: a log written
    // before the upgrade cannot carry it, so it reads as zero, never as the
    // gap a plain sum() would turn into (that would blank the whole
    // history, outage included).
    const originals = at("ipro_daemon_served_original", i) ?? 0;
    const withOriginals = (x: number | null): number | null => (x === null ? null : x + originals);
    const all = sum(["ipro_daemon_served", "ipro_daemon_fallthrough"], i);
    series.requests[i] = withOriginals(all);
    // A type the log does not carry at this sample is a gap, never zero.
    series.delivered_original[i] = sum(MODULE_DELIVERED.map((t) => t.original), i);
    series.delivered_sent[i] = sum(MODULE_DELIVERED.map((t) => t.optimized), i);
    for (const p of CACHE_PAIRS) {
      series[p.hit][i] = at(p.hits, i);
      series[p.total][i] = sum([p.hits, p.misses], i);
    }
    const classes = sum(CLASS_FALLTHROUGHS, i);
    if (served === null || (classes === null && all === null)) {
      series.hit_served[i] = served;
      series.hit_total[i] = null;
    } else {
      // The live figure's own arithmetic (optimizedCopyHitRate), on the
      // counters this sample carries: the per-type serves where the log has
      // them all, else every serve, as the live figure does on such a module.
      const sample: Record<string, number> = {};
      for (const name of IN_PLACE_COUNTERS) {
        const x = at(name, i);
        if (x !== null) sample[name] = x;
      }
      const hit = optimizedCopyHitRate(sample);
      series.hit_served[i] = hit.served;
      series.hit_total[i] = hit.total;
    }
    series.fetch_failures[i] = at("num_resource_fetch_failures", i);
  }
  return { timestamps, series };
}

/** The log's history and the live tail on one time axis, from `sinceSec` on; a live sample wins a tie. */
export function mergeCurated(
  log: CuratedHistory,
  live: LiveSeriesView | null,
  sinceSec: number,
): { timestamps: number[]; raw: Record<CuratedSeries, Sample[]> } {
  const raw = blankSeries(0);
  let timestamps: number[] = [];
  // The log outside the live tail's runs: inside one a log sample would be a hole in the optimizer's live-only series.
  const liveTimes = live === null ? [] : live.timestamps;
  CURATED_SERIES.forEach((name, k) => {
    const held = outsideLiveRuns(log.timestamps, log.series[name], liveTimes);
    const fromLog = sliceSince(held.timestamps, held.values, sinceSec);
    const fromLive = live === null ? { timestamps: [], values: [] } : sliceSince(live.timestamps, live.series[k] ?? [], sinceSec);
    const merged = mergeSeries(fromLog.timestamps, fromLog.values, fromLive.timestamps, fromLive.values);
    raw[name] = merged.values;
    timestamps = merged.timestamps;
  });
  return { timestamps, raw };
}

/**
 * The focus host each live optimizer savings sample was recorded under (the
 * lens host, a per-vhost console's own host, or null for the whole server),
 * by sample time in seconds. Each sample is cumulative for its own focus
 * host, so samples of different hosts never belong on one series.
 */
export class CuratedFocus {
  private readonly at = new Map<number, string | null>();

  constructor(private readonly capacity = LIVE_SERIES_CAPACITY) {}

  record(atSec: number, host: string | null): void {
    this.at.delete(atSec);
    this.at.set(atSec, host);
    // Oldest first out, as the live ring buffer drops its samples.
    for (const key of this.at.keys()) {
      if (this.at.size <= this.capacity) break;
      this.at.delete(key);
    }
  }

  /** The focus host recorded at `atSec`; undefined when none was. */
  hostAt(atSec: number): string | null | undefined {
    return this.at.get(atSec);
  }
}

/** The page's record, kept with the live store, which also outlives a visit. */
export const curatedFocus = new CuratedFocus();

/**
 * `raw` with every optimizer savings sample not recorded under `host`
 * (null: the whole server) turned into a gap: the chart shows only that
 * host's history, and no rate is ever taken across a change of focus host.
 */
export function keepFocus(
  timestamps: readonly number[],
  raw: Record<CuratedSeries, Sample[]>,
  focus: CuratedFocus,
  host: string | null,
): Record<CuratedSeries, Sample[]> {
  const optimizerSaved = raw.optimizer_saved.map((v, i) => (i < timestamps.length && focus.hostAt(timestamps[i]) === host ? v : null));
  return { ...raw, optimizer_saved: optimizerSaved };
}

const COUNTER_NAME = /^[A-Za-z0-9_.:-]{1,128}$/;
const MAX_PINNED = 24;

/** The counters= parameter: "all" (every counter), or a list of counter names to show next to the default charts. */
export function parseCountersParam(value: string | null): { all: boolean; pinned: string[] } {
  if (value === "all") return { all: true, pinned: [] };
  const pinned: string[] = [];
  for (const name of (value ?? "").split(",")) {
    if (COUNTER_NAME.test(name) && !pinned.includes(name)) pinned.push(name);
    if (pinned.length === MAX_PINNED) break;
  }
  return { all: false, pinned };
}

/** `hash` with counters= set to the pinned list (removed when empty); other parameters kept. */
export function countersHref(pinned: readonly string[], hash: string): string {
  const { path, params } = parseHash(hash);
  const next = new URLSearchParams(params);
  if (pinned.length === 0) next.delete("counters");
  else next.set("counters", pinned.join(","));
  const query = next.toString();
  return query === "" ? path : `${path}?${query}`;
}

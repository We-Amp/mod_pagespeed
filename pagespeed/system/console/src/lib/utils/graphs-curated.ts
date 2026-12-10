// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Graphs view's default charts: six that answer "is it working?" at a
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
import { toRatesPerSecond, type Sample } from "./graph-series";
import type { GraphsView } from "./graphs-view";
import { parseHash } from "./hash-route";
import { hostRow, hostSavingsView } from "./host-savings";
import { LIVE_SERIES_CAPACITY, type LiveSeriesView } from "./live-series";
import { mergeSeries, outsideLiveRuns, sliceSince } from "./merge-series";
import { daemonSavedRaw, moduleSavedRaw, MODULE_SAVINGS_FAMILIES, optimizedCopyHitRate } from "./savings";

export const CURATED_GROUP = "curated";
export const CURATED_SERIES = [
  "requests",
  "module_saved",
  "optimizer_saved",
  "hit_served",
  "hit_total",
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
}

export const CURATED_CHARTS: readonly CuratedChartSpec[] = [
  { id: "requests", title: "Requests checked against the optimizer's cache", unit: "per-second", source: "module" },
  { id: "module_saved", title: TERMS.savedByRewriting, unit: "bytes-per-second", source: "module" },
  { id: "optimizer_saved", title: TERMS.savedByOptimizerCache, unit: "bytes-per-second", source: "optimizer" },
  { id: "hit_rate", title: TERMS.servedOptimized, unit: "percent", source: "module" },
  { id: "fetch_failures", title: UNUSABLE_RESOURCES, unit: "per-second", source: "module" },
  { id: "queue", title: "Optimizer jobs in progress", unit: "count", source: "optimizer" },
];

export interface CuratedChart extends CuratedChartSpec {
  timestamps: number[];
  series: Sample[];
  hasData: boolean;
  /** A share chart whose newest interval really had no requests (both counters read, neither moved). */
  noRequests: boolean;
}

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
  "num_resource_fetch_failures",
  ...MODULE_SAVINGS_FAMILIES.map((f) => f.savedCounter),
];

/**
 * The module's bytes saved at rewrite time at one logged sample: the sum of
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
  const moduleSaved = vars === null ? null : moduleSavedRaw(vars);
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
  return [
    requests,
    moduleSaved,
    optimizerSaved,
    hit === null ? null : hit.served,
    hit === null ? null : hit.total,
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

/** The six charts from raw series sharing `timestamps` (epoch seconds), in CURATED_CHARTS order. */
export function curatedCharts(timestamps: readonly number[], raw: Record<CuratedSeries, Sample[]>): CuratedChart[] {
  const plotted: Record<string, Sample[]> = {
    requests: toRatesPerSecond(timestamps, raw.requests),
    module_saved: toRatesPerSecond(timestamps, raw.module_saved),
    optimizer_saved: toRatesPerSecond(timestamps, raw.optimizer_saved),
    hit_rate: intervalPercent(raw.hit_served, raw.hit_total),
    fetch_failures: toRatesPerSecond(timestamps, raw.fetch_failures),
    queue: raw.queue.slice(),
  };
  return CURATED_CHARTS.map((spec) => {
    const series = plotted[spec.id];
    return {
      ...spec,
      timestamps: [...timestamps],
      series,
      hasData: series.some((x) => x !== null && Number.isFinite(x)),
      noRequests: spec.id === "hit_rate" && lastIntervalIdle(raw.hit_served, raw.hit_total),
    };
  });
}

/** The module's curated series rebuilt from the statistics log (the optimizer's are live only). */
export function curatedFromLog(view: GraphsView | null, liveFamilies?: ReadonlySet<string>): CuratedHistory {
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
    // A family the log does not carry at this sample is a gap, never zero.
    series.module_saved[i] = moduleSavedAt((name) => at(name, i), liveFamilies);
    const classes = sum(CLASS_FALLTHROUGHS, i);
    series.hit_served[i] = served;
    series.hit_total[i] = served === null ? null : withOriginals(classes !== null ? served + classes : all);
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

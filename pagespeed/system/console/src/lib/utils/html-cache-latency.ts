// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The HTML cache panel's "Serving latency" card: the module's
 * daemon_html_latency_*_us histograms (microseconds from the request reaching
 * the module to the complete page leaving it), read from GET /histograms.
 *
 * Percentiles are computed here from the buckets, the way the module computes
 * its own (shared_mem_statistics.cc, PercentileInternal), so the same code
 * serves both views: "since start" (the buckets as served, with the recorded
 * minimum and maximum) and "last minutes" (the difference of two reads'
 * buckets, which only grow until the statistics start over).
 */

import type { HistogramsResponse } from "$lib/api/types";
import { formatRelative, formatSig } from "./format";
import { bucketWidths, percentileCell, type PercentileCell } from "./histograms";

/** The statistic holding when the latency histograms started counting, in Unix milliseconds. */
export const LATENCY_SINCE_STAT = "daemon_html_latency_since_ms";

/** Below this many samples the module serves no percentiles (Histogram::kMinSamplesForPercentiles). */
export const MIN_SAMPLES_FOR_PERCENTILES = 5;

/** The "last minutes" view's window. */
export const LATENCY_WINDOW_MS = 5 * 60_000;

export type LatencyRowKey =
  | "servedAgent"
  | "servedOther"
  | "missAgent"
  | "missOther"
  | "ineligible"
  | "uncached"
  | "markdown";

/** The card's rows, in table order, with the histogram each reads. */
export const LATENCY_ROWS: readonly { key: LatencyRowKey; histogram: string }[] = [
  { key: "servedAgent", histogram: "daemon_html_latency_served_agent_us" },
  { key: "servedOther", histogram: "daemon_html_latency_served_browser_us" },
  { key: "missAgent", histogram: "daemon_html_latency_miss_agent_us" },
  { key: "missOther", histogram: "daemon_html_latency_miss_browser_us" },
  { key: "ineligible", histogram: "daemon_html_latency_ineligible_us" },
  { key: "uncached", histogram: "daemon_html_latency_uncached_us" },
  { key: "markdown", histogram: "daemon_html_latency_markdown_served_us" },
];

/**
 * Every histogram the HTML cache page reads, in one /histograms?names= read:
 * the card's rows and the class split of "not eligible" and "not looked up"
 * (daemon_html_latency.cc). A module without the class split answers the
 * rest; an unknown name is skipped.
 */
export const HTML_CACHE_HISTOGRAMS: readonly string[] = [
  ...LATENCY_ROWS.map((r) => r.histogram),
  "daemon_html_latency_ineligible_agent_us",
  "daemon_html_latency_ineligible_browser_us",
  "daemon_html_latency_uncached_agent_us",
  "daemon_html_latency_uncached_browser_us",
];

export const HTML_CACHE_LATENCY_TEXT = {
  heading: "Serving latency",
  intro:
    "Time from a page request reaching the module to the complete page leaving it, for HTML pages and Markdown answers. The network transfer to the client is not included.",
  rowNames: {
    servedAgent: "Served from the cache, agents",
    servedOther: "Served from the cache, other visitors",
    missAgent: "Looked up, not served, agents",
    missOther: "Looked up, not served, other visitors",
    ineligible: "Kept from the cache",
    uncached: "Not looked up (uncached baseline)",
    markdown: "Markdown answers from the cache",
  } satisfies Record<LatencyRowKey, string>,
  row: "Pages",
  samples: "Samples",
  noSamples: "no samples",
  fewSamples: `Fewer than ${MIN_SAMPLES_FOR_PERCENTILES} samples`,
  tableCaption: "Serving latency by outcome",
  views: "Time range",
  viewAll: "Since start",
  viewWindow: "Last 5 minutes",
  since: "Since",
  sinceUnknown: "Since the web server started.",
  windowWaiting: "The window starts at the next refresh: two reads are needed.",
  windowReset: "The statistics started over; the window starts again.",
  windowSpan: "Over the last",
  chartCaption: "Distribution",
  chartPick: "Show its distribution",
  chartRange: "Latency",
  chartCount: "Pages",
  chartBar: "Share of the busiest range",
  stale: "The latency histograms could not be read at the last refresh; the figures below are from the read before.",
  note: "Agents are requests whose User-Agent or signature identifies an AI agent; other visitors are everyone else. Percentiles are only as precise as the bucket they fall in.",
} as const;

/** One bucket as the card uses it: an open end is an infinite bound, never null. */
export interface LatencyBucket {
  start: number;
  limit: number;
  count: number;
}

/** A distribution: its buckets, and the recorded range when known (not for a window). */
export interface LatencySample {
  buckets: LatencyBucket[];
  min: number | null;
  max: number | null;
}

/**
 * The buckets of one histogram as served: the module writes an open end
 * (the two catcher buckets) as null; those become infinite bounds. Buckets
 * without a positive count are dropped; the rest are sorted by start.
 */
export function normalizeBuckets(raw: readonly { start: unknown; limit: unknown; count: unknown }[] | undefined): LatencyBucket[] {
  if (!Array.isArray(raw)) return [];
  const out: LatencyBucket[] = [];
  for (const b of raw) {
    const count = typeof b.count === "number" && Number.isFinite(b.count) ? b.count : 0;
    if (count <= 0) continue;
    const start = typeof b.start === "number" && Number.isFinite(b.start) ? b.start : -Infinity;
    const limit = typeof b.limit === "number" && Number.isFinite(b.limit) ? b.limit : Infinity;
    out.push({ start, limit, count });
  }
  return out.sort((a, b) => a.start - b.start);
}

/** The number of samples in a distribution: the sum of its buckets. */
export function sampleCount(sample: LatencySample | undefined): number {
  return sample === undefined ? 0 : sample.buckets.reduce((sum, b) => sum + b.count, 0);
}

const clamp = (v: number, lo: number | null, hi: number | null) =>
  Math.min(hi ?? Infinity, Math.max(lo ?? -Infinity, v));

/**
 * The `perc` percentile of a distribution, from its buckets, as the module
 * computes it: find the bucket holding the (floor(n * perc / 100) + 1)th
 * smallest value, spread that bucket's values evenly over the part of it the
 * recorded minimum and maximum leave open, and read the value off. Null
 * below MIN_SAMPLES_FOR_PERCENTILES samples (the module serves no
 * percentiles there either). In an open top bucket with no recorded maximum
 * the bucket's start is returned: percentileCell reads that as "or more".
 */
export function percentileFromBuckets(sample: LatencySample, perc: number): number | null {
  const total = sampleCount(sample);
  if (total < MIN_SAMPLES_FOR_PERCENTILES || !Number.isFinite(perc)) return null;
  const { buckets } = sample;
  const min = sample.min !== null && Number.isFinite(sample.min) ? sample.min : null;
  const max = sample.max !== null && Number.isFinite(sample.max) ? sample.max : null;
  const countBelow = Math.floor((total * Math.min(100, Math.max(0, perc))) / 100);
  if (countBelow >= total) {
    // Nothing recorded is larger than every value.
    const last = buckets[buckets.length - 1];
    return max ?? (Number.isFinite(last.limit) ? last.limit : Number.isFinite(last.start) ? last.start : null);
  }
  let below = 0;
  let i = 0;
  for (; i < buckets.length - 1; ++i) {
    if (below + buckets[i].count > countBelow) break;
    below += buckets[i].count;
  }
  const bucket = buckets[i];
  const hasMin = min !== null && min >= bucket.start;
  const hasMax = max !== null && max < bucket.limit;
  const lo = hasMin ? min : bucket.start;
  const hi = hasMax ? max : bucket.limit;
  // The below-range catcher without a recorded minimum: no value can be read.
  if (!Number.isFinite(lo)) return null;
  // The open top bucket without a recorded maximum: only its start is known.
  if (!Number.isFinite(hi)) return lo;
  if (hi <= lo) return clamp(lo, min, max);
  // Rank of the wanted value among those in the bucket, from 1 to its count.
  const rank = countBelow + 1 - below;
  const n = bucket.count;
  const fraction = !hasMax ? (rank - 1) / n : !hasMin ? rank / n : n > 1 ? (rank - 1) / (n - 1) : 0;
  return clamp(lo + fraction * (hi - lo), min, max);
}

/** One read of the latency histograms, kept for the window view. */
export interface LatencySnapshot {
  /** When it was read, in Unix milliseconds. */
  at: number;
  /** daemon_html_latency_since_ms at that read; null when unknown. */
  sinceMs: number | null;
  /** Buckets per histogram name; a histogram without samples is absent. */
  histograms: Map<string, LatencyBucket[]>;
}

/** The latency histograms of one /histograms answer. */
export function latencySnapshot(response: HistogramsResponse | null | undefined, at: number, sinceMs: number | null): LatencySnapshot {
  const histograms = new Map<string, LatencyBucket[]>();
  const names = new Set(HTML_CACHE_HISTOGRAMS);
  for (const h of response?.histograms ?? []) {
    if (names.has(h.name)) histograms.set(h.name, normalizeBuckets(h.buckets));
  }
  return { at, sinceMs, histograms };
}

/** Distributions by histogram name; a histogram the answer did not have is absent. */
export type LatencySamples = ReadonlyMap<string, LatencySample>;

/** The distributions of one /histograms answer, by histogram name, with the recorded range. */
export function latencySamples(response: HistogramsResponse | null | undefined): Map<string, LatencySample> {
  const out = new Map<string, LatencySample>();
  for (const name of HTML_CACHE_HISTOGRAMS) {
    const h = response?.histograms?.find((x) => x.name === name);
    if (h === undefined) continue;
    const num = (v: unknown) => (typeof v === "number" && Number.isFinite(v) ? v : null);
    out.set(name, { buckets: normalizeBuckets(h.buckets), min: num(h.min), max: num(h.max) });
  }
  return out;
}

/** The samples of a distribution at or below `limitUs`: exact where `limitUs` is a bucket edge (every 1-2-5 edge is). */
export function countWithin(sample: LatencySample | undefined, limitUs: number): number {
  return (sample?.buckets ?? []).reduce((sum, b) => sum + (b.limit <= limitUs ? b.count : 0), 0);
}

/**
 * What was added between two reads of one histogram's buckets: the
 * difference per bucket (matched by start). Null when any bucket went down,
 * which only happens when the statistics started over between the reads.
 */
export function bucketDelta(before: readonly LatencyBucket[] | undefined, after: readonly LatencyBucket[] | undefined): LatencyBucket[] | null {
  const earlier = new Map<number, number>();
  for (const b of before ?? []) earlier.set(b.start, (earlier.get(b.start) ?? 0) + b.count);
  const out: LatencyBucket[] = [];
  for (const b of after ?? []) {
    const was = earlier.get(b.start) ?? 0;
    earlier.delete(b.start);
    if (b.count < was) return null;
    if (b.count > was) out.push({ start: b.start, limit: b.limit, count: b.count - was });
  }
  // A bucket that had samples and has none now went down as well.
  for (const count of earlier.values()) if (count > 0) return null;
  return out;
}

/** The window view: the distributions added since `base`, or null when the statistics started over. */
export function windowSamples(base: LatencySnapshot, current: LatencySnapshot): Map<string, LatencySample> | null {
  if (base.sinceMs !== current.sinceMs) return null;
  const out = new Map<string, LatencySample>();
  for (const name of HTML_CACHE_HISTOGRAMS) {
    // A histogram the module does not have stays absent, not empty.
    if (!base.histograms.has(name) && !current.histograms.has(name)) continue;
    const delta = bucketDelta(base.histograms.get(name), current.histograms.get(name));
    if (delta === null) return null;
    out.set(name, { buckets: delta, min: null, max: null });
  }
  return out;
}

/** The kept reads after a new one, and the read the window starts at. */
export interface WindowState {
  history: LatencySnapshot[];
  /** The read the window is measured from; null with a single read. */
  base: LatencySnapshot | null;
  /** The statistics started over since the previous read: the window starts again. */
  reset: boolean;
}

/**
 * Adds `current` to the reads kept for the window. The window starts at the
 * newest kept read at least `windowMs` old or, until one is, at the oldest
 * kept read (a shorter window; the card says how long). Older reads are
 * dropped. When the statistics started over (another since stamp, or a
 * bucket that went down), only `current` is kept.
 */
export function advanceWindow(history: readonly LatencySnapshot[], current: LatencySnapshot, windowMs: number = LATENCY_WINDOW_MS): WindowState {
  const previous = history[history.length - 1];
  if (previous !== undefined && windowSamples(previous, current) === null) {
    return { history: [current], base: null, reset: true };
  }
  const kept = history.filter((s) => s.at < current.at);
  const cutoff = current.at - windowMs;
  let first = 0;
  for (let i = 0; i < kept.length; i++) if (kept[i].at <= cutoff) first = i;
  const trimmed = [...kept.slice(first), current];
  return { history: trimmed, base: trimmed.length > 1 ? trimmed[0] : null, reset: false };
}

/** A latency in microseconds, in the unit that reads best: "850 µs", "1.20 ms", "2.50 s". */
export function formatMicros(us: number): string {
  if (!Number.isFinite(us)) return "—";
  // The unit is picked after rounding to three digits, so 999.7 µs reads "1.00 ms".
  const v = Number(us.toPrecision(3));
  const abs = Math.abs(v);
  if (abs < 1_000) return `${formatSig(v)} µs`;
  if (abs < 1_000_000) return `${formatSig(v / 1_000)} ms`;
  return `${formatSig(v / 1_000_000)} s`;
}

/** A bin edge as a label: whole numbers in the largest unit that fits ("20 µs", "5 ms", "1 s"). */
function edgeLabel(us: number): string {
  if (us >= 1_000_000) return `${us / 1_000_000} s`;
  if (us >= 1_000) return `${us / 1_000} ms`;
  return `${us} µs`;
}

/** The chart's bin edges: 1-2-5 per decade from 10 µs to 10 s, in microseconds. */
export const BIN_EDGES: readonly number[] = (() => {
  const edges: number[] = [];
  for (let decade = 10; decade < 10_000_000; decade *= 10) edges.push(decade, 2 * decade, 5 * decade);
  edges.push(10_000_000);
  return edges;
})();

/** One bar of the chart. */
export interface LatencyBin {
  label: string;
  count: number;
  /** 0-100, relative to the fullest bin shown. */
  width: number;
}

/**
 * The buckets regrouped into the chart's bins (under 10 µs, 1-2-5 per decade
 * up to 10 s, 10 s or more). The module's two-digit buckets start on these
 * edges, so a bucket goes whole into the bin its start falls in. Only the
 * bins from the first to the last with samples are returned.
 */
export function latencyBins(buckets: readonly LatencyBucket[]): LatencyBin[] {
  const counts = new Array<number>(BIN_EDGES.length + 1).fill(0);
  for (const b of buckets) {
    let bin = 0;
    while (bin < BIN_EDGES.length && b.start >= BIN_EDGES[bin]) bin++;
    counts[bin] += b.count;
  }
  const firstNonEmpty = counts.findIndex((c) => c > 0);
  if (firstNonEmpty < 0) return [];
  let last = counts.length - 1;
  while (counts[last] === 0) last--;
  const label = (bin: number) =>
    bin === 0
      ? `under ${edgeLabel(BIN_EDGES[0])}`
      : bin === BIN_EDGES.length
        ? `${edgeLabel(BIN_EDGES[bin - 1])} or more`
        : `${edgeLabel(BIN_EDGES[bin - 1])}–${edgeLabel(BIN_EDGES[bin])}`;
  const shown = counts.slice(firstNonEmpty, last + 1);
  const widths = bucketWidths(shown.map((count) => ({ start: 0, limit: 0, count })));
  return shown.map((count, i) => ({ label: label(firstNonEmpty + i), count, width: widths[i] }));
}

/** One row of the card's table. */
export interface LatencyRowView {
  key: LatencyRowKey;
  label: string;
  count: number;
  /** p50, p90, p99; empty with no samples. */
  cells: PercentileCell[];
  bins: LatencyBin[];
}

/** The percentiles the card shows. */
export const LATENCY_PERCENTILES = [50, 90, 99] as const;

/** The card's rows from the distributions of one view. */
export function latencyRows(samples: LatencySamples): LatencyRowView[] {
  return LATENCY_ROWS.map(({ key, histogram }) => {
    const sample = samples.get(histogram);
    const count = sampleCount(sample);
    const cells =
      sample === undefined || count === 0
        ? []
        : LATENCY_PERCENTILES.map((p) => percentileCell(percentileFromBuckets(sample, p), sample));
    return { key, label: HTML_CACHE_LATENCY_TEXT.rowNames[key], count, cells, bins: latencyBins(sample?.buckets ?? []) };
  });
}

/** daemon_html_latency_since_ms from the statistics: undefined when the module has no latency histograms, null when unset. */
export function latencySinceMs(variables: Record<string, unknown> | null | undefined): number | null | undefined {
  if (variables === null || variables === undefined || !(LATENCY_SINCE_STAT in variables)) return undefined;
  const v = variables[LATENCY_SINCE_STAT];
  return typeof v === "number" && Number.isFinite(v) && v > 0 ? v : null;
}

/** "2026-12-17 09:12" in local time. */
export function formatLocalMinute(ms: number): string {
  const d = new Date(ms);
  const pad = (n: number) => n.toString().padStart(2, "0");
  return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}`;
}

/** The card's time base: "2026-12-17 09:12 (3 h ago)"; null when unknown or in the future. */
export function latencySinceText(sinceMs: number | null | undefined, nowMs: number): string | null {
  if (sinceMs === null || sinceMs === undefined || !Number.isFinite(sinceMs) || sinceMs <= 0) return null;
  if (sinceMs > nowMs + 5 * 60_000) return null;
  const ago = nowMs - sinceMs < 60_000 ? "less than a minute ago" : formatRelative(sinceMs, nowMs);
  return `${formatLocalMinute(sinceMs)} (${ago})`;
}

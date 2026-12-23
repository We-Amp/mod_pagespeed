// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The HTML cache page's latency figures: the module's daemon_html_latency_*_us
 * histograms (microseconds per counted HTML page), read from GET /histograms.
 * The lead figure is the exact share of pages ready in under 100 ms (every
 * 1-2-5 time is a bucket edge); percentiles are shown only with enough pages
 * above them (percentileVisible).
 *
 * Percentiles are computed here from the buckets, the way the module computes
 * its own (shared_mem_statistics.cc, PercentileInternal), so the same code
 * serves both views: "since start" (the buckets as served, with the recorded
 * minimum and maximum) and "last minutes" (the difference of two reads'
 * buckets, which only grow until the statistics start over).
 */

import type { HistogramsResponse } from "$lib/api/types";
import { formatShare, formatSig, localZoneText } from "./format";
import { agoPhrase } from "./since";
import { percentileCell, type PercentileCell } from "./histograms";
import { percentileVisible } from "./log-bins";

/** The statistic holding when the latency histograms started counting, in Unix milliseconds. */
export const LATENCY_SINCE_STAT = "daemon_html_latency_since_ms";

/** Below this many samples the module serves no percentiles (Histogram::kMinSamplesForPercentiles). */
export const MIN_SAMPLES_FOR_PERCENTILES = 5;

/** The "last minutes" view's window. */
export const LATENCY_WINDOW_MS = 5 * 60_000;

/** The HTML latency histograms by what they count (daemon_html_latency.cc). */
export const LATENCY_HISTOGRAMS = {
  servedAgent: "daemon_html_latency_served_agent_us",
  servedOther: "daemon_html_latency_served_browser_us",
  missAgent: "daemon_html_latency_miss_agent_us",
  missOther: "daemon_html_latency_miss_browser_us",
  ineligible: "daemon_html_latency_ineligible_us",
  uncached: "daemon_html_latency_uncached_us",
  markdown: "daemon_html_latency_markdown_served_us",
  ineligibleAgent: "daemon_html_latency_ineligible_agent_us",
  ineligibleOther: "daemon_html_latency_ineligible_browser_us",
  uncachedAgent: "daemon_html_latency_uncached_agent_us",
  uncachedOther: "daemon_html_latency_uncached_browser_us",
} as const;

/**
 * Every histogram the HTML cache page reads, in one /histograms?names= read:
 * the outcomes by class, the two totals of "not eligible" and "not looked
 * up", Markdown answers, and the class split of those two totals. A module
 * without the class split answers the rest; an unknown name is skipped.
 */
export const HTML_CACHE_HISTOGRAMS: readonly string[] = Object.values(LATENCY_HISTOGRAMS);

export const HTML_CACHE_LATENCY_TEXT = {
  heading: "How quickly pages were answered",
  noSamples: "No samples yet",
  collecting: "Collecting samples for this range.",
  tooFew: "Too few pages for a comparison yet.",
  whoAsked: "Who asked",
  all: "All visitors",
  others: "Other visitors",
  bandsCaption: "Pages answered in under 10 ms, in under 100 ms and in over 1 s",
  bands: ["Under 10 ms", "10 to 100 ms", "100 ms to 1 s", "Over 1 s"],
  under10: "Under 10 ms",
  under100: "Under 100 ms",
  over1s: "Over 1 s",
  pages: "Pages",
  // The span in words that hold on every port: where the clock starts and
  // stops is each port's own hook; the rewrite is the engine's on all three.
  span:
    "Each time includes the module's rewrite; for a page not served from the cache it also includes the wait for the origin. The shares are exact.",
  stripsHeading: "The full picture: time to answer, by outcome",
  stripsIntro:
    "The two rows are different pages, not the same page with and without the cache, so compare the shares over 100 ms, not the medians.",
  stripsNote:
    "Time axis is logarithmic: each step is ten times longer. Each row is drawn to its own height, so compare where the humps are, not how tall.",
  marksKey: "p50 and p90 marks, p99 dashed",
  notHandled: "Pages the cache did not handle",
  twinHeading: "Same figures as a table",
  outcome: "Outcome",
  ladder: "p50, p90 and p99 on the time axis",
  ladderLegend:
    "Dot: p50. Bar: p50 to p90. Line: to p99. A percentile shows only when at least 10 pages lie above it; a dash means too few pages.",
  markdown: "Markdown answers from the cache",
  markdownNote: "Sent as stored, not rewritten.",
  under: "under",
  over: "over",
  tooFewFor: (p: number) => `Too few pages for a p${p}`,
  tooFewBands: "Too few pages for a share",
  views: "Time range",
  viewAll: "Since start",
  viewWindow: "Last 5 minutes",
  since: "Since",
  sinceUnknown: "Since the web server started or reloaded.",
  windowWaiting: "The window starts at the next refresh: two reads are needed.",
  windowReset: "The statistics started over; the window starts again.",
  windowSpan: "Over the last",
  stale: "The latency histograms could not be read at the last refresh; the figures below are from the read before.",
  /** The timed figures' own read: once a minute, not on the page's 15 s refresh. */
  readAt: "The HTML cache hit rate, flow and timings were read at",
  readEvery: ", once a minute; the other figures refresh every 15 s.",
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
export function formatMicros(us: number, digits = 3): string {
  if (!Number.isFinite(us)) return "—";
  // The unit is picked after rounding, so 999.7 µs reads "1.00 ms".
  const v = Number(us.toPrecision(digits));
  const abs = Math.abs(v);
  if (abs < 1_000) return `${formatSig(v, digits)} µs`;
  if (abs < 1_000_000) return `${formatSig(v / 1_000, digits)} ms`;
  return `${formatSig(v / 1_000_000, digits)} s`;
}

/**
 * A percentile read from these histograms: their buckets are two significant
 * digits wide, so a third digit would be the interpolation inside a bucket,
 * not a measurement. "5.6 ms", "160 ms".
 */
export function formatPercentile(us: number): string {
  return formatMicros(us, 2);
}

/** A share with both of its numbers; percent null when the whole is 0. */
export interface LatencyShare {
  part: number;
  whole: number;
  percent: number | null;
}

/** The pages of one or more distributions (one population: e.g. a row's two classes) at or below `limitUs`. */
export function shareUnder(samples: LatencySample | undefined | readonly (LatencySample | undefined)[], limitUs: number): LatencyShare {
  const list = Array.isArray(samples) ? samples : [samples as LatencySample | undefined];
  const whole = list.reduce((sum, s) => sum + sampleCount(s), 0);
  const part = list.reduce((sum, s) => sum + countWithin(s, limitUs), 0);
  return { part, whole, percent: whole > 0 ? (part / whole) * 100 : null };
}

/** From this many pages a row shows shares; below it, counts. */
export const BAND_SHARE_MIN = 100;
/** Below this many pages a row shows its page count only. */
export const BAND_COUNT_MIN = 20;

export const MS = 1_000;

/** The pages of a row in the four speed bands, fast to slow, and the three cumulative figures. */
export interface SpeedBands {
  n: number;
  under10: LatencyShare;
  under100: LatencyShare;
  over1s: number;
  /** Within 10 ms, 10 to 100 ms, 100 ms to 1 s, over 1 s. */
  counts: [number, number, number, number];
}

export function speedBands(samples: LatencySample | undefined | readonly (LatencySample | undefined)[]): SpeedBands {
  const under10 = shareUnder(samples, 10 * MS);
  const under100 = shareUnder(samples, 100 * MS);
  const under1s = shareUnder(samples, 1_000 * MS);
  const n = under10.whole;
  return {
    n,
    under10,
    under100,
    over1s: n - under1s.part,
    counts: [under10.part, under100.part - under10.part, under1s.part - under100.part, n - under1s.part],
  };
}

/** "99%" or "Over 99%" at the start of a sentence. */
function capital(text: string): string {
  return text.charAt(0).toUpperCase() + text.slice(1);
}

/**
 * The card's lead: the exact share under 100 ms of pages served from the
 * cache, and of pages looked up and not served, each from BAND_SHARE_MIN
 * pages. Null when neither has enough pages.
 */
export function latencyLead(served: LatencyShare, miss: LatencyShare): string | null {
  const ok = (s: LatencyShare) => s.whole >= BAND_SHARE_MIN && s.percent !== null;
  if (ok(served) && ok(miss)) {
    return `${capital(formatShare(served.percent))} of pages served from the cache were ready in under 100 ms. Of pages the cache looked up but could not serve, ${formatShare(miss.percent)} were.`;
  }
  if (ok(served)) return `${capital(formatShare(served.percent))} of pages served from the cache were ready in under 100 ms.`;
  if (ok(miss)) return `${capital(formatShare(miss.percent))} of pages the cache looked up but could not serve were ready in under 100 ms.`;
  return null;
}

/** The percentiles the card shows. */
export const LATENCY_PERCENTILES = [50, 90, 99] as const;

/** One percentile of a row: its value in µs and its table cell; both empty with too few pages above it. */
export interface LatencyPercentile {
  p: (typeof LATENCY_PERCENTILES)[number];
  value: number | null;
  cell: PercentileCell;
}

/** p50, p90 and p99 of a distribution, each only with at least ten pages above it (percentileVisible). */
export function latencyPercentiles(sample: LatencySample | undefined): LatencyPercentile[] {
  const n = sampleCount(sample);
  return LATENCY_PERCENTILES.map((p) => {
    const value = sample !== undefined && percentileVisible(p, n) ? percentileFromBuckets(sample, p) : null;
    return { p, value, cell: value === null || sample === undefined ? { kind: "none" } : percentileCell(value, sample) };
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

/** The card's time base: "2026-12-17 09:12 UTC+01:00 (about 1 h 30 min ago)", in the reader's time zone; null when unknown or in the future. */
export function latencySinceText(sinceMs: number | null | undefined, nowMs: number): string | null {
  if (sinceMs === null || sinceMs === undefined || !Number.isFinite(sinceMs) || sinceMs <= 0) return null;
  if (sinceMs > nowMs + 5 * 60_000) return null;
  return `${formatLocalMinute(sinceMs)} ${localZoneText(sinceMs)} (${agoPhrase(sinceMs, nowMs)})`;
}

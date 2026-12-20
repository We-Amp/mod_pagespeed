// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Time distributions on one logarithmic axis: the module's histogram buckets
 * regrouped into bins of equal log width, so strips drawn from different
 * histograms (and in different units) put one time at one x.
 *
 * Everything on the axis is in microseconds. A histogram recorded in
 * milliseconds is converted once, here, by its name (histogramUnit).
 */

/** The unit a histogram records time in. */
export type HistogramUnit = "us" | "ms";

/** One bucket as served: a value v is in it when start <= v < limit; open ends are infinite. */
export interface UnitBucket {
  start: number;
  limit: number;
  count: number;
}

/** The module's millisecond histograms whose name carries no unit suffix (rewrite_stats.cc). */
const MS_NAMES = new Set(["Pagespeed Resource Latency Histogram", "Rewrite Latency Histogram", "Backend Fetch First Byte Latency Histogram"]);

/**
 * The unit a histogram records time in, by its name; null for one that does
 * not record a time (sizes, lookup counts, the beacon's CLS in milli-units).
 * Milliseconds: the beacon's timings ("Beacon Reported LCP (ms)"), the
 * resource, rewrite and backend first-byte latencies, image_*_ms and
 * PropertyStoreLatency…Ms. Microseconds: names ending in _us or carrying
 * "us" as a word ("Html Time us Histogram"), which includes every
 * daemon_html_latency_* histogram.
 */
export function histogramUnit(name: string): HistogramUnit | null {
  if (MS_NAMES.has(name)) return "ms";
  if (/\(ms\)$/.test(name) || /_ms$/.test(name) || /^PropertyStoreLatency\w*Ms$/.test(name)) return "ms";
  if (/_us$/.test(name) || /\bus\b/.test(name)) return "us";
  return null;
}

/** A value in a histogram's own unit, in microseconds. */
export function toMicros(value: number, unit: HistogramUnit): number {
  return unit === "ms" ? value * 1_000 : value;
}

/** A logarithmic time axis. */
export interface LogAxis {
  /** The left end, in µs: a sample below it is drawn in the first bin. */
  minUs: number;
  /** The right end, in µs: a sample at or above it is drawn in the last bin. */
  maxUs: number;
  /** Bins of equal log width per factor of ten. */
  binsPerDecade: number;
  /** Where gridlines are drawn, in µs. */
  gridUs: readonly number[];
}

/** Page and request times: 500 µs to 5 s, gridlines at 1 ms, 10 ms, 100 ms and 1 s. */
export const LATENCY_AXIS: LogAxis = {
  minUs: 500,
  maxUs: 5_000_000,
  binsPerDecade: 10,
  gridUs: [1_000, 10_000, 100_000, 1_000_000],
};

/** The position of a time on the axis, 0 at its left end to 1 at its right end; clamped to the ends. */
export function axisX(us: number, axis: LogAxis): number {
  if (!(us > 0)) return 0;
  const span = Math.log10(axis.maxUs / axis.minUs);
  return Math.min(1, Math.max(0, Math.log10(us / axis.minUs) / span));
}

/** One bin of a strip. */
export interface LogBin {
  startUs: number;
  limitUs: number;
  /** Samples drawn in the bin; a fraction where logBins spread a wide bucket. */
  count: number;
  /** count over the fullest bin of the same distribution: 0..1 (each strip its own height). */
  density: number;
}

export interface LogBins {
  bins: LogBin[];
  /** Samples below the axis, drawn in the first bin ("under 500 µs"). */
  clampedLow: number;
  /** Samples at or above the axis's end, drawn in the last bin ("over 5 s"). */
  clampedHigh: number;
  /** Every sample. */
  n: number;
}

/**
 * A histogram's buckets (in `unit`) as bins on `axis`. A bucket goes whole
 * into the bin that holds its middle on the log scale (the module's
 * two-digit buckets are at most a tenth of their start wide, narrower than a
 * bin); a bucket from 0 is placed at half its limit and the open top bucket
 * at its start. Samples off either end are drawn in the end bin and counted
 * in clampedLow / clampedHigh.
 *
 * With `options.spread`, every bucket with a finite end is spread over the
 * bins it covers on the axis instead, in proportion to its log width in
 * each: a bucket wider than a bin (the one-unit buckets below 10, a
 * whole-millisecond bucket, an older server's wide buckets) is drawn as one
 * block rather than a spike, and a narrow one that straddles a bin edge is
 * split across it, so a distribution even on the log scale draws flat at
 * any number of bins per factor of ten. The bins' counts are then fractions
 * (still summing to n), for drawing only.
 * With `options.zeroFloorUs`, a bucket from 0 starts there on the axis
 * (a whole-millisecond histogram's 0 to 1 ms bucket from 100 µs).
 */
export interface LogBinOptions {
  spread?: boolean;
  zeroFloorUs?: number;
}

export function logBins(buckets: readonly UnitBucket[], unit: HistogramUnit, axis: LogAxis, options: LogBinOptions = {}): LogBins {
  const decades = Math.log10(axis.maxUs / axis.minUs);
  const count = Math.max(1, Math.round(decades * axis.binsPerDecade));
  const edge = (i: number) => axis.minUs * 10 ** ((i * decades) / count);
  const counts = new Array<number>(count).fill(0);
  let clampedLow = 0;
  let clampedHigh = 0;
  let n = 0;
  for (const b of buckets) {
    if (!(b.count > 0)) continue;
    n += b.count;
    let start = toMicros(b.start, unit);
    const limit = toMicros(b.limit, unit);
    const floor = options.zeroFloorUs;
    if (floor !== undefined && Number.isFinite(limit) && !(start > 0) && limit > floor) start = floor;
    if (options.spread && start > 0 && Number.isFinite(limit) && limit > start) {
      const mid = Math.sqrt(start * limit);
      const lo = Math.max(start, axis.minUs);
      const hi = Math.min(limit, axis.maxUs);
      if (mid >= axis.minUs && mid < axis.maxUs && hi > lo) {
        const first = Math.min(count - 1, Math.floor(axisX(lo, axis) * count));
        const last = Math.min(count - 1, Math.max(first, Math.ceil(axisX(hi, axis) * count) - 1));
        const span = Math.log10(hi / lo);
        for (let i = first; i <= last; i++) {
          const part = Math.log10(Math.min(hi, edge(i + 1)) / Math.max(lo, edge(i)));
          if (part > 0) counts[i] += (b.count * part) / span;
        }
        continue;
      }
    }
    let at: number;
    if (!Number.isFinite(start)) at = -Infinity;
    else if (!Number.isFinite(limit)) at = start;
    else if (start <= 0) at = limit / 2;
    else at = Math.sqrt(start * limit);
    if (!(at >= axis.minUs)) {
      clampedLow += b.count;
      counts[0] += b.count;
    } else if (at >= axis.maxUs) {
      clampedHigh += b.count;
      counts[count - 1] += b.count;
    } else {
      const i = Math.min(count - 1, Math.floor(axisX(at, axis) * count));
      counts[i] += b.count;
    }
  }
  const max = Math.max(0, ...counts);
  const bins = counts.map((c, i) => ({ startUs: edge(i), limitUs: edge(i + 1), count: c, density: max > 0 ? c / max : 0 }));
  return { bins, clampedLow, clampedHigh, n };
}

/**
 * Whether the pth percentile of n samples is shown: only with at least ten
 * samples above it, so p50 from 20 samples, p90 from 100, p99 from 1,000.
 * Below that the value is one of the few largest samples, not a percentile.
 */
export function percentileVisible(p: number, n: number): boolean {
  return Number.isFinite(n) && p > 0 && p < 100 && n * (100 - p) >= 1_000;
}

/** A tick's label: whole numbers in the largest unit that fits ("500 µs", "10 ms", "1 s"). */
export function tickLabel(us: number): string {
  if (us >= 1_000_000) return `${+(us / 1_000_000).toPrecision(3)} s`;
  if (us >= 1_000) return `${+(us / 1_000).toPrecision(3)} ms`;
  return `${+us.toPrecision(3)} µs`;
}

/** One strip of a DistributionStrips panel: a named histogram in its own unit. */
export interface DistributionStrip {
  key: string;
  /** The row's name ("Served from the cache"). */
  label: string;
  /** What the strip's role="img" label starts with, when more than the row's name ("Served from the cache, other visitors"). */
  name?: string;
  /** The distribution, in `unit`; min and max (when known) in `unit` too. */
  histogram: { buckets: readonly UnitBucket[]; min: number | null; max: number | null };
  unit: HistogramUnit;
  /** Its colour: a part class ("part-1", "part-2") or "part-neutral". */
  cls?: string;
}

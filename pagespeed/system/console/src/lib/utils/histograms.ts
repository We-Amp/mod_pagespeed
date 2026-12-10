// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Presentation helpers for the Histograms page's bucket detail view.
 *
 * Kept out of the component so the behaviour is unit-testable.
 */

import { formatUnit } from "./format";

/** One bucket of a histogram, as served by GET /histograms. */
export interface Bucket {
  start: number;
  limit: number;
  count: number;
}

/**
 * Scale each bucket's count to a 0-100 bar width, relative to the busiest
 * bucket in the list. An empty list of buckets has no "largest" to scale
 * against, so it returns an empty list rather than dividing by zero.
 */
export function bucketWidths(buckets: Bucket[]): number[] {
  const max = Math.max(0, ...buckets.map((b) => b.count));
  return buckets.map((b) => (max ? Math.round((b.count / max) * 100) : 0));
}

/** A bucket's share of the histogram, and the running share so far. */
export interface BucketShare {
  percent: number;
  cumulative: number;
}

/**
 * Each bucket's percent of `total` (the histogram's overall count) and a
 * running cumulative percent through the list. `total` is passed in rather
 * than summed from `buckets` because the backend already skips zero-count
 * buckets -- summing only what's here would silently under-count whenever
 * that happened. A zero total has no percent to compute, so every share
 * comes back zero rather than NaN.
 */
export function bucketShares(buckets: Bucket[], total: number): BucketShare[] {
  let cumulative = 0;
  return buckets.map((b) => {
    const percent = total ? (b.count / total) * 100 : 0;
    cumulative += percent;
    return { percent, cumulative };
  });
}

/** Histograms whose name carries no unit, by the module's own names (rewrite_stats.cc: both are milliseconds). */
const NAMED_UNITS: Record<string, string> = {
  "Pagespeed Resource Latency Histogram": "ms",
  "Rewrite Latency Histogram": "ms",
};

/** The unit a histogram's values are expressed in. Histogram names are
 * display names ("Rewrite Latency ms", "Html Time us Histogram"), so the
 * unit word can sit inside the name as well as ride a raw counter suffix;
 * neither is an error. */
export function unitForHistogram(name: string): string {
  const named = NAMED_UNITS[name];
  if (named !== undefined) return named;
  const suffixed = formatUnit(name);
  if (suffixed !== null) return suffixed;
  if (/\bus\b/i.test(name)) return "µs";
  if (/\bms\b/i.test(name)) return "ms";
  return "—";
}

/** A bucket at most this share of its start wide (or one unit) places a value precisely enough to show it. */
export const NARROW_BUCKET_SHARE = 0.1;

/** How a percentile reads in the table. */
export type PercentileCell =
  | { kind: "value"; value: number }
  /** In a wide bucket from 0: "under {limit}". */
  | { kind: "under"; limit: number }
  /** In a wide bucket elsewhere: "{start}–{limit}". */
  | { kind: "range"; start: number; limit: number }
  /** In an open top bucket with no recorded maximum: "{start} or more". */
  | { kind: "over"; start: number }
  /** No value, or one outside the recorded [min, max]. */
  | { kind: "none" };

/**
 * A percentile as the table shows it. The server interpolates inside the
 * bucket the percentile falls in, so the figure is only as precise as that
 * bucket is narrow:
 *
 * - every sample the same (min equal to max): that value;
 * - a narrow bucket (at most NARROW_BUCKET_SHARE of its start wide, or one
 *   unit): the value;
 * - a wide bucket from 0: "under {limit}"; a wide bucket elsewhere: its range;
 *   either bound kept inside the recorded [min, max] ("under 184", not
 *   "under 10,000", when nothing larger than 184 was recorded); an open top
 *   bucket (no finite end) ends at the recorded maximum, or reads
 *   "{start} or more" without one;
 * - no value, or one outside [min, max] (an older server may not keep it
 *   inside): nothing.
 *
 * The server's arithmetic is not redone here.
 */
export function percentileCell(
  value: number | null,
  row: { min: number | null; max: number | null; buckets: readonly Bucket[] },
): PercentileCell {
  if (value === null || !Number.isFinite(value)) return { kind: "none" };
  if (row.min !== null && row.max !== null && row.min === row.max) return { kind: "value", value: row.min };
  if (row.min !== null && value < row.min) return { kind: "none" };
  if (row.max !== null && value > row.max) return { kind: "none" };
  // A bucket's end: its limit when that is a finite number above its start;
  // otherwise (the open top bucket) unknown.
  const end = (b: Bucket): number | null => (Number.isFinite(b.limit) && b.limit > b.start ? b.limit : null);
  const bucket =
    row.buckets.find((b) => {
      const e = end(b);
      return b.start <= value && (e === null || value < e);
    }) ?? row.buckets.find((b) => value === end(b));
  if (bucket === undefined) return { kind: "value", value };
  const bucketEnd = end(bucket);
  if (bucketEnd !== null && bucketEnd - bucket.start <= Math.max(1, NARROW_BUCKET_SHARE * Math.abs(bucket.start))) {
    return { kind: "value", value };
  }
  // The bounds as far as the recorded range allows.
  const max = row.max !== null && Number.isFinite(row.max) ? row.max : null;
  const min = row.min !== null && Number.isFinite(row.min) ? row.min : null;
  const hi = bucketEnd === null ? max : max === null ? bucketEnd : Math.min(bucketEnd, max);
  if (hi === null) return { kind: "over", start: min === null ? bucket.start : Math.max(bucket.start, min) };
  if (bucket.start === 0) return { kind: "under", limit: hi };
  const lo = min === null ? bucket.start : Math.max(bucket.start, min);
  return { kind: "range", start: lo, limit: hi };
}

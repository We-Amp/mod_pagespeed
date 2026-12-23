// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The Histograms page's rows: which group each histogram sits in, its name
 * in words, its distribution on a shared logarithmic axis, and its
 * percentiles as precisely as its buckets allow. Kept out of the component
 * so the behaviour is unit-testable.
 */

import type { HistogramJson } from "$lib/api/types";
import { HISTOGRAM_NAMES, HTML_CACHE_SERVED, START_HERE } from "$lib/data/histogram-names";
import { formatBytes, formatCount, formatShare, formatSig } from "./format";
import { formatMicros, formatPercentile, normalizeBuckets, percentileFromBuckets } from "./html-cache-latency";
import { histogramUnit, percentileVisible, tickLabel, toMicros, type HistogramUnit, type LogAxis, type LogBinOptions, type UnitBucket } from "./log-bins";

/** One bucket of a histogram, as served by GET /histograms. */
export interface Bucket {
  start: number;
  limit: number;
  count: number;
}

/** A bucket at most this share of its start wide (or one unit) places a value precisely enough to show it. */
export const NARROW_BUCKET_SHARE = 0.1;

/** How a percentile reads in the table. */
export type PercentileCell =
  /** `exact`: every sample the same, or a one-unit bucket (every sample in [4, 5) is 4); otherwise interpolated in a narrow bucket. */
  | { kind: "value"; value: number; exact: boolean }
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
  if (row.min !== null && row.max !== null && row.min === row.max) return { kind: "value", value: row.min, exact: true };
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
  if (bucket === undefined) return { kind: "value", value, exact: false };
  const bucketEnd = end(bucket);
  if (bucketEnd !== null && bucketEnd - bucket.start <= Math.max(1, NARROW_BUCKET_SHARE * Math.abs(bucket.start))) {
    return { kind: "value", value, exact: bucketEnd - bucket.start <= 1 };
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

// ── The page's rows ─────────────────────────────────────────────────

/** What a histogram holds, which decides where the page shows it. */
export type HistogramKind = "time" | "size" | "count" | "cls" | "other";

/** The real-user beacon's layout shift, recorded as CLS times 1,000. */
export const CLS_HISTOGRAM = "Beacon Reported CLS (milli-units)";

export function histogramKind(name: string): HistogramKind {
  if (/_get_count$/.test(name)) return "count";
  if (/_size_bytes$/.test(name)) return "size";
  if (name === CLS_HISTOGRAM) return "cls";
  return histogramUnit(name) !== null ? "time" : "other";
}

/** The groups of the timings table, in the order shown. */
export type TimeGroup = "start" | "reads" | "writes" | "other";
export const TIME_GROUPS: readonly { key: TimeGroup; label: string; note: string | null }[] = [
  { key: "start", label: "Start here", note: null },
  // A read is timed only when it finds the entry, from the lookup to its answer (CacheStats).
  { key: "reads", label: "Cache reads", note: "Hits only." },
  { key: "writes", label: "Cache writes", note: "Time of the write call." },
  { key: "other", label: "Other timings", note: null },
];

/** One row of the page: a histogram, or the HTML cache's two served-page histograms as one. */
export interface HistogramRow {
  key: string;
  /** The raw name, in mono under the readable one; two names joined with " + " for a combined row. */
  raw: string;
  /** What is timed, in words; null where the meaning is not established (the raw name stands alone). */
  name: string | null;
  note: string | null;
  /** A link under the name ("See the HTML cache page"). */
  link: { href: string; text: string } | null;
  kind: HistogramKind;
  /** The time unit a time row is recorded in. */
  unit: HistogramUnit | null;
  /** In the histogram's own unit. */
  sample: { buckets: UnitBucket[]; min: number | null; max: number | null };
  n: number;
  mean: number | null;
  stddev: number | null;
  /** A per-host console: the values are the whole server's all the same. */
  serverWide: boolean;
}

const num = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) ? v : null);
const total = (buckets: readonly UnitBucket[]) => buckets.reduce((s, b) => s + b.count, 0);

function rowOf(h: HistogramJson): HistogramRow {
  const buckets = normalizeBuckets(h.buckets);
  const named = HISTOGRAM_NAMES[h.name];
  return {
    key: h.name,
    raw: h.name,
    name: named?.name ?? (h.name === CLS_HISTOGRAM ? "CLS" : null),
    note: named?.note ?? null,
    link: null,
    kind: histogramKind(h.name),
    unit: histogramUnit(h.name),
    sample: { buckets, min: num(h.min), max: num(h.max) },
    n: total(buckets),
    mean: num(h.avg),
    stddev: num(h.stddev),
    serverWide: h.server_wide === true,
  };
}

/** The HTML cache's served pages of both visitor classes as one distribution; null when neither has samples. */
export function servedPagesRow(parts: readonly HistogramJson[]): HistogramRow | null {
  const rows = parts.map(rowOf).filter((r) => r.n > 0);
  if (rows.length === 0) return null;
  const byStart = new Map<number, UnitBucket>();
  for (const r of rows) {
    for (const b of r.sample.buckets) {
      const had = byStart.get(b.start);
      byStart.set(b.start, had === undefined ? { ...b } : { ...had, count: had.count + b.count });
    }
  }
  const buckets = [...byStart.values()].sort((a, b) => a.start - b.start);
  const n = total(buckets);
  const known = (pick: (r: HistogramRow) => number | null) => rows.map(pick).filter((v): v is number => v !== null);
  const mins = known((r) => r.sample.min);
  const maxes = known((r) => r.sample.max);
  const mean = rows.every((r) => r.mean !== null) ? rows.reduce((s, r) => s + (r.mean as number) * r.n, 0) / n : null;
  return {
    key: HTML_CACHE_SERVED.key,
    raw: rows.map((r) => r.raw).join(" + "),
    name: HTML_CACHE_SERVED.name,
    note: null,
    link: { href: "#/html-cache", text: "More on the HTML cache page" },
    kind: "time",
    unit: "us",
    sample: { buckets, min: mins.length === rows.length ? Math.min(...mins) : null, max: maxes.length === rows.length ? Math.max(...maxes) : null },
    n,
    mean,
    stddev: null,
    serverWide: rows.every((r) => r.serverWide),
  };
}

/** The cache file's rows, which also time rewrite results when it has no small-object part (its rows then stay empty). */
const FILE_CACHE_ROWS = ["file_cache_hit_latency_us", "file_cache_insert_latency_us"];
const FILE_CACHE_SMALL_ROWS = ["file_cache_small_hit_latency_us", "file_cache_small_insert_latency_us"];
export const FILE_CACHE_HOLDS_RESULTS = "also holds rewrite results on this server";

export function timeGroup(key: string): TimeGroup {
  if (START_HERE.includes(key)) return "start";
  if (/_hit_latency_us$/.test(key)) return "reads";
  if (/_insert_latency_us$/.test(key)) return "writes";
  return "other";
}

export interface HistogramPage {
  /** The timings table's groups that have a matching row, in TIME_GROUPS order. */
  groups: { key: TimeGroup; label: string; note: string | null; rows: HistogramRow[] }[];
  /** Value sizes, on a bytes axis. */
  sizes: HistogramRow[];
  /** Histograms that are neither a time nor a size (CLS and the like). */
  others: HistogramRow[];
  /** Lookup counts: always 1 on this module, so behind "Not informative". */
  uninformative: HistogramRow[];
  /** The server's histograms that match the search (the HTML cache row counts as its parts), and all of them. */
  shown: number;
  all: number;
}

/** The page's rows from one /histograms answer, those matching `search` (name in words or raw name). */
export function histogramPage(list: readonly HistogramJson[], search = ""): HistogramPage {
  const served = servedPagesRow(list.filter((h) => (HTML_CACHE_SERVED.parts as readonly string[]).includes(h.name)));
  const rows = [...(served === null ? [] : [served]), ...list.map(rowOf)];
  // Without the cache file's small-object part (turned off, a cache too small
  // to hold it, or shared memory off), its rows stay empty and the cache
  // file's own rows time the rewrite results too.
  const smallEmpty = rows.filter((r) => FILE_CACHE_SMALL_ROWS.includes(r.key)).every((r) => r.n === 0);
  if (smallEmpty) {
    for (const r of rows) if (FILE_CACHE_ROWS.includes(r.key) && r.n > 0) r.note = FILE_CACHE_HOLDS_RESULTS;
  }
  const q = search.trim().toLowerCase();
  const match = (r: HistogramRow) => q === "" || r.raw.toLowerCase().includes(q) || (r.name ?? "").toLowerCase().includes(q);
  const hit = rows.filter(match);
  const times = hit.filter((r) => r.kind === "time");
  const startRank = (r: HistogramRow) => START_HERE.indexOf(r.key);
  const groups = TIME_GROUPS.map((g) => ({
    ...g,
    rows: times.filter((r) => timeGroup(r.key) === g.key).sort((a, b) => (g.key === "start" ? startRank(a) - startRank(b) : 0)),
  })).filter((g) => g.rows.length > 0);
  // Counted in the server's histograms: the HTML cache row adds its parts
  // only when it matched and neither part did by itself.
  const shown = new Set(hit.filter((r) => r.key !== HTML_CACHE_SERVED.key).map((r) => r.key));
  const servedParts = served?.raw.split(" + ") ?? [];
  if (hit.some((r) => r.key === HTML_CACHE_SERVED.key) && !servedParts.some((k) => shown.has(k))) for (const k of servedParts) shown.add(k);
  return {
    groups,
    sizes: hit.filter((r) => r.kind === "size"),
    others: hit.filter((r) => r.kind === "cls" || r.kind === "other"),
    uninformative: hit.filter((r) => r.kind === "count"),
    shown: shown.size,
    all: list.length,
  };
}

/** The selected row's heading: its name, and for a cache row whether it times reads or writes (the two share a name). */
export function detailTitle(row: HistogramRow): string {
  const name = row.name ?? row.raw;
  if (row.kind !== "time" || row.name === null) return name;
  const group = timeGroup(row.key);
  return group === "reads" ? `${name}: reads` : group === "writes" ? `${name}: writes` : name;
}

// ── Axes ────────────────────────────────────────────────────────────

/** Every time row: 1 µs to 10 s, a gridline at every factor of ten. */
export const TIME_AXIS: LogAxis = {
  minUs: 1,
  maxUs: 10_000_000,
  binsPerDecade: 10,
  gridUs: [10, 100, 1_000, 10_000, 100_000, 1_000_000],
};

/** Every size row, in bytes: 10 B to 100 MB, gridlines at 100 B, 1 KB, 10 KB, 100 KB, 1 MB and 10 MB. */
export const SIZE_AXIS: LogAxis = {
  minUs: 10,
  maxUs: 100 * 1024 * 1024,
  binsPerDecade: 10,
  gridUs: [100, 1024, 10 * 1024, 100 * 1024, 1024 * 1024, 10 * 1024 * 1024],
};

/** Where a whole-millisecond histogram's 0 to 1 ms bucket starts on the axis: nothing is drawn left of it. */
export const WHOLE_MS_FLOOR_US = 100;

/** How a row's buckets become bins: wide buckets as blocks, and a whole-millisecond row's first bucket from 100 µs. */
export function rowBinOptions(row: HistogramRow): LogBinOptions {
  return row.unit === "ms" ? { spread: true, zeroFloorUs: WHOLE_MS_FLOOR_US } : { spread: true };
}

/**
 * The selected time row's own axis: from the factor of ten below its first
 * sample to the one above its last, at least three factors of ten wide (two
 * gridlines or more), inside TIME_AXIS, with twice the bins.
 */
export function detailAxis(row: HistogramRow): LogAxis {
  const b = row.sample.buckets;
  const unit = row.unit ?? "us";
  if (b.length === 0) return TIME_AXIS;
  const first = b[0];
  const last = b[b.length - 1];
  const floor = rowBinOptions(row).zeroFloorUs;
  let lo = first.start > 0 ? toMicros(first.start, unit) : (floor ?? toMicros(first.limit, unit) / 2);
  let hi = Number.isFinite(last.limit) ? toMicros(last.limit, unit) : toMicros(last.start, unit) * 10;
  if (!(lo > 0)) lo = TIME_AXIS.minUs;
  if (!(hi > lo)) hi = lo * 10;
  let minUs = Math.max(TIME_AXIS.minUs, 10 ** Math.floor(Math.log10(lo) + 1e-9));
  let maxUs = Math.min(TIME_AXIS.maxUs, 10 ** Math.ceil(Math.log10(hi) - 1e-9));
  if (maxUs / minUs < 1_000) maxUs = Math.min(TIME_AXIS.maxUs, minUs * 1_000);
  if (maxUs / minUs < 1_000) minUs = Math.max(TIME_AXIS.minUs, maxUs / 1_000);
  const gridUs: number[] = [];
  for (let g = minUs * 10; g < maxUs; g *= 10) gridUs.push(g);
  return { minUs, maxUs, binsPerDecade: 20, gridUs };
}

// ── Values in words ─────────────────────────────────────────────────

/**
 * A time recorded in whole milliseconds, from microseconds: "under 1 ms",
 * "4 ms", "1,200 ms"; never a decimal. A value known in whole milliseconds
 * (a percentile from a one-millisecond bucket, a bucket's bound) is rounded
 * down (`floor`): every sample in [4, 5) is 4.
 */
export function formatWholeMs(us: number, floor = false): string {
  if (!Number.isFinite(us)) return "—";
  const ms = us / 1_000;
  return ms < 1 ? "under 1 ms" : `${formatCount(floor ? Math.floor(ms) : Math.round(ms))} ms`;
}

/**
 * A percentile in microseconds: below 100 µs the buckets are one microsecond
 * wide and hold whole microseconds, so the value is rounded down ("13 µs");
 * above, two significant digits ("5.6 ms").
 */
export function formatPercentileUs(us: number): string {
  return Number.isFinite(us) && us < 100 ? `${Math.max(0, Math.floor(us))} µs` : formatPercentile(us);
}

/** A size tick: "100 B", "1 KB", "10 MB". */
export function formatSizeTick(bytes: number): string {
  const units = ["B", "KB", "MB", "GB"];
  let v = bytes;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  return `${+v.toPrecision(3)} ${units[i]}`;
}

/** The formatters a row's strip uses, each taking a value on the axis (µs for a time, bytes for a size). */
export function stripFormats(row: HistogramRow): { value: (v: number) => string; tick: (v: number) => string; range: (v: number) => string } {
  if (row.kind === "size") return { value: formatSize, tick: formatSizeTick, range: formatSize };
  if (row.unit === "ms") return { value: (us) => formatWholeMs(us, true), tick: tickLabel, range: (us) => formatMicros(us, 2) };
  return { value: formatPercentileUs, tick: tickLabel, range: (us) => formatMicros(us, 2) };
}

/**
 * How a percentile's figure is read: "whole" when it is known in whole units
 * (a one-unit bucket, every sample the same, a bucket's bound), so it is
 * rounded down; "interpolated" when the server placed it inside a wider
 * bucket, so it gets two significant digits, the most a two-digit bucket
 * holds ("1.2 s", "35 s", "15 KB").
 */
export type PercentileReading = "whole" | "interpolated";

/** A value in the row's own unit, in words; `percentile` reads it as a percentile (see PercentileReading). */
export function valueText(row: HistogramRow, v: number, percentile?: PercentileReading): string {
  switch (row.kind) {
    case "time":
      if (percentile === "interpolated") return formatPercentile(toMicros(v, row.unit ?? "us"));
      if (row.unit === "ms") return formatWholeMs(toMicros(v, "ms"), percentile === "whole");
      return percentile === "whole" ? formatPercentileUs(v) : formatMicros(v, 3);
    case "size":
      return percentile === "interpolated" ? formatSize(v, 2) : formatSize(v);
    case "cls":
      return formatSig(v / 1_000, 2);
    default:
      return formatSig(v, 2);
  }
}

/**
 * A size recorded in whole bytes: "99 B" below 1 KB, then "1.25 KB". With
 * `digits`, that many significant digits throughout ("540 B", "15 KB"), for a
 * value interpolated inside a bucket.
 */
export function formatSize(bytes: number, digits?: number): string {
  if (!Number.isFinite(bytes) || bytes < 0) return formatBytes(bytes);
  if (digits === undefined) return bytes < 1024 ? `${Math.floor(bytes)} B` : formatBytes(bytes);
  const units = ["B", "KB", "MB", "GB", "TB"] as const;
  let v = bytes;
  let i = 0;
  while (v >= 1024 && i < units.length - 1) {
    v /= 1024;
    i++;
  }
  return `${formatSig(v, digits)} ${units[i]}`;
}

/**
 * A strip's mark value for a percentile: the table's text when its bucket
 * places it, null (no mark) when the table can only give a bound or a range,
 * so the strip never draws a value the table does not show.
 */
export function markValue(row: HistogramRow, p: 50 | 90 | 99): string | null {
  const cell = percentileText(row, p);
  return cell.title === null ? cell.text : null;
}

/** A table cell's text, and its title when the text needs one. */
export interface CellText {
  text: string;
  title: string | null;
}

export const TOO_FEW_SAMPLES = "Too few samples";

const coarse = (text: string, title: string): CellText => ({ text, title: `${title}; the histogram is no more precise.` });

/**
 * A percentile of a row: a dash with fewer than ten samples above it
 * (percentileVisible); otherwise read from the buckets, as precisely as the
 * bucket it falls in allows (percentileCell): a value, "under" a bound, or a
 * range. A value is rounded down where its bucket is one unit wide and given
 * two significant digits where the server interpolated it in a wider one
 * (PercentileReading). A whole-millisecond row never shows a decimal below
 * 100 ms: its 0 to 1 ms bucket reads "under 1 ms", its one-millisecond
 * buckets whole milliseconds.
 */
export function percentileText(row: HistogramRow, p: 50 | 90 | 99): CellText {
  if (!percentileVisible(p, row.n)) return { text: "—", title: TOO_FEW_SAMPLES };
  const v = percentileFromBuckets(row.sample, p);
  if (v === null) return { text: "—", title: TOO_FEW_SAMPLES };
  // A bound is a bucket's edge or a recorded extreme: a whole value.
  const f = (x: number) => valueText(row, x, "whole");
  if (row.kind === "time" && row.unit === "ms" && v < 1) return coarse("under 1 ms", "Under 1 ms");
  const cell = percentileCell(v, row.sample);
  switch (cell.kind) {
    case "value":
      return { text: valueText(row, cell.value, cell.exact ? "whole" : "interpolated"), title: null };
    case "under":
      return coarse(`under ${f(cell.limit)}`, `Under ${f(cell.limit)}`);
    case "range":
      return coarse(`${f(cell.start)}–${f(cell.limit)}`, `Between ${f(cell.start)} and ${f(cell.limit)}`);
    case "over":
      return coarse(`${f(cell.start)} or more`, `${f(cell.start)} or more`);
    default:
      return { text: "—", title: "No value within the recorded range" };
  }
}

/** A mean, standard deviation, minimum or maximum in the row's unit; a dash when unknown. */
export function statText(row: HistogramRow, v: number | null): string {
  return v === null ? "—" : valueText(row, v);
}

// ── Buckets as a table ──────────────────────────────────────────────

/** 0, then 1, 2, 5, 10, 20, 50 … in the histogram's unit. */
const EDGES: readonly number[] = (() => {
  const out = [0];
  for (let e = 1; e <= 1e12; e *= 10) out.push(e, 2 * e, 5 * e);
  return out;
})();

/** One line of "Buckets as a table": a 1-2-5 range, its samples, its share and the running share. */
export interface RangeRow {
  label: string;
  count: number;
  share: string;
  running: string;
}

function edgeText(row: HistogramRow, e: number): string {
  switch (row.kind) {
    case "time":
      return tickLabel(toMicros(e, row.unit ?? "us"));
    case "size":
      return `${formatCount(e)} B`;
    case "cls":
      return `${+(e / 1_000).toPrecision(3)}`;
    default:
      return formatCount(e);
  }
}

/**
 * The row's buckets regrouped into 1-2-5 ranges (under 1 ms, 1 to 2 ms, 2 to
 * 5 ms …), empty ranges left out. The module's buckets never straddle a
 * 1-2-5 edge, so each range is an exact count; a wider bucket (an older
 * server's) makes its range wide enough to hold it.
 */
export function rangeRows(row: HistogramRow): RangeRow[] {
  const groups: { lo: number; hi: number; count: number }[] = [];
  for (const b of row.sample.buckets) {
    const start = Math.max(0, b.start);
    let lo = 0;
    while (lo + 1 < EDGES.length && EDGES[lo + 1] <= start) lo++;
    let hi = EDGES.length;
    if (Number.isFinite(b.limit)) {
      hi = EDGES.findIndex((e) => e >= Math.max(b.limit, 1));
      if (hi < 0) hi = EDGES.length;
    }
    hi = Math.max(hi, lo + 1);
    const current = groups[groups.length - 1];
    if (current !== undefined && lo < current.hi) {
      current.hi = Math.max(current.hi, hi);
      current.count += b.count;
    } else {
      groups.push({ lo, hi, count: b.count });
    }
  }
  const n = row.n;
  let running = 0;
  return groups.map((g) => {
    running += g.count;
    const label =
      g.hi >= EDGES.length
        ? `${edgeText(row, EDGES[g.lo])} or more`
        : g.lo === 0
          ? `under ${edgeText(row, EDGES[g.hi])}`
          : `${edgeText(row, EDGES[g.lo])} to ${edgeText(row, EDGES[g.hi])}`;
    return {
      label,
      count: g.count,
      share: formatShare(n > 0 ? (g.count / n) * 100 : null, 1),
      running: formatShare(n > 0 ? (running / n) * 100 : null, 1),
    };
  });
}

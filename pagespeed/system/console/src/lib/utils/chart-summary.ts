// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/** One plottable series: a label and values aligned with the timestamps. */
export interface ChartSeries {
  label: string;
  data: (number | null)[];
}

/** uPlot columnar data: [timestamps, ...seriesValues]. */
export function alignedData(
  timestamps: number[],
  series: ChartSeries[],
): [number[], ...(number | null)[][]] {
  return [timestamps, ...series.map((s) => s.data)];
}

/** The most recent non-null, finite value, or null when the series has none. */
function latestValue(data: (number | null)[]): number | null {
  for (let i = data.length - 1; i >= 0; i--) {
    const v = data[i];
    if (v !== null && Number.isFinite(v)) return v;
  }
  return null;
}

/** What a chart draws over its first series, for its text alternative. */
export interface SummaryExtras {
  /** The newest figure as the card's head words it, when the chart has its own rule for it (a share). */
  latest?: string;
  /** The average over the range, drawn as the dashed reference line. */
  average?: number | null;
  /** Web server restarts in the drawn span (epoch seconds), drawn as dotted lines. */
  restarts?: readonly number[];
  /** The span the time axis covers, in seconds: past a day, a restart's time carries its date. */
  spanSec?: number;
  timeZone?: string;
}

/** Past this many restarts the text alternative counts them without their times. */
const MAX_RESTART_TIMES = 5;

/** "a", "a and b", "a, b and c". */
function listText(items: readonly string[]): string {
  return items.length <= 1 ? (items[0] ?? "") : `${items.slice(0, -1).join(", ")} and ${items[items.length - 1]}`;
}

/**
 * The chart's text alternative (its aria-label): the title plus, per series,
 * the latest value and the number of plottable points, so a screen reader
 * hears what a sighted user sees. `format` renders a latest value — pass the
 * page's unit formatter (e.g. `formatRate` for a rates chart) so the summary
 * carries the same unit the axes show. `extras` adds what is drawn over the
 * series: the average over the range and the web server restarts.
 */
export function seriesSummary(
  title: string,
  series: ChartSeries[],
  format: (v: number) => string = String,
  extras: SummaryExtras = {},
): string {
  if (series.length === 0) return `${title}: no data`;
  const parts = series.map((s, k) => {
    const v = latestValue(s.data);
    const points = s.data.filter((x) => x !== null && Number.isFinite(x)).length;
    const latest = k === 0 && extras.latest !== undefined ? extras.latest : v === null ? "no data" : format(v);
    const average =
      k === 0 && extras.average !== undefined && extras.average !== null && Number.isFinite(extras.average)
        ? `, average over the range ${format(extras.average)}`
        : "";
    // A single series named as the chart is not named twice.
    const name = series.length === 1 && s.label === title ? "" : `${s.label} `;
    return `${name}latest ${latest}${average}, ${points} ${points === 1 ? "point" : "points"}`;
  });
  const restarts = extras.restarts ?? [];
  let restartText = "";
  if (restarts.length > 0) {
    const withDate = (extras.spanSec ?? 0) > DAY_SECONDS;
    const noun = restarts.length === 1 ? "web server restart" : "web server restarts";
    const times = restarts.map((t) => timeTickLabel(t, 60, extras.timeZone, withDate));
    restartText = restarts.length > MAX_RESTART_TIMES ? `, ${restarts.length} ${noun}` : `, ${restarts.length} ${noun} at ${listText(times)}`;
  }
  return `${title}: ${parts.join(", ")}${restartText}`;
}

/**
 * The canvas font for chart axis labels. The chart library derives the label
 * size from a "<n>px" token in this string and lays out no tick labels
 * without one, so a bare font family (as the theme's font tokens are) gets a
 * pixel size in front.
 */
export function axisFont(family: string, sizePx = 12): string {
  const f = family.trim();
  if (f === "") return `${sizePx}px monospace`;
  return /\d+px/.test(f) ? f : `${sizePx}px ${f}`;
}

/** An axis longer than this (seconds) labels its ticks with their date. */
export const DAY_SECONDS = 86_400;

/** A day as a tick or a note names it: "Dec 17". `timeZone` is for tests. */
export function dateLabel(tsSec: number, timeZone?: string): string {
  return new Date(tsSec * 1000).toLocaleDateString("en-US", { month: "short", day: "numeric", ...(timeZone ? { timeZone } : {}) });
}

/**
 * A time-axis tick label: hours and minutes, plus seconds only when the ticks
 * are less than a minute apart, so labels stay short enough not to run into
 * each other. `withDate` (an axis over more than a day): the date in front,
 * "Dec 17 14:00", and the date alone at midnight, "Dec 17". `timeZone` is
 * for tests; the page uses the viewer's zone.
 */
export function timeTickLabel(tsSec: number | null, incrSec: number, timeZone?: string, withDate = false): string {
  if (tsSec === null || !Number.isFinite(tsSec)) return "";
  const time = new Date(tsSec * 1000).toLocaleTimeString("en-GB", {
    hour: "2-digit",
    minute: "2-digit",
    ...(incrSec < 60 ? { second: "2-digit" } : {}),
    hour12: false,
    ...(timeZone ? { timeZone } : {}),
  });
  if (!withDate) return time;
  const date = dateLabel(tsSec, timeZone);
  return time === "00:00" ? date : `${date} ${time}`;
}

/**
 * Labels for a whole time axis. The label precision follows the smallest gap
 * between ticks, and a label that an earlier tick already shows is left
 * blank, so no two ticks on an axis read the same ("17:18:18" twice for
 * ticks half a second apart). An axis that spans more than a day
 * (`spanSec`, the axis's own range; the ticks' spread when not given)
 * carries dates.
 */
export function timeTickLabels(splits: ReadonlyArray<number | null>, timeZone?: string, spanSec?: number): string[] {
  let step = Infinity;
  let prev: number | null = null;
  let first: number | null = null;
  for (const v of splits) {
    if (v === null || !Number.isFinite(v)) continue;
    if (first === null) first = v;
    if (prev !== null && v - prev > 0) step = Math.min(step, v - prev);
    prev = v;
  }
  if (!Number.isFinite(step)) step = 60;
  const span = spanSec ?? (first !== null && prev !== null ? prev - first : 0);
  const withDate = span > DAY_SECONDS;
  const seen = new Set<string>();
  return splits.map((v) => {
    const label = timeTickLabel(v, step, timeZone, withDate);
    if (label === "" || seen.has(label)) return "";
    seen.add(label);
    return label;
  });
}

/** A duration in the largest unit that keeps it readable: "20 s", "6 min", "2 h". */
function spanText(seconds: number): string {
  if (seconds < 60) return `${Math.max(1, Math.round(seconds))} s`;
  if (seconds < 3600) return `${Math.round(seconds / 60)} min`;
  return `${Math.round(seconds / 3600)} h`;
}

/** The window a live chart actually covers, from its own timestamps:
 *  "Last 6 min · 10 s samples" — never a title the data does not support.
 *  The interval is the median gap, so one long pause does not rename it.
 *  Under two samples it is still collecting. */
export function chartWindowLabel(timestampsSec: ReadonlyArray<number>): string {
  if (timestampsSec.length < 2) return "collecting samples";
  const span = timestampsSec[timestampsSec.length - 1] - timestampsSec[0];
  const gaps: number[] = [];
  for (let i = 1; i < timestampsSec.length; ++i) gaps.push(timestampsSec[i] - timestampsSec[i - 1]);
  gaps.sort((a, b) => a - b);
  const median = gaps[Math.floor(gaps.length / 2)];
  return `Last ${spanText(span)} · ${spanText(median)} samples`;
}

const RATE_UNITS: ReadonlyArray<readonly [string, number]> = [
  ["B/s", 1],
  ["KB/s", 1024],
  ["MB/s", 1024 * 1024],
  ["GB/s", 1024 * 1024 * 1024],
];

/**
 * Y-axis labels for a byte-rate chart. The unit comes from the largest tick
 * (B/s under 1 KB/s, then KB/s, MB/s, GB/s -- the byte formatter's 1024
 * steps), and the labels take the fewest decimals (up to 6) that keep
 * every tick distinct, so a small range never reads "0 KB/s" on every line.
 */
export function bytesRateTicks(splits: ReadonlyArray<number | null>): string[] {
  const finite = splits.filter((v): v is number => v !== null && Number.isFinite(v));
  const max = finite.reduce((m, v) => Math.max(m, Math.abs(v)), 0);
  let unit = 0;
  while (unit < RATE_UNITS.length - 1 && max >= RATE_UNITS[unit + 1][1]) unit++;
  const [label, scale] = RATE_UNITS[unit];
  // Distinct values only: a repeated tick (a flat series) needs no decimals to stay distinct.
  const distinct = [...new Set(finite)];
  let decimals = 0;
  while (decimals < 6 && new Set(distinct.map((v) => (v / scale).toFixed(decimals))).size < distinct.length) decimals++;
  // A negative tick reads "−2 KB/s" with a minus sign, as the head and the average do; never "−0".
  const signed = (t: string) => (t.startsWith("-") ? (Number(t) === 0 ? t.slice(1) : `−${t.slice(1)}`) : t);
  return splits.map((v) => (v === null || !Number.isFinite(v) ? "" : `${signed((v / scale).toFixed(decimals))} ${label}`));
}

/**
 * The width a value axis reserves (CSS px): its widest label as measured in
 * the axis font, plus `extra` (the tick length and the gap to the label),
 * rounded up, and never less than `min`. Labels are drawn right-aligned
 * against the plot, so a narrower axis cuts off the start of a label -- the
 * number in "1.50 KB/s". Empty or missing labels do not count; a width
 * that is not a finite number falls back to `min`.
 */
export function valueAxisWidth(
  labels: ReadonlyArray<string | null | undefined> | null,
  measure: (label: string) => number,
  extra: number,
  min = 50,
): number {
  let widest = 0;
  for (const label of labels ?? []) {
    if (typeof label !== "string" || label === "") continue;
    const w = measure(label);
    if (!Number.isFinite(w)) return min;
    widest = Math.max(widest, w);
  }
  const width = Math.ceil(widest + extra);
  return Number.isFinite(width) ? Math.max(min, width) : min;
}

/**
 * Value-axis labels with their unit taken out, so the unit is printed once
 * for the axis: when every non-empty label ends in the same " <unit>", the
 * labels lose it and `unit` is it; otherwise the labels are unchanged and
 * `unit` is "".
 */
export function splitUnit(labels: readonly string[]): { labels: string[]; unit: string } {
  const filled = labels.filter((l) => l !== "");
  const first = filled[0];
  const space = first === undefined ? -1 : first.lastIndexOf(" ");
  if (first === undefined || space < 0) return { labels: [...labels], unit: "" };
  const unit = first.slice(space + 1);
  if (!/^[^\d\s]+$/.test(unit) || !filled.every((l) => l.endsWith(` ${unit}`))) return { labels: [...labels], unit: "" };
  return { labels: labels.map((l) => (l === "" ? "" : l.slice(0, -(unit.length + 1)))), unit };
}

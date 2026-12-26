// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * What visitors received: the sizes of optimized images, stylesheets and scripts,
 * counted each time one is sent, from the cache as well. Two families of
 * module variables, shown side by side and never added together:
 *
 * - "module": responses this server optimized itself
 *   (`image_served_*_bytes`, `css_served_*_bytes`, `javascript_served_*_bytes`),
 *   in sizes before compression;
 * - "optimizer-cache": responses answered from the optimizer's cache
 *   (`ipro_daemon_served_{image,css,js}_*_bytes`), which are sizes after
 *   compression where a stored compressed copy was sent.
 *
 * A request is answered by one of the two, never both. Each pair is two
 * counters that only grow; the saving is derived and is signed, because an
 * optimized response can be larger than its original. A pair that reads 0 / 0
 * is "nothing sent yet" (the counters start again from zero with the web
 * server), never "0% saved".
 */

import { num } from "$lib/alerts";
import { DEFINITIONS, TERMS } from "$lib/data/terms";
import { formatBytes, formatHistorySpan, formatShare } from "./format";
import type { GraphsView } from "./graphs-view";

export type DeliveredFamilyKey = "module" | "optimizer-cache";

interface TypeDef {
  key: "css" | "js" | "image";
  label: string;
  /** In a sentence: "stylesheets". */
  noun: string;
  original: string;
  optimized: string;
}

export interface DeliveredFamilyDef {
  key: DeliveredFamilyKey;
  label: string;
  /** What the figure counts, shown under its name. */
  definition: string;
  types: readonly TypeDef[];
}

export const DELIVERED_FAMILIES: readonly DeliveredFamilyDef[] = [
  {
    key: "module",
    label: TERMS.savedByModule,
    definition: DEFINITIONS.savedByModule,
    types: [
      { key: "css", label: "CSS", noun: "stylesheets", original: "css_served_original_bytes", optimized: "css_served_optimized_bytes" },
      {
        key: "js",
        label: "JavaScript",
        noun: "scripts",
        original: "javascript_served_original_bytes",
        optimized: "javascript_served_optimized_bytes",
      },
      { key: "image", label: "Images", noun: "images", original: "image_served_original_bytes", optimized: "image_served_optimized_bytes" },
    ],
  },
  {
    key: "optimizer-cache",
    label: TERMS.savedByOptimizerCache,
    definition: DEFINITIONS.savedByOptimizerCache,
    types: [
      {
        key: "css",
        label: "CSS",
        noun: "stylesheets",
        original: "ipro_daemon_served_css_original_bytes",
        optimized: "ipro_daemon_served_css_optimized_bytes",
      },
      {
        key: "js",
        label: "JavaScript",
        noun: "scripts",
        original: "ipro_daemon_served_js_original_bytes",
        optimized: "ipro_daemon_served_js_optimized_bytes",
      },
      {
        key: "image",
        label: "Images",
        noun: "images",
        original: "ipro_daemon_served_image_original_bytes",
        optimized: "ipro_daemon_served_image_optimized_bytes",
      },
    ],
  },
];

/** Every variable the delivered figures read, for the statistics-log request. */
export const DELIVERED_VARIABLES: readonly string[] = DELIVERED_FAMILIES.flatMap((f) =>
  f.types.flatMap((t) => [t.original, t.optimized]),
);

/** Which way the bytes sent compare with the originals; null when nothing was sent. */
export type Direction = "smaller" | "larger" | "same";

export interface DeliveredFigure {
  /** Bytes of the originals behind the optimized responses sent. */
  original: number;
  /** Bytes of the optimized responses sent. */
  sent: number;
  /** original - sent, NOT clamped: negative when the responses were larger. */
  saved: number;
  /** The size of the difference as a share of the original, 0..100; null without an original. */
  percent: number | null;
  /** True when the difference is more than the whole original (a response over twice its size). */
  percentOver: boolean;
  direction: Direction | null;
  /** False for a pair that reads 0 / 0: nothing sent yet, which is not "0% saved". */
  counted: boolean;
}

export interface DeliveredRow extends DeliveredFigure {
  key: string;
  label: string;
  noun: string;
}

export interface DeliveredFamily {
  key: DeliveredFamilyKey;
  label: string;
  definition: string;
  /** False when the module reports none of the family's variables (an older module). */
  reported: boolean;
  rows: DeliveredRow[];
  /** The family's types together; `counted` is false until a response was sent. */
  total: DeliveredFigure;
  /** At least one type's optimized responses were larger than their originals. */
  anyLarger: boolean;
}

/** One pair of sizes as a figure: see DeliveredFigure. */
export function figure(original: number, sent: number): DeliveredFigure {
  const counted = original > 0 || sent > 0;
  const saved = original - sent;
  const share = original > 0 ? (Math.abs(saved) / original) * 100 : null;
  return {
    original,
    sent,
    saved,
    percent: share === null ? null : Math.min(100, share),
    percentOver: share !== null && share > 100,
    direction: !counted ? null : saved > 0 ? "smaller" : saved < 0 ? "larger" : "same",
    counted,
  };
}

/** A counter that only grows, as reported: a finite number at or above 0, else 0. */
function counter(vars: unknown, name: string): number {
  const v = num(vars, name);
  return v === undefined ? 0 : Math.max(0, v);
}

function familyOf(def: DeliveredFamilyDef, vars: unknown): DeliveredFamily {
  const rows = def.types.map((t) => ({
    key: t.key,
    label: t.label,
    noun: t.noun,
    ...figure(counter(vars, t.original), counter(vars, t.optimized)),
  }));
  return {
    key: def.key,
    label: def.label,
    definition: def.definition,
    reported: def.types.some((t) => num(vars, t.original) !== undefined || num(vars, t.optimized) !== undefined),
    rows,
    total: figure(
      rows.reduce((sum, r) => sum + r.original, 0),
      rows.reduce((sum, r) => sum + r.sent, 0),
    ),
    anyLarger: rows.some((r) => r.direction === "larger"),
  };
}

/** The two families, in page order: this server's own, then the family of the optimizer's cache. */
export function deliveredFamilies(vars: unknown): DeliveredFamily[] {
  return DELIVERED_FAMILIES.map((def) => familyOf(def, vars));
}

/** One family's figures; see deliveredFamilies. */
export function deliveredFamily(vars: unknown, key: DeliveredFamilyKey): DeliveredFamily {
  return familyOf(DELIVERED_FAMILIES.find((f) => f.key === key) ?? DELIVERED_FAMILIES[0], vars);
}

/**
 * How much smaller, in words: "82% smaller", "under 1% smaller", "4% larger",
 * "same size"; "—" while nothing was sent. Never a bare "0%": a pair that
 * reads 0 / 0 has no percentage, and a real difference under 1% reads
 * "under 1%".
 */
export function smallerText(f: DeliveredFigure): string {
  if (!f.counted || f.direction === null || f.percent === null) return "—";
  if (f.direction === "same") return "same size";
  if (f.percentOver) return `more than 100% ${f.direction}`;
  // A share in the console's one form (formatShare): bytes were sent, so
  // it is never "100% smaller", and a real difference is never "0%".
  return `${formatShare(f.percent)} ${f.direction}`;
}

/**
 * The "Smaller by" cell of a delivered row: the share alone when the copy
 * was smaller ("96%"), else the direction in words ("5% larger", "same size").
 */
export function smallerByText(f: DeliveredFigure): string {
  if (f.counted && f.direction === "smaller" && !f.percentOver) return formatShare(f.percent);
  return smallerText(f);
}

/** "1.2 MB → 310 KB": the originals and what was sent for them. */
export function sizesText(f: DeliveredFigure): string {
  return `${formatBytes(f.original)} → ${formatBytes(f.sent)}`;
}

/**
 * The delivered figures over the history the statistics log holds. It is a
 * best-effort extra: the log is off by default, is sampled every few minutes
 * and starts over when its file reaches its size limit, so the span is the
 * one the log really covers and is stated with the figures.
 */
export type DeliveredWindow =
  /** No graphs endpoint here: say nothing. */
  | { kind: "unavailable" }
  /** No statistics log, or no samples in it: say how to get a history. */
  | { kind: "no-log" }
  /** A log without growth in these variables over its span: say nothing. */
  | { kind: "quiet" }
  | { kind: "data"; fromMs: number; toMs: number; spanText: string; families: DeliveredFamily[] };

/**
 * Each counter's growth over the logged samples, index for index. A decrease
 * in ANY of the series at a sample is a restart for ALL of them at that
 * sample: the counters restart together, and a busy counter can pass its old
 * value within one logging interval, so a pair read series by series could
 * count a restart on one side only. After a restart a counter began again at
 * zero, so its new value is what it grew by since (a lower bound: what was
 * counted between the last sample and the restart is lost). Gaps are skipped.
 */
export function growthAcross(series: Readonly<Record<string, ReadonlyArray<number | null>>>): Record<string, number> {
  const names = Object.keys(series);
  const usable = (v: number | null | undefined): v is number => typeof v === "number" && Number.isFinite(v) && v >= 0;
  const grown: Record<string, number> = Object.fromEntries(names.map((n) => [n, 0]));
  const prev: Record<string, number | null> = Object.fromEntries(names.map((n) => [n, null]));
  const length = names.reduce((max, n) => Math.max(max, series[n].length), 0);
  for (let i = 0; i < length; i++) {
    const restarted = names.some((n) => {
      const v = series[n][i];
      const before = prev[n];
      return usable(v) && before !== null && v < before;
    });
    for (const n of names) {
      const v = series[n][i];
      if (!usable(v)) continue;
      const before = prev[n];
      if (before !== null) grown[n] += restarted ? v : v - before;
      prev[n] = v;
    }
  }
  return grown;
}

/** How far behind the newest logged sample may be for the live counters to extend the log (a few logging intervals). */
export const LIVE_TAIL_MAX_GAP_MS = 30 * 60_000;

/**
 * The log with the live counters appended as its newest sample, so a window
 * over the log runs up to now, as the graphs do. Unchanged when there are no
 * live counters, the sample is not newer than the log, or the log stopped
 * long before it (a gap the counters may have restarted in).
 */
export function withLiveSample(view: GraphsView | null, vars: Record<string, unknown> | null, atMs: number | null): GraphsView | null {
  if (view === null || view.kind !== "data" || vars === null || atMs === null || view.timestamps.length === 0) return view;
  const last = view.timestamps[view.timestamps.length - 1];
  if (atMs <= last || atMs - last > LIVE_TAIL_MAX_GAP_MS) return view;
  return {
    kind: "data",
    timestamps: [...view.timestamps, atMs],
    graphs: view.graphs.map((g) => {
      const v = vars[g.name];
      return { ...g, data: [...g.data, typeof v === "number" && Number.isFinite(v) ? v : null] };
    }),
  };
}

/**
 * The live counters a console may end its log with: on the whole-server
 * console its own counters; on a per-host console too, for the module
 * serves a console's log from the same statistics as its counters (with
 * per-host statistics, the host's own log; without them, both are the
 * whole server's). As a check that the two are one scope, a per-host
 * console's counters are used only when none is below the log's newest
 * value for it, unless the web server started after that sample (the
 * counters then started over). Null otherwise. The check is one-sided: it
 * catches a host's counters on the whole server's log (they fall below
 * it), not the whole server's counters on a host's log, and after a start
 * it takes the counters unchecked until the next log read. Both would need
 * a module that serves the log and the counters from different statistics.
 */
export function liveTailVars(view: GraphsView | null, vars: Record<string, unknown> | null, wholeServer: boolean): Record<string, unknown> | null {
  if (vars === null || wholeServer) return vars;
  if (view === null || view.kind !== "data" || view.timestamps.length === 0) return null;
  const lastAt = view.timestamps[view.timestamps.length - 1];
  const start = vars.process_start_ms;
  if (typeof start === "number" && Number.isFinite(start) && start > lastAt) return vars;
  for (const g of view.graphs) {
    if (!DELIVERED_VARIABLES.includes(g.name)) continue;
    const logged = [...g.data].reverse().find((v): v is number => typeof v === "number" && Number.isFinite(v));
    const live = vars[g.name];
    if (logged === undefined) continue;
    if (typeof live !== "number" || !Number.isFinite(live) || live < logged) return null;
  }
  return vars;
}

export function deliveredWindow(view: GraphsView | null): DeliveredWindow {
  if (view === null || view.kind === "absent") return { kind: "unavailable" };
  if (view.kind === "no-log" || view.kind === "empty-range") return { kind: "no-log" };
  const series: Record<string, ReadonlyArray<number | null>> = {};
  for (const g of view.graphs) {
    if (DELIVERED_VARIABLES.includes(g.name)) series[g.name] = g.data;
  }
  // The span runs from the first to the last sample that holds one of these
  // variables: a log begun by a version without them does not lengthen it.
  const held = view.timestamps.filter((_, i) =>
    Object.values(series).some((data) => {
      const v = data[i];
      return typeof v === "number" && Number.isFinite(v);
    }),
  );
  if (held.length < 2) return { kind: "quiet" };
  const fromMs = Math.min(...held);
  const toMs = Math.max(...held);
  if (toMs <= fromMs) return { kind: "quiet" };
  const families = deliveredFamilies(growthAcross(series));
  if (!families.some((f) => f.total.counted)) return { kind: "quiet" };
  return { kind: "data", fromMs, toMs, spanText: formatHistorySpan((toMs - fromMs) / 1000), families };
}

/** "CSS 47% smaller (1.01 MB → 538 KB) · Images 73% smaller (…)": the types that sent something. */
export function windowLine(family: DeliveredFamily): string {
  return family.rows
    .filter((r) => r.counted)
    .map((r) => `${r.label} ${smallerText(r)} (${sizesText(r)})`)
    .join(" · ");
}

/** Requests the module's inlining and combining took away; these save requests, not bytes. */
export const REQUESTS_AVOIDED: ReadonlyArray<{ counter: string; one: string; many: string }> = [
  { counter: "image_inline", one: "image inlined", many: "images inlined" },
  { counter: "num_css_inlined", one: "stylesheet inlined", many: "stylesheets inlined" },
  { counter: "num_js_inlined", one: "script inlined", many: "scripts inlined" },
  { counter: "css_file_count_reduction", one: "stylesheet request combined away", many: "stylesheet requests combined away" },
  { counter: "js_file_count_reduction", one: "script request combined away", many: "script requests combined away" },
];

export interface AvoidedRow {
  counter: string;
  count: number;
  text: string;
}

/** The non-zero "requests avoided" counters, in a fixed order. */
export function requestsAvoided(vars: unknown): AvoidedRow[] {
  return REQUESTS_AVOIDED.map(({ counter: name, one, many }) => {
    const count = counter(vars, name);
    return { counter: name, count, text: count === 1 ? one : many };
  }).filter((r) => r.count > 0);
}

/**
 * The optimizer's cache answered, and none of the answers has a size to
 * compare: a "not modified" answer, an answer without its body or with a
 * part of it, another type of file, or a copy stored without its original's
 * size. Not the same as nothing sent.
 */
export function sizesNotKnown(answers: number): string {
  return answers === 1
    ? `Sizes not known: 1 answer was sent from ${TERMS.optimizerCache}, without a size to compare.`
    : `Sizes not known: ${answers.toLocaleString("en-US")} answers were sent from ${TERMS.optimizerCache}, none with a size to compare.`;
}

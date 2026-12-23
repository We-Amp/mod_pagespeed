// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The savings ledger: every figure of what visitors received, in one table
 * with one window, each row on its own source, base and clock.
 *
 * - "module": responses the module rewrote itself, counted by the module,
 *   sizes before compression, since the web server started.
 * - "optimizer-cache": responses the module answered from the optimizer's
 *   cache, counted by the module in the size sent (compression not counted
 *   as saving), since the web server started.
 * - "optimizer": the optimizer's own count of the responses it served from
 *   its cache, original uncompressed so compression counts as saving, since
 *   the optimizer started. It counts the "optimizer-cache" row's responses
 *   again, so it is never added to it; where the optimizer splits its
 *   saving, its two parts are rows of their own, and original minus both
 *   parts is what was sent.
 *
 * The rows are never summed: the first two are sized differently and the
 * third repeats the second. Rewrite-time savings are work done, not what
 * visitors received, and are not a ledger row.
 */

import { TERMS } from "$lib/data/terms";
import {
  DELIVERED_VARIABLES,
  deliveredFamilies,
  figure,
  growthAcross,
  smallerText,
  type DeliveredFamily,
  type DeliveredFigure,
} from "./delivered";
import { formatBytes, formatHistorySpan, formatShare } from "./format";
import type { GraphsView } from "./graphs-view";

export type LedgerRowKey = "module" | "optimizer-cache" | "optimizer";

/** The page's one window: since each source started, or the history the statistics log holds. */
export type LedgerWindow = "since-start" | "history";

export const LEDGER_WINDOWS: ReadonlyArray<{ key: LedgerWindow; label: string }> = [
  { key: "since-start", label: "Since counting started" },
  { key: "history", label: "Recorded history" },
];

/** The window from the address: anything but "history" is the default. */
export function ledgerWindowOf(param: string | null): LedgerWindow {
  return param === "history" ? "history" : "since-start";
}

export interface LedgerRow {
  key: LedgerRowKey;
  label: string;
  /** What the row counts, in a few words, under its name. */
  basis: string;
  /** Whose counters, and from when. */
  clock: "web server" | "optimizer";
  /** Undefined in a window that has no figure for this row (the optimizer's count is not logged). */
  figure: DeliveredFigure | null;
  /** The optimizer's split: both parts known for every byte of the row; null otherwise. */
  parts: { optimization: number; compression: number } | null;
  /** The optimizer row on a per-host console: this host's row of its per-host figures. */
  host: string | null;
}

export const LEDGER_BASIS: Record<LedgerRowKey, string> = {
  module: "Sizes before compression",
  "optimizer-cache": "Size sent, compression not counted",
  optimizer: "Compression counted as saving",
};

/** Why the rows are not added up, under the table, when all three rows are shown. */
export const LEDGER_NOT_ADDED =
  "The rows are not added up: the first two are sized differently, and the optimizer's own count covers the responses of the row above it again.";

/**
 * Why the rows shown are not added up, naming only rows the table has; null
 * under a table of one row, where there is nothing to add.
 */
export function ledgerNotAdded(rows: readonly Pick<LedgerRow, "key">[]): string | null {
  const has = (k: LedgerRow["key"]) => rows.some((r) => r.key === k);
  const sized = has("module") && has("optimizer-cache");
  const again = has("optimizer-cache") && has("optimizer");
  if (sized && again) return LEDGER_NOT_ADDED;
  if (sized) return "The rows are not added up: they are sized differently.";
  if (again) return "The rows are not added up: the optimizer's own count covers the responses of the row above it again.";
  if (rows.length >= 2) return "The rows are not added up: each is counted on its own basis.";
  return null;
}

export interface OptimizerLedgerInput {
  original: number;
  saved: number;
  /** Both parts, only when they cover every byte of `original`. */
  parts: { optimization: number; compression: number } | null;
  /** This host's row on a per-host console; null for the whole server. */
  host: string | null;
}

export interface LedgerInput {
  /** The module's two families, as counted in the window; null when the module does not count them. */
  module: DeliveredFamily | null;
  cache: DeliveredFamily | null;
  /** The optimizer's own count; null when it has no figure in this window or does not answer. */
  optimizer: OptimizerLedgerInput | null;
}

/** Under the ledger with the optimizer's row for one host: what its share holds. */
export const hostShareNote = (host: string): string =>
  `${TERMS.countedByOptimizer} for ${host}: compression included; the per-host figures do not split it from optimization.`;

/** The ledger's rows, in page order; a family the module does not report is left out. */
export function ledgerRows(input: LedgerInput): LedgerRow[] {
  const rows: LedgerRow[] = [];
  const family = (f: DeliveredFamily | null, key: "module" | "optimizer-cache", label: string) => {
    if (f === null || !f.reported) return;
    rows.push({ key, label, basis: LEDGER_BASIS[key], clock: "web server", figure: f.total, parts: null, host: null });
  };
  family(input.module, "module", TERMS.savedByModule);
  family(input.cache, "optimizer-cache", TERMS.savedByOptimizerCache);
  const o = input.optimizer;
  rows.push({
    key: "optimizer",
    label: TERMS.countedByOptimizer,
    basis: LEDGER_BASIS.optimizer,
    clock: "optimizer",
    figure: o === null ? null : figure(o.original, o.original - o.saved),
    parts: o?.parts ?? null,
    host: o?.host ?? null,
  });
  return rows;
}

/**
 * The ledger's lead over the recorded history, in the words of the
 * since-start lead: "Over about 2 d of recorded history: Saved by the module
 * 77.5 MB (89% smaller); From the optimizer's cache 488 KB." Null when the
 * log holds nothing counted.
 */
export function historyLead(spanText: string, module: DeliveredFigure | null, cache: DeliveredFigure | null, toNow = false): string | null {
  const parts = savedParts(module, cache);
  if (parts === null) return null;
  return `Over ${spanText.charAt(0).toLowerCase()}${spanText.slice(1)} of recorded history${toNow ? ", up to now" : ""}: ${parts}.`;
}

/** Under this share smaller, or under ALMOST_NOTHING_BYTES saved, the module changed almost nothing in a period. */
const ALMOST_NOTHING_PERCENT = 1;
const ALMOST_NOTHING_BYTES = 1024;
/** Said in place of a near-zero figure of the module's: where the optimizer does the work, the module saves next to nothing. */
export const MODULE_ALMOST_NOTHING = "The module itself changed almost nothing here";
/**
 * The same for the optimizer's cache, as the module counts it (sizes as sent). The optimizer's
 * own count includes compression and can be far larger, so the words name whose count this is.
 */
export const CACHE_ALMOST_NOTHING = `${TERMS.savedByOptimizerCache}: almost nothing as the module counts it, compression not included`;

/**
 * "Saved by the module 1.20 MB (70% smaller); From the optimizer's cache 300 KB", or null.
 * A module or cache figure under 1% smaller or under 1 KB saved is not stated as a saving: "The
 * module itself changed almost nothing here", "From the optimizer's cache: almost nothing as the
 * module counts it, compression not included".
 */
function savedParts(module: DeliveredFigure | null, cache: DeliveredFigure | null): string | null {
  const m = module !== null && module.counted ? module : null;
  const c = cache !== null && cache.counted ? cache : null;
  if (m === null && c === null) return null;
  // Each figure under its ledger row's name, so this line and the ledger read alike.
  const modulePart =
    m === null
      ? null
      : m.direction === "larger"
        ? `${TERMS.savedByModule}: none, sent ${formatBytes(-m.saved)} larger than the originals`
        : m.direction === "same"
          ? `${TERMS.savedByModule}: none, sent the same size as the originals`
          : (m.percent !== null && m.percent < ALMOST_NOTHING_PERCENT) || m.saved < ALMOST_NOTHING_BYTES
            ? MODULE_ALMOST_NOTHING
            : `${TERMS.savedByModule} ${formatBytes(m.saved)} (${smallerText(m)})`;
  const cachePart =
    c === null
      ? null
      : c.saved < 0
        ? `${TERMS.savedByOptimizerCache}: none, sent ${formatBytes(-c.saved)} larger`
        : c.saved < ALMOST_NOTHING_BYTES || (c.percent !== null && c.percent < ALMOST_NOTHING_PERCENT)
          ? CACHE_ALMOST_NOTHING
          : `${TERMS.savedByOptimizerCache} ${formatBytes(c.saved)}`;
  return [modulePart, cachePart].filter((p) => p !== null).join("; ");
}

/** The recent periods Savings states from the statistics log. */
export const RECENT_PERIODS: ReadonlyArray<{ key: "day" | "week"; label: string; ms: number }> = [
  { key: "day", label: "Last 24 hours", ms: 24 * 3_600_000 },
  { key: "week", label: "Last 7 days", ms: 7 * 24 * 3_600_000 },
];

/**
 * How far the log's first sample may sit after a period's start, and its
 * last sample before now, for the log to count as covering the period:
 * the log is written every few minutes, not continuously.
 */
export const PERIOD_SLACK_MS = 30 * 60_000;

/** The figures over everything the log holds, first sample to last, restarts included. */
export interface HeldFigures {
  module: DeliveredFigure | null;
  cache: DeliveredFigure | null;
}

export type RecentPeriod =
  | { key: "day" | "week"; label: string; kind: "covered"; module: DeliveredFigure | null; cache: DeliveredFigure | null }
  | { key: "day" | "week"; label: string; kind: "short" };

/**
 * The delivered figures over the last day and the last week, from the
 * statistics log, which keeps counting across restarts. A period is
 * covered only when the log holds a sample within PERIOD_SLACK_MS of its
 * start and one from the last PERIOD_SLACK_MS; the figure is the
 * counters' growth from that start sample to the newest one, restarts
 * included (growthAcross). Null when the log says
 * nothing (no log, no samples of these counters, or none counted).
 */
export function recentPeriods(
  view: GraphsView | null,
  nowMs: number,
): { periods: RecentPeriod[]; heldFromMs: number; heldToMs: number; held: HeldFigures } | null {
  if (view === null || view.kind !== "data") return null;
  const series = view.graphs.filter((g) => DELIVERED_VARIABLES.includes(g.name));
  if (series.length === 0) return null;
  const held: number[] = [];
  view.timestamps.forEach((t, i) => {
    if (series.some((g) => typeof g.data[i] === "number" && Number.isFinite(g.data[i]))) held.push(i);
  });
  if (held.length < 2) return null;
  const heldFromMs = view.timestamps[held[0]];
  const heldToMs = view.timestamps[held[held.length - 1]];
  const fresh = heldToMs >= nowMs - PERIOD_SLACK_MS;
  const periods: RecentPeriod[] = RECENT_PERIODS.map((p) => {
    const startMs = nowMs - p.ms;
    if (!fresh || heldFromMs > startMs + PERIOD_SLACK_MS) return { key: p.key, label: p.label, kind: "short" as const };
    // From the sample nearest the start within PERIOD_SLACK_MS: the last one
    // at or before it, else the first one after it. A sample from further
    // back would count a gap in the log into the period, so then the period
    // is not covered.
    let from: number | null = null;
    for (const i of held) if (view.timestamps[i] <= startMs && view.timestamps[i] >= startMs - PERIOD_SLACK_MS) from = i;
    if (from === null) from = held.find((i) => view.timestamps[i] > startMs && view.timestamps[i] <= startMs + PERIOD_SLACK_MS) ?? null;
    if (from === null) return { key: p.key, label: p.label, kind: "short" as const };
    const slice: Record<string, ReadonlyArray<number | null>> = {};
    for (const g of series) slice[g.name] = g.data.slice(from);
    const families = deliveredFamilies(growthAcross(slice));
    const total = (key: string) => families.find((f) => f.key === key)?.total ?? null;
    return { key: p.key, label: p.label, kind: "covered" as const, module: total("module"), cache: total("optimizer-cache") };
  });
  const said = periods.some((p) => p.kind === "short" || savedParts(p.module, p.cache) !== null);
  if (!said) return null;
  const whole: Record<string, ReadonlyArray<number | null>> = {};
  for (const g of series) whole[g.name] = g.data.slice(held[0]);
  const families = deliveredFamilies(growthAcross(whole));
  const total = (key: string) => families.find((f) => f.key === key)?.total ?? null;
  return { periods, heldFromMs, heldToMs, held: { module: total("module"), cache: total("optimizer-cache") } };
}

/**
 * The Overview's one line of recent history: the last 24 hours, or as much of
 * them as the log holds. The module's saving, else the optimizer's cache's;
 * null when neither is worth a line (as savedParts judges it) or the log has
 * no recent samples. Savings, recorded history, has the rest.
 */
export function recentLine(recent: NonNullable<ReturnType<typeof recentPeriods>>, nowMs: number): string | null {
  if (recent.heldToMs < nowMs - PERIOD_SLACK_MS) return null;
  const day = recent.periods.find((p) => p.key === "day");
  if (day === undefined) return null;
  const { module, cache } = day.kind === "covered" ? day : recent.held;
  const label = day.kind === "covered" ? day.label : `Last ${formatHistorySpan((recent.heldToMs - recent.heldFromMs) / 1000).replace(/^About /, "").replace(/^Under/, "under")}`;
  const worth = (f: DeliveredFigure | null): f is DeliveredFigure =>
    f !== null && f.counted && f.saved >= ALMOST_NOTHING_BYTES && f.percent !== null && f.percent >= ALMOST_NOTHING_PERCENT;
  if (worth(module)) return `${label}: ${formatBytes(module.saved)} saved (${formatShare(module.percent)}).`;
  if (worth(cache)) return `${label}: ${formatBytes(cache.saved)} saved from ${TERMS.optimizerCache}.`;
  return null;
}

/** The setting that bounds the statistics log, named where the log is too short for a period. */
export const LOG_SIZE_HINT =
  "A longer history needs a larger StatisticsLoggingMaxFileSizeKb: at the default 10-minute interval, 12 MB normally keeps at least a week, since a full log is cut to half its size.";

/**
 * One sentence per period: its figures, or, once for the periods a fresh log
 * is too short for, that it is and the setting that bounds it (the figures
 * over all it holds are the recorded history's own). A log without recent samples says so, in one sentence
 * for both periods when it covers neither.
 */
export function recentPeriodsText(
  recent: NonNullable<ReturnType<typeof recentPeriods>>,
  nowMs: number,
  /** The log was ended with the live counters (withLiveSample). */
  liveTail = false,
): Array<{ key: "day" | "week" | "both"; text: string }> {
  const stale = recent.heldToMs < nowMs - PERIOD_SLACK_MS;
  const shortText = (both: boolean) =>
    `the statistics log has no recent samples, so there ${both ? "are no figures for them" : "is no figure for it"}.`;
  const allShort = recent.periods.every((p) => p.kind === "short");
  if (stale && allShort) {
    return [{ key: "both", text: `${recent.periods.map((p, i) => (i === 0 ? p.label : p.label.toLowerCase())).join(" and ")}: ${shortText(true)}` }];
  }
  const lines: Array<{ key: "day" | "week" | "both"; text: string }> = [];
  // The live counters ended the log (withLiveSample): the figures run up to now.
  const toNow = liveTail ? ", up to now" : "";
  let shortSaid = false;
  for (const p of recent.periods) {
    if (p.kind === "covered") {
      const parts = savedParts(p.module, p.cache);
      lines.push({ key: p.key, text: parts === null ? `${p.label}${toNow}: nothing counted.` : `${p.label}${toNow}: ${parts}.` });
    } else if (stale) {
      lines.push({ key: p.key, text: `${p.label}: ${shortText(false)}` });
    } else if (!shortSaid) {
      shortSaid = true;
      const label = allShort ? "Last 24 hours and last 7 days" : p.label;
      lines.push({ key: allShort ? "both" : p.key, text: `${label}: the statistics log does not reach back that far. ${LOG_SIZE_HINT}` });
    }
  }
  return lines;
}

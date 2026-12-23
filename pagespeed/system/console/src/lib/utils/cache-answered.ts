// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * "What the cache answered": one figure per feature, each on its own base,
 * from one /stats_json read. Nothing pools the rows. The HTML cache's
 * figure is also the one the Overview line uses, so the two always agree.
 *
 * Counting: "served from the cache" is the lookup counters' served count
 * (`daemon_html_lookup_served_agent` + `_browser`), the same numerator the
 * hit rate uses, so every page that says it gives one figure. Where those
 * counters are all zero (AgentClassCounters off) it falls back to
 * `daemon_html_served_html`, which also counts HEAD answers. The base is the
 * agent-class counters (HTML 200 pages, once per request, HEAD not), less
 * the Markdown answers they also count (`daemon_markdown_served`), so it is
 * HTML pages only, as on the HTML cache page. A rate is clamped at 100%, and
 * when the pages served exceed the base (`overBase`) no rate is said at all:
 * the figure is then the pages served alone.
 */

import { formatClock, formatCount, formatShare } from "$lib/utils/format";
import { TERMS } from "$lib/data/terms";
import { inPlaceCounts, servedOptimizedText, type InPlaceCounts } from "$lib/utils/savings";

const n = (v: Record<string, unknown>, k: string): number => {
  const x = v[k];
  return typeof x === "number" && Number.isFinite(x) && x > 0 ? x : 0;
};
const sum = (v: Record<string, unknown>, keys: readonly string[]) => keys.reduce((a, k) => a + n(v, k), 0);

/** Below this many HTML pages answered the row gives counts, no percentage. */
export const MIN_PAGES_FOR_RATE = 20;

/** The HTML cache's figure: pages served from the cache over HTML pages answered. */
export interface HtmlCacheAnswered {
  served: number;
  /** 0 when the agent-class counters are off. */
  base: number;
  /** 0 to 100, clamped; null with no base. */
  percent: number | null;
  /** More pages were served from the cache than the base counts (HEAD answers): the rate would read as 100% of too few. */
  overBase: boolean;
  /** The four lookup counters: stored page served over looked up; null when they are all zero. */
  lookups: { served: number; total: number; percent: number } | null;
}

export function htmlCacheAnswered(vars: Record<string, unknown>): HtmlCacheAnswered {
  const lServed = sum(vars, ["daemon_html_lookup_served_agent", "daemon_html_lookup_served_browser"]);
  const lTotal = lServed + sum(vars, ["daemon_html_lookup_miss_agent", "daemon_html_lookup_miss_browser"]);
  const served = htmlPagesServed(vars);
  const classes = sum(vars, ["daemon_html_agent_class_c1", "daemon_html_agent_class_c3", "daemon_html_agent_class_c4"]);
  const base = Math.max(0, classes - n(vars, "daemon_markdown_served"));
  return {
    served,
    base,
    percent: base > 0 ? Math.min(100, (100 * served) / base) : null,
    overBase: base > 0 && served > base,
    lookups: lTotal > 0 ? { served: lServed, total: lTotal, percent: (100 * lServed) / lTotal } : null,
  };
}

/**
 * HTML pages served from the cache: the lookup counters' served count, the
 * hit rate's numerator; without them (all zero), the stored pages answered
 * less those answered as Markdown.
 */
export function htmlPagesServed(vars: Record<string, unknown>): number {
  const lookups = sum(vars, [
    "daemon_html_lookup_served_agent",
    "daemon_html_lookup_served_browser",
    "daemon_html_lookup_miss_agent",
    "daemon_html_lookup_miss_browser",
  ]);
  if (lookups > 0) return sum(vars, ["daemon_html_lookup_served_agent", "daemon_html_lookup_served_browser"]);
  return Math.max(0, n(vars, "daemon_html_served_html") - n(vars, "daemon_html_served_html_markdown_preference"));
}

/** The server reports an HTML cache at all: a daemon_html_* counter, or the breaker leaf. */
export function reportsHtmlCache(vars: Record<string, unknown>, breakerLeaf: boolean): boolean {
  return breakerLeaf || Object.keys(vars).some((k) => k.startsWith("daemon_html_"));
}

/** In-place optimization: files served from the cache (optimized or the stored original) over the requests it handled. */
export interface InPlaceAnswered {
  optimized: number;
  original: number;
  base: number;
  percent: number | null;
  /** "Served optimized" (optimized only), the Overview and Savings figure, on the same base. */
  optimizedPercent: number | null;
  /** Which counters the base is made of (see servedOptimizedText). */
  mode: InPlaceCounts["mode"];
}

/** The counts are inPlaceCounts', the ones "Served optimized" on Overview and Savings is made of. */
export function inPlaceAnswered(vars: Record<string, unknown>): InPlaceAnswered {
  const { optimized, original, origin, mode } = inPlaceCounts(vars);
  const base = optimized + original + origin;
  return {
    optimized,
    original,
    base,
    percent: base > 0 ? (100 * (optimized + original)) / base : null,
    optimizedPercent: base > 0 ? (100 * optimized) / base : null,
    mode,
  };
}

/** The module's HTTP cache: fresh hits over lookups, and the expired copies found. */
export interface FilesAnswered {
  hits: number;
  base: number;
  expired: number;
  percent: number | null;
}

/**
 * The optimizations still unfinished when their page's buffered output had
 * to be sent, of all that finished or missed: those resources were sent as
 * they were on that page, and the result was kept for the next request. Null
 * when none missed (or nothing was counted).
 */
export function deadlineText(vars: Record<string, unknown>): string | null {
  const missed = n(vars, "rewrite_cached_output_missed_deadline");
  const total = n(vars, "rewrite_cached_output_hits") + missed;
  if (missed === 0 || total === 0) return null;
  return `Optimizations that missed their page's deadline: ${formatCount(missed)} of ${formatCount(total)} (${formatShare((100 * missed) / total, 1)}). Those resources were sent as they were on that page, and the result was kept for the next request.`;
}

export function filesAnswered(vars: Record<string, unknown>): FilesAnswered {
  const hits = n(vars, "cache_hits");
  const base = hits + n(vars, "cache_misses");
  return { hits, base, expired: n(vars, "cache_expirations"), percent: base > 0 ? (100 * hits) / base : null };
}

export const SUMMARY_TEXT = {
  title: "What the cache answered",
  window: "since the web server started or reloaded",
  columns: ["Feature", "From the cache", "Out of"],
  optimizerHead: "Kept in the optimizer's cache",
  moduleHead: "Kept in the module's cache (FileCachePath)",
  htmlName: "HTML cache (experimental)",
  htmlLine: "Whole pages as the origin sent them. A stored page saves the trip to the origin. The module still rewrites it.",
  inPlaceName: TERMS.inPlaceOptimization,
  inPlaceLine: "Smaller CSS, JavaScript and images, made by the optimizer, and the originals it works from.",
  filesName: "Rewritten files and their inputs",
  filesFigure: "found fresh",
  noOptimizer: "No optimizer is configured on this server, so the HTML cache and the optimizer's cache are not in use.",
  noOptimizerInPlace:
    "In-place optimization runs in the module here: its files are kept in the rewrite cache and counted in " +
    "'Rewritten files and their inputs'.",
  htmlNotConnected: "Needs the optimizer, which is not connected.",
  inPlaceNotConnected: "Off: the optimizer is configured but not connected.",
  htmlOffHost: "Off on this host.",
  htmlOff: "Off.",
  htmlReportOnly: "Report only. Nothing is stored or served.",
  htmlNotServing: "Set to serve, but not serving.",
  htmlBreaker: (at: string | null) => (at === null ? "Stopped by its breaker." : `Stopped by its breaker at ${at}.`),
  seeWhy: "See why.",
  nothingServed: "Nothing served yet.",
  nothingLookedUp: "Nothing looked up yet.",
  notes: {
    units: "Each row is counted in its own unit, so the rows do not add up to one rate.",
    rewritten: "A page served from the cache is still rewritten, so it also uses the rewrite results.",
    inPlace:
      "The in-place row counts requests by a file's original URL. Rewritten .pagespeed. URLs are answered from the " +
      "rewrite cache and are not counted in it. Requests whose type was never learned are not counted.",
    restart: "These figures start again from zero when the web server restarts or reloads.",
    allHosts: "All hosts are counted, including those where the HTML cache is off.",
    perHostOff: "Per-host statistics are off, so these figures cover the whole server.",
  },
  mapNote: "Figures are in the table above.",
  inspectTitle: "Inspect a URL",
  changeTitle: "What to change",
  keptTitle: "How long each is kept",
  kept: [
    [
      "HTML cache pages",
      "While the origin's headers say the page is fresh, never longer than the maximum age setting. Within that " +
        "maximum, a page past its own lifetime may still be served for the grace period while it is refreshed; by " +
        "default to agents only.",
    ],
    [
      "Optimized files",
      "While the origin's file is fresh by its own headers, at most 24 hours (7 days for files marked immutable); 5 " +
        "minutes for CSS and JavaScript and 1 hour for images when the origin sends none. Never served stale.",
    ],
    ["Rewrite results", "Until a file they were made from expires or is purged."],
  ],
} as const;

/** What the optimizer is here: answering, configured but not answering, or not configured. */
export type OptimizerState = "in-use" | "not-usable" | "none";

/** The HTML cache's state on this console, as the Summary row says it. */
export type HtmlRowState =
  | { kind: "absent" }
  | { kind: "text"; text: string; muted: boolean; seeWhy: boolean }
  | { kind: "count"; text: string }
  | { kind: "rate"; percent: string; base: string; lookups: string | null };

export interface HtmlRowInput {
  vars: Record<string, unknown>;
  optimizer: OptimizerState;
  /** The configured DaemonHtmlCache mode; null when unread. */
  mode: "off" | "report-only" | "serve-variants" | "serve-cached-html" | null;
  wholeServer: boolean;
  /** The breaker leaf answered (the server has an HTML cache). */
  breakerLeaf: boolean;
  /** When the breaker tripped (epoch ms), or null; undefined when it is not tripped. */
  breakerTrippedAtMs?: number | null;
}

/** The HTML cache row, by the state table: the cell text takes the place of the figure and its base. */
export function htmlRow(input: HtmlRowInput): HtmlRowState {
  const { vars } = input;
  if (input.optimizer === "none" || !reportsHtmlCache(vars, input.breakerLeaf)) return { kind: "absent" };
  if (input.optimizer === "not-usable") return { kind: "text", text: SUMMARY_TEXT.htmlNotConnected, muted: true, seeWhy: false };
  const a = htmlCacheAnswered(vars);
  // The whole-server console counts every host: one host serving is enough to show the figure.
  const serving = input.mode === "serve-variants" || input.mode === "serve-cached-html" || (input.wholeServer && a.served > 0);
  if (input.mode === "report-only" && !serving) return { kind: "text", text: SUMMARY_TEXT.htmlReportOnly, muted: true, seeWhy: false };
  if (!serving) {
    return { kind: "text", text: input.wholeServer ? SUMMARY_TEXT.htmlOff : SUMMARY_TEXT.htmlOffHost, muted: true, seeWhy: false };
  }
  if (input.breakerTrippedAtMs !== undefined) {
    const at = input.breakerTrippedAtMs === null ? null : formatClock(input.breakerTrippedAtMs);
    return { kind: "text", text: SUMMARY_TEXT.htmlBreaker(at), muted: false, seeWhy: true };
  }
  if (a.base >= MIN_PAGES_FOR_RATE && a.served === 0) {
    return { kind: "text", text: SUMMARY_TEXT.htmlNotServing, muted: false, seeWhy: true };
  }
  // No base, or a base smaller than what was served: the pages served alone.
  if (a.base === 0 || a.overBase) return { kind: "count", text: `${formatCount(a.served)} pages served from the cache` };
  if (a.base < MIN_PAGES_FOR_RATE) return { kind: "count", text: `${formatCount(a.served)} of ${formatCount(a.base)} HTML pages answered` };
  return {
    kind: "rate",
    percent: formatShare(a.percent),
    base: `${formatCount(a.served)} of ${formatCount(a.base)} HTML pages answered`,
    lookups:
      a.lookups === null
        ? null
        : `HTML cache hit rate: ${formatShare(a.lookups.percent)} of ${formatCount(a.lookups.total)} pages looked up`,
  };
}

export type InPlaceRowState =
  | { kind: "absent" }
  | { kind: "text"; text: string; muted: boolean }
  | { kind: "rate"; percent: string; base: string; split: string };

export function inPlaceRow(vars: Record<string, unknown>, optimizer: OptimizerState): InPlaceRowState {
  if (optimizer === "none") return { kind: "absent" };
  if (optimizer === "not-usable") return { kind: "text", text: SUMMARY_TEXT.inPlaceNotConnected, muted: true };
  const a = inPlaceAnswered(vars);
  if (a.base === 0 || a.optimized + a.original === 0) return { kind: "text", text: SUMMARY_TEXT.nothingServed, muted: true };
  return {
    kind: "rate",
    percent: formatShare(a.percent),
    base: `${formatCount(a.optimized + a.original)} of ${formatCount(a.base)} ${servedOptimizedText(a.mode).of} by their original URL`,
    split:
      `${formatCount(a.optimized)} optimized (${formatShare(a.optimizedPercent)}, 'Served optimized' on Overview and ` +
      `Savings), ${formatCount(a.original)} as the stored original`,
  };
}

export type FilesRowState = { kind: "text"; text: string } | { kind: "rate"; percent: string; base: string };

export function filesRow(vars: Record<string, unknown>): FilesRowState {
  const a = filesAnswered(vars);
  if (a.base === 0) return { kind: "text", text: SUMMARY_TEXT.nothingLookedUp };
  return {
    kind: "rate",
    percent: formatShare(a.percent),
    // The HTTP cache's own lookups (cache_hits, cache_misses): not the rewrite results Storage counts.
    base: `${formatCount(a.hits)} of ${formatCount(a.base)} file lookups in the HTTP cache; found but expired: ${formatCount(a.expired)}`,
  };
}

/** Each row's sentence: its accessible name and the first line of its phone card. */
export function htmlRowSentence(row: HtmlRowState): string | null {
  return row.kind === "rate" ? `${SUMMARY_TEXT.htmlName}: ${row.percent} of HTML pages answered were served from the cache.` : null;
}

export function inPlaceRowSentence(row: InPlaceRowState): string | null {
  return row.kind === "rate"
    ? `${SUMMARY_TEXT.inPlaceName}: ${row.percent} of the file requests it handled were served from the cache.`
    : null;
}

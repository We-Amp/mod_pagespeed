// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The console's glossary: one name per thing, used by every page. A page
 * that names one of these imports it from here instead of spelling it out,
 * so a figure reads the same on Overview, Savings, Graphs and Optimizer status.
 * terms.test.ts holds the names each of these replaced and fails when one
 * comes back.
 */
export const TERMS = {
  /** The module's rewrite-time figure: bytes saved when a resource is optimized (inline scripts: on every page view; see REWRITE_TIME_NOTE). */
  rewriteTimeSavings: "Rewrite-time savings",
  /** What visitors received from the module's own rewriting: original bytes minus bytes sent, over the optimized responses sent. */
  savedByModule: "Saved by the module",
  /** What visitors received from responses the module answered from the optimizer cache, counted by the module. */
  savedByOptimizerCache: "Saved by the optimizer cache",
  /** The optimizer's own figure: transfer bytes saved on responses served from its cache, counted by the optimizer. */
  countedByOptimizer: "Counted by the optimizer",
  /** The share of requests answered with an optimized copy from the optimizer cache. */
  servedOptimized: "Served optimized",
  /** The share of HTML cache lookups that found a page to serve, and only that share. */
  htmlCacheHitRate: "HTML cache hit rate",
  /** The count of HTML pages served from the HTML cache, and its share of all HTML page requests. */
  servedFromCache: "Served from the cache",
  /** The whole-server console's control that narrows pages to one host (`lens=` in the address). */
  hostFilter: "Host filter",
  /** Where the optimizer keeps its optimized copies. */
  optimizerCache: "optimizer cache",
  /** The optimizer's list of the URLs it holds copies for. */
  urlIndex: "URL index",
  /** The state of a figure whose window is younger than WARMUP_MS. */
  tooEarly: "too early for figures",
  /** A URL the optimizer will not try again until a time passes. */
  onHold: "on hold",
  /** Shown while a read has not answered yet. */
  loading: "Loading…",
  /** The control after a failed read. */
  tryAgain: "Try again",
  /** The control that reads again on request. */
  refresh: "Refresh",
  /** The top bar while the web server does not answer. */
  notConnected: "Not connected",
} as const;

/** A term at the start of a sentence or a label: its first letter in capitals ("On hold"). */
export function capitalize(term: string): string {
  return term.charAt(0).toUpperCase() + term.slice(1);
}

/** One column set for every table of sizes. */
export const COLUMNS = {
  type: "Type",
  responses: "Responses",
  original: "Original",
  sent: "Sent",
  saved: "Saved",
  savedPercent: "Saved %",
} as const;

/** What each savings figure counts, in one sentence or two. */
export const DEFINITIONS = {
  savedByModule: "Bytes not sent because the module rewrote the resource. Counted on every response.",
  savedByOptimizerCache: "Bytes not sent because the response came from the optimizer cache. Counted on every response.",
  optimization: "Smaller files: recompressed images, minified CSS and JavaScript.",
  compression: "Stored gzip or brotli copies sent instead of uncompressed ones.",
  rewriteTimeSavings:
    "Counted once when a resource is first optimized, not per response. Not comparable with the two figures above.",
} as const;

/**
 * How the rewrite-time figure is counted. Stylesheets and images are counted
 * when they are first optimized; the optimized copy is then served from the
 * cache without being counted again. Inline scripts are minified again on
 * every page view that carries them, and counted each time, so the
 * JavaScript figure grows with traffic.
 */
export const REWRITE_TIME_NOTE =
  "Stylesheets, images and external scripts are counted when first optimized, not each time they are sent. " +
  "Inline scripts are minified again on every page view the module rewrites and counted each time, so their figure grows with traffic.";

/** The rewrite-time tables' note on the row that grows with every page view (see perViewRowKey). */
export const PER_VIEW_NOTE = {
  js: "JavaScript includes inline scripts, counted on every page view the module rewrites.",
  js_inline: "Inline scripts are counted on every page view the module rewrites; JavaScript is script files, counted when first optimized.",
} as const;

/** num_resource_fetch_failures in words: fetches for optimization without usable content, not only failed fetches. */
export const UNUSABLE_RESOURCES = "Resources the module could not use";

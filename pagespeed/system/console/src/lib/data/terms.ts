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
  /** What visitors received from responses the module answered from the optimizer's cache, counted by the module. */
  savedByOptimizerCache: "Saved by the optimizer's cache",
  /** The optimizer's own figure: transfer bytes saved on responses served from its cache, counted by the optimizer. */
  countedByOptimizer: "Counted by the optimizer",
  /** The share of requests answered with an optimized copy from the optimizer's cache. */
  servedOptimized: "Served optimized",
  /** The share of HTML cache lookups that found a page to serve, and only that share. */
  htmlCacheHitRate: "HTML cache hit rate",
  /** The count of HTML pages served from the HTML cache, and its share of the HTML pages answered. */
  servedFromCache: "Served from the cache",
  /** The HTML cache's whole: complete HTML responses with status 200 (see DEFINITIONS.htmlPagesAnswered). */
  htmlPagesAnswered: "HTML pages answered",
  /** The whole-server console's control that narrows pages to one host (`lens=` in the address). */
  hostFilter: "Host filter",
  /**
   * The two stores, each named for what owns it, in every sentence, heading
   * and label. The optimizer's cache holds the HTML cache's stored pages and
   * the in-place optimized files with their originals; the module's cache
   * holds rewrite results and rewritten files.
   */
  optimizerCache: "the optimizer's cache",
  moduleCache: "the module's cache",
  /** "From the cache" where the store is clear from the context; it never carries a rate. */
  theCache: "the cache",
  /** The three features, by the store that holds them. */
  inPlaceOptimization: "In-place optimization",
  rewriteCache: "Rewrite cache",
  /** What each feature keeps. */
  storedPage: "stored page",
  optimizedFiles: "optimized files",
  rewriteResults: "rewrite results",
  rewrittenFiles: "rewritten files",
  /** Each feature's figure, on its own base: pages and files are requests served. */
  pagesServedFromCache: "Pages served from the cache",
  filesServedFromCache: "Files served from the cache",
  /** The module's HTTP cache, read as a share of its lookups found and still fresh. */
  rewrittenFilesFoundFresh: "Rewritten files and their inputs: found fresh",
  /** The rewrite cache's shared-memory layer, read as a share of its lookups found. */
  rewriteCacheShmFound: "Rewrite cache, shared memory: found",
  /** A request the HTML cache does not look up for (cookie, authentication, method and the like). */
  notEligible: "Not eligible",
  /** A page stored after the origin answered it. */
  storedAfterFetch: "Stored after a fetch",
  /** The HTML pages of clients whose User-Agent names a known AI agent. */
  knownAiAgents: "Known AI agents (by User-Agent)",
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
  smallerBy: "Smaller by",
} as const;

/** A column's header where a phone keeps the table as a grid: the share columns ("Smaller by", "Saved %") as "%". */
export const COLUMNS_SHORT = {
  percent: "%",
} as const;

/** What each savings figure counts, in one sentence or two. */
export const DEFINITIONS = {
  savedByModule: "Bytes not sent because the module rewrote the resource. Counted on GET requests answered with status 200, Range requests excluded.",
  savedByOptimizerCache: "Bytes saved on CSS, JavaScript and image responses that were sent as an optimized copy from the optimizer's cache.",
  htmlPagesAnswered: "Complete HTML responses with status 200.",
} as const;

/**
 * Glossary lines, shown on About and as the tooltip of the term they define.
 * Option names are between backticks (codeSegments sets them in mono).
 */
export const GLOSSARY = {
  rewriteCache:
    "Rewrite cache: the module's cache. Its rewrite results are what the documentation calls the metadata cache; " +
    "by default they are kept in shared memory and in the cache file under `FileCachePath`.",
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

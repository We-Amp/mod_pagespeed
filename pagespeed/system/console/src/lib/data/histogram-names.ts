// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * Readable names for the module's histograms, shown above the raw name on
 * the Histograms page. Like the counter descriptions, the histogram list
 * carries names only, so the words are curated here. Every entry was
 * written from the place in the module that records the histogram; a
 * histogram whose meaning is not established that way has no entry and is
 * shown by its raw name alone.
 */

import { TERMS, capitalize } from "./terms";

export interface HistogramName {
  /** What is timed, in words. */
  name: string;
  /** A second line under the name, when the name alone would mislead. */
  note?: string;
}

/** The three stores the cache rows time, by the prefix of their histograms. */
const CACHE_LAYERS: Record<string, string> = {
  // The rewrite results' shared-memory cache (the first level). It holds the
  // property cache too: rewriter state, small, so the name stands.
  shm_cache: `${TERMS.rewriteCache}, shared memory`,
  // The rewrite results' second level in the cache file (the small-object
  // part); it holds the property cache too.
  file_cache_small: `${TERMS.rewriteCache}, cache file`,
  // The HTTP cache in the cache file: fetched inputs and the rewritten files.
  // Without the small-object part it holds the rewrite results as well; the
  // page then says so under the row (histogramPage).
  file_cache: `${capitalize(TERMS.rewrittenFiles)} and their inputs`,
};

/**
 * The page properties the module keeps per page, by cohort (property_cache.cc
 * names their statistics "pcache-cohorts-<cohort>"; the cohorts are set up in
 * system_caches.cc, SetupPcacheCohorts).
 */
const PROPERTY_COHORTS: Record<string, string> = {
  "pcache-cohorts-beacon_asked_css": "Page properties: style rule measurements asked for",
  "pcache-cohorts-beacon_asked_images": "Page properties: image measurements asked for",
  "pcache-cohorts-beacon_css": "Page properties: style rule beacon results",
  "pcache-cohorts-beacon_images": "Page properties: image beacon results",
  "pcache-cohorts-dom": "Page properties: page structure",
  "pcache-cohorts-dependencies_cohort": "Page properties: dependencies",
};

export const HISTOGRAM_NAMES: Readonly<Record<string, HistogramName>> = {
  // From the start of the parse to the end of the last flush (RewriteDriver).
  "Rewrite Latency Histogram": {
    name: "One page in the rewriter, first byte in to last byte out",
    note: "includes waiting for the rest of the page from the origin",
  },
  // The module's own fetcher for the resources it rewrites.
  http_fetch_latency_us: {
    name: "The module fetching a CSS, JavaScript or image file to rewrite (not a visitor's request)",
  },
  // Apache's HTML output filter, timed per call (mod_instaweb.cc, ScopedTimer
  // around the bucket loop); one page can take several calls.
  "Html Time us Histogram": {
    name: "The module's HTML filter, one call (Apache)",
    note: "a page is often handled in several calls",
  },
  // A request for a rewritten file by its .pagespeed. address, from the
  // start of the fetch to its end (resource_fetch.cc, HandleDone).
  "Pagespeed Resource Latency Histogram": {
    name: "A request for a rewritten file (its .pagespeed. address), start to end",
  },
  ...Object.fromEntries(
    Object.entries(CACHE_LAYERS).flatMap(([prefix, name]) => [
      [`${prefix}_hit_latency_us`, { name }],
      [`${prefix}_insert_latency_us`, { name }],
    ]),
  ),
  // The groups of a page that are in one cache are looked up with one request.
  ...Object.fromEntries(
    Object.entries(PROPERTY_COHORTS).flatMap(([prefix, name]) => [
      [`${prefix}_hit_latency_us`, { name, note: "until all groups of the page are read, which are requested together" }],
      [`${prefix}_insert_latency_us`, { name }],
    ]),
  ),
};

/** The HTML cache's served pages, both visitor classes, as one row. */
export const HTML_CACHE_SERVED = {
  key: "html-cache-served",
  parts: ["daemon_html_latency_served_agent_us", "daemon_html_latency_served_browser_us"],
  name: "Page from the HTML cache, rewrite included",
} as const;

/** The rows an operator reads first, in this order (a raw name, or the HTML cache row's key). */
export const START_HERE: readonly string[] = ["Rewrite Latency Histogram", "http_fetch_latency_us", HTML_CACHE_SERVED.key];

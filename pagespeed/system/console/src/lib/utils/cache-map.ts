// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The cache map: how a request is answered, as boxes and lines, and the same
 * content as a numbered list. The map holds no figure: nothing on it is to
 * scale, and the list is what a screen reader reads.
 */

/** Which features a server uses. Absent: the full map (About). */
export interface CacheMapInUse {
  /** The HTML cache is set to look up stored pages. */
  htmlCache: boolean;
  /** An optimizer is configured. */
  optimizer: boolean;
  /** In-place optimization is on. */
  inPlace: boolean;
}

export const CACHE_MAP_TITLE = "How the cache answers a request";
export const CACHE_MAP_CAPTION = "Not to scale.";
export const CACHE_MAP_FIGURES_NOTE = "Figures are in the table above.";
export const CACHE_MAP_NOT_IN_USE = "not in use on this server";
export const CACHE_MAP_IN_MODULE = "runs in the module on this server, without the optimizer's cache";

const FULL = [
  "An HTML page request is answered from a stored page when the HTML cache has one it may use for this request, and by the origin when it does not.",
  "Either way the module rewrites the page, and the web server compresses and sends it.",
  "While rewriting, the module looks up earlier rewrite results, by default in memory first, then on disk.",
  "A CSS, JavaScript or image request is answered with an optimized copy, or the stored original, when the optimizer's cache has one, and by the origin when it does not.",
  "Stored pages and optimized files are kept in the optimizer's cache. Rewrite results and rewritten files are kept in the module's cache.",
] as const;

/** How each part of the map is drawn for a server. */
export interface CacheMapLanes {
  /** The HTML cache's decision and its "yes" branch are live. */
  htmlCache: boolean;
  /** The in-place lane is live. */
  inPlace: boolean;
  /** The note beside the in-place lane's name, when it is muted. */
  inPlaceNote: string | null;
  /** The optimizer's box in the "Kept in" strip is live. */
  optimizerCache: boolean;
  /** That box's text. */
  optimizerCacheText: string;
}

/**
 * The lanes for a server. The HTML cache lane mutes only its decision: the
 * module still rewrites every page. The in-place lane follows the optimizer;
 * without one, in-place optimization (when on) runs in the module and the
 * lane's picture does not apply.
 */
export function cacheMapLanes(inUse?: CacheMapInUse): CacheMapLanes {
  const html = inUse ? inUse.htmlCache : true;
  const optimizer = inUse ? inUse.optimizer : true;
  const inModule = !optimizer && !!inUse?.inPlace;
  return {
    htmlCache: html,
    inPlace: optimizer,
    inPlaceNote: optimizer ? null : inModule ? CACHE_MAP_IN_MODULE : CACHE_MAP_NOT_IN_USE,
    optimizerCache: optimizer,
    optimizerCacheText:
      optimizer && !html
        ? "The optimizer's cache: optimized files"
        : "The optimizer's cache: stored pages and optimized files",
  };
}

/** The five sentences of "Read as text", for a server (absent: the full map). */
export function cacheMapSentences(inUse?: CacheMapInUse): string[] {
  const t: string[] = [...FULL];
  if (!inUse || inUse.htmlCache) return t;
  t[0] = "The HTML cache is not in use on this server, so the origin answers every HTML page request.";
  // "Either way" needs the two ways of the full map's first sentence.
  t[1] = "The module rewrites the page, and the web server compresses and sends it.";
  if (inUse.optimizer) {
    t[4] = "Optimized files are kept in the optimizer's cache. Rewrite results and rewritten files are kept in the module's cache.";
    return t;
  }
  t[3] = inUse.inPlace
    ? "No optimizer is configured, so in-place optimization runs in the module and keeps its files in the module's cache."
    : "No optimizer is configured, and in-place optimization is off.";
  t[4] = "Rewrite results and rewritten files are kept in the module's cache.";
  return t;
}

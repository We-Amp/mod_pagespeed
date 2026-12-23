// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Cache purging, as the Cache page says it. A URL that ends in "*" purges
 * the entire cache (the module treats it as a wildcard over everything),
 * so the page asks first, as it does for "Purge entire cache". What a purge
 * clears is said as the module does it today; the result line reports what
 * the module's answer says happened (its `rewrite`, `optimizer_cache` and
 * `cache_path` fields).
 */

import type { PurgeResponse, PurgeSetResponse, RawPurgeSetResponse } from "$lib/api/types";
import { formatClock } from "$lib/utils/format";
import { queryValuesHidden } from "$lib/utils/public-reader";

/** A purged URL and when it was purged; null when the time does not parse. */
export interface PurgedUrl {
  url: string;
  atMs: number | null;
}

/**
 * The raw purge set: "Global@date\nurl1@date\nurl2@date\n...". The global
 * line is the time of the last whole-cache purge; every other line keeps
 * its own time. The URLs are listed newest first (an unparsed time last).
 */
export function parsePurgeSet(raw: RawPurgeSetResponse): PurgeSetResponse {
  const result: PurgeSetResponse = queryValuesHidden(raw) ? { query_values_hidden: true } : {};
  const rawStr = raw.purge_set;
  if (typeof rawStr !== "string" || rawStr.length === 0) return result;

  const purged: PurgedUrl[] = [];
  for (const line of rawStr.split("\n")) {
    const atIdx = line.lastIndexOf("@");
    if (atIdx === -1) continue;
    const key = line.substring(0, atIdx);
    const ts = Date.parse(line.substring(atIdx + 1));
    if (key === "Global") {
      // The module writes 1 January 1970 for "never".
      if (!Number.isNaN(ts) && ts > 0) result.global_invalidation_timestamp_ms = ts;
    } else {
      purged.push({ url: key, atMs: Number.isNaN(ts) ? null : ts });
    }
  }
  if (purged.length > 0) {
    purged.sort((a, b) => (b.atMs ?? -Infinity) - (a.atMs ?? -Infinity));
    result.purged = purged;
    result.purge_set = purged.map((p) => p.url);
  }
  return result;
}

/** The "last purged" line: what it names, and when (null: never, if known). */
export interface LastPurge {
  label: string;
  atMs: number | null;
  /** Whether "never" is known: both the purge set and the statistics were read. */
  known: boolean;
  /** Said after the time: how the purge was made, when not from this console. */
  how: string;
}

/**
 * The last whole-cache purge, from the purge set's whole-cache time and the
 * module's `cache_flush_timestamp_ms`: the flush file's modification time,
 * read while purging is off (a purge from this console does not change it).
 * The later of the two is shown. A flush purges the entire cache: the rewrite
 * cache, and the HTML cache's stored pages, which follow the flush file's
 * time too. `statsRead`: the statistics answered; until they do, a purge set
 * without a whole-cache time does not mean "never".
 */
export function lastPurge(globalMs: number | null | undefined, flushMs: unknown, statsRead = true): LastPurge {
  const g = typeof globalMs === "number" && globalMs > 0 ? globalMs : null;
  const f = typeof flushMs === "number" && Number.isFinite(flushMs) && flushMs > 0 ? flushMs : null;
  if (f !== null && (g === null || f > g)) {
    return { label: "Entire cache last purged:", atMs: f, how: " (by the flush file)", known: true };
  }
  return { label: "Entire cache last purged:", atMs: g, how: "", known: g !== null || statsRead };
}

/** A purge of this text purges the entire cache: it ends in "*" ("*" alone included). */
export function purgesEntireCache(text: string): boolean {
  return text.trim().endsWith("*");
}

/** The question before purging a typed URL that ends in "*". */
export function wildcardConfirmText(text: string): string {
  return `"${text.trim()}" ends in *, which purges the entire cache, not only matching URLs. Continue?`;
}

/** Where the purge is made from, and what the server runs. */
export interface PurgeContext {
  /** The whole-server console (false: a per-host console). */
  wholeServer: boolean;
  /** No optimizer is configured: the optimizer's cache does not exist here. */
  noOptimizer: boolean;
  /**
   * Per-host console: the configured DaemonHtmlCache mode is serve-variants or
   * serve-cached-html (true), another mode (false), or not known (null).
   */
  hostServes: boolean | null;
  /** Purging the entire cache is blocked: nothing is said of a URL ending in *. */
  entireBlocked?: boolean;
}

export const PURGE_TEXT = {
  reachTitle: "What a purge clears",
  /** Until the page knows whether purging is on, and whether an optimizer is configured. */
  checking: "Checking whether purging is on…",
  always: "Purging a URL clears its rewritten copy and rewrite results.",
  /**
   * Whatever the HTML cache is set to do: removed where the optimizer's cache
   * can be reached, and never served again where it cannot.
   */
  optimizedFiles:
    "On every host that shares this console's cache path and uses the optimizer, it also clears the URL's optimized " +
    "files: a file stored before the purge is not served again.",
  whereServing:
    "Where the HTML cache is set to serve (DaemonHtmlCache serve-variants or serve-cached-html), it also clears the " +
    "stored page.",
  hostServes: "On this host the HTML cache is set to serve, so a purge also clears the stored page.",
  hostNotServing: "On this host the HTML cache is not set to serve, so it serves no stored page and a purge clears none.",
  cachePath:
    "A purge from this console reaches the hosts that share its cache path. For a host on another cache path, purge " +
    "from that host's console.",
  resultSays: "The result line says what was cleared.",
  reach: "A purge does not reach a CDN or a browser, and it takes one URL, not a pattern.",
  reachWildcard: "A URL ending in * purges the entire cache.",
  fieldHint: "One full URL, with http or https, as visitors request it.",
  allHint:
    "Clears the rewrite cache and stored pages for every host that shares this console's cache path. Optimized files " +
    "are not removed yet, but a file stored before the purge is not served again.",
  allHintNoOptimizer: "Clears the rewrite cache for every host that shares this console's cache path.",
  allConfirm:
    "Purge the entire cache? Rewritten files, rewrite results and stored pages are cleared, which adds load on the " +
    "origin until the cache refills. Optimized files are not removed yet, but a file stored before the purge is not " +
    "served again.",
  allConfirmNoOptimizer:
    "Purge the entire cache? Rewritten files and rewrite results are cleared, which adds load on the origin until " +
    "the cache refills.",
  /** Under the results and on the URL list. */
  urlListNote: "A purged URL can stay in the console's URL list for a while after the purge.",
} as const;

/** The paragraphs of "What a purge clears", in order. */
export function purgeReach(c: PurgeContext): string[] {
  const out: string[] = [PURGE_TEXT.always];
  if (!c.noOptimizer) {
    out.push(PURGE_TEXT.optimizedFiles);
    if (c.wholeServer || c.hostServes === null) out.push(PURGE_TEXT.whereServing);
    else out.push(c.hostServes ? PURGE_TEXT.hostServes : PURGE_TEXT.hostNotServing);
  }
  if (c.wholeServer) out.push(PURGE_TEXT.cachePath);
  out.push(PURGE_TEXT.resultSays);
  out.push(c.wholeServer && !c.entireBlocked ? `${PURGE_TEXT.reach} ${PURGE_TEXT.reachWildcard}` : PURGE_TEXT.reach);
  return out;
}

/** The hint under "URL to purge". */
export function purgeFieldHint(wholeServer: boolean, entireBlocked = false): string {
  return wholeServer && !entireBlocked ? `${PURGE_TEXT.fieldHint} ${PURGE_TEXT.reachWildcard}` : PURGE_TEXT.fieldHint;
}

/** The per-host console's line above the field. */
export function perHostPurgeLine(host: string): string {
  return `This console purges URLs of ${host}. Purge the entire cache from the whole-server console.`;
}

export function purgeAllHint(noOptimizer: boolean): string {
  return noOptimizer ? PURGE_TEXT.allHintNoOptimizer : PURGE_TEXT.allHint;
}

export function purgeAllConfirm(noOptimizer: boolean): string {
  return noOptimizer ? PURGE_TEXT.allConfirmNoOptimizer : PURGE_TEXT.allConfirm;
}

/** The result of one purge: its line, and whether it reads as a failure. */
export interface PurgeResult {
  text: string;
  ok: boolean;
}

const OPTIMIZER_WORDS: Readonly<Record<string, string>> = {
  cleared: "cleared",
  none_stored: "none stored",
  // Not removed (the optimizer's cache could not be reached, say): still
  // never served again, since a copy stored before the purge counts as purged.
  not_cleared: "not removed yet; a copy stored before this purge is not served again",
};

// A purge of everything: what is not removed yet is still never served again,
// since anything stored at or before the purge counts as purged.
const ENTIRE_WORDS: Readonly<Record<string, string>> = {
  cleared: "cleared",
  none_stored: "none stored",
  not_cleared: "not removed yet; a page stored before this purge is not served again",
};
const ENTIRE_FILES = "Optimized files: not removed yet; a file stored before this purge is not served again.";

/**
 * The result line, from what was typed, when, the module's answer and the
 * server. A URL purge reports the module's cache, then (with an optimizer)
 * the stored page and optimized files. A purge of the entire cache does not
 * use `cache_path`: the module answers "unknown" for it.
 */
export function purgeResult(text: string, atMs: number, reply: PurgeResponse, noOptimizer: boolean): PurgeResult {
  const t = text.trim();
  const reason = reply.error ?? reply.message ?? "";
  const failed = (): PurgeResult => ({ text: `Could not purge.${reason ? ` ${reason}` : ""}`, ok: false });
  // The optimizer's part failed: its reason, without the module's closing stop.
  const notCleared = (what: string) => `${what}: could not be cleared${reason ? `: ${reason.replace(/\.+$/, "")}` : ""}.`;
  const at = formatClock(atMs, false);
  if (purgesEntireCache(t)) {
    const typed = t === "*" ? "" : ` ("${t}" ends in *)`;
    // The rewrite cache was cleared, the stored pages were not: say both, as a failure.
    if (reply.rewrite === "cleared" && reply.optimizer_cache === "failed") {
      return {
        text:
          `Entire cache purged only in part at ${at}${typed}. Rewrite cache: cleared. ${notCleared("Stored pages")} ` +
          ENTIRE_FILES,
        ok: false,
      };
    }
    if (!reply.success || reply.error) return failed();
    const opened = `Entire cache purged at ${at}${typed}.`;
    if (noOptimizer) return { text: `${opened} Rewrite cache: cleared.`, ok: true };
    // The stored pages as the module answered for them; no answer claims nothing.
    const stored = reply.optimizer_cache ?? "not_cleared";
    const files = ENTIRE_FILES;
    return {
      text:
        stored === "cleared"
          ? `${opened} Rewrite cache and stored pages: cleared. ${files}`
          : `${opened} Rewrite cache: cleared. Stored pages: ${ENTIRE_WORDS[stored] ?? ENTIRE_WORDS.not_cleared}. ${files}`,
      ok: true,
    };
  }
  // The module's own part failed: nothing below can be claimed.
  if (reply.rewrite !== "cleared") return failed();
  if (reply.cache_path === "other") {
    // No claim that nothing was cleared: the same name can be an alias on this path.
    const where = `${t}: its host is on another cache path of this server. Purge it from that host's console.`;
    if (!noOptimizer && reply.optimizer_cache === "failed") {
      return { text: `${where} ${notCleared("Stored page and optimized files")}`, ok: false };
    }
    return { text: where, ok: true };
  }
  const first = `urged ${t} at ${at}. Rewritten copy and rewrite results: cleared.`;
  const opened = reply.cache_path === "unknown" ? `For hosts on this console's cache path: p${first}` : `P${first}`;
  if (noOptimizer) return { text: opened, ok: true };
  const optimizer = reply.optimizer_cache ?? "not_cleared";
  if (optimizer === "failed") return { text: `${opened} ${notCleared("Stored page and optimized files")}`, ok: false };
  return { text: `${opened} Stored page and optimized files: ${OPTIMIZER_WORDS[optimizer]}.`, ok: true };
}

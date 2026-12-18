// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * Cache purging, as the Caches page says it. A URL that ends in "*" purges
 * the entire cache (the module treats it as a wildcard over everything),
 * so the page asks first, as it does for "Purge entire cache". The copy
 * names the module's cache only: whether other stores are purged too is
 * not claimed.
 */

import type { PurgeSetResponse, RawPurgeSetResponse } from "$lib/api/types";
import { formatClock } from "$lib/utils/format";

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
  const result: PurgeSetResponse = {};
  const rawStr = raw.purge_set;
  if (typeof rawStr !== "string" || rawStr.length === 0) return result;

  const purged: PurgedUrl[] = [];
  for (const line of rawStr.split("\n")) {
    const atIdx = line.lastIndexOf("@");
    if (atIdx === -1) continue;
    const key = line.substring(0, atIdx);
    const ts = Date.parse(line.substring(atIdx + 1));
    if (key === "Global") {
      if (!Number.isNaN(ts)) result.global_invalidation_timestamp_ms = ts;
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

/** A purge of this text purges the entire cache: it ends in "*" ("*" alone included). */
export function purgesEntireCache(text: string): boolean {
  return text.trim().endsWith("*");
}

export const PURGE_ALL_HINT =
  "Every cached resource is fetched and optimized again. Expect extra load on the origin while the cache refills.";

export const PURGE_ALL_CONFIRM =
  "Purge the entire cache? Every cached resource is fetched and optimized again, which adds load on the origin until the cache refills.";

export const PURGE_FIELD_HINT = "Purges one URL from the module's cache. A URL ending in * purges the entire cache.";

/** The question before purging a typed URL that ends in "*". */
export function wildcardConfirmText(text: string): string {
  return `"${text.trim()}" ends in *, which purges the entire cache, not only matching URLs. Continue?`;
}

/** The line after a successful purge. Any text ending in "*" purged the entire cache, and says so. */
export function purgedText(text: string, atMs: number): string {
  const t = text.trim();
  if (t === "*") return `Purged the entire cache at ${formatClock(atMs)}.`;
  if (purgesEntireCache(t)) return `Purged the entire cache at ${formatClock(atMs)} ("${t}" ends in *).`;
  return `Purged ${t} at ${formatClock(atMs)}. It is fetched again on the next request.`;
}

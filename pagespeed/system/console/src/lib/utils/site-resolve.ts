// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The optimizer's cache may be partitioned by site: an entry is stored under
 * its URL, host, scheme and a per-site key. A pasted URL carries no site, so
 * its lookup misses on such a server. The URL index lists each host's rows
 * with their site, so one row of the host's list (limit 1) names it. Each
 * host is asked at most once per browser tab while the answer names a site;
 * the map lives for the session (module scope).
 */

import { isBusyAnswer } from "$lib/api/poller";
import type { CacheEntryKey, DaemonCacheUrlsResponse } from "$lib/api/types";
import { isValidSite } from "./urls-api";

/** What one list read says about a host's site. */
export type SiteResolution =
  /** The host's rows carry this site. */
  | { kind: "site"; site: string }
  /** The host's rows carry no site: the cache is not partitioned by site, so the key is complete. */
  | { kind: "unpartitioned" }
  /** The index has no row for the host. */
  | { kind: "none" }
  /** The list leaf is one-at-a-time on the server: try again later, never read as "no record". */
  | { kind: "busy" }
  /** The read failed or was refused. */
  | { kind: "failed" };

export type ListReader = (host: string) => Promise<DaemonCacheUrlsResponse>;

const known = new Map<string, string>();

/** The site the list named for `host` earlier in this session, if any. */
export function knownSite(host: string): string | undefined {
  return known.get(host);
}

/** For tests: forget every host. */
export function forgetSites(): void {
  known.clear();
  resolved.clear();
}

/**
 * The site of `key`'s host, from one row of the URL index (`read` asks for
 * one host's rows, limit 1). A row whose `url` matches the key wins; else
 * the first row of that host.
 */
export async function resolveSite(key: CacheEntryKey, read: ListReader): Promise<SiteResolution> {
  const cached = known.get(key.host);
  if (cached !== undefined) return { kind: "site", site: cached };
  let reply: DaemonCacheUrlsResponse;
  try {
    reply = await read(key.host);
  } catch (e) {
    return e instanceof Error && isBusyAnswer(e) ? { kind: "busy" } : { kind: "failed" };
  }
  const rows = Array.isArray(reply?.urls) ? reply.urls : [];
  const ofHost = rows.filter((r) => r !== null && typeof r === "object" && r.hostname === key.host);
  const row = ofHost.find((r) => r.url === key.url) ?? ofHost[0];
  if (row === undefined) return { kind: "none" };
  if (!isValidSite(row.site)) return { kind: "unpartitioned" };
  known.set(key.host, row.site);
  return { kind: "site", site: row.site };
}

/** The key with its site, when resolution found one; else the key as it was. */
export function withSite(key: CacheEntryKey, resolution: SiteResolution): CacheEntryKey {
  return resolution.kind === "site" ? { ...key, site: resolution.site } : key;
}

/**
 * Addresses whose site this console filled in from the host (not from the
 * index row of the URL itself): such a key says nothing about whether the
 * index lists the URL. Kept for the session, like the host map.
 */
const resolved = new Set<string>();

export function markResolved(href: string): void {
  resolved.add(href);
}

export function wasResolved(href: string): boolean {
  return resolved.has(href);
}

/**
 * The way back of a URL's page survives the one address rewrite that adds
 * the site (location.replace starts a fresh history state): the page that
 * rewrites stores it here, the page that mounts next reads and deletes it.
 */
const URL_BACK_KEY = "ps-console-url-back";

export function stashUrlBack(urlBack: string): void {
  try {
    sessionStorage.setItem(URL_BACK_KEY, urlBack);
  } catch {
    // Storage refused: the way back falls back to the page's default.
  }
}

export function takeUrlBack(): string | null {
  try {
    const value = sessionStorage.getItem(URL_BACK_KEY);
    if (value !== null) sessionStorage.removeItem(URL_BACK_KEY);
    return value;
  } catch {
    return null;
  }
}

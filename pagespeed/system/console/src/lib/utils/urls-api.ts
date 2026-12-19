// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import type {
  CacheEntryKey,
  DaemonCacheUrlsResponse,
  DaemonCooldownEntry,
} from "$lib/api/types";
import { normalizeLensHost } from "./host-lens";

/**
 * "traffic": the hosts the optimizer served most first (its serves per
 * host), then by URL, so a site's real pages lead the list rather than a
 * test host that happens to hold many entries. The default.
 */
export type UrlSortKey = "traffic" | "url" | "host" | "variants";
export interface UrlSortState {
  key: UrlSortKey;
  asc: boolean;
}
export const DEFAULT_URL_SORT: UrlSortState = { key: "traffic", asc: true };

export interface UrlRow {
  key: CacheEntryKey | null; // null: the entry cannot be opened (bad host/scheme/path)
  /** Unique within one built page (position + display): duplicate entries key safe. */
  rowKey: string;
  display: string; // "https://www.example.test/hero.png"
  /** The display's scheme and host part, "https://www.example.test"; the rest is the path. */
  origin: string;
  host: string;
  variants: number;
  cooldown: DaemonCooldownEntry | null;
}

export interface PageWindow {
  from: number; // 1-based first row of the page; 0 when empty
  to: number; // 1-based last row shown
  total: number | null; // null when the daemon's total is missing/garbage
  hasMore: boolean;
}

/**
 * What the list is, said on its page and on every link to it: the
 * optimizer's index of the URLs it has seen, not a listing of the cache.
 */
export const URL_LIST_SUMMARY = "URLs the optimizer has seen since it started.";

/** One page of the index is 50 rows; the module caps `limit` at 500. */
export const URLS_PAGE_SIZE = 50;

/**
 * The module's `url` rule: the origin-form path + query the module
 * records — a leading "/", at most 2048 bytes, printable ASCII (0x21–0x7E)
 * only, no "#". A value that fails it would be a 400 from the module.
 */
export function isValidEntryPath(url: string): boolean {
  if (url.length === 0 || url.length > 2048 || url[0] !== "/") return false;
  for (let i = 0; i < url.length; i++) {
    const c = url.charCodeAt(i);
    if (c < 0x21 || c > 0x7e || c === 0x23 /* # */) return false;
  }
  return true;
}

const SITE_RE = /^[0-9a-f]{64}$/;

/** The optimizer's per-site namespace: exactly 64 lowercase hex characters. */
export function isValidSite(site: unknown): site is string {
  return typeof site === "string" && SITE_RE.test(site);
}

const HOST_RE = /^[A-Za-z0-9._:[\]-]{1,253}$/;

/** A CacheEntryKey from untrusted parts, or null when any part is unusable. */
export function entryKey(
  url: unknown,
  host: unknown,
  scheme: unknown,
  site?: unknown,
): CacheEntryKey | null {
  if (typeof url !== "string" || !isValidEntryPath(url)) return null;
  if (typeof host !== "string" || !HOST_RE.test(host)) return null;
  if (scheme !== "http" && scheme !== "https") return null;
  // An unusable site is dropped, not fatal: the key then behaves as unsited.
  if (isValidSite(site)) return { url, host, scheme, site };
  return { url, host, scheme };
}

/** "https://www.example.test/hero.png" — for headings, filters and alt text. */
export function displayUrl(key: CacheEntryKey): string {
  return `${key.scheme}://${key.host}${key.url}`;
}

/**
 * The detail route for an entry: path + query, host and scheme (and the
 * site, when known) as hash parameters. `fromIndex` marks a link written
 * from the URL index's own row for the URL (`from=index`): the address then
 * says, across a reload or when shared, that the index lists this URL under
 * this key. A key the console completed, or an address someone typed, has
 * no marker.
 */
export function detailHref(key: CacheEntryKey, options: { fromIndex?: boolean } = {}): string {
  const params = new URLSearchParams({ url: key.url, host: key.host, scheme: key.scheme });
  if (key.site !== undefined) params.set("site", key.site);
  if (options.fromIndex === true) params.set("from", "index");
  return `#/urls/detail?${params.toString()}`;
}

/** The detail address came from the URL index's own row for the URL (see detailHref). */
export function isFromIndex(params: URLSearchParams): boolean {
  return params.get("from") === "index";
}

/** The detail route's entry, or null when any of the three is missing or invalid. */
export function parseDetailKey(params: URLSearchParams): CacheEntryKey | null {
  return entryKey(params.get("url"), params.get("host"), params.get("scheme"), params.get("site"));
}

/**
 * Splits a full URL (the Cache lookup's, an operator's paste) into the
 * entry the optimizer would hold for it, with the URL API — which
 * canonicalizes as the module does: lowercase host without port,
 * percent-encoded path, "/" for an empty path.
 */
export function entryKeyFromAbsoluteUrl(absolute: string): CacheEntryKey | null {
  let parsed: URL;
  try {
    parsed = new URL(absolute);
  } catch {
    return null;
  }
  const scheme = parsed.protocol.replace(/:$/, "");
  return entryKey(`${parsed.pathname || "/"}${parsed.search}`, parsed.hostname, scheme);
}

/** A page of the whole-server console next to the built-in per-vhost admin
 * path (a prefixed mount included); null when the admin path is renamed
 * (then no link is shown), and null for a path that would not stay on this
 * host (one a browser reads as another host, such as "//other.test/...").
 * `hash` is the route, e.g. "#/urls". */
export function globalConsoleHref(basePath: string, hash: string): string | null {
  if (!/\/pagespeed_admin$/.test(basePath)) return null;
  const path = `${basePath.replace(/pagespeed_admin$/, "pagespeed_global_admin")}/`;
  return sameHostPath(path) ? `${path}${hash}` : null;
}

/**
 * A path that, as an href, stays on the host it names: a path from the
 * page's own address has one leading "/" and resolves on the same origin;
 * an absolute http(s) address names its host itself.
 */
export function sameHostPath(path: string): boolean {
  if (/^https?:\/\/[^/\\]/i.test(path)) return true;
  if (!path.startsWith("/") || path.startsWith("//") || path.startsWith("/\\")) return false;
  const here = "https://console.invalid";
  try {
    return new URL(path, here).origin === here;
  } catch {
    return false;
  }
}

/** The whole-server console's URLs page next to the built-in per-vhost
 * admin path; null when the admin path is renamed (then no link is shown). */
export function globalConsoleUrlsHref(basePath: string): string | null {
  return globalConsoleHref(basePath, "#/urls");
}

const asCount = (value: unknown): number =>
  typeof value === "number" && Number.isInteger(value) && value >= 0 ? value : 0;

const cooldownKey = (url: unknown, host: unknown, scheme: unknown): string =>
  `${typeof scheme === "string" ? scheme : ""}://${typeof host === "string" ? host : ""}${
    typeof url === "string" ? url : ""
  }`;

/**
 * The rows of one page of the index, joined with the cooldown list on the
 * full entry key (scheme + host + path), then filtered and sorted
 * CLIENT-SIDE on this page only (server-side filter/sort does not exist
 * upstream; the page says so). `lensHost`: only that host's rows, compared
 * exactly after the lens's own normalization -- the index is asked for that
 * host alone, and this keeps a previous host's page or an answer that
 * ignored the request from showing other hosts.
 */
export function buildUrlRows(
  body: DaemonCacheUrlsResponse | undefined,
  cooldowns: DaemonCooldownEntry[],
  search: string,
  sort: UrlSortState,
  lensHost: string | null = null,
  /** Responses the optimizer served per host (normalized host name), for the "traffic" order. */
  hostServes: ReadonlyMap<string, number> = new Map(),
): UrlRow[] {
  const entries = Array.isArray(body?.urls) ? body.urls : [];
  const cooldownByKey = new Map<string, DaemonCooldownEntry>();
  for (const entry of cooldowns) {
    if (entry && typeof entry.url === "string") {
      cooldownByKey.set(cooldownKey(entry.url, entry.hostname, entry.scheme), entry);
    }
  }
  let rows: UrlRow[] = [];
  for (const entry of entries) {
    if (entry === null || typeof entry !== "object") continue;
    if (typeof entry.url !== "string" || entry.url.length === 0) continue;
    const host = typeof entry.hostname === "string" ? entry.hostname : "";
    if (lensHost !== null && normalizeLensHost(host) !== lensHost) continue;
    const scheme = entry.scheme === "http" || entry.scheme === "https" ? entry.scheme : "";
    const origin = `${scheme}://${host}`;
    const display = `${origin}${entry.url}`;
    rows.push({
      key: entryKey(entry.url, host, scheme, entry.site),
      rowKey: `${rows.length}:${display}`,
      display,
      origin,
      host,
      variants: asCount(entry.alternate_count),
      cooldown: cooldownByKey.get(cooldownKey(entry.url, host, scheme)) ?? null,
    });
  }
  const query = search.trim().toLowerCase();
  if (query) {
    rows = rows.filter(
      (row) =>
        row.display.toLowerCase().includes(query) ||
        row.host.toLowerCase().includes(query),
    );
  }
  const served = (host: string) => hostServes.get(normalizeLensHost(host) ?? "") ?? 0;
  rows.sort((a, b) => {
    if (sort.key === "traffic") {
      const cmp = served(b.host) - served(a.host);
      if (cmp !== 0) return cmp;
      return a.host.localeCompare(b.host) || a.display.localeCompare(b.display);
    }
    if (sort.key === "variants") {
      const cmp = a.variants - b.variants;
      // Equal counts keep a stable, readable url order in both directions.
      if (cmp === 0) return a.display.localeCompare(b.display);
      return sort.asc ? cmp : -cmp;
    }
    const av = sort.key === "host" ? a.host : a.display;
    const bv = sort.key === "host" ? b.host : b.display;
    const cmp = av.localeCompare(bv);
    return sort.asc ? cmp : -cmp;
  });
  return rows;
}

export function nextUrlSortState(current: UrlSortState, key: UrlSortKey): UrlSortState {
  if (current.key === key) return { key, asc: !current.asc };
  return { key, asc: key !== "variants" };
}

export function pageWindow(
  body: DaemonCacheUrlsResponse | undefined,
  requestedOffset: number,
  rowsOnPage: number,
): PageWindow {
  const total =
    typeof body?.total === "number" && Number.isInteger(body.total) && body.total >= 0
      ? body.total
      : null;
  return {
    from: rowsOnPage === 0 ? 0 : requestedOffset + 1,
    to: requestedOffset + rowsOnPage,
    total,
    hasMore: body?.has_more === true,
  };
}

/** The list's view as the address carries it: page offset and filter text. */
export interface UrlsView {
  offset: number;
  q: string;
}

/** The view an address names; anything missing or malformed is the default. */
export const urlsViewFromParams = (params: URLSearchParams): UrlsView => ({
  offset: Math.max(0, Math.floor(Number(params.get("offset"))) || 0),
  q: params.get("q") ?? "",
});

/** The address parameters for a view; a default part is left out. */
export const urlsViewParams = ({ offset, q }: UrlsView): Record<string, string | null> => ({
  offset: offset > 0 ? String(offset) : null,
  q: q || null,
});

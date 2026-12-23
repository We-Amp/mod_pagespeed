// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import type {
  CacheEntryKey,
  DaemonCacheUrlsResponse,
  DaemonCooldownEntry,
} from "$lib/api/types";
import { normalizeLensHost } from "./host-lens";
import { isBusyAnswer } from "$lib/api/poller";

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
  key: CacheEntryKey | null; // null: the entry cannot be opened (bad host/scheme/path, hidden query)
  /** The optimizer hid the query values: this is a public console. */
  queryHidden: boolean;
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
  total: number; // the rows of the list (after the filter)
  hasMore: boolean;
}

/**
 * What the list is, said on its page and on every link to it: the
 * optimizer's index of the URLs it holds copies for, not a listing of the cache.
 */
export const URL_LIST_SUMMARY = "URLs the optimizer holds copies for.";

/** The list shows 50 rows a page. */
export const URLS_PAGE_SIZE = 50;

/** The index is read whole, in reads of the module's largest page (500 rows)... */
export const URLS_READ_SIZE = 500;
/** ...up to this many rows; filter and sort then cover the rows read. */
export const URLS_INDEX_CAP = 2000;

/** The index as read for the list: every row up to the cap, and whether that is all of it. */
export interface WholeIndex extends DaemonCacheUrlsResponse {
  /** False when the cap stopped the read before the index's end. */
  complete: boolean;
  /** True when a busy optimizer stopped the read before the index's end (complete is then false). */
  busy?: boolean;
}

/** How long a later read waits before it asks again after a busy answer. */
export const BUSY_RETRY_MS = 500;

/**
 * Reads the index page after page until it ends or `cap` rows are read,
 * so the list's filter and sort cover the whole index, not one page.
 * The next read starts where the optimizer says (next_offset), or after
 * the rows read when it says nothing; a read that adds no rows ends it,
 * and a next offset that does not move on ends it as not complete. A first answer that is not a list is passed on as it is.
 * The optimizer admits one index read at a time: a later read that is
 * answered busy is asked once more after `retryMs`, and when it is busy
 * again what was read is the answer, marked not complete and busy. A busy
 * first read is passed on, as any failure is.
 */
export async function readWholeIndex(
  read: (offset: number, limit: number) => Promise<DaemonCacheUrlsResponse>,
  cap: number = URLS_INDEX_CAP,
  size: number = URLS_READ_SIZE,
  retryMs: number = BUSY_RETRY_MS,
): Promise<WholeIndex> {
  const urls: NonNullable<DaemonCacheUrlsResponse["urls"]> = [];
  // Entries of earlier reads: an index that changes while it is read can
  // shift a row into the next read, and it is listed once.
  const seen = new Set<string>();
  const keyOf = (e: unknown) =>
    e !== null && typeof e === "object" ? JSON.stringify([(e as Record<string, unknown>).scheme, (e as Record<string, unknown>).hostname, (e as Record<string, unknown>).url, (e as Record<string, unknown>).site]) : "";
  let offset = 0;
  let first = true;
  let last: DaemonCacheUrlsResponse = {};
  const busyOnce = (e: unknown) => e instanceof Error && isBusyAnswer(e);
  for (;;) {
    let body: DaemonCacheUrlsResponse;
    try {
      body = await read(offset, size);
    } catch (e) {
      if (first || !busyOnce(e)) throw e;
      await new Promise((resolve) => setTimeout(resolve, retryMs));
      try {
        body = await read(offset, size);
      } catch (again) {
        if (!busyOnce(again)) throw again;
        return { ...last, urls, offset: 0, has_more: true, complete: false, busy: true };
      }
    }
    last = body;
    if (first && (body === null || typeof body !== "object" || !Array.isArray(body.urls))) {
      return { ...(body ?? {}), complete: true };
    }
    const page = Array.isArray(body?.urls) ? body.urls : [];
    // Rows with a hidden query can look the same and be different entries.
    const fresh = first ? page : page.filter((e) => e?.query_masked === true || !seen.has(keyOf(e)));
    first = false;
    for (const e of page) seen.add(keyOf(e));
    urls.push(...fresh);
    if (body?.has_more !== true || page.length === 0) return { ...body, urls, offset: 0, has_more: false, complete: true };
    // A read with nothing new does not move on: what was read is all there is.
    if (fresh.length === 0) return { ...body, urls, offset: 0, has_more: true, complete: false };
    if (urls.length >= cap) return { ...body, urls, offset: 0, has_more: true, complete: false };
    const raw = body.next_offset;
    const said = typeof raw === "number" && Number.isInteger(raw) && raw >= 0;
    // A next offset that does not move on cannot be followed: what was read is all there is.
    if (said && raw <= offset) return { ...body, urls, offset: 0, has_more: true, complete: false };
    offset = said ? raw : offset + page.length;
  }
}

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
 * The rows of the index as read (readWholeIndex), joined with the cooldown
 * list on the full entry key (scheme + host + path), then filtered and
 * sorted here (the index has no filter or order of its own). `lensHost`: only that host's rows, compared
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
    const queryHidden = entry.query_masked === true;
    rows.push({
      key: queryHidden ? null : entryKey(entry.url, host, scheme, entry.site),
      queryHidden,
      rowKey: `${rows.length}:${display}`,
      display,
      origin,
      host,
      variants: asCount(entry.alternate_count),
      cooldown: queryHidden ? null : (cooldownByKey.get(cooldownKey(entry.url, host, scheme)) ?? null),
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

/**
 * The phone's "Sort by" choices: each order the header buttons and the
 * page's state can give, named in words. The host orders are offered with
 * the Host column, and also while one is in force after the column went
 * (a host filter set), so the control never shows a blank choice.
 */
export function urlSortChoices(showHost: boolean, sort: UrlSortState): Array<{ value: string; label: string }> {
  return [
    { value: "traffic:asc", label: "Host (busiest first), then URL" },
    { value: "url:asc", label: "URL, A to Z" },
    { value: "url:desc", label: "URL, Z to A" },
    ...(showHost || sort.key === "host"
      ? [
          { value: "host:asc", label: "Host, A to Z" },
          { value: "host:desc", label: "Host, Z to A" },
        ]
      : []),
    { value: "variants:desc", label: "Stored entries, most first" },
    { value: "variants:asc", label: "Stored entries, fewest first" },
  ];
}

/** The choice that names `sort`: the traffic order has one direction, whatever the state says. */
export function urlSortChoiceValue(sort: UrlSortState): string {
  return sort.key === "traffic" ? "traffic:asc" : `${sort.key}:${sort.asc ? "asc" : "desc"}`;
}

export function nextUrlSortState(current: UrlSortState, key: UrlSortKey): UrlSortState {
  if (current.key === key) return { key, asc: !current.asc };
  return { key, asc: key !== "variants" };
}

/** The index's own total, when it is a count. */
export function indexTotal(body: DaemonCacheUrlsResponse | undefined): number | null {
  return typeof body?.total === "number" && Number.isInteger(body.total) && body.total >= 0 ? body.total : null;
}

/** The first row of the page that holds `offset`, kept inside the list (the last page when past its end). */
export function pageStart(offset: number, rows: number, size: number = URLS_PAGE_SIZE): number {
  if (rows <= 0) return 0;
  const clamped = Math.min(Math.max(0, Math.floor(offset)), rows - 1);
  return clamped - (clamped % size);
}

/** The window of a list of `rows` rows from `start`, a page at a time. */
export function pageWindow(start: number, rows: number, size: number = URLS_PAGE_SIZE): PageWindow {
  const shown = Math.max(0, Math.min(size, rows - start));
  return {
    from: shown === 0 ? 0 : start + 1,
    to: start + shown,
    total: rows,
    hasMore: start + size < rows,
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

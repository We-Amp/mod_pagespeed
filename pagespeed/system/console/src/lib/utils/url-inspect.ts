// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * "Inspect a URL": the operator pastes a URL and the console answers why it
 * is, or is not, optimized. The answer has two halves. The module's half
 * (its cache lookup, a link to its log entries naming the URL, the usual reasons)
 * stands on every console; the optimizer's half (its record of the URL, a
 * cooldown, its log) is the whole-server console's. Everything here is
 * plain data: the page renders it as text, never as markup.
 */

import { ApiError } from "$lib/api/client";
import type { CacheEntryKey, CacheEntryResponse, DaemonCooldownEntry } from "$lib/api/types";
import { DOCS, WEBSITE_HOST } from "$lib/data/product-facts-console";
import { routes } from "$lib/routes";
import { parseHash } from "./hash-route";
import { cooldownReasonLabel, errorCode, NO_OPTIMIZER_CONFIGURED } from "./daemon";
import { formatBytes, formatSpan } from "./format";
import { describeLoadError } from "./load-error";
import { DUE_TO_LOAD, LOAD_MIN_COUNT, LOAD_MIN_SHARE, loadSkips, NOT_OPTIMIZED, reasonLogsHref, reasonRows, type Reason } from "./not-optimized";
import type { Dialect } from "./dialect";
import { qualityTier, savingsPercent } from "./quality";
import type { VariantRow } from "./url-detail";
import { isOptimizedVariant, onlyCompressedCopies, textRewrite, type UrlStatus } from "./url-status";
import { detailHref, displayUrl, entryKeyFromAbsoluteUrl } from "./urls-api";
import { hasHiddenQuery } from "$lib/utils/public-reader";

// ── The pasted URL ───────────────────────────────────────────────────

export type InspectTarget =
  | { ok: true; key: CacheEntryKey; href: string }
  | { ok: false; message: string };

/** What the form says when the text is not a URL the console can look up. */
export const INSPECT_INPUT_HELP = "Enter a URL with its host, for example https://www.example.com/page.";

/** "www.example.com/page", also with a port: a dotted name, then a path. */
const HOST_AND_PATH = /^(?:[a-z0-9](?:[a-z0-9-]*[a-z0-9])?\.)+[a-z][a-z0-9-]*[a-z0-9](?::\d{1,5})?\/\S*$/i;

/**
 * The pasted text as the URL's inspect page: a full http(s) URL, or a host
 * name with a path, which is taken as https (the page shows the scheme it
 * looked up). The host is never guessed: "/a.png", "hero.png" and a name
 * alone are refused, since a file name and a host name look the same. Surrounding whitespace is dropped; a fragment never reaches
 * the server and is ignored.
 */
export function inspectTarget(text: string): InspectTarget {
  const typed = text.trim();
  const key = entryKeyFromAbsoluteUrl(HOST_AND_PATH.test(typed) ? `https://${typed}` : typed);
  return key === null ? { ok: false, message: INSPECT_INPUT_HELP } : { ok: true, key, href: detailHref(key) };
}

/** The Logs page narrowed to the entries that name the URL, at every level. */
export function logsHrefFor(key: CacheEntryKey, source: "module" | "optimizer"): string {
  const params = new URLSearchParams({ source, level: "debug", q: displayUrl(key) });
  return `#/logs?${params.toString()}`;
}

/**
 * The inspect page of a URL found in a log line; null when it is not one
 * the console can look up, or is a page of the product's own website (the
 * documentation link in a message is never the operator's URL).
 */
export function inspectHrefForLink(href: string): string | null {
  if (hasHiddenQuery(href)) return null;
  const key = entryKeyFromAbsoluteUrl(href);
  // The website answers at both its name and www.: compare without the www.
  const bare = (host: string) => host.toLowerCase().replace(/^www\./, "");
  return key === null || bare(key.host) === bare(WEBSITE_HOST) ? null : detailHref(key);
}

/**
 * The way back from a URL's page: the address the reader came from, with
 * the view it had (a list's page and filter, a Logs search), when that was
 * another page of the console; otherwise the page it lives under on this
 * console (URLs, or Overview on a per-host console).
 */
export function wayBack(previous: string, isGlobal: boolean): { href: string; label: string } {
  const path = parseHash(previous || "#/").path;
  const from = path === "#/urls/detail" ? undefined : routes.find((r) => r.path === path);
  const route = from ?? routes.find((r) => r.path === (isGlobal ? "#/urls" : "#/overview"));
  // Both fallbacks are routes of the table.
  return { href: from ? previous : route!.path, label: route!.title ?? route!.label };
}

/**
 * The URL's page on its own host's console, from the whole-server console
 * at the built-in path; null when that path is renamed (the host's is then
 * not known) or the host is not one an address can hold. `here` is this
 * console's address: a server on another port has its sites there too.
 */
export function hostConsoleHref(basePath: string, key: CacheEntryKey, here: { protocol: string; port: string }): string | null {
  if (!/\/pagespeed_global_admin$/.test(basePath) || !/^https?$/.test(key.scheme)) return null;
  const port = here.protocol === `${key.scheme}:` && here.port !== "" ? `:${here.port}` : "";
  try {
    const url = new URL(`${key.scheme}://${key.host}${port}`);
    if (url.hostname !== key.host.toLowerCase() || url.pathname !== "/") return null;
    const { site: _site, ...unsited } = key;
    return `${url.origin}${basePath.replace(/pagespeed_global_admin$/, "pagespeed_admin")}/${detailHref(unsited)}`;
  } catch {
    return null;
  }
}

// ── The module's half ────────────────────────────────────────────────

export type ModuleLookupKind =
  | "current"
  | "not-current"
  | "original-url"
  | "other-host"
  | "other-settings"
  | "only-site"
  | "host-not-configured"
  | "site-not-active"
  | "no-answer";

export interface ModuleLookup {
  kind: ModuleLookupKind;
  /** One sentence for the operator. */
  text: string;
  /** What a current result says it did: an optimized rewrite, the original kept, or nothing (null). */
  outcome?: "optimized" | "kept" | null;
}

const LOOKUP_TEXT: Record<ModuleLookupKind, string> = {
  current: "The module has an up-to-date rewrite result for this URL.",
  "not-current": "The module has no up-to-date rewritten copy of this URL.",
  "original-url": "The module's lookup answers only for rewritten URLs.",
  "other-host": "This URL belongs to another host; that host's console answers for it.",
  "other-settings":
    "This console looked it up with the settings of its own host, so its answer does not count for a URL of another host.",
  // No link for these two: the name comes from the address, and nothing says that this server answers for it.
  "only-site":
    "The module found nothing in the only site it knows on this server, where it looks whatever the host name in the address. If another site serves this host name, that site's own console answers.",
  "host-not-configured":
    "No site on this server is configured with exactly this host name, so nothing was looked up. If a wildcard or default site serves this name, open that host's own console.",
  "site-not-active": "The module is turned off for this host.",
  "no-answer": "The module did not answer the lookup.",
};

/** Added to a result found in the only site, for a URL of another host than the console's. */
const FOUND_IN_ONLY_SITE = "It looked in the only site it knows on this server, whatever the host name in the address.";

/** The kinds that say nothing about the URL itself: that host's own console may. */
const ASK_THE_HOST: ReadonlySet<ModuleLookupKind> = new Set<ModuleLookupKind>(["other-settings", "only-site", "host-not-configured"]);
/** The kinds a refusal of the module gives: answers, not failed reads. */
const REFUSALS: ReadonlySet<ModuleLookupKind> = new Set<ModuleLookupKind>(["other-host", "host-not-configured", "site-not-active"]);

/** Where the lookup was made, and for which host's URL. */
export interface LookupPlace {
  isGlobal: boolean;
  /** The host name the console was opened on. */
  consoleHost: string;
  urlHost: string;
}

/** Whether the module declined the lookup for a reason it gave: nothing failed. */
export const lookupRefused = (kind: ModuleLookupKind): boolean => REFUSALS.has(kind);

const lookup = (kind: ModuleLookupKind): ModuleLookup => ({ kind, text: LOOKUP_TEXT[kind] });

/** Where a per-host console's verdict sends the reader for the optimizer's half. */
const WHOLE_SERVER_RECORD = "The optimizer's record of it, and any copy it stored, is listed there, not on this host's console.";

/**
 * The module's cache lookup (`/cache?url=`) in words. The module answers
 * 200 with a text `value` in every case it understood the question: a dump
 * of the cached rewrite result (the Caches page shows it in full), or the
 * reason there is none to look for. Anything else -- a failed read, a body
 * without that text -- is no result, and is never read as one.
 * `settled` is the lookup's slot of the page's composite read.
 *
 * On the whole-server console, a module that names no `site` in its answer
 * looked the URL up with the settings of the host the console was opened
 * on. The key of a rewrite result depends on those settings, so for another
 * host's URL "nothing found" is no answer ("other-settings"); a result that
 * was found is one. An empty `site` is the only site the module knows, one
 * without an exact host name: it answers for every host ("only-site").
 */
export function moduleLookup(settled: PromiseSettledResult<CacheEntryResponse> | undefined, place?: LookupPlace): ModuleLookup {
  if (settled === undefined) return lookup("no-answer");
  if (settled.status === "rejected") {
    const error: unknown = settled.reason;
    if (error instanceof ApiError && error.status === 403 && /another host/i.test(errorCode(error))) return lookup("other-host");
    if (error instanceof ApiError && error.reason === "host_not_configured") return lookup("host-not-configured");
    if (error instanceof ApiError && error.reason === "site_not_active") return lookup("site-not-active");
    return lookup("no-answer");
  }
  const body: unknown = settled.value;
  const value = body !== null && typeof body === "object" ? (body as CacheEntryResponse).value : undefined;
  if (typeof value !== "string") return lookup("no-answer");
  // Anchored to its own line: the key line above it carries the URL itself.
  const { site } = body as CacheEntryResponse;
  const elsewhere = place !== undefined && place.isGlobal && place.urlHost.toLowerCase() !== place.consoleHost.toLowerCase();
  if (/^cache_ok:\s*true$/m.test(value)) {
    const found = lookup("current");
    return { ...found, text: elsewhere && site === "" ? `${found.text} ${FOUND_IN_ONLY_SITE}` : found.text, outcome: lookupOutcome(value) };
  }
  if (/^cache_ok:\s*false$/m.test(value)) {
    if (!elsewhere) return lookup("not-current");
    return lookup(site === "" ? "only-site" : typeof site === "string" ? "not-current" : "other-settings");
  }
  if (/unable to decode resource/i.test(value)) return lookup("original-url");
  return lookup("no-answer");
}

/**
 * What a current result's partitions say (their text dump, two-space
 * indented): a partition with its own rewritten `url` is an optimized
 * result; one marked `optimizable: false` is the original kept. A result
 * without partitions, or one that says neither, says nothing either way.
 * An `input`'s url is indented deeper and never counts.
 */
function lookupOutcome(value: string): "optimized" | "kept" | null {
  let outcome: "optimized" | "kept" | null = null;
  for (const [, body] of value.matchAll(/partition \{\n([\s\S]*?)\n\}/g)) {
    if (/^ {2}optimizable: false/m.test(body)) outcome ??= "kept";
    else if (/^ {2}url: "/m.test(body)) return "optimized";
  }
  return outcome;
}

/** An answer that cannot change while the page is open: asking again would only repeat it. */
export const lookupIsFinal = (kind: ModuleLookupKind): boolean => kind === "original-url" || REFUSALS.has(kind);

// ── The optimizer's half ─────────────────────────────────────────────

/** The cooldown entry for exactly this URL (scheme + host + path), or null. */
export function cooldownFor(cooldowns: readonly DaemonCooldownEntry[], key: CacheEntryKey): DaemonCooldownEntry | null {
  for (const entry of cooldowns) {
    if (entry.url === key.url && entry.hostname === key.host && entry.scheme === key.scheme) return entry;
  }
  return null;
}

/** A reason code the console has no words for is printed as it is (a short code, never free text). */
const REASON_CODE = /^[a-z][a-z0-9_]{0,40}$/;

function cooldownParts(entry: DaemonCooldownEntry): { reason: string | null; remaining: string | null } {
  const reason =
    cooldownReasonLabel(entry.reason) ??
    (typeof entry.reason === "string" && REASON_CODE.test(entry.reason) ? entry.reason : null);
  const remaining =
    typeof entry.remaining_seconds === "number" && Number.isFinite(entry.remaining_seconds)
      ? `${formatSpan(Math.round(entry.remaining_seconds))} remaining`
      : null;
  return { reason, remaining };
}

/** "On hold (Processing), 2 min remaining." A missing reason or time is left out, never guessed. */
export function cooldownText(entry: DaemonCooldownEntry): string {
  const { reason, remaining } = cooldownParts(entry);
  return `On hold${reason !== null ? ` (${reason})` : ""}${remaining !== null ? `, ${remaining}` : ""}.`;
}

/** The verdict's sentence for a hold: "Reason: Processing, 2 min remaining."; "" when it knows neither. */
function holdDetail(entry: DaemonCooldownEntry): string {
  const { reason, remaining } = cooldownParts(entry);
  if (reason === null) return remaining === null ? "" : `${remaining[0].toUpperCase()}${remaining.slice(1)}.`;
  return `Reason: ${reason}${remaining !== null ? `, ${remaining}` : ""}.`;
}

// ── The verdict ──────────────────────────────────────────────────────

/**
 * The verdict in a word or two; the page styles and tests by it. Twelve
 * states, and "Unknown." for a record that cannot be read or an optimizer
 * that does not answer.
 */
export type UrlVerdictWord =
  | "Optimized."
  | "Stored compressed."
  | "Being optimized now."
  | "On hold."
  | "Being rechecked."
  | "Stored, not smaller."
  | "Stored page."
  | "No stored page."
  | "No record returned."
  | "No record found."
  | "No record."
  | "Still looking."
  | "On the whole-server console."
  | "Not optimized."
  | "Unknown.";

/** How the verdict strip is marked: green, informational, or neutral. */
export type UrlVerdictLevel = "ok" | "info" | "neutral";

export interface UrlVerdict {
  word: UrlVerdictWord;
  /** The sentence that backs the word. */
  text: string;
  level: UrlVerdictLevel;
  /** Whether the usual reasons a URL is not optimized follow the verdict. */
  reasons: boolean;
  /** Whether the verdict links to the optimizer log entries that name the URL. */
  logLink: boolean;
  /** Whether the verdict links to the console of the URL's own host. */
  hostLink: boolean;
}

/**
 * The optimizer's record as this page could read it: read (held or "not
 * in its index"), no optimizer configured, refused on a per-host console,
 * not answering, or otherwise unreadable (too old, not supported, failed).
 */
export type RecordAccess = "read" | "none" | "not-here" | "not-answering" | "unreadable";

export interface UrlVerdictInput {
  /** The optimizer's record: its variants and their status; null when it sent none. */
  record: { rows: readonly VariantRow[]; status: UrlStatus | null } | null;
  /** The optimizer answered that it holds nothing for the URL. */
  notInIndex: boolean;
  access: RecordAccess;
  cooldown: DaemonCooldownEntry | null;
  lookup: ModuleLookup;
  /**
   * The key came from the URL index itself (a list row's link): the index
   * lists this URL under this site. False for a pasted or typed address.
   */
  listed?: boolean;
  /**
   * A pasted address without a site that missed: "unresolved" when the URL
   * index named no site for the host, "could-not-check" when the index
   * stayed busy. Null or absent when no such check was made.
   */
  siteCheck?: "checking" | "unresolved" | "could-not-check" | null;
  /** The URL is a page (no file extension): its record is read as the HTML cache's. */
  page?: boolean;
  /** The server reports an HTML cache; without one, an original alone is a file's. */
  htmlCache?: boolean;
  /** Now, for the stored page's last read; the clock when absent. */
  nowMs?: number;
}

/** "31.5% smaller"; null when the copy is not smaller. */
export function smallerText(originalSize: number, size: number): string | null {
  const pct = savingsPercent(originalSize, size);
  return pct > 0 ? `${pct.toFixed(1)}% smaller` : null;
}

/** "Visual quality 92.5 (good)" */
export const visualQualityText = (score: number): string => `Visual quality ${score.toFixed(1)} (${qualityTier(score)})`;

/** " Browsers that accept WebP get 30.3 KB instead of 44.2 KB, 31.5% smaller. Visual quality 92.5 (good)." */
function servedText(rows: readonly VariantRow[]): string {
  // The most-served optimized variant stands for what browsers get.
  let best: VariantRow | null = null;
  for (const row of rows) {
    if (row.isSentinel || !isOptimizedVariant(row.raw) || row.size === null || !row.originalSize) continue;
    if (best === null || row.hits > best.hits) best = row;
  }
  // No saving to name when the variant is no smaller.
  if (best === null || best.size === null || best.originalSize === null || best.size >= best.originalSize) return "";
  const f = best.format === "original" ? best.encoding : best.format;
  // A re-encode in the origin's own format goes to every browser.
  const name = f === "webp" ? "WebP" : f === "avif" || f === "svg" ? f.toUpperCase() : f === "gzip" || f === "brotli" ? f : "";
  const q = best.quality === null ? "" : ` ${visualQualityText(best.quality)}.`;
  const sizes = `${formatBytes(best.size)} instead of ${formatBytes(best.originalSize)}, ${smallerText(best.originalSize, best.size)}`;
  // One such copy: name the clients it is for. Several: the most-served one is
  // one of them, and no single client class is said to get it.
  const several = rows.filter((r) => !r.isSentinel && isOptimizedVariant(r.raw) && r.format === best.format && r.encoding === best.encoding).length > 1;
  if (several) return ` The most-served ${name === "" ? "optimized" : name} copy is ${sizes}.${q}`;
  return ` ${variantClients(best)}${name === "" ? "" : ` that accept ${name}`} get ${sizes}.${q}`;
}

/**
 * A text file stored only compressed: no stored copy is smaller than the
 * origin before compression (textRewrite), or, without sizes, every copy is
 * a compressed encoding of it.
 */
function storedCompressedOnly(rows: readonly VariantRow[]): boolean {
  const raw = rows.map((r) => r.raw);
  const text = textRewrite(raw);
  return text !== null ? !text.rewritten : onlyCompressedCopies(raw);
}

/** "Rewritten 0.8% smaller before compression."; empty for any other file. */
function rewrittenText(rows: readonly VariantRow[]): string {
  const text = textRewrite(rows.map((r) => r.raw));
  const smaller = text !== null && text.rewritten ? smallerText(text.original, text.beforeCompression) : null;
  return smaller === null ? "" : `Rewritten ${smaller} before compression.`;
}

/** "Not rewritten. Sent as brotli: 17.6 KB instead of 117 KB uncompressed." */
function compressedText(rows: readonly VariantRow[]): string {
  let best: VariantRow | null = null;
  for (const row of rows) {
    if (row.isSentinel || !isOptimizedVariant(row.raw) || row.size === null || !row.originalSize) continue;
    if (best === null || row.hits > best.hits) best = row;
  }
  // Without sizes nothing is known about rewriting: no claim either way.
  if (textRewrite(rows.map((r) => r.raw)) === null) return "";
  if (best === null || best.size === null || best.originalSize === null || best.size >= best.originalSize) return "Not rewritten.";
  return `Not rewritten. Sent as ${best.encoding}: ${formatBytes(best.size)} instead of ${formatBytes(best.originalSize)} uncompressed.`;
}

const UNREADABLE = "The optimizer's record could not be read.";

/**
 * A pasted address the optimizer has no record of under the key as given,
 * while the URL index, busy, has not yet said which site the server keeps
 * the URL under: nothing is concluded yet.
 */
export const SITE_CHECKING =
  "No record under the address as given. The URL index is busy; the page asks it again in a few seconds for the site this server may keep the URL under.";

/**
 * A URL the index lists whose record did not come back. A lookup can miss
 * for a moment while the entry is being written, so this says only what
 * happened this time.
 */
export const NO_RECORD_RETURNED =
  "The URL index lists this URL, but no record came back for it this time. The page asks again every 30 seconds, and Refresh asks now.";

/**
 * The optimizer returned no record and the module has no current result.
 * "No record returned" is all the optimizer says: not that the URL was
 * never stored (a stored URL can have been evicted since).
 */
export const NO_RECORD =
  "The optimizer returned no record for this URL, and the module has no up-to-date rewritten copy of it. Check the spelling, request it once through this server, then press Refresh.";

/** The optimizer returned no record; the module did not answer for it (not a rewritten URL, or no answer). */
export const NO_RECORD_OPTIMIZER =
  "The optimizer returned no record for this URL. Check the spelling, request it once through this server, then press Refresh.";

/** A pasted address whose site the console could not resolve: the lookup may miss a stored URL. */
export const NO_RECORD_FOUND = "A pasted address can miss a stored URL on this server. Open it from URLs to be sure.";

/** " in 42 s" for a cooldown that says how long it has left; "" when it does not. */
function remainingIn(entry: DaemonCooldownEntry): string {
  const s = entry.remaining_seconds;
  return typeof s === "number" && Number.isFinite(s) && s > 0 ? ` in ${formatSpan(Math.round(s))}` : "";
}

/**
 * A URL the optimizer is holding back, said by its reason: working on it
 * now, failed to store the result, or waiting for the page's CSS. Null for
 * any other reason (the caller says the plain cooldown).
 */
function holdVerdict(
  entry: DaemonCooldownEntry,
  say: (word: UrlVerdictWord, text: string, over?: Partial<UrlVerdict>) => UrlVerdict,
): UrlVerdict | null {
  const when = remainingIn(entry);
  switch (entry.reason) {
    case "processing":
      return say("Being optimized now.", when === "" ? "" : `Check again${when}.`, { reasons: false });
    case "write_failure":
      return say(
        "On hold.",
        `The optimizer could not store the result.${when === "" ? "" : ` It tries again${when}.`}`,
        // The reason is known and the log names it; the general list would guess.
        { logLink: true, reasons: false },
      );
    case "revalidation":
      return say("Being rechecked.", "The optimizer holds it for a few seconds before it looks at the page again, for example while the page's CSS is not yet cached.", { reasons: false });
    default:
      return null;
  }
}

/** The record's stored HTML pages (the HTML cache's entries), not its bookkeeping records. */
const htmlRows = (rows: readonly VariantRow[]): VariantRow[] => rows.filter((r) => !r.isSentinel && r.typeClass === "html");

/** One of the optimizer's bookkeeping records by its name, or undefined. */
const sentinel = (rows: readonly VariantRow[], name: string): VariantRow | undefined =>
  rows.find((r) => r.isSentinel && r.sentinelName === name);

/** Whether the record holds the Markdown copy the HTML cache answers agents with. */
const hasMarkdown = (rows: readonly VariantRow[]): boolean => sentinel(rows, "agent_markdown") !== undefined;

/**
 * Whether the HTML cache holds the page: the HTML cache stores a page as
 * the optimizer's "original_content" record (the page as this server sent
 * it) with a "headers_sidecar" record (the headers it is served with), and
 * answers only when it reads both. An optimizer that stores the page as an
 * HTML entry of its own counts too.
 */
export function holdsStoredPage(rows: readonly VariantRow[]): boolean {
  return htmlRows(rows).length > 0 || (sentinel(rows, "original_content") !== undefined && sentinel(rows, "headers_sidecar") !== undefined);
}

/**
 * "The HTML cache holds this page, 100 KB, last read about 2 min ago, and a
 * Markdown copy for AI agents." The size and the time are the stored
 * page's own record. The cache sets the record's last access when it
 * writes it, with no hits, and moves it on reads in batches: with no hit
 * the time is when the page was stored, with hits it is about the last
 * read (a read is any lookup of it, a served answer or not).
 */
export function storedPageText(rows: readonly VariantRow[], nowMs: number = Date.now()): string {
  const n = htmlRows(rows).length;
  const stored = n === 0 ? sentinel(rows, "original_content") : undefined;
  const size = stored?.size != null && stored.size > 0 ? `, ${formatBytes(stored.size)}` : "";
  const ago = stored?.lastAccessMs != null && stored.lastAccessMs <= nowMs ? formatSpan(Math.round((nowMs - stored.lastAccessMs) / 1000)) : null;
  const read = ago === null ? "" : stored!.hits === 0 ? `, stored ${ago} ago and not read since` : `, last read about ${ago} ago`;
  return `The HTML cache holds this page${n > 1 ? `, ${n} copies` : ""}${size}${read}${hasMarkdown(rows) ? ", and a Markdown copy for AI agents" : ""}.`;
}

/**
 * Why the HTML cache does not answer for a URL without a file extension
 * that the optimizer has records of: the original alone, or no page at
 * all. The original alone is also what the optimizer keeps of a file it
 * has not optimized yet, and the HTML cache writes a page's headers record
 * before the page, so this never asserts that the URL is a page.
 */
export function notStoredPageText(rows: readonly VariantRow[]): string {
  return sentinel(rows, "original_content") !== undefined
    ? "Only the original is stored. If this is an HTML page, the HTML cache does not answer from it: its headers record is missing."
    : "The optimizer holds records for this URL but not the page itself, so the HTML cache does not answer for it.";
}

/** The record is the HTML cache's for certain: an HTML copy, or a headers record. */
function knownPageRecord(rows: readonly VariantRow[]): boolean {
  return htmlRows(rows).length > 0 || sentinel(rows, "headers_sidecar") !== undefined;
}

/**
 * Whether this URL is optimized, in one plain line, from what the page
 * already read: the optimizer's record, its cooldown list and the
 * module's lookup. It never claims more than they show: optimized only on
 * an optimized variant or an optimized module result; "not yet" only when
 * the optimizer's record was read (or there is none to read); otherwise
 * unknown, with the reason.
 */
export function urlVerdict(input: UrlVerdictInput): UrlVerdict {
  const { record, cooldown, lookup, access } = input;
  const status = record?.status ?? null;
  const say = (word: UrlVerdictWord, text: string, over: Partial<UrlVerdict> = {}): UrlVerdict => ({
    word,
    text: text === "" ? "" : ` ${text}`,
    level:
      word === "Optimized."
        ? "ok"
        : word === "Unknown." || word === "On the whole-server console." || word.startsWith("No record")
          ? "neutral"
          : "info",
    // The usual reasons only where there is evidence the URL was seen and kept as it is.
    reasons: word === "Stored, not smaller." || word === "On hold.",
    logLink: false,
    hostLink: false,
    ...over,
  });
  // A page the HTML cache holds: what is stored, before any file verdict.
  if (record !== null && holdsStoredPage(record.rows)) return say("Stored page.", storedPageText(record.rows, input.nowMs));
  if (status === "complete" || status === "partial" || status === "revalidating") {
    // Compressed copies of an unchanged file are stored, not optimized.
    if (storedCompressedOnly(record!.rows)) return say("Stored compressed.", compressedText(record!.rows));
    return say("Optimized.", `${rewrittenText(record!.rows)}${servedText(record!.rows)}`.trim());
  }
  if (lookup.outcome === "optimized") return say("Optimized.", "The module rewrote it.");
  if (cooldown !== null) {
    const hold = holdVerdict(cooldown, say);
    if (hold !== null) return hold;
    return say("On hold.", holdDetail(cooldown));
  }
  if (lookup.outcome === "kept") return say("Stored, not smaller.", "The module tried it and kept the original.");
  // A variant without its content class is one whose metadata could not be read: no evidence either way.
  // A record without a single entry says nothing either way.
  if (record !== null && record.rows.length === 0) return say("Unknown.", "The optimizer's record for it is empty.");
  // A page is the HTML cache's to store: no smaller copy is ever made of it.
  if (record !== null && input.page === true && !record.rows.some((r) => !r.isSentinel)) {
    const originalOnly = sentinel(record.rows, "original_content") !== undefined;
    // Without an HTML cache, the original alone is a file the optimizer has not made smaller: the file verdict below.
    if (!originalOnly) return say("No stored page.", notStoredPageText(record.rows));
    if (input.htmlCache === true && !knownPageRecord(record.rows))
      return say("Stored, not smaller.", notStoredPageText(record.rows), { reasons: false });
  }
  if (record !== null)
    return record.rows.some((r) => !r.isSentinel && r.typeClass === "")
      ? say("Unknown.", UNREADABLE)
      : say("Stored, not smaller.", "The optimizer holds no smaller copy of it.");
  if (input.notInIndex) {
    // The index lists the URL under this very key, yet no record came back.
    if (input.listed === true) return say("No record returned.", NO_RECORD_RETURNED);
    if (input.siteCheck === "checking") return say("Still looking.", SITE_CHECKING);
    // The module's half is open, so there is no verdict, and no spelling to blame.
    if (ASK_THE_HOST.has(lookup.kind)) return say("Unknown.", LOOKUP_TEXT[lookup.kind], { hostLink: lookup.kind === "other-settings" });
    if (lookup.kind === "site-not-active") return say("Not optimized.", LOOKUP_TEXT[lookup.kind]);
    if (input.siteCheck === "could-not-check") return say("Unknown.", "Could not check the URL index. Try again.");
    if (input.siteCheck === "unresolved") return say("No record found.", NO_RECORD_FOUND);
    // "Nor the module" only when the module answered for this URL.
    if (lookup.kind === "not-current") return say("No record.", NO_RECORD);
    if (lookup.kind !== "current") return say("No record.", NO_RECORD_OPTIMIZER);
  }
  if (access === "none" && ASK_THE_HOST.has(lookup.kind))
    return say("Unknown.", LOOKUP_TEXT[lookup.kind], { hostLink: lookup.kind === "other-settings" });
  if (access === "none" && lookup.kind === "site-not-active") return say("Not optimized.", LOOKUP_TEXT[lookup.kind]);
  if (access === "none" && lookup.kind === "not-current") return say("No record.", LOOKUP_TEXT["not-current"]);
  // A per-host console: lead with what the module said, then where the optimizer's half is.
  if (access === "not-here" && lookup.kind !== "other-host")
    return say(
      "On the whole-server console.",
      `${lookup.kind === "no-answer" ? "" : `${LOOKUP_TEXT[lookup.kind]} `}${WHOLE_SERVER_RECORD}`,
    );
  return say(
    "Unknown.",
    access === "not-here"
      ? "The optimizer's record is on the whole-server console."
      : access === "not-answering"
        ? "The optimizer is not answering."
        : access === "unreadable"
          ? UNREADABLE
          : lookup.kind === "original-url"
            ? "The module's lookup answers only for rewritten URLs, and no optimizer is configured."
            : lookup.kind === "current"
              ? "The module's result does not say."
              : LOOKUP_TEXT[lookup.kind === "other-host" ? "other-host" : "no-answer"],
  );
}

// ── What the cache holds ─────────────────────────────────────────────

export interface CacheHoldsRow {
  id: "stored-page" | "optimized-files" | "rewrite-result" | "rewritten-file";
  label: string;
  /** The state, said first: "Found.", "Not found.", or why there is no answer. */
  state: string;
  /** What backs the state; "" when the state says it all. */
  text: string;
  /** The state is a link to this URL's page on the whole-server console. */
  wholeServer?: boolean;
}

/** One wording wherever the optimizer's record is the whole-server console's. */
export const WHOLE_SERVER_ONLY = "Open it on the whole-server console.";
export const NOT_READABLE = "Not readable from this console.";
/** A lookup the module refused because it was running another one. */
export const LOOKUP_BUSY = "The server is running another lookup; try again in a moment.";
export const REWRITTEN_ONLY = "Not applicable: the module's lookup answers only for rewritten URLs.";

export interface CacheHoldsInput {
  /** The URL as the page shows it. */
  url: string;
  /** The optimizer's entry record, when it was read. */
  rows: readonly VariantRow[] | null;
  notInIndex: boolean;
  access: RecordAccess;
  /** The failed read of the record, for its cause. */
  recordError: unknown;
  lookup: ModuleLookup;
  /** The failed lookup, for its cause; null when the module answered. */
  lookupError: unknown;
  /** The verdict above the card: a reason it gives is not repeated in the rows. */
  verdictText?: string;
  /** The server reports an HTML cache: only then is an original alone explained as a page's. */
  htmlCache?: boolean;
  /** Now, for the stored page's last read; the clock when absent. */
  nowMs?: number;
}

/** "WebP" for a variant's format, or its encoding for a compressed original; "" when neither names one. */
function formatName(row: VariantRow): string {
  const f = row.format === "original" ? row.encoding : row.format;
  return f === "webp" ? "WebP" : f === "avif" || f === "svg" ? f.toUpperCase() : f === "gzip" || f === "brotli" ? f : "";
}

/**
 * The card "What the cache holds for this URL", from the two reads the page
 * has and nothing else: the optimizer's entry record (the stored page and
 * the optimized files) and the module's lookup (its rewrite result and the
 * rewritten file). The module answers only for rewritten URLs.
 */
export function cacheHolds(input: CacheHoldsInput): CacheHoldsRow[] {
  const optimizer = (id: "stored-page" | "optimized-files", label: string): CacheHoldsRow => {
    const row = (state: string, text = "", over: Partial<CacheHoldsRow> = {}): CacheHoldsRow => ({ id, label, state, text, ...over });
    if (input.access === "not-here") return row(WHOLE_SERVER_ONLY, "", { wholeServer: true });
    if (input.access === "none") return row("Not applicable:", "no optimizer is configured.");
    if (input.rows === null)
      return input.notInIndex ? row("Not found.") : row(NOT_READABLE, describeLoadError(input.recordError, "the record").cause);
    const rows = input.rows;
    const page = isPageUrl(input.url, rows);
    if (id === "stored-page") {
      if (holdsStoredPage(rows)) return row("Found.", storedPageText(rows, input.nowMs));
      const explain = page && rows.length > 0 && (input.htmlCache === true || sentinel(rows, "original_content") === undefined);
      return row("Not found.", explain ? notStoredPageText(rows) : "");
    }
    // A page is stored as this server sent it, rewritten or not: there is no optimized file of it.
    // Only a record that is the HTML cache's for certain says so; else the file rows below.
    if (page && knownPageRecord(rows)) return row("Not applicable:", "the HTML cache stores a page as this server sent it.");
    const optimized = rows.filter((r) => !r.isSentinel && r.typeClass !== "html" && isOptimizedVariant(r.raw));
    if (optimized.length === 0) {
      const original = rows.some((r) => (!r.isSentinel && r.typeClass !== "html") || r.sentinelName === "original_content");
      return row("Not found.", original ? "Only the original is stored." : "");
    }
    // Every kind of copy is named, an uncompressed one too, so the list matches the copies counted.
    const names = [...new Set(optimized.map((r) => formatName(r) || (r.format === "original" ? "uncompressed" : "")).filter((n) => n !== ""))];
    const n = optimized.length;
    const list = names.length > 0 ? ` (${names.join(", ")})` : "";
    // Compressed copies of the unchanged file are encodings, not optimized copies.
    if (storedCompressedOnly(rows)) return row("Found.", `${n} stored ${n === 1 ? "encoding" : "encodings"}${list}.`);
    return row("Found.", `${n} optimized ${n === 1 ? "copy" : "copies"}${list}.`);
  };
  const module = (id: "rewrite-result" | "rewritten-file", label: string): CacheHoldsRow => {
    const row = (state: string, text = ""): CacheHoldsRow => ({ id, label, state, text });
    const { lookup } = input;
    if (lookup.kind === "original-url" || !/\.pagespeed\./.test(input.url)) return row(REWRITTEN_ONLY);
    if (ASK_THE_HOST.has(lookup.kind))
      return row(lookup.kind === "only-site" ? "Unknown." : NOT_READABLE, input.verdictText?.includes(lookup.text) ? "" : lookup.text);
    if (lookup.kind === "other-host" || lookup.kind === "site-not-active")
      return row(NOT_READABLE, LOOKUP_TEXT[lookup.kind]);
    // The module runs one lookup at a time; a second one is answered busy.
    if (lookup.kind === "no-answer" && input.lookupError instanceof ApiError && input.lookupError.status === 429)
      return row(LOOKUP_BUSY);
    if (lookup.kind === "no-answer")
      return input.lookupError === null
        ? row("No answer.", LOOKUP_TEXT["no-answer"])
        : row(NOT_READABLE, describeLoadError(input.lookupError, "the lookup").cause);
    if (id === "rewrite-result") return lookup.kind === "current" ? row("Found.", lookup.text) : row("Not found.");
    if (lookup.kind === "not-current") return row("Not found.", LOOKUP_TEXT["not-current"]);
    return lookup.outcome === "optimized"
      ? row("Found.", "The module has an up-to-date rewritten copy of this URL.")
      : lookup.outcome === "kept"
        ? row("Not found.", "The module tried it and kept the original.")
        : row("Unknown.", "The module's answer does not show whether a rewritten copy exists.");
  };
  return [
    optimizer("stored-page", "Stored page"),
    optimizer("optimized-files", "Optimized files"),
    module("rewrite-result", "Rewrite result"),
    module("rewritten-file", "Rewritten file"),
  ];
}

/**
 * What a page that does not show the optimizer's record says about it, in
 * one line: that there is no optimizer, so the module's answer is the whole
 * answer (either console), or what the whole-server console adds.
 */
export function wholeServerLine(noOptimizer: boolean): { text: string; link: boolean } {
  return noOptimizer
    ? { text: `${NO_OPTIMIZER_CONFIGURED} The module's answer is the whole answer.`, link: false }
    : { text: "The whole-server console adds the optimizer's record of this URL.", link: true };
}

// ── What this server's counters say ──────────────────────────────────

/**
 * The not-optimized reasons whose counter is above zero, in the Savings
 * table's order, with count and fix. Counts of the console's scope
 * (countersNote), not a verdict on the URL; nothing is filtered by the URL's host, since whether a host is
 * authorized depends on the referring page's configuration. Empty while the
 * web server warms up or before any counter moved.
 */
export function counterReasons(
  vars: Record<string, unknown> | null,
  atMs: number | undefined,
): { reason: Reason; count: number; fix: string; logs: string | null }[] {
  return (reasonRows(vars, atMs, NOT_OPTIMIZED) ?? []).map((row) => ({ ...row, fix: counterFix(vars, row.reason), logs: reasonLogsHref(row.reason) }));
}

/**
 * A counter's advice: the reason's fix, except for images skipped under
 * load, whose fix is given only past the same threshold the Savings and
 * Overview pages use (LOAD_MIN_COUNT skipped and LOAD_MIN_SHARE of image work).
 */
function counterFix(vars: Record<string, unknown> | null, reason: Reason): string {
  if (reason.counter !== DUE_TO_LOAD) return reason.fix ?? "";
  const skips = loadSkips(vars);
  if (skips === null || skips.worthChanging) return reason.fix ?? "";
  const rewritten = skips.rewritten === null ? "" : ` (${skips.rewritten.toLocaleString("en-US")} rewritten)`;
  return `No change needed${rewritten}: more capacity is worth it from ${LOAD_MIN_COUNT} skipped and ${Math.round(LOAD_MIN_SHARE * 100)}% of image work.`;
}

/**
 * What those counts cover: the whole server, this host, or, until the
 * configuration has said whether the server counts per host (`null`), neither.
 */
export function countersNote(wholeServer: boolean | null): string {
  if (wholeServer === null) return "These counts are not a verdict on this URL.";
  return `These are ${wholeServer ? "whole-server counts" : "this host's counts"}, not a verdict on this URL.`;
}
/** The card's line when none of those counters is above zero. */
export const COUNTERS_NONE = "No counter shows a file left as it is.";

/** "curl -sI 'https://www.example.test/a.css'": the URL quoted for a shell; -g for an IPv6 literal. */
export function checkCommand(url: string): string {
  const flags = /^https?:\/\/\[/i.test(url) ? "-gsI" : "-sI";
  return `curl ${flags} '${url.replace(/'/g, "'\\''")}'`;
}

/** What to read in the answer the command prints. */
export const CHECK_READ =
  "Read Cache-Control in the answer: a private, no-store, no-transform or already expired response is left as it is.";

// ── What a client gets ───────────────────────────────────────────────

/**
 * The clients one variant is limited to, as the subject of a sentence:
 * "Mobile browsers on high-density screens with data saver"; "Browsers"
 * for a variant that names no viewport, density or data saver. A variant
 * that names a viewport or density and not data saver is for clients
 * without it, and says so.
 */
export function variantClients(row: Pick<VariantRow, "viewport" | "density" | "saveData">): string {
  return clientsOf(row.viewport, row.density, row.saveData);
}

/** The clients all of `rows` are limited to: only what they share is named. */
function sharedClients(rows: readonly VariantRow[]): string {
  const same = (values: string[]) => (values.every((v) => v === values[0]) ? values[0] : "");
  const viewport = same(rows.map((r) => r.viewport.trim().toLowerCase()));
  const density = same(rows.map((r) => r.density.trim().toLowerCase()));
  const saveData = rows.every((r) => r.saveData) ? true : rows.every((r) => !r.saveData) ? false : null;
  return clientsOf(viewport, density, saveData);
}

function clientsOf(viewportIn: string, densityIn: string, saveData: boolean | null): string {
  const viewport = viewportIn.trim().toLowerCase();
  const density = densityIn.trim().toLowerCase();
  const who = viewport === "" ? "Browsers" : `${viewport.charAt(0).toUpperCase()}${viewport.slice(1)} browsers`;
  const screens =
    density === "" ? "" : density === "2x+" ? " on high-density screens" : density === "1x" ? " on standard-density screens" : ` on ${density} screens`;
  const saver = saveData === true ? " with data saver" : saveData === false && (viewport !== "" || density !== "") ? " without data saver" : "";
  return `${who}${screens}${saver}`;
}

/**
 * What a client gets, one sentence per accepted format, from the variants
 * the table shows: never by browser name, which the table does not know.
 * A format with one variant names the clients that variant is limited to
 * ("Mobile browsers on high-density screens with data saver that accept
 * AVIF get 27.5 KB."); a format with several gives their range, since
 * which one a client gets depends on its device. One size is never given
 * for a format that has several. Null without a modern image variant.
 */
export function clientSentence(rows: readonly VariantRow[]): string | null {
  const variants = rows.filter((r) => !r.isSentinel && r.size !== null);
  const sentences = (
    [
      ["avif", "AVIF"],
      ["webp", "WebP"],
    ] as const
  ).flatMap(([format, name]) => {
    const own = variants.filter((r) => r.format === format);
    if (own.length === 0) return [];
    if (own.length === 1) return [`${variantClients(own[0])} that accept ${name} get ${formatBytes(own[0].size!)}.`];
    const sizes = own.map((r) => r.size!);
    const low = formatBytes(Math.min(...sizes));
    const high = formatBytes(Math.max(...sizes));
    return [`${sharedClients(own)} that accept ${name} get ${low === high ? low : `${low} to ${high}`}, depending on the device.`];
  });
  if (sentences.length === 0) return null;
  const original = variants.find((r) => r.format === "original")?.size ?? variants.find((r) => r.originalSize !== null)?.originalSize ?? null;
  return [...sentences, ...(original === null ? [] : [`The original is ${formatBytes(original)}.`])].join(" ");
}

/** The clients the module's lookup can ask as: their User-Agent, sent as `user_agent`. */
export const LOOKUP_AGENTS = {
  desktop: {
    label: "Desktop",
    userAgent: "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36",
  },
  phone: {
    label: "Phone",
    userAgent:
      "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36",
  },
} as const;

export type LookupAs = keyof typeof LOOKUP_AGENTS | "custom";

/** The User-Agent a lookup is sent with; a blank custom one sends none. */
export function lookupUserAgent(as: LookupAs, custom: string): string | undefined {
  if (as !== "custom") return LOOKUP_AGENTS[as].userAgent;
  const ua = custom.trim();
  return ua === "" ? undefined : ua;
}

// ── A page that looks wrong ──────────────────────────────────────────

/**
 * Whether the URL is a page: the optimizer stores it as HTML, or its last
 * path segment has no file extension.
 */
export function isPageUrl(url: string, rows: readonly VariantRow[] = []): boolean {
  if (htmlRows(rows).length > 0) return true;
  // A stored copy that is not HTML (an image at /avatar/123) makes it a file.
  if (rows.some((r) => !r.isSentinel && r.typeClass !== "html")) return false;
  let path: string;
  try {
    path = new URL(url).pathname;
  } catch {
    return false;
  }
  const last = path.slice(path.lastIndexOf("/") + 1);
  return !/\.[A-Za-z0-9]{1,8}$/.test(last);
}

/** The URL with one more query parameter: "?" when it has none, "&" when it has one. */
export function withQueryParameter(url: string, parameter: string): string {
  const hash = url.indexOf("#");
  const base = hash === -1 ? url : url.slice(0, hash);
  const sep = !base.includes("?") ? "?" : base.endsWith("?") || base.endsWith("&") ? "" : "&";
  return `${base}${sep}${parameter}`;
}

/** The two addresses of the page check: without optimization, and with one filter off. */
export function pageCheckLinks(url: string): { off: string; oneFilterOff: string } {
  return { off: withQueryParameter(url, "PageSpeed=off"), oneFilterOff: withQueryParameter(url, "PageSpeedFilters=-{filter}") };
}

/** Keeping the fix, per web server: one filter disabled, or the URL excluded. */
export function pageFixSnippets(url: string): Partial<Record<Dialect, string>> {
  return {
    apache: `ModPagespeedDisableFilters {filter}\nModPagespeedDisallow "${url}"`,
    nginx: `pagespeed DisableFilters {filter};\npagespeed Disallow "${url}";`,
    iis: `pagespeed DisableFilters {filter}\npagespeed Disallow "${url}"`,
  };
}

// ── The reasons ──────────────────────────────────────────────────────

export interface UrlReason {
  id: "not-requested" | "not-cacheable" | "host-not-authorized" | "original-kept";
  title: string;
  text: string;
  /** A fixed documentation link, never a value from an endpoint. */
  doc: { label: string; href: string };
  /** Evidence from this console that the reason holds for this URL; null when it has none. */
  evidence: string | null;
}

const REASONS: ReadonlyArray<Omit<UrlReason, "evidence">> = [
  {
    id: "not-requested",
    title: "Not requested yet",
    text: "It is optimized after a request for it has passed through this server. Request it, then refresh.",
    doc: { label: "Pages are never served optimized", href: DOCS.neverOptimized },
  },
  {
    id: "not-cacheable",
    title: "The response is not cacheable",
    text: "A private, no-store or already expired response is left as it is.",
    doc: { label: "Set Cache-Control headers", href: DOCS.cacheControl },
  },
  {
    id: "host-not-authorized",
    title: "The host is not authorized",
    text: "A resource on another host than its page is rewritten only when that host is authorized.",
    doc: { label: "Domain authorization", href: DOCS.domainAuthorization },
  },
  {
    id: "original-kept",
    title: "It was tried and the original was kept",
    text: "The result was not smaller, or the file was too large or unreadable. It is tried again later.",
    doc: { label: "Images not converting", href: DOCS.imagesNotConverting },
  },
];

/**
 * The usual reasons a URL is not optimized, each with its documentation.
 * A reason this console has evidence for comes first and carries it: a
 * cooldown means the URL was tried.
 */
export function urlReasons(cooldown: DaemonCooldownEntry | null, rows: readonly VariantRow[] = []): UrlReason[] {
  // Tried and kept: the record holds variants and none is smaller than the
  // original. A cooldown alone is no such evidence (the optimizer may be
  // working on the URL right now).
  const variants = rows.filter((r) => !r.isSentinel);
  const kept =
    variants.length > 0 &&
    !variants.some((r) => r.size !== null && r.originalSize !== null && r.size < r.originalSize);
  const evidence = kept ? (cooldown !== null ? cooldownText(cooldown) : "No stored variant is smaller than the original.") : null;
  const reasons = REASONS.map((reason): UrlReason => ({
    ...reason,
    evidence: reason.id === "original-kept" ? evidence : null,
  }));
  return [...reasons.filter((r) => r.evidence !== null), ...reasons.filter((r) => r.evidence === null)];
}

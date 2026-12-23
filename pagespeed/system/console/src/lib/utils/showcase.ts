// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The visitor view of a console its operator made public: one sentence on
 * what the product does, at most four figures, each with its base and
 * clock, and one image from this server's cache before and after. Every
 * figure is one the full console shows, in the same words; nothing is
 * claimed beyond them.
 */

import type { CacheEntryKey, DaemonCacheUrlEntry } from "$lib/api/types";
import { capitalize, TERMS } from "$lib/data/terms";
import { PRODUCT_NAME } from "$lib/data/product-facts-console";
import { sizesNotKnown, type DeliveredFigure } from "./delivered";
import { deliveredTileText, notIncludedIn, servedBaseText } from "./overview";
import { LAST_DAY_WINDOW, READING_LOG_TEXT, type HeadlineWindow } from "./headline-window";
import { mostlyText, type MostlyHost } from "./module-host-savings";
import { servedOptimizedText, type OptimizedCopyHitRate } from "./savings";
import { MIN_PAGES_FOR_RATE, type HtmlCacheAnswered } from "./cache-answered";
import { LATENCY_HISTOGRAMS, latencyLead, MS, shareUnder, type LatencySamples } from "./html-cache-latency";
import { formatBytes, formatCount, formatName, formatShare, formatSignedBytes } from "./format";
import { shareOf } from "./savings-cards";
import { findMatchingOriginal } from "./quality";
import { originalContentId, previewable, type VariantRow } from "./url-detail";
import { entryKey } from "./urls-api";

export const SHOWCASE_PATH = "#/showcase";

/** An address that names no page: where a public console opens on the visitor view. */
export function landedBare(hash: string): boolean {
  return hash === "" || hash === "#" || hash === "#/";
}

/** What the product does, in one sentence and no more. */
/** The visitor view's heading: the product on this server, not the console's own name for the page. */
export const SHOWCASE_TITLE = `${PRODUCT_NAME} on this server`;

export const SHOWCASE_SENTENCE = `${PRODUCT_NAME} optimizes web pages and their images, scripts and styles on the fly, in the web server.`;

export interface ShowcaseFigure {
  key: "module" | "html" | "optimizer" | "served";
  label: string;
  value: string;
  detail: string;
  /** A line under the detail: the host behind most of the module's figure, or how quickly the cache answered. */
  note?: string;
  /** The value is a state in words ("Too early for figures"), not a figure: set in smaller type. */
  state?: true;
}

export interface ShowcaseInput {
  /** The module's own delivered figure (sizes before compression); null when the module does not report it. */
  module: DeliveredFigure | null;
  /** Responses from the optimizer's cache, as the module sent them (size sent, compression not counted). */
  optimizerCache: DeliveredFigure | null;
  /** Requests answered with an optimized copy, of the requests by their original URL. */
  served: OptimizedCopyHitRate | null;
  /** The in-place requests the module looked up (Overview's gate for the served share); null when not counted. */
  inPlaceRequests: number | null;
  /** The module's figures are too young for a share: bytes and counts "so far", as on Overview. */
  warming: boolean;
  /** "since the web server started 1 d 2 h ago". */
  since: string;
  /** The window the module's figure leads with (headline-window.ts); since the start when absent. */
  window?: HeadlineWindow;
  /** The window the optimizer's cache's figure is stated over (cacheHeadlineWindow); absent, the module's day or since the start. */
  cacheWindow?: HeadlineWindow;
  /** The host behind most of the module's figure since the start (whole-server console); null or absent when none. */
  mostly?: MostlyHost | null;
  /** Responses answered from the optimizer's cache (ipro_daemon_served), with a size counted or not. */
  cacheAnswers?: number | null;
  /** The HTML pages the cache answered; absent or null where the module does not count them. */
  htmlCache?: HtmlCacheAnswered | null;
  /** The HTML latency histograms; absent until read, and on a server without them. */
  htmlLatency?: LatencySamples;
}

/** The histograms the visitor view reads: how long pages served from the cache took. */
export const SHOWCASE_HISTOGRAMS: readonly string[] = [LATENCY_HISTOGRAMS.servedAgent, LATENCY_HISTOGRAMS.servedOther];

/**
 * The HTML pages answered from the cache, with how quickly, in the HTML cache
 * page's figures. Null where the cache served none, or under
 * MIN_PAGES_FOR_RATE pages, or with more served than the base counts.
 */
export function htmlCacheFigure(a: HtmlCacheAnswered | null | undefined, latency: LatencySamples | undefined, since: string, warming: boolean): ShowcaseFigure | null {
  if (!a || a.served === 0 || a.base < MIN_PAGES_FOR_RATE || a.overBase) return null;
  const lead = latency === undefined ? null : latencyLead(shareUnder(SHOWCASE_HISTOGRAMS.map((h) => latency.get(h)), 100 * MS), shareUnder([], 100 * MS));
  return {
    key: "html",
    label: HTML_CACHE_LABEL,
    value: warming ? formatCount(a.served) : formatShare(a.percent),
    detail: warming
      ? sentenceOf(`of ${formatCount(a.base)} HTML pages answered so far`, since)
      : sentenceOf(`${formatCount(a.served)} of ${formatCount(a.base)} pages answered`, since),
    ...(lead === null || warming ? {} : { note: lead }),
  };
}

const HTML_CACHE_LABEL = "HTML pages served from the cache (experimental)";

/** A tile's context and its clock as one sentence: "36.7 MB of 54.4 MB, sizes before compression, since …". */
const sentenceOf = (...parts: string[]) => `${parts.map((p) => p.replace(/,$/, "")).filter((p) => p !== "").join(", ")}.`;

/**
 * One tile per figure the module reports, the same tiles on every read, so
 * none comes and goes as the counters move: Overview's three figures, from
 * the module's own statistics, with Overview's helpers. A figure with
 * nothing counted yet reads "—" and says so.
 *
 * The module's figure leads with the window headlineWindow picks: while
 * the figure since the start is young, the statistics log's last 24 hours
 * (the optimizer's cache's figure then over the same 24 hours), with the
 * figure since the start in the context; without a log, a young figure near
 * zero is "too early for figures", and an older one over too few bytes "not
 * enough traffic yet", its bytes in the context only; while the log has not
 * answered, a near-zero figure is "reading". The served
 * share has no logged figure and keeps its own window. While the figures are
 * warming up the values are bytes and counts "so far". On a per-host console
 * those are the host's own.
 */
export function showcaseFigures(input: ShowcaseInput): ShowcaseFigure[] {
  const figures: ShowcaseFigure[] = [];
  const w: HeadlineWindow = input.window ?? { kind: "since-start" };
  const m = input.module;
  if (m !== null) {
    // The split by host is since the start: named only under a figure in that window, as on Overview.
    const mostly = w.kind === "since-start" && m.counted ? (input.mostly ?? null) : null;
    figures.push({
      key: "module",
      label: TERMS.savedByModule,
      ...moduleWindowTile(m, w, input.since, input.warming),
      ...(mostly === null ? {} : { note: `${capitalize(mostlyText(mostly)!)}.` }),
    });
  }
  const html = htmlCacheFigure(input.htmlCache, input.htmlLatency, input.since, input.warming);
  if (html !== null) figures.push(html);
  const o = input.optimizerCache;
  if (o !== null) {
    const shown = cacheWindowTile(o, input.cacheWindow ?? (w.kind === "day" ? w : { kind: "since-start" }), input.since, input.warming, input.cacheAnswers ?? 0);
    figures.push({
      key: "optimizer",
      label: TERMS.savedByOptimizerCache,
      value: shown.value,
      detail: `${shown.detail} ${notIncludedIn(TERMS.savedByModule)}`,
      ...(shown.state ? { state: true as const } : {}),
    });
  }
  const s = input.served;
  if (s !== null) {
    const words = servedOptimizedText(s.mode);
    if (s.percent === null || input.inPlaceRequests === 0) {
      figures.push({ key: "served", label: TERMS.servedOptimized, value: "—", detail: `No ${words.of} counted ${input.since}.` });
    } else {
      figures.push({
        key: "served",
        label: TERMS.servedOptimized,
        // The exact ratio, as Overview, Savings and Cache give it: 99.6% reads "over 99%", never "100%".
        value: input.warming ? formatCount(s.served) : shareOf(s.served, s.total),
        detail: input.warming
          ? sentenceOf(`of ${formatCount(s.total)} ${words.of} so far`, input.since)
          : sentenceOf(`of ${words.of}`, servedBaseText(s), input.since),
      });
    }
  }
  return figures;
}

/** A tile's value and detail in its window; `state` when the value is a state in words, not a figure. */
export interface WindowTile {
  value: string;
  detail: string;
  state?: true;
}

/** The windows stated in words, with the bytes in the context only. */
type StateWindow = Extract<HeadlineWindow, { kind: "too-early" | "little-traffic" | "little-left" | "held-back" }>;
const inWords = (w: HeadlineWindow): w is StateWindow =>
  w.kind === "too-early" || w.kind === "little-traffic" || w.kind === "little-left" || w.kind === "held-back";

/** Why more traffic will not change the figure. */
const LITTLE_LEFT_WHY = "The files the module sent were already almost as small as it can make them.";

/**
 * A near-zero figure's tile as a state in words, never the figure: "Too
 * early for figures", or "Not enough traffic yet" or "Little left to save"
 * with the reason first in the context; the bytes so far in the context only. The value stays short,
 * so it fits a narrow tile in two lines.
 */
function stateTile(w: StateWindow, f: DeliveredFigure, sizes: string, since: string): WindowTile {
  const { kind } = w;
  const bytes = `${formatSignedBytes(f.saved)} saved of ${formatBytes(f.original)} so far`;
  if (kind === "too-early") return { value: capitalize(TERMS.tooEarly), detail: sentenceOf(bytes, sizes, since), state: true };
  if (kind === "held-back") return { value: capitalize(TERMS.heldBack), detail: `Holding savings back: ${w.by}. ${capitalize(sentenceOf(bytes, sizes, since))}`, state: true };
  if (kind === "little-left") return { value: capitalize(TERMS.littleLeft), detail: `${LITTLE_LEFT_WHY} ${capitalize(sentenceOf(bytes, sizes, since))}`, state: true };
  return { value: capitalize(TERMS.littleTrafficShort), detail: sentenceOf(`Too few bytes to show a saving: ${bytes}`, sizes, since), state: true };
}

/**
 * The module's tile in its window: the log's last 24 hours, reading, too
 * early, not enough traffic, or since the start. `since` is the time base's
 * words ("since the web server started 20 min ago"); `warming` its warming
 * flag. The visitor view and Overview's tile both state it this way.
 */
export function moduleWindowTile(m: DeliveredFigure, w: HeadlineWindow, since: string, warming: boolean): WindowTile {
  if (w.kind === "day") {
    const shown = deliveredTileText(w.day.module, false, "");
    // Named as the module's own: the served share beside it counts the optimizer's copies too.
    const sinceStart = m.counted
      ? `${capitalize(since)}: ${formatSignedBytes(m.saved)} saved of ${formatBytes(m.original)}.`
      : `The module has sent no optimized response ${since}.`;
    return { value: shown.value, detail: `${sentenceOf(shown.context, "sizes before compression", LAST_DAY_WINDOW)} ${sinceStart}` };
  }
  if (w.kind === "reading") return { value: capitalize(TERMS.reading), detail: READING_LOG_TEXT, state: true };
  if (inWords(w) && m.counted) return stateTile(w, m, "sizes before compression", since);
  if (!m.counted) return { value: "—", detail: sentenceOf("no optimized response sent yet", since) };
  const shown = deliveredTileText(m, warming, "");
  return { value: shown.value, detail: sentenceOf(shown.context, "sizes before compression", since) };
}

/**
 * The optimizer's cache's tile in its window (cacheHeadlineWindow): the
 * log's last 24 hours, named; reading; too early or not enough traffic yet, the bytes in the context
 * only; or since the start. Overview's tile and the visitor view state it
 * this way. The detail does not include the "not included in" line.
 * `answers`: the responses sent from that cache, with a size counted or not.
 */
export function cacheWindowTile(o: DeliveredFigure, w: HeadlineWindow, since: string, warming: boolean, answers = 0): WindowTile {
  if (!o.counted && answers > 0) return { value: "—", detail: `${sizesNotKnown(answers)} ${capitalize(since)}.` };
  // Some answers have no size to compare (a "not modified" answer, a part of a file): then only the sizes are known to be missing.
  const none = `no response${answers > 0 ? " with a known size" : ""} from ${TERMS.optimizerCache}`;
  if (w.kind === "day") {
    if (w.day.cache === null) return { value: "—", detail: sentenceOf(none, "sizes as sent", LAST_DAY_WINDOW) };
    const shown = deliveredTileText(w.day.cache, false, "");
    return { value: shown.value, detail: sentenceOf(shown.context, "sizes as sent", LAST_DAY_WINDOW) };
  }
  if (w.kind === "reading") return { value: capitalize(TERMS.reading), detail: READING_LOG_TEXT, state: true };
  if (inWords(w) && o.counted) return stateTile(w, o, "sizes as sent", since);
  if (!o.counted) return { value: "—", detail: sentenceOf(`${none} yet`, "sizes as sent", since) };
  const shown = deliveredTileText(o, warming, "");
  return { value: shown.value, detail: sentenceOf(shown.context, "sizes as sent", since) };
}

const IMAGE_PATH = /\.(jpe?g|png|webp|avif)(\?|$)/i;
/** Photo formats: a JPEG or WebP original is more likely a photo than a PNG (icons, logos). */
const PHOTO_PATH = /\.(jpe?g|webp)(\?|$)/i;

/** At most this many URLs' copies are read for the example, one after another. */
export const EXAMPLE_TRIES = 5;
/** An example's original is at least this large: a photo, not an icon. */
export const EXAMPLE_MIN_BYTES = 30 * 1024;

/**
 * The image URLs of the index most worth a look, best first: photo formats
 * (JPEG, WebP) before others, then the ones with the most stored copies,
 * among the rows read (the first page of the index, not all of it). The
 * index holds no sizes, so sizes are checked on the copies (exampleFrom).
 */
export function imageCandidates(urls: readonly DaemonCacheUrlEntry[] | undefined, max = EXAMPLE_TRIES): CacheEntryKey[] {
  if (!Array.isArray(urls)) return [];
  const rows: Array<{ key: CacheEntryKey; copies: number; photo: boolean }> = [];
  for (const u of urls) {
    if (u === null || typeof u !== "object" || typeof u.url !== "string" || !IMAGE_PATH.test(u.url)) continue;
    const key = entryKey(u.url, u.hostname, u.scheme, u.site);
    if (key === null) continue;
    const copies = typeof u.alternate_count === "number" && Number.isFinite(u.alternate_count) ? u.alternate_count : 0;
    rows.push({ key, copies, photo: PHOTO_PATH.test(u.url) });
  }
  rows.sort(
    (a, b) => Number(b.photo) - Number(a.photo) || b.copies - a.copies || `${a.key.host}${a.key.url}`.localeCompare(`${b.key.host}${b.key.url}`),
  );
  return rows.slice(0, max).map((r) => r.key);
}

/** An example worth showing: an original of at least EXAMPLE_MIN_BYTES. */
export function largeEnough(pair: ImagePair): boolean {
  return pair.beforeBytes >= EXAMPLE_MIN_BYTES;
}

/**
 * The example from the candidates tried so far: the first whose original is
 * large enough, else the one that saved the most (a small site still gets an
 * example). Null when none had a pair.
 */
export function exampleFrom(tried: ReadonlyArray<{ key: CacheEntryKey; pair: ImagePair | null }>): KeptPair | null {
  const large = tried.find((t) => t.pair !== null && largeEnough(t.pair));
  if (large !== undefined) return { key: large.key, pair: large.pair! };
  let best: KeptPair | null = null;
  for (const t of tried) {
    if (t.pair === null) continue;
    if (best === null || t.pair.beforeBytes - t.pair.afterBytes > best.pair.beforeBytes - best.pair.afterBytes) best = { key: t.key, pair: t.pair };
  }
  return best;
}

export interface ImagePair {
  beforeId: number;
  afterId: number;
  beforeBytes: number;
  afterBytes: number;
  format: string;
}

/**
 * Of one URL's stored copies, the optimized image copy that saved the most
 * against its original, with the original to show beside it: the original
 * copy of the same shape, or else the original bytes the optimizer keeps.
 * A WebP or JPEG copy is preferred to an AVIF one when it saved anything:
 * AVIF is the format most likely to look visibly different. Null when no
 * copy is smaller than its original or no original can be shown.
 */
export function bestImagePair(rows: readonly VariantRow[]): ImagePair | null {
  const others = rows.filter((r) => r.format !== "avif");
  return bestPairOf(others, rows) ?? bestPairOf(rows, rows);
}

function bestPairOf(candidates: readonly VariantRow[], rows: readonly VariantRow[]): ImagePair | null {
  let best: ImagePair | null = null;
  for (const row of candidates) {
    if (!previewable(row) || row.format === "original" || row.id === null) continue;
    if (row.size === null || row.originalSize === null || row.size <= 0 || row.size >= row.originalSize) continue;
    const match = findMatchingOriginal(row.raw, rows.map((r) => r.raw));
    const matchId = typeof match?.alternate_id === "number" && Number.isInteger(match.alternate_id) && match.alternate_id >= 0 ? match.alternate_id : null;
    const beforeId = matchId ?? originalContentId(rows);
    if (beforeId === null) continue;
    const saved = row.originalSize - row.size;
    if (best === null || saved > best.beforeBytes - best.afterBytes) {
      best = { beforeId, afterId: row.id, beforeBytes: row.originalSize, afterBytes: row.size, format: row.format };
    }
  }
  return best;
}

/** The two captions: "Before: the original, 44.2 KB" and "After: WebP, 30.3 KB, 31% smaller". */
export function pairCaptions(pair: ImagePair): { before: string; after: string } {
  const pct = formatShare((100 * (pair.beforeBytes - pair.afterBytes)) / pair.beforeBytes);
  return {
    before: `Before: the original, ${formatBytes(pair.beforeBytes)}`,
    after: `After: ${formatName(pair.format)}, ${formatBytes(pair.afterBytes)}, ${pct} smaller`,
  };
}

/** How long a tab keeps the example it was shown: a reload or a return does not read the cache again. */
export const KEPT_PAIR_MS = 3_600_000;

/** The example as a tab keeps it: the URL and its pair, or null when the cache held none to show. */
export interface KeptPair {
  key: CacheEntryKey;
  pair: ImagePair;
}

const keptPairName = (basePath: string) => `ps-showcase-pair:${basePath}`;

/**
 * The example this tab was shown within the last hour, for the console at
 * `basePath`: `undefined` when there is none to reuse (never asked, too old,
 * storage refused or unreadable), else what was found (null: no image).
 */
export function readKeptPair(storage: Storage | undefined, basePath: string, nowMs: number): KeptPair | null | undefined {
  try {
    const text = storage?.getItem(keptPairName(basePath));
    if (typeof text !== "string") return undefined;
    const kept = JSON.parse(text) as { at?: unknown; found?: unknown };
    if (typeof kept.at !== "number" || !(nowMs - kept.at >= 0 && nowMs - kept.at < KEPT_PAIR_MS)) return undefined;
    if (kept.found === null) return null;
    const f = kept.found as Partial<KeptPair> | undefined;
    const k = f?.key;
    const p = f?.pair;
    if (k === undefined || p === undefined || typeof k.url !== "string" || typeof k.host !== "string" || (k.scheme !== "http" && k.scheme !== "https")) return undefined;
    if (![p.beforeId, p.afterId, p.beforeBytes, p.afterBytes].every((n) => typeof n === "number" && Number.isFinite(n)) || typeof p.format !== "string") {
      return undefined;
    }
    return { key: k, pair: p };
  } catch {
    return undefined;
  }
}

/** Keeps what the example read found for an hour; a storage that refuses is ignored. */
export function keepPair(storage: Storage | undefined, basePath: string, nowMs: number, found: KeptPair | null): void {
  try {
    storage?.setItem(keptPairName(basePath), JSON.stringify({ at: nowMs, found }));
  } catch {
    // Private mode or a full storage: the next visit asks again.
  }
}

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * The savings math behind the Savings page. Two independent sources, always
 * labelled for what they are and never silently added together:
 *
 * - Module rewrites: the module's own *_total_bytes_saved /
 *   *_total_original_bytes counter families (bytes the module's filters
 *   saved while rewriting responses).
 * - Counted by the optimizer: the daemon's serve_savings block (bytes saved
 *   on responses served from the optimizer's cache).
 *
 * Both endpoints are untrusted: every counter is read through num(), byte
 * counts are clamped to >= 0, and percentages are rounded and clamped to
 * [0, 100]. A counter that says the optimized bytes exceed the original is
 * a regression. For the module's own rewrites the display value clamps to
 * "no net savings" and the raw value stays visible so the page can say why;
 * the optimizer's serve savings are signed instead, so such responses count
 * as negative savings and only the percentage is clamped.
 */

import { num } from "$lib/alerts";
import { formatBytes, formatPercent } from "./format";
import { serveSavingsView } from "./serve-savings";

/**
 * The module's rewrite-time families. `optional`: a family only newer modules
 * count. Absent, it is not shown, and adds nothing: before it existed its
 * bytes were inside another family (inline scripts inside JavaScript), so
 * reading it as zero neither loses nor double-counts them.
 */
export const MODULE_SAVINGS_FAMILIES = [
  {
    key: "css",
    label: "CSS",
    savedCounter: "css_filter_total_bytes_saved",
    originalCounter: "css_filter_total_original_bytes",
    optional: false,
  },
  {
    key: "js",
    label: "JavaScript",
    savedCounter: "javascript_total_bytes_saved",
    originalCounter: "javascript_total_original_bytes",
    optional: false,
  },
  {
    // Inline scripts, minified again on every page view that carries them.
    // A module that counts them apart leaves javascript_total_* to script files.
    key: "js_inline",
    label: "Inline scripts",
    savedCounter: "javascript_inline_total_bytes_saved",
    originalCounter: "javascript_inline_total_original_bytes",
    optional: true,
  },
  {
    key: "image",
    label: "Images",
    savedCounter: "image_rewrite_total_bytes_saved",
    originalCounter: "image_rewrite_total_original_bytes",
    optional: false,
  },
] as const;

export interface ModuleSavingsRow {
  key: string;
  label: string;
  /** Net bytes saved, clamped to >= 0 for display. */
  saved: number;
  /** The counter as reported; negative means the rewrite grew the bytes. */
  rawSaved: number;
  original: number;
  /** 0..100, or null when there is no original to compare against. */
  percent: number | null;
  regressed: boolean;
}

/** A counter as reported: a finite number (negative possible), else 0. */
function rawCounter(vars: Record<string, unknown>, name: string): number {
  const v = num(vars, name);
  return v === undefined ? 0 : v;
}

const clampPercent = (saved: number, original: number): number | null =>
  original > 0 ? Math.min(100, Math.max(0, Math.round((saved / original) * 100))) : null;

/** True when the module counts this family (an optional family may be absent). */
function familyReported(vars: Record<string, unknown>, f: (typeof MODULE_SAVINGS_FAMILIES)[number]): boolean {
  return !f.optional || num(vars, f.savedCounter) !== undefined || num(vars, f.originalCounter) !== undefined;
}

/**
 * The row whose figure grows with every page view rather than once per
 * resource: inline scripts where the module counts them apart, otherwise
 * JavaScript (which then includes them).
 */
export function perViewRowKey(rows: readonly ModuleSavingsRow[]): "js" | "js_inline" {
  return rows.some((r) => r.key === "js_inline") ? "js_inline" : "js";
}

export function moduleSavingsByType(vars: Record<string, unknown>): ModuleSavingsRow[] {
  return MODULE_SAVINGS_FAMILIES.filter((f) => familyReported(vars, f)).map(({ key, label, savedCounter, originalCounter }) => {
    const rawSaved = rawCounter(vars, savedCounter);
    const original = Math.max(0, rawCounter(vars, originalCounter));
    const saved = Math.max(0, rawSaved);
    return {
      key,
      label,
      saved,
      rawSaved,
      original,
      percent: clampPercent(saved, original),
      regressed: rawSaved < 0,
    };
  });
}

export interface ModuleSavingsTotal {
  saved: number;
  original: number;
  percent: number | null;
  regressed: boolean;
}

export function moduleSavingsTotal(rows: ModuleSavingsRow[]): ModuleSavingsTotal {
  const saved = rows.reduce((acc, row) => acc + row.saved, 0);
  const original = rows.reduce((acc, row) => acc + row.original, 0);
  return {
    saved,
    original,
    percent: clampPercent(saved, original),
    regressed: rows.some((row) => row.regressed),
  };
}

export interface CacheHitRate {
  served: number;
  total: number;
  percent: number | null;
}

/** The share of in-place optimizer requests served straight from its cache. */
export function cacheHitRate(vars: Record<string, unknown>): CacheHitRate {
  const served = Math.max(0, rawCounter(vars, "ipro_daemon_served"));
  const originalServes = Math.max(0, rawCounter(vars, "ipro_daemon_served_original"));
  const fallthrough = Math.max(0, rawCounter(vars, "ipro_daemon_fallthrough"));
  const total = served + originalServes + fallthrough;
  return { served, total, percent: total > 0 ? clampPercent(served, total) : null };
}

/** The headline module figure: per-family clamped savings, summed. */
export function moduleSavedRaw(vars: Record<string, unknown>): number {
  return MODULE_SAVINGS_FAMILIES.reduce(
    (acc, family) => acc + Math.max(0, rawCounter(vars, family.savedCounter)),
    0,
  );
}

/**
 * Bytes saved on serves from the optimizer's cache, summed over the served classes
 * without clamping: a negative result is a net regression. Null when no
 * class has served (or the block is unusable) -- "no data", not "zero".
 */
export function daemonSavedRaw(block: unknown): number | null {
  const view = serveSavingsView(block);
  if (view === null || view.served.length === 0) return null;
  return view.served.reduce((acc, row) => acc + (row.original - row.served), 0);
}

export interface OptimizedCopyHitRate {
  percent: number | null;
  served: number;
  total: number;
  /** In-place requests outside the optimizable classes (or whose class was
   *  never learned); null in the all-requests fallback. */
  excluded: number | null;
  mode: "optimizable" | "all-in-place";
}

/**
 * Where in-place requests by their original URL were answered from: an
 * optimized copy from the optimizer's cache, the stored original from it,
 * or the origin. One source for "Served optimized" and its table.
 *
 * "optimizable": CSS, JavaScript and images, from the per-type counters.
 * A module that counts the fall-throughs by type but not the cache's
 * answers gives the cache's two rows as totals over every type
 * (`servesTyped` false, which the page says). "all-in-place": a module that
 * counts no type at all; every row is over every type.
 */
export interface InPlaceCounts {
  optimized: number;
  original: number;
  origin: number;
  mode: "optimizable" | "all-in-place";
  servesTyped: boolean;
  /** In-place requests outside the counted types (or whose type was never learned); null for "all-in-place". */
  excluded: number | null;
}

const OPTIMIZABLE_TYPES = ["css", "js", "image"] as const;

export function inPlaceCounts(vars: Record<string, unknown>): InPlaceCounts {
  const served = Math.max(0, rawCounter(vars, "ipro_daemon_served"));
  const original = Math.max(0, rawCounter(vars, "ipro_daemon_served_original"));
  const fallthrough = Math.max(0, rawCounter(vars, "ipro_daemon_fallthrough"));
  const typed = (prefix: string) => OPTIMIZABLE_TYPES.map((t) => num(vars, `${prefix}${t}`));
  const sum = (values: Array<number | undefined>) => values.reduce<number>((s, v) => s + Math.max(0, v ?? 0), 0);
  const missing = (values: Array<number | undefined>) => values.some((v) => v === undefined);
  const fell = typed("ipro_daemon_fallthrough_");
  if (missing(fell)) {
    return { optimized: served, original, origin: fallthrough, mode: "all-in-place", servesTyped: false, excluded: null };
  }
  const typedServed = typed("ipro_daemon_served_");
  const typedOriginal = typed("ipro_daemon_served_original_");
  const servesTyped = !missing(typedServed) && !missing(typedOriginal);
  const optimized = servesTyped ? sum(typedServed) : served;
  const fromCache = servesTyped ? sum(typedOriginal) : original;
  const origin = sum(fell);
  return {
    optimized,
    original: fromCache,
    origin,
    mode: "optimizable",
    servesTyped,
    excluded: Math.max(0, served - optimized) + Math.max(0, original - fromCache) + Math.max(0, fallthrough - origin),
  };
}

/** The share of optimizable in-place requests (CSS, JavaScript, images)
 * served from the optimizer's cache — the question "is the optimizer
 * working?" actually asks (inPlaceCounts). Stored-original serves count in
 * the denominator, not the numerator: the optimizer had no variant to give. */
export function optimizedCopyHitRate(vars: Record<string, unknown>): OptimizedCopyHitRate {
  const c = inPlaceCounts(vars);
  const total = c.optimized + c.original + c.origin;
  return { percent: clampPercent(c.optimized, total), served: c.optimized, total, excluded: c.excluded, mode: c.mode };
}

/** The words around a "Served optimized" figure: what it is a share of, and the caveat behind it. */
export interface ServedOptimizedText {
  /** What the total counts, after "of N": "CSS, JavaScript and image requests". */
  of: string;
  /** The longer explanation, for a tooltip; it keeps the conditional / HEAD caveat. */
  tooltip: string;
}

/**
 * How a "Served optimized" share reads, for both counter sets: with the
 * per-type counters it is a share of the requests for CSS, JavaScript and
 * images; an older module counts every request it looked up, pages included.
 */
export function servedOptimizedText(mode: OptimizedCopyHitRate["mode"]): ServedOptimizedText {
  return mode === "optimizable"
    ? {
        of: "CSS, JavaScript and image requests",
        tooltip:
          "Requests for CSS, JavaScript and images that were answered with an optimized copy from the optimizer's cache. " +
          "Conditional and HEAD requests count as served.",
      }
    : {
        of: "requests of every type",
        tooltip:
          "Requests answered with an optimized copy from the optimizer's cache, as a share of every request the module " +
          "looked up there, pages included. This module version does not count CSS, JavaScript and images separately.",
      };
}

export interface SplitVerdict {
  count: number;
  bytes: number;
}

export interface SavingsSegment {
  key: "already-optimal" | "optimized-served" | "served-encoded";
  label: string;
  count: number;
  /** The bytes these serves sent; for "already optimal" with verdicts, the
   *  judged resources' original size. Never the type's saving: that is the
   *  split's summary. */
  bytes: number;
}

export interface SavingsSplit {
  key: string;
  label: string;
  /** Always three, in order: already optimal, optimized and served,
   *  served compressed. */
  segments: SavingsSegment[];
  verdict: SplitVerdict | null;
  /** True when the optimizer reports serves by transfer encoding. */
  encodingsKnown: boolean;
  savedBytes: number;
  totalServes: number;
  hasData: boolean;
  /** What the optimizer's per-type byte counts measure. */
  bytesBasis: BytesBasis;
  /** The type's whole saving, all encodings together: the per-type
   *  table's own row, so the two never disagree. Null when the type has
   *  no usable row (nothing served, or malformed counts). */
  summary: SplitSummary | null;
}

export interface SplitSummary {
  saved: number;
  original: number;
  /** 0..100, or null without an original to compare against. */
  percent: number | null;
}

/** The one line that states a type's saving: "Saved 368 KB of 432 KB
 * (85%), measured in optimized bytes". The percentage is left out when
 * there is no original; a figure that is not a usable number reads "—". */
export function splitSummaryText(summary: SplitSummary, basis: BytesBasis): string {
  const original = Number.isFinite(summary.original) && summary.original >= 0 ? summary.original : null;
  const percent =
    original !== null && original > 0 && summary.percent !== null && Number.isFinite(summary.percent)
      ? ` (${formatPercent(summary.percent, summary.saved)})`
      : "";
  return `Saved ${formatBytes(summary.saved)} of ${formatBytes(original)}${percent}, ${basis}`;
}

export type BytesBasis =
  | "measured in optimized bytes"
  | "measured in transfer bytes, because compressed copies were served";

/** The optimizer's per-type byte counts are the optimized identity copies'
 * sizes until compressed copies are served; from then on they include
 * transfer bytes, and the page says so. */
function bytesBasis(encodedServes: number): BytesBasis {
  return encodedServes > 0
    ? "measured in transfer bytes, because compressed copies were served"
    : "measured in optimized bytes";
}

/**
 * The part class of each share of a split bar (theme.css): optimized is
 * series 1, compression the one green, already optimal a neutral. The part
 * and its legend swatch take the same class.
 */
export const SPLIT_PART: Record<SavingsSegment["key"], string> = {
  "optimized-served": "part-1",
  "served-encoded": "part-compression",
  "already-optimal": "part-neutral",
};

export const SPLIT_TYPES: ReadonlyArray<{ key: string; label: string }> = [
  { key: "css", label: "CSS" },
  { key: "js", label: "JavaScript" },
  { key: "image", label: "Images" },
];

function objectAt(block: unknown, key: string): Record<string, unknown> | null {
  if (block === null || typeof block !== "object" || Array.isArray(block)) return null;
  const entry = (block as Record<string, unknown>)[key];
  if (entry === null || typeof entry !== "object" || Array.isArray(entry)) return null;
  return entry as Record<string, unknown>;
}

const nonNegative = (v: number | undefined): number => Math.max(0, v ?? 0);

function segments(
  alreadyOptimal: number,
  alreadyBytes: number,
  served: number,
  servedBytes: number,
  encoded: number,
  encodedBytes: number,
): SavingsSegment[] {
  return [
    { key: "already-optimal", label: "Already optimal", count: alreadyOptimal, bytes: alreadyBytes },
    { key: "optimized-served", label: "Optimized", count: served, bytes: servedBytes },
    { key: "served-encoded", label: "Served compressed", count: encoded, bytes: encodedBytes },
  ];
}

/** The per-type split of what the optimizer did with a type's traffic:
 * already optimal (identity serves of a type with no net saving),
 * optimized and served (identity serves of a saving type), and serves of
 * the stored encodings (zero until the server serves them — the segment
 * exists so that absence is visible, not silent). Verdicts add the
 * per-entry numbers behind the first segment when the optimizer reports
 * them. */
export function savingsSplit(serveSavings: unknown, verdicts: unknown): SavingsSplit[] {
  const table = serveSavingsView(serveSavings);
  return SPLIT_TYPES.map(({ key, label }) => {
    const row = table?.served.find((r) => r.key === key);
    const summary: SplitSummary | null =
      row === undefined ? null : { saved: row.saved, original: row.original, percent: row.percent };
    const entry = objectAt(serveSavings, key);
    const verdictEntry = objectAt(objectAt(verdicts, key), "already_optimal");
    const verdictCount = verdictEntry === null ? undefined : num(verdictEntry, "count");
    const verdictBytes = verdictEntry === null ? undefined : num(verdictEntry, "bytes");
    const verdict: SplitVerdict | null =
      verdictCount !== undefined && verdictBytes !== undefined
        ? { count: Math.max(0, verdictCount), bytes: Math.max(0, verdictBytes) }
        : null;
    if (entry === null) {
      return {
        key,
        label,
        segments: segments(0, 0, 0, 0, 0, 0),
        verdict,
        encodingsKnown: false,
        savedBytes: 0,
        totalServes: 0,
        hasData: verdict !== null && verdict.count > 0,
        bytesBasis: "measured in optimized bytes",
        summary: null,
      };
    }
    const original = nonNegative(num(entry, "original_bytes"));
    const optimized = nonNegative(num(entry, "optimized_bytes"));
    const hits = nonNegative(num(entry, "hits"));
    const encodingsKnown = objectAt(entry, "by_encoding") !== null;
    const ident = encodingsKnown ? nonNegative(num(entry, "by_encoding.identity.hits")) : hits;
    const identBytes = encodingsKnown ? nonNegative(num(entry, "by_encoding.identity.bytes")) : optimized;
    const encoded =
      nonNegative(num(entry, "by_encoding.gzip.hits")) + nonNegative(num(entry, "by_encoding.br.hits"));
    const encodedBytes =
      nonNegative(num(entry, "by_encoding.gzip.bytes")) + nonNegative(num(entry, "by_encoding.br.bytes"));
    const saved = Math.max(0, Math.min(original, original - optimized));
    const totalServes = ident + encoded;
    return {
      key,
      label,
      segments: segments(
        saved <= 0 ? ident : 0,
        verdict !== null ? verdict.bytes : identBytes,
        saved > 0 ? ident : 0,
        saved > 0 ? identBytes : 0,
        encoded,
        encodedBytes,
      ),
      verdict,
      encodingsKnown,
      savedBytes: saved,
      totalServes,
      hasData: totalServes > 0 || (verdict !== null && verdict.count > 0),
      bytesBasis: bytesBasis(encoded),
      summary,
    };
  });
}

/** In-place requests answered with the original, across all types (the
 * classes are a single partition with no type axis): `pending`, an entry
 * waiting to be optimized; `cold`, no entry at all, which is mostly pages and
 * other types the optimizer never stores, not a backlog. Null without the
 * block (an older optimizer). */
export function notYetOptimized(daemonStats: unknown): { pending: number; cold: number } | null {
  const pending = num(daemonStats, "serve_classes.original_pending");
  const cold = num(daemonStats, "serve_classes.original_cold");
  if (pending === undefined && cold === undefined) return null;
  return { pending: nonNegative(pending), cold: nonNegative(cold) };
}

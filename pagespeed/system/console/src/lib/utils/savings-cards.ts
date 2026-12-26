// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The Savings page's cards in bytes, each from one read:
 *
 * - savedByCacheTable: "From the optimizer's cache", the module's own
 *   byte pairs for responses it sent as an optimized copy from the
 *   optimizer's cache (two parts: sent, saved);
 * - optimizerTable: "The optimizer's own count", the optimizer's own count,
 *   split into optimization and compression from each type's split block
 *   alone (three parts), or two parts where it does not split;
 * - requestClasses: how the module classified the requests it looked up
 *   in the optimizer's cache, as the optimizer counts them;
 * - filesAnswered: where CSS, JavaScript and image requests were answered
 *   from, from the module's counters.
 *
 * A bar is 100% of its own row's original: rows are not drawn on one scale.
 */
import type { ServeClockEvent } from "./since";
import { num } from "$lib/alerts";
import { figure, smallerByText, type DeliveredFamily } from "./delivered";
import { formatBytes, formatShare, formatSignedBytes } from "./format";
import { inPlaceCounts } from "./savings";
import type { ServeSavingsView } from "./serve-savings";

/** The part classes of the byte bars (theme.css): what was sent is the
 *  neutral (an outline under forced colours), what optimization saved the
 *  first series (solid), what compression saved the one green (a hatch). */
export const BYTES_PART = {
  sent: "part-neutral",
  saved: "part-1",
  optimization: "part-1",
  compression: "part-compression",
} as const;

export type BytesPartKey = keyof typeof BYTES_PART;

export const BYTES_PART_LABEL: Record<BytesPartKey, string> = {
  sent: "Sent",
  saved: "Saved",
  optimization: "Saved by optimization",
  compression: "Saved by compression",
};

export interface BytesPart {
  key: BytesPartKey;
  label: string;
  /** Never below 0: a part that would be negative is not drawn. */
  bytes: number;
}

export interface BytesRow {
  key: string;
  label: string;
  original: number;
  sent: number;
  /** original - sent, signed. */
  saved: number;
  /** "96%", "under 1%", "5% larger", "same size". */
  smallerBy: string;
  parts: BytesPart[];
}

export interface BytesTable {
  rows: BytesRow[];
  total: BytesRow;
  /** The part keys the bars use, in order: the legend. */
  legend: BytesPartKey[];
}

function part(key: BytesPartKey, bytes: number): BytesPart {
  return { key, label: BYTES_PART_LABEL[key], bytes: Math.max(0, bytes) };
}

function row(key: string, label: string, original: number, sent: number, parts: BytesPart[]): BytesRow {
  const f = figure(original, sent);
  return { key, label, original, sent, saved: f.saved, smallerBy: smallerByText(f), parts };
}

const twoParts = (original: number, sent: number): BytesPart[] => [part("sent", sent), part("saved", original - sent)];

/** Card 1: the module's delivered pairs of the optimizer's cache, the types that sent something. */
export function savedByCacheTable(family: DeliveredFamily): BytesTable | null {
  if (!family.reported || !family.total.counted) return null;
  const rows = family.rows
    .filter((r) => r.counted)
    .map((r) => row(r.key, r.label, r.original, r.sent, twoParts(r.original, r.sent)));
  const total = family.total;
  return { rows, total: row("total", "Total", total.original, total.sent, twoParts(total.original, total.sent)), legend: ["sent", "saved"] };
}

export interface OptimizerTable extends BytesTable {
  /** True when the rows are each type's split block (three parts). */
  split: boolean;
  /** "Split known for 80% of these bytes.", or null when the split covers all of them (or there is none). */
  coverage: string | null;
  /** The split totals, for the tiles: null without a split. */
  optimization: number | null;
  compression: number | null;
}

const ORDER = ["image", "css", "js"];
const rank = (key: string) => {
  const i = ORDER.indexOf(key);
  return i < 0 ? ORDER.length : i;
};

/**
 * Card 2: the optimizer's own count by type. Where the optimizer splits its
 * savings, each row is that type's split block alone -- original as the
 * origin has it, the compressed original, and what was sent -- so a row's
 * three parts sum to its split original; a type without a split block is
 * left out, and the coverage line says what share of the bytes the rows
 * hold. Where it does not split, the rows are the whole figures, in two
 * parts.
 */
export function optimizerTable(view: ServeSavingsView | null): OptimizerTable | null {
  if (view === null || view.total === null || view.served.length === 0) return null;
  const served = [...view.served].sort((a, b) => rank(a.key) - rank(b.key));
  const splitRows = served.filter((r) => r.split !== null && r.split.coveredOriginal > 0);
  if (splitRows.length === 0) {
    const rows = served.map((r) => row(r.key, r.label, r.original, r.served, twoParts(r.original, r.served)));
    const original = served.reduce((s, r) => s + r.original, 0);
    const sent = served.reduce((s, r) => s + r.served, 0);
    return {
      rows,
      total: row("total", "Total", original, sent, twoParts(original, sent)),
      legend: ["sent", "saved"],
      split: false,
      coverage: null,
      optimization: null,
      compression: null,
    };
  }
  const threeParts = (covered: number, compressed: number, sent: number): BytesPart[] => [
    part("sent", sent),
    part("optimization", compressed - sent),
    part("compression", covered - compressed),
  ];
  const rows = splitRows.map((r) => {
    const s = r.split!;
    return row(r.key, r.label, s.coveredOriginal, s.coveredServed, threeParts(s.coveredOriginal, s.compressedOriginal, s.coveredServed));
  });
  const covered = splitRows.reduce((sum, r) => sum + r.split!.coveredOriginal, 0);
  const compressed = splitRows.reduce((sum, r) => sum + r.split!.compressedOriginal, 0);
  const sent = splitRows.reduce((sum, r) => sum + r.split!.coveredServed, 0);
  const all = view.total.original;
  return {
    rows,
    total: row("total", "Total", covered, sent, threeParts(covered, compressed, sent)),
    legend: ["sent", "optimization", "compression"],
    split: true,
    coverage: all > 0 && covered < all ? `Split known for ${formatShare((covered / all) * 100)} of these bytes.` : null,
    optimization: compressed - sent,
    compression: covered - compressed,
  };
}

/**
 * The optimizer's whole saving in words, and its split where there is one:
 * the table's rows can hold only the bytes with a known split, so its Total
 * row is not always the whole figure. Under partial coverage the split is
 * said of those bytes only, never as parts of the whole.
 */
export function optimizerTotalLine(view: ServeSavingsView | null, table: OptimizerTable | null): string | null {
  if (view === null || view.total === null || table === null) return null;
  const whole = `Saved ${formatSignedBytes(view.total.saved)} of ${formatBytes(view.total.original)} in total`;
  if (!table.split || table.optimization === null || table.compression === null) return `${whole}.`;
  const parts = `${formatSignedBytes(table.optimization)} by optimization, ${formatSignedBytes(table.compression)} by compression`;
  if (table.coverage === null) return `${whole}: ${parts}.`;
  return `${whole}. Of the ${formatBytes(table.total.original)} with a known split, ${parts}; the rows below cover those bytes.`;
}

export interface CountRow {
  key: string;
  label: string;
  count: number;
}

/** The classes the module writes for a lookup in the optimizer's cache, in the optimizer's statistics. */
export const REQUEST_CLASSES: ReadonlyArray<{ key: string; label: string }> = [
  { key: "optimized", label: "Optimized copy sent" },
  { key: "original_pending", label: "No optimized copy to send yet, or none will be made" },
  {
    key: "original_declined",
    label: "Entry not used on purpose (stored HTML pages, responses whose headers cannot be reproduced, cross-origin requests)",
  },
  { key: "original_cold", label: "Nothing stored for this URL" },
  // The module could not read the optimizer's cache: no usable handle on its
  // file in this process, or no reader for it (daemon_serve_arm.cc).
  { key: "original_skew", label: "The answering web server process had no open handle on the optimizer's cache" },
];

/** The request classes' title; `event`: what their counters count from (serveClock). */
export function requestClassesHead(event: ServeClockEvent): string {
  return `How the module classified requests at the optimizer's cache (counted in the optimizer's statistics, since the ${event} started)`;
}

/** The request classes, or null from an optimizer that does not report them. */
export function requestClasses(daemonStats: unknown): CountRow[] | null {
  const values = REQUEST_CLASSES.map((c) => num(daemonStats, `serve_classes.${c.key}`));
  if (values.every((v) => v === undefined)) return null;
  return REQUEST_CLASSES.map((c, i) => ({ ...c, count: Math.max(0, values[i] ?? 0) }));
}

export interface FilesAnswered {
  rows: CountRow[];
  /** The rows' sum: the requests looked up by their original URL (CSS, JavaScript and images; every type from an older module). */
  total: number;
  /** "optimizable": CSS, JavaScript and images; "all-in-place": a module that does not count the types apart. */
  mode: "optimizable" | "all-in-place";
  /** The cache's two rows are typed; false: they are totals over every type (an older module). */
  servesTyped: boolean;
}

export const FILES_ANSWERED_NOTE =
  "Counts requests by a file's original URL. Rewritten .pagespeed. URLs are answered from the rewrite cache and are not counted here. " +
  "Requests whose type was never learned are not counted.";

/** Added to the note when the module counts the cache's answers over every type only. */
export const FILES_UNTYPED_SERVES_NOTE =
  "This module version does not count the optimizer's cache answers by type, so its two rows include files of other types.";

/**
 * Where CSS, JavaScript and image requests were answered from: an optimized
 * copy from the optimizer's cache, the stored original from it, or the
 * origin. The base of "Served optimized" (optimizedCopyHitRate), so the
 * first row over the total is that share. A module that does not count the
 * types apart gives the same three rows over requests of every type, as
 * that share does. Null before any request.
 */
export function filesAnswered(vars: unknown): FilesAnswered | null {
  const object = vars !== null && typeof vars === "object" && !Array.isArray(vars) ? (vars as Record<string, unknown>) : {};
  const c = inPlaceCounts(object);
  const rows: CountRow[] = [
    { key: "optimized", label: "The optimizer's cache, optimized copy", count: c.optimized },
    { key: "original", label: "The optimizer's cache, stored original", count: c.original },
    { key: "origin", label: "The origin", count: c.origin },
  ];
  const total = rows.reduce((s, r) => s + r.count, 0);
  return total > 0 ? { rows, total, mode: c.mode, servesTyped: c.servesTyped } : null;
}

/** A part of a count's whole, as the table writes it: "75%". */
export function shareOf(count: number, total: number): string {
  return formatShare(total > 0 ? (count / total) * 100 : null);
}

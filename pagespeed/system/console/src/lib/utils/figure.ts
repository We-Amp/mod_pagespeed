// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

/**
 * The figure contract. A share is never shown without what it is a share of
 * (its base, in words) and the window it was counted over, and both of its
 * numbers come from one read: a ratio never divides a figure of one read, or
 * of one clock, by a figure of another. The page marks every share with its
 * base, window and source (figureAttributes), so a test can check that a
 * card's figures all come from the read it names.
 */

import { formatShare } from "./format";

/** The two reads a figure can come from: the module's statistics, the optimizer's. */
export type FigureSource = "module" | "optimizer";

/** One read: its source, the window its counters cover, and what it returned. */
export interface FigureRead<T> {
  source: FigureSource;
  /** "since the web server started 5 h ago". */
  window: string;
  data: T;
}

export interface Ratio {
  part: number;
  whole: number;
  /** part / whole as 0..100; null when the whole is 0 (nothing to divide by). */
  percent: number | null;
  /** What the whole counts: "requests for CSS, JavaScript and images". */
  base: string;
  window: string;
  source: FigureSource;
}

/** A finite count at or above 0, else 0. */
function count(n: number): number {
  return Number.isFinite(n) ? Math.max(0, n) : 0;
}

/**
 * The ratio of two figures of one read. The part is clamped to the whole: a
 * counter pair that moved between two instants of one read cannot make a
 * share above 100%.
 */
export function ratioOf<T>(read: FigureRead<T>, part: (data: T) => number, whole: (data: T) => number, base: string): Ratio {
  const w = count(whole(read.data));
  const p = Math.min(count(part(read.data)), w);
  return { part: p, whole: w, percent: w > 0 ? (p / w) * 100 : null, base, window: read.window, source: read.source };
}

/** The share in words, by the one rule (formatShare). */
export function ratioText(ratio: Ratio, decimals: 0 | 1 = 0): string {
  return formatShare(ratio.percent, decimals);
}

/** The attributes that mark a share on the page: the share, its base, its window and its source. */
export function figureAttributes(ratio: Ratio): Record<"data-ratio" | "data-base" | "data-window" | "data-source", string> {
  return {
    "data-ratio": ratio.percent === null ? "" : String(ratio.percent),
    "data-base": ratio.base,
    "data-window": ratio.window,
    "data-source": ratio.source,
  };
}

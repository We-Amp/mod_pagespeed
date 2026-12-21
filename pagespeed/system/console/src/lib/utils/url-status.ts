// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

/**
 * URL optimization status, computed from a URL's cached variants.
 * Ported from the 2.0 dashboard onto the daemon's own field vocabulary
 * (content_type is a class; brotli is spelled "brotli").
 */

import type { DaemonAlternate } from "$lib/api/types";

export type UrlStatus = "complete" | "partial" | "original-only" | "revalidating";

/**
 * - `complete`       — full variant coverage (images: modern + AVIF; text: gzip + brotli)
 * - `partial`        — some variants but not the full set
 * - `original-only`  — only originals, no optimized variant
 * - `revalidating`   — at least one variant is flagged for revalidation
 * - `null`           — no non-sentinel variants (nothing to classify)
 */
/** The optimizer's "written by the worker" flag (a re-encode, resize or derived copy). */
const WORKER_PROCESSED = 0x02;

/**
 * A variant the optimizer made: a modern image format, a compressed
 * encoding, or anything its worker wrote (a same-format re-encode or
 * resize, a derived copy).
 */
export function isOptimizedVariant(a: DaemonAlternate): boolean {
  return (
    ["webp", "avif", "svg"].includes(a.format ?? "") ||
    ["gzip", "brotli"].includes(a.encoding ?? "") ||
    (typeof a.flags === "number" && (a.flags & WORKER_PROCESSED) !== 0)
  );
}

/** What rewriting did to a text file, from the sizes its stored copies carry. */
export interface TextRewrite {
  /** The origin's size: the largest original_size any copy names. */
  original: number;
  /**
   * The smallest size a stored copy has before compression: an uncompressed
   * copy's own size, or the size a compressed copy was made from.
   */
  beforeCompression: number;
  /** A stored copy is smaller than the origin before compression. */
  rewritten: boolean;
}

const positive = (v: unknown): number | null => (typeof v === "number" && Number.isFinite(v) && v > 0 ? v : null);

/**
 * For a text file (every stored copy in the origin's own format, none an
 * image or a page): whether the worker rewrote it, from sizes only. The
 * worker's flag cannot say: it is set on every copy the worker writes,
 * compressed copies of a file it found already minimal included. A copy
 * compressed from a rewritten file names the rewritten size as its
 * original_size, so the smallest original_size or uncompressed size is the
 * size before compression. Null for any other record, or one without sizes.
 */
export function textRewrite(alternates: readonly DaemonAlternate[]): TextRewrite | null {
  const rows = alternates.filter((a) => a.is_sentinel !== true);
  if (rows.length === 0) return null;
  if (rows.some((a) => (a.format ?? "original") !== "original" || a.content_type === "image" || a.content_type === "html")) return null;
  const originals = rows.map((a) => positive(a.original_size)).filter((n): n is number => n !== null);
  if (originals.length === 0) return null;
  const uncompressed = rows
    .filter((a) => (a.encoding ?? "identity") === "identity")
    .map((a) => positive(a.size))
    .filter((n): n is number => n !== null);
  const original = Math.max(...originals);
  const beforeCompression = Math.min(...originals, ...uncompressed);
  return { original, beforeCompression, rewritten: beforeCompression < original };
}

/** A text file's stored copies are only compressed encodings of it: every copy in its own format is gzip or brotli. */
export function onlyCompressedCopies(alternates: readonly DaemonAlternate[]): boolean {
  const rows = alternates.filter((a) => a.is_sentinel !== true && isOptimizedVariant(a));
  return (
    rows.length > 0 &&
    rows.every((a) => (a.format ?? "original") === "original" && a.content_type !== "image" && a.content_type !== "html" && ["gzip", "brotli"].includes(a.encoding ?? ""))
  );
}

/**
 * What a partial record does not hold, in words, from what is stored: "no
 * AVIF copy" or "no WebP or AVIF copy" for an image, "no brotli copy" for
 * text. Never "yet": the optimizer declines a copy that fails its quality
 * check and does not try again until the source changes, so a missing copy
 * may never come. An SVG has no note: no WebP or AVIF copy is made of one.
 * Null for any other status.
 */
export function partialMissing(alternates: DaemonAlternate[]): string | null {
  if (computeUrlStatus(alternates) !== "partial") return null;
  const rows = alternates.filter((a) => a.is_sentinel !== true);
  const formats = new Set(rows.map((a) => a.format));
  const image = rows.some((a) => a.content_type === "image") || ["webp", "avif", "svg", "jpeg", "png", "gif"].some((f) => formats.has(f));
  if (image) {
    if (formats.has("svg")) return null;
    const missing = (["webp", "avif"] as const).filter((f) => !formats.has(f)).map((f) => (f === "webp" ? "WebP" : "AVIF"));
    return missing.length === 0 ? null : `no ${missing.join(" or ")} copy`;
  }
  const encodings = new Set(rows.map((a) => a.encoding));
  const missing = ["gzip", "brotli"].filter((e) => !encodings.has(e));
  return missing.length === 0 ? null : `no ${missing.join(" or ")} copy`;
}

export function computeUrlStatus(alternates: DaemonAlternate[]): UrlStatus | null {
  const nonSentinels = alternates.filter((a) => a.is_sentinel !== true);
  if (nonSentinels.length === 0) return null;
  if (nonSentinels.some((a) => a.needs_revalidation === true)) return "revalidating";
  // Only originals (the optimizer's real shape keeps the original as a
  // sentinel, so one optimized variant alone is not "original only").
  if (!nonSentinels.some(isOptimizedVariant)) return "original-only";

  const formats = new Set(nonSentinels.map((a) => a.format));
  const encodings = new Set(nonSentinels.map((a) => a.encoding));
  const hasModernImage = formats.has("webp") || formats.has("avif") || formats.has("svg");
  const hasRaster = formats.has("jpeg") || formats.has("png") || formats.has("gif");
  // Content is image if it has image-specific formats, raster codec names,
  // or the "image" content class. "original" format alone is NOT
  // sufficient — HTML/CSS/JS variants also use format "original".
  const isImageContent =
    hasModernImage || hasRaster || nonSentinels.some((a) => a.content_type === "image");

  if (isImageContent && hasModernImage && formats.has("avif")) {
    return "complete";
  }
  if (!isImageContent && encodings.has("gzip") && encodings.has("brotli")) {
    return "complete";
  }
  return "partial";
}

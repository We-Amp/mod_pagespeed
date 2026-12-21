// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { DaemonAlternate } from "$lib/api/types";
import { computeUrlStatus, onlyCompressedCopies, partialMissing, textRewrite } from "./url-status";

const alt = (over: Partial<DaemonAlternate>): DaemonAlternate => ({
  alternate_id: 0,
  format: "original",
  encoding: "identity",
  content_type: "image",
  is_sentinel: false,
  ...over,
});

describe("computeUrlStatus", () => {
  it("is null with no non-sentinel alternates", () => {
    expect(computeUrlStatus([])).toBeNull();
    expect(
      computeUrlStatus([{ is_sentinel: true, sentinel_name: "content_hash" }]),
    ).toBeNull();
  });
  it("flags revalidation before anything else", () => {
    expect(
      computeUrlStatus([
        alt({ format: "webp" }),
        alt({ format: "avif", needs_revalidation: true }),
      ]),
    ).toBe("revalidating");
  });
  it("is original-only while no alternate is an optimized one", () => {
    expect(computeUrlStatus([alt({})])).toBe("original-only");
    expect(computeUrlStatus([alt({}), alt({ alternate_id: 1, viewport: "mobile" })])).toBe("original-only");
  });
  it("one optimized variant beside the original's sentinel is not original-only", () => {
    expect(
      computeUrlStatus([{ is_sentinel: true, sentinel_name: "original_content" }, alt({ alternate_id: 9, format: "webp" })]),
    ).toBe("partial");
  });
  it("counts what the optimizer's worker wrote: a same-format re-encode beside the front end's original", () => {
    expect(computeUrlStatus([alt({ flags: 0 }), alt({ alternate_id: 1, format: "jpeg", flags: 2 })])).toBe("partial");
    expect(computeUrlStatus([alt({ flags: 2 })])).toBe("partial");
    expect(computeUrlStatus([alt({ flags: 1 })])).toBe("original-only");
  });
  it("classifies image coverage: webp+avif complete, webp alone partial", () => {
    const base = [alt({}), alt({ alternate_id: 1, format: "webp" })];
    expect(computeUrlStatus(base)).toBe("partial");
    expect(
      computeUrlStatus([...base, alt({ alternate_id: 2, format: "avif" })]),
    ).toBe("complete");
  });
  it("recognizes an image entry by its content_type CLASS alone", () => {
    // Two "original"-format image variants (e.g. two viewports), nothing
    // modern yet: an image entry with partial coverage, not a text one.
    expect(
      computeUrlStatus([
        alt({ viewport: "mobile" }),
        alt({ alternate_id: 1, viewport: "desktop", encoding: "gzip" }),
      ]),
    ).toBe("partial");
  });
  it("classifies text coverage: gzip+brotli complete, gzip alone partial", () => {
    const gzipOnly = [
      alt({ content_type: "css", encoding: "identity" }),
      alt({ alternate_id: 1, content_type: "css", encoding: "gzip" }),
    ];
    expect(computeUrlStatus(gzipOnly)).toBe("partial");
    expect(
      computeUrlStatus([
        ...gzipOnly,
        alt({ alternate_id: 2, content_type: "css", encoding: "brotli" }),
      ]),
    ).toBe("complete");
  });
  it("counts only the daemon's own brotli spelling", () => {
    expect(
      computeUrlStatus([
        alt({ content_type: "js", encoding: "gzip" }),
        alt({ alternate_id: 1, content_type: "js", encoding: "br" }),
      ]),
    ).toBe("partial");
  });
});

describe("textRewrite", () => {
  const css = (over: Record<string, unknown>): DaemonAlternate => ({ is_sentinel: false, format: "original", content_type: "css", encoding: "identity", flags: 2, ...over }) as DaemonAlternate;
  it("decides from sizes: an uncompressed copy under the origin's size, or a copy made from one, was rewritten", () => {
    expect(textRewrite([css({ size: 119_000, original_size: 120_000 }), css({ encoding: "brotli", size: 18_000, original_size: 120_000 })])).toEqual({
      original: 120_000,
      beforeCompression: 119_000,
      rewritten: true,
    });
    // No uncompressed copy: a compressed copy names the size it was made from.
    expect(textRewrite([css({ encoding: "brotli", size: 18_000, original_size: 120_000 }), css({ encoding: "gzip", size: 20_000, original_size: 119_000 })])?.rewritten).toBe(true);
    // Every copy made from the origin's own bytes, the worker's flag notwithstanding.
    expect(textRewrite([css({ size: 900, original_size: 900 }), css({ encoding: "gzip", size: 300, original_size: 900 })])?.rewritten).toBe(false);
  });
  it("is null for images, other formats, or a record without sizes", () => {
    expect(textRewrite([css({ content_type: "image", size: 1, original_size: 2 })])).toBeNull();
    expect(textRewrite([css({ format: "webp", size: 1, original_size: 2 })])).toBeNull();
    expect(textRewrite([css({ encoding: "gzip" })])).toBeNull();
    expect(onlyCompressedCopies([css({ encoding: "gzip" })])).toBe(true);
    expect(onlyCompressedCopies([css({})])).toBe(false);
  });
});

describe("partialMissing", () => {
  it("says what a partial record does not hold, never that a copy is still to come", () => {
    expect(partialMissing([alt({ format: "webp", encoding: "identity" })])).toBe("no AVIF copy");
    // A same-format re-encode only: neither modern format is stored.
    expect(partialMissing([alt({ format: "jpeg", flags: 2 })])).toBe("no WebP or AVIF copy");
    // No WebP or AVIF copy is made of an SVG: no note.
    expect(computeUrlStatus([alt({ format: "svg" })])).toBe("partial");
    expect(partialMissing([alt({ format: "svg" })])).toBeNull();
    const css = (encoding: string) => alt({ content_type: "css", format: "original", encoding, flags: 2, size: 10, original_size: 20 });
    expect(partialMissing([css("gzip")])).toBe("no brotli copy");
    for (const note of [partialMissing([alt({ format: "webp" })]), partialMissing([css("gzip")])]) expect(note).not.toMatch(/yet/);
    expect(partialMissing([css("gzip"), css("brotli")])).toBeNull();
    expect(partialMissing([])).toBeNull();
  });
});

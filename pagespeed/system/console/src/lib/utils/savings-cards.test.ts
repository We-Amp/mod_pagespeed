// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { deliveredFamily } from "./delivered";
import { optimizedCopyHitRate } from "./savings";
import {
  BYTES_PART,
  filesAnswered,
  FILES_UNTYPED_SERVES_NOTE,
  optimizerTable,
  optimizerTotalLine,
  REQUEST_CLASSES,
  requestClasses,
  savedByCacheTable,
  shareOf,
} from "./savings-cards";
import { formatBytes, formatSignedBytes } from "./format";
import { serveSavingsView } from "./serve-savings";

const sum = (parts: ReadonlyArray<{ bytes: number }>) => parts.reduce((s, p) => s + p.bytes, 0);

describe("savedByCacheTable", () => {
  const vars = {
    ipro_daemon_served_image_original_bytes: 4_790_000,
    ipro_daemon_served_image_optimized_bytes: 246_000,
    ipro_daemon_served_css_original_bytes: 1_110_000,
    ipro_daemon_served_css_optimized_bytes: 1_109_428,
    ipro_daemon_served_js_original_bytes: 0,
    ipro_daemon_served_js_optimized_bytes: 0,
  };

  it("draws two parts per type, sent and saved, each summing to its original", () => {
    const table = savedByCacheTable(deliveredFamily(vars, "optimizer-cache"))!;
    expect(table.legend).toEqual(["sent", "saved"]);
    // A type that sent nothing has no row.
    expect(table.rows.map((r) => r.key)).toEqual(["css", "image"]);
    for (const r of [...table.rows, table.total]) {
      expect(r.parts.map((p) => p.key)).toEqual(["sent", "saved"]);
      expect(sum(r.parts)).toBe(r.original);
    }
    expect(table.total.original).toBe(5_900_000);
    expect(table.total.sent).toBe(1_355_428);
    expect(table.rows.find((r) => r.key === "css")!.smallerBy).toBe("under 1%");
  });

  it("has no responses column: a row carries sizes only", () => {
    const row = savedByCacheTable(deliveredFamily(vars, "optimizer-cache"))!.total;
    expect(Object.keys(row).sort()).toEqual(["key", "label", "original", "parts", "saved", "sent", "smallerBy"]);
  });

  it("is null while nothing was sent, and from a module that does not count it", () => {
    expect(savedByCacheTable(deliveredFamily({ ipro_daemon_served_css_original_bytes: 0 }, "optimizer-cache"))).toBeNull();
    expect(savedByCacheTable(deliveredFamily({}, "optimizer-cache"))).toBeNull();
  });

  it("never draws a negative part for a type sent larger", () => {
    const table = savedByCacheTable(
      deliveredFamily({ ipro_daemon_served_css_original_bytes: 100, ipro_daemon_served_css_optimized_bytes: 120 }, "optimizer-cache"),
    )!;
    expect(table.total.saved).toBe(-20);
    expect(table.total.parts.find((p) => p.key === "saved")!.bytes).toBe(0);
    expect(table.total.smallerBy).toBe("20% larger");
  });
});

describe("optimizerTable", () => {
  const split = (original: number, compressed: number, optimized: number) => ({
    original_bytes: original,
    compressed_original_bytes: compressed,
    optimized_bytes: optimized,
  });
  const block = {
    image: { hits: 10, original_bytes: 16_700_000, optimized_bytes: 558_000, split: split(16_700_000, 16_400_000, 558_000) },
    css: { hits: 5, original_bytes: 14_300_000, optimized_bytes: 2_410_000, split: split(14_300_000, 2_500_000, 2_410_000) },
    js: { hits: 2, original_bytes: 52_600, optimized_bytes: 20_800, split: split(52_600, 21_000, 20_800) },
  };

  it("splits each type from its own split block, and the parts sum to that block's original", () => {
    const table = optimizerTable(serveSavingsView(block))!;
    expect(table.split).toBe(true);
    expect(table.legend).toEqual(["sent", "optimization", "compression"]);
    expect(table.rows.map((r) => r.label)).toEqual(["Images", "CSS", "JavaScript"]);
    for (const r of table.rows) {
      const own = block[r.key as keyof typeof block].split;
      expect(r.original).toBe(own.original_bytes);
      expect(sum(r.parts)).toBe(own.original_bytes);
      expect(r.parts.find((p) => p.key === "compression")!.bytes).toBe(own.original_bytes - own.compressed_original_bytes);
    }
    expect(sum(table.total.parts)).toBe(table.total.original);
    expect(table.optimization! + table.compression!).toBe(table.total.saved);
    expect(table.coverage).toBeNull();
  });

  it("says what share of the bytes the split covers when it covers less than all", () => {
    const partial = { ...block, css: { ...block.css, split: split(7_150_000, 1_250_000, 1_205_000) } };
    const table = optimizerTable(serveSavingsView(partial))!;
    const all = serveSavingsView(partial)!.total!.original;
    expect(table.total.original).toBeLessThan(all);
    expect(table.coverage).toBe(`Split known for ${Math.round(((16_700_000 + 7_150_000 + 52_600) / all) * 100)}% of these bytes.`);
  });

  it("draws two parts and no coverage line from an optimizer that does not split", () => {
    const table = optimizerTable(serveSavingsView({ css: { hits: 3, original_bytes: 1000, optimized_bytes: 400 } }))!;
    expect(table.split).toBe(false);
    expect(table.legend).toEqual(["sent", "saved"]);
    expect(table.total.parts.map((p) => [p.key, p.bytes])).toEqual([
      ["sent", 400],
      ["saved", 600],
    ]);
    expect(table.coverage).toBeNull();
    expect(table.optimization).toBeNull();
  });

  it("is null before the optimizer served anything", () => {
    expect(optimizerTable(serveSavingsView({ css: { hits: 0, original_bytes: 0, optimized_bytes: 0 } }))).toBeNull();
    expect(optimizerTable(serveSavingsView(undefined))).toBeNull();
  });

  it("says the whole saving in words, and the split of the bytes it covers, never as parts of the whole", () => {
    const line = (b: unknown) => {
      const view = serveSavingsView(b);
      return optimizerTotalLine(view, optimizerTable(view));
    };
    const whole = serveSavingsView(block)!.total!;
    const full = optimizerTable(serveSavingsView(block))!;
    expect(line(block)).toBe(
      `Saved ${formatSignedBytes(whole.saved)} of ${formatBytes(whole.original)} in total: ` +
        `${formatSignedBytes(full.optimization)} by optimization, ${formatSignedBytes(full.compression)} by compression.`,
    );
    // Partial coverage: the whole figure first; the split only of the bytes the rows hold.
    const partial = { ...block, css: { ...block.css, split: split(7_150_000, 1_250_000, 1_205_000) } };
    const all = serveSavingsView(partial)!.total!;
    const rows = optimizerTable(serveSavingsView(partial))!;
    expect(rows.total.saved).toBeLessThan(all.saved);
    expect(line(partial)).toBe(
      `Saved ${formatSignedBytes(all.saved)} of ${formatBytes(all.original)} in total. ` +
        `Of the ${formatBytes(rows.total.original)} with a known split, ${formatSignedBytes(rows.optimization)} by optimization, ` +
        `${formatSignedBytes(rows.compression)} by compression; the rows below cover those bytes.`,
    );
    expect(line({ css: { hits: 3, original_bytes: 1000, optimized_bytes: 400 } })).toBe(`Saved ${formatBytes(600)} of ${formatBytes(1000)} in total.`);
    expect(optimizerTotalLine(null, null)).toBeNull();
  });

  it("draws sent as an outline, optimization solid and compression hatched", () => {
    expect(BYTES_PART.sent).toBe("part-neutral");
    expect(BYTES_PART.optimization).toBe("part-1");
    expect(BYTES_PART.compression).toBe("part-compression");
  });
});

describe("requestClasses", () => {
  it("reads the five classes in order, labelled", () => {
    const rows = requestClasses({
      serve_classes: { optimized: 140, original_pending: 12, original_declined: 3, original_cold: 85, original_skew: 2, notify_suppressed: 9 },
    })!;
    expect(rows.map((r) => r.count)).toEqual([140, 12, 3, 85, 2]);
    expect(rows.map((r) => r.label)).toEqual(REQUEST_CLASSES.map((c) => c.label));
    expect(rows[0].label).toBe("Optimized copy sent");
    expect(rows[4].label).toBe("The answering web server process had no open handle on the optimizer's cache");
  });

  it("is null from an optimizer without the classes, and a missing class reads 0", () => {
    expect(requestClasses({})).toBeNull();
    expect(requestClasses({ serve_classes: { optimized: 3 } })!.map((r) => r.count)).toEqual([3, 0, 0, 0, 0]);
  });
});

describe("filesAnswered", () => {
  // Typed answers for CSS, JavaScript and images, plus answers of other
  // types that the share does not count.
  const vars = {
    ipro_daemon_served: 145,
    ipro_daemon_served_css: 40,
    ipro_daemon_served_js: 20,
    ipro_daemon_served_image: 60,
    ipro_daemon_served_other: 25,
    ipro_daemon_served_original: 20,
    ipro_daemon_served_original_css: 3,
    ipro_daemon_served_original_js: 1,
    ipro_daemon_served_original_image: 4,
    ipro_daemon_served_original_other: 12,
    ipro_daemon_fallthrough: 50,
    ipro_daemon_fallthrough_css: 10,
    ipro_daemon_fallthrough_js: 6,
    ipro_daemon_fallthrough_image: 20,
  };

  it("has three typed rows that sum to the base of Served optimized; other types are in neither", () => {
    const files = filesAnswered(vars)!;
    expect(files.mode).toBe("optimizable");
    expect(files.servesTyped).toBe(true);
    expect(files.rows.map((r) => [r.key, r.count])).toEqual([
      ["optimized", 120],
      ["original", 8],
      ["origin", 36],
    ]);
    expect(files.total).toBe(164);
    expect(files.rows.reduce((s, r) => s + r.count, 0)).toBe(files.total);
    const rate = optimizedCopyHitRate(vars);
    expect(rate.total).toBe(files.total);
    expect(rate.served).toBe(files.rows[0].count);
    // Other-type answers and untyped fall-throughs: 25 + 12 + 14.
    expect(rate.excluded).toBe(51);
    expect(shareOf(files.rows[0].count, files.total)).toBe("73%");
  });

  it("falls back to the cache's totals on a module that does not count its answers by type, and says so", () => {
    const untyped: Record<string, number> = { ...vars };
    for (const t of ["css", "js", "image", "other"]) {
      delete untyped[`ipro_daemon_served_${t}`];
      delete untyped[`ipro_daemon_served_original_${t}`];
    }
    const files = filesAnswered(untyped)!;
    expect(files.servesTyped).toBe(false);
    expect(files.rows.map((r) => r.count)).toEqual([145, 20, 36]);
    expect(optimizedCopyHitRate(untyped).total).toBe(files.total);
    expect(FILES_UNTYPED_SERVES_NOTE).toContain("include files of other types");
  });

  it("from a module that does not count the types apart: the same rows over requests of every type", () => {
    const older = { ipro_daemon_served: 5, ipro_daemon_served_original: 1, ipro_daemon_fallthrough: 3 };
    const files = filesAnswered(older)!;
    expect(files.mode).toBe("all-in-place");
    expect(files.rows.map((r) => r.count)).toEqual([5, 1, 3]);
    expect(files.total).toBe(optimizedCopyHitRate(older).total);
  });

  it("is null before any request", () => {
    const none = Object.fromEntries(Object.keys(vars).map((k) => [k, 0]));
    expect(filesAnswered(none)).toBeNull();
  });
});

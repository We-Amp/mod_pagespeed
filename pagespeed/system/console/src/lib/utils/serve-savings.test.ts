// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { leadSavings, notServedNote, serveSavingsView } from "./serve-savings";

const zero = { hits: 0, optimized_bytes: 0, original_bytes: 0 };
// The block as a live module-serves host reports it.
const LIVE = {
  css: { hits: 197, optimized_bytes: 21447548, original_bytes: 21472396 },
  html: zero,
  image: { hits: 45, optimized_bytes: 258379, original_bytes: 922228 },
  js: zero,
};

describe("serveSavingsView", () => {
  it("lists the classes the module served, in a fixed order, and names the ones it did not", () => {
    const v = serveSavingsView(LIVE)!;
    expect(v.served.map((r) => r.label)).toEqual(["CSS", "Images"]);
    expect(v.notServed).toEqual(["HTML", "JavaScript"]);
    expect(v.served[0]).toMatchObject({
      key: "css", label: "CSS", hits: 197, original: 21472396, served: 21447548, saved: 24848, percent: 0,
    });
    expect(v.served[1].percent).toBe(72);
    expect(v.total).toMatchObject({ saved: 688697, original: 22394624, percent: 3 });
  });

  it("nothing served yet: every class is 'not served' and there is no total", () => {
    const v = serveSavingsView({ html: zero, css: zero, js: zero, image: zero })!;
    expect(v.served).toEqual([]);
    expect(v.notServed).toEqual(["HTML", "CSS", "JavaScript", "Images"]);
    expect(v.total).toBeNull();
  });

  it("a class the console does not know keeps its own name, after the known ones", () => {
    const v = serveSavingsView({ font: { hits: 1, original_bytes: 100, optimized_bytes: 50 }, css: LIVE.css })!;
    expect(v.served.map((r) => r.label)).toEqual(["CSS", "font"]);
  });

  it("a class that grew is negative; only the percent is clamped to [0, 100]", () => {
    const grew = serveSavingsView({ css: { hits: 1, original_bytes: 10, optimized_bytes: 30 } })!;
    expect(grew.served[0]).toMatchObject({ saved: -20, percent: 0 });
    expect(grew.total).toMatchObject({ saved: -20, percent: 0 });
    const negative = serveSavingsView({ css: { hits: 1, original_bytes: 10, optimized_bytes: -1000 } })!;
    expect(negative.served[0]).toMatchObject({ served: 0, saved: 10, percent: 100 });
    expect(negative.total).toMatchObject({ saved: 10, original: 10, percent: 100 });
  });

  it("junk is no data: malformed classes and malformed counters are skipped, not counted as zero", () => {
    const v = serveSavingsView({ css: "x", js: { hits: "3", original_bytes: null }, image: [1, 2] })!;
    expect(v.served).toEqual([]);
    expect(v.notServed).toEqual([]);
    expect(v.total).toBeNull();
  });

  it("a class with a byte count missing is no data, never a 100 % saving", () => {
    for (const block of [{ css: { original_bytes: 10 } }, { css: { hits: 5, original_bytes: 10 } }]) {
      const v = serveSavingsView(block)!;
      expect(v.served).toEqual([]);
      expect(v.notServed).toEqual([]);
      expect(v.total).toBeNull();
    }
  });

  it("no block, or not an object: null", () => {
    expect(serveSavingsView(undefined)).toBeNull();
    expect(serveSavingsView(null)).toBeNull();
    expect(serveSavingsView([])).toBeNull();
    expect(serveSavingsView("css")).toBeNull();
  });
});

describe("leadSavings", () => {
  const split = (available: boolean) => ({
    coveredOriginal: 20_000_000,
    compressedOriginal: 6_000_000,
    coveredServed: 2_000_000,
    encodingSaved: 14_000_000,
    rewriteSaved: 4_000_000,
    unsplit: 0,
    unsplitOver: 0,
    htmlGrew: false,
    coverage: 0.99,
    available,
  });
  it("leads with optimization where the optimizer splits its savings; compression stays apart", () => {
    const total = { saved: 18_000_000, original: 20_000_000, percent: 90, split: split(true) };
    expect(leadSavings(total)).toEqual({ kind: "optimization", optimization: 4_000_000, compression: 14_000_000, total });
  });
  it("falls back to the combined figure without a usable split", () => {
    const total = { saved: 100, original: 200, percent: 50, split: split(false) };
    expect(leadSavings(total)).toEqual({ kind: "combined", total });
    expect(leadSavings({ ...total, split: null })?.kind).toBe("combined");
    expect(leadSavings(null)).toBeNull();
  });
});

describe("notServedNote", () => {
  it("names the classes with no optimized copy served, and sends HTML to the HTML cache page", () => {
    expect(notServedNote([])).toBeNull();
    expect(notServedNote(["CSS", "Images"])).toEqual({
      text: "No optimized copies served from the optimizer's cache so far for: CSS, Images.",
      htmlCacheLink: false,
    });
    expect(notServedNote(["HTML", "JavaScript"])).toEqual({
      text: "No optimized copies served from the optimizer's cache so far for: HTML, JavaScript. Stored HTML pages are counted on the",
      htmlCacheLink: true,
    });
    // A server without an HTML cache: no pointer to a page about one.
    expect(notServedNote(["HTML"], false)).toEqual({ text: "No optimized copies served from the optimizer's cache so far for: HTML.", htmlCacheLink: false });
  });
});

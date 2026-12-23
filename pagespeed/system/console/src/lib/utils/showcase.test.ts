// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { figure } from "./delivered";
import { cacheHeadlineWindow } from "./headline-window";
import { bestImagePair, EXAMPLE_MIN_BYTES, exampleFrom, htmlCacheFigure, imageCandidates, keepPair, KEPT_PAIR_MS, landedBare, pairCaptions, readKeptPair, SHOWCASE_SENTENCE, showcaseFigures, type KeptPair, type ShowcaseInput } from "./showcase";
import { toVariantRows } from "./url-detail";

const SINCE = "since the web server started 1 d 2 h ago";

describe("showcaseFigures", () => {
  const rate = (served: number, total: number) => ({ served, total, percent: total > 0 ? (100 * served) / total : null, excluded: 0, mode: "optimizable" as const });
  const input = (over: Partial<ShowcaseInput> = {}): ShowcaseInput => ({
    module: figure(57_000_000, 18_500_000),
    optimizerCache: figure(6_700_000, 2_420_000),
    served: rate(3_122, 12_006),
    inPlaceRequests: 12_006,
    warming: false,
    since: SINCE,
    ...over,
  });

  it("states Overview's three figures with Overview's words, bases and one clock", () => {
    expect(showcaseFigures(input())).toEqual([
      { key: "module", label: "Saved by the module", value: "68% smaller", detail: "36.7 MB of 54.4 MB, sizes before compression, since the web server started 1 d 2 h ago." },
      { key: "optimizer", label: "From the optimizer's cache", value: "64% smaller", detail: "4.08 MB of 6.39 MB, sizes as sent, since the web server started 1 d 2 h ago. Not included in Saved by the module." },
      {
        key: "served",
        label: "Served optimized",
        value: "26%",
        detail: "of CSS, JavaScript and image requests, 3,122 of 12,006 requests by their original URL, since the web server started 1 d 2 h ago.",
      },
    ]);
  });

  it("the served share reads as Savings and Cache give it: never 100% or 0% when it is neither", () => {
    // The rate as optimizedCopyHitRate gives it: its percent is rounded to a whole number.
    const served = (n: number, of: number) =>
      showcaseFigures(input({ served: { ...rate(n, of), percent: Math.round((100 * n) / of) } })).find((f) => f.key === "served")?.value;
    expect(served(996, 1000)).toBe("over 99%");
    expect(served(4, 1000)).toBe("under 1%");
    expect(served(1000, 1000)).toBe("100%");
  });

  it("while the figures are too young: bytes and counts so far, no share", () => {
    const f = showcaseFigures(input({ warming: true }));
    expect(f.map((x) => x.value)).toEqual(["36.7 MB", "4.08 MB", "3,122"]);
    expect(f[0].detail).toBe("saved of 54.4 MB so far, sizes before compression, since the web server started 1 d 2 h ago.");
    expect(f[2].detail).toBe("of 12,006 CSS, JavaScript and image requests so far, since the web server started 1 d 2 h ago.");
  });

  it("a minor figure from the optimizer's cache keeps its tile: the set of tiles does not change with the counters", () => {
    const f = showcaseFigures(input({ optimizerCache: figure(57_200_000, 56_960_000) }));
    expect(f.map((x) => x.key)).toEqual(["module", "optimizer", "served"]);
    expect(f[1].value).toBe("under 1% smaller");
  });

  it("a larger result says how much more, never 0 B saved", () => {
    const [m] = showcaseFigures(input({ module: figure(1000, 1040) }));
    expect(m.value).toBe("4% larger");
    expect(m.detail).toBe("40 B more than 1,000 B, sizes before compression, since the web server started 1 d 2 h ago.");
  });

  it("a figure with nothing counted keeps its tile and says so; only a figure the module does not report has none", () => {
    const none = showcaseFigures(input({ inPlaceRequests: 0 }));
    expect(none.map((x) => x.key)).toEqual(["module", "optimizer", "served"]);
    expect(none[2]).toMatchObject({ value: "—", detail: "No CSS, JavaScript and image requests counted since the web server started 1 d 2 h ago." });
    const figures = showcaseFigures(input({ module: figure(0, 0), optimizerCache: figure(1000, 400), served: rate(0, 0) }));
    expect(figures.map((f) => [f.key, f.value])).toEqual([["module", "—"], ["optimizer", "60% smaller"], ["served", "—"]]);
    expect(figures[0].detail).toBe("no optimized response sent yet, since the web server started 1 d 2 h ago.");
    expect(showcaseFigures(input({ module: null, optimizerCache: null, served: null }))).toEqual([]);
  });

  it("names the host behind most of the module's figure, only in the split's window (since the start)", () => {
    const mostly = { host: "demo.example.test", share: "99%" };
    expect(showcaseFigures(input({ mostly }))[0].note).toBe("Mostly demo.example.test (99%).");
    const day = { module: figure(209_715_200, 52_428_800), cache: null };
    expect(showcaseFigures(input({ mostly, window: { kind: "day", day } }))[0].note).toBeUndefined();
    expect(showcaseFigures(input({ mostly, window: { kind: "too-early" } }))[0].note).toBeUndefined();
    expect(showcaseFigures(input())[0].note).toBeUndefined();
  });

  describe("right after a start", () => {
    const YOUNG = "since the web server started about 20 min ago";
    const day = { module: figure(209_715_200, 52_428_800), cache: figure(12_582_912, 11_534_336) };

    it("a young figure leads with the statistics log's last 24 hours, says so, and gives the figure since the start after it", () => {
      const f = showcaseFigures(input({ module: figure(40_960, 40_955), optimizerCache: figure(100_000, 99_000), since: YOUNG, window: { kind: "day", day } }));
      expect(f.map((x) => x.key)).toEqual(["module", "optimizer", "served"]);
      expect(f[0]).toEqual({
        key: "module",
        label: "Saved by the module",
        value: "75% smaller",
        detail: "150 MB of 200 MB, sizes before compression, over the last 24 hours, from the statistics log. Since the web server started about 20 min ago: 5 B saved of 40.0 KB.",
      });
      // The optimizer's cache over the same 24 hours, so the two tiles share a window.
      expect(f[1].value).toBe("8% smaller");
      expect(f[1].detail).toBe("1.00 MB of 12.0 MB, sizes as sent, over the last 24 hours, from the statistics log. Not included in Saved by the module.");
      // No tile states the near-zero figure as its value.
      expect(f.map((x) => x.value)).not.toContain("3 B");
      expect(f.map((x) => x.value)).not.toContain("under 1% smaller");
    });

    it("while the module's day leads, a near-zero cache figure over that day is not the cache's value either", () => {
      // The module's day 150 MB of 200 MB; the cache's 100 B of 20.0 KB, and 100 B of 20.0 KB since a start 20 min ago.
      const flat = { module: day.module, cache: figure(20_480, 20_380) };
      const cache = figure(20_480, 20_380);
      const at = 1_790_000_000_000;
      const periods = [{ key: "day" as const, label: "Last 24 hours", kind: "covered" as const, module: flat.module, cache: flat.cache }];
      const window = { kind: "day" as const, day: flat };
      const cacheWindow = cacheHeadlineWindow(cache, window, at - 20 * 60_000, at, periods);
      const [, c] = showcaseFigures(input({ module: figure(40_960, 40_955), optimizerCache: cache, since: YOUNG, window, cacheWindow }));
      expect(c.value).toBe("Too early for figures");
      expect(c.value).not.toContain("under 1%");
      expect(c.detail).not.toContain("over the last 24 hours");
    });

    it("the optimizer's cache's own window: a near-zero figure is never its value", () => {
      const tiny = figure(204_800, 204_650);
      const cacheOf = (cacheWindow: ShowcaseInput["cacheWindow"]) => showcaseFigures(input({ optimizerCache: tiny, since: YOUNG, cacheWindow }))[1];
      expect(cacheOf({ kind: "too-early" })).toMatchObject({
        value: "Too early for figures",
        detail: "150 B saved of 200 KB so far, sizes as sent, since the web server started about 20 min ago. Not included in Saved by the module.",
      });
      expect(cacheOf({ kind: "little-traffic" })).toMatchObject({
        value: "Not enough traffic yet",
        detail: "Too few bytes to show a saving: 150 B saved of 200 KB so far, sizes as sent, since the web server started about 20 min ago. Not included in Saved by the module.",
        state: true,
      });
      expect(cacheOf({ kind: "reading" }).value).toBe("Reading…");
      expect(cacheOf({ kind: "day", day }).detail).toBe("1.00 MB of 12.0 MB, sizes as sent, over the last 24 hours, from the statistics log. Not included in Saved by the module.");
    });

    it("nothing sent by the module since the start names the module, so it cannot read against the served share", () => {
      const [m] = showcaseFigures(input({ module: figure(0, 0), since: YOUNG, window: { kind: "day", day } }));
      expect(m.detail).toBe(
        "150 MB of 200 MB, sizes before compression, over the last 24 hours, from the statistics log. The module has sent no optimized response since the web server started about 20 min ago.",
      );
      expect(m.detail).not.toContain("Nothing sent");
    });

    it("without a log, a young figure near zero is too early: its bytes in the context, not as the value", () => {
      const [m] = showcaseFigures(input({ module: figure(40_960, 40_955), since: YOUNG, window: { kind: "too-early" } }));
      expect(m.value).toBe("Too early for figures");
      expect(m.detail).toBe("5 B saved of 40.0 KB so far, sizes before compression, since the web server started about 20 min ago.");
    });

    it("while the log has not answered, a near-zero figure is not the value: the tile says it is reading", () => {
      const [m] = showcaseFigures(input({ module: figure(40_000, 39_995), window: { kind: "reading" } }));
      expect(m).toMatchObject({ value: "Reading…", detail: "Reading the statistics log for the last 24 hours." });
    });

    it("few bytes after many pages: little left to save, with the reason first", () => {
      const [m] = showcaseFigures(input({ module: figure(114_688, 114_676), window: { kind: "little-left" } }));
      expect(m).toMatchObject({ value: "Little left to save", state: true });
      expect(m.detail).toBe(
        "The files the module sent were already almost as small as it can make them. 12 B saved of 112 KB so far, sizes before compression, since the web server started 1 d 2 h ago.",
      );
    });

    it("names what holds savings back in place of little left to save", () => {
      const [m] = showcaseFigures(input({ module: figure(114_688, 114_676), window: { kind: "held-back", by: "Domain not authorized (12)" } }));
      expect(m).toMatchObject({ value: "Little saved so far", state: true });
      expect(m.detail).toBe(
        "Holding savings back: Domain not authorized (12). 12 B saved of 112 KB so far, sizes before compression, since the web server started 1 d 2 h ago.",
      );
    });

    it("answers from the optimizer's cache without a size to compare are not nothing sent", () => {
      const cacheOf = (cacheAnswers: number, cacheWindow?: ShowcaseInput["cacheWindow"]) =>
        showcaseFigures(input({ optimizerCache: figure(0, 0), since: YOUNG, cacheAnswers, cacheWindow }))[1];
      const unknown =
        "Sizes not known: 3,122 answers were sent from the optimizer's cache, none with a size to compare. Since the web server started about 20 min ago. Not included in Saved by the module.";
      expect(cacheOf(3_122)).toMatchObject({ value: "—", detail: unknown });
      expect(cacheOf(3_122, { kind: "day", day: { ...day, cache: null } }).detail).toBe(unknown);
      expect(cacheOf(1).detail).toContain("Sizes not known: 1 answer was sent from the optimizer's cache, without a size to compare.");
      expect(cacheOf(0).detail).toContain("no response from the optimizer's cache yet");
    });

    it("past 30 min without a log figure, a figure over too few bytes is not enough traffic yet, its bytes in the context", () => {
      const [m] = showcaseFigures(input({ module: figure(40_000, 39_995), window: { kind: "little-traffic" } }));
      // A short value for a narrow tile, in smaller type; the reason leads the context.
      expect(m.value).toBe("Not enough traffic yet");
      expect(m.state).toBe(true);
      expect(m.detail).toBe("Too few bytes to show a saving: 5 B saved of 39.1 KB so far, sizes before compression, since the web server started 1 d 2 h ago.");
    });
  });
});

describe("the HTML cache's figure", () => {
  const SINCE = "since the web server started 1 d 2 h ago";
  const a = (over: Partial<Parameters<typeof htmlCacheFigure>[0] & object> = {}) => ({
    served: 41_166, base: 105_434, percent: 39.04, overBase: false, lookups: null, ...over,
  });
  const latency = (fast: number, slow: number) =>
    new Map([["daemon_html_latency_served_browser_us", { buckets: [{ start: 0, limit: 100_000, count: fast }, { start: 100_000, limit: 200_000, count: slow }], min: null, max: null }]]);

  it("is the share with its base and how quickly those pages were ready", () => {
    expect(htmlCacheFigure(a(), latency(98, 2), SINCE, false)).toEqual({
      key: "html",
      label: "HTML pages served from the cache (experimental)",
      value: "39%",
      detail: "41,166 of 105,434 pages answered, since the web server started 1 d 2 h ago.",
      note: "98% of pages served from the cache were ready in under 100 ms.",
    });
    // Too few timed pages, or none read: the share alone.
    expect(htmlCacheFigure(a(), latency(9, 1), SINCE, false)).not.toHaveProperty("note");
    expect(htmlCacheFigure(a(), undefined, SINCE, false)).not.toHaveProperty("note");
  });

  it("is a count while the figures are young, and absent without a share to state", () => {
    expect(htmlCacheFigure(a(), latency(98, 2), SINCE, true)).toMatchObject({ value: "41,166" });
    for (const none of [null, undefined, a({ served: 0, percent: 0 }), a({ served: 5, base: 19 }), a({ base: 0, percent: null }), a({ overBase: true })]) {
      expect(htmlCacheFigure(none, undefined, SINCE, false)).toBeNull();
    }
  });
});

describe("the product sentence", () => {
  it("says what the product does, and nothing more", () => {
    expect(SHOWCASE_SENTENCE).toBe("mod_pagespeed optimizes web pages and their images, scripts and styles on the fly, in the web server.");
  });
});

describe("landedBare", () => {
  it("is an address that names no page", () => {
    expect(["", "#", "#/"].map(landedBare)).toEqual([true, true, true]);
    expect(landedBare("#/overview")).toBe(false);
  });
});

describe("imageCandidates", () => {
  it("takes photo formats first, then the most stored copies, skipping what cannot be opened", () => {
    const keys = imageCandidates([
      { url: "/a.css", hostname: "a.test", scheme: "https", alternate_count: 9 },
      { url: "/apple-touch-icon.png", hostname: "a.test", scheme: "https", alternate_count: 8 },
      { url: "/anim.gif", hostname: "a.test", scheme: "https", alternate_count: 7 },
      { url: "/hero.JPG?v=1", hostname: "a.test", scheme: "https", alternate_count: 5 },
      { url: "/photo.webp", hostname: "a.test", scheme: "https", alternate_count: 2 },
      { url: "no-slash.png", hostname: "a.test", scheme: "https", alternate_count: 50 },
    ]);
    expect(keys.map((k) => k.url)).toEqual(["/hero.JPG?v=1", "/photo.webp", "/apple-touch-icon.png"]);
    expect(imageCandidates(undefined)).toEqual([]);
  });
});

describe("bestImagePair", () => {
  const alt = (id: number, format: string, size: number, original: number, extra: Record<string, unknown> = {}) => ({
    alternate_id: id, size, original_size: original, format, viewport: "desktop", density: "1x", save_data: false,
    content_type: "image", origin_content_type: "image/png", is_sentinel: false, ...extra,
  });
  it("picks the copy that saved the most, beside the original of its shape, a WebP or JPEG before an AVIF", () => {
    const rows = toVariantRows({ alternates: [alt(0, "original", 45_210, 45_210), alt(1, "webp", 30_984, 45_210), alt(2, "avif", 28_120, 45_210)] });
    // The AVIF copy saved more, but the WebP one is shown: AVIF is the one most likely to look different.
    expect(bestImagePair(rows)).toEqual({ beforeId: 0, afterId: 1, beforeBytes: 45_210, afterBytes: 30_984, format: "webp" });
    expect(pairCaptions(bestImagePair(rows)!)).toEqual({ before: "Before: the original, 44.2 KB", after: "After: WebP, 30.3 KB, 31% smaller" });
    // With only an AVIF copy smaller than the original, that one.
    const onlyAvif = toVariantRows({ alternates: [alt(0, "original", 45_210, 45_210), alt(1, "webp", 46_000, 45_210), alt(2, "avif", 28_120, 45_210)] });
    expect(bestImagePair(onlyAvif)).toMatchObject({ afterId: 2, format: "avif" });
    expect(pairCaptions(bestImagePair(onlyAvif)!).after).toBe("After: AVIF, 27.5 KB, 38% smaller");
  });
  it("falls back to the original bytes the optimizer keeps; no smaller copy is no pair", () => {
    const rows = toVariantRows({
      alternates: [alt(1, "webp", 30_000, 45_000), { alternate_id: 7, is_sentinel: true, sentinel_name: "original_content", size: 45_000 }],
    });
    expect(bestImagePair(rows)?.beforeId).toBe(7);
    expect(bestImagePair(toVariantRows({ alternates: [alt(0, "original", 100, 100), alt(1, "webp", 120, 100)] }))).toBeNull();
  });
});

describe("exampleFrom", () => {
  const key = (url: string) => ({ url, host: "a.test", scheme: "https" as const });
  const pair = (before: number, after: number) => ({ beforeId: 0, afterId: 1, beforeBytes: before, afterBytes: after, format: "webp" });
  it("takes the first image with a large original, not a small icon that saved more of itself", () => {
    expect(EXAMPLE_MIN_BYTES).toBe(30 * 1024);
    const found = exampleFrom([
      { key: key("/icon.png"), pair: pair(5_000, 1_200) },
      { key: key("/none.jpg"), pair: null },
      { key: key("/photo.jpg"), pair: pair(120_000, 80_000) },
    ]);
    expect(found?.key.url).toBe("/photo.jpg");
  });
  it("without a large one, the one that saved the most; none at all is null", () => {
    expect(exampleFrom([{ key: key("/a.png"), pair: pair(5_000, 4_000) }, { key: key("/b.png"), pair: pair(9_000, 3_000) }])?.key.url).toBe("/b.png");
    expect(exampleFrom([{ key: key("/a.png"), pair: null }])).toBeNull();
    expect(exampleFrom([])).toBeNull();
  });
});

describe("the kept example", () => {
  const memory = (): Storage => {
    const m = new Map<string, string>();
    return {
      get length() {
        return m.size;
      },
      clear: () => m.clear(),
      getItem: (k: string) => m.get(k) ?? null,
      key: (i: number) => [...m.keys()][i] ?? null,
      removeItem: (k: string) => void m.delete(k),
      setItem: (k: string, v: string) => void m.set(k, v),
    };
  };
  const found: KeptPair = {
    key: { url: "/hero.png", host: "www.example.test", scheme: "https" },
    pair: { beforeId: 0, afterId: 2, beforeBytes: 45_000, afterBytes: 31_000, format: "webp" },
  };

  it("is kept per console for an hour, a found image or none", () => {
    const st = memory();
    expect(readKeptPair(st, "/a", 1000)).toBeUndefined();
    keepPair(st, "/a", 1000, found);
    expect(readKeptPair(st, "/a", 1000 + KEPT_PAIR_MS - 1)).toEqual(found);
    expect(readKeptPair(st, "/b", 1000)).toBeUndefined();
    expect(readKeptPair(st, "/a", 1000 + KEPT_PAIR_MS)).toBeUndefined();
    keepPair(st, "/a", 5000, null);
    expect(readKeptPair(st, "/a", 5000)).toBeNull();
  });

  it("a storage that refuses or holds junk is no kept example, never an error", () => {
    const refusing = { getItem: () => { throw new Error("denied"); }, setItem: () => { throw new Error("full"); } } as unknown as Storage;
    expect(() => keepPair(refusing, "/a", 1, found)).not.toThrow();
    expect(readKeptPair(refusing, "/a", 1)).toBeUndefined();
    expect(readKeptPair(undefined, "/a", 1)).toBeUndefined();
    const st = memory();
    st.setItem("ps-showcase-pair:/a", "{not json");
    expect(readKeptPair(st, "/a", 1)).toBeUndefined();
    st.setItem("ps-showcase-pair:/a", JSON.stringify({ at: 1, found: { key: { url: 1 }, pair: {} } }));
    expect(readKeptPair(st, "/a", 1)).toBeUndefined();
  });
});

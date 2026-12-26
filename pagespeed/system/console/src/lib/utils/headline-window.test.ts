// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { ApiError } from "$lib/api/client";
import { figure } from "./delivered";
import { cacheHeadlineWindow, headlineWindow, LOG_REFETCH_MS, loggedDay, nearZeroFigure, pagesProcessed, RecentLogReader, YOUNG_MS, youngFigure } from "./headline-window";
import type { RecentPeriod } from "./ledger";

const NOW = 1_790_000_000_000;
const MIN = 60_000;
const DAY = { module: figure(209_715_200, 52_428_800), cache: figure(12_582_912, 11_534_336) };

describe("nearZeroFigure and youngFigure", () => {
  it("near zero: nothing sent, under 1 MB of originals, or under 1% smaller; a larger result is a figure", () => {
    expect(nearZeroFigure(null)).toBe(true);
    expect(nearZeroFigure(figure(0, 0))).toBe(true);
    expect(nearZeroFigure(figure(40_960, 40_955))).toBe(true);
    expect(nearZeroFigure(figure(900_000, 100_000))).toBe(true);
    expect(nearZeroFigure(figure(8_388_608, 8_380_000))).toBe(true);
    expect(nearZeroFigure(figure(8_388_608, 419_430))).toBe(false);
    expect(nearZeroFigure(figure(2_000_000, 2_400_000))).toBe(false);
  });

  it("young: under 30 min since the start, or near zero", () => {
    const big = figure(8_388_608, 419_430);
    expect(youngFigure(big, NOW - 20 * MIN, NOW)).toBe(true);
    expect(youngFigure(big, NOW - YOUNG_MS, NOW)).toBe(false);
    expect(youngFigure(big, null, NOW)).toBe(false);
    expect(youngFigure(figure(40_960, 40_955), NOW - 26 * 3_600_000, NOW)).toBe(true);
  });
});

describe("loggedDay", () => {
  const covered = (module: ReturnType<typeof figure> | null, cache: ReturnType<typeof figure> | null): RecentPeriod[] => [
    { key: "day", label: "Last 24 hours", kind: "covered", module, cache },
    { key: "week", label: "Last 7 days", kind: "short" },
  ];
  it("is the log's last 24 hours where the log covers them and the module counted", () => {
    expect(loggedDay(covered(DAY.module, DAY.cache))).toEqual(DAY);
    expect(loggedDay(covered(DAY.module, figure(0, 0)))).toEqual({ module: DAY.module, cache: null });
    expect(loggedDay(covered(figure(0, 0), DAY.cache))).toBeNull();
    expect(loggedDay([{ key: "day", label: "Last 24 hours", kind: "short" }])).toBeNull();
    expect(loggedDay(null)).toBeNull();
  });
});

describe("headlineWindow", () => {
  it("a young figure leads with the log's last 24 hours when they counted more", () => {
    expect(headlineWindow(figure(40_960, 40_955), NOW - 20 * MIN, NOW, DAY)).toEqual({ kind: "day", day: DAY });
    // 20 min in, a burst: 95% of 8.00 MB is still young, the day leads.
    expect(headlineWindow(figure(8_388_608, 419_430), NOW - 20 * MIN, NOW, DAY).kind).toBe("day");
    // Nothing sent since the start: the day leads too.
    expect(headlineWindow(figure(0, 0), NOW - 5 * MIN, NOW, DAY).kind).toBe("day");
  });

  it("a figure past 30 min, over 1 MB and 1% smaller keeps its own window", () => {
    expect(headlineWindow(figure(8_388_608, 419_430), NOW - 40 * MIN, NOW, DAY)).toEqual({ kind: "since-start" });
  });

  it("few bytes after many pages, hardly smaller: little left to save, not a lack of traffic", () => {
    const HOUR = 3_600_000;
    const at = 1_800_000_000_000;
    const kind = (f: ReturnType<typeof figure>, pages: number, hours = 10) =>
      headlineWindow(f, at - hours * HOUR, at, null, false, undefined, pages).kind;
    // 12 B saved of 112 KB over 1,159 pages.
    expect(kind(figure(114_688, 114_676), 1_159)).toBe("little-left");
    expect(kind(figure(114_688, 114_676), 99)).toBe("little-traffic");
    // Something the operator can act on holds savings back: that is named instead.
    const held = (f: ReturnType<typeof figure>, pages: number) =>
      headlineWindow(f, at - 10 * HOUR, at, null, false, undefined, pages, "Domain not authorized (12)");
    expect(held(figure(114_688, 114_676), 1_159)).toEqual({ kind: "held-back", by: "Domain not authorized (12)" });
    expect(held(figure(114_688, 114_676), 99)).toEqual({ kind: "little-traffic" });
    // A real share of few bytes: more traffic would show it.
    expect(kind(figure(114_688, 50_000), 1_159)).toBe("little-traffic");
    // Sent larger is no "nothing left"; just started is still too early.
    expect(kind(figure(114_688, 115_000), 1_159)).toBe("little-traffic");
    expect(kind(figure(114_688, 114_676), 1_159, 0.2)).toBe("too-early");
    expect(pagesProcessed({ total_rewrite_count: 1_159 })).toBe(1_159);
    expect(pagesProcessed({})).toBe(0);
    expect(pagesProcessed(null)).toBe(0);
  });

  it("without a log: a young figure near zero is too early; an old one over too few bytes is not enough traffic yet", () => {
    expect(headlineWindow(figure(40_960, 40_955), NOW - 20 * MIN, NOW, null)).toEqual({ kind: "too-early" });
    expect(headlineWindow(figure(40_960, 40_955), NOW - 26 * 3_600_000, NOW, null)).toEqual({ kind: "little-traffic" });
    expect(headlineWindow(figure(40_960, 40_955), NOW - YOUNG_MS, NOW, null)).toEqual({ kind: "little-traffic" });
    // Over 1 MB of originals and under 1% smaller past 30 min: the server's steady state, stated.
    expect(headlineWindow(figure(50_000_000, 49_900_000), NOW - 26 * 3_600_000, NOW, null)).toEqual({ kind: "since-start" });
    expect(headlineWindow(figure(0, 0), NOW - 5 * MIN, NOW, null)).toEqual({ kind: "since-start" });
    expect(headlineWindow(figure(8_388_608, 419_430), NOW - 20 * MIN, NOW, null)).toEqual({ kind: "since-start" });
  });

  it("a near-zero figure waits for the log while it has not answered, whatever its age", () => {
    expect(headlineWindow(figure(40_000, 39_995), NOW - 20 * MIN, NOW, null, true)).toEqual({ kind: "reading" });
    expect(headlineWindow(figure(40_000, 39_995), NOW - 26 * 3_600_000, NOW, null, true)).toEqual({ kind: "reading" });
    expect(headlineWindow(figure(0, 0), NOW - 5 * MIN, NOW, null, true)).toEqual({ kind: "reading" });
    // A figure that is not near zero is stated while the log is read.
    expect(headlineWindow(figure(8_000_000, 400_000), NOW - 40 * MIN, NOW, null, true)).toEqual({ kind: "since-start" });
    expect(headlineWindow(figure(8_000_000, 400_000), NOW - 20 * MIN, NOW, null, true)).toEqual({ kind: "since-start" });
  });

  it("a log day that is itself near zero never leads", () => {
    // 50 B saved of 1 MB over the day: under 1% smaller.
    const flat = { module: figure(1_000_000, 999_950), cache: null };
    expect(headlineWindow(figure(40_000, 39_995), NOW - 20 * MIN, NOW, flat)).toEqual({ kind: "too-early" });
    expect(headlineWindow(figure(40_000, 39_995), NOW - 26 * 3_600_000, NOW, flat)).toEqual({ kind: "little-traffic" });
    // Under 1 MB of originals over the day.
    const small = { module: figure(500_000, 100_000), cache: null };
    expect(headlineWindow(figure(40_000, 39_995), NOW - 20 * MIN, NOW, small)).toEqual({ kind: "too-early" });
  });

  it("a log day that counted no more than the figure since the start does not lead", () => {
    const small = { module: figure(20_000, 19_990), cache: null };
    expect(headlineWindow(figure(40_960, 40_955), NOW - 20 * MIN, NOW, small)).toEqual({ kind: "too-early" });
  });
});

describe("cacheHeadlineWindow", () => {
  const periods = (module: ReturnType<typeof figure> | null, cache: ReturnType<typeof figure> | null): RecentPeriod[] => [
    { key: "day", label: "Last 24 hours", kind: "covered", module, cache },
  ];
  // 150 B saved of 200 KB since the start: near zero.
  const tiny = figure(204_800, 204_650);

  it("follows the module's window while that is the log's last 24 hours", () => {
    const moduleDay = { kind: "day" as const, day: DAY };
    expect(cacheHeadlineWindow(tiny, moduleDay, NOW - 20 * MIN, NOW, periods(DAY.module, DAY.cache))).toBe(moduleDay);
  });

  it("not where the cache's figure over that day is itself near zero: then the cache's own rule", () => {
    // The module's day 150 MB of 200 MB; the cache's 100 B of 20.0 KB.
    const flat = { module: DAY.module, cache: figure(20_480, 20_380) };
    const moduleDay = { kind: "day" as const, day: flat };
    const p = periods(flat.module, flat.cache);
    expect(cacheHeadlineWindow(tiny, moduleDay, NOW - 20 * MIN, NOW, p)).toEqual({ kind: "too-early" });
    expect(cacheHeadlineWindow(tiny, moduleDay, NOW - 26 * 3_600_000, NOW, p)).toEqual({ kind: "little-traffic" });
    // A cache that sent nothing over the day still follows the module's day ("no response from it").
    const none = { kind: "day" as const, day: { module: DAY.module, cache: null } };
    expect(cacheHeadlineWindow(tiny, none, NOW - 20 * MIN, NOW, periods(DAY.module, null))).toBe(none);
  });

  it("otherwise a young or near-zero figure gets the module's rule on the cache's own day", () => {
    const since = { kind: "since-start" as const };
    // The log's day for the cache leads, also where the module counted nothing in it.
    expect(cacheHeadlineWindow(tiny, since, NOW - 20 * MIN, NOW, periods(null, DAY.cache))).toEqual({
      kind: "day",
      day: { module: figure(0, 0), cache: DAY.cache },
    });
    expect(cacheHeadlineWindow(tiny, since, NOW - 20 * MIN, NOW, null)).toEqual({ kind: "too-early" });
    expect(cacheHeadlineWindow(tiny, since, NOW - 26 * 3_600_000, NOW, null)).toEqual({ kind: "little-traffic" });
    expect(cacheHeadlineWindow(tiny, since, NOW - 26 * 3_600_000, NOW, null, true)).toEqual({ kind: "reading" });
    // A cache day that is itself near zero never leads.
    expect(cacheHeadlineWindow(tiny, since, NOW - 26 * 3_600_000, NOW, periods(DAY.module, figure(1_000_000, 999_950)))).toEqual({ kind: "little-traffic" });
    // A figure to state keeps its own window.
    expect(cacheHeadlineWindow(figure(8_388_608, 419_430), since, NOW - 40 * MIN, NOW, null)).toEqual({ kind: "since-start" });
  });
});

describe("RecentLogReader", () => {
  it("reads once, then not again for 15 minutes; a busy first answer is tried again; a log that is off is said", async () => {
    let now = NOW;
    let calls = 0;
    let answer: () => Promise<unknown> = () => Promise.resolve({ timestamps: [now], variables: {} });
    const reader = new RecentLogReader(() => {
      calls++;
      return answer() as never;
    }, () => now);
    await reader.refresh();
    expect(calls).toBe(1);
    expect(reader.readAt).toBe(NOW);
    now += LOG_REFETCH_MS - 1;
    await reader.refresh();
    expect(calls).toBe(1);
    const busy = new RecentLogReader(() => {
      calls++;
      return Promise.reject(new ApiError(429, "busy"));
    }, () => now);
    await busy.refresh();
    await busy.refresh();
    expect(calls).toBe(3);
    expect(busy.view).toBeNull();
    answer = () => Promise.reject(new ApiError(404, "console_logger must be enabled to use '?json' query parameter."));
    const off = new RecentLogReader(() => answer() as never, () => now);
    expect(await off.refresh()).toEqual({ kind: "no-log" });
    expect(off.settled).toBe(true);
  });

  it("is settled after the first answer or failure, not after a busy answer", async () => {
    let answer: () => Promise<unknown> = () => Promise.reject(new ApiError(429, "busy"));
    const reader = new RecentLogReader(() => answer() as never, () => NOW);
    expect(reader.settled).toBe(false);
    await reader.refresh();
    expect(reader.settled).toBe(false);
    answer = () => Promise.reject(new ApiError(500, "Internal"));
    await reader.refresh();
    expect(reader.settled).toBe(true);
    expect(reader.view).toBeNull();
    const good = new RecentLogReader(() => Promise.resolve({ timestamps: [NOW], variables: {} }) as never, () => NOW);
    await good.refresh();
    expect(good.settled).toBe(true);
  });
});

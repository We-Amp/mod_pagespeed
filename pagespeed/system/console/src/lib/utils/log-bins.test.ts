// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import { LATENCY_AXIS, axisX, histogramUnit, logBins, percentileVisible, tickLabel, toMicros, type UnitBucket } from "./log-bins";

const two = (start: number, count: number): UnitBucket => ({ start, limit: start + 10 ** (Math.floor(Math.log10(start)) - 1), count });

describe("histogramUnit", () => {
  it("reads the unit from the module's histogram names", () => {
    const table: [string, "us" | "ms" | null][] = [
      ["daemon_html_latency_served_agent_us", "us"],
      ["daemon_html_latency_ineligible_browser_us", "us"],
      ["file_cache_hit_latency_us", "us"],
      ["http_fetch_latency_us", "us"],
      ["Html Time us Histogram", "us"],
      ["Beacon Reported Load Time (ms)", "ms"],
      ["Beacon Reported LCP (ms)", "ms"],
      ["Beacon Reported TTFB (ms)", "ms"],
      ["Pagespeed Resource Latency Histogram", "ms"],
      ["Rewrite Latency Histogram", "ms"],
      ["Backend Fetch First Byte Latency Histogram", "ms"],
      ["image_rewrite_latency_ok_ms", "ms"],
      ["image_webp_conversion_png_success_ms", "ms"],
      ["PropertyStoreLatencyAfterFastFinishCalledMs", "ms"],
      ["Beacon Reported CLS (milli-units)", null],
      ["file_cache_insert_size_bytes", null],
      ["shm_cache_get_count", null],
    ];
    for (const [name, unit] of table) expect(histogramUnit(name), name).toBe(unit);
  });

  it("converts milliseconds to the axis's microseconds", () => {
    expect(toMicros(5, "ms")).toBe(5_000);
    expect(toMicros(5, "us")).toBe(5);
  });
});

describe("the latency axis", () => {
  it("runs from 500 µs to 5 s with gridlines at 1 ms, 10 ms, 100 ms and 1 s", () => {
    expect(axisX(500, LATENCY_AXIS)).toBe(0);
    expect(axisX(5_000_000, LATENCY_AXIS)).toBe(1);
    expect(axisX(100_000, LATENCY_AXIS)).toBeCloseTo(Math.log10(200) / 4, 10);
    expect(axisX(50, LATENCY_AXIS)).toBe(0);
    expect(axisX(50_000_000, LATENCY_AXIS)).toBe(1);
    expect(LATENCY_AXIS.gridUs.map(tickLabel)).toEqual(["1 ms", "10 ms", "100 ms", "1 s"]);
    expect([LATENCY_AXIS.minUs, LATENCY_AXIS.maxUs].map(tickLabel)).toEqual(["500 µs", "5 s"]);
  });
});

describe("logBins", () => {
  it("keeps every sample, clamping those off the axis into its end bins", () => {
    const r = logBins([{ start: 40, limit: 41, count: 7 }, two(5_600, 100), two(150_000, 20), { start: 10_000_000, limit: Infinity, count: 3 }, { start: -Infinity, limit: 0, count: 1 }], "us", LATENCY_AXIS);
    expect(r.n).toBe(131);
    expect(r.bins).toHaveLength(40);
    expect(r.bins.reduce((s, b) => s + b.count, 0)).toBe(131);
    expect(r.clampedLow).toBe(8);
    expect(r.clampedHigh).toBe(3);
    expect(r.bins[0].count).toBe(8);
    expect(r.bins[39].count).toBe(3);
    expect(Math.max(...r.bins.map((b) => b.density))).toBe(1);
    expect(r.bins[0].startUs).toBe(500);
    expect(r.bins[39].limitUs).toBeCloseTo(5_000_000, 3);
  });

  it("puts a time recorded in milliseconds where the same time in microseconds goes", () => {
    const inMs = logBins([{ start: 5, limit: 6, count: 4 }], "ms", LATENCY_AXIS);
    const inUs = logBins([{ start: 5_000, limit: 6_000, count: 4 }], "us", LATENCY_AXIS);
    expect(inMs.bins.findIndex((b) => b.count > 0)).toBe(inUs.bins.findIndex((b) => b.count > 0));
    // A whole-millisecond bucket from 0 sits at half its limit, inside the axis.
    expect(logBins([{ start: 0, limit: 1, count: 2 }], "ms", LATENCY_AXIS).clampedLow).toBe(0);
  });

  it("splits the module's buckets at the 10 ms and 100 ms gridlines: the bucket below a gridline stays left of it", () => {
    for (const gridUs of [10_000, 100_000]) {
      // The bin edge nearest the gridline (10^0.3 is 1.995, so an edge falls just below it).
      const { bins } = logBins([{ start: 1, limit: 2, count: 0 }], "us", LATENCY_AXIS);
      const edge = bins.map((b) => b.startUs).reduce((a, b) => (Math.abs(b - gridUs) < Math.abs(a - gridUs) ? b : a));
      const below = logBins([{ start: gridUs * 0.99, limit: gridUs, count: 1 }], "us", LATENCY_AXIS).bins.find((b) => b.count > 0)!;
      const above = logBins([{ start: gridUs, limit: gridUs * 1.1, count: 1 }], "us", LATENCY_AXIS).bins.find((b) => b.count > 0)!;
      expect(below.limitUs, `${gridUs}`).toBeLessThanOrEqual(edge + 1e-6);
      expect(above.startUs, `${gridUs}`).toBeGreaterThanOrEqual(edge - 1e-6);
    }
  });

  it("has nothing to draw without samples", () => {
    const r = logBins([], "us", LATENCY_AXIS);
    expect(r.n).toBe(0);
    expect(r.bins.every((b) => b.count === 0 && b.density === 0)).toBe(true);
  });
});

describe("percentileVisible", () => {
  it("needs ten samples above the percentile", () => {
    expect([19, 20].map((n) => percentileVisible(50, n))).toEqual([false, true]);
    expect([99, 100].map((n) => percentileVisible(90, n))).toEqual([false, true]);
    expect([999, 1_000].map((n) => percentileVisible(99, n))).toEqual([false, true]);
    expect(percentileVisible(100, 1e9)).toBe(false);
  });
});

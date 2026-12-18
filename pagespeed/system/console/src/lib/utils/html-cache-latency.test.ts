// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { HistogramsResponse } from "$lib/api/types";
import {
  BIN_EDGES,
  LATENCY_ROWS,
  advanceWindow,
  bucketDelta,
  formatLocalMinute,
  formatMicros,
  latencyBins,
  latencyRows,
  latencySamples,
  latencySinceMs,
  latencySinceText,
  latencySnapshot,
  normalizeBuckets,
  percentileFromBuckets,
  sampleCount,
  windowSamples,
  type LatencyBucket,
  type LatencySample,
} from "./html-cache-latency";

const unit = (start: number, count: number): LatencyBucket => ({ start, limit: start + 1, count });
const sample = (buckets: LatencyBucket[], min: number | null = null, max: number | null = null): LatencySample => ({ buckets, min, max });

describe("percentileFromBuckets", () => {
  it("has no percentile below five samples, nor for an empty distribution", () => {
    expect(percentileFromBuckets(sample([]), 50)).toBeNull();
    expect(percentileFromBuckets(sample([unit(10, 4)], 10, 10), 50), "four samples").toBeNull();
    expect(percentileFromBuckets(sample([unit(10, 5)], 10, 10), 50)).toBe(10);
  });

  it("reads exact values from one-unit buckets", () => {
    // Ten samples 1..10, one per bucket.
    const s = sample(Array.from({ length: 10 }, (_, i) => unit(i + 1, 1)), 1, 10);
    expect(percentileFromBuckets(s, 50)).toBe(6); // the 6th smallest of 10
    expect(percentileFromBuckets(s, 90)).toBe(10);
    expect(percentileFromBuckets(s, 0)).toBe(1);
    expect(percentileFromBuckets(s, 100)).toBe(10);
  });

  it("spreads a wide bucket's samples over the part the recorded range leaves open", () => {
    // 10 samples in [1000, 1100), min 1000, max 1090: evenly from 1000 to 1090.
    const s = sample([{ start: 1000, limit: 1100, count: 10 }], 1000, 1090);
    expect(percentileFromBuckets(s, 0)).toBe(1000);
    expect(percentileFromBuckets(s, 50)).toBe(1050);
    expect(percentileFromBuckets(s, 90)).toBe(1090);
  });

  it("without a recorded range (a window) puts the first value at the bucket start", () => {
    const s = sample([{ start: 1000, limit: 1100, count: 10 }]);
    expect(percentileFromBuckets(s, 0)).toBe(1000);
    expect(percentileFromBuckets(s, 50)).toBe(1050);
    expect(percentileFromBuckets(s, 99)).toBe(1090);
  });

  it("keeps the estimate inside the recorded maximum", () => {
    const s = sample([unit(5, 5), { start: 200, limit: 220, count: 5 }], 5, 201);
    const p99 = percentileFromBuckets(s, 99)!;
    expect(p99).toBeGreaterThanOrEqual(200);
    expect(p99).toBeLessThanOrEqual(201);
  });

  it("reads the open top bucket as its start without a maximum, and up to the maximum with one", () => {
    const top = { start: 10_000_000, limit: Infinity, count: 5 };
    expect(percentileFromBuckets(sample([top]), 50)).toBe(10_000_000);
    expect(percentileFromBuckets(sample([top], 10_000_000, 12_000_000), 99)).toBeLessThanOrEqual(12_000_000);
  });

  it("does not fail on an underflow bucket without a start", () => {
    expect(percentileFromBuckets(sample([{ start: -Infinity, limit: 0, count: 5 }]), 50)).toBeNull();
  });

  it("matches the module's arithmetic on a mixed distribution", () => {
    // 100 samples: 80 at 40-41 µs, 15 in [1200, 1300), 5 in [9000, 10000); min 40, max 9500.
    const s = sample([unit(40, 80), { start: 1200, limit: 1300, count: 15 }, { start: 9000, limit: 10000, count: 5 }], 40, 9500);
    // count_below 50: rank 51 of 80 in [40, 41), min inside: 40 + 50/80.
    expect(percentileFromBuckets(s, 50)).toBe(40.625);
    // count_below 90: rank 11 of 15 in [1200, 1300) with no min/max inside: 1200 + 10/15 * 100.
    expect(percentileFromBuckets(s, 90)).toBeCloseTo(1266.67, 1);
    // count_below 99: rank 5 of 5 in [9000, 9500] (max inside, min not): the last value sits at the max.
    expect(percentileFromBuckets(s, 99)).toBe(9500);
  });
});

describe("normalizeBuckets", () => {
  it("turns null bounds into open ends, drops empty buckets and sorts", () => {
    expect(
      normalizeBuckets([
        { start: 20, limit: 21, count: 2 },
        { start: 10_000_000, limit: null, count: 1 },
        { start: null, limit: 0, count: 0 },
        { start: 5, limit: 6, count: 3 },
      ]),
    ).toEqual([
      { start: 5, limit: 6, count: 3 },
      { start: 20, limit: 21, count: 2 },
      { start: 10_000_000, limit: Infinity, count: 1 },
    ]);
    expect(normalizeBuckets(undefined)).toEqual([]);
  });
});

describe("bucketDelta and the window", () => {
  const snap = (at: number, buckets: Record<string, LatencyBucket[]>, sinceMs: number | null = 1) => ({
    at,
    sinceMs,
    histograms: new Map(Object.entries(buckets)),
  });
  const served = LATENCY_ROWS[0].histogram;

  it("subtracts bucket by bucket, keeping only buckets that grew", () => {
    expect(bucketDelta([unit(5, 3), unit(9, 1)], [unit(5, 3), unit(9, 4), unit(12, 2)])).toEqual([unit(9, 3), unit(12, 2)]);
    expect(bucketDelta(undefined, [unit(5, 1)])).toEqual([unit(5, 1)]);
    expect(bucketDelta([unit(5, 1)], [unit(5, 1)])).toEqual([]);
  });

  it("reports a counter that went down as a restart", () => {
    expect(bucketDelta([unit(5, 3)], [unit(5, 2)])).toBeNull();
    expect(bucketDelta([unit(5, 3)], [])).toBeNull();
  });

  it("is a restart when the since stamp changed", () => {
    expect(windowSamples(snap(0, {}, 1), snap(1, {}, 2))).toBeNull();
  });

  it("starts the window at the newest read at least the window old", () => {
    const reads = [0, 60_000, 120_000, 400_000].map((at, i) => snap(at, { [served]: [unit(5, i + 1)] }));
    let history = [reads[0]];
    for (const r of reads.slice(1, 3)) history = advanceWindow(history, r, 300_000).history;
    // Before the window is full the oldest read is the base.
    const early = advanceWindow([reads[0]], reads[1], 300_000);
    expect(early.base?.at).toBe(0);
    const state = advanceWindow(history, reads[3], 300_000);
    expect(state.base?.at).toBe(60_000);
    expect(state.history.map((s) => s.at)).toEqual([60_000, 120_000, 400_000]);
    const rows = latencyRows(windowSamples(state.base!, reads[3])!);
    expect(rows[0].count).toBe(2);
  });

  it("has no base after a single read, and starts over after a restart", () => {
    expect(advanceWindow([], snap(0, {})).base).toBeNull();
    const restarted = advanceWindow([snap(0, { [served]: [unit(5, 9)] })], snap(10_000, { [served]: [unit(5, 1)] }));
    expect(restarted.reset).toBe(true);
    expect(restarted.base).toBeNull();
    expect(restarted.history).toHaveLength(1);
  });
});

describe("rows, bins and labels", () => {
  const response: HistogramsResponse = {
    histograms: [
      {
        name: "daemon_html_latency_served_agent_us",
        count: 6,
        avg: 60,
        stddev: 1,
        min: 50,
        median: 55,
        max: 1200,
        p90: 1200,
        p95: 1200,
        p99: 1200,
        buckets: [unit(50, 5), { start: 1200, limit: 1300, count: 1 }],
      },
      { name: "Html Time us Histogram", count: 1, avg: 1, stddev: 0, min: 1, median: null, max: 1, p90: null, p95: null, p99: null, buckets: [unit(1, 1)] },
    ],
  };

  it("gives every row, with no samples where the module served no histogram", () => {
    const rows = latencyRows(latencySamples(response));
    expect(rows.map((r) => r.key)).toEqual(LATENCY_ROWS.map((r) => r.key));
    expect(rows[0].count).toBe(6);
    expect(rows[0].cells.map((c) => c.kind)).toEqual(["value", "value", "value"]);
    for (const r of rows.slice(1)) {
      expect(r.count).toBe(0);
      expect(r.cells).toEqual([]);
      expect(r.bins).toEqual([]);
    }
  });

  it("only reads the latency histograms into a snapshot", () => {
    const s = latencySnapshot(response, 5, 1);
    expect([...s.histograms.keys()]).toEqual(["daemon_html_latency_served_agent_us"]);
    expect(sampleCount({ buckets: s.histograms.get("daemon_html_latency_served_agent_us")!, min: null, max: null })).toBe(6);
  });

  it("regroups buckets into 1-2-5 bins between the first and last with samples", () => {
    expect(BIN_EDGES[0]).toBe(10);
    expect(BIN_EDGES[BIN_EDGES.length - 1]).toBe(10_000_000);
    const bins = latencyBins([unit(3, 2), unit(55, 4), { start: 1200, limit: 1300, count: 8 }]);
    expect(bins[0]).toEqual({ label: "under 10 µs", count: 2, width: 25 });
    expect(bins.map((b) => b.label)).toEqual([
      "under 10 µs",
      "10 µs–20 µs",
      "20 µs–50 µs",
      "50 µs–100 µs",
      "100 µs–200 µs",
      "200 µs–500 µs",
      "500 µs–1 ms",
      "1 ms–2 ms",
    ]);
    expect(bins[bins.length - 1]).toEqual({ label: "1 ms–2 ms", count: 8, width: 100 });
    expect(latencyBins([{ start: 10_000_000, limit: Infinity, count: 1 }])).toEqual([{ label: "10 s or more", count: 1, width: 100 }]);
    expect(latencyBins([])).toEqual([]);
  });

  it("formats microseconds in the unit that reads best", () => {
    expect(formatMicros(850)).toBe("850 µs");
    expect(formatMicros(1200)).toBe("1.20 ms");
    expect(formatMicros(999.7)).toBe("1.00 ms");
    expect(formatMicros(999_800)).toBe("1.00 s");
    expect(formatMicros(2_500_000)).toBe("2.50 s");
    expect(formatMicros(Number.NaN)).toBe("—");
  });
});

describe("the time base", () => {
  it("tells a module without the histograms from an unset stamp", () => {
    expect(latencySinceMs({})).toBeUndefined();
    expect(latencySinceMs(undefined)).toBeUndefined();
    expect(latencySinceMs({ daemon_html_latency_since_ms: 0 })).toBeNull();
    expect(latencySinceMs({ daemon_html_latency_since_ms: 1_790_000_000_000 })).toBe(1_790_000_000_000);
  });

  it("labels the start in local time with its age", () => {
    const since = new Date(2026, 11, 17, 9, 12).getTime();
    expect(formatLocalMinute(since)).toBe("2026-12-17 09:12");
    expect(latencySinceText(since, since + 3 * 3_600_000)).toBe("2026-12-17 09:12 (3 h ago)");
    expect(latencySinceText(since, since + 1_000)).toBe("2026-12-17 09:12 (less than a minute ago)");
    expect(latencySinceText(null, since)).toBeNull();
    expect(latencySinceText(since + 3_600_000, since), "a start in the future").toBeNull();
  });
});

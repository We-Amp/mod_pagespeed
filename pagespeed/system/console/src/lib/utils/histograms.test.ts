// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, it, expect } from "vitest";
import { bucketWidths, bucketShares, percentileCell, unitForHistogram } from "./histograms";

describe("bucketWidths", () => {
  it("scales bar widths to the largest bucket", () => {
    expect(
      bucketWidths([
        { start: 0, limit: 10, count: 2 },
        { start: 10, limit: 20, count: 4 },
      ]),
    ).toEqual([50, 100]);
  });

  it("returns an empty list for no buckets", () => {
    expect(bucketWidths([])).toEqual([]);
  });
});

describe("bucketShares", () => {
  it("computes each bucket's percent of the total and a running cumulative percent", () => {
    expect(
      bucketShares(
        [
          { start: 0, limit: 10, count: 2 },
          { start: 10, limit: 20, count: 4 },
          { start: 20, limit: 30, count: 4 },
        ],
        10,
      ),
    ).toEqual([
      { percent: 20, cumulative: 20 },
      { percent: 40, cumulative: 60 },
      { percent: 40, cumulative: 100 },
    ]);
  });

  it("returns an empty list for no buckets", () => {
    expect(bucketShares([], 0)).toEqual([]);
  });

  it("returns zero shares when the total is zero", () => {
    expect(bucketShares([{ start: 0, limit: 10, count: 0 }], 0)).toEqual([
      { percent: 0, cumulative: 0 },
    ]);
  });
});

describe("unitForHistogram", () => {
  it("reads the unit from the display name's last word", () => {
    expect(unitForHistogram("Html Time us")).toBe("µs");
    expect(unitForHistogram("Rewrite Latency ms")).toBe("ms");
  });

  it("also reads it from a raw counter suffix", () => {
    expect(unitForHistogram("rewrite_latency_ms")).toBe("ms");
    expect(unitForHistogram("cache_size_kb")).toBe("KB");
    expect(unitForHistogram("image_inline_max_bytes")).toBe("B");
  });

  it("an honest dash when the name carries no unit", () => {
    expect(unitForHistogram("Requests")).toBe("—");
    expect(unitForHistogram("")).toBe("—");
  });
});

describe("percentiles the table can honestly show", () => {
  // Live-like shapes.
  const shmHit = { min: 1, max: 1999, buckets: [{ start: 0, limit: 2000, count: 909_400 }, { start: 2000, limit: 4000, count: 27 }] };
  const getCount = { min: 1, max: 1, buckets: [{ start: 0, limit: 10, count: 5_000 }] };
  const constant607 = { min: 607, max: 607, buckets: [{ start: 600, limit: 700, count: 12 }] };
  const latency = { min: 1, max: 40_000, buckets: [{ start: 100, limit: 105, count: 50 }, { start: 1_000, limit: 2_000, count: 50 }] };
  it("a dominant [0, 2000) bucket reads 'under' its bound, never a median of 1000", () => {
    // The bound is the bucket's end, or the recorded maximum when that is lower.
    expect(percentileCell(1_000, shmHit)).toEqual({ kind: "under", limit: 1_999 });
    expect(percentileCell(1_000, { ...shmHit, max: 30_000 })).toEqual({ kind: "under", limit: 2_000 });
  });
  it("every sample the same: that value", () => {
    expect(percentileCell(5, getCount)).toEqual({ kind: "value", value: 1 });
    expect(percentileCell(650, constant607)).toEqual({ kind: "value", value: 607 });
  });
  it("a narrow bucket shows the value; a wide one away from 0 its range", () => {
    expect(percentileCell(102, latency)).toEqual({ kind: "value", value: 102 });
    expect(percentileCell(1_500, latency)).toEqual({ kind: "range", start: 1_000, limit: 2_000 });
  });
  it("a bound never goes past the recorded range", () => {
    const small = { min: 116, max: 184, buckets: [{ start: 0, limit: 10_000, count: 9 }] };
    expect(percentileCell(150, small)).toEqual({ kind: "under", limit: 184 });
    const mid = { min: 1_200, max: 1_800, buckets: [{ start: 1_000, limit: 2_000, count: 9 }] };
    expect(percentileCell(1_500, mid)).toEqual({ kind: "range", start: 1_200, limit: 1_800 });
  });
  it("an open top bucket ends at the recorded maximum, never at an infinite or empty bound", () => {
    const open = { min: 1, max: 9_000, buckets: [{ start: 0, limit: 10, count: 5 }, { start: 5_000, limit: Infinity, count: 95 }] };
    expect(percentileCell(7_000, open)).toEqual({ kind: "range", start: 5_000, limit: 9_000 });
    const broken = { min: null, max: null, buckets: [{ start: 5_000, limit: Number.NaN, count: 95 }] };
    expect(percentileCell(7_000, broken)).toEqual({ kind: "over", start: 5_000 });
    const zeroWidth = { min: 1, max: 6_000, buckets: [{ start: 5_000, limit: 5_000, count: 95 }] };
    expect(percentileCell(5_500, zeroWidth)).toEqual({ kind: "range", start: 5_000, limit: 6_000 });
  });
  it("a value outside the recorded range, or none, is not shown", () => {
    const spread = { min: 116, max: 184, buckets: [{ start: 100, limit: 150, count: 5 }, { start: 150, limit: 200, count: 5 }] };
    expect(percentileCell(92, spread)).toEqual({ kind: "none" });
    expect(percentileCell(null, spread)).toEqual({ kind: "none" });
  });
  it("names the unit of histograms whose name carries none or carries it inside", () => {
    expect(unitForHistogram("Rewrite Latency Histogram")).toBe("ms");
    expect(unitForHistogram("Pagespeed Resource Latency Histogram")).toBe("ms");
    expect(unitForHistogram("Html Time us Histogram")).toBe("µs");
  });
});

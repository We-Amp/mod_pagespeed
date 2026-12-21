// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, it, expect } from "vitest";
import type { HistogramJson } from "$lib/api/types";
import {
  TIME_AXIS,
  WHOLE_MS_FLOOR_US,
  FILE_CACHE_HOLDS_RESULTS,
  detailAxis,
  detailTitle,
  formatSizeTick,
  formatSize,
  formatWholeMs,
  histogramKind,
  markValue,
  histogramPage,
  percentileCell,
  percentileText,
  rangeRows,
  rowBinOptions,
  type HistogramRow,
} from "./histograms";
import { axisX, logBins } from "./log-bins";
import { percentileFromBuckets } from "./html-cache-latency";

/** A histogram in the leaf's shape; the leaf's own percentiles are not read. */
function h(name: string, buckets: { start: number; limit: number | null; count: number }[], extra: Partial<HistogramJson> = {}): HistogramJson {
  const count = buckets.reduce((s, b) => s + b.count, 0);
  const last = buckets[buckets.length - 1];
  return {
    name, count, avg: 1, stddev: 1, min: buckets[0].start, max: last.limit === null ? last.start : last.limit - 1,
    median: null, p90: null, p95: null, p99: null, buckets: buckets as HistogramJson["buckets"], ...extra,
  };
}
const unit = (start: number, count: number) => ({ start, limit: start + 1, count });

/** The page rewrite in whole milliseconds: most pages under 5 ms, a tail to 110 ms; 1,100 pages. */
const REWRITE = h("Rewrite Latency Histogram", [
  unit(0, 300), unit(1, 200), unit(2, 180), unit(3, 150), unit(4, 120), unit(5, 60), unit(6, 40), unit(8, 20), unit(12, 15), unit(25, 10),
  { start: 110, limit: 120, count: 5 },
]);

const LIST: HistogramJson[] = [
  h("image_rewrite_latency_ok_ms", [unit(8, 9)]),
  REWRITE,
  h("shm_cache_get_count", [unit(1, 500)]),
  h("shm_cache_hit_latency_us", [unit(13, 500), unit(57, 50)]),
  h("file_cache_hit_latency_us", [{ start: 20_000, limit: 21_000, count: 12 }]),
  h("shm_cache_insert_latency_us", [unit(8, 30)]),
  h("file_cache_small_hit_latency_us", [{ start: 760, limit: 770, count: 40 }]),
  h("daemon_html_latency_served_browser_us", [{ start: 5_800, limit: 5_900, count: 90 }], { avg: 5_850 }),
  h("http_fetch_latency_us", [{ start: 12_000, limit: 13_000, count: 40 }, { start: 23_000, limit: 24_000, count: 30 }]),
  h("daemon_html_latency_served_agent_us", [{ start: 5_600, limit: 5_700, count: 60 }], { avg: 5_650 }),
  h("file_cache_insert_size_bytes", [{ start: 1_200, limit: 1_300, count: 40 }]),
  h("Beacon Reported CLS (milli-units)", [unit(50, 30)]),
  h("Html Time us Histogram", [{ start: 240, limit: 250, count: 300 }]),
  h("pcache-cohorts-dom_hit_latency_us", [unit(20, 10)]),
  h("Backend Fetch First Byte Latency Histogram", [{ start: 300, limit: 310, count: 20 }]),
];

const rowOf = (key: string): HistogramRow => {
  const p = histogramPage(LIST);
  const all = [...p.groups.flatMap((g) => g.rows), ...p.sizes, ...p.others, ...p.uninformative];
  const row = all.find((r) => r.key === key);
  if (row === undefined) throw new Error(key);
  return row;
};

describe("the page's groups", () => {
  it("opens with the three rows to start from, in their order, each named for what it times", () => {
    const start = histogramPage(LIST).groups[0];
    expect(start.label).toBe("Start here");
    expect(start.rows.map((r) => r.name)).toEqual([
      "One page in the rewriter, first byte in to last byte out",
      "The module fetching a CSS, JavaScript or image file to rewrite (not a visitor's request)",
      "Page from the HTML cache, rewrite included",
    ]);
    expect(start.rows[0].note).toBe("includes waiting for the rest of the page from the origin");
    expect(start.rows[2].link?.href).toBe("#/html-cache");
  });

  it("puts cache reads and writes in their own groups, with the stores' names", () => {
    const groups = histogramPage(LIST).groups;
    expect(groups.map((g) => g.label)).toEqual(["Start here", "Cache reads", "Cache writes", "Other timings"]);
    const reads = groups[1].rows.map((r) => [r.raw, r.name]);
    expect(reads).toEqual([
      ["shm_cache_hit_latency_us", "Rewrite cache, shared memory"],
      ["file_cache_hit_latency_us", "Rewritten files and their inputs"],
      ["file_cache_small_hit_latency_us", "Rewrite cache, cache file"],
      ["pcache-cohorts-dom_hit_latency_us", "Page properties: page structure"],
    ]);
    expect(groups[2].note).toBe("Time of the write call.");
    expect(groups[2].rows.map((r) => r.name)).toEqual(["Rewrite cache, shared memory"]);
    // A histogram whose meaning is not established keeps its raw name alone.
    const other = groups[3].rows.find((r) => r.raw === "Backend Fetch First Byte Latency Histogram");
    expect(other?.name).toBeNull();
    // The module's own internal names are put in words.
    expect(groups[3].rows.find((r) => r.raw === "Html Time us Histogram")?.name).toBe("The module's HTML filter, one call (Apache)");
  });

  it("sets sizes apart, and lookup counts behind 'Not informative'", () => {
    const p = histogramPage(LIST);
    expect(p.sizes.map((r) => r.raw)).toEqual(["file_cache_insert_size_bytes"]);
    expect(p.uninformative.map((r) => r.raw)).toEqual(["shm_cache_get_count"]);
    expect(p.others.map((r) => r.name)).toEqual(["CLS"]);
    expect(histogramKind("pcache-cohorts-dom_get_count")).toBe("count");
    expect(histogramKind("Rewrite Latency Histogram")).toBe("time");
  });

  it("adds the HTML cache's two served-page histograms into one row", () => {
    const row = rowOf("html-cache-served");
    expect(row.n).toBe(150);
    expect(row.raw).toBe("daemon_html_latency_served_browser_us + daemon_html_latency_served_agent_us");
    expect(row.mean).toBeCloseTo((5_850 * 90 + 5_650 * 60) / 150, 6);
    expect(row.stddev).toBeNull();
    // Without either histogram there is no such row.
    expect(histogramPage([REWRITE]).groups[0].rows.map((r) => r.key)).toEqual(["Rewrite Latency Histogram"]);
  });

  it("matches a search on the name in words as well as the raw name", () => {
    const p = histogramPage(LIST, "shared memory");
    expect(p.groups.flatMap((g) => g.rows).map((r) => r.raw)).toEqual(["shm_cache_hit_latency_us", "shm_cache_insert_latency_us"]);
    expect(p.shown).toBe(2);
    expect(histogramPage(LIST, "get_count").uninformative).toHaveLength(1);
  });

  it("counts the server's histograms: the HTML cache row is its two parts, not a third", () => {
    expect(histogramPage(LIST).all).toBe(LIST.length);
    expect(histogramPage(LIST).shown).toBe(LIST.length);
    // Found by its name in words alone, the row counts as both parts.
    expect(histogramPage(LIST, "Page from the HTML cache").shown).toBe(2);
    expect(histogramPage(LIST, "served_agent").shown).toBe(1);
  });

  it("says reads are hits only, and names a cache row's detail by what it times", () => {
    const groups = histogramPage(LIST).groups;
    expect(groups[1].note).toBe("Hits only.");
    expect(detailTitle(rowOf("shm_cache_hit_latency_us"))).toBe("Rewrite cache, shared memory: reads");
    expect(detailTitle(rowOf("shm_cache_insert_latency_us"))).toBe("Rewrite cache, shared memory: writes");
    expect(detailTitle(rowOf("Rewrite Latency Histogram"))).toBe("One page in the rewriter, first byte in to last byte out");
    expect(detailTitle(rowOf("Backend Fetch First Byte Latency Histogram"))).toBe("Backend Fetch First Byte Latency Histogram");
    expect(detailTitle(rowOf("pcache-cohorts-dom_hit_latency_us"))).toBe("Page properties: page structure: reads");
  });

  it("notes that the cache file's rows hold rewrite results too when its small-object part has no samples", () => {
    const note = (list: HistogramJson[]) => histogramPage(list).groups.flatMap((g) => g.rows).find((r) => r.key === "file_cache_hit_latency_us")?.note;
    // With samples in the small-object part: no note.
    expect(note(LIST)).toBeNull();
    const fileHit = LIST.find((x) => x.name === "file_cache_hit_latency_us")!;
    const smallEmpty = h("file_cache_small_hit_latency_us", [{ start: 760, limit: 770, count: 0 }]);
    expect(note([fileHit, smallEmpty])).toBe(FILE_CACHE_HOLDS_RESULTS);
    // Without the small-object histograms at all, the same.
    expect(note([fileHit])).toBe(FILE_CACHE_HOLDS_RESULTS);
  });
});

describe("a histogram recorded in whole milliseconds", () => {
  it("shows its percentiles in whole milliseconds", () => {
    const row = rowOf("Rewrite Latency Histogram");
    expect([50, 90, 99].map((p) => percentileText(row, p as 50 | 90 | 99).text)).toEqual(["2 ms", "5 ms", "25 ms"]);
    const early = { ...row, sample: { ...row.sample, buckets: [unit(0, 900), unit(1, 200)] }, n: 1_100 };
    expect(percentileText(early, 50)).toEqual({ text: "under 1 ms", title: "Under 1 ms; the histogram is no more precise." });
    expect(formatWholeMs(4_499)).toBe("4 ms");
    expect(formatWholeMs(999)).toBe("under 1 ms");
    expect(formatWholeMs(1_234_000)).toBe("1,234 ms");
  });

  it("draws nothing left of 100 µs: its first bucket is a block from 100 µs to 1 ms, and its p50 mark is right of it", () => {
    const row = rowOf("Rewrite Latency Histogram");
    const { bins } = logBins(row.sample.buckets, "ms", TIME_AXIS, rowBinOptions(row));
    const drawn = bins.filter((b) => b.count > 0);
    expect(drawn[0].startUs).toBeCloseTo(WHOLE_MS_FLOOR_US, 6);
    expect(bins.filter((b) => b.limitUs <= WHOLE_MS_FLOOR_US + 1e-9).every((b) => b.count === 0)).toBe(true);
    const p50 = percentileFromBuckets(row.sample, 50)! * 1_000;
    expect(axisX(p50, TIME_AXIS)).toBeGreaterThan(axisX(WHOLE_MS_FLOOR_US, TIME_AXIS));
    // The selected row's own axis starts at 100 µs too.
    expect(detailAxis(row)).toMatchObject({ minUs: 100, maxUs: 1_000_000, gridUs: [1_000, 10_000, 100_000] });
  });

  it("gives a narrow distribution an axis three factors of ten wide, with two gridlines or more", () => {
    expect(detailAxis(rowOf("shm_cache_hit_latency_us"))).toMatchObject({ minUs: 10, maxUs: 10_000, gridUs: [100, 1_000] });
    expect(detailAxis(rowOf("file_cache_hit_latency_us")).gridUs.length).toBeGreaterThanOrEqual(2);
  });
});

describe("a distribution even on the log scale", () => {
  // The module's two-digit buckets from 100 µs to 10 ms ([100, 101) … [9,900, 10,000)), each
  // holding samples in proportion to its log width: the same number per factor of ten.
  const buckets: { start: number; limit: number; count: number }[] = [];
  for (let start = 100; start < 10_000; ) {
    const width = 10 ** (Math.floor(Math.log10(start)) - 1);
    buckets.push({ start, limit: start + width, count: Math.round(1e6 * Math.log10((start + width) / start)) });
    start += width;
  }
  const row: HistogramRow = { ...rowOf("Html Time us Histogram"), sample: { buckets, min: 100, max: 9_999 }, n: buckets.reduce((s, b) => s + b.count, 0) };
  /** The densities of the bins wholly inside 100 µs to 10 ms. */
  const inside = (axis: typeof TIME_AXIS) =>
    logBins(row.sample.buckets, "us", axis, rowBinOptions(row)).bins.filter((b) => b.startUs >= 100 - 1e-6 && b.limitUs <= 10_000 + 1e-6).map((b) => b.density);

  it("draws flat in its row, within 1%", () => {
    const d = inside(TIME_AXIS);
    expect(d).toHaveLength(20);
    expect(Math.min(...d)).toBeGreaterThan(0.99);
  });

  it("draws flat in the detail too, at twice the bins, within 1%", () => {
    const axis = detailAxis(row);
    expect(axis.binsPerDecade).toBe(20);
    const d = inside(axis);
    expect(d).toHaveLength(40);
    expect(Math.min(...d)).toBeGreaterThan(0.99);
  });
});

describe("percentiles", () => {
  it("show a dash with fewer than ten samples above them", () => {
    const fetch = rowOf("http_fetch_latency_us");
    expect(fetch.n).toBe(70);
    expect(percentileText(fetch, 50).text).toMatch(/ms$/);
    expect(percentileText(fetch, 90)).toEqual({ text: "—", title: "Too few samples" });
    const few = rowOf("file_cache_hit_latency_us");
    for (const p of [50, 90, 99] as const) expect(percentileText(few, p).text).toBe("—");
  });

  it("read microseconds with two significant digits, sizes in bytes and CLS divided by 1,000", () => {
    expect(percentileText(rowOf("shm_cache_hit_latency_us"), 50).text).toBe("13 µs");
    expect(percentileText(rowOf("Html Time us Histogram"), 50).text).toBe("240 µs");
    expect(percentileText(rowOf("file_cache_insert_size_bytes"), 50).text).toMatch(/KB$/);
    expect(percentileText(rowOf("Beacon Reported CLS (milli-units)"), 50).text).toBe("0.050");
    expect(formatSizeTick(1024)).toBe("1 KB");
    expect(formatSizeTick(10 * 1024 * 1024)).toBe("10 MB");
    expect(formatSizeTick(100)).toBe("100 B");
  });

  it("say a wide bucket's range rather than a made-up value", () => {
    const wide = { ...rowOf("shm_cache_hit_latency_us"), sample: { buckets: [{ start: 0, limit: 2_000, count: 900 }, { start: 2_000, limit: 4_000, count: 300 }], min: 1, max: 3_999 }, n: 1_200 };
    expect(percentileText(wide, 50)).toEqual({ text: "under 2.0 ms", title: "Under 2.0 ms; the histogram is no more precise." });
    expect(percentileText(wide, 90).text).toBe("2.0 ms–4.0 ms");
  });
});

describe("percentile digits", () => {
  /** A row of `key` whose samples all sit in [start, limit): its percentiles interpolate inside that bucket. */
  const inBucket = (key: string, start: number, limit: number): HistogramRow => {
    const base = rowOf(key);
    return { ...base, sample: { buckets: [{ start, limit, count: 1_000 }], min: start, max: limit - 1 }, n: 1_000 };
  };

  it("give a whole-millisecond percentile from a wider bucket two significant digits, in seconds where they fit", () => {
    expect(percentileText(inBucket("Rewrite Latency Histogram", 1_200, 1_300), 50).text).toBe("1.2 s");
    expect(percentileText(inBucket("Rewrite Latency Histogram", 34_000, 35_000), 50).text).toBe("35 s");
    expect(percentileText(inBucket("Rewrite Latency Histogram", 340, 350), 50).text).toBe("340 ms");
    expect(percentileText(inBucket("Rewrite Latency Histogram", 25, 26), 50).text).toBe("25 ms");
  });

  it("round down only where the bucket is one unit wide", () => {
    // [4, 5) ms holds only 4 ms; [13, 14) µs only 13 µs.
    expect(percentileText(inBucket("Rewrite Latency Histogram", 4, 5), 99).text).toBe("4 ms");
    expect(percentileText(inBucket("shm_cache_hit_latency_us", 13, 14), 99).text).toBe("13 µs");
    expect(percentileText(inBucket("shm_cache_hit_latency_us", 5_600, 5_700), 99).text).toBe("5.7 ms");
  });

  it("give a size from a wider bucket two significant digits", () => {
    expect(percentileText(inBucket("file_cache_insert_size_bytes", 15_000, 16_000), 50).text).toBe("15 KB");
    expect(percentileText(inBucket("file_cache_insert_size_bytes", 530, 540), 10 as 50).text).toBe("530 B");
    expect(percentileText(inBucket("file_cache_insert_size_bytes", 99, 100), 50).text).toBe("99 B");
    expect(formatSize(2_040, 2)).toBe("2.0 KB");
    expect(formatSize(1_280)).toBe("1.25 KB");
  });

  it("keep a bound whole: it is a bucket's edge or a recorded extreme", () => {
    const wide = { ...rowOf("Rewrite Latency Histogram"), sample: { buckets: [{ start: 0, limit: 1_250, count: 900 }, { start: 1_250, limit: 2_500, count: 300 }], min: 0, max: 2_499 }, n: 1_200 };
    expect(percentileText(wide, 50).text).toBe("under 1,250 ms");
    expect(percentileText(wide, 90).text).toBe("1,250 ms–2,499 ms");
  });
});

describe("the strips' marks", () => {
  it("say what the table says, and are left out where the table can only give a bound or a range", () => {
    const rewrite = rowOf("Rewrite Latency Histogram");
    expect([50, 90, 99].map((p) => markValue(rewrite, p as 50 | 90 | 99))).toEqual(["2 ms", "5 ms", "25 ms"]);
    const wide = { ...rowOf("shm_cache_hit_latency_us"), sample: { buckets: [{ start: 0, limit: 2_000, count: 900 }, { start: 2_000, limit: 4_000, count: 300 }], min: 1, max: 3_999 }, n: 1_200 };
    expect(markValue(wide, 50)).toBeNull();
    expect(markValue(rowOf("file_cache_hit_latency_us"), 50)).toBeNull();
  });

  it("read sizes in whole bytes below a kilobyte", () => {
    expect(formatSize(99.4)).toBe("99 B");
    expect(formatSize(1_280)).toBe("1.25 KB");
  });
});

describe("buckets as a table", () => {
  it("regroups the buckets into 1-2-5 ranges with their share and the running share", () => {
    const rows = rangeRows(rowOf("Rewrite Latency Histogram"));
    expect(rows.map((r) => r.label)).toEqual(["under 1 ms", "1 ms to 2 ms", "2 ms to 5 ms", "5 ms to 10 ms", "10 ms to 20 ms", "20 ms to 50 ms", "100 ms to 200 ms"]);
    expect(rows.map((r) => r.count)).toEqual([300, 200, 450, 120, 15, 10, 5]);
    expect(rows[0].share).toBe("27.3%");
    expect(rows[rows.length - 1].running).toBe("100%");
    expect(rows[rows.length - 2].running).toBe("99.5%");
  });

  it("widens a range to hold a bucket that straddles its edge, and names an open top", () => {
    const row = { ...rowOf("shm_cache_hit_latency_us"), sample: { buckets: [{ start: 0, limit: 2_000, count: 9 }, { start: 10_000_000, limit: Infinity, count: 1 }], min: null, max: null }, n: 10 };
    expect(rangeRows(row).map((r) => r.label)).toEqual(["under 2 ms", "10 s or more"]);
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
    expect(percentileCell(5, getCount)).toEqual({ kind: "value", value: 1, exact: true });
    expect(percentileCell(650, constant607)).toEqual({ kind: "value", value: 607, exact: true });
  });
  it("a narrow bucket shows the value; a wide one away from 0 its range", () => {
    expect(percentileCell(102, latency)).toEqual({ kind: "value", value: 102, exact: false });
    expect(percentileCell(4.6, { min: 1, max: 9, buckets: [{ start: 4, limit: 5, count: 9 }] })).toEqual({ kind: "value", value: 4.6, exact: true });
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
});

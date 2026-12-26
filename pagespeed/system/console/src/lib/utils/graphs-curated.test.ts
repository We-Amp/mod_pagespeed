// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { DaemonStatsResponse } from "$lib/api/types";
import type { GraphsView } from "./graphs-view";
import { seriesSummary } from "./chart-summary";
import {
  CURATED_CHARTS,
  CURATED_LOG_VARIABLES,
  CURATED_SERIES,
  CuratedFocus,
  countersHref,
  curatedCharts,
  MIN_SHARE_BASE,
  curatedFromLog,
  curatedSample,
  intervalPercent,
  pooledPercent,
  keepFocus,
  liveSavingsFamilies,
  lastIntervalIdle,
  mergeCurated,
  parseCountersParam,
  ratioOfSummedDeltas,
  restartIntervals,
  savedRatePerSecond,
} from "./graphs-curated";

const VARS = {
  ipro_daemon_served: 90,
  ipro_daemon_fallthrough: 30,
  ipro_daemon_fallthrough_css: 5,
  ipro_daemon_fallthrough_js: 3,
  ipro_daemon_fallthrough_image: 2,
  css_filter_total_bytes_saved: 1000,
  javascript_total_bytes_saved: 500,
  image_rewrite_total_bytes_saved: -20,
  num_resource_fetch_failures: 4,
  css_served_original_bytes: 1000,
  css_served_optimized_bytes: 600,
  javascript_served_original_bytes: 500,
  javascript_served_optimized_bytes: 400,
  image_served_original_bytes: 2000,
  image_served_optimized_bytes: 1500,
  cache_hits: 30,
  cache_misses: 10,
  shm_cache_hits: 50,
  shm_cache_misses: 50,
};
const DAEMON = {
  thread_pool: { inflight: 2, size: 8 },
  serve_savings: { css: { hits: 3, original_bytes: 300, optimized_bytes: 100 } },
  serve_savings_by_host: { hosts: [{ host: "a.test", hits: 1, original_bytes: 50, optimized_bytes: 10 }] },
};

describe("curatedSample", () => {
  it("reads one poll's raw values in series order", () => {
    // requests = served + originals + fall-through; the module's delivered
    // sizes summed over CSS, JavaScript and images; hit total = served + the
    // three optimizable fall-throughs; each cache's found and found + missed.
    // This module predates nothing: the originals counter is absent, which
    // reads as zero.
    expect(curatedSample(VARS, DAEMON, null)).toEqual([120, 3500, 2500, 200, 90, 100, 30, 40, 50, 100, 4, 2]);
    expect(CURATED_SERIES).toHaveLength(12);
  });

  it("original serves are in-place requests in the live sample too", () => {
    // The same split the log history applies: originals count in requests
    // and in the hit-rate denominator, never in the served numerator.
    const s = curatedSample({ ...VARS, ipro_daemon_served_original: 25 }, DAEMON, null);
    expect(s[0]).toBe(145); // 90 served + 25 originals + 30 fall-through
    expect(s[4]).toBe(90);
    expect(s[5]).toBe(125); // 90 served + 25 originals + 5+3+2 classes
  });

  it("a host's optimizer savings come from its own row, exactly", () => {
    expect(curatedSample(VARS, DAEMON, "a.test")[3]).toBe(40);
    expect(curatedSample(VARS, DAEMON, "test")[3]).toBeNull();
  });

  it("a missing source is no data, never zero", () => {
    const s = curatedSample(null, null, null);
    expect(s).toEqual(new Array(12).fill(null));
    // An untrusted answer of the wrong type, as an optimizer could send it.
    const junk = { thread_pool: { inflight: "x" } } as unknown as DaemonStatsResponse;
    expect(curatedSample({}, junk, null)).toEqual(new Array(12).fill(null));
  });
});

describe("pooledPercent", () => {
  it("draws a share only over at least the minimum base, joining earlier intervals within the hour", () => {
    const ts = [0, 60, 120, 180, 240];
    // 5, 5, 30, 0 and then 3 requests per interval.
    const total = [0, 5, 10, 40, 43];
    const hits = [0, 5, 5, 35, 36];
    expect(pooledPercent(ts, hits, total, 20)).toEqual([null, null, null, 100, (31 / 33) * 100]);
    // A point never joins across a reset or a skipped interval.
    expect(pooledPercent([0, 60, 120], [0, 15, 2], [0, 15, 3], 10)).toEqual([null, 100, null]);
    expect(pooledPercent([0, 60, 120], [0, 15, 17], [0, 15, 18], 10, new Set([1]))).toEqual([null, null, null]);
    // Nor reaches back more than an hour.
    expect(pooledPercent([0, 3000, 7200], [0, 15, 17], [0, 15, 18], 10)).toEqual([null, 100, null]);
    // A gap, never 0% or 100%, where a handful of requests is all there is.
    expect(pooledPercent([0, 60], [0, 0], [0, 3], 20)).toEqual([null, null]);
  });
});

describe("intervalPercent", () => {
  it("the share served in each interval; a reset or an idle interval is a gap", () => {
    expect(intervalPercent([0, 9, 18, 5, 5], [0, 10, 20, 8, 8])).toEqual([null, 90, 90, null, null]);
    expect(intervalPercent([0, null, 2], [0, 1, 4])).toEqual([null, null, null]);
  });
});

describe("curatedCharts", () => {
  it("the key graphs in order; rates per second; empty graphs marked", () => {
    const raw = Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null]])) as Record<(typeof CURATED_SERIES)[number], (number | null)[]>;
    raw.requests = [10, 30];
    raw.queue = [3, 1];
    const charts = curatedCharts([100, 110], raw);
    expect(charts.map((c) => c.id)).toEqual(CURATED_CHARTS.map((c) => c.id));
    expect(charts.find((c) => c.id === "requests")?.series).toEqual([null, 2]);
    expect(charts.find((c) => c.id === "queue")?.series).toEqual([3, 1]);
    expect(charts.filter((c) => c.hasData).map((c) => c.id)).toEqual(["requests", "queue"]);
  });

  it("names the newest interval's span, and a share's requests in it", () => {
    // Two logged 10 min samples, then a live poll 5 s later with 2 more requests, both served.
    const raw = Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null]])) as Record<(typeof CURATED_SERIES)[number], (number | null)[]>;
    raw.hit_served = [100, 160, 162];
    raw.hit_total = [200, 300, 302];
    raw.requests = [0, 600, 610];
    const charts = curatedCharts([0, 600, 605], raw);
    const share = charts.find((c) => c.id === "hit_rate")!;
    // The 2 live requests are too few alone: the point joins the interval before it.
    expect(share.series).toEqual([null, 60, (62 / 102) * 100]);
    expect(share).toMatchObject({ latestSpanS: 5, latestBase: 2, average: (62 / 102) * 100 });
    expect(share.latestBase).toBeLessThan(MIN_SHARE_BASE);
    const rate = charts.find((c) => c.id === "requests")!;
    expect(rate).toMatchObject({ latestSpanS: 5, latestBase: null });
    expect(charts.find((c) => c.id === "http_fresh")).toMatchObject({ latestSpanS: null, latestBase: null });
  });

  it("an idle final interval of a share is named with its own span, not the last interval that had requests", () => {
    // Ten minutes from the log, then a live poll 5 s later in which nothing was asked.
    const raw = Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null]])) as Record<(typeof CURATED_SERIES)[number], (number | null)[]>;
    raw.hit_served = [100, 160, 160];
    raw.hit_total = [200, 300, 300];
    const share = curatedCharts([0, 600, 605], raw).find((c) => c.id === "hit_rate")!;
    expect(share).toMatchObject({ latestSpanS: 5, latestBase: 0, noRequests: true });
    expect(share.series[2]).toBeNull();
  });
});

describe("the optimizer savings series follows one host", () => {
  // Two polls under host A, three under host B, two for the whole server.
  // Each figure is cumulative for its own focus host: A gains 50 a poll, B
  // 500, the whole server 5000.
  const ts = [0, 5, 10, 15, 20, 25, 30];
  const focus = new CuratedFocus(16);
  const hosts = ["a.test", "a.test", "b.test", "b.test", "b.test", null, null];
  ts.forEach((t, i) => focus.record(t, hosts[i]));
  const raw = Object.fromEntries(CURATED_SERIES.map((n) => [n, ts.map(() => null)])) as Record<(typeof CURATED_SERIES)[number], (number | null)[]>;
  raw.optimizer_saved = [100, 150, 9000, 9500, 10000, 900000, 905000];
  const plotted = (host: string | null) =>
    curatedCharts(ts, keepFocus(ts, raw, focus, host)).find((c) => c.id === "optimizer_saved")?.series;

  it("only the samples recorded under the current host are plotted; no rate spans a change", () => {
    // B: the first B sample has no B sample before it, so no rate there,
    // never (9000 − 150) / 5 from an A/B pair; A's samples are gaps.
    expect(plotted("b.test")).toEqual([null, null, null, 100, 100, null, null]);
    expect(plotted("a.test")).toEqual([null, 10, null, null, null, null, null]);
  });

  it("back to all hosts: only the whole server's samples", () => {
    expect(plotted(null)).toEqual([null, null, null, null, null, null, 1000]);
  });

  it("the other series are left as they are", () => {
    const kept = keepFocus(ts, { ...raw, requests: [1, 2, 3, 4, 5, 6, 7] }, focus, "b.test");
    expect(kept.requests).toEqual([1, 2, 3, 4, 5, 6, 7]);
  });

  it("keeps at most its capacity, oldest first out; an unrecorded sample is a gap", () => {
    const small = new CuratedFocus(2);
    small.record(1, "a.test");
    small.record(2, null);
    small.record(3, "b.test");
    expect(small.hostAt(1)).toBeUndefined();
    expect(small.hostAt(2)).toBeNull();
    expect(small.hostAt(3)).toBe("b.test");
    expect(keepFocus([1, 2, 3], { ...raw, optimizer_saved: [7, 8, 9] }, small, null).optimizer_saved).toEqual([null, 8, null]);
  });
});

describe("curatedFromLog", () => {
  it("rebuilds the module's series from the statistics log", () => {
    const view: GraphsView = {
      kind: "data",
      timestamps: [1_000_000, 1_060_000],
      graphs: [
        { name: "ipro_daemon_served", data: [10, 20] },
        { name: "ipro_daemon_fallthrough", data: [5, null] },
        { name: "css_filter_total_bytes_saved", data: [100, 200] },
        { name: "javascript_total_bytes_saved", data: [10, 20] },
        { name: "image_rewrite_total_bytes_saved", data: [1, -5] },
        { name: "num_resource_fetch_failures", data: [1, 1] },
      ],
    };
    const h = curatedFromLog(view);
    expect(h.timestamps).toEqual([1000, 1060]);
    expect(h.series.requests).toEqual([15, null]);
    // The delivered sizes are not in this log: a gap, never zero.
    expect(h.series.delivered_original).toEqual([null, null]);
    expect(h.series.hit_served).toEqual([10, 20]);
    expect(h.series.hit_total).toEqual([15, null]);
    expect(h.series.fetch_failures).toEqual([1, 1]);
    expect(h.series.optimizer_saved).toEqual([null, null]);
    expect(h.series.queue).toEqual([null, null]);
  });

  it("a delivered type the log lacks is a gap, never zero, and no rate crosses the seam", () => {
    const view: GraphsView = {
      kind: "data",
      timestamps: [1_000_000, 1_600_000],
      graphs: [
        { name: "image_served_original_bytes", data: [12_000_000, 12_100_000] },
        { name: "image_served_optimized_bytes", data: [9_000_000, 9_050_000] },
      ],
    };
    const h = curatedFromLog(view);
    expect(h.series.delivered_original).toEqual([null, null]);
    expect(h.series.delivered_sent).toEqual([null, null]);
    // The live tail: every type, 10 KB saved in 5 s, a few seconds after the log.
    const live = {
      names: [...CURATED_SERIES],
      timestamps: [1_605, 1_610],
      series: CURATED_SERIES.map((name) =>
        name === "delivered_original" ? [30_000_000, 30_020_000] : name === "delivered_sent" ? [10_000_000, 10_010_000] : [null, null],
      ),
    };
    const merged = mergeCurated(h, live, 0);
    const chart = curatedCharts(merged.timestamps, merged.raw).find((c) => c.id === "module_delivered");
    expect(chart?.series).toEqual([null, null, null, 2_000]);
  });

  it("names every counter it reads, so the log is asked for them", () => {
    for (const name of [
      "css_served_original_bytes",
      "javascript_served_optimized_bytes",
      "image_served_original_bytes",
      "cache_hits",
      "shm_cache_misses",
      "ipro_daemon_served",
      "ipro_daemon_served_original",
      "ipro_daemon_fallthrough",
      "ipro_daemon_fallthrough_css",
      "num_resource_fetch_failures",
    ]) {
      expect(CURATED_LOG_VARIABLES).toContain(name);
    }
    expect(CURATED_LOG_VARIABLES.length).toBeLessThanOrEqual(40);
  });

  it("no log: no history", () => {
    expect(curatedFromLog(null).timestamps).toEqual([]);
    expect(curatedFromLog({ kind: "no-log" }).series.requests).toEqual([]);
  });

  it("an outage's originals keep the in-place request chart alive", () => {
    // The optimizer is down: served has stopped moving and every answered
    // request is a stored original.  Under the old two-member partition
    // the requests series would sit at served + fall-through (flat 60) and
    // the chart's rate would drop to zero, reading the outage as "traffic
    // stopped" instead of "the optimizer stopped".  Originals are in-place
    // requests; the chart keeps its traffic.
    const view: GraphsView = {
      kind: "data",
      timestamps: [1_000_000, 1_060_000, 1_120_000],
      graphs: [
        { name: "ipro_daemon_served", data: [50, 50, 50] },
        { name: "ipro_daemon_served_original", data: [100, 200, 300] },
        { name: "ipro_daemon_fallthrough", data: [10, 10, 10] },
      ],
    };
    const h = curatedFromLog(view);
    expect(h.series.requests).toEqual([160, 260, 360]);
    expect(h.series.hit_served).toEqual([50, 50, 50]);
    expect(h.series.hit_total).toEqual([160, 260, 360]);
    const chart = curatedCharts(h.timestamps, h.series).find((c) => c.id === "requests");
    expect(chart?.series).toEqual([null, 100 / 60, 100 / 60]);
    expect(chart?.hasData).toBe(true);
  });

  it("a log written before the originals counter reads it as zero", () => {
    // The series is new; an older log cannot carry it.  A plain sum()
    // would turn that absence into null and blank the whole history, so a
    // missing originals column reads as zero and the log still renders:
    // identically to one that logged explicit zeros.
    const base: GraphsView = {
      kind: "data",
      timestamps: [1_000_000, 1_060_000],
      graphs: [
        { name: "ipro_daemon_served", data: [10, 20] },
        { name: "ipro_daemon_fallthrough", data: [5, 8] },
        { name: "ipro_daemon_fallthrough_css", data: [1, 2] },
        { name: "ipro_daemon_fallthrough_js", data: [1, 1] },
        { name: "ipro_daemon_fallthrough_image", data: [1, 1] },
      ],
    };
    const carried: GraphsView = {
      ...base,
      graphs: [...base.graphs, { name: "ipro_daemon_served_original", data: [0, 0] }],
    };
    expect(curatedFromLog(base).series).toEqual(curatedFromLog(carried).series);
    expect(curatedFromLog(base).series.requests).toEqual([15, 28]);
  });

  it("the live point and a logged row share one denominator", () => {
    // mergeCurated puts the log's history and the live tail on one axis and
    // intervalPercent takes its deltas across the join, so the two must
    // count in-place requests the same way: served + originals + classes.
    const vars = {
      ipro_daemon_served: 90,
      ipro_daemon_served_original: 30,
      ipro_daemon_fallthrough: 30,
      ipro_daemon_fallthrough_css: 5,
      ipro_daemon_fallthrough_js: 3,
      ipro_daemon_fallthrough_image: 2,
    };
    const live = curatedSample(vars, null, null);
    const log = curatedFromLog({
      kind: "data",
      timestamps: [1_000_000],
      graphs: Object.entries(vars).map(([name, value]) => ({ name, data: [value] })),
    });
    expect(live[0]).toBe(log.series.requests[0]);
    expect(live[4]).toBe(log.series.hit_served[0]);
    expect(live[5]).toBe(log.series.hit_total[0]);
    expect(live[5]).toBe(130); // 90 served + 30 originals + 5+3+2 classes
  });

  it("with the per-type serves logged, a logged row is the live \"served optimized\" figure", () => {
    // A module that counts serves per type: the live share is CSS, JavaScript
    // and images only (an HTML serve in ipro_daemon_served is left out). The
    // log carries the same per-type counters, so a row reads the same.
    const vars = {
      ipro_daemon_served: 100,
      ipro_daemon_served_original: 40,
      ipro_daemon_fallthrough: 30,
      ipro_daemon_served_css: 20,
      ipro_daemon_served_js: 10,
      ipro_daemon_served_image: 50,
      ipro_daemon_served_original_css: 5,
      ipro_daemon_served_original_js: 5,
      ipro_daemon_served_original_image: 20,
      ipro_daemon_fallthrough_css: 5,
      ipro_daemon_fallthrough_js: 3,
      ipro_daemon_fallthrough_image: 2,
    };
    for (const name of Object.keys(vars)) expect(CURATED_LOG_VARIABLES).toContain(name);
    const live = curatedSample(vars, null, null);
    const log = curatedFromLog({
      kind: "data",
      timestamps: [1_000_000],
      graphs: Object.entries(vars).map(([name, value]) => ({ name, data: [value] })),
    });
    expect(live[4]).toBe(80);
    expect(live[5]).toBe(120); // 80 optimized + 30 stored originals + 10 from the origin
    expect(log.series.hit_served[0]).toBe(live[4]);
    expect(log.series.hit_total[0]).toBe(live[5]);
  });

  it("a logged sample without the per-type originals counts every serve, as the live figure does then", () => {
    const h = curatedFromLog({
      kind: "data",
      timestamps: [1_000_000],
      graphs: [
        { name: "ipro_daemon_served", data: [100] },
        { name: "ipro_daemon_served_original", data: [40] },
        { name: "ipro_daemon_fallthrough", data: [30] },
        { name: "ipro_daemon_served_css", data: [20] },
        { name: "ipro_daemon_served_js", data: [10] },
        { name: "ipro_daemon_served_image", data: [50] },
        { name: "ipro_daemon_fallthrough_css", data: [5] },
        { name: "ipro_daemon_fallthrough_js", data: [3] },
        { name: "ipro_daemon_fallthrough_image", data: [2] },
      ],
    });
    expect(h.series.hit_served).toEqual([100]);
    expect(h.series.hit_total).toEqual([150]);
  });
});

describe("mergeCurated", () => {
  it("the log's history and the live tail on one time axis, inside the range", () => {
    const log = curatedFromLog({ kind: "data", timestamps: [10_000, 20_000], graphs: [{ name: "num_resource_fetch_failures", data: [1, 2] }] });
    const live = { names: [...CURATED_SERIES], timestamps: [30], series: CURATED_SERIES.map((n) => (n === "fetch_failures" ? [5] : [null])) };
    const merged = mergeCurated(log, live, 15);
    expect(merged.timestamps).toEqual([20, 30]);
    expect(merged.raw.fetch_failures).toEqual([2, 5]);
  });
});

describe("the counters parameter", () => {
  it("all, a list of names, or nothing", () => {
    expect(parseCountersParam(null)).toEqual({ all: false, pinned: [] });
    expect(parseCountersParam("all")).toEqual({ all: true, pinned: [] });
    expect(parseCountersParam("num_flushes,html-worker-queue-depth,num_flushes,<b>,,cache_hits")).toEqual({
      all: false,
      pinned: ["num_flushes", "html-worker-queue-depth", "cache_hits"],
    });
    expect(parseCountersParam(Array.from({ length: 30 }, (_, i) => `c${i}`).join(",")).pinned).toHaveLength(24);
  });

  it("writes the list into the address, keeping the lens", () => {
    expect(countersHref(["x", "y"], "#/graphs?lens=a.test")).toBe("#/graphs?lens=a.test&counters=x%2Cy");
    expect(countersHref([], "#/graphs?counters=x")).toBe("#/graphs");
    expect(parseCountersParam(new URLSearchParams("counters=x%2Cy").get("counters")).pinned).toEqual(["x", "y"]);
  });
});

describe("the seams between the log and the live tail", () => {
  const liveOf = (timestamps: number[], values: Record<string, Array<number | null>>) => ({
    names: [...CURATED_SERIES],
    timestamps,
    series: CURATED_SERIES.map((name) => values[name] ?? timestamps.map(() => null)),
  });
  const logOf = (timestamps: number[], graphs: Record<string, Array<number | null>>): GraphsView => ({
    kind: "data",
    timestamps,
    graphs: Object.entries(graphs).map(([name, data]) => ({ name, data })),
  });

  it("a restart between the last log sample and the live tail is a gap, never a negative or a burst", () => {
    const zero = [0, 0];
    const h = curatedFromLog(
      logOf([1_000_000, 1_600_000], {
        css_served_original_bytes: [10_000_000, 10_008_000],
        css_served_optimized_bytes: [5_000_000, 5_001_000],
        javascript_served_original_bytes: zero,
        javascript_served_optimized_bytes: zero,
        image_served_original_bytes: zero,
        image_served_optimized_bytes: zero,
      }),
    );
    // The web server restarted: the live sums start again near zero.
    const merged = mergeCurated(h, liveOf([1_700, 1_705], { delivered_original: [1_000, 1_500], delivered_sent: [500, 900] }), 0);
    const chart = curatedCharts(merged.timestamps, merged.raw).find((c) => c.id === "module_delivered");
    expect(chart?.series).toEqual([null, 7_000 / 600, null, 20]);
  });

  it("log samples inside the live tail are left out: no holes in the optimizer's live-only line", () => {
    const h = curatedFromLog(logOf([1_000_000, 1_702_000], { ipro_daemon_served: [1, 2], ipro_daemon_fallthrough: [0, 0] }));
    const merged = mergeCurated(h, liveOf([1_700, 1_705], { optimizer_saved: [10, 20] }), 0);
    expect(merged.timestamps).toEqual([1_000, 1_700, 1_705]);
    expect(merged.raw.optimizer_saved).toEqual([null, 10, 20]);
  });
});

describe("lastIntervalIdle", () => {
  it("only an interval in which neither counter moved had no requests", () => {
    expect(lastIntervalIdle([5, 5], [10, 10])).toBe(true);
    expect(lastIntervalIdle([5, 6], [10, 11])).toBe(false);
    // A reset (a decrease) or a missing sample is not "no requests".
    expect(lastIntervalIdle([5, 0], [10, 0])).toBe(false);
    expect(lastIntervalIdle([5, null], [10, 10])).toBe(false);
    expect(lastIntervalIdle([5], [10])).toBe(false);
  });
});

describe("liveSavingsFamilies", () => {
  const INLINE = "javascript_inline_total_bytes_saved";
  it("names the families a live sample reports", () => {
    expect(liveSavingsFamilies({ css_filter_total_bytes_saved: 1, [INLINE]: 2 })).toEqual(new Set(["css_filter_total_bytes_saved", INLINE]));
    expect(liveSavingsFamilies(null)).toBeUndefined();
  });
});

describe("the average over the range", () => {
  it("is the ratio of summed deltas, not the mean of the interval figures", () => {
    // 9 of 10 lookups found in a quiet interval, 50 of 100 in a busy one:
    // the mean of the two rates is 70%, all hits over all lookups 59 of 110.
    const hits = [0, 9, 59];
    const total = [0, 10, 110];
    expect(ratioOfSummedDeltas(hits, total)).toBeCloseTo(59 / 110);
    const chart = curatedCharts([0, 60, 120], {
      ...Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null]])),
      http_hits: hits,
      http_total: total,
    } as never).find((c) => c.id === "http_fresh");
    expect(chart?.average).toBeCloseTo((59 / 110) * 100);
    // 10 lookups are too few for a point of their own, and nothing came before them.
    expect(chart?.series).toEqual([null, null, 50]);
  });

  it("leaves out an interval with a restart on both sides", () => {
    expect(ratioOfSummedDeltas([0, 9, 2, 4], [0, 10, 3, 6])).toBeCloseTo((9 + 2) / (10 + 3));
    expect(ratioOfSummedDeltas([5, 5], [7, 7])).toBeNull();
  });

  it("is a rate for a counter: its rise over the time it took", () => {
    const chart = curatedCharts([0, 10, 70, 100], {
      ...Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null, null]])),
      requests: [0, 100, 160, 190],
    } as never).find((c) => c.id === "requests");
    expect(chart?.average).toBeCloseTo(190 / 100);
    // Four 5 s intervals at the end of a long range: four points, but too little of the range for its average.
    const short = curatedCharts([0, 10_000, 10_005, 10_010, 10_015, 10_020], {
      ...Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null, null, null, null]])),
      requests: [null, 0, 100, 110, 120, 130],
    } as never).find((c) => c.id === "requests");
    expect(short?.average).toBeNull();
    // Two intervals that span the whole range are its average.
    const whole = curatedCharts([0, 10, 70], {
      ...Object.fromEntries(CURATED_SERIES.map((n) => [n, [null, null, null]])),
      requests: [0, 100, 160],
    } as never).find((c) => c.id === "requests");
    expect(whole?.average).toBeCloseTo(160 / 70);
  });

  it("is the bytes saved per second for the delivered sizes", () => {
    expect(savedRatePerSecond([0, 10], [0, 1_000], [0, 400])).toEqual([null, 60]);
    expect(ratioOfSummedDeltas([0, 1_000, 3_000], [0, 10, 20], [0, 400, 1_400])).toBeCloseTo(80);
  });
});

describe("the key graph set", () => {
  it("has no graph of the rewrite results reused: those two counters are not one count of lookups", () => {
    expect(CURATED_CHARTS.map((c) => c.id)).not.toContain("reused");
    expect(CURATED_LOG_VARIABLES).not.toContain("rewrite_cached_output_hits");
  });

  it("marks the shared-memory graph as whole-server only", () => {
    expect(CURATED_CHARTS.filter((c) => c.globalOnly === true).map((c) => c.id)).toEqual(["shm_found"]);
  });
});

describe("each key graph's own samples, restarts and quiet intervals", () => {
  const blank = (n: number) => Object.fromEntries(CURATED_SERIES.map((name) => [name, new Array(n).fill(null)])) as Record<(typeof CURATED_SERIES)[number], (number | null)[]>;

  it("counts samples read, not values plotted: a quiet share with many samples is not collecting", () => {
    const raw = blank(6);
    raw.http_hits = [5, 5, 5, 6, 6, 6];
    raw.http_total = [9, 9, 9, 10, 10, 10];
    const chart = curatedCharts([0, 600, 1200, 1800, 2400, 3000], raw).find((c) => c.id === "http_fresh");
    expect(chart?.samples).toBe(6);
    // One lookup in the range: too few for a point, so a gap, not 100%.
    expect(chart?.series.filter((v) => v !== null)).toEqual([]);
    expect(chart?.thinIntervals).toBe(1);
    // Every share says when its newest interval had no requests.
    expect(chart?.noRequests).toBe(true);
  });

  it("marks only its own counters' restarts, and breaks its line there", () => {
    const raw = blank(5);
    raw.requests = [0, 10, 20, 2, 12];
    raw.fetch_failures = [0, 0, 0, 0, 0];
    const charts = curatedCharts([0, 60, 120, 180, 240], raw);
    expect(charts.find((c) => c.id === "requests")?.markers).toEqual([180]);
    // The requests counter's restart is not drawn on another graph.
    expect(charts.find((c) => c.id === "fetch_failures")?.markers).toEqual([]);
    // The optimizer's graphs never carry the web server's restarts.
    expect(charts.find((c) => c.id === "queue")?.markers).toEqual([]);
  });

  it("breaks every module line where the current process started, even one that stayed at 0, and leaves that interval out of the average", () => {
    const raw = blank(4);
    raw.fetch_failures = [0, 0, 0, 0];
    raw.http_hits = [0, 90, 300, 390];
    raw.http_total = [0, 100, 400, 500];
    const charts = curatedCharts([0, 60, 120, 180], raw, 90);
    const failures = charts.find((c) => c.id === "fetch_failures");
    expect(failures?.markers).toEqual([90]);
    expect(failures?.series).toEqual([null, 0, null, 0]);
    const fresh = charts.find((c) => c.id === "http_fresh");
    expect(fresh?.series).toEqual([null, 90, null, 90]);
    // 90 of 100 and 90 of 100, without the interval that holds the start (210 of 300).
    expect(fresh?.average).toBeCloseTo(90);
  });

  it("draws and counts one restart once a dense live tail follows the log", () => {
    // 30 log samples a minute apart, then 30 minutes of live samples every 5 s.
    const ts: number[] = [];
    for (let i = 0; i < 30; i++) ts.push(i * 60);
    for (let t = 29 * 60 + 5; t <= 59 * 60; t += 5) ts.push(t);
    const raw = blank(ts.length);
    // The web server restarts 45 s before the log sample at 660 s.
    const start = 615;
    raw.requests = ts.map((t) => (t < start ? 1000 + t : t - start));
    raw.http_hits = ts.map((t) => (t < start ? 500 + t : Math.floor((t - start) / 2)));
    raw.http_total = ts.map((t) => (t < start ? 1000 + t : t - start));
    raw.fetch_failures = ts.map(() => 0);
    const charts = curatedCharts(ts, raw, start).filter((c) => c.source === "module");
    for (const chart of charts) {
      expect(chart.markers, chart.id).toEqual([start]);
      // One interval left out: the one ending at the sample after the start.
      expect(chart.series[ts.indexOf(660)], chart.id).toBeNull();
      if (chart.hasData) expect([chart.series[ts.indexOf(600)], chart.series[ts.indexOf(720)]], chart.id).not.toContain(null);
    }
    const requests = charts.find((c) => c.id === "requests");
    const text = seriesSummary("Requests", [{ label: "Requests", data: requests?.series ?? [] }], String, {
      restarts: requests?.markers,
      spanSec: ts[ts.length - 1] - ts[0],
      timeZone: "UTC",
    });
    expect(text).toMatch(/, 1 web server restart or reload at 00:10$/);
  });

  it("finds the interval that holds a restart", () => {
    expect([...restartIntervals([0, 60, 120], [60, 90, 500, -5])]).toEqual([1, 2]);
  });
});

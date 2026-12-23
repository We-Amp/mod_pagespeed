// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  averageBytesRateText,
  averageRateText,
  alignedData,
  axisFont,
  bytesRateTicks,
  bytesRateSplits,
  chartWindowLabel,
  MIN_AVERAGE_COVERAGE,
  rangeAverageRate,
  TOO_FEW_SAMPLES,
  valuedCoverage,
  valuedPoints,
  seriesSummary,
  splitUnit,
  timeTickLabel,
  timeTickLabels,
  valueAxisWidth,
} from "./chart-summary";

describe("alignedData", () => {
  it("puts timestamps first, then one column per series", () => {
    expect(
      alignedData([1, 2], [
        { label: "a", data: [10, 20] },
        { label: "b", data: [null, 7] },
      ]),
    ).toEqual([
      [1, 2],
      [10, 20],
      [null, 7],
    ]);
  });
});

describe("seriesSummary", () => {
  it("says so when there is no data", () => {
    expect(seriesSummary("Traffic", [])).toBe("Traffic: no data");
  });

  it("reports the latest non-null value and the point count per series", () => {
    const text = seriesSummary("Savings rate (per second)", [
      { label: "Module rewrites", data: [3, 5, null] },
      { label: "Counted by the optimizer", data: [null, null] },
    ]);
    expect(text).toBe(
      "Savings rate (per second): Module rewrites latest 5, 2 points, Counted by the optimizer latest no data, 0 points",
    );
  });

  it("formats the latest value with the caller's formatter and says \"point\" once", () => {
    const text = seriesSummary(
      "Savings rate (per second)",
      [{ label: "Module rewrites", data: [5] }],
      (v) => `${v}/s`,
    );
    expect(text).toBe("Savings rate (per second): Module rewrites latest 5/s, 1 point");
  });

  it("ignores non-finite values when looking for the latest", () => {
    expect(seriesSummary("T", [{ label: "a", data: [4, Number.NaN as never] }])).toBe("T: a latest 4, 1 point");
  });
});

describe("axisFont", () => {
  // The chart library reads the label size from a "<n>px" token in the axis
  // font; without one it lays out no tick labels at all.
  it("prefixes a pixel size to a bare font family", () => {
    expect(axisFont("'JetBrains Mono', monospace")).toBe("12px 'JetBrains Mono', monospace");
  });

  it("keeps a font that already names its size", () => {
    expect(axisFont("11px monospace")).toBe("11px monospace");
  });

  it("falls back to monospace for an empty family", () => {
    expect(axisFont("")).toBe("12px monospace");
    expect(axisFont("   ")).toBe("12px monospace");
  });
});

describe("timeTickLabel", () => {
  // 2026-09-30 13:31:05 UTC; the tests pin the time zone through the formatter's zone argument.
  const t = Date.UTC(2026, 8, 30, 13, 31, 5) / 1000;

  it("shows hours and minutes when ticks are a minute or more apart", () => {
    expect(timeTickLabel(t, 60, "UTC")).toBe("13:31");
    expect(timeTickLabel(t, 1800, "UTC")).toBe("13:31");
  });

  it("adds seconds when ticks are less than a minute apart", () => {
    expect(timeTickLabel(t, 5, "UTC")).toBe("13:31:05");
  });

  it("is empty for a missing tick", () => {
    expect(timeTickLabel(null, 60, "UTC")).toBe("");
  });
});

describe("timeTickLabels", () => {
  const t = Date.UTC(2026, 9, 29, 17, 18, 18) / 1000;
  it("never repeats a label on one axis (ticks half a second apart)", () => {
    const splits = [t, t + 0.5, t + 1, t + 1.5, t + 2];
    const labels = timeTickLabels(splits, "UTC");
    const shown = labels.filter((l) => l !== "");
    expect(new Set(shown).size).toBe(shown.length);
    expect(labels).toEqual(["17:18:18", "", "17:18:19", "", "17:18:20"]);
  });
  it("keeps every label of evenly spaced minute ticks", () => {
    expect(timeTickLabels([t, t + 60, t + 120], "UTC")).toEqual(["17:18", "17:19", "17:20"]);
  });
  it("tolerates gaps and a single tick", () => {
    expect(timeTickLabels([null, t], "UTC")).toEqual(["", "17:18"]);
    expect(timeTickLabels([], "UTC")).toEqual([]);
  });
});

describe("rangeAverageRate", () => {
  it("weighs each interval by its length, so a 5 s live sample does not lead", () => {
    // Two logged 10 min intervals at 1,000 and 200 B/s, then a 5 s poll at 0.
    expect(rangeAverageRate([0, 600, 1200, 1205], [null, 1000, 200, 0])).toBeCloseTo((1000 * 600 + 200 * 600) / 1205, 6);
    expect(rangeAverageRate([0, 600], [null, null])).toBeNull();
    expect(rangeAverageRate([0], [5])).toBeNull();
    expect(rangeAverageRate([0, 10, 20, 30], [null, -50, 50, 0])).toBe(0);
  });
  it("states no average where the values cover under a quarter of the range, however many points", () => {
    expect(MIN_AVERAGE_COVERAGE).toBe(0.25);
    // Two days of log with no value, then four 5 s live polls: four points, 15 s of the range.
    const day = 86_400;
    const ts = [0, day, 2 * day, 2 * day + 5, 2 * day + 10, 2 * day + 15, 2 * day + 20];
    const rates = [null, null, null, 100, 100, 100, 100];
    expect(valuedPoints(rates)).toBe(4);
    expect(valuedCoverage(ts, rates)).toBeCloseTo(20 / (2 * day + 20), 9);
    expect(rangeAverageRate(ts, rates)).toBeNull();
    // A live-only chart: its one interval is the whole range, so its reading is the range's average.
    expect(rangeAverageRate([0, 5], [null, 40])).toBe(40);
    // A quarter of the range is enough; less is not.
    expect(rangeAverageRate([0, 300, 400], [null, null, 8])).toBe(8);
    expect(rangeAverageRate([0, 310, 400], [null, null, 8])).toBeNull();
    expect(valuedCoverage([0], [5])).toBe(0);
    expect(valuedCoverage([0, 0], [null, 5])).toBe(0);
    expect(TOO_FEW_SAMPLES).toBe("too few samples");
  });
});

describe("chartWindowLabel", () => {
  it("names the covered window and the sample interval", () => {
    const ts: number[] = [];
    for (let i = 0; i < 36; ++i) ts.push(i * 10);
    expect(chartWindowLabel(ts)).toBe("Last 6 min · 10 s samples");
  });

  it("uses seconds for short windows and minute samples for slow ones", () => {
    expect(chartWindowLabel([0, 10, 20])).toBe("Last 20 s · 10 s samples");
    const slow: number[] = [];
    for (let i = 0; i < 12; ++i) slow.push(i * 60);
    expect(chartWindowLabel(slow)).toBe("Last 11 min · 1 min samples");
  });

  it("says it is still collecting under two samples", () => {
    expect(chartWindowLabel([])).toBe("collecting samples");
    expect(chartWindowLabel([10])).toBe("collecting samples");
  });
});

describe("bytesRateTicks", () => {
  it("a negative tick carries a minus sign, as the head does, and a rounded zero none", () => {
    expect(bytesRateTicks([-2048, 0, 2048])).toEqual(["−2 KB/s", "0 KB/s", "2 KB/s"]);
    expect(bytesRateTicks([-1, 1024, 2048])).toEqual(["0 KB/s", "1 KB/s", "2 KB/s"]);
  });

  it("a flat series: repeated ticks need no decimals", () => {
    expect(bytesRateTicks([5, 5, 5])).toEqual(["5 B/s", "5 B/s", "5 B/s"]);
    expect(bytesRateTicks([0, 0, 0, null])).toEqual(["0 B/s", "0 B/s", "0 B/s", ""]);
    expect(bytesRateTicks([2048, 2048, 4096])).toEqual(["2 KB/s", "2 KB/s", "4 KB/s"]);
  });

  it("0–50 B/s: bytes, whole numbers", () => {
    expect(bytesRateTicks([0, 10, 20, 30, 40, 50])).toEqual(["0 B/s", "10 B/s", "20 B/s", "30 B/s", "40 B/s", "50 B/s"]);
  });

  it("0–5 KB/s: kilobytes, every tick distinct", () => {
    expect(bytesRateTicks([0, 1000, 2000, 3000, 4000, 5000])).toEqual([
      "0 KB/s",
      "1 KB/s",
      "2 KB/s",
      "3 KB/s",
      "4 KB/s",
      "5 KB/s",
    ]);
  });

  it("0–3 MB/s: megabytes, one decimal where whole numbers would repeat", () => {
    expect(bytesRateTicks([0, 500_000, 1_000_000, 1_500_000, 2_000_000, 2_500_000, 3_000_000])).toEqual([
      "0.0 MB/s",
      "0.5 MB/s",
      "1.0 MB/s",
      "1.4 MB/s",
      "1.9 MB/s",
      "2.4 MB/s",
      "2.9 MB/s",
    ]);
  });

  it("a tiny range never flattens to one label", () => {
    const ticks = bytesRateTicks([0, 0.1, 0.2, 0.3, 0.4]);
    expect(new Set(ticks).size).toBe(5);
    expect(ticks.every((t) => t.endsWith(" B/s"))).toBe(true);
    // 2.000–2.003 KB/s: whole numbers, one and two decimals all repeat; three separate them.
    expect(bytesRateTicks([2048, 2049, 2050, 2051])).toEqual(["2.000 KB/s", "2.001 KB/s", "2.002 KB/s", "2.003 KB/s"]);
  });

  it("a missing split is a blank label", () => {
    expect(bytesRateTicks([null, 10, 20])).toEqual(["", "10 B/s", "20 B/s"]);
  });
});

describe("valueAxisWidth", () => {
  // A stand-in for the canvas: 7 px per character.
  const measure = (s: string) => s.length * 7;

  it("reserves the widest label plus the tick and gap", () => {
    // "1.50 KB/s" is 9 characters = 63 px; with 15 px of tick and gap, 78.
    expect(valueAxisWidth(["0 B/s", "1.50 KB/s", "600 B/s"], measure, 15, 50)).toBe(78);
  });

  it("never goes below the minimum for short labels", () => {
    expect(valueAxisWidth(["0", "5", "10"], measure, 15, 50)).toBe(50);
  });

  it("ignores empty and missing labels", () => {
    expect(valueAxisWidth(["", null, undefined, "12"], measure, 15, 50)).toBe(50);
    expect(valueAxisWidth([], measure, 15, 50)).toBe(50);
    expect(valueAxisWidth(null, measure, 15, 50)).toBe(50);
  });

  it("rounds a fractional width up so the number is never clipped", () => {
    expect(valueAxisWidth(["123456789"], () => 60.2, 15, 50)).toBe(76);
  });

  it("falls back to the minimum when a measurement is not a finite number", () => {
    expect(valueAxisWidth(["1.50 KB/s"], () => Number.NaN, 15, 50)).toBe(50);
    expect(valueAxisWidth(["1.50 KB/s"], () => Number.POSITIVE_INFINITY, 15, 50)).toBe(50);
    expect(valueAxisWidth(["1.50 KB/s"], measure, Number.NaN, 50)).toBe(50);
  });
});

describe("seriesSummary for one series named as its chart", () => {
  it("does not repeat the title", () => {
    expect(seriesSummary("Served optimized", [{ label: "Served optimized", data: [80, 82] }])).toBe(
      "Served optimized: latest 82, 2 points",
    );
  });
});

describe("splitUnit", () => {
  it("takes a unit every label shares out, to print it once", () => {
    expect(splitUnit(["0 KB/s", "", "1.5 KB/s"])).toEqual({ labels: ["0", "", "1.5"], unit: "KB/s" });
  });
  it("keeps labels whose units differ, or that have none", () => {
    expect(splitUnit(["0 B/s", "1 KB/s"])).toEqual({ labels: ["0 B/s", "1 KB/s"], unit: "" });
    expect(splitUnit(["0", "1.5k"])).toEqual({ labels: ["0", "1.5k"], unit: "" });
  });
});

describe("a time axis over more than a day", () => {
  const midnight = Date.UTC(2026, 11, 16) / 1000;
  it("labels ticks with their date, and a midnight tick with the date alone", () => {
    const splits = [0, 12, 24, 36].map((h) => midnight + h * 3600);
    expect(timeTickLabels(splits, "UTC")).toEqual(["Dec 16", "Dec 16 12:00", "Dec 17", "Dec 17 12:00"]);
  });
  it("follows the axis's own span: two ticks a few hours apart on a three-day axis carry the date", () => {
    expect(timeTickLabels([midnight + 3 * 3600, midnight + 9 * 3600], "UTC", 3 * 86_400)).toEqual(["Dec 16 03:00", "Dec 16 09:00"]);
    expect(timeTickLabels([midnight + 3 * 3600, midnight + 9 * 3600], "UTC", 86_400)).toEqual(["03:00", "09:00"]);
  });
});

describe("the text alternative names what is drawn over the line", () => {
  const restart = Date.UTC(2026, 11, 17, 2, 41) / 1000;
  const series = [{ label: "Served optimized", data: [null, 80, 83] }];
  const pct = (v: number) => `${v}%`;
  it("the average over the range and the web server restarts, with their times", () => {
    expect(seriesSummary("Served optimized", series, pct, { average: 80, restarts: [restart], spanSec: 3600, timeZone: "UTC" })).toBe(
      "Served optimized: latest 83%, average over the range 80%, 2 points, 1 web server restart or reload at 02:41",
    );
    expect(
      seriesSummary("Served optimized", series, pct, { restarts: [restart, restart + 3600, restart + 7200], spanSec: 3 * 86_400, timeZone: "UTC" }),
    ).toBe("Served optimized: latest 83%, 2 points, 3 web server restarts or reloads at Dec 17 02:41, Dec 17 03:41 and Dec 17 04:41");
  });
  it("words the latest figure as the card's head does when told", () => {
    expect(seriesSummary("Served optimized", series, pct, { latest: "no requests" })).toBe("Served optimized: latest no requests, 2 points");
  });
});

describe("bytesRateSplits", () => {
  it("steps round in the unit the labels use, so a KB/s axis never reads 29 or 39", () => {
    const splits = bytesRateSplits(0, 44 * 1024);
    expect(bytesRateTicks(splits)).toEqual(["0 KB/s", "10 KB/s", "20 KB/s", "30 KB/s", "40 KB/s"]);
    expect(bytesRateSplits(0, 900)).toEqual([0, 200, 400, 600, 800]);
    expect(bytesRateSplits(0, 1.1)).toEqual([0, 1]);
    // The formatter carries its splits, for the chart to use.
    expect(bytesRateTicks.splits).toBe(bytesRateSplits);
  });
});

describe("averageBytesRateText", () => {
  it("prints a tiny rate as under a hundredth of a byte a second, never six decimals", () => {
    expect(averageBytesRateText(0.0004)).toBe("under 0.01 B/s");
    expect(averageBytesRateText(-0.0004)).toBe("a loss under 0.01 B/s");
    expect(averageBytesRateText(0)).toBe("0 B/s");
    expect(averageBytesRateText(1536)).toBe("1.50 KB/s");
  });
});

describe("averageRateText", () => {
  it("three significant figures, and under 0.01 a second says so", () => {
    expect(averageRateText(1.2925)).toBe("1.29/s");
    expect(averageRateText(0.0123)).toBe("0.0123/s");
    expect(averageRateText(0.002)).toBe("under 0.01/s");
    expect(averageRateText(0)).toBe("0/s");
  });
});

// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  ALL_RECORDED,
  defaultRangeMinutes,
  hasHistory,
  heldSpanText,
  historyCadenceText,
  nextLogOldest,
  rangeMinutesOf,
  restartTimes,
} from "./graph-range";
import type { GraphsView } from "./graphs-view";

// A real statistics-log cadence: about 600 s between samples (gaps of 476-632 s).
const T0 = Date.UTC(2026, 9, 29, 16, 0, 0);
const GAPS_S = [600, 590, 632, 476, 600, 610];
const timestamps = GAPS_S.reduce<number[]>((acc, g) => [...acc, acc[acc.length - 1] + g * 1000], [T0]);
const data = (ts: number[]): GraphsView => ({ kind: "data", timestamps: ts, graphs: [] });

describe("hasHistory", () => {
  it("needs two logged points", () => {
    expect(hasHistory(data(timestamps))).toBe(true);
    expect(hasHistory(data([T0]))).toBe(false);
    expect(hasHistory({ kind: "empty-range" })).toBe(false);
    expect(hasHistory({ kind: "no-log" })).toBe(false);
    expect(hasHistory(null)).toBe(false);
  });
});

describe("historyCadenceText", () => {
  it("states the log cadence from the real gaps", () => {
    expect(historyCadenceText(data(timestamps))).toBe("Logged history: one sample every 10 min");
  });
  it("says nothing without two points or without data", () => {
    expect(historyCadenceText(data([T0]))).toBeNull();
    expect(historyCadenceText({ kind: "empty-range" })).toBeNull();
    expect(historyCadenceText(null)).toBeNull();
  });
});

describe("defaultRangeMinutes", () => {
  const now = timestamps[timestamps.length - 1] + 60_000;
  it("starts on the narrowest range that holds the whole logged history", () => {
    // Seven samples about 10 min apart: 59 min old at the oldest.
    expect(defaultRangeMinutes(data(timestamps), now)).toBe(60);
    // Nine hours held: the six-hour range would cut it, so a day.
    expect(defaultRangeMinutes(data([now - 9 * 3_600_000, now - 60_000]), now)).toBe(1440);
    // Seventy minutes held (a log after it started over): six hours, not fifteen minutes.
    expect(defaultRangeMinutes(data([now - 70 * 60_000, now - 10 * 60_000]), now)).toBe(360);
  });
  it("a log older than a day: the week", () => {
    expect(defaultRangeMinutes(data([now - 30 * 3_600_000, now - 60_000]), now)).toBe(10080);
  });
  it("a log older than the widest range: the widest", () => {
    expect(defaultRangeMinutes(data([now - 9 * 86_400_000, now - 60_000]), now)).toBe(10080);
  });
  it("no history: no default from the log", () => {
    expect(defaultRangeMinutes(data([T0]), now)).toBeNull();
    expect(defaultRangeMinutes({ kind: "empty-range" }, now)).toBeNull();
    expect(defaultRangeMinutes(null, now)).toBeNull();
  });
});

describe("heldSpanText", () => {
  const now = Date.UTC(2026, 11, 10, 10, 23, 0);
  const tenMin = (n: number, end: number) => Array.from({ length: n }, (_, i) => end - (n - 1 - i) * 600_000);
  it("says how much a wide range really holds", () => {
    // Eight samples from 09:13 to 10:23: "Last 24 hours" holds 1 h 10 min.
    const text = heldSpanText(data(tenMin(8, now)), 1440, now, now - 70 * 60_000);
    expect(text).toMatch(/^The statistics log holds 1 h 10 min of history \(since \d\d:13:00\), less than this range/);
  });
  it("dates a held history that started on an earlier day", () => {
    const oldest = now - 3 * 86_400_000;
    const day = new Date(oldest).toLocaleDateString("en-US", { month: "short", day: "numeric" });
    const text = heldSpanText(data(tenMin(433, now)), 10080, now, oldest);
    expect(text).toContain(`(since ${day} `);
    expect(text).toMatch(/since [A-Z][a-z]{2} \d{1,2} \d\d:\d\d:\d\d\), less than this range\.$/);
  });
  it("says nothing when the history fills the range to within an interval", () => {
    expect(heldSpanText(data(tenMin(8, now)), 60, now)).toBeNull();
    expect(heldSpanText(data(tenMin(7, now - 5 * 60_000)), 60, now)).toBeNull();
  });
  it("says nothing without history", () => {
    expect(heldSpanText(data([now]), 1440, now)).toBeNull();
    expect(heldSpanText({ kind: "no-log" }, 1440, now)).toBeNull();
    expect(heldSpanText(null, 1440, now)).toBeNull();
  });
});

describe("the held note never claims more than it read", () => {
  const now = Date.UTC(2026, 11, 10, 10, 23, 0);
  const tenMin = (n: number, end: number) => Array.from({ length: n }, (_, i) => end - (n - 1 - i) * 600_000);
  it("a range-limited reply that starts late says only what the range holds", () => {
    // The log holds a day, the reply was asked for six hours and its first
    // sample happens to be late: no claim that the log is short.
    const reply = data(tenMin(8, now));
    expect(heldSpanText(reply, 360, now, now - 24 * 3_600_000)).toMatch(/^This range has logged samples since \d\d:13:00\.$/);
    expect(heldSpanText(reply, 360, now, null)).toMatch(/^This range has logged samples since/);
  });
  it("tracks the log's oldest sample from the widest read, and a log that started over", () => {
    const day = data(tenMin(144, now));
    const oldest = nextLogOldest(null, day, now - 1440 * 60_000, true);
    expect(oldest).toBe(day.kind === "data" ? day.timestamps[0] : null);
    // A narrower read later says nothing about the older part.
    expect(nextLogOldest(oldest, data(tenMin(6, now)), now - 60 * 60_000, false)).toBe(oldest);
    // A read reaching past the known oldest sample whose first sample is newer: the log started over.
    const restarted = data(tenMin(3, now));
    expect(nextLogOldest(oldest, restarted, now - 1440 * 60_000, false)).toBe(now - 20 * 60_000);
  });
});

describe("rangeMinutesOf", () => {
  it("reads a range value in minutes, and all recorded as unbounded", () => {
    expect(rangeMinutesOf("10080")).toBe(10080);
    expect(rangeMinutesOf(ALL_RECORDED)).toBe(Infinity);
  });
  it("says nothing about a held span when everything recorded is asked for", () => {
    expect(heldSpanText(data(timestamps), Infinity, timestamps[6] + 60_000)).toBeNull();
  });
});

describe("restartTimes", () => {
  const ts = [100, 200, 300, 400, 500];
  it("marks the sample after a counter went down, in any of the series", () => {
    expect(restartTimes(ts, [[10, 20, 5, 9, 12]])).toEqual([300]);
    expect(restartTimes(ts, [[10, 20, 30, 40, 50], [1, 2, 3, 0, 1]])).toEqual([400]);
  });
  it("does not read a gap as a restart", () => {
    expect(restartTimes(ts, [[10, null, 5, 9, 12]])).toEqual([]);
  });
  it("adds the current process start inside the span, once", () => {
    expect(restartTimes(ts, [[1, 2, 3, 4, 5]], 250)).toEqual([250]);
    // A decrease marks the sample after the start: one restart, at the start's time.
    expect(restartTimes(ts, [[10, 20, 5, 9, 12]], 280)).toEqual([280]);
    // A start just after the sample that shows its decrease is that restart.
    expect(restartTimes(ts, [[10, 20, 5, 9, 12]], 310)).toEqual([300]);
    // Half an interval after a marked restart, before counters grew enough to
    // fall: a second restart, with its own marker.
    expect(restartTimes(ts, [[10, 20, 5, 7, 9]], 350)).toEqual([300, 350]);
    // A start on the previous sample's time is the restart that sample's interval ends in.
    expect(restartTimes(ts, [[10, 20, 5, 9, 12]], 200)).toEqual([200]);
    // Before the span or after it: no marker.
    expect(restartTimes(ts, [[1, 2, 3, 4, 5]], 50)).toEqual([]);
    expect(restartTimes(ts, [[1, 2, 3, 4, 5]], 900)).toEqual([]);
  });
  it("counts one restart where log samples meet a dense live tail", () => {
    // Ten-minute log samples, then live samples every 5 s: the average spacing
    // is far below the log's, yet the start before a log sample is that sample's restart.
    const mixed = [0, 600, 1200, 1800, 1805, 1810, 1815];
    const counter = [10, 20, 3, 8, 9, 10, 11];
    expect(restartTimes(mixed, [counter], 700)).toEqual([700]);
    // A graph whose counter stayed put names the same time.
    expect(restartTimes(mixed, [[0, 0, 0, 0, 0, 0, 0]], 700)).toEqual([700]);
    // A start on a log sample's time: one marker, not two.
    expect(restartTimes(mixed, [counter], 600)).toEqual([600]);
  });
});

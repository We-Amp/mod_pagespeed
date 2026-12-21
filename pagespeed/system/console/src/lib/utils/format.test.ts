// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import {
  formatLocalDateTime,
  codeSegments,
  formatBytes,
  formatBytesRate,
  formatClock,
  formatCount,
  formatCountOf,
  formatDuration,
  formatHistorySpan,
  formatIsoTitle,
  formatPercent,
  formatRelative,
  formatSpan,
  formatShare,
  formatShares,
  formatSig,
  formatSignedBytesRate,
} from "./format";

describe("formatBytes", () => {
  it("formats at 3 significant digits", () => {
    expect(formatBytes(0)).toBe("0 B");
    expect(formatBytes(512)).toBe("512 B");
    expect(formatBytes(1024)).toBe("1.00 KB");
    expect(formatBytes(1536)).toBe("1.50 KB");
    expect(formatBytes(110554)).toBe("108 KB");
    expect(formatBytes(221184)).toBe("216 KB");
    expect(formatBytes(2306867)).toBe("2.20 MB");
    expect(formatBytes(1.5 * 1024 ** 3)).toBe("1.50 GB");
    expect(formatBytes(2 * 1024 ** 4)).toBe("2.00 TB");
  });
  it("prints a whole count below 1 KB whole, and a fraction with its figures", () => {
    expect(formatBytes(2)).toBe("2 B");
    expect(formatBytes(32)).toBe("32 B");
    expect(formatBytes(50)).toBe("50 B");
    expect(formatBytes(2.5)).toBe("2.50 B");
  });
  it("renders missing and nonsense input as an em dash", () => {
    expect(formatBytes(undefined)).toBe("—");
    expect(formatBytes(null)).toBe("—");
    expect(formatBytes(NaN)).toBe("—");
    expect(formatBytes(-5)).toBe("—");
  });
});

describe("formatShares", () => {
  it("rounds the parts of one whole together, so the percents sum to 100%", () => {
    // One by one: 34% + 22% + 30% + 15% = 101%.
    const counts = [26_552, 17_000, 23_300, 11_400];
    expect(counts.map((n) => formatShare((n / 78_252) * 100))).toEqual(["34%", "22%", "30%", "15%"]);
    const shares = formatShares(counts);
    expect(shares.reduce((s, x) => s + Number.parseInt(x, 10), 0)).toBe(100);
    expect(shares).toEqual(["34%", "22%", "30%", "14%"]);
    expect(formatShares([1, 1, 1])).toEqual(["34%", "33%", "33%"]);
  });

  it("keeps the floor and the ceiling of a single share", () => {
    expect(formatShares([995, 5])).toEqual(["over 99%", "under 1%"]);
    expect(formatShares([10, 0])).toEqual(["100%", "0%"]);
    expect(formatShares([0, 0])).toEqual(["—", "—"]);
  });
});

describe("formatShare", () => {
  it("rounds to whole percents, and never reads 100% unless it is", () => {
    expect(formatShare(99.02)).toBe("99%");
    expect(formatShare(99.49)).toBe("99%");
    expect(formatShare(99.5)).toBe("over 99%");
    expect(formatShare(99.65)).toBe("over 99%");
    expect(formatShare(99.999)).toBe("over 99%");
    expect(formatShare(100)).toBe("100%");
    expect(formatShare(75.4)).toBe("75%");
  });

  it("never reads 0% unless it is", () => {
    expect(formatShare(0)).toBe("0%");
    expect(formatShare(0.004)).toBe("under 1%");
    expect(formatShare(0.6)).toBe("under 1%");
    expect(formatShare(1)).toBe("1%");
  });

  it("with one decimal, has its own floor and ceiling", () => {
    expect(formatShare(0.04, 1)).toBe("under 0.1%");
    expect(formatShare(0.1, 1)).toBe("0.1%");
    expect(formatShare(12.34, 1)).toBe("12.3%");
    expect(formatShare(99.94, 1)).toBe("99.9%");
    expect(formatShare(99.96, 1)).toBe("over 99.9%");
    expect(formatShare(0, 1)).toBe("0%");
    expect(formatShare(100, 1)).toBe("100%");
  });

  it("clamps what is out of range, and has no value for what is not a number", () => {
    expect(formatShare(120)).toBe("100%");
    expect(formatShare(-3)).toBe("0%");
    expect(formatShare(null)).toBe("—");
    expect(formatShare(undefined)).toBe("—");
    expect(formatShare(Number.NaN)).toBe("—");
  });
});

describe("formatPercent", () => {
  it("renders no data as an em dash and clamps to [0, 100]", () => {
    expect(formatPercent(undefined)).toBe("—");
    expect(formatPercent(null)).toBe("—");
    expect(formatPercent(NaN)).toBe("—");
    expect(formatPercent(130)).toBe("100%");
    expect(formatPercent(-3)).toBe("0%");
  });
  it("never rounds a real saving down to 0%", () => {
    expect(formatPercent(0)).toBe("0%");
    expect(formatPercent(0.4)).toBe("<1%");
    expect(formatPercent(0.5)).toBe("1%");
    expect(formatPercent(45.6)).toBe("46%");
    expect(formatPercent(100)).toBe("100%");
  });
  it("shows a rounded-away real saving as under one percent, never zero", () => {
    // The second argument is the quantity behind an already-rounded
    // percentage: a nonzero amount that rounded to 0 still reads "<1%".
    expect(formatPercent(0, 4321)).toBe("<1%");
    expect(formatPercent(0, 1)).toBe("<1%");
    expect(formatPercent(0, 0)).toBe("0%");
    expect(formatPercent(12, 512)).toBe("12%");
    expect(formatPercent(null, 512)).toBe("—");
  });
});

describe("formatCountOf", () => {
  it("uses the singular noun for exactly one", () => {
    expect(formatCountOf(1, "request", "requests")).toBe("1 request");
  });
  it("uses the plural noun otherwise, with grouped thousands", () => {
    expect(formatCountOf(0, "request", "requests")).toBe("0 requests");
    expect(formatCountOf(1204, "request", "requests")).toBe("1,204 requests");
  });
});

describe("formatCount", () => {
  it("groups thousands, pinned to en-US", () => {
    expect(formatCount(0)).toBe("0");
    expect(formatCount(1234567)).toBe("1,234,567");
  });
  it("renders missing input as an em dash", () => {
    expect(formatCount(undefined)).toBe("—");
    expect(formatCount(null)).toBe("—");
    expect(formatCount(NaN)).toBe("—");
  });
});

describe("formatRelative", () => {
  const now = 1_800_000_000_000;
  it("scales seconds to days", () => {
    expect(formatRelative(now, now)).toBe("0 s ago");
    expect(formatRelative(now - 12_000, now)).toBe("12 s ago");
    expect(formatRelative(now - 60_000, now)).toBe("1 min ago");
    expect(formatRelative(now - 5 * 60_000, now)).toBe("5 min ago");
    expect(formatRelative(now - 3_600_000, now)).toBe("1 h ago");
    expect(formatRelative(now - 3 * 3_600_000, now)).toBe("3 h ago");
    expect(formatRelative(now - 86_400_000, now)).toBe("1 d ago");
    expect(formatRelative(now - 2 * 86_400_000, now)).toBe("2 d ago");
  });
  it("clamps a future timestamp to 0 s ago", () => {
    expect(formatRelative(now + 5_000, now)).toBe("0 s ago");
  });
});

describe("formatHistorySpan", () => {
  const MIN = 60;
  const HOUR = 3_600;
  const DAY = 86_400;
  it("under an hour: the nearest minute, About when rounded", () => {
    expect(formatHistorySpan(0)).toBe("Under 1 min");
    expect(formatHistorySpan(29)).toBe("Under 1 min");
    expect(formatHistorySpan(30)).toBe("About 1 min");
    expect(formatHistorySpan(42)).toBe("About 1 min");
    expect(formatHistorySpan(59 * MIN)).toBe("59 min");
    expect(formatHistorySpan(59 * MIN + 10)).toBe("About 59 min");
  });
  it("rounding up to the hour is stated in hours", () => {
    expect(formatHistorySpan(59 * MIN + 30)).toBe("About 1 h");
    expect(formatHistorySpan(59 * MIN + 40)).toBe("About 1 h");
    expect(formatHistorySpan(HOUR)).toBe("1 h");
    expect(formatHistorySpan(HOUR + 3)).toBe("About 1 h");
  });
  it("under a day: hours and the nearest 10 minutes, never rounded down to the hour", () => {
    expect(formatHistorySpan(HOUR + 39 * MIN)).toBe("About 1 h 40 min");
    expect(formatHistorySpan(HOUR + 40 * MIN)).toBe("1 h 40 min");
    expect(formatHistorySpan(9 * HOUR)).toBe("9 h");
    expect(formatHistorySpan(5 * HOUR + 3 * MIN)).toBe("About 5 h");
    expect(formatHistorySpan(HOUR + 55 * MIN)).toBe("About 2 h");
    expect(formatHistorySpan(23 * HOUR + 50 * MIN)).toBe("23 h 50 min");
  });
  it("rounding up to the day is stated in days", () => {
    expect(formatHistorySpan(23 * HOUR + 55 * MIN)).toBe("About 1 d");
    expect(formatHistorySpan(23 * HOUR + 59 * MIN)).toBe("About 1 d");
    expect(formatHistorySpan(DAY)).toBe("1 d");
  });
  it("from a day on: days and the nearest hour", () => {
    expect(formatHistorySpan(DAY + 5)).toBe("About 1 d");
    expect(formatHistorySpan(DAY + 3 * HOUR)).toBe("1 d 3 h");
    expect(formatHistorySpan(DAY + 3 * HOUR + 31 * MIN)).toBe("About 1 d 4 h");
    expect(formatHistorySpan(2 * DAY + 23 * HOUR + 40 * MIN)).toBe("About 3 d");
    expect(formatHistorySpan(30 * DAY)).toBe("30 d");
  });
  it("a negative or non-finite span is no span", () => {
    expect(formatHistorySpan(-4)).toBe("Under 1 min");
    expect(formatHistorySpan(Number.NaN)).toBe("Under 1 min");
    expect(formatHistorySpan(Number.POSITIVE_INFINITY)).toBe(formatHistorySpan(Number.NaN));
    expect(formatHistorySpan(Number.NEGATIVE_INFINITY)).toBe(formatHistorySpan(-4));
  });
  it("a fraction of a second is not rounding", () => {
    expect(formatHistorySpan(3_599.6)).toBe("1 h");
  });
});

describe("formatSpan", () => {
  it("says a span in the console's sentence words, rounded down", () => {
    expect(formatSpan(42)).toBe("42 s");
    expect(formatSpan(125)).toBe("2 min");
    expect(formatSpan(7300)).toBe("2 h");
    expect(formatSpan(3 * 86_400 + 5)).toBe("3 d");
    expect(formatSpan(-4)).toBe("0 s");
  });
});

describe("formatIsoTitle", () => {
  it("is the ISO string", () => {
    expect(formatIsoTitle(0)).toBe("1970-01-01T00:00:00.000Z");
  });
});

describe("formatDuration", () => {
  it("names the two largest units", () => {
    expect(formatDuration(0)).toBe("0 s");
    expect(formatDuration(12)).toBe("12 s");
    // Below ten seconds, one decimal: 1.768 s is not "1 s".
    expect(formatDuration(1.768222)).toBe("1.8 s");
    expect(formatDuration(2)).toBe("2 s");
    expect(formatDuration(9.97)).toBe("10 s");
    expect(formatDuration(0.04)).toBe("0 s");
    expect(formatDuration(41 * 60 + 9)).toBe("41 min 9 s");
    expect(formatDuration(5 * 60)).toBe("5 min");
    expect(formatDuration(12 * 3600 + 58 * 60 + 30)).toBe("12 h 58 min");
    expect(formatDuration(2 * 3600)).toBe("2 h");
    expect(formatDuration(3 * 86400 + 7 * 3600 + 3 * 60)).toBe("3 d 7 h");
    expect(formatDuration(2 * 86400 + 3 * 60)).toBe("2 d");
  });
  it("renders missing and nonsense input as an em dash", () => {
    expect(formatDuration(undefined)).toBe("—");
    expect(formatDuration(NaN)).toBe("—");
    expect(formatDuration(-1)).toBe("—");
  });
});

describe("formatSig", () => {
  it("keeps the requested significant digits", () => {
    expect(formatSig(58.1313)).toBe("58.1");
    expect(formatSig(1.5)).toBe("1.50");
    expect(formatSig(0.0456)).toBe("0.0456");
    expect(formatSig(0)).toBe("0");
    expect(formatSig(-12.345)).toBe("-12.3");
  });
  it("groups integers that outgrow the digit budget", () => {
    expect(formatSig(6870.29)).toBe("6,870");
    expect(formatSig(1234567)).toBe("1,230,000");
  });
  it("honours an explicit digit budget", () => {
    expect(formatSig(1234.5, 2)).toBe("1,200");
    expect(formatSig(0.00456, 2)).toBe("0.0046");
  });
  it("renders non-finite input as an em dash", () => {
    expect(formatSig(NaN)).toBe("—");
    expect(formatSig(Infinity)).toBe("—");
  });
});

describe("formatClock", () => {
  it("is the local wall-clock time, HH:MM:SS", () => {
    expect(formatClock(new Date(2026, 9, 2, 10, 25, 51).getTime())).toBe("10:25:51");
    expect(formatClock(new Date(2026, 0, 1, 1, 2, 3).getTime())).toBe("01:02:03");
    expect(formatClock(new Date(2026, 0, 1, 1, 2, 3).getTime(), false)).toBe("01:02");
  });
  it("is a dash when there is no time to show", () => {
    expect(formatClock(0)).toBe("—");
    expect(formatClock(-5)).toBe("—");
    expect(formatClock(Number.NaN)).toBe("—");
    expect(formatClock(1e16)).toBe("—");
  });
});

describe("formatBytesRate", () => {
  it("is the byte formatter with /s", () => {
    expect(formatBytesRate(10055)).toBe("9.82 KB/s");
    // Signed: a negative rate keeps its figure.
    expect(formatSignedBytesRate(10055)).toBe("9.82 KB/s");
    expect(formatSignedBytesRate(-10055)).toBe("−9.82 KB/s");
    expect(formatSignedBytesRate(0)).toBe("0 B/s");
    expect(formatSignedBytesRate(null)).toBe("—");
    expect(formatSignedBytesRate(Number.NaN)).toBe("—");
    expect(formatBytesRate(0)).toBe("0 B/s");
    expect(formatBytesRate(512)).toBe("512 B/s");
    expect(formatBytesRate(3 * 1024 * 1024)).toBe("3.00 MB/s");
  });

  it("no value is a dash, never a unit on nothing", () => {
    for (const v of [null, undefined, Number.NaN, -1, Number.POSITIVE_INFINITY]) {
      expect(formatBytesRate(v)).toBe("—");
    }
  });
});

describe("codeSegments", () => {
  it("cuts a sentence where it names an option", () => {
    expect(codeSegments("If it is off (`UsePerVHostStatistics`), see.")).toEqual([
      { text: "If it is off (", code: false },
      { text: "UsePerVHostStatistics", code: true },
      { text: "), see.", code: false },
    ]);
    expect(codeSegments("Whole server (all hosts)")).toEqual([{ text: "Whole server (all hosts)", code: false }]);
    expect(codeSegments("`A` and `B`")).toEqual([
      { text: "A", code: true },
      { text: " and ", code: false },
      { text: "B", code: true },
    ]);
  });
});

describe("formatLocalDateTime", () => {
  it("is the reader's local date and time to the second", () => {
    expect(formatLocalDateTime(new Date(2026, 11, 20, 8, 19, 9).getTime())).toBe("2026-12-20 08:19:09");
    expect(formatLocalDateTime(0)).toBe("—");
    expect(formatLocalDateTime(Number.NaN)).toBe("—");
  });
});

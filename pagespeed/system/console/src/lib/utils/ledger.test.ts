// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2024-2026 We-Amp B.V.

import { describe, expect, it } from "vitest";
import type { GraphsView } from "./graphs-view";
import { TERMS } from "$lib/data/terms";
import { deliveredFamilies, deliveredFamily, figure, withLiveSample } from "./delivered";
import { historyLead, hostShareNote, ledgerRows, ledgerWindowOf, LOG_SIZE_HINT, recentLine, recentPeriods, recentPeriodsText, ledgerNotAdded, LEDGER_NOT_ADDED } from "./ledger";

const VARS = {
  image_served_original_bytes: 90_000_000,
  image_served_optimized_bytes: 9_000_000,
  css_served_original_bytes: 200_000,
  css_served_optimized_bytes: 100_000,
  javascript_served_original_bytes: 800_000,
  javascript_served_optimized_bytes: 600_000,
  ipro_daemon_served_image_original_bytes: 3_000_000,
  ipro_daemon_served_image_optimized_bytes: 2_500_000,
};

describe("ledgerRows", () => {
  it("keeps each source on its own base and clock, in page order, with the module's sums exact", () => {
    const [module, cache] = deliveredFamilies(VARS);
    const rows = ledgerRows({
      module,
      cache,
      optimizer: { original: 20_000_000, saved: 15_000_000, parts: { optimization: 3_000_000, compression: 12_000_000 }, host: null },
    });
    expect(rows.map((r) => r.key)).toEqual(["module", "optimizer-cache", "optimizer"]);
    expect(rows.map((r) => r.label)).toEqual([TERMS.savedByModule, TERMS.savedByOptimizerCache, TERMS.countedByOptimizer]);
    expect(rows.map((r) => r.clock)).toEqual(["web server", "web server", "optimizer"]);
    // The module's row is its three types added: the counters, not a rounded figure.
    expect(rows[0].figure?.original).toBe(90_000_000 + 200_000 + 800_000);
    expect(rows[0].figure?.sent).toBe(9_000_000 + 100_000 + 600_000);
    expect(rows[1].figure?.saved).toBe(3_000_000 - 2_500_000);
    // The optimizer's row: original minus both parts is what was sent.
    const o = rows[2];
    expect(o.figure?.sent).toBe(20_000_000 - 15_000_000);
    expect((o.figure?.original ?? 0) - (o.parts?.optimization ?? 0) - (o.parts?.compression ?? 0)).toBe(o.figure?.sent);
    expect(o.basis).toMatch(/Compression counted/);
    expect(rows[0].basis).toMatch(/before compression/);
  });

  it("states a row the window has no figure for, and leaves out a family the module does not report", () => {
    const rows = ledgerRows({ module: deliveredFamily({}, "module"), cache: null, optimizer: null });
    expect(rows.map((r) => r.key)).toEqual(["optimizer"]);
    expect(rows[0].figure).toBeNull();
  });

  it("names this host on a per-host console's optimizer row, without a split it does not have", () => {
    const rows = ledgerRows({ module: null, cache: null, optimizer: { original: 750_000, saved: 600_000, parts: null, host: "www.example.test" } });
    expect(rows[0].host).toBe("www.example.test");
    expect(rows[0].parts).toBeNull();
    expect(rows[0].figure?.percent).toBeCloseTo(80, 1);
  });
});

describe("ledgerWindowOf", () => {
  it("reads only history from the address; anything else is since counting started", () => {
    expect(ledgerWindowOf("history")).toBe("history");
    expect(ledgerWindowOf(null)).toBe("since-start");
    expect(ledgerWindowOf("all")).toBe("since-start");
  });
});

describe("historyLead", () => {
  it("speaks in the since-start lead's words over the logged span", () => {
    const [module, cache] = deliveredFamilies(VARS);
    expect(historyLead("About 2 d", module.total, cache.total)).toBe(
      "Over about 2 d of recorded history: Saved by the module 77.5 MB (89% smaller); From the optimizer's cache 488 KB.",
    );
    expect(historyLead("2 h", null, cache.total)).toBe("Over 2 h of recorded history: From the optimizer's cache 488 KB.");
    expect(historyLead("2 h", null, null)).toBeNull();
  });
});

describe("recentPeriods", () => {
  const HOUR = 3_600_000;
  const NOW = 1_800_000_000_000;
  /** A log of image sizes at the given hours ago: original grows 1 MB an hour, sent 250 KB. */
  const log = (hoursAgo: number[], restartAt: number | null = null): GraphsView => {
    let base = 0;
    const original: number[] = [];
    const sent: number[] = [];
    hoursAgo.forEach((h, i) => {
      if (restartAt !== null && i === restartAt) base = i;
      original.push((i - base) * 1_000_000);
      sent.push((i - base) * 250_000);
    });
    return {
      kind: "data",
      timestamps: hoursAgo.map((h) => NOW - h * HOUR),
      graphs: [
        { name: "image_served_original_bytes", data: original },
        { name: "image_served_optimized_bytes", data: sent },
      ],
    } as GraphsView;
  };
  it("states the last day from the sample at its start; the week is too short for a log of two days", () => {
    // Samples every 6 h over 48 h: the day runs from the sample 24 h ago (4 steps).
    const recent = recentPeriods(log([48, 42, 36, 30, 24, 18, 12, 6, 0]), NOW)!;
    const [day, week] = recent.periods;
    expect(day.kind).toBe("covered");
    if (day.kind !== "covered") throw new Error("day");
    expect(day.module!.original).toBe(4_000_000);
    expect(day.module!.sent).toBe(1_000_000);
    expect(week.kind).toBe("short");
    expect(recentPeriodsText(recent, NOW)).toEqual([
      { key: "day", text: "Last 24 hours: Saved by the module 2.86 MB (75% smaller)." },
      {
        key: "week",
        text: `Last 7 days: the statistics log does not reach back that far. ${LOG_SIZE_HINT}`,
      },
    ]);
  });
  it("the Overview's one line: the last day, or as much of it as the log holds", () => {
    const line = (view: GraphsView) => recentLine(recentPeriods(view, NOW)!, NOW);
    expect(line(log([48, 42, 36, 30, 24, 18, 12, 6, 0]))).toBe("Last 24 hours: 2.86 MB saved (75%).");
    expect(line(log([9, 6, 3, 0]))).toBe("Last 9 h: 2.15 MB saved (75%).");
    // No recent samples: Savings says so.
    expect(line(log([200, 100, 50, 2]))).toBeNull();
    const day = (module: ReturnType<typeof figure> | null, cache: ReturnType<typeof figure> | null) =>
      recentLine({ periods: [{ key: "day", label: "Last 24 hours", kind: "covered", module, cache }], heldFromMs: NOW - 26 * HOUR, heldToMs: NOW, held: { module, cache } }, NOW);
    // Next to nothing by the module: the optimizer's cache's, and no line when that is nothing either.
    expect(day(figure(40_960, 40_910), figure(1_048_576, 524_288))).toBe("Last 24 hours: 512 KB saved from the optimizer's cache.");
    expect(day(figure(40_960, 40_910), figure(500_000, 499_900))).toBeNull();
    expect(day(null, null)).toBeNull();
  });
  it("counts across a restart inside the period", () => {
    // A restart at the sample 12 h ago: the counters begin again at zero there.
    const recent = recentPeriods(log([30, 24, 18, 12, 6, 0], 3), NOW)!;
    const day = recent.periods[0];
    if (day.kind !== "covered") throw new Error("day");
    // 24 h -> 18 h: +1 step; restart at 12 h counts its new value (0); then +2 steps.
    expect(day.module!.original).toBe(3_000_000);
  });
  it("takes a log that starts within the slack after the period's start as covering it", () => {
    const recent = recentPeriods(log([24 - 0.25, 12, 0]), NOW)!;
    expect(recent.periods[0].kind).toBe("covered");
    expect(recentPeriods(log([23, 12, 0]), NOW)!.periods[0].kind).toBe("short");
  });
  it("a gap at a period's start is never counted into it: the start sample must be within the slack", () => {
    // Samples 8 d and 3 d ago, then none until 2 h ago: the growth in the 3-day gap is not the last day's.
    const recent = recentPeriods(log([8 * 24, 3 * 24, 2, 1, 0]), NOW)!;
    expect(recent.periods.map((p) => p.kind)).toEqual(["short", "short"]);
    // A sample within the slack before the start still opens the period.
    const near = recentPeriods(log([8 * 24, 24.25, 12, 0]), NOW)!;
    expect(near.periods[0].kind).toBe("covered");
  });
  it("a module figure near zero is not stated as a saving: the module itself changed almost nothing", () => {
    const covered = (module: ReturnType<typeof figure>, cache: ReturnType<typeof figure> | null) => ({
      periods: [{ key: "day" as const, label: "Last 24 hours", kind: "covered" as const, module, cache }],
      heldFromMs: NOW - 26 * HOUR,
      heldToMs: NOW,
      held: { module, cache },
    });
    // 50 B saved of 40.0 KB beside the optimizer's cache: no headline of 50 B "under 1% smaller".
    const [line] = recentPeriodsText(covered(figure(40_960, 40_910), figure(1_048_576, 524_288)), NOW, true);
    expect(line.text).toBe("Last 24 hours, up to now: The module itself changed almost nothing here; From the optimizer's cache 512 KB.");
    expect(line.text).not.toMatch(/50 B|under 1%/);
    // Under 1% smaller of more bytes, and under 1 KB saved of few: almost nothing too.
    expect(recentPeriodsText(covered(figure(50_000_000, 49_900_000), null), NOW)[0].text).toBe("Last 24 hours: The module itself changed almost nothing here.");
    expect(recentPeriodsText(covered(figure(2_000, 1_000), null), NOW)[0].text).toBe("Last 24 hours: The module itself changed almost nothing here.");
    // A real saving is stated.
    expect(recentPeriodsText(covered(figure(4_000_000, 1_000_000), null), NOW)[0].text).toBe("Last 24 hours: Saved by the module 2.86 MB (75% smaller).");
  });
  it("a cache figure near zero is not stated as a saving either, and says whose count it is", () => {
    const covered = (module: ReturnType<typeof figure> | null, cache: ReturnType<typeof figure>) => ({
      periods: [{ key: "day" as const, label: "Last 24 hours", kind: "covered" as const, module, cache }],
      heldFromMs: NOW - 26 * HOUR,
      heldToMs: NOW,
      held: { module, cache },
    });
    // 100 B saved: beside the optimizer's own count (compression included) it must not read as "the cache did nothing".
    const [line] = recentPeriodsText(covered(figure(40_960, 40_910), figure(500_000, 499_900)), NOW, true);
    expect(line.text).toBe(
      "Last 24 hours, up to now: The module itself changed almost nothing here; From the optimizer's cache: almost nothing as the module counts it, compression not included.",
    );
    expect(line.text).not.toMatch(/100 B/);
    // Under 1% smaller of more bytes.
    expect(recentPeriodsText(covered(null, figure(50_000_000, 49_900_000)), NOW)[0].text).toBe(
      "Last 24 hours: From the optimizer's cache: almost nothing as the module counts it, compression not included.",
    );
    // A real saving is stated.
    expect(recentPeriodsText(covered(null, figure(1_048_576, 524_288)), NOW)[0].text).toBe("Last 24 hours: From the optimizer's cache 512 KB.");
  });
  it("names the setting that bounds the log", () => {
    expect(LOG_SIZE_HINT).toBe(
      "A longer history needs a larger StatisticsLoggingMaxFileSizeKb: at the default 10-minute interval, 12 MB normally keeps at least a week, since a full log is cut to half its size.",
    );
  });
  it("a log without recent samples covers no period, and says so", () => {
    const recent = recentPeriods(log([200, 100, 50, 2]), NOW)!;
    expect(recent.periods.map((p) => p.kind)).toEqual(["short", "short"]);
    expect(recentPeriodsText(recent, NOW)).toEqual([
      { key: "both", text: "Last 24 hours and last 7 days: the statistics log has no recent samples, so there are no figures for them." },
    ]);
    expect(recentPeriodsText(recentPeriods(log([9, 6, 3, 0]), NOW)!, NOW)).toEqual([
      { key: "both", text: `Last 24 hours and last 7 days: the statistics log does not reach back that far. ${LOG_SIZE_HINT}` },
    ]);
  });
  it("a log ended with the live counters runs up to now, and says so", () => {
    // The log's last sample is 6 min old; the live counters 2 steps on are appended as its newest point.
    const logged = log([48, 42, 36, 30, 24, 18, 12, 6, 0.1]) as Extract<GraphsView, { kind: "data" }>;
    const vars = { image_served_original_bytes: 10_000_000, image_served_optimized_bytes: 2_500_000 };
    const live = withLiveSample(logged, vars, NOW)!;
    expect(live).not.toBe(logged);
    const recent = recentPeriods(live, NOW)!;
    const day = recent.periods[0];
    if (day.kind !== "covered") throw new Error("day");
    // From the sample 24 h ago (4 MB) to the live 10 MB: 6 MB, not the 4 MB the log alone holds.
    expect(day.module!.original).toBe(6_000_000);
    expect(recentPeriodsText(recent, NOW, true)[0].text).toMatch(/^Last 24 hours, up to now: Saved by the module /);
    // Not newer, or long after the log stopped: the log is left as it is.
    expect(withLiveSample(logged, vars, NOW - 0.1 * HOUR)).toBe(logged);
    expect(withLiveSample(logged, vars, NOW + 2 * HOUR)).toBe(logged);
    expect(withLiveSample(logged, null, NOW)).toBe(logged);
  });
  it("says nothing without a log or without these counters", () => {
    expect(recentPeriods(null, NOW)).toBeNull();
    expect(recentPeriods({ kind: "no-log" }, NOW)).toBeNull();
    expect(recentPeriods({ kind: "data", timestamps: [NOW - HOUR, NOW], graphs: [{ name: "other", data: [1, 2] }] } as GraphsView, NOW)).toBeNull();
  });
});


describe("ledgerNotAdded", () => {
  const rows = (...keys: Array<"module" | "optimizer-cache" | "optimizer">) => keys.map((key) => ({ key }));
  it("names only the rows the table shows, and says nothing under one row", () => {
    expect(ledgerNotAdded(rows("module", "optimizer-cache", "optimizer"))).toBe(LEDGER_NOT_ADDED);
    expect(ledgerNotAdded(rows("optimizer"))).toBeNull();
    expect(ledgerNotAdded(rows("optimizer-cache", "optimizer"))).toBe(
      "The rows are not added up: the optimizer's own count covers the responses of the row above it again.",
    );
    expect(ledgerNotAdded(rows("module", "optimizer-cache"))).toBe("The rows are not added up: they are sized differently.");
    expect(ledgerNotAdded(rows("module", "optimizer"))).toBe("The rows are not added up: each is counted on its own basis.");
  });
});

describe("hostShareNote", () => {
  it("says what the share of the optimizer's row for one host holds", () => {
    expect(hostShareNote("www.example.test")).toBe(
      "The optimizer's own count for www.example.test: compression included; the per-host figures do not split it from optimization.",
    );
  });
});
